// T5.4: audio clips through the playback link (pq/app/project_link.h "Audio clips"): the sample pool and its loader,
// the audio sequence images, prefetch and the disk indicator. T6.3: the warp modes (markers → engine::WarpSegments,
// Beats / Tones / Texture settings) and the transient analysis Beats slices at (on the loader thread, cached by content
// hash in <project>/cache/analysis and in memory: media::loadOrDetectTransients).
#include <algorithm>
#include <bit>
#include <chrono>
#include <optional>
#include <utility>
#include <cmath>
#include <filesystem>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>

#include "pq/core/file_io.h"
#include "pq/app/project_link.h"
#include "pq/document/lanes.h"
#include "pq/dsp/conv_irs.h"
#include "pq/dsp/convolve.h"
#include "pq/dsp/imager.h"
#include "pq/dsp/resample.h"
#include "pq/meta/convolver.h"
#include "pq/meta/imager.h"
#include "pq/engine/clip_player.h"
#include "pq/media/transients.h"
#include "pq/views/file_probes.h"

namespace pq::app {

namespace {

constexpr uint32_t kNone = 0xFFFFFFFFu;
// T6.3: a loader job (mipQueue_) with this bit analyses the sample's transients instead of building mips (the link's
// declaration is shared with other lanes, so the job kind travels in the levels word).
constexpr uint32_t kTransientJob = 0x80000000u;
// AQ.19: ... with this bit makes the sample's copy at the engine's rate (the low bits: the rate).
constexpr uint32_t kRateJob = 0x40000000u;
// TB.8: ... with this bit brings a demoted sample back into memory.
constexpr uint32_t kResidentJob = 0x20000000u;
// ... with this bit makes a copy only where there is free room for it.
constexpr uint32_t kNoEvictJob = 0x10000000u;
constexpr uint32_t kJobKind = kTransientJob | kRateJob | kResidentJob | kNoEvictJob;

// Every active audio track with its path (main tree; deactivated groups hide their members).
template <class F>
void forEachAudio(const doc::Project& p, F&& f) {
  struct Walk {
    F& f;
    void operator()(const std::vector<doc::TrackPtr>& list, doc::TrackPath path) {
      for (uint32_t i = 0; i < list.size(); ++i) {
        const doc::Track& t = *list[i];
        if (!t.active || path.depth >= doc::kMaxTrackDepth) continue;
        doc::TrackPath here = path;
        here.index[here.depth++] = i;
        if (t.kind == doc::TrackKind::Audio) f(here, t);
        if (t.kind == doc::TrackKind::Group) (*this)(t.children, here);
      }
    }
  } walk{f};
  walk(p.tracks, doc::TrackPath{});
}

double nowSeconds() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Offline renders: a streamed read waits for the disk thread (deterministic whatever the disk).
void waitFill(void* user, media::StreamId id, int64_t frames) {
  (void)static_cast<media::SamplePool*>(user)->waitFilled(id, frames);
}

// Field by field (doc::AudioClipDesc's defaulted == needs one on pq::ContentLoop, which core does not declare).
bool sameClip(const doc::AudioClipDesc& a, const doc::AudioClipDesc& b) {
  return a.id == b.id && a.sample == b.sample && a.start == b.start && a.length == b.length && a.warp == b.warp &&
         a.reverse == b.reverse && a.playable == b.playable && a.declick == b.declick && a.startSeconds == b.startSeconds &&
         a.seconds == b.seconds && a.contentStartFrame == b.contentStartFrame && a.speed == b.speed &&
         a.rateRatio == b.rateRatio && a.contentStart == b.contentStart && a.loop.enabled == b.loop.enabled &&
         a.loop.start == b.loop.start && a.loop.end == b.loop.end && a.framesPerTick == b.framesPerTick &&
         a.gain == b.gain && a.fadeIn == b.fadeIn && a.fadeOut == b.fadeOut && a.fadeInCurve == b.fadeInCurve &&
         a.fadeOutCurve == b.fadeOutCurve && a.crossfadeIn == b.crossfadeIn && a.cutEnd == b.cutEnd &&
         a.markers == b.markers && a.pitchRatio == b.pitchRatio && a.warpParams == b.warpParams;
}

// The analysis cache directory of each queued transient job (by content hash): set on the UI thread when the job is
// queued, taken by the loader.
std::mutex gAnalysisDirsMutex;
std::unordered_map<uint64_t, std::filesystem::path> gAnalysisDirs;

void putAnalysisDir(uint64_t hash, std::filesystem::path dir) {
  std::lock_guard lock(gAnalysisDirsMutex);
  gAnalysisDirs[hash] = std::move(dir);
}

std::filesystem::path takeAnalysisDir(uint64_t hash) {
  std::lock_guard lock(gAnalysisDirsMutex);
  const auto it = gAnalysisDirs.find(hash);
  if (it == gAnalysisDirs.end()) return {};
  std::filesystem::path d = std::move(it->second);
  gAnalysisDirs.erase(it);
  return d;
}

// What is known of the onsets of a sample's file as it was loaded (null: not analysed yet).
media::TransientsPtr knownTransients(const media::PooledSample& s) {
  return media::transientCache().find(s.contentHash(), s.view().frames, s.info().identity.mtime);
}

// Beats with granulation 0 slices at the sample's transients.
bool wantsTransients(const doc::AudioClipDesc& d) {
  return d.warp == doc::AudioWarp::Beats && d.warpParams.beatsGranulation == 0;
}

bool sameKey(const std::vector<std::pair<uint32_t, doc::AudioTrackDesc>>& a,
             const std::vector<std::pair<uint32_t, doc::AudioTrackDesc>>& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (a[i].first != b[i].first || a[i].second.id != b[i].second.id ||
        a[i].second.clips.size() != b[i].second.clips.size())
      return false;
    for (size_t k = 0; k < a[i].second.clips.size(); ++k)
      if (!sameClip(a[i].second.clips[k], b[i].second.clips[k])) return false;
  }
  return true;
}

engine::AudioClipDesc toEngine(const doc::AudioClipDesc& d, uint32_t sample, bool playable,
                               std::span<const double> transients = {}) {
  engine::AudioClipDesc c;
  c.id = d.id.value;
  c.sample = sample;
  c.start = d.start;
  c.length = d.length;
  c.warp = d.warp;  // (dsp::AudioWarp: one enum)
  c.reverse = d.reverse;
  c.playable = playable;
  c.declick = d.declick;  // FZ.x-fix: a render clip (AudioClip::noEdgeFade)
  c.contentStartFrame = d.contentStartFrame;
  c.speed = d.speed;
  c.contentStart = d.contentStart;
  c.loop = d.loop;
  c.framesPerTick = d.framesPerTick;
  // T6.3: the warp markers as the law's segments (doc::warpFrameAt: a lone marker at framesPerTick through it; else
  // between neighbours, the first and last segments extended).
  const std::vector<doc::WarpMarker>& m = d.markers;
  const auto markers = static_cast<uint32_t>(m.size());
  if (markers != 0)
    for (uint32_t k = 0; k < dsp::warpMarkerSegs(markers); ++k) {
      const dsp::WarpSeg g = dsp::warpMarkerSeg(markers, k, d.framesPerTick, [&](uint32_t i) {
        return std::pair<double, double>(static_cast<double>(m[i].content), m[i].sourceFrame);
      });
      c.segments.push_back({m[k].content, g.f0, g.slope});
    }
  c.stretch.pitchRatio = d.pitchRatio;
  c.stretch.granulation = d.warpParams.beatsGranulation;
  c.stretch.sliceLoop = d.warpParams.beatsLoop;
  c.stretch.envelope = d.warpParams.beatsEnvelope;
  c.stretch.grainSeconds = static_cast<double>(d.warpParams.grainSizeMs) / 1000.0;
  c.stretch.flux = d.warp == doc::AudioWarp::Texture ? d.warpParams.flux : 0.0f;
  c.stretch.seed = d.id.value;
  c.stretch.formants = d.warpParams.formants;          // T6.5 Complex Pro
  c.stretch.formantEnvelope = d.warpParams.envelope;
  c.transients = transients;
  c.gain = d.gain;
  c.fadeIn = d.fadeIn;
  c.fadeOut = d.fadeOut;
  c.fadeInCurve = d.fadeInCurve;
  c.fadeOutCurve = d.fadeOutCurve;
  c.crossfadeIn = d.crossfadeIn;
  c.cutEnd = d.cutEnd;
  return c;
}

}  // namespace

uint64_t ProjectLink::diskUnderruns() const { return pool_ != nullptr ? pool_->stats().underruns : 0; }

uint64_t ProjectLink::stretchFallbacks() const {
  return engine_ != nullptr ? engine_->timeline().clipPlayer().stretchFallbacksShared() : 0;
}

void ProjectLink::setUiPoster(std::function<void(std::function<void()>)> post) {
  std::lock_guard lock(loadMutex_);
  post_ = std::move(post);
}

std::string ProjectLink::samplePathOf(const doc::Project& p, doc::SampleId id) {
  if (ctx_ != nullptr) return ctx_->samplePath(id);
  if (resolvedFor_ != p.samples.get()) {
    resolved_ = doc::resolveSamples(p, doc::SampleSearch{cfg_.projectDir, {}});
    resolvedFor_ = p.samples.get();
  }
  for (const doc::SampleResolution& r : resolved_)
    if (r.id == id) return r.path;
  return {};
}

void ProjectLink::requestLoad(const std::string& path, bool check) {
  {
    std::lock_guard lock(loadMutex_);
    const auto [it, fresh] = loaded_.try_emplace(path);
    if (!fresh) {
      if (!check || !it->second.done || it->second.again) return;
      it->second.again = true;
    }
    loadQueue_.push_back(path);
    ++loadsPending_;
  }
  loadCv_.notify_all();
}

bool ProjectLink::sampleLoadFinished(const std::string& path) const {
  std::lock_guard lock(loadMutex_);
  const auto it = loaded_.find(path);
  return it != loaded_.end() && it->second.done;
}

void ProjectLink::requestMips(const media::SampleRef& s, uint32_t levels) {
  {
    std::lock_guard lock(loadMutex_);
    for (const auto& [q, l] : mipQueue_)
      if (q == s && (l & kJobKind) == (levels & kJobKind) &&
          ((levels & kRateJob) != 0 ? l == levels : (l & ~kJobKind) >= (levels & ~kJobKind)))
        return;
    mipQueue_.emplace_back(s, levels);
    ++loadsPending_;
  }
  loadCv_.notify_all();
}

namespace {
// BR22.M: what a load throws (a path no code page holds, no memory) is that file's error, not the end of the app.
template <class F>
auto loaderCall(F&& f) noexcept -> decltype(f()) {
  try {
    return f();
  } catch (const std::exception& e) {
    return Error{ErrorCode::Io, e.what(), {}};
  } catch (...) {
    return Error{ErrorCode::Io, "unknown error", {}};
  }
}
}  // namespace

void ProjectLink::loaderMain() {
  for (;;) {
    std::string path;
    media::SampleRef mipSample;
    uint32_t mipLevels = 0;
    {
      std::unique_lock lock(loadMutex_);
      loadCv_.wait(lock, [&] { return loaderQuit_ || !loadQueue_.empty() || !mipQueue_.empty() || !pinQueue_.empty(); });
      if (loaderQuit_) return;
      if (!pinQueue_.empty()) {  // SM.2: a Sampler's sample, fully resident with its mips (OPT F4: a reverb's without)
        PinJob pj = std::move(pinQueue_.front());
        pinQueue_.pop_front();
        lock.unlock();
        auto r = loaderCall([&] { return pool_->pin(pj.sample, pj.levels); });  // may decode the whole file (a streamed one) and builds the mips
        std::function<void(std::function<void()>)> post;
        media::PinRef before;  // (the one without the copies: outside loadMutex_, unpinning takes the pool's lock)
        {
          std::lock_guard l2(loadMutex_);
          const auto it = loaded_.find(pj.path);  // (OPT I9: let go of meanwhile: not made anew)
          if (it != loaded_.end() && it->second.ref == pj.sample) {  // (else loaded again meanwhile: refreshMetaSamples asks for a pin on what is there now)
            LoadedSample& e = it->second;
            e.pinDone = true;
            e.pinLevels = pj.levels;
            before = std::move(e.pin);
            e.pin.reset();
            if (r.ok()) e.pin = std::move(r.value());
            else e.pinError = r.error().message;
          }
          --loadsPending_;
          post = post_;
        }
        before.reset();
        pj.sample.reset();
        samplesArrived_.store(true, std::memory_order_release);
        loadCv_.notify_all();
        if (post) post([alive = std::weak_ptr<int>(alive_), this] {
          if (alive.lock()) takeLoadedSamples();
        });
        continue;
      }
      if (!loadQueue_.empty()) {
        path = std::move(loadQueue_.front());
        loadQueue_.pop_front();
      } else {
        mipSample = std::move(mipQueue_.front().first);
        mipLevels = mipQueue_.front().second;
        mipQueue_.pop_front();
      }
    }
    if (mipSample != nullptr && (mipLevels & kTransientJob) != 0) {  // T6.3: transients, then a republish
      std::optional<media::SamplePool::Reading> reading(std::in_place, *pool_);  // TB.8
      media::TransientRequest tr;
      tr.path = mipSample->path();
      tr.contentHash = mipSample->contentHash();
      tr.frames = mipSample->view().frames;
      tr.mtime = mipSample->info().identity.mtime;
      const media::SampleView view = mipSample->view();
      if (!view.streamed()) tr.resident = &view;
      tr.cacheDir = takeAnalysisDir(tr.contentHash);
      if (!loaderCall([&] { return media::loadOrDetectTransients(tr); })) {  // a failure leaves the Beats clip on its 1/16 grid (not retried)
        auto none = std::make_shared<media::Transients>();
        none->contentHash = tr.contentHash;
        none->frames = tr.frames;
        none->mtime = tr.mtime;
        media::transientCache().put(std::move(none));
      }
      reading.reset();
      mipSample.reset();
      std::function<void(std::function<void()>)> post;
      {
        std::lock_guard lock(loadMutex_);
        --loadsPending_;
        post = post_;
      }
      samplesArrived_.store(true, std::memory_order_release);
      loadCv_.notify_all();
      if (post) post([alive = std::weak_ptr<int>(alive_), this] {
        if (alive.lock()) takeLoadedSamples();
      });
      continue;
    }
    if (mipSample != nullptr) {  // no republish: the player reads PooledSample::mips() / atRate() itself
      (void)loaderCall([&]() -> Status {
        const uint32_t what = mipLevels & ~kJobKind;
        const bool evict = (mipLevels & kNoEvictJob) == 0;
        const bool built = (mipLevels & kResidentJob) != 0 ? pool_->promote(*mipSample)
                           : (mipLevels & kRateJob) != 0   ? pool_->buildAtRate(*mipSample, what, evict)
                                                           : pool_->buildMips(*mipSample, what, evict);
        if (!built) return Error{ErrorCode::Io, "mips", {}};
        return Ok{};
      });
      mipSample.reset();
      {
        std::lock_guard lock(loadMutex_);
        --loadsPending_;
      }
      loadCv_.notify_all();
      continue;
    }
    media::SampleRef have;  // BR25: loaded before; again only when something has written to the file since
    {
      std::lock_guard lock(loadMutex_);
      if (const auto l = loaded_.find(path); l != loaded_.end()) have = l->second.ref;
    }
    if (have != nullptr) {
      const media::FileIdentity& id = have->info().identity;
      const std::optional<FileStamp> now = fileStamp(pathFromUtf8(path));
      if (!now || *now != FileStamp{id.size, id.mtime}) have.reset();
    }
    auto r = have != nullptr ? Result<media::SampleRef>(have)
                             : loaderCall([&] { return pool_->load(pathFromUtf8(path)); });  // probe + decode (or head + stream source): may take a while
    std::function<void(std::function<void()>)> post;
    media::PinRef unpin;  // (outside loadMutex_: it takes the pool's lock)
    media::SampleRef old;
    {
      std::lock_guard lock(loadMutex_);
      if (const auto it = loaded_.find(path); it != loaded_.end()) {  // (OPT I9: let go of meanwhile, a superseded render: not made anew)
        LoadedSample& e = it->second;
        e.done = true;
        e.again = false;
        if (r.ok() && e.ref != r.value()) {
          samplesGone_.push_back(path);
          unpin = std::move(e.pin);
          e.pin.reset();
          e.pinAsked = e.pinDone = false;
          e.pinLevels = 0;
          e.pinError.clear();
          old = std::exchange(e.ref, std::move(r.value()));
          e.error.clear();
        } else if (!r.ok() && e.ref == nullptr) {  // (one that cannot be loaded again plays as it was)
          e.error = r.error().message;
        }
      }
      loadsDone_.emplace_back(path, r.ok() ? std::string() : r.error().message);
      --loadsPending_;
      post = post_;
    }
    have.reset();
    old.reset();
    unpin.reset();
    samplesArrived_.store(true, std::memory_order_release);
    loadCv_.notify_all();
    if (post) post([alive = std::weak_ptr<int>(alive_), this] {
      if (alive.lock()) takeLoadedSamples();
    });
  }
}

void ProjectLink::takeLoadedSamples() {
  if (sampleRefreshDue_.load(std::memory_order_acquire) && current_) refreshMetaSamples();  // SM.2 (a compile's)
  if (!samplesArrived_.exchange(false, std::memory_order_acq_rel) || !current_) return;
  std::vector<std::pair<std::string, std::string>> done;
  std::vector<std::string> gone;
  {
    std::lock_guard lock(loadMutex_);
    done.swap(loadsDone_);
    gone.swap(samplesGone_);
    for (const auto& [path, e] : loaded_) {
      if (!e.done || e.error.empty()) continue;
      setError("Could not load " + path + ": " + e.error);
    }
  }
  if (!gone.empty()) {  // BR25: the Samplers that play them: published again
    std::lock_guard lock(mutex_);
    for (MetaSlot& m : metaSlots_)
      if (std::find(gone.begin(), gone.end(), m.samplePath) != gone.end()) m.samplePublished = false;
  }
  tellSamplesRead(done);
  publishAudio(*current_);
  refreshMetaSamples();  // SM.2: the loads and pins a Sampler waited for
}

// BR25: the loader has every file the song plays in its hands: what is in them goes into the song's entries (a file that
// has changed since the song was saved), with no other read. One that cannot be loaded any more plays as it was, and says so.
void ProjectLink::tellSamplesRead(std::span<const std::pair<std::string, std::string>> done) {
  if (ctx_ == nullptr || done.empty()) return;
  std::vector<views::ProbedFile> files;
  files.reserve(done.size());
  std::string failed;
  {
    std::lock_guard lock(loadMutex_);
    for (const auto& [path, why] : done) {
      const auto l = loaded_.find(path);
      if (l == loaded_.end() || l->second.ref == nullptr || l->second.again) continue;  // (again: told when it has been looked at)
      if (!why.empty()) {
        failed = utf8Of(pathFromUtf8(path).filename()) + " has changed on disk but cannot be loaded: the song plays what was in it before (" + why + ")";
        continue;
      }
      const media::SampleInfo& info = l->second.ref->info();
      views::ProbedFile f;
      f.absPath = path;
      f.kind = views::ProbedFile::Kind::Audio;
      f.state = views::ProbedFile::State::Ready;
      f.frames = static_cast<int64_t>(info.frames);
      f.rate = static_cast<double>(info.sampleRate);
      f.channels = info.channels;
      f.size = info.identity.size;
      f.mtime = info.identity.mtime;
      f.contentHash = l->second.ref->contentHash();
      files.push_back(std::move(f));
    }
  }
  ctx_->sampleFilesRead(files);
  if (failed.empty()) return;
  ctx_->setStatus(failed);
  setError(std::move(failed));
}

void ProjectLink::scheduleSampleRefresh() {
  sampleRefreshDue_.store(true, std::memory_order_release);
  if (!cfg_.compileThread) {  // the compiles run on the UI thread: now
    if (current_) refreshMetaSamples();
    return;
  }
  std::function<void(std::function<void()>)> post;
  {
    std::lock_guard lock(loadMutex_);
    post = post_;
  }
  // (No poster: the next takeLoadedSamples / waitForSamples on the UI thread does it.)
  if (post) post([alive = std::weak_ptr<int>(alive_), this] {
    if (alive.lock()) takeLoadedSamples();
  });
}

void ProjectLink::refreshMetaSamples() {
  sampleRefreshDue_.store(false, std::memory_order_release);
  if (!current_) return;
  ++stats_.sampleRefreshes;
  const doc::Project& p = *current_;
  struct Want {
    uint32_t id = 0;
    std::shared_ptr<dsp::SampleSlot> slot;
    meta::SampleBinding binding;
    std::string path;
    bool convolve = false;  // CV.1
    uint8_t imager = 0;     // SI.1
    doc::DeviceId device;   // CV.2: whose IR summary
  };
  std::vector<Want> wants;
  {
    std::lock_guard lock(mutex_);
    for (const auto& [key, id] : metaIds_) {
      const MetaSlot& m = metaSlots_[id];
      if (!m.live || m.kind != meta::ResourceKind::Sample || !m.sample || m.type == nullptr || m.type->sampleBinding == nullptr)
        continue;
      const doc::Device* d = deviceAt(p, m.device).device;  // OPT I10: (UI thread)
      if (d == nullptr) continue;  // gone in the newest snapshot; the next compile frees the slot
      // SL.5: a lane instance's own record (doc::metaLaneData) — a data edit of one lane re-prepares that lane only
      // (the others' bindings are unchanged: `same` below).
      const meta::DataPtr data = doc::metaLaneData(*m.type, d->metaAt(m.path), m.instance, m.lanes);
      Want w;
      w.id = id;
      w.slot = m.sample;
      w.binding = m.type->sampleBinding(data.get(), m.index);
      w.convolve = m.convolve;
      w.imager = m.imager;
      w.device = m.device;
      wants.push_back(std::move(w));
    }
  }
  for (Want& w : wants)
    if (w.binding.sample != 0) w.path = samplePathOf(p, doc::SampleId{w.binding.sample});
  // Pins nobody wants any more are dropped (published entries keep theirs until they are retired).
  std::vector<media::PinRef> dropped;
  {
    std::lock_guard lock(loadMutex_);
    for (auto& [path, e] : loaded_)
      if (e.pinAsked && e.pinDone &&
          std::none_of(wants.begin(), wants.end(), [&](const Want& w) { return w.path == path; })) {
        dropped.push_back(std::move(e.pin));
        e.pin.reset();
        e.pinAsked = e.pinDone = false;
        e.pinLevels = 0;
        e.pinError.clear();
      }
  }
  dropped.clear();  // (unpins outside loadMutex_: it takes the pool's lock)
  for (const Want& w : wants) {
    bool same = false;
    {
      std::lock_guard lock(mutex_);
      const MetaSlot& m = metaSlots_[w.id];
      same = m.sample == w.slot && m.samplePublished && m.samplePath == w.path && m.binding == w.binding &&
             m.sampleRate == cfg_.sampleRate && m.imager == w.imager;
    }
    if (same) continue;
    media::PinRef pin;
    bool ready = w.path.empty();  // nothing (or a missing file): silence
    if (!w.path.empty() && pool_ != nullptr) {
      media::SampleRef ref;
      bool known = false, askPin = false;
      std::string err;
      // OPT F4: a reverb reads the file as it is, the reduced copies (+87.5 %) are for notes played fast. A Sampler that comes to
      // the reverb's file has it pinned once more, with them.
      const uint32_t levels = w.convolve ? 0u : dsp::kMaxMipLevels;
      {
        std::lock_guard lock(loadMutex_);
        const auto l = loaded_.find(w.path);
        known = l != loaded_.end();
        if (known && l->second.done) {
          if (!l->second.error.empty()) {
            ready = true;  // could not load (the status line says so): silence
          } else if (l->second.pinDone && l->second.pinLevels >= levels) {
            pin = l->second.pin;
            err = l->second.pinError;
            ready = true;
          } else if (!l->second.pinAsked || l->second.pinDone) {
            l->second.pinAsked = true;
            l->second.pinDone = false;  // (the pin there is stays until the new one is in its place)
            ref = l->second.ref;
            askPin = ref != nullptr;
          }
        }
        if (askPin) {
          pinQueue_.push_back(PinJob{w.path, ref, levels});
          ++loadsPending_;
        }
      }
      if (!known) requestLoad(w.path);
      if (askPin) loadCv_.notify_all();
      if (!err.empty()) setError(err);  // e.g. longer than 10 minutes: refused, silent
    }
    if (!ready) continue;  // published once its load / pin arrives (takeLoadedSamples)
    dsp::SampleSource src;
    if (pin != nullptr && !pin->sample()->view().streamed() && pin->sample()->view().frames > 0) {
      const media::SampleView v = pin->sample()->view();
      src.owner = pin;  // the entry keeps the sample pinned (and alive) until it is retired
      src.channels = v.channels;
      src.fileRate = v.sampleRate;
      src.level[0] = {{v.data[0], v.channels > 1 ? v.data[1] : v.data[0]}, static_cast<int32_t>(v.frames)};
      if (const media::SampleMips* mips = pin->sample()->mips(); mips != nullptr) {
        src.levels = std::min(mips->levels, dsp::kMaxMipLevels);
        for (uint32_t l = 1; l <= src.levels; ++l) {
          const media::SampleView& mv = mips->level[l - 1];
          src.level[l] = {{mv.data[0], mv.channels > 1 ? mv.data[1] : mv.data[0]}, static_cast<int32_t>(mv.frames)};
        }
      }
      src.slices = w.binding.slices;
      src.markers = w.binding.markers;
      src.harmonics = w.binding.harmonics;
    }
    // CV.1: a Convolution Reverb's engine, from the sample (none: the built-in IR; a file that could not load: silence)
    // and the prep params. BR.X: prepared by the IR prep job (off this thread), which holds the sample's pin.
    ConvJob job;
    if (w.convolve) {
      job.meta = w.id;
      job.slot = w.slot;
      job.engineRate = job.rate = cfg_.sampleRate;
      job.prep = meta::convolverPrepOf(w.binding.prep);
      job.key = meta::convolverIrKey(w.binding);
      job.device = w.device.value;
      // SI.1: a Stereo Imager's L / R FIR pair instead: designed by the same job from the curve in the binding (no
      // sample, no summary).
      job.imager = w.imager;
      if (w.imager != 0) job.curve = w.binding.prep;
      if (w.imager != 0) {
        // (nothing of the slot's sample)
      } else if (src.level[0].ch[0] != nullptr && src.level[0].length > 0) {
        job.owner = src.owner;
        job.ch[0] = src.level[0].ch[0];
        job.ch[1] = src.level[0].ch[1];
        job.channels = std::min(src.channels, 2u);
        job.frames = static_cast<uint32_t>(src.level[0].length);
        job.rate = src.fileRate;
      } else if (w.binding.sample == 0) {  // the built-in IR, through the same prep
        job.builtin = meta::convolverBuiltinOf(w.binding.prep);
      }
    }
    if (Status st = w.slot->publish(std::move(src), cfg_.sampleRate, sampleReclaimer_); !st.ok())
      setError(st.error().message);
    if (w.convolve) submitConvJob(std::move(job));
    uint32_t lanes = 0;
    {
      std::lock_guard lock(mutex_);
      MetaSlot& m = metaSlots_[w.id];
      if (m.sample != w.slot) continue;
      m.samplePath = w.path;
      m.binding = w.binding;
      m.sampleRate = cfg_.sampleRate;
      m.samplePublished = m.imager == w.imager;  // (SI.1: a compile changed the mode meanwhile: designed again)
      lanes = m.stretchLanes;
    }
    ensureStretch(*w.slot, lanes);  // SM.5: the stretchers follow the published sample's channels
  }
  unswept_.clear();
  for (Want& w : wants) unswept_.emplace_back(std::move(w.slot), w.convolve);
  sweepMetaSamples();
}

// Replaced samples no note plays any more; an engine that waits for the fade before it (SampleSlot::sweep). OPT I10: at every edit, but
// only where there may be some: a slot that convolves is always asked (its engines come from the IR prep job, whenever that is done).
void ProjectLink::sweepMetaSamples() {
  if (unswept_.empty()) return;
  std::erase_if(unswept_, [&](const auto& s) {
    s.first->sweep(sampleReclaimer_);
    return !s.second && s.first->entries() <= 1;
  });
  sampleReclaimer_.collect();
}


// CV.2: built-in IR `k` at `rate` (the IR prep job).
std::shared_ptr<const dsp::ConvIr> ProjectLink::convBuiltin(dsp::ConvBuiltin k, double rate) {
  std::lock_guard lock(convBuiltinMutex_);
  if (convBuiltinRate_ != rate) {
    convBuiltins_ = {};
    convBuiltinRate_ = rate;
  }
  auto& slot = convBuiltins_[static_cast<size_t>(dsp::convBuiltinOf(static_cast<double>(k))) - 1];
  if (!slot) slot = std::make_shared<const dsp::ConvIr>(dsp::builtinIr(k, rate));
  return slot;
}

// ---- BR.X: the IR prep job ----------------------------------------------------------------------------------------

void ProjectLink::submitConvJob(ConvJob job) {
  if (!cfg_.compileThread) {  // tests, export: at once, on the caller (a render reads the same frames whatever the timing)
    runConvJob(job);
    {
      std::lock_guard lock(convMutex_);
      ++convRuns_;
    }
    return;
  }
  {
    std::lock_guard lock(convMutex_);
    auto it = std::find_if(convJobs_.begin(), convJobs_.end(), [&](const ConvJob& j) { return j.slot == job.slot; });
    if (it != convJobs_.end()) *it = std::move(job);  // latest wins: the waiting one is never prepared
    else convJobs_.push_back(std::move(job));
  }
  convCv_.notify_all();
}

dsp::ConvIrEnvelope ProjectLink::convEnvelope(const float* const* ch, uint32_t channels, uint32_t frames, double rate,
                                              const std::shared_ptr<const void>& owner) {
  // The source's envelope does not depend on the prep params: a prep edit finds it here (keyed by the data, valid
  // while its owner lives, so the memory cannot have been reused).
  for (auto it = convEnv_.begin(); it != convEnv_.end(); ++it)
    if (it->data == ch[0] && it->channels == channels && it->frames == frames && it->rate == rate &&
        !it->owner.expired() && it->owner.lock() == owner) {
      ConvEnvCache hit = std::move(*it);
      convEnv_.erase(it);
      convEnv_.push_back(std::move(hit));
      return convEnv_.back().env;
    }
  ConvEnvCache e;
  e.owner = owner;
  e.data = ch[0];
  e.channels = channels;
  e.frames = frames;
  e.rate = rate;
  e.env = dsp::convIrEnvelope(ch, channels, frames, rate);
  constexpr size_t kKept = 8;
  std::erase_if(convEnv_, [](const ConvEnvCache& c) { return c.owner.expired(); });
  if (convEnv_.size() >= kKept) convEnv_.erase(convEnv_.begin());
  convEnv_.push_back(std::move(e));
  return convEnv_.back().env;
}

void ProjectLink::runConvJob(const ConvJob& job) {
  // SL.3: the kernel some engine already reads for the same source and prep (ConvKernelCache), or null.
  std::erase_if(convKernels_, [](const ConvKernelCache& c) { return c.kernel.expired() && c.family.expired(); });
  auto cached = [&](const ConvKernelCache& want, const std::shared_ptr<const void>& owner) -> const ConvKernelCache* {
    for (const ConvKernelCache& c : convKernels_)
      if (c.key == want.key && c.imager == want.imager && c.engineRate == want.engineRate && c.data == want.data &&
          c.channels == want.channels && c.frames == want.frames && c.rate == want.rate && c.owned == (owner != nullptr) &&
          (owner == nullptr || c.owner.lock() == owner))
        return &c;
    return nullptr;
  };
  if (job.imager != 0) {
    // SI.1: the pair comes in after a warm-up (its history; Linear: its delay too) under a linear fade; a change that
    // arrives during a swap waits on the slot, the newest only (SampleSlot::setConvolver).
    ConvKernelCache want;
    want.imager = job.imager;
    want.engineRate = job.engineRate;
    want.key = 0xcbf29ce484222325ull;  // FNV-1a over the curve vector's bits
    for (const float v : job.curve) want.key = (want.key ^ std::bit_cast<uint32_t>(v)) * 0x100000001b3ull;
    // BR.AA: the family over Scale (the engine's runtime `scale` picks its position; no re-design when it moves).
    std::shared_ptr<const dsp::ConvFamily> family;
    uint32_t latency = 0;
    if (const ConvKernelCache* hit = cached(want, nullptr)) {
      family = hit->family.lock();
      latency = hit->latency;
    }
    if (!family) {
      const dsp::ImagerMode mode = job.imager == 2 ? dsp::ImagerMode::Minimum : dsp::ImagerMode::Linear;
      dsp::ImagerFamily design = dsp::designImagerFamily(meta::imagerCurveOf(job.curve), mode, job.engineRate);
      family = std::move(design.family);
      latency = design.latency;
      want.family = family;
      want.latency = latency;
      convKernels_.push_back(std::move(want));
    }
    auto engine = dsp::ConvEngine::build(std::move(family));
    engine->setSwap(latency + dsp::kImagerWarmFrames, dsp::kImagerFadeFrames, true);
    job.slot->setConvolver(std::move(engine), sampleReclaimer_);
    if (cfg_.compileThread && job.slot->convolverPending() &&
        std::find(convWaiting_.begin(), convWaiting_.end(), job.slot) == convWaiting_.end())
      convWaiting_.push_back(job.slot);
    return;
  }
  const float* ch[2] = {job.ch[0], job.ch[1]};
  uint32_t channels = job.channels, frames = job.frames;
  double rate = job.rate;
  std::shared_ptr<const void> owner = job.owner;
  if (job.builtin != dsp::ConvBuiltin{}) {  // generated once per engine rate and kept; held while its channels are read
    auto builtin = convBuiltin(job.builtin, job.engineRate);
    ch[0] = builtin->ch[0].data();
    ch[1] = builtin->ch[1].data();
    channels = builtin->channels;
    frames = builtin->frames();
    rate = job.engineRate;
    owner = std::move(builtin);
  }
  ConvKernelCache want;
  want.key = job.key;
  want.engineRate = job.engineRate;
  want.data = channels > 0 ? ch[0] : nullptr;
  want.channels = channels;
  want.frames = channels > 0 ? frames : 0u;
  want.rate = channels > 0 ? rate : 0.0;
  std::shared_ptr<const dsp::ConvKernel> kernel;
  std::shared_ptr<const dsp::ConvIrSummary> summary;
  if (const ConvKernelCache* hit = cached(want, channels > 0 ? owner : nullptr)) {
    kernel = hit->kernel.lock();
    summary = hit->summary;
  }
  if (!kernel) {
    dsp::ConvIr ir;
    if (channels > 0) ir = dsp::prepareIr(ch, channels, frames, rate, job.engineRate, job.prep);
    const dsp::ConvIrEnvelope env = channels > 0 ? convEnvelope(ch, channels, frames, rate, owner) : dsp::ConvIrEnvelope{};
    summary = std::make_shared<const dsp::ConvIrSummary>(dsp::summariseIr(env, ir, job.key));
    kernel = dsp::ConvKernel::build(ir);
    want.kernel = kernel;
    want.summary = summary;
    if (channels > 0 && owner != nullptr) {
      want.owner = owner;
      want.owned = true;
    }
    convKernels_.push_back(std::move(want));
  }
  {  // kept only while the instance lives (a device deleted meanwhile has its summary dropped: syncMetaSlots)
    std::lock_guard lock(mutex_);
    const MetaSlot& m = metaSlots_[job.meta];
    if (m.live && m.sample == job.slot) {
      std::lock_guard l2(convIrMutex_);
      convIr_[job.device] = std::move(summary);
    }
  }
  job.slot->setConvolver(dsp::ConvEngine::build(std::move(kernel)), sampleReclaimer_);
  if (cfg_.compileThread && job.slot->convolverPending() &&  // (without the thread: the next refresh sweeps)
      std::find(convWaiting_.begin(), convWaiting_.end(), job.slot) == convWaiting_.end())
    convWaiting_.push_back(job.slot);
}

void ProjectLink::convMain() {
  // Between jobs, while an engine waits for a fade: sweep its slot every few ms (a fade is 2048 frames), backing off
  // when nothing moves (a unit asleep, the audio stopped) to a few sweeps a second.
  auto delay = std::chrono::milliseconds(5);
  for (;;) {
    ConvJob job;
    bool have = false;
    {
      std::unique_lock lock(convMutex_);
      auto ready = [&] { return convQuit_ || (!convJobs_.empty() && !convHold_); };
      if (!convWaiting_.empty() && !convParked_) convCv_.wait_for(lock, delay, ready);
      else convCv_.wait(lock, [&] { return ready() || (!convWaiting_.empty() && !convParked_); });
      workerWakeups_.fetch_add(1, std::memory_order_relaxed);
      if (convQuit_) return;
      if (!convJobs_.empty() && !convHold_) {
        job = std::move(convJobs_.front());
        convJobs_.erase(convJobs_.begin());
        convBusy_ = true;
        have = true;
      }
    }
    if (have) {
      runConvJob(job);
      job = ConvJob{};  // (the pin goes here, not under the lock)
      delay = std::chrono::milliseconds(5);
    }
    const size_t before = convWaiting_.size();
    std::erase_if(convWaiting_, [&](const std::shared_ptr<dsp::SampleSlot>& slot) {
      slot->sweep(sampleReclaimer_);
      return !slot->convolverPending();
    });
    if (!have && convWaiting_.size() == before) delay = std::min(delay * 2, std::chrono::milliseconds(250));
    sampleReclaimer_.collect();
    {
      std::lock_guard lock(convMutex_);
      if (have) ++convRuns_;
      convBusy_ = false;
    }
    convCv_.notify_all();
  }
}

void ProjectLink::holdIrPrep(bool hold) {
  {
    std::lock_guard lock(convMutex_);
    convHold_ = hold;
  }
  convCv_.notify_all();
}

uint64_t ProjectLink::irPrepsRun() const {
  std::lock_guard lock(convMutex_);
  return convRuns_;
}

ProjectLink::ConvolverMemory ProjectLink::convolverMemory(doc::DeviceId device) const {
  ConvolverMemory out;
  std::vector<const dsp::ConvKernel*> seen;
  std::lock_guard lock(mutex_);
  for (const auto& [key, id] : metaIds_) {
    const MetaSlot& m = metaSlots_[id];
    if (std::get<0>(key) != device.value || !m.live || !m.convolve || !m.sample) continue;
    const dsp::ConvEngine* e = m.sample->convolverView();
    if (e == nullptr) continue;
    ++out.engines;
    out.historyBytes += e->historyBytes();
    const dsp::ConvKernel* k = e->kernel().get();
    if (std::find(seen.begin(), seen.end(), k) != seen.end()) continue;
    seen.push_back(k);
    ++out.kernels;
    out.kernelBytes += k->bytes();
  }
  return out;
}

std::shared_ptr<const dsp::ConvIrSummary> ProjectLink::convolverIr(doc::DeviceId device) const {
  std::lock_guard lock(convIrMutex_);
  const auto it = convIr_.find(device.value);
  return it != convIr_.end() ? it->second : nullptr;
}

bool ProjectLink::waitForSamples(double timeoutSeconds) {
  const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(timeoutSeconds);
  if (current_) refreshMetaSamples();  // SM.2: a Sampler's load / pin asked now, published below
  for (;;) {  // the publish after the loads may ask for mips (and a Sampler's sample a pin): wait for those too
    bool ok = true;
    {
      std::unique_lock lock(loadMutex_);
      ok = loadCv_.wait_until(lock, until, [&] { return loadsPending_ == 0; });
    }
    takeLoadedSamples();
    if (!ok) return false;
    {  // BR.X: the IR prep jobs those publishes submitted
      std::unique_lock lock(convMutex_);
      if (!convCv_.wait_until(lock, until, [&] { return convQuit_ || (convJobs_.empty() && !convBusy_); })) return false;
    }
    std::lock_guard lock(loadMutex_);
    if (loadsPending_ == 0) return true;
  }
}

void ProjectLink::requestCopies(const engine::AudioSequenceImage& image, bool evict) {  // UI thread
  const uint32_t how = evict ? 0 : kNoEvictJob;
  // Q151 item 1: the mip levels each resident sample's fastest clip needs (rates above 2). AQ.19: a copy at the engine's
  // rate of a sample at another one that some clip plays at its own speed.
  std::vector<double> fastest(image.numSamples(), 0.0);
  std::vector<uint8_t> natural(image.numSamples(), 0);
  for (uint32_t slot = 0; slot < image.numSlots(); ++slot)
    for (const engine::AudioSequenceImage::Clip& c : image.clips(slot))
      if (c.sample != engine::AudioSequenceImage::kNoSample) {
        fastest[c.sample] = std::max(fastest[c.sample], c.peakRate);
        if (c.natural) natural[c.sample] = 1;
      }
  const auto rate = static_cast<uint32_t>(std::llround(cfg_.sampleRate));
  for (uint32_t i = 0; i < image.numSamples(); ++i) {
    const media::SampleRef& ref = image.sample(i).pooled;
    if (ref == nullptr) continue;
    if (ref->view().streamed()) {
      if (!pool_->demoted(*ref)) continue;  // a long file: always from the disk
      requestMips(ref, kResidentJob);  // (first in the queue: without room for it the copies below fail at once)
    }
    const uint32_t levels = dsp::mipLevelFor(fastest[i], dsp::kMaxMipLevels);
    const media::SampleMips* have = ref->mips();
    if (levels != 0 && (have == nullptr || have->levels < levels)) requestMips(ref, how | levels);
    const media::SampleAtRate* at = ref->atRate();
    if (natural[i] != 0 && ref->info().sampleRate != rate && (at == nullptr || at->view.sampleRate != rate))
      requestMips(ref, how | kRateJob | rate);
  }
}

// OPT I9: every file a song ever played stayed decoded until its tab was closed: fifty loops tried in a row, 150 MB and more.
// Only one that `loaded_` alone still holds is looked at (what plays, or waits to, holds its own reference: an image, a pin, a
// frozen or sleeping track), so as long as there is none this costs a glance. One that the song names stays, also where
// nothing plays it now (a frozen or inactive track, a take). The rest go after a minute, or at once beyond
// LinkConfig::spareSampleBytes, the oldest first; an undo loads the file again.
void ProjectLink::letGoOfSamples(const doc::Project& p) {  // UI thread, under publishAudio's SamplePool::Reading
  constexpr double kEverySeconds = 2.0, kKeepSeconds = 60.0;
  if (ctx_ != nullptr && ctx_->store().inGesture()) return;  // (a drag may come back to where it was)
  const double now = cfg_.policyClock != nullptr ? cfg_.policyClock() : nowSeconds();
  if (now - samplesLookedAt_ < kEverySeconds) return;
  samplesLookedAt_ = now;
  auto alone = [](const LoadedSample& e) { return e.done && !e.again && e.ref != nullptr && e.ref.use_count() == 1; };
  bool any = false;
  {
    std::lock_guard lock(loadMutex_);
    for (auto& [path, e] : loaded_) {
      if (alone(e)) any = true;
      else e.unnamedSince = -1.0;
    }
  }
  if (!any) return;
  std::vector<uint32_t> ids;
  doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) {
    doc::forEachClipSlot(t, [&](const doc::ClipSlot& s) {
      if (s.audio) ids.push_back(s.audio->sample.value);
    });
  });
  doc::forEachDevice(p, [&](const doc::Device& d, const doc::Track&) { doc::metaSamplesOf(d, ids); });
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  std::set<std::string> named;
  for (const uint32_t id : ids) named.insert(samplePathOf(p, doc::SampleId{id}));
  auto bytesOf = [](const media::PooledSample& s) {
    auto of = [](const media::SampleView& v) { return static_cast<uint64_t>(v.residentFrames) * v.channels * sizeof(float); };
    uint64_t bytes = of(s.view());
    if (const media::SampleMips* m = s.mips(); m != nullptr)
      for (uint32_t l = 0; l < m->levels; ++l) bytes += of(m->level[l]);
    if (const media::SampleAtRate* a = s.atRate(); a != nullptr) bytes += of(a->view);
    return bytes;
  };
  struct Spare {
    double since = 0.0;
    uint64_t bytes = 0;
    std::string path;
  };
  std::vector<Spare> spare;
  uint64_t total = 0;
  std::vector<media::SampleRef> gone;  // (freed outside loadMutex_: it takes the pool's lock)
  {
    std::lock_guard lock(loadMutex_);
    for (auto& [path, e] : loaded_) {
      if (!alone(e)) continue;
      if (named.count(path) != 0) {
        e.unnamedSince = -1.0;
        continue;
      }
      if (e.unnamedSince < 0.0) e.unnamedSince = now;
      spare.push_back(Spare{e.unnamedSince, bytesOf(*e.ref), path});
      total += spare.back().bytes;
    }
    std::sort(spare.begin(), spare.end(), [](const Spare& a, const Spare& b) { return a.since < b.since; });
    for (const Spare& s : spare) {
      if (now - s.since < kKeepSeconds && total <= cfg_.spareSampleBytes) break;  // (nor any after it)
      const auto it = loaded_.find(s.path);
      gone.push_back(std::move(it->second.ref));
      loaded_.erase(it);
      total -= s.bytes;
    }
  }
}

void ProjectLink::publishAudio(const doc::Project& p, bool force) {
  const media::SamplePool::Reading reading(*pool_);  // TB.8 (the samples' formats and copies are looked at below)
  (void)refreshRegionWarps(p);  // GR.9: the tracks' groove warps
  // GR.13: the clips' warps under them (doc::audioClipWarps: a groove moves only a clip's own points), in a pool of
  // their own that the image copies.
  WarpPool clipWarps;
  std::vector<WarpRange> clipRanges;
  std::vector<uint64_t> wkey;  // (slot, clip, range) of every warped clip
  std::vector<engine::AudioTrackDesc> slots;
  std::vector<engine::ClipSample> samples;
  std::vector<const void*> samplesKey;
  std::vector<std::pair<uint32_t, doc::AudioTrackDesc>> key;
  std::unordered_map<uint32_t, AudioCacheEntry> next;
  std::unordered_map<uint32_t, std::string> paths;          // sample id → absolute path ("" = missing)
  std::unordered_map<uint32_t, uint32_t> index;             // sample id → index into `samples` (kNone: not ready)
  auto pathOf = [&](doc::SampleId id) -> const std::string& {
    auto it = paths.find(id.value);
    if (it == paths.end()) it = paths.emplace(id.value, samplePathOf(p, id)).first;
    return it->second;
  };
  doc::AudioLowerOptions lo;
  lo.available = [&](doc::SampleId id) { return !pathOf(id).empty(); };
  // T6.3: the transients Beats clips slice at (kept alive until the build copied them), analysed on the loader.
  std::vector<media::TransientsPtr> transients;
  std::set<uint32_t> asked;
  const std::string& pdir = ctx_ != nullptr ? ctx_->projectDir() : cfg_.projectDir;
  auto transientsOf = [&](uint32_t si) -> std::span<const double> {
    const media::SampleRef& ref = samples[si].pooled;
    if (ref == nullptr) return {};
    if (media::TransientsPtr t = knownTransients(*ref)) {
      samplesKey.push_back(t.get());  // their arrival changes the image
      transients.push_back(t);
      return t->onsets;
    }
    if (asked.insert(si).second) {
      putAnalysisDir(ref->contentHash(), pdir.empty() ? std::filesystem::path() : pathFromUtf8(pdir) / "cache" / "analysis");
      requestMips(ref, kTransientJob);
    }
    return {};
  };
  std::unordered_map<uint32_t, uint32_t> ready;  // FZ.2: track id → slot: the current render is in this image
  uint32_t withoutSlot = 0;  // as publishSequences
  std::string firstWithout;
  auto ownClips = [&] {  // the audio tracks' clips (after `ready` is known, below)
  const uint64_t compiled = compiledFrom_.load(std::memory_order_acquire);
  forEachAudio(p, [&](const doc::TrackPath& path, const doc::Track& t) {
    const uint32_t slot = slotForTrack(t.id);
    if (slot == kNone) {
      if (ready.count(t.id.value) == 0 && withoutSlot++ == 0) firstWithout = t.name;
      return;
    }
    if (const auto q = frozenQuiet_.find(t.id.value); q != frozenQuiet_.end()) {  // AF.0: nothing reads them
      q->second.quiet = ready.count(t.id.value) != 0 && compiled > q->second.after && !doc::frozenKeep(p, t).source;
      if (q->second.quiet) return;
    }
    AudioCacheEntry e;
    auto it = audioCache_.find(t.id.value);
    if (it != audioCache_.end() && it->second.track == &t && it->second.tempo == p.timeline.get() &&
        it->second.tunings == p.tunings.get() && it->second.samples == p.samples.get() &&
        it->second.resolution == resolution_) {
      e = std::move(it->second);
    } else {
      e.track = &t;
      e.tempo = p.timeline.get();
      e.tunings = p.tunings.get();
      e.samples = p.samples.get();
      e.resolution = resolution_;
      e.from = current_;
      e.desc = doc::lowerAudioTrack(p, path, lo);
      ++stats_.audioLowerings;
    }
    engine::AudioTrackDesc et;
    et.id = t.id.value;
    doc::audioClipWarps(e.desc, regionWarps_.noteWarp(t.id), clipWarps, clipRanges);
    et.clips.reserve(e.desc.clips.size());
    for (const doc::AudioClipDesc& d : e.desc.clips) {
      uint32_t si = kNone;
      if (d.playable) {
        auto ix = index.find(d.sample.value);
        if (ix == index.end()) {
          const std::string& abs = pathOf(d.sample);
          if (!abs.empty()) {
            media::SampleRef ref;
            bool known = false;
            {
              std::lock_guard lock(loadMutex_);
              const auto l = loaded_.find(abs);
              known = l != loaded_.end();
              if (known && l->second.done) ref = l->second.ref;
            }
            if (!known) requestLoad(abs);
            if (ref != nullptr) {
              si = static_cast<uint32_t>(samples.size());
              engine::ClipSample cs;
              cs.pooled = ref;
              samplesKey.push_back(ref.get());
              samples.push_back(std::move(cs));
            }
          }
          ix = index.emplace(d.sample.value, si).first;
        }
        si = ix->second;
      }
      const std::span<const double> tr = si != kNone && wantsTransients(d) ? transientsOf(si) : std::span<const double>();
      et.clips.push_back(toEngine(d, si == kNone ? 0u : si, d.playable && si != kNone, tr));
      const size_t ci = et.clips.size() - 1;
      et.clips.back().region = clipRanges[ci];
      if (clipRanges[ci].count != 0) wkey.insert(wkey.end(), {slot, ci, clipRanges[ci].off, clipRanges[ci].count});
    }
    if (slots.size() <= slot) slots.resize(slot + 1);
    key.emplace_back(slot, e.desc);
    slots[slot] = std::move(et);
    next.emplace(t.id.value, std::move(e));
  });
  audioCache_ = std::move(next);
  };
  // FZ.2 ("Frozen tracks" in project_link.h): each frozen track's newest render, one clip in a slot of its own; and the
  // renders of tracks unfrozen since, until a compile begun after that has published.
  std::vector<uint64_t> fkey;
  if (freeze_ != nullptr || !retiring_.empty()) {
    if (freeze_ != nullptr)
      for (const std::string& gone : freeze_->takeSuperseded()) {  // a retiring render keeps its SampleRef itself
        std::lock_guard lock(loadMutex_);
        loaded_.erase(gone);
      }
    std::unordered_map<uint32_t, FrozenPub> pubs;
    std::vector<FreezeService::Render> renders;
    if (freeze_ != nullptr) renders = freeze_->renders();
    for (const FreezeService::Render& r : renders) {
      const uint32_t slot = slotForTrack(doc::TrackId{r.track.value | kFrozenSlotKey});
      if (slot == kNone) continue;
      FrozenPub f;
      f.render = r;
      f.slot = slot;
      {
        std::lock_guard lock(loadMutex_);
        const auto l = loaded_.find(r.path);
        if (l != loaded_.end() && l->second.done) f.ref = l->second.ref;
      }
      if (f.ref == nullptr) {
        requestLoad(r.path);  // (a no-op while it loads)
        // The slot's previous render stays in it meanwhile; it keeps playing when it played and the new file is current
        // (AU.app H3: a copy into a new folder, a render the track waited for while it played) — else live.
        const auto old = frozenPub_.find(r.track.value);
        if (old != frozenPub_.end() && old->second.ref != nullptr && old->second.render.path != r.path) {
          f = old->second;
          f.render.current = old->second.render.current && r.current;
        }
      }
      std::erase_if(retiring_, [&](const FrozenPub& x) { return x.render.track == r.track; });
      pubs.emplace(r.track.value, std::move(f));
    }
    const uint64_t started = compileStarts_.load(std::memory_order_acquire);
    for (auto& [id, f] : frozenPub_)
      if (pubs.count(id) == 0) {
        f.retireAfter = started;  // a compile begun after this one no longer plays the render
        retiring_.push_back(std::move(f));
      }
    frozenPub_ = std::move(pubs);
    const uint64_t published = compiledFrom_.load(std::memory_order_acquire);
    {
      std::lock_guard lock(mutex_);
      std::erase_if(retiring_, [&](const FrozenPub& r) {
        if (published <= r.retireAfter) return false;
        releaseFrozenSlot(r.render.track.value);
        return true;
      });
    }
    const TempoMap& tempo = p.timeline->tempoMap;
    auto add = [&](const FrozenPub& f, Ticks from = 0, Ticks to = 0) {  // (AF.2: file frame 0 at `from`)
      if (f.ref == nullptr) return;
      engine::AudioClipDesc c;
      c.id = f.render.clipId;
      c.sample = static_cast<uint32_t>(samples.size());
      c.start = from;
      c.length = to > from ? to - from
                           : std::max<Ticks>(1, tempo.firstTickAtOrAfterSample(static_cast<SampleTime>(f.render.frames), cfg_.sampleRate));
      c.warp = pq::dsp::AudioWarp::Off;
      c.speed = static_cast<double>(f.render.rate);
      c.declick = false;  // song sample k is file frame k
      fkey.insert(fkey.end(), {f.slot, f.render.clipId, static_cast<uint64_t>(c.length)});
      engine::ClipSample cs;
      cs.pooled = f.ref;
      samplesKey.push_back(f.ref.get());
      samples.push_back(std::move(cs));
      if (slots.size() <= f.slot) slots.resize(f.slot + 1);
      slots[f.slot].id = f.render.track.value;
      slots[f.slot].clips.assign(1, std::move(c));
    };
    for (const auto& [id, f] : frozenPub_) {
      add(f);
      if (f.ref != nullptr && f.render.current) ready.emplace(id, f.slot | (f.render.channels == 1 ? kFrozenMonoBit : 0u));
    }
    for (const FrozenPub& r : retiring_) add(r);
    sleepSlots(add);  // AF.2
  }
  ownClips();
  stats_.audioTracksWithoutSlot = withoutSlot;
  tellUnplayed(kUnplayedAudioTracks, withoutSlot == 0 ? std::string()
                                                      : tracksNotPlayed(withoutSlot, "audio", firstWithout));
  // GR.13: a groove edit that leaves every clip's warp as it was (another track's, a node between two anchors that
  // moves neither) republishes nothing.
  const bool warpsSame = wkey == audioWarpKey_ && clipWarps == audioWarps_;
  // FZ.2: the frozen tracks that play their render now: a change compiles (and the wire states follow).
  auto frozenReady = [&] {
    bool changed = false;
    std::erase_if(frozenQuiet_, [&](const auto& q) { return ready.count(q.first) == 0; });
    const uint64_t begun = compileStarts_.load(std::memory_order_acquire);  // (it may have read the old frozenReady_)
    for (const auto& [id, slot] : ready) {
      const doc::Track* t = doc::findTrackPtr(p, doc::TrackId{id});
      if (t != nullptr && t->kind == doc::TrackKind::Audio) frozenQuiet_.try_emplace(id, FrozenQuiet{begun, false});
    }
    {
      std::lock_guard lock(mutex_);
      changed = ready != frozenReady_;
      if (changed) frozenReady_ = std::move(ready);
    }
    if (!changed) return;
    frozenReadyGen_.fetch_add(1, std::memory_order_acq_rel);  // FZ.3: the headers' Rendering → Ready
    reportWires(p);
    requestCompile();
    if (ctx_ != nullptr) (void)ctx_->pollFreeze();
  };
  std::sort(key.begin(), key.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  // (A new tempo map always goes with clips built for it: handOverTempo.)
  if (!force && nextTempo_ == nullptr && warpsSame && sameKey(key, audioKey_) && samplesKey == audioSamplesKey_ &&
      fkey == frozenKey_) {
    letGoOfSamples(p);
    frozenReady();
    return;  // nothing an audio track plays changed
  }
  audioKey_ = std::move(key);
  audioSamplesKey_ = std::move(samplesKey);
  frozenKey_ = std::move(fkey);
  engine::AudioBuildOptions bo;
  bo.sampleRate = cfg_.sampleRate;
  bo.edgeDeclick = cfg_.edgeDeclick;
  bo.warps = clipWarps;
  bo.tempoSerial = tempoSerial_;
  audioWarpKey_ = std::move(wkey);
  audioWarps_ = std::move(clipWarps);
  auto img = engine::AudioSequenceImage::build(slots, std::move(samples), p.timeline->tempoMap, bo);
  if (!img.ok()) {
    handOverTempo();
    tellRefused(kUnplayedAudio, img.error());
    return;
  }
  const engine::AudioSequenceImage* raw = img.value().get();
  if (pool_ != nullptr) {  // M5 review M2: demotion's LRU follows use, and the samples this image plays stay resident
    std::vector<const media::PooledSample*> used;
    used.reserve(raw->numSamples());
    for (uint32_t i = 0; i < raw->numSamples(); ++i) used.push_back(raw->sample(i).pooled.get());
    pool_->markInUse(used);
  }
  requestCopies(*raw, true);
  const Status published = engine_->timeline().publishAudio(std::move(img.value()));
  handOverTempo();
  tellRefused(kUnplayedAudio, published);
  if (!published.ok()) return;
  lastAudio_ = raw;
  prefetchedAt_ = INT64_MIN;  // the streams the next locate prefetches belong to this image
  ++stats_.audioPublishes;
  engine_->wake();
  letGoOfSamples(p);
  frozenReady();
}

// ---- FZ.2: frozen tracks ("Frozen tracks" in project_link.h) ---------------------------------------------------------

std::string ProjectLink::pluginDir() const {  // VP.4
  return ctx_ != nullptr ? ctx_->projectDir() : cfg_.projectDir;
}

std::string ProjectLink::freezeCacheDir() {
  std::string dir = ctx_ != nullptr ? ctx_->projectDir() : cfg_.projectDir;
  if (dir.empty()) dir = unsavedDir_.empty() ? freshUnsavedDir() : unsavedDir_;  // untitled: its own folder
  return dir;
}

bool ProjectLink::syncFreeze(bool reset) {
  if (freeze_ == nullptr || !current_) return false;
  const std::string pdir = ctx_ != nullptr ? ctx_->projectDir() : cfg_.projectDir;
  const bool changed = freeze_->sync(current_, freezeCacheDir(), pdir, reset);
  if (reset && ctx_ != nullptr && !pdir.empty()) {  // a project was opened: the old renders nothing uses
    const std::filesystem::path dir = pathFromUtf8(pdir) / "cache" / "freeze";
    std::error_code ec;
    if (std::filesystem::is_directory(dir, ec) && !ctx_->usedByOpenProjects(utf8Of(dir))) freeze_->trimUnused(pdir);
  }
  return changed;
}

void ProjectLink::takeFreezeResults() {
  if (freeze_ != nullptr && freeze_->takeResults() && current_) publishAudio(*current_);
  if (ctx_ != nullptr) (void)ctx_->pollFreeze();  // FZ.3: a render finished or failed: the headers show it now
}

void ProjectLink::requestCompile() {
  if (!current_) return;
  {
    std::lock_guard lock(mutex_);
    pendingSince_ = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (!pending_) pendingFirst_ = pendingSince_;
    pending_ = true;
    forPlugins_ = false;
    pendingSnap_ = current_;
    pendingSerial_ = ctx_ != nullptr ? ctx_->docSerial() : 0;
    pendingAsk_ = ++asks_;  // VS.54
  }
  cv_.notify_all();
}

void ProjectLink::requestPluginCompile() {
  bool mayWait = plugins_->pendingCount() != 0;
  {
    std::lock_guard lock(mutex_);
    mayWait = mayWait && (!pending_ || forPlugins_);  // (an edit's compile that waits already does not wait longer)
  }
  requestCompile();
  if (!mayWait) return;
  std::lock_guard lock(mutex_);
  forPlugins_ = pending_;  // (taken by the worker already: nothing waits)
}

void ProjectLink::releaseFrozenSlot(uint32_t track) {  // mutex_ held
  const auto it = trackSlots_.find(track | kFrozenSlotKey);
  if (it == trackSlots_.end()) return;
  freeSlots_.push_back(it->second);
  trackSlots_.erase(it);
}

FreezeStatus ProjectLink::freezeStatus(doc::TrackId track) const {
  if (freeze_ == nullptr) return {};
  FreezeStatus s = freeze_->status(track);
  if (s.state == FreezeState::Ready && frozenSlot(track) == kNoSlot) {  // its file still loads / compiles in
    s.state = FreezeState::Rendering;
    s.progress = 1.0f;
  }
  return s;
}

std::optional<FreezeService::Render> ProjectLink::frozenRender(doc::TrackId track) const {
  const auto it = frozenPub_.find(track.value);
  if (it == frozenPub_.end() || !it->second.render.current || frozenSlot(track) == kNoSlot) return std::nullopt;
  return it->second.render;
}

uint32_t ProjectLink::frozenSlot(doc::TrackId track) const {
  std::lock_guard lock(mutex_);
  const auto it = frozenReady_.find(track.value);
  return it != frozenReady_.end() ? it->second & ~kFrozenMonoBit : kNoSlot;
}

bool ProjectLink::waitForFreeze(double timeoutSeconds) {
  if (freeze_ == nullptr) return true;
  const bool idle = freeze_->waitIdle(timeoutSeconds);
  takeFreezeResults();
  (void)waitForSamples(timeoutSeconds);  // the loads -> publishAudio -> the compile they ask for
  flush();
  return idle;
}

std::shared_ptr<const doc::LoweredProject> ProjectLink::lastLowering() {
  std::lock_guard lock(compileMutex_);
  return lowered_;
}

void ProjectLink::prefetchAt(Ticks tick) {
  if (pool_ == nullptr || lastAudio_ == nullptr || tick == prefetchedAt_) return;
  pool_->clearPrefetches();
  prefetchedAt_ = tick;
  const double sr = cfg_.sampleRate;
  const auto lookahead = static_cast<SampleTime>(std::llround(cfg_.clipLookaheadSeconds * sr));
  auto at = [&](Ticks t) {
    const SampleTime s = lastAudio_->tempo().ticksToSamples(t, sr);
    for (uint32_t slot = 0; slot < lastAudio_->numSlots(); ++slot)
      for (const engine::AudioSequenceImage::Clip& c : lastAudio_->clips(slot)) {
        if (c.playEnd <= s || c.playStart >= s + lookahead || c.sample == engine::AudioSequenceImage::kNoSample) continue;
        const engine::ClipSample& cs = lastAudio_->sample(c.sample);
        if (cs.pooled == nullptr || !cs.view().streamed()) continue;
        const auto st = engine::ClipPlayer::streamStart(*lastAudio_, c, s, cfg_.blockFrames);
        if (st && pool_->prefetch(*cs.pooled, st->frame, st->dir)) ++stats_.prefetches;
      }
  };
  at(tick);
  if (loopSent_ && loop_.enabled && loop_.start != tick) at(loop_.start);
}

void ProjectLink::engageDisk(bool on) {
  if (pool_ == nullptr || on == engaged_) return;
  if (on) pool_->engage();
  else pool_->disengage();
  engaged_ = on;
}

void ProjectLink::reportDisk() {
  const uint64_t u = diskUnderruns();
  if (u <= diskSeen_) return;
  const uint64_t burst = u - diskSeen_;
  diskSeen_ = u;
  const double now = nowSeconds();
  if (now - diskReported_ < 5.0) return;
  diskReported_ = now;
  const std::string m = "Disk too slow: " + std::to_string(burst) +
                        " streamed read(s) came late and played silence (" + std::to_string(u) + " this session)";
  setError(m);
  if (ctx_ != nullptr) ctx_->setStatus(m);
}

std::string ProjectLink::reportNonFinite() {
  const uint64_t n = engine_->nonFiniteBlocks();
  if (n < nonFiniteSeen_) nonFiniteSeen_ = 0;  // another engine (a restart): its count starts at 0
  if (n == nonFiniteSeen_) return {};
  const uint64_t burst = n - nonFiniteSeen_;
  nonFiniteSeen_ = n;
  // Which tracks: every metered track bus whose non-finite count rose since the last look (a new layout's buses start
  // at 0, so a count below the one seen is taken as it is).
  std::vector<std::pair<uint32_t, uint32_t>> rose;  // (track id, bus)
  {
    std::vector<uint32_t> ids, buses;
    std::vector<engine::BusLevel> levels;
    std::lock_guard lock(mutex_);  // the map and the program's published layout change together (compileNow)
    for (const auto& [id, b] : levelBus_) {
      ids.push_back(id);
      buses.push_back(b);
    }
    levels.resize(buses.size());
    if (engine::ProjectProgram* program = engine_->program(); program != nullptr) program->readNonFinite(buses, levels);
    for (size_t i = 0; i < ids.size(); ++i) {
      uint32_t& seen = nonFiniteByTrack_[ids[i]];
      if (levels[i].nonFinite > seen) rose.emplace_back(ids[i], buses[i]);
      seen = levels[i].nonFinite;
    }
  }
  const double now = nowSeconds();
  if (now - nonFiniteReported_ < 5.0) return {};
  nonFiniteReported_ = now;
  // In project order (groups, returns, the master last: what blew up upstream reaches them too).
  std::vector<std::string> names;
  if (current_)
    doc::forEachTrack(*current_, [&](const doc::Track& t, const doc::Track*) {
      for (const auto& [id, b] : rose)
        if (id == t.id.value)
          names.push_back(current_->master && t.id == current_->master->id ? std::string("the master") : "'" + t.name + "'");
    });
  std::string who = names.empty() ? std::string("a track") : names.front();
  if (names.size() == 2) who += " and " + names[1];
  if (names.size() > 2) who += " (and " + std::to_string(names.size() - 1) + " more)";
  const std::string m = "Non-finite audio (NaN / inf) from " + who + ": played as silence (" + std::to_string(burst) +
                        " block(s)). Its state stays blown up until Reset State on the block that blew up (right-click it)";
  setError(m);
  if (ctx_ != nullptr) ctx_->setStatus(m);
  return m;
}

Result<std::vector<std::vector<float>>> ProjectLink::renderClip(const doc::Project& p, doc::ClipRef ref, const ClipRenderOptions& o) {
  if (pool_ == nullptr) return Error{ErrorCode::Unsupported, "renderClip: no sample pool", {}};
  const doc::Track* t = doc::findTrackPtr(p, ref.track);
  const int32_t ci = t != nullptr ? doc::findClipIndex(*t, ref.clip) : -1;
  std::string file;
  if (ci >= 0 && t->clips[static_cast<size_t>(ci)].audio) file = samplePathOf(p, t->clips[static_cast<size_t>(ci)].audio->sample);
  ClipRenderSettings s = clipRenderSettings();
  s.envelope = o.envelope;
  s.cancel = o.cancel;
  return renderClipAlone(p, ref, file, *pool_, s);
}

ClipRenderSettings ProjectLink::clipRenderSettings() const noexcept {
  ClipRenderSettings s;
  s.sampleRate = cfg_.sampleRate;
  s.blockFrames = cfg_.blockFrames;
  s.lookaheadSeconds = cfg_.clipLookaheadSeconds;
  s.edgeDeclick = cfg_.edgeDeclick;
  return s;
}

Result<std::vector<std::vector<float>>> renderClipAlone(const doc::Project& p, doc::ClipRef ref, const std::string& file,
                                                        media::SamplePool& pool, const ClipRenderSettings& cfg) {
  const std::optional<doc::TrackPath> path = doc::findTrack(p, ref.track);
  if (!path) return Error{ErrorCode::NotFound, "renderClip: no such track", {}};
  const doc::Track& t = doc::trackAt(p, *path);
  const int32_t ci = doc::findClipIndex(t, ref.clip);
  if (ci < 0 || !t.clips[static_cast<size_t>(ci)].audio) return Error{ErrorCode::InvalidArgument, "renderClip: not an audio clip", {}};
  const doc::AudioClip& clip = *t.clips[static_cast<size_t>(ci)].audio;
  if (file.empty()) return Error{ErrorCode::NotFound, "the clip's sample is missing", {}};
  const media::SamplePool::Reading reading(pool);  // TB.8: this is not the audio thread
  auto sample = pool.load(pathFromUtf8(file));
  if (!sample) return std::move(sample).error();
  // The track's lowering of this clip (its tuning resolves a Steps transpose), alone: no crossfade.
  const doc::AudioTrackDesc desc = doc::lowerAudioTrack(p, *path);
  const doc::AudioClipDesc* found = nullptr;
  for (const doc::AudioClipDesc& c : desc.clips)
    if (c.id == clip.id) found = &c;
  if (found == nullptr) return Error{ErrorCode::NotFound, "renderClip: the clip did not lower", {}};
  doc::AudioClipDesc d = *found;
  if (!cfg.envelope) {  // SX.4: the content only (the waveform multiplies the envelope in at draw time)
    d.gain = 1.0f;
    d.fadeIn = d.fadeOut = 0;
    d.declick = false;
    d.playable = true;  // a deactivated clip is drawn too
  }
  engine::AudioTrackDesc one;
  one.id = t.id.value;
  // Beats at transients: the sample's onsets (analysed here when the loader has not yet: this runs off the UI thread).
  media::TransientsPtr tr;
  if (wantsTransients(d)) {
    const media::SampleRef& sr = *sample;
    tr = knownTransients(*sr);
    if (tr == nullptr) {
      media::TransientRequest q;
      q.path = sr->path();
      q.contentHash = sr->contentHash();
      q.frames = sr->view().frames;
      q.mtime = sr->info().identity.mtime;
      const media::SampleView view = sr->view();
      if (!view.streamed()) q.resident = &view;
      if (auto got = media::loadOrDetectTransients(q, cfg.cancel)) tr = std::move(*got);
    }
  }
  one.clips.push_back(toEngine(d, 0, d.playable, tr != nullptr ? std::span<const double>(tr->onsets) : std::span<const double>()));
  one.clips.back().crossfadeIn = 0;
  std::vector<engine::ClipSample> samples(1);
  samples[0].pooled = *sample;
  const uint32_t channels = std::min<uint32_t>(2, std::max<uint32_t>(1, (*sample)->view().channels));
  engine::AudioBuildOptions bo;
  bo.sampleRate = cfg.sampleRate;
  bo.edgeDeclick = cfg.edgeDeclick && cfg.envelope;
  auto img = engine::AudioSequenceImage::build(std::span<const engine::AudioTrackDesc>(&one, 1), std::move(samples),
                                               p.timeline->tempoMap, bo);
  if (!img) return std::move(img).error();
  const engine::AudioSequenceImage& image = **img;
  if (image.clips(0).empty()) return std::vector<std::vector<float>>(channels);
  const engine::AudioSequenceImage::Clip& c = image.clips(0)[0];
  const SampleTime s0 = c.bodyStart, s1 = c.bodyEnd;
  // From the engine block at or before the look-ahead (the voice exists before the clip starts, as in playback).
  const uint32_t block = std::max<uint32_t>(1, cfg.blockFrames);
  const auto ahead = static_cast<SampleTime>(std::ceil(cfg.lookaheadSeconds * cfg.sampleRate));
  SampleTime s = std::max<SampleTime>(0, s0 - ahead);
  s -= s % block;
  // T6.5: one clip (a Complex one and its fade-out after a swap at most); none for the other modes (L15).
  const bool complex = pq::dsp::warpComplex(c.warp);
  std::vector<std::vector<float>> out(channels, std::vector<float>(static_cast<size_t>(std::max<SampleTime>(0, s1 - s0)), 0.0f));
  std::atomic<bool> cancelled{false};
  auto stopped = [&] {
    if (cancelled.load(std::memory_order_relaxed)) return true;
    if (cfg.cancel != nullptr && cfg.cancel->load(std::memory_order_relaxed)) {
      cancelled.store(true, std::memory_order_relaxed);
      return true;
    }
    return false;
  };
  // BR.V: a finished part of `out` to the caller (one call at a time; the other ranges write other frames meanwhile).
  std::mutex progressM;
  auto report = [&](SampleTime a, SampleTime b) {
    if (!cfg.progress || b <= a) return;
    std::lock_guard l(progressM);
    if (stopped()) return;
    const float* planar[2] = {out[0].data() + (a - s0), out[channels - 1].data() + (a - s0)};
    cfg.progress(ClipRenderSettings::Part{s1 - s0, channels, a - s0, b - a, planar});
  };
  const SampleTime partFrames = std::max<SampleTime>(block, static_cast<SampleTime>(kClipRenderMaxRangeSeconds * cfg.sampleRate));
  // Song samples [from, to) through a clip player of its own, which starts at `first` (≤ from; what it plays before
  // `from` is its run-in and is dropped). Writes out[..][from − s0, to − s0) only, so ranges render in parallel.
  auto renderRange = [&](SampleTime first, SampleTime from, SampleTime to) {
    engine::ClipPlayerConfig pc;
    pc.slots = 1;
    pc.maxBlockFrames = block;
    pc.sampleRate = cfg.sampleRate;
    pc.maxVoices = 8;
    pc.streamBuffers = 2;
    pc.streams = &pool.streams();
    pc.lookaheadSeconds = cfg.lookaheadSeconds;
    pc.stretchVoices = complex && channels == 2 ? 2u : 0u;
    pc.stretchMonoVoices = complex && channels == 1 ? 2u : 0u;
    pc.stretchCapacity = 0;
    engine::ClipPlayer player(pc);
    player.setStreamFill(&waitFill, &pool);
    const SampleTime keep = std::max(from, s0);  // (the first range starts at the look-ahead before the body)
    SampleTime reported = keep;
    bool start = true;
    for (SampleTime at = first; at < to;) {
      if (stopped()) return;
      const auto n = static_cast<uint32_t>(std::min<SampleTime>(block, to - at));
      player.beginBlock(n);
      if (start) {
        player.setImage(&image, at, true);
        player.seek(at);
        start = false;
      }
      player.play(0, at, n);
      player.endBlock();
      if (player.active()[0] != 0 && at + n > keep) {
        const SampleTime a = std::max(at, keep);
        for (uint32_t ch = 0; ch < channels; ++ch) {
          const float* src = player.channels()[ch];
          std::copy(src + (a - at), src + n, out[ch].begin() + (a - s0));
        }
      }
      at += n;
      if (at - reported >= partFrames || at >= to) {
        report(reported, at);
        reported = std::max(reported, at);
      }
    }
  };
  pool.engage();  // refcounted: the playing link's engagement is not touched (any thread)
  // BR.R: a long clip over a resident sample renders as `threads` ranges at once, each on a player that starts
  // kClipRenderRunIn before its range (so a voice that starts inside the clip has faded in, primed and found its slice
  // / grain before the first frame kept). The ranges are cut on engine blocks. Beats and Texture give the frames of the
  // serial render (slices and Texture grains are placed by song time); the Complex modes the same sound from another
  // vocoder state, which a drawn waveform does not show (clip_waves.h). Serial: Tones (each grain is placed from the one
  // before, so a range would shift the transients by up to a grain; it costs ≈ 4 ms per second of clip anyway) and a
  // streamed sample (its readers share the stream pool).
  const SampleTime bodyBlocks = (s1 - s + block - 1) / block;
  const SampleTime minBlocks = std::max<SampleTime>(1, static_cast<SampleTime>(kClipRenderMinRangeSeconds * cfg.sampleRate) / block);
  const auto workers = static_cast<uint32_t>(std::clamp<SampleTime>(
      (*sample)->view().streamed() || c.warp == pq::dsp::AudioWarp::Tones ? 1 : bodyBlocks / minBlocks, 1, std::max<uint32_t>(1, cfg.threads)));
  const auto runIn = static_cast<SampleTime>(std::ceil(std::max(cfg.lookaheadSeconds, kClipRenderRunInSeconds) * cfg.sampleRate));
  if (workers <= 1) {
    // BR.V: one thread (a streamed sample, a short clip) for a caller that takes the parts: from what it shows to the
    // end first, then the start up to there on a second player — after, not beside it. Not Tones (a seam would place
    // its grains anew; it stays one pass, start to end), not a one-thread render (exports: the frames of playback).
    SampleTime from = s;
    if (cfg.progress && cfg.threads > 1 && cfg.focusTo > cfg.focusFrom && c.warp != pq::dsp::AudioWarp::Tones) {
      SampleTime f = std::min(s0 + cfg.focusFrom, s1);
      f -= f % block;
      if (f - s >= partFrames) from = f;
    }
    if (from > s) {
      SampleTime first = std::max(s, from - runIn);
      first -= first % block;
      renderRange(first, from, s1);
      renderRange(s, s, from);
    } else {
      renderRange(s, s, s1);
    }
  } else {
    // BR.V: a long clip is cut into more ranges than threads (each at most kClipRenderMaxRangeSeconds; a range costs its
    // run-in on top), taken in turn: what the caller shows first, nearest its focus point, so that part of the drawn
    // waveform is right after one range's time whatever the clip's length.
    const SampleTime maxBlocks = std::max<SampleTime>(1, static_cast<SampleTime>(kClipRenderMaxRangeSeconds * cfg.sampleRate) / block);
    const auto ranges = static_cast<uint32_t>(std::max<SampleTime>(workers, (bodyBlocks + maxBlocks - 1) / maxBlocks));
    auto fromOf = [&](uint32_t i) { return i == 0 ? s : i >= ranges ? s1 : s + bodyBlocks * i / ranges * block; };
    std::vector<uint32_t> order(ranges);
    for (uint32_t i = 0; i < ranges; ++i) order[i] = i;
    if (cfg.focusTo > cfg.focusFrom || cfg.focusPoint >= 0) {
      const bool window = cfg.focusTo > cfg.focusFrom;
      const SampleTime fa = s0 + cfg.focusFrom, fb = s0 + cfg.focusTo;
      const SampleTime point = s0 + (cfg.focusPoint >= 0 ? cfg.focusPoint : (cfg.focusFrom + cfg.focusTo) / 2);
      auto rank = [&](uint32_t i) {
        const SampleTime a = fromOf(i), b = fromOf(i + 1);
        const SampleTime d = point < a ? a - point : point >= b ? point - b + 1 : 0;
        return std::pair<int, SampleTime>(window && !(a < fb && b > fa) ? 1 : 0, d);
      };
      std::stable_sort(order.begin(), order.end(), [&](uint32_t x, uint32_t y) { return rank(x) < rank(y); });
    }
    std::atomic<uint32_t> next{0};
    auto work = [&] {
      for (;;) {
        const uint32_t n = next.fetch_add(1, std::memory_order_relaxed);
        if (n >= ranges || cancelled.load(std::memory_order_relaxed)) return;
        const uint32_t i = order[n];
        const SampleTime from = fromOf(i);
        SampleTime first = i == 0 ? s : std::max(s, from - runIn);
        first -= first % block;
        renderRange(first, from, fromOf(i + 1));
      }
    };
    std::vector<std::thread> helpers;
    helpers.reserve(workers - 1);
    for (uint32_t i = 1; i < workers; ++i) helpers.emplace_back(work);
    work();
    for (std::thread& h : helpers) h.join();
  }
  pool.disengage();
  if (cancelled.load(std::memory_order_relaxed)) return Error{ErrorCode::Unknown, "renderClip: cancelled", {}};
  return out;
}

ProjectLink::SamplePaths ProjectLink::samplePaths(const doc::Project& p, doc::TrackId track) {
  SamplePaths out;
  const doc::Track* t = doc::findTrackPtr(p, track);
  if (t == nullptr) return out;
  for (const doc::ClipSlot& c : doc::playedClips(*t))
    if (c.audio && out.count(c.audio->sample.value) == 0) out.emplace(c.audio->sample.value, samplePathOf(p, c.audio->sample));
  return out;
}

Status ProjectLink::renderClips(const doc::Project& p, doc::TrackId track, Ticks from, Ticks to, const SamplePaths& paths,
                                engine::AudioSink& sink, const std::atomic<bool>* cancel, std::atomic<float>* progress) {
  const std::optional<doc::TrackPath> path = doc::findTrack(p, track);
  if (!path || doc::trackAt(p, *path).kind != doc::TrackKind::Audio)
    return Error{ErrorCode::InvalidArgument, "renderClips: not an audio track", {}};
  if (to <= from) return Error{ErrorCode::InvalidArgument, "renderClips: empty range", {}};
  if (pool_ == nullptr) return Error{ErrorCode::Unsupported, "renderClips: no sample pool", {}};
  const media::SamplePool::Reading reading(*pool_);  // TB.8: this is not the audio thread
  auto pathOf = [&](doc::SampleId id) -> const std::string* {
    const auto it = paths.find(id.value);
    return it != paths.end() && !it->second.empty() ? &it->second : nullptr;
  };
  doc::AudioLowerOptions lo;
  lo.available = [&](doc::SampleId id) { return pathOf(id) != nullptr; };
  const doc::AudioTrackDesc desc = doc::lowerAudioTrack(p, *path, lo);
  // The clips that may sound in the range (a crossfade plays a clip past its edges); the others are silent here.
  Ticks xfade = 0;
  for (const doc::AudioClipDesc& d : desc.clips) xfade = std::max(xfade, d.crossfadeIn);
  // BR22.M: under the track's groove, as they play (the result is a clip at `from` that the groove moves again).
  const doc::RegionWarps regionWarps(p);  // (owns what `groove` reads)
  const TimeWarp groove = regionWarps.noteWarp(track);
  WarpPool warps;
  std::vector<WarpRange> ranges;
  doc::audioClipWarps(desc, groove, warps, ranges);
  engine::AudioTrackDesc one;
  one.id = track.value;
  std::vector<engine::ClipSample> samples;
  std::unordered_map<uint32_t, uint32_t> index;
  std::vector<media::TransientsPtr> transients;  // alive until the build copied them
  uint32_t channels = 1;
  for (const doc::AudioClipDesc& d : desc.clips) {
    bool in = d.playable && (!groove.identity() || (d.start < to + xfade && d.start + d.length + xfade > from));
    uint32_t si = 0;
    std::span<const double> tr;
    if (in) {
      auto ix = index.find(d.sample.value);
      if (ix == index.end()) {
        auto loaded = pool_->load(pathFromUtf8(*pathOf(d.sample)));
        if (!loaded) return std::move(loaded).error();
        engine::ClipSample cs;
        cs.pooled = *loaded;
        channels = std::max(channels, std::min<uint32_t>(2, std::max<uint32_t>(1, cs.pooled->view().channels)));
        ix = index.emplace(d.sample.value, static_cast<uint32_t>(samples.size())).first;
        samples.push_back(std::move(cs));
      }
      si = ix->second;
      if (wantsTransients(d)) {
        const media::SampleRef& ref = samples[si].pooled;
        if (media::TransientsPtr t = knownTransients(*ref)) {
          transients.push_back(t);
          tr = t->onsets;
        }
      }
    }
    one.clips.push_back(toEngine(d, si, in, tr));
    one.clips.back().region = ranges[one.clips.size() - 1];
  }
  engine::AudioBuildOptions bo;
  bo.sampleRate = cfg_.sampleRate;
  bo.edgeDeclick = cfg_.edgeDeclick;
  bo.warps = std::move(warps);
  const bool any = !samples.empty();
  auto img = engine::AudioSequenceImage::build(std::span<const engine::AudioTrackDesc>(&one, 1), std::move(samples),
                                               p.timeline->tempoMap, bo);
  if (!img) return std::move(img).error();
  const engine::AudioSequenceImage& image = **img;
  const TempoMap& tm = p.timeline->tempoMap;
  const SampleTime s0 = tm.ticksToSamples(groove.fwd(from), cfg_.sampleRate);
  const SampleTime s1 = s0 + std::max(tm.ticksToSamples(to, cfg_.sampleRate) - tm.ticksToSamples(from, cfg_.sampleRate),
                                      tm.ticksToSamples(groove.fwd(to), cfg_.sampleRate) - s0);
  // From the earliest play start of a clip sounding in the range, less the look-ahead, on the engine block grid.
  const uint32_t block = cfg_.blockFrames;
  SampleTime s = s0;
  bool complex = false, stereoComplex = false;
  for (const engine::AudioSequenceImage::Clip& c : image.clips(0))
    if (c.sample != engine::AudioSequenceImage::kNoSample && c.playEnd > s0 && c.playStart < s1) {
      s = std::min(s, c.playStart);
      if (pq::dsp::warpComplex(c.warp)) {
        complex = true;
        stereoComplex = stereoComplex || image.sample(c.sample).view().channels > 1;
      }
    }
  const auto ahead = static_cast<SampleTime>(std::ceil(cfg_.clipLookaheadSeconds * cfg_.sampleRate));
  s = std::max<SampleTime>(0, s - ahead);
  s -= s % block;
  if (Status st = sink.begin(channels, static_cast<uint32_t>(std::lround(cfg_.sampleRate)), static_cast<uint64_t>(s1 - s0)); !st)
    return st;
  engine::ClipPlayerConfig pc;
  pc.slots = 1;
  pc.maxBlockFrames = block;
  pc.sampleRate = cfg_.sampleRate;
  pc.maxVoices = 16;
  pc.streamBuffers = 4;
  pc.streams = &pool_->streams();
  pc.lookaheadSeconds = cfg_.clipLookaheadSeconds;
  pc.stretchVoices = complex && stereoComplex ? 4u : 0u;  // T6.5: a crossfade's two voices and a swap's fade-outs
  pc.stretchMonoVoices = complex ? 4u : 0u;
  pc.stretchCapacity = 0;
  engine::ClipPlayer player(pc);
  player.setStreamFill(&waitFill, pool_.get());
  pool_->engage();  // refcounted: the playing link's engagement is not touched
  std::vector<float> zeros(block, 0.0f);
  std::vector<const float*> ch(channels);
  const SampleTime total = std::max<SampleTime>(1, s1 - s);
  const SampleTime first = s;
  bool started = false;
  Status result = Ok{};
  while (s < s1) {
    if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) break;
    const auto n = static_cast<uint32_t>(std::min<SampleTime>(block, s1 - s));
    if (any) {
      player.beginBlock(n);
      if (!started) {
        player.setImage(&image, s, true);
        player.seek(s);
        started = true;
      }
      player.play(0, s, n);
      player.endBlock();
    }
    if (s + n > s0) {
      const SampleTime a = std::max(s, s0);
      const bool active = any && player.active()[0] != 0;
      for (uint32_t c = 0; c < channels; ++c) ch[c] = (active ? player.channels()[c] : zeros.data()) + (a - s);
      if (Status st = sink.write(ch.data(), static_cast<uint32_t>(s + n - a)); !st) {
        result = st;
        break;
      }
    }
    s += n;
    if (progress != nullptr)
      progress->store(static_cast<float>(static_cast<double>(s - first) / static_cast<double>(total)), std::memory_order_relaxed);
  }
  pool_->disengage();
  if (Status st = sink.end(); result.ok() && !st) result = st;
  return result;
}

// VP.13a (review M13): an offline link's plugin pool pumped between render chunks (at most every 50 ms of RENDERED
// audio, as the live poll per real time; a render's 8192-frame chunks: each): a CLAP's request_callback / timers /
// restart requests are served during an export or a freeze.
ProjectLink::OfflinePump::OfflinePump(ProjectLink& l) : link(l) {
  if (!l.plugins_ || !l.cfg_.offlinePlugins || l.plugins_->size() == 0) return;
  l.engine_->setOfflineBetween(
      [](void* self, int64_t next) {
        ProjectLink& k = *static_cast<ProjectLink*>(self);
        if (next - k.offlinePumped_ < static_cast<int64_t>(k.engine_->config().sampleRate * 0.05)) return;
        k.offlinePumped_ = next;
        k.plugins_->pumpOffline();
      },
      &l);
  set = true;
}
ProjectLink::OfflinePump::~OfflinePump() {
  if (set) link.engine_->setOfflineBetween(nullptr, nullptr);
}

Result<engine::RenderStats> ProjectLink::renderOffline(Ticks fromTick, uint64_t frames, engine::AudioSink& sink,
                                                        uint32_t blockFrames) {
  return renderOffline(fromTick, frames, sink, blockFrames, nullptr);
}

Result<engine::RenderStats> ProjectLink::renderOffline(Ticks fromTick, uint64_t frames, engine::AudioSink& sink,
                                                        uint32_t blockFrames, const engine::BusCapture* capture) {
  flush();
  takeLatencyShifts();  // T6.2: automation shifted for the compensation the render plays with
  (void)waitForSamples();
  (void)waitForMetaTables();  // TMM.5: meta modules' tables still building (deterministic, like block-filled streams)
  engine::ClipPlayer& clips = engine_->timeline().clipPlayer();
  clips.setStreamFill(&waitFill, pool_.get());  // the audio thread is not running: offline renders own the engine
  const bool wasEngaged = engaged_;
  engageDisk(true);
  engine::TransportCommand play{engine::TransportCommandKind::Play, false, fromTick, 0, 0};
  if (!engine_->post(play)) {
    clips.setStreamFill(nullptr, nullptr);
    engageDisk(wasEngaged);
    return Error{ErrorCode::Overflow, "playback link: transport ring full", {}};
  }
  ++commandsPosted_;
  const uint64_t mtsWritten = engine_->mtsTables().written();  // VP.13a (review M13)
  OfflinePump pump(*this);
  auto r = engine_->renderOffline(frames, sink, blockFrames != 0 ? blockFrames : cfg_.blockFrames, 8192, capture);
  // VP.13a (review M13): an MtsEsp plugin reads the system-wide table — the live master's —, not the render's. When the
  // render's tables moved (a tuning automated / modulated during it: more writes than the first block's), it is said.
  if (!mtsDevices_.empty() && engine_->mtsTables().written() - mtsWritten > mtsTableCount_) mtsMoved_ = true;
  engine::TransportCommand stopCmd{engine::TransportCommandKind::Stop, false, 0, 0, 0};
  if (engine_->post(stopCmd)) ++commandsPosted_;
  clips.setStreamFill(nullptr, nullptr);
  engageDisk(wasEngaged);
  return r;
}

namespace {

// EX.1: settleOffline's sink: keeps only the last chunk's peak.
class PeakSink final : public engine::AudioSink {
public:
  Status begin(uint32_t, uint32_t, uint64_t) override { return Ok{}; }
  Status write(const float* const* ch, uint32_t frames) override {
    peak = 0.0f;
    for (uint32_t c = 0; c < channels; ++c)
      for (uint32_t f = 0; f < frames; ++f) peak = std::max(peak, std::fabs(ch[c][f]));
    return Ok{};
  }
  Status end() override { return Ok{}; }
  uint32_t channels = 0;
  float peak = 0.0f;
};

}  // namespace

Result<uint64_t> ProjectLink::settleOffline(Ticks atTick, double minSeconds, double maxSeconds) {
  // Everything the link has to hand the program, taken now. EX.x-fix-settle: also whatever comes in while settling (a
  // compile deferred until the engine ran — between edits nothing runs on an offline link —, a lowering a finished
  // sample load asked for): published and settled here, so renderOffline's own flush finds nothing and a pass never
  // starts on an image it has not settled (a new unit's gains would fade in from silence in its first ~2 ms).
  auto take = [&] {
    flush();
    takeLatencyShifts();
    (void)waitForSamples();
    (void)waitForMetaTables();
  };
  auto more = [&] {
    if (anyDeferred_.load(std::memory_order_acquire)) return true;
    std::lock_guard lock(mutex_);
    return pending_;
  };
  take();
  engine::TransportCommand stopCmd{engine::TransportCommandKind::Stop, false, 0, 0, 0};
  // Stopped at the render's start: the timeline holds every automation lane's value there (the params glide to it).
  engine::TransportCommand locate{engine::TransportCommandKind::Locate, false, atTick, 0, 0};
  if (!engine_->post(stopCmd) || !engine_->post(locate))
    return Error{ErrorCode::Overflow, "playback link: transport ring full", {}};
  commandsPosted_ += 2;
  const double rate = engine_->config().sampleRate;
  const uint32_t block = cfg_.blockFrames;
  // Chunks of ~10 ms (whole engine blocks): the test runs between them.
  const uint32_t chunk = std::max(block, static_cast<uint32_t>(rate * 0.01) / block * block);
  const auto minFrames = static_cast<uint64_t>(std::max(0.0, minSeconds) * rate);
  const auto maxFrames = std::max(minFrames, static_cast<uint64_t>(std::max(0.0, maxSeconds) * rate));
  PeakSink sink;
  sink.channels = engine_->config().numOut;
  uint64_t done = 0, from = 0;  // `from`: where the last work taken started settling
  // MT.5 (review L3): one switch to the offline pool for the whole settle, not two per 10 ms chunk.
  OfflinePump pump(*this);  // VP.13a (review M13)
  engine_->beginOffline();
  struct EndOffline {
    engine::Engine& e;
    ~EndOffline() { e.endOffline(); }
  } endOffline{*engine_};
  while (done < maxFrames) {
    auto r = engine_->renderOffline(chunk, sink, block, chunk);
    if (!r) return r.error();
    done += chunk;
    if (more()) {
      take();
      from = done;
      continue;
    }
    const engine::ProjectProgram* program = engine_->program();
    if (done - from >= minFrames && sink.peak <= 1e-6f && program != nullptr && program->quiet() &&
        !program->topologyPending())
      break;
  }
  return done;
}

uint32_t ProjectLink::trackOutBus(doc::TrackId id) const {
  std::lock_guard lock(mutex_);
  const auto it = meterBus_.find(id.value);
  return it != meterBus_.end() ? it->second : engine::kNoBus;
}

double ProjectLink::busLatency(uint32_t bus) const {
  std::lock_guard lock(mutex_);
  return bus < busLatency_.size() ? busLatency_[bus] : 0.0;
}

}  // namespace pq::app
