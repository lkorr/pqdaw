// The engine (T3.17): pq/engine/engine.h describes it.
#include "pq/engine/engine.h"
#include "pq/engine/note_stage_offline.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>

#include "pq/core/aligned_buffer.h"
#include "pq/core/audio_stack.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/engine/block_adapter.h"
#include "render_loop.h"

namespace pq::engine {

namespace {
// Output at or below this is silence for the idle gate (−120 dBFS).
constexpr float kSleepPeak = 1e-6f;
}  // namespace

Result<std::unique_ptr<Engine>> Engine::create(const EngineConfig& config) {
  if (!(config.sampleRate >= 1000.0 && config.sampleRate <= 768000.0))
    return Error{ErrorCode::InvalidArgument, "engine: bad sample rate", {}};
  if (config.blockFrames == 0 || config.blockFrames > 4096)
    return Error{ErrorCode::InvalidArgument, "engine: block size must be 1..4096 frames", {}};
  if (config.numOut == 0 || config.numOut > kMaxChannels)
    return Error{ErrorCode::InvalidArgument, "engine: bad channel count", {}};
  if (config.maxSlots == 0) return Error{ErrorCode::InvalidArgument, "engine: no event slots", {}};
  std::unique_ptr<Engine> e(new Engine(config));
  // TMM.13-fix1 L4: a timeline that could not register with the sample reclaimer would read frame-table entries and
  // sample residencies without QSBR protection (freed under it): refused, loudly.
  if (!e->timeline_->sampleReaderOk())
    return Error{ErrorCode::Overflow, "engine: the sample reclaimer has no reader slot left (too many engines share it)", {}};
  return e;
}

Engine::Engine(const EngineConfig& config)
    : cfg_(config),
      auditionIn_(std::bit_ceil(std::max(config.auditionRing, 2u))),
      stages_(std::make_unique<SlotStages[]>(std::max(config.maxSlots, 1u))),
      probes_(std::make_unique<std::atomic<EventProbe*>[]>(std::max(config.maxSlots, 1u))),
      retiredStages_(std::bit_ceil(std::max(2 * config.maxSlots, 16u))) {
  TimelineConfig tc = cfg_.timeline;
  tc.sampleRate = cfg_.sampleRate;
  tc.maxBlockFrames = cfg_.blockFrames;
  tc.maxTracks = cfg_.maxSlots;
  timeline_ = std::make_unique<Timeline>(tc);
  LiveInputConfig lc = cfg_.live;
  lc.sampleRate = cfg_.sampleRate;
  lc.maxSlots = cfg_.maxSlots;
  live_ = std::make_unique<LiveInput>(lc, cfg_.livePorts);
  mts_ = std::make_unique<MtsTables>(cfg_.mts);  // VP.11
  metronome_ = std::make_unique<Metronome>(cfg_.sampleRate);
  recorder_ = std::make_unique<Recorder>();
  recorder_->setSourceReader(&Engine::readSource, this);  // RT.2
  timelineHook_ = timeline_->blockHook();
  for (uint32_t k = 0; k < cfg_.maxSlots; ++k) slots_.push_back({this, k});
  paramRings_.push_back(std::make_unique<ParamRing>(std::bit_ceil(std::max(cfg_.paramRing, 2u))));
  paramProducer_ = paramConsumer_ = paramRings_.back().get();
  paramConsumed_.store(paramConsumer_, std::memory_order_relaxed);
  auditions_.resize(std::max(cfg_.maxAuditions, 1u));
  sleepFrames_ = cfg_.sleepAfterMs > 0.0f
                     ? static_cast<uint64_t>(std::ceil(static_cast<double>(cfg_.sleepAfterMs) * 1e-3 * cfg_.sampleRate))
                     : 0;
  // MT.5: the test builds' parallel default (pq/core/parallel_test.h) for an engine with the ship defaults: renders on
  // a chaos pool at threshold 0, and device-less blocks (tests driving process()) on a chaos pool of their own.
  if (cfg_.offlineWorkers.threads == 0 && cfg_.offlineWorkers.chaosSeed == 0 &&
      cfg_.parallelMinMicros == ProjectConfig::kDefaultParallelMinMicros &&
      AudioWorkers::applyTestDefault(cfg_.offlineWorkers)) {
    cfg_.parallelMinMicros = 0;
    AudioWorkers::Config wc = cfg_.offlineWorkers;
    (void)AudioWorkers::applyTestDefault(wc);  // (its own seed)
    if (auto w = AudioWorkers::create(wc); w.ok() && w.value()->threads() > 1) testWorkers_ = std::move(w.value());
    workers_ = testWorkers_.get();
  }
}

Engine::~Engine() {
  program_.reset();
  timeline_.reset();
  for (uint32_t k = 0; k < cfg_.maxSlots; ++k) {  // AP.1
    delete stages_[k].next.exchange(nullptr);
    delete stages_[k].cur;
  }
  NoteStageChain* c = nullptr;
  while (retiredStages_.tryPop(c)) delete c;
}

bool Engine::setNoteStages(uint32_t slot, std::unique_ptr<NoteStageChain> chain) {  // the publisher thread
  if (slot >= cfg_.maxSlots) return false;
  if (chain == nullptr) chain = std::make_unique<NoteStageChain>(1);  // an empty chain: "none" from the next block
  // The audio thread takes `next` with an exchange: a non-null previous value was never seen by it.
  delete stages_[slot].next.exchange(chain.release(), std::memory_order_acq_rel);
  wake();
  return true;
}

ProjectConfig Engine::projectConfig() noexcept {
  ProjectConfig pc;
  pc.sampleRate = cfg_.sampleRate;
  pc.maxBlockFrames = cfg_.blockFrames;
  pc.numOut = cfg_.numOut;
  pc.hook = {&Engine::onHook, this, &hookWrites_};  // T6.6: the timeline's hook + the metronome; T6.7: + the recorder
  pc.afterUnits = {&Engine::onAfterUnits, this};      // RT.2: the recorder's internal sources
  pc.numProjectParams = cfg_.numProjectParams;
  pc.views = cfg_.views.get();  // BR22.F
  pc.idleUnits = cfg_.idleUnits;
  // OPT E2: what the timeline can give a unit in one block, and as much again for played notes and note stages (60 bytes an
  // event, × 4 again in a compensated unit's delay).
  pc.eventCapacity = std::clamp(2 * cfg_.timeline.maxEventsPerTrack, 512u, 1024u);
  pc.clipIn = timeline_->clipPlayer().channels();  // T5.4
  pc.clipActive = timeline_->clipPlayer().active();
  pc.numClipSlots = timeline_->clipPlayer().numSlots();
  pc.parallelMinMicros = cfg_.parallelMinMicros;  // MT.1
  if (cfg_.clipTasks)  // MT.6
    pc.clipTasks = {&Engine::onClipSlot, &Engine::onClipRest, &Engine::onClipFinish, &Engine::onClipThreads, this};
  pc.restartNotes = {[](void* tl, uint32_t slot) noexcept { static_cast<Timeline*>(tl)->restartNotes(slot); }, timeline_.get()};  // AF.2
  pc.clipAhead = {[](void* tl, uint32_t slot) noexcept { return static_cast<Timeline*>(tl)->clipPlayer().framesAhead(slot); }, timeline_.get()};
  pc.slotEvents = cfg_.slotEvents;  // MT.6 (Q318): onSlot touches only its slot's state
  pc.eventSources.reserve(slots_.size());
  for (SlotSource& s : slots_) pc.eventSources.push_back({&Engine::onSlot, &s});
  return pc;
}

void Engine::setProgram(std::unique_ptr<ProjectProgram> program) {
  program_ = std::move(program);
  // MT.6: a program made with projectConfig() renders the clip slots in its graph; the hook's player only records.
  timeline_->clipPlayer().setDeferred(program_ != nullptr && program_->clipTasks());
  if (program_) program_->setWorkers(workers_, true);  // MT.1; PX.3: the device's pool (a deadline)
}

void Engine::onClipSlot(void* self, uint32_t slot, uint32_t worker) noexcept {  // RT-safe (any thread)
  static_cast<Engine*>(self)->timeline_->clipPlayer().renderSlot(slot, worker);
}

void Engine::onClipRest(void* self, const uint8_t* hasTask, uint32_t n) noexcept {  // RT-safe
  static_cast<Engine*>(self)->timeline_->clipPlayer().renderRest(hasTask, n);
}

void Engine::onClipFinish(void* self) noexcept {  // RT-safe
  Engine& e = *static_cast<Engine*>(self);
  e.timeline_->clipPlayer().finishBlock();
  e.timeline_->quiescent();  // (the slots' tasks have stopped reading the timeline's images and samples)
}

void Engine::onClipThreads(void* self, uint32_t threads) {  // non-RT, the audio thread not running
  static_cast<Engine*>(self)->timeline_->clipPlayer().setThreads(threads);
}

void Engine::setWorkers(AudioWorkers* workers) {  // MT.1, non-RT (the audio thread not running)
  workers_ = workers != nullptr ? workers : testWorkers_.get();
  if (program_) program_->setWorkers(workers_, true);  // PX.3: the device's pool (a deadline); AU.1: or the fallback
}

bool Engine::post(const TransportCommand& c) noexcept {  // UI thread (wait-free push + wake hook)
  const bool ok = timeline_->post(c);
  wake();
  return ok;
}

bool Engine::releaseAuditions() noexcept {  // UI thread (wait-free push + wake hook)
  const bool ok = auditionIn_.tryPush(AuditionRequest{kReleaseAuditions, 0.0f, 0.0f, 0});
  wake();
  return ok;
}

void Engine::panic() noexcept {  // UI thread (wait-free + wake hook)
  live_->requestPanic();
  panicReq_.fetch_add(1, std::memory_order_release);
  wake();
}

bool Engine::setParam(uint32_t index, float value) noexcept {  // UI thread (wait-free push + wake hook)
  if (!paramProducer_->ring.tryPush(ParamWrite{index, value})) {
    droppedParams_.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  wake();
  return true;
}

bool Engine::setParams(std::span<const ParamWrite> writes) noexcept {  // UI thread (wait-free push + wake hook)
  if (writes.empty()) return true;
  if (!paramProducer_->ring.tryPushAll(writes.data(), static_cast<uint32_t>(writes.size()))) {
    droppedParams_.fetch_add(static_cast<uint32_t>(writes.size()), std::memory_order_relaxed);
    return false;
  }
  wake();
  return true;
}

void Engine::growParamRing(uint32_t capacity) {  // UI thread (the producer)
  if (capacity <= paramProducer_->ring.capacity()) return;
  auto r = std::make_unique<ParamRing>(std::bit_ceil(std::min(capacity, 1u << 31)));
  paramProducer_->next.store(r.get(), std::memory_order_release);  // after every push into the old ring
  paramProducer_ = r.get();
  paramRings_.push_back(std::move(r));
}

uint32_t Engine::paramRingCapacity() const noexcept { return paramProducer_->ring.capacity(); }

bool Engine::audition(uint32_t slot, float hz, float velocity, uint32_t durationFrames, int16_t key, bool direct) noexcept {  // UI thread (wait-free push + wake hook)
  if (slot >= cfg_.maxSlots || !(hz > 0.0f) || !std::isfinite(hz)) return false;
  const bool ok = auditionIn_.tryPush(AuditionRequest{slot, hz, std::clamp(velocity, 1.0f, 127.0f), std::max(durationFrames, 1u), key, direct});
  wake();
  return ok;
}

void Engine::collect() {
  // M4: rings the audio thread has left (it reads paramConsumed_ and every ring after it).
  const ParamRing* reading = paramConsumed_.load(std::memory_order_acquire);
  while (paramRings_.size() > 1 && paramRings_.front().get() != reading) paramRings_.erase(paramRings_.begin());
  timeline_->collect();
  live_->collect(audioStopped());
  mts_->collect(audioStopped());  // VP.11
  recorder_->collect(audioStopped());
  if (program_) program_->collect();
  NoteStageChain* c = nullptr;  // AP.1: chains the audio thread replaced
  while (retiredStages_.tryPop(c)) {
    delete c;
    retireHeld_.fetch_sub(1, std::memory_order_relaxed);
  }
}

void Engine::audioOffline() noexcept {  // RT-safe
  // T3.17-fix1 (M3 review M15b): the device stopped (a reconfigure, a lost device, an idle suspend). A sounding
  // audition ends now: its note-off goes out with the next block that runs, whenever that is; one whose note-on was
  // never sent is dropped. The audio thread is not running, so its state may be touched here.
  for (uint32_t i = 0; i < numAuditions_;) {
    Audition& a = auditions_[i];
    if (!a.started) {
      a = auditions_[--numAuditions_];
      continue;
    }
    a.offTime = std::min(a.offTime, nextTime_);
    ++i;
  }
  live_->audioOffline(nextTime_);  // (before collect() may free everything: a held key points into a capture ring)
  audio_.store(kAudioStopped, std::memory_order_release);
  timeline_->audioOffline();
  if (program_) program_->audioOffline();
}

void Engine::audioOnline() noexcept {  // RT-safe
  timeline_->audioOnline();
  if (program_) program_->audioOnline();
  audio_.store(kAudioRunning, std::memory_order_release);
}

void Engine::onSlot(void* slot, int64_t sampleTime, uint32_t frames, EventBuffer& out) noexcept {  // RT-safe
  const SlotSource& s = *static_cast<const SlotSource*>(slot);
  Engine& e = *s.engine;
  SlotStages& st = e.stages_[s.slot];
  // OP.4: nothing can give this slot an event in this block: no note-stage chain (running or waiting to be taken),
  // no panic, no audition and no pending live note anywhere, and the timeline (run for this block already by the
  // block hook) has no event on its track. A track without a note edge under the playhead, i.e. nearly every track
  // in nearly every block, costs these loads instead of the merge below.
  if (st.cur == nullptr && st.next.load(std::memory_order_relaxed) == nullptr && !e.panicNow_ && e.numAuditions_ == 0 &&
      !e.live_->anyPending() && e.timeline_->noEventsAt(s.slot, sampleTime))
    return;
  // AP.1: the slot's note stages. A new chain is taken at the block start (when the retire ring has room); the old
  // one ends its notes at frame 0 and hands its key-held source notes on (note_stage.h "Handover").
  // MT.6: room for the 2 chains it may retire is reserved first (other slots' tasks push at the same time).
  auto reserve = [&e]() noexcept {
    if (e.retireHeld_.fetch_add(2, std::memory_order_relaxed) + 2 <= e.retiredStages_.capacity()) return true;
    e.retireHeld_.fetch_sub(2, std::memory_order_relaxed);
    return false;
  };
  if (st.next.load(std::memory_order_relaxed) != nullptr && reserve()) {
    NoteStageChain* next = st.next.exchange(nullptr, std::memory_order_acq_rel);
    NoteStageChain* old = st.cur;
    st.cur = next->size() > 0 ? next : nullptr;
    if (st.cur != nullptr) st.cur->input().clear();
    if (old != nullptr) {  // AP.2b: matching stages carry their running state over
      if (st.cur != nullptr) st.cur->takeOver(*old, 0, out, st.cur->input());
      else old->flush(0, out, out);
    }
    uint32_t unused = 2;
    if (old != nullptr && e.retiredStages_.tryPush(old)) --unused;
    if (st.cur == nullptr && e.retiredStages_.tryPush(next)) --unused;
    e.retireHeld_.fetch_sub(unused, std::memory_order_relaxed);
  } else if (st.cur != nullptr) {
    st.cur->input().clear();
  }
  NoteStageChain* const cur = st.cur;
  EventBuffer& merge = cur != nullptr ? cur->input() : out;
  if (e.panicNow_) {  // L16: first, so the block's own note-ons still start
    NoteEvent all;
    all.kind = NoteEventKind::AllNotesOff;
    merge.push(all);
  }
  const EventSource tl = e.timeline_->eventSource(s.slot);
  tl.fn(tl.user, sampleTime, frames, merge);
  // Auditions of this slot: the note-on at the first block after the request, the note-off at its time. MT.6: other
  // slots' tasks read the list at the same time, so an ended one is only flagged (Engine::process removes it after
  // the block, keeping the order) and nothing but this slot's entries is touched.
  // BR.AP: a direct audition (a drum pad's click) goes into the stages' output, past them (Engine::audition).
  const int64_t end = sampleTime + frames;
  bool direct = false;
  auto auditions = [&](bool past, EventBuffer& to) {
    for (uint32_t i = 0; i < e.numAuditions_; ++i) {
      Audition& a = e.auditions_[i];
      if (a.slot != s.slot || a.ended) continue;
      if (a.direct && cur != nullptr && !past) {
        direct = true;
        continue;
      }
      if (past && !a.direct) continue;
      if (!a.started) {
        NoteEvent on = noteOn(0, a.id, a.hz, a.velocity * (1.0f / 127.0f));
        on.key = a.key;  // DR.1
        to.push(on);
        a.started = true;
      }
      if (a.offTime < end) {
        to.push(noteOff(static_cast<uint32_t>(std::max<int64_t>(0, a.offTime - sampleTime)), a.id));
        a.ended = true;
        std::atomic_ref<uint64_t>(e.stats_.auditionOffs).fetch_add(1, std::memory_order_relaxed);
      }
    }
  };
  auditions(false, merge);
  e.live_->emit(s.slot, sampleTime, frames, merge);  // T6.4: live notes routed to this slot
  if (cur != nullptr) e.runStages(*cur, s.slot, sampleTime, frames, out);
  if (direct) auditions(true, out);
  if (EventProbe* pr = e.probes_[s.slot].load(std::memory_order_relaxed)) e.probe(*pr, out.list(), sampleTime);  // AP.7
}

void Engine::probe(EventProbe& p, const EventList& l, int64_t sampleTime) noexcept {  // RT-safe (preallocated)
  for (uint32_t i = 0; i < l.count; ++i) {
    if (p.entries.size() >= p.entries.capacity()) {
      ++p.dropped;
      continue;
    }
    const NoteEvent& ev = l.events[i];
    SampleTime song = -1;
    for (const TransportRun& r : timeline_->runs())
      if (r.kind == TransportRun::Song && ev.frame >= r.frame && ev.frame < r.frame + r.len) song = r.pos + (ev.frame - r.frame);
    p.entries.push_back({sampleTime + ev.frame, song, ev});
  }
}

void Engine::setEventProbe(uint32_t slot, EventProbe* probe) {  // AP.7: non-RT
  if (slot < cfg_.maxSlots) probes_[slot].store(probe, std::memory_order_relaxed);
}

void Engine::runStages(NoteStageChain& chain, uint32_t slot, int64_t sampleTime, uint32_t frames, EventBuffer& out) noexcept {  // RT-safe
  // AP.1: the block's clock as segments: the timeline's song runs, Free between them (stopped, counting in).
  ClockSegment segs[2 * Timeline::kMaxRuns + 1];
  NoteStageBlock b = timelineStageBlock(*timeline_, slot, sampleTime, frames, cfg_.sampleRate, segs);  // AP.8a L9: shared
  if (program_ != nullptr) {
    b.params = program_->projectParamsView();
    b.mods = program_->busValuesView();  // AP.2b: cables into note-device params, one block late
  }
  if (chain.run(b, out)) std::atomic_ref<bool>(stagesBusy_).store(true, std::memory_order_relaxed);  // (MT.6: any task)
}

void Engine::onHook(void* self, int64_t sampleTime, uint32_t frames, TransportSnapshot& transport,
                    std::span<float> params) noexcept {  // RT-safe
  Engine& e = *static_cast<Engine*>(self);
  e.timelineHook_.fn(e.timelineHook_.user, sampleTime, frames, transport, params);
  // T6.7: the monitor gates (a changed one is a param write), then the capture of what the transport just played.
  if (e.recorder_->monitor(*e.timeline_, params)) ++e.monitorWrites_;
  e.hookWrites_ = (e.timelineHook_.paramWrites != nullptr ? *e.timelineHook_.paramWrites : 0) + e.monitorWrites_;
  if (e.timeline_->recording()) e.recorder_->capture(*e.timeline_, sampleTime, frames, e.program_ ? e.program_->outputLatency() : 0u);
  e.mts_->process(params);  // VP.11: the MTS-ESP tables from this block's tuning params (before any plugin reads them)
  const std::span<const TransportRun> runs = e.timeline_->runs();  // empty while stopped
  if (runs.empty() || e.offline_) return;
  const bool song = e.metronome_->enabled();
  if (!song && runs.front().kind != TransportRun::CountIn) return;  // off, no count-in: nothing to click
  e.metronome_->schedule(sampleTime, runs, e.timeline_->tempoImage(), e.timeline_->countIn(), e.cfg_.sampleRate,
                         e.program_ ? e.program_->outputLatency() : 0u, song);
}

void Engine::onAfterUnits(void* self, int64_t sampleTime, uint32_t frames) noexcept {  // RT-safe
  Engine& e = *static_cast<Engine*>(self);
  if (e.timeline_->recording()) e.recorder_->captureSources(*e.timeline_, sampleTime, frames, e.program_ ? e.program_->outputLatency() : 0u);
}

const float* Engine::readSource(void* self, uint32_t source, uint16_t channel) noexcept {  // RT-safe
  const Engine& e = *static_cast<const Engine*>(self);
  return e.program_ ? e.program_->recordSource(source, channel) : nullptr;
}

void Engine::mixClicks(const AudioBlock& block) noexcept {  // RT-safe
  const uint32_t main = std::min(cfg_.numOut, block.numOut);
  if (clickPair_ && block.numOut >= main + 2) {  // the cue pair: always written whole while it is routed here
    float* pair[2] = {block.out[main], block.out[main + 1]};
    for (float* ch : pair) std::memset(ch, 0, sizeof(float) * block.frames);
    if (metronome_->pending()) metronome_->render(block.frameTime, block.frames, pair, 2);
    return;
  }
  if (metronome_->pending()) metronome_->render(block.frameTime, block.frames, block.out, main);
}

// EX.1: the capture's chunk buffers (renderOffline allocates them before the loop) and the write position in them.
struct Engine::CaptureRun {
  const BusCapture* cap = nullptr;
  std::vector<AlignedBuffer<float>> bufs;     // per bus: width channels of `chunk` frames
  std::vector<std::vector<float*>> channels;  // per bus: its channel pointers
  std::vector<ProjectProgram::CaptureTap> taps;
  uint32_t pos = 0;                           // frames of the current chunk captured
};

void Engine::process(const AudioBlock& device) noexcept {  // RT-safe
  // SW.J8: the calling thread's stack pre-faulted on its first block (a driver's thread is not ours); after that a TLS
  // load and a branch (pq/core/audio_stack.h).
  ensureAudioStack();
  ++stats_.blocks;
  if (program_ == nullptr) {
    processBlock(device);
    return;
  }
  const bool large = device.frames > kEngineSubBlockFrames;
  const bool split = large && (timeline_->subBlocksAhead(device.frames) || program_->busValuesNeedSubBlocks(stagesBusy_));
  // CP.10: where the loop wraps or a lane steps another block begins (a large block that stays whole has neither).
  if (!split && (large || timeline_->cutAhead(device.frames) == 0)) {
    processBlock(device);
    return;
  }
  // PX.8: the block as sub-blocks, each run as a device calling with kEngineSubBlockFrames would run it (pointers into
  // the device's buffers: frame offsets that are multiples of 16 keep their alignment).
  if (split) ++stats_.subBlockSplits;
  uint32_t least = 1;  // CP.10: the next step cuts at this frame of the sub-block or later
  const float* in[kMaxChannels];
  float* out[kMaxChannels];
  const uint32_t numIn = std::min(device.numIn, kMaxChannels), numOut = std::min(device.numOut, kMaxChannels);
  for (uint32_t f = 0; f < device.frames;) {
    uint32_t n = std::min(kEngineSubBlockFrames, device.frames - f);
    const uint32_t cut = timeline_->cutAhead(n, least);
    least = cut != 0 ? kCutApart : 1;
    if (cut != 0) {
      n = cut;
      ++stats_.cuts;
    }
    for (uint32_t c = 0; c < numIn; ++c) in[c] = device.in[c] != nullptr ? device.in[c] + f : nullptr;
    for (uint32_t c = 0; c < numOut; ++c) out[c] = device.out[c] + f;
    AudioBlock sub = device;
    sub.in = numIn != 0 ? in : device.in;
    sub.numIn = numIn;
    sub.out = out;
    sub.numOut = numOut;
    sub.frames = n;
    sub.frameTime = device.frameTime + f;
    sub.hostOffset = device.hostOffset + static_cast<int32_t>(f);
    if (capture_ != nullptr) {  // EX.1: an offline capture writes this sub-block at its offset in the chunk
      const uint64_t ran = program_->stats().blocks;
      program_->setCaptureOffset(capture_->pos + f);
      processBlock(sub);
      if (program_->stats().blocks == ran)  // asleep: the program did not run, the sub-block is silence
        for (const ProjectProgram::CaptureTap& t : capture_->taps)
          for (uint16_t c = 0; c < t.width; ++c) std::memset(t.dst[c] + capture_->pos + f, 0, sizeof(float) * n);
    } else {
      processBlock(sub);
    }
    f += n;
  }
}

void Engine::processBlock(const AudioBlock& device) noexcept {  // RT-safe
  // The engine's own time base (T3.17-fix1, M3 review M15b): monotonic whatever the device does (a reopened device
  // starts its frame count at 0 again), so audition note-offs and the units' sample time never go back.
  AudioBlock block = device;
  block.frameTime = nextTime_;
  nextTime_ += block.frames;
  recorder_->beginBlock(block);  // T6.7: the inputs of this block (engine time)
  bool activity = false;
  ParamWrite pw;
  if (program_) {
    std::span<float> pp;
    auto drain = [&](ParamRing& r) noexcept {
      while (r.ring.tryPop(pw)) {
        if (pp.empty()) pp = program_->projectParams();  // only in blocks with writes (L1: it counts as a change)
        if (pw.index >= pp.size()) {  // M4: a slot of a block reserved since this block started
          program_->adoptProjectParams();
          pp = program_->projectParams();
        }
        if (pw.index < pp.size()) pp[pw.index] = pw.value;
        ++stats_.paramWrites;
        activity = true;
      }
    };
    for (;;) {  // M4: a grown ring is chained behind the old one; the old one's writes come first
      drain(*paramConsumer_);
      ParamRing* next = paramConsumer_->next.load(std::memory_order_acquire);
      if (next == nullptr) break;
      drain(*paramConsumer_);  // what was pushed before `next` was set is visible now
      paramConsumer_ = next;
      paramConsumed_.store(next, std::memory_order_release);
    }
  }
  // L16: a panic: every slot's voices get an AllNotesOff this block (onSlot), the auditions end now.
  const uint32_t panic = panicReq_.load(std::memory_order_acquire);
  panicNow_ = panic != panicSeen_;
  if (panicNow_) {
    panicSeen_ = panic;
    ++stats_.panics;
    activity = true;
    for (uint32_t i = 0; i < numAuditions_; ++i) auditions_[i].offTime = std::min(auditions_[i].offTime, block.frameTime);
  }
  AuditionRequest ar;
  while (auditionIn_.tryPop(ar)) {
    activity = true;
    if (ar.slot == kReleaseAuditions) {  // AU.voices: the note-offs go out at once (≥ kAuditionMinMs after the onsets)
      const auto minFrames = static_cast<int64_t>(kAuditionMinMs * 1e-3 * cfg_.sampleRate);
      for (uint32_t i = 0; i < numAuditions_; ++i)
        auditions_[i].offTime = std::min(auditions_[i].offTime, std::max(block.frameTime, auditions_[i].onTime + minFrames));
      continue;
    }
    ++stats_.auditions;
    if (numAuditions_ == auditions_.size()) {  // full: end the oldest now (its note-off goes out next block)
      auditions_[0].offTime = block.frameTime;
    }
    if (numAuditions_ < auditions_.size()) {
      nextAuditionId_ = (nextAuditionId_ + 1) & 0x0FFFFFFFu;
      auditions_[numAuditions_++] =
          Audition{ar.slot, 0xF0000000u | nextAuditionId_, ar.hz, ar.velocity, block.frameTime + ar.frames, false, block.frameTime, false, ar.key, ar.direct};
    }
  }
  {  // T6.4: live input (MIDI ports, the computer keyboard)
    LiveInput::Block lb;
    lb.start = block.frameTime;
    lb.frames = block.frames;
    lb.hostTime = block.hostTime;
    lb.hostOffset = block.hostOffset;
    lb.playing = timeline_->playing();
    lb.songSample = timeline_->songSample();
    if (live_->process(lb)) activity = true;
    // VP.9: what the control mappings moved, into the project param block (as a UI param write would, a block later).
    if (const std::span<const LiveInput::ParamWrite> cw = live_->controlWrites(); !cw.empty() && program_) {
      std::span<float> pp = program_->projectParams();
      for (const LiveInput::ParamWrite& w : cw) {
        if (w.index >= pp.size()) {  // a slot of a block reserved since this block started (as the ring's writes)
          program_->adoptProjectParams();
          pp = program_->projectParams();
        }
        if (w.index < pp.size()) pp[w.index] = w.value;
      }
      stats_.paramWrites += cw.size();
      activity = true;
    }
    const HostClock& hc = live_->clock();  // VS.26
    const bool timed = block.hostTime != 0 && hc.known();
    timeline_->setHostTime(timed ? hc.hostAt(block.frameTime) : 0.0, hc.lateFrames());
  }
  const uint32_t w = wake_.load(std::memory_order_acquire);
  if (w != seenWake_) {
    seenWake_ = w;
    activity = true;
  }
  if (program_ == nullptr) {
    for (uint32_t c = 0; c < block.numOut; ++c) std::memset(block.out[c], 0, sizeof(float) * block.frames);
    return;
  }
  if (asleep_.load(std::memory_order_relaxed)) {
    if (!activity) {
      ++stats_.asleepBlocks;
      for (uint32_t c = 0; c < block.numOut; ++c) std::memset(block.out[c], 0, sizeof(float) * block.frames);
      return;
    }
    asleep_.store(false, std::memory_order_relaxed);
    ++stats_.wakes;
  }
  {
    AudioBlock main = block;  // the program plays the main channels; the click pair (if any) is the engine's
    main.numOut = std::min(block.numOut, cfg_.numOut);
    stagesBusy_ = false;  // AP.1: set by the slots' chains during the program
    program_->process(main);
    // MT.6: the auditions whose note-off went out this block (flagged by their slots' tasks), in order.
    // AF.0: and those due that no unit asked for (a track that plays nothing: an asked slot has ended them above); one
    // that had started and whose slot is not asked any more gets a second for its note-off (its unit may come back).
    const int64_t end = block.frameTime + static_cast<int64_t>(block.frames);
    const auto grace = static_cast<int64_t>(cfg_.sampleRate);
    uint32_t kept = 0;
    for (uint32_t i = 0; i < numAuditions_; ++i) {
      const Audition& a = auditions_[i];
      if (!a.ended && a.offTime + (a.started ? grace : 0) >= end) auditions_[kept++] = a;
    }
    numAuditions_ = kept;
  }
  if (clickPair_ || metronome_->pending()) mixClicks(block);  // T6.6
  // SW.B3: no NaN / ±inf reaches the device or an export. Math that blows up (a cable loop with gain above 1, 0 / 0 in a
  // Math circuit: plain float semantics, atoms.h, Q?-MX.2-c) plays 0 where it is non-finite; the state that latched it
  // stays (Reset State clears it, MX.19). One compare per sample, branch-free (v − v is 0 exactly when v is finite).
  {
    bool bad = false;
    for (uint32_t c = 0; c < block.numOut; ++c) {
      float* x = block.out[c];
      for (uint32_t f = 0; f < block.frames; ++f) {
        const float v = x[f];
        const bool finite = v - v == 0.0f;
        bad |= !finite;
        x[f] = finite ? v : 0.0f;
      }
    }
    if (bad) [[unlikely]]
      nonFinitePub_.store(++stats_.nonFiniteBlocks, std::memory_order_relaxed);
  }
  if (sleepFrames_ == 0) return;
  bool quiet = !activity && numAuditions_ == 0 && live_->idle() && !stagesBusy_ && !timeline_->playing() && !timeline_->countingIn() &&
               !metronome_->pending() && !recorder_->monitoring() && program_->quiet();  // T6.7: a monitored input
  if (quiet)
    for (uint32_t c = 0; c < block.numOut && quiet; ++c)
      for (uint32_t f = 0; f < block.frames; ++f)
        if (std::fabs(block.out[c][f]) > kSleepPeak) {
          quiet = false;
          break;
        }
  if (cfg_.views != nullptr) {  // BR22.F: a display on screen needs its signal
    if (const uint32_t a = cfg_.views->arrivals(); a != seenViews_) {
      seenViews_ = a;
      quiet = false;
    }
    if (!quiet) {
      viewStill_ = 0;
    } else {
      const TapActivity::Seen v = cfg_.views->take();
      if (v.moved) viewStill_ = 0;
      if (v.looked && static_cast<double>(viewStill_) < TapActivity::kHoldSeconds * cfg_.sampleRate) {
        viewStill_ += block.frames;
        quiet = false;
      }
    }
  }
  quietFrames_ = quiet ? quietFrames_ + block.frames : 0;
  if (quietFrames_ >= sleepFrames_) {
    asleep_.store(true, std::memory_order_relaxed);
    quietFrames_ = 0;
  }
}

void Engine::onCaptureBlock(void* self, const AudioBlock& b) noexcept {  // RT-safe
  Engine& e = *static_cast<Engine*>(self);
  CaptureRun& r = *e.capture_;
  const uint64_t ran = e.program_->stats().blocks;
  e.program_->setCaptureOffset(r.pos);
  e.process(b);
  if (e.program_->stats().blocks == ran)  // asleep: the program did not run, the block is silence
    for (const ProjectProgram::CaptureTap& t : r.taps)
      for (uint16_t c = 0; c < t.width; ++c) std::memset(t.dst[c] + r.pos, 0, sizeof(float) * b.frames);
  r.pos += b.frames;
}

Result<RenderStats> Engine::renderOffline(uint64_t frames, AudioSink& sink, uint32_t blockFrames, uint32_t chunkFrames,
                                          const BusCapture* capture) {
  if (program_ == nullptr) return Error{ErrorCode::InvalidArgument, "engine: renderOffline without a program", {}};
  detail::RenderLoop loop;  // the one offline loop (render_loop.h), as engine::renderOffline
  loop.callback = callback();
  loop.numChannels = cfg_.numOut;
  loop.sampleRate = cfg_.sampleRate;
  loop.frames = frames;
  loop.blockFrames = blockFrames != 0 ? blockFrames : cfg_.blockFrames;
  loop.chunkFrames = chunkFrames;
  loop.startFrame = nextTime_;  // informational: process() keeps its own time base (engine time continues)
  loop.between = [](void* self, int64_t next) {
    Engine& e = *static_cast<Engine*>(self);
    e.collect();
    if (e.offlineBetween_ != nullptr) e.offlineBetween_(e.offlineBetweenUser_, next);  // VP.13a: the plugin pool's pump
  };
  loop.user = this;
  CaptureRun run;
  const auto rate = static_cast<uint32_t>(std::lround(cfg_.sampleRate));
  if (capture != nullptr && !capture->buses.empty()) {
    const BusCapture& cap = *capture;
    const ProjectLayout& layout = program_->layout();
    if (cap.sinks.size() != cap.buses.size())
      return Error{ErrorCode::InvalidArgument, "engine: renderOffline capture needs one sink per bus", {}};
    // The chunk as runRenderLoop rounds it (whole blocks).
    const uint32_t block = std::max(loop.blockFrames, 1u);
    const uint32_t chunk = std::max(block, (std::max(chunkFrames, 1u) + block - 1) / block * block);
    run.cap = capture;
    run.bufs.reserve(cap.buses.size());
    for (size_t i = 0; i < cap.buses.size(); ++i) {
      const uint32_t b = cap.buses[i];
      if (b >= layout.busWidth.size() || cap.sinks[i] == nullptr)
        return Error{ErrorCode::InvalidArgument, "engine: renderOffline capture of bus " + std::to_string(b) +
                                                     " (the layout has " + std::to_string(layout.busWidth.size()) + ")", {}};
      const uint16_t w = layout.busWidth[b];
      run.bufs.emplace_back(static_cast<size_t>(w) * chunk);
      std::vector<float*> ch(w);
      for (uint16_t c = 0; c < w; ++c) ch[c] = run.bufs.back().data() + static_cast<size_t>(c) * chunk;
      run.channels.push_back(std::move(ch));
    }
    for (size_t i = 0; i < cap.buses.size(); ++i)
      run.taps.push_back({cap.buses[i], layout.busWidth[cap.buses[i]], run.channels[i].data()});
    for (size_t i = 0; i < cap.buses.size(); ++i)
      if (auto s = cap.sinks[i]->begin(layout.busWidth[cap.buses[i]], rate, frames); !s) return s.error();
    program_->setCapture(run.taps);
    capture_ = &run;
    loop.callback = {&Engine::onCaptureBlock, this};
    loop.beforeWrite = [](void* self, uint32_t n) -> Status {
      CaptureRun& r = *static_cast<Engine*>(self)->capture_;
      r.pos = 0;
      for (size_t i = 0; i < r.taps.size(); ++i)
        if (auto s = r.cap->sinks[i]->write(r.channels[i].data(), n); !s) return s;
      return Ok{};
    };
  }
  beginOffline();
  offline_ = true;  // T6.6: an offline render never clicks
  metronome_->clear();
  auto r = detail::runRenderLoop(loop, sink);
  offline_ = false;
  endOffline();
  if (capture_ != nullptr) {
    program_->setCapture({});
    capture_ = nullptr;
    if (r)
      for (AudioSink* s : run.cap->sinks)
        if (auto e = s->end(); !e) return e.error();
  }
  return r;
}

bool Engine::settle(double maxSeconds, const std::atomic<bool>* stop) {  // non-RT
  if (program_ == nullptr || asleep()) return true;
  const uint32_t block = cfg_.blockFrames, outs = std::min(cfg_.numOut, kMaxChannels);
  const uint32_t stride = (block + 15u) & ~15u;
  AlignedBuffer<float> buf(static_cast<size_t>(stride) * std::max(outs, 1u));
  float* out[kMaxChannels] = {};
  for (uint32_t c = 0; c < outs; ++c) out[c] = buf.data() + static_cast<size_t>(stride) * c;
  audioOnline();
  {
    DenormalGuard denormals;
    RtScope rt;
    for (double left = maxSeconds * cfg_.sampleRate; left > 0.0 && !asleep(); left -= block) {
      if (stop != nullptr && stop->load(std::memory_order_acquire)) break;
      process(AudioBlock{nullptr, 0, out, outs, block, nextTime_});
    }
  }
  audioOffline();
  return asleep();
}

// MT.1 / MT.5 (L3): the program's task graph on the offline pool (every core but the reserved ones by default) for a
// run of renders, the device's pool put back after the outermost.
void Engine::beginOffline() {  // non-RT
  if (offlineDepth_++ != 0) return;
  if (cfg_.offlineWorkers.threads != 1) {
    if (!offlineWorkers_) {
      AudioWorkers::Config wc = cfg_.offlineWorkers;
      const uint32_t logical = AudioWorkers::logicalCores();
      if (wc.threads == 0) wc.threads = logical > AudioWorkers::kReservedCores ? logical - AudioWorkers::kReservedCores : 1u;
      wc.realtime = false;
      if (auto w = AudioWorkers::create(wc); w.ok()) offlineWorkers_ = std::move(w.value());
    }
    if (program_ && offlineWorkers_) program_->setWorkers(offlineWorkers_.get());
  } else if (program_) {
    program_->setWorkers(nullptr);
  }
}

void Engine::endOffline() {  // non-RT
  if (offlineDepth_ == 0 || --offlineDepth_ != 0) return;
  if (program_) program_->setWorkers(workers_, true);  // PX.3: back on the device's pool
}

}  // namespace pq::engine
