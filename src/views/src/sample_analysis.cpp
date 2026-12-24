// The views' sample analysis (T6.8): see pq/views/sample_analysis.h.

#include "pq/core/file_io.h"
#include "pq/views/sample_analysis.h"

#include <filesystem>
#include <mutex>
#include <utility>

#include "pq/media/waveform.h"
#include "pq/views/view_context.h"

namespace pq::views {

namespace fs = std::filesystem;

namespace {

// The job: tempo (and on the way the transients) and the root pitch of one file, through the media caches.
bool analyse(const media::TransientRequest& r, const std::atomic<bool>* stop, SampleAnalysisResult& out) {
  Result<media::TempoPtr> t = media::loadOrDetectTempo(r, stop);
  if (!t) return false;
  out.tempo = std::move(*t);
  out.transients = media::transientCache().find(r.contentHash, r.frames);
  if (!out.transients) {  // the tempo came from its cache file but the transients' memory entry is gone
    Result<media::TransientsPtr> tr = media::loadOrDetectTransients(r, stop);
    if (!tr) return false;
    out.transients = std::move(*tr);
  }
  Result<media::PitchPtr> p = media::loadOrDetectPitch(r, stop);
  if (!p) return false;
  out.pitch = (*p)->estimate;
  return true;
}
uint64_t hashOf(const ViewContext& ctx, doc::SampleId id) {
  const doc::SampleRef* s = doc::findSample(*ctx.doc(), id);
  return s != nullptr ? s->contentHash : 0;
}
}  // namespace

struct SampleAnalysis::Inbox {
  std::mutex m;
  std::vector<Arrival> arrivals;
  bool posted = false;
  ViewContext::UiPoster post;
  SampleAnalysis* owner = nullptr;
};

SampleAnalysis::SampleAnalysis(ViewContext& ctx) : ctx_(ctx), inbox_(std::make_shared<Inbox>()) { inbox_->owner = this; }

SampleAnalysis::~SampleAnalysis() {
  {
    std::lock_guard<std::mutex> l(inbox_->m);
    inbox_->owner = nullptr;
  }
  worker_.reset();  // joins (a running job sees stopping() and ends)
}

SampleAnalysis::Entry& SampleAnalysis::entry(doc::SampleId id) {
  auto it = entries_.find(id.value);
  if (it == entries_.end()) {
    Entry e;
    e.path = ctx_.samplePath(id);
    e.hash = hashOf(ctx_, id);
    it = entries_.emplace(id.value, std::move(e)).first;
  }
  return it->second;
}

void SampleAnalysis::request(doc::SampleId id, Entry& e) {
  e.requested = true;
  ++requests_;
  media::TransientRequest r;
  r.path = pathFromUtf8(e.path);
  if (const doc::SampleRef* s = doc::findSample(*ctx_.doc(), id)) {
    r.contentHash = s->contentHash;
    r.frames = s->frames;
  }
  if (projectCache_ && !ctx_.projectDir().empty()) r.cacheDir = pathFromUtf8(ctx_.projectDir()) / "cache" / "analysis";
  const ViewContext::UiPoster& post = ctx_.uiPoster();
  if (!post) {  // tests, scenes: synchronously
    e.failed = !analyse(r, nullptr, e.result);
    e.done = true;
    ++revision_;
    finish(e);
    return;
  }
  if (!worker_) worker_ = std::make_unique<media::AnalysisWorker>();
  {
    std::lock_guard<std::mutex> l(inbox_->m);
    inbox_->post = post;
  }
  std::weak_ptr<Inbox> weak = inbox_;
  const std::atomic<bool>* stop = &worker_->stopping();
  worker_->post([weak, r, id = id.value, gen = generation_, path = e.path, hash = e.hash, stop] {
    Arrival a;
    a.id = id;
    a.generation = gen;
    a.path = path;
    a.hash = hash;
    a.failed = !analyse(r, stop, a.result);
    std::shared_ptr<Inbox> in = weak.lock();
    if (!in) return;
    ViewContext::UiPoster p;
    {
      std::lock_guard<std::mutex> l(in->m);
      in->arrivals.push_back(std::move(a));
      if (in->posted || !in->owner) return;
      in->posted = true;
      p = in->post;
    }
    if (p) p([weak] {
      std::shared_ptr<Inbox> i = weak.lock();
      if (!i) return;
      SampleAnalysis* o = nullptr;
      {
        std::lock_guard<std::mutex> l(i->m);
        o = i->owner;
      }
      if (o) o->drain();
    });
  });
}

void SampleAnalysis::finish(Entry& e) {
  std::vector<Callback> w;
  w.swap(e.waiting);
  const SampleAnalysisResult* r = e.failed ? nullptr : &e.result;
  for (Callback& fn : w) fn(r);
}

const SampleAnalysisResult* SampleAnalysis::get(doc::SampleId id) {
  Entry& e = entry(id);
  if (e.done) return e.failed ? nullptr : &e.result;
  if (e.path.empty()) return nullptr;
  if (!e.requested) request(id, e);
  return e.done && !e.failed ? &e.result : nullptr;
}

void SampleAnalysis::whenAnalysed(doc::SampleId id, Callback fn) {
  Entry& e = entry(id);
  if (e.done || e.path.empty()) {
    fn(e.done && !e.failed ? &e.result : nullptr);
    return;
  }
  e.waiting.push_back(std::move(fn));
  if (!e.requested) request(id, e);  // synchronous without a poster: runs the callback now
}

void SampleAnalysis::drain() {
  std::vector<Arrival> got;
  {
    std::lock_guard<std::mutex> l(inbox_->m);
    got.swap(inbox_->arrivals);
    inbox_->posted = false;
  }
  bool changed = false;
  for (Arrival& a : got) {
    if (a.generation != generation_) continue;
    auto it = entries_.find(a.id);
    if (it == entries_.end() || it->second.path != a.path || it->second.hash != a.hash) continue;
    Entry& e = it->second;
    e.done = true;
    e.failed = a.failed;
    e.result = std::move(a.result);
    changed = true;
    if (!e.waiting.empty())  // (with what they are for: the entry may be gone when their turn comes)
      (void)ctx_.applyFromBackground([waiting = std::exchange(e.waiting, {}),
                                      r = e.failed ? nullptr : std::make_shared<const SampleAnalysisResult>(e.result)] {
        for (const Callback& fn : waiting) fn(r.get());
      });
  }
  if (changed) {
    ++revision_;
    ctx_.sampleAnalysisChanged();
  }
}

void SampleAnalysis::samplesResolved() {
  std::vector<doc::SampleId> again;  // somebody waits for them: the file as it is now is analysed
  for (auto it = entries_.begin(); it != entries_.end();) {
    const doc::SampleId id{it->first};
    Entry& e = it->second;
    const bool samePath = ctx_.samplePath(id) == e.path;
    const uint64_t hash = hashOf(ctx_, id);
    if (e.waiting.empty() && (!samePath || hash != e.hash)) {
      it = entries_.erase(it);
      ++revision_;
      continue;
    }
    if (samePath && hash != e.hash) {
      e.hash = hash;
      again.push_back(id);
    }
    ++it;
  }
  for (const doc::SampleId id : again)  // (may answer at once, and what is told may ask for others)
    if (const auto it = entries_.find(id.value); it != entries_.end()) request(id, it->second);
}

void SampleAnalysis::clear() {
  entries_.clear();
  ++generation_;
  ++revision_;
}

void SampleAnalysis::waitIdle() {
  if (worker_) worker_->waitIdle();
  drain();
}

}  // namespace pq::views
