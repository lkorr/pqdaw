// Off-thread frame-table builds (TMM.5): pq/meta/table_builder.h.
#include "pq/meta/table_builder.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace pq::meta {

// WT.1: a helper thread of the parallel bake: builds the frames it is handed into the worker's table.
struct TableBuilder::Helper {
  dsp::FrameTableBuilder builder;  // its own arenas
  std::thread thread;
  // The task (under poolMutex_): the frames of `table` to build from `spec`.
  const dsp::FrameTableSpec* spec = nullptr;
  dsp::FrameTable* table = nullptr;
  std::vector<uint32_t> frames;
  bool has = false, ok = true, quit = false;
};

namespace {
void lowerPriority() {
#ifdef _WIN32
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
}
}  // namespace

TableBuilder::TableBuilder(Done done, bool lowPriority, double arenaIdleSeconds)
    : done_(std::move(done)),
      lowPriority_(lowPriority),
      arenaIdle_(std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(arenaIdleSeconds))) {
  const uint32_t hw = std::max(1u, std::thread::hardware_concurrency());
  const uint32_t n = std::min<uint32_t>(kMaxHelpers, hw / 2 > 1 ? hw / 2 - 1 : 0);
  for (uint32_t i = 0; i < n; ++i) helpers_.push_back(std::make_unique<Helper>());
  for (auto& hp : helpers_) {
    Helper* h = hp.get();
    h->thread = std::thread([this, h] {
      if (lowPriority_) lowerPriority();
      const auto called = [h] { return h->has || h->quit; };
      bool built = false;    // since the large arenas were last released
      std::size_t held = 0;  // of arenaBytes_
      std::unique_lock lock(poolMutex_);
      while (true) {
        if (built && !poolGo_.wait_for(lock, arenaIdle_, called)) {  // WT.5: idle that long (not after each build: a drag)
          built = false;
          lock.unlock();
          h->builder.releaseLargeArenas();
          countArenas(h->builder, held);
          lock.lock();
        }
        poolGo_.wait(lock, called);
        if (h->quit) return;
        lock.unlock();
        const bool ok = h->builder.buildFramesInto(*h->spec, *h->table, h->frames).ok();
        countArenas(h->builder, held);
        built = true;
        lock.lock();
        h->ok = ok;
        h->has = false;
        if (--poolPending_ == 0) poolDone_.notify_all();
      }
    });
  }
  thread_ = std::thread([this] { run(); });
}

TableBuilder::~TableBuilder() {
  {
    std::lock_guard lock(mutex_);
    quit_ = true;
    queued_.clear();
    order_.clear();
  }
  wake_.notify_all();
  if (thread_.joinable()) thread_.join();
  {
    std::lock_guard lock(poolMutex_);
    for (auto& h : helpers_) h->quit = true;
  }
  poolGo_.notify_all();
  for (auto& h : helpers_)
    if (h->thread.joinable()) h->thread.join();
}

void TableBuilder::countArenas(const dsp::FrameTableBuilder& builder, std::size_t& held) noexcept {
  const std::size_t now = builder.bakeArenaBytes();
  if (now >= held) arenaBytes_.fetch_add(now - held, std::memory_order_relaxed);
  else arenaBytes_.fetch_sub(held - now, std::memory_order_relaxed);
  held = now;
}

Result<dsp::FrameTable> TableBuilder::buildFull(const dsp::FrameTableSpec& spec) {
  const bool parallel = !helpers_.empty() && spec.baked() && !spec.antiderivative &&
                        spec.denseFrames >= 16 && spec.denseFrames <= dsp::kFrameTableMaxFrames;
  if (!parallel) return builder_.build(spec);
  auto layout = dsp::frameTableLayout(spec.sampleRate);
  if (!layout) return std::move(layout).error();
  auto table = dsp::FrameTable::allocate(layout.value(), spec.denseFrames, false);
  if (!table) return std::move(table).error();
  // Contiguous runs of whole groups of eight (the builder's transforms take eight frames), one per thread.
  const uint32_t groups = (spec.denseFrames + 7) / 8;
  const uint32_t parts = std::min<uint32_t>(static_cast<uint32_t>(helpers_.size()) + 1, groups);
  const uint32_t per = (groups + parts - 1) / parts * 8;
  std::vector<uint32_t> mine;
  {
    std::lock_guard lock(poolMutex_);
    for (uint32_t p = 0, at = 0; p < parts && at < spec.denseFrames; ++p) {
      const uint32_t end = std::min(spec.denseFrames, at + per);
      std::vector<uint32_t>& to = p == 0 ? mine : helpers_[p - 1]->frames;
      to.clear();
      for (uint32_t d = at; d < end; ++d) to.push_back(d);
      if (p > 0) {
        Helper& h = *helpers_[p - 1];
        h.spec = &spec;
        h.table = &table.value();
        h.has = true;
        h.ok = true;
        ++poolPending_;
      }
      at = end;
    }
  }
  poolGo_.notify_all();
  Status own = builder_.buildFramesInto(spec, table.value(), mine);
  bool ok = static_cast<bool>(own);
  {
    std::unique_lock lock(poolMutex_);
    poolDone_.wait(lock, [this] { return poolPending_ == 0; });
    for (auto& h : helpers_) ok = ok && h->ok;
  }
  if (!own) return std::move(own).error();
  if (!ok) return Error{ErrorCode::Unknown, "a parallel frame-table build failed", {}};
  return table;
}

void TableBuilder::submit(uint32_t target, TableJob job) {
  job.finish();
  const bool preview = wantsPreview(job.spec);
  const Clock::time_point now = Clock::now();
  {
    std::lock_guard lock(mutex_);
    ++stats_.submitted;
    auto [it, fresh] = queued_.try_emplace(target);
    if (!fresh) ++stats_.replaced;
    else order_.push_back(target);
    it->second.job = std::move(job);
    it->second.seq = ++submitted_[target];
    it->second.preview = preview;
    it->second.submitted = now;
    it->second.notBefore = now;
  }
  wake_.notify_one();
}

bool TableBuilder::idle() const {
  std::lock_guard lock(mutex_);
  return queued_.empty() && !running_;
}

bool TableBuilder::waitIdle(double timeoutSeconds) {
  std::unique_lock lock(mutex_);
  // Deferred full builds (waiting for a drag to pause) are wanted now.
  bool deferred = false;
  for (auto& [target, q] : queued_)
    if (q.notBefore > q.submitted) {
      q.notBefore = q.submitted;
      deferred = true;
    }
  if (deferred) wake_.notify_all();
  ++waiters_;
  const bool ok = idleCv_.wait_for(lock, std::chrono::duration<double>(timeoutSeconds),
                                   [&] { return (queued_.empty() && !running_) || quit_; });
  --waiters_;
  return ok;
}

bool TableBuilder::waitFor(std::span<const uint32_t> targets, double timeoutSeconds) {
  std::unique_lock lock(mutex_);
  // What each target waits for: its newest job's seq (a target with nothing submitted, or already delivered, none).
  std::vector<std::pair<uint32_t, uint64_t>> want;
  for (const uint32_t t : targets) {
    const auto s = submitted_.find(t);
    if (s == submitted_.end()) continue;
    const auto f = finished_.find(t);
    if (f != finished_.end() && f->second >= s->second) continue;
    want.emplace_back(t, s->second);
  }
  if (want.empty()) return true;
  ++stats_.urgentWaits;
  for (const auto& [t, seq] : want) {
    urgent_.push_back(t);
    if (auto q = queued_.find(t); q != queued_.end()) q->second.notBefore = q->second.submitted;  // not deferred
  }
  wake_.notify_all();
  auto done = [&] {
    if (quit_) return true;
    for (const auto& [t, seq] : want) {
      const auto f = finished_.find(t);
      if (f == finished_.end() || f->second < seq) return false;
    }
    return true;
  };
  const bool ok = idleCv_.wait_for(lock, std::chrono::duration<double>(timeoutSeconds), done);
  for (const auto& [t, seq] : want)
    if (auto u = std::find(urgent_.begin(), urgent_.end(), t); u != urgent_.end()) urgent_.erase(u);
  return ok;
}

TableBuilder::Stats TableBuilder::stats() const {
  std::lock_guard lock(mutex_);
  Stats s = stats_;
  s.arenaBytes = arenaBytes_.load(std::memory_order_relaxed);
  return s;
}

void TableBuilder::forget(uint32_t target) {
  TableJob dropped;  // released outside the lock
  {
    std::lock_guard lock(mutex_);
    last_.erase(target);
    ++epoch_[target];
    // TMM.13-fix1 L18: a job still queued for the target was for its old user; built later, it would be delivered (and
    // recorded as the target's last table) for whoever gets the id next.
    if (auto node = queued_.extract(target)) {
      dropped = std::move(node.mapped().job);
      std::erase(order_, target);
      ++stats_.replaced;
      finished_[target] = std::max(finished_[target], node.mapped().seq);  // nobody waits for it any more
      idleCv_.notify_all();
    }
  }
}

void TableBuilder::copyJob(const TableJob& from, TableJob& to) {
  to.data = from.data;
  to.keys = from.keys;
  to.exact = from.exact;  // WS.1: the copy's keys point into its own exact forms
  for (dsp::Keyframe& k : to.keys)
    if (k.exact != nullptr) k.exact = to.exact.data() + (k.exact - from.exact.data());
  to.gaps = from.gaps;
  to.spec = from.spec;
  to.key = from.key;
  to.focus = from.focus;
  to.finish();
}

void TableBuilder::focusFrames(const TableJob& job, const TableJob* before, std::vector<uint32_t>& out) {
  out.clear();
  const uint32_t frames = job.spec.denseFrames;
  if (frames < 2) return;
  auto add = [&](int64_t d) {
    if (d < 0 || d >= static_cast<int64_t>(frames) || out.size() >= kPreviewFocusFrames) return;
    const auto f = static_cast<uint32_t>(d);
    if (std::find(out.begin(), out.end(), f) == out.end()) out.push_back(f);
  };
  // The reader's pair at u: k = ⌊u·(F − 1)⌋ (≤ F − 2) and k + 1 (frame_table.h "Reading").
  auto pairAt = [&](float u) -> int64_t {
    const double x = std::clamp(static_cast<double>(u), 0.0, 1.0) * (frames - 1);
    return std::min<int64_t>(static_cast<int64_t>(std::floor(x)), frames - 2);
  };
  const bool focused = job.focus >= 0.0f && std::isfinite(job.focus);
  const int64_t k = focused ? pairAt(job.focus) : 0;
  if (focused) add(k), add(k + 1);
  // Keyframes whose cycle changed since `before` (the same keyframes at the same positions): the pair at each.
  if (before != nullptr && before->spec.denseFrames == frames && before->keys.size() == job.keys.size()) {
    bool same = true;
    for (size_t i = 0; i < job.keys.size() && same; ++i) same = before->keys[i].position == job.keys[i].position;
    if (same)
      for (size_t i = 0; i < job.keys.size(); ++i) {
        const auto a = before->keys[i].cycle, b = job.keys[i].cycle;
        if (a.data() == b.data() ||
            (a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0))
          continue;
        const int64_t kk = pairAt(job.keys[i].position);
        add(kk), add(kk + 1);
      }
  }
  if (focused) add(k - 1), add(k + 2);  // one each side: a position moving a little stays exact
  std::sort(out.begin(), out.end());
}

std::shared_ptr<const dsp::FrameTable> TableBuilder::cached(uint64_t key) const {
  std::lock_guard lock(mutex_);
  const auto it = cache_.find(key);
  return it != cache_.end() ? it->second.lock() : nullptr;
}

void TableBuilder::run() {
  if (lowPriority_) lowerPriority();
  bool used = false;           // builder_ has built since its large arenas were last released
  Clock::time_point usedAt{};  // ... the last time it did
  std::size_t held = 0;        // of arenaBytes_
  std::unique_lock lock(mutex_);
  while (true) {
    // The oldest target whose job may run now; otherwise wait for a submit or the earliest deferred full build.
    std::deque<uint32_t>::iterator pick = order_.end();
    Clock::time_point earliest = Clock::time_point::max();
    const Clock::time_point now = Clock::now();
    for (auto it = order_.begin(); it != order_.end(); ++it) {
      const Clock::time_point nb = queued_.at(*it).notBefore;
      if (nb <= now) {
        if (pick == order_.end()) pick = it;
        // TMM.13-fix1 H4: a target someone waits for (a new instance's first table) goes before older jobs.
        if (urgent_.empty() || std::find(urgent_.begin(), urgent_.end(), *it) != urgent_.end()) {
          pick = it;
          break;
        }
        continue;
      }
      earliest = std::min(earliest, nb);
    }
    if (quit_) break;
    if (pick == order_.end()) {
      if (used && now - usedAt >= arenaIdle_) {  // idle that long: as the helpers
        used = false;
        lock.unlock();
        builder_.releaseLargeArenas();
        countArenas(builder_, held);
        lock.lock();
        continue;  // a job may have come meanwhile
      }
      if (used) earliest = std::min(earliest, usedAt + arenaIdle_);
      if (earliest == Clock::time_point::max()) wake_.wait(lock);
      else wake_.wait_until(lock, earliest);
      continue;
    }
    const uint32_t target = *pick;
    order_.erase(pick);
    auto node = queued_.extract(target);
    Queued q = std::move(node.mapped());
    TableJob& job = q.job;
    running_ = true;
    std::shared_ptr<const dsp::FrameTable> table;
    bool deferFull = false;
    const uint64_t epoch = epoch_[target];
    if (const auto it = cache_.find(job.key); it != cache_.end()) table = it->second.lock();
    if (table) {
      ++stats_.shared;
    } else if (q.preview) {
      // A preview, delivered under the job's key, never cached; the full build is queued again behind it, deferred
      // until the target's jobs pause. Focused (TMM.16) over the last table delivered for the target when it has
      // the same frame count, rate and mode; else the spec with fewer dense frames (TMM.9).
      std::shared_ptr<const dsp::FrameTable> base;
      TableJob before;
      bool haveBefore = false;
      if (const auto it = last_.find(target); it != last_.end()) {
        base = it->second.table.lock();  // gone (nobody plays it): TMM.9's preview
        copyJob(it->second.job, before);
        haveBefore = true;
      }
      lock.unlock();
      const auto t0 = Clock::now();
      job.finish();
      bool focused = false;
      Result<dsp::FrameTable> built = Error{ErrorCode::Unknown, "", {}};
      const bool sweep = job.spec.sweep.active();  // AQ.11: every frame of it is read
      if (base && !sweep && base->frames() == job.spec.denseFrames && base->layout().sampleRate == job.spec.sampleRate &&
          base->hasAntiderivative() == job.spec.antiderivative) {
        focusFrames(job, haveBefore ? &before : nullptr, focus_);
        if (!focus_.empty()) {
          built = base->clone();
          if (built.ok()) {
            if (Status st = builder_.buildFramesInto(job.spec, built.value(), focus_); !st) built = std::move(st).error();
            else focused = true;
          }
        }
      }
      if (!focused) {
        dsp::FrameTableSpec spec = job.spec;
        spec.denseFrames = sweep ? kPreviewSweepFrames : kPreviewFrames;
        built = sweep ? buildFull(spec) : builder_.build(spec);
      }
      const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
      before = TableJob{};  // release the old data outside the lock
      base.reset();
      lock.lock();
      if (built.ok()) {
        table = std::make_shared<const dsp::FrameTable>(std::move(built.value()));
        ++stats_.previews;
        stats_.focused += focused ? 1u : 0u;
        stats_.lastPreviewMs = ms;
        stats_.maxPreviewMs = std::max(stats_.maxPreviewMs, ms);
      }
      deferFull = true;
    } else {
      lock.unlock();
      const auto t0 = Clock::now();
      job.finish();
      Result<dsp::FrameTable> built = buildFull(job.spec);
      const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
      lock.lock();
      if (built.ok()) {
        table = std::make_shared<const dsp::FrameTable>(std::move(built.value()));
        ++stats_.built;
        stats_.lastBuildMs = ms;
        stats_.maxBuildMs = std::max(stats_.maxBuildMs, ms);
        // Drop dead entries now and then (the cache holds only what some slot still plays).
        if (cache_.size() > 64)
          std::erase_if(cache_, [](const auto& e) { return e.second.expired(); });
        cache_[job.key] = table;
      } else {
        ++stats_.errors;
      }
    }
    if (table && !quit_) {
      // TMM.16: what the next focused preview for this target builds over (unless forgotten meanwhile).
      if (epoch_[target] == epoch) {
        Last& l = last_[target];
        l.table = table;
        copyJob(job, l.job);
      }
      lock.unlock();
      done_(target, job.key, std::move(table));
      lock.lock();
    }
    {  // TMM.13-fix1 H4: this job's first table is out (or it failed): waitFor's condition
      uint64_t& f = finished_[target];
      f = std::max(f, q.seq);
      idleCv_.notify_all();
    }
    if (deferFull && !quit_ && !queued_.contains(target) && epoch_[target] == epoch) {  // (forgotten: L18)
      // No newer job arrived meanwhile: the full build, once the target has been quiet for kPreviewSettle.
      // (Not while someone waits for idle: an offline render wants the full table now.)
      q.preview = false;
      const bool urgent = std::find(urgent_.begin(), urgent_.end(), target) != urgent_.end();
      q.notBefore = waiters_ > 0 || urgent ? q.submitted
                                 : q.submitted + std::chrono::duration_cast<Clock::duration>(
                                                     std::chrono::duration<double>(kPreviewSettle));
      queued_.emplace(target, std::move(q));
      order_.push_back(target);
    } else {
      if (deferFull && !quit_) ++stats_.replaced;  // a newer job came while the preview was built: its full table never
      lock.unlock();
      q = Queued{};  // release the data outside the lock
      lock.lock();
    }
    countArenas(builder_, held);
    used = true;
    usedAt = Clock::now();
    running_ = false;
    if (queued_.empty()) idleCv_.notify_all();
  }
  running_ = false;
  idleCv_.notify_all();
}

}  // namespace pq::meta
