#include "pq/plugins/hosted_plugin.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <thread>

#include "pq/engine/note_events.h"
#include "pq/engine/program_image.h"

namespace pq::plugins {

namespace {
constexpr uint32_t kNoId = 0xFFFFFFFFu;
}

Result<std::unique_ptr<HostedPlugin>> HostedPlugin::create(const PluginDescriptor& d, double sampleRate,
                                                           uint32_t maxBlockFrames, bool offline,
                                                           const std::function<void(PluginInstance&)>& prepare) {
  auto inst = PluginInstance::create(d);
  if (!inst) return std::move(inst).error();
  std::unique_ptr<HostedPlugin> h(new HostedPlugin());
  h->desc_ = d;
  h->offline_ = offline;
  h->minTail_ = static_cast<uint64_t>(kMinTailSeconds * sampleRate);
  h->inst_ = std::move(*inst);
  if (prepare) prepare(*h->inst_);  // VP.4b: state and values before the first activation
  if (Status s = h->inst_->activate(sampleRate, maxBlockFrames, offline); !s.ok()) return s.error();
  h->slot_ = std::make_unique<engine::PluginSlot>(maxBlockFrames, &HostedPlugin::processFn, h.get(),
                                                  d.category == PluginCategory::Effect);
  // VP.13a (review M2): Tuning only when the plugin is known to follow the tuning expression.
  h->pitchMode_.store(d.noteTuningVerified ? PitchOutMode::Tuning : PitchOutMode::Mpe, std::memory_order_relaxed);
  if (d.format == PluginFormat::Vst3) {  // review M3: what the processor is given, for the edit controller
    h->sent_ = std::make_unique<Sent[]>(kSent);
    h->heard_ = std::make_unique<float[]>(kSent);
    std::fill_n(h->heard_.get(), kSent, std::numeric_limits<float>::quiet_NaN());
  }
  h->refreshLatencyAndTail();
  return h;
}

std::unique_ptr<HostedPlugin> HostedPlugin::missing(const PluginDescriptor& d, uint32_t maxBlockFrames) {
  std::unique_ptr<HostedPlugin> h(new HostedPlugin());
  h->desc_ = d;
  h->slot_ = std::make_unique<engine::PluginSlot>(maxBlockFrames, &HostedPlugin::processFn, h.get(),
                                                  d.category == PluginCategory::Effect);
  h->latency_.store(0);
  return h;
}

HostedPlugin::~HostedPlugin() {
  if (inst_) awaitStop();
  if (slot_) slot_->suspend();
  inst_.reset();  // deactivates, closes its editor, unloads
}

void HostedPlugin::requestStop() noexcept {
  if (inst_ && !offline_ && inst_->active() && inst_->processingStarted()) inst_->requestStop();
}

void HostedPlugin::awaitStops(std::span<HostedPlugin* const> plugins) {
  using Clock = std::chrono::steady_clock;
  const auto start = Clock::now();
  auto quietSince = start;
  auto runs = [&] {
    uint64_t n = 0;
    for (const HostedPlugin* p : plugins) n += p->runs_.load(std::memory_order_relaxed);
    return n;
  };
  uint64_t seen = runs();
  for (;;) {
    bool waiting = false;
    for (const HostedPlugin* p : plugins)
      waiting = waiting || (p->inst_ && p->inst_->stopPending() && p->inst_->processingStarted());
    if (!waiting) return;
    const auto now = Clock::now();
    // No call for ~12 ms (more than a 512-frame block at 44.1 kHz): the audio is not running them; deactivate stops
    // them on this thread instead. A hard limit besides.
    if (now - quietSince > std::chrono::milliseconds(12) || now - start > std::chrono::milliseconds(100)) return;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (const uint64_t n = runs(); n != seen) {
      seen = n;
      quietSince = Clock::now();
    }
  }
}

void HostedPlugin::awaitStop() {
  requestStop();
  HostedPlugin* self = this;
  awaitStops({&self, 1});
}

void HostedPlugin::shutdown() {
  if (inst_) awaitStop();
  slot_->suspend();
  slot_->setRinging(false);
  inst_.reset();
}

void HostedPlugin::resetIdle() noexcept {
  quietFrames_ = 0;
  ringFrames_ = kNeverRang;
  sleeping_ = false;
}

Status HostedPlugin::restart(double sampleRate, uint32_t maxBlockFrames, bool offline, bool rescan) {
  if (!inst_) return Ok{};
  awaitStop();
  slot_->suspend();
  inst_->deactivate();
  if (rescan) {  // VP.13a (review L5): the buses as the plugin has them now (run() reads desc_ while not suspended)
    inst_->rescanBuses();
    inst_->describeInto(desc_);
  }
  offline_ = offline;
  minTail_ = static_cast<uint64_t>(kMinTailSeconds * sampleRate);
  Status s = inst_->activate(sampleRate, maxBlockFrames, offline);
  // VP.13a (review M1): what the activation announced is read just below (refresh); left raised, the pump would
  // restart again — forever for a plugin that announces its latency in every activate.
  (void)inst_->requests().takeFlags(request::kLatencyChanged | request::kTailChanged);
  // The audio thread's note table and idle state describe the old activation.
  pitch_.reset();
  resetIdle();
  refreshLatencyAndTail();
  slot_->resume();
  return s;
}

Status HostedPlugin::loadState(std::span<const uint8_t> blob) {
  if (!inst_) return Error{ErrorCode::NotFound, "the plugin is not loaded"};
  slot_->suspend();
  Status s = inst_->loadState(blob);
  resetIdle();  // (the state may make it sound)
  slot_->resume();
  return s;
}

void HostedPlugin::rebuildParams() {
  if (!inst_) return;
  slot_->suspend();
  inst_->rebuildParams();
  slot_->resume();
}

void HostedPlugin::refreshLatencyAndTail() {
  if (!inst_ || !inst_->active()) return;
  latency_.store(inst_->latency(), std::memory_order_relaxed);
  tail_.store(inst_->tail(), std::memory_order_relaxed);
}

uint32_t HostedPlugin::syncController() {
  if (!inst_ || !sent_) return 0;
  uint32_t n = 0;
  for (uint32_t i = 0; i < kSent; ++i) {
    const uint32_t id = sent_[i].id.load(std::memory_order_acquire);
    if (id == kNoId) continue;
    const float v = sent_[i].value.load(std::memory_order_relaxed);
    if (v == heard_[i]) continue;
    heard_[i] = v;
    inst_->setControllerParam(id, v);
    ++n;
  }
  return n;
}

void HostedPlugin::controllerHeard() {
  if (!sent_) return;
  for (uint32_t i = 0; i < kSent; ++i)
    if (sent_[i].id.load(std::memory_order_acquire) != kNoId) heard_[i] = sent_[i].value.load(std::memory_order_relaxed);
}

void HostedPlugin::delivered(uint32_t id, float value) noexcept {  // RT-safe
  // Open addressing, linear probe; an id keeps its entry (the audio thread is the one writer of ids).
  uint32_t h = (id * 2654435761u) >> 24;  // 8 bits: kSent = 256
  for (uint32_t probe = 0; probe < kSent; ++probe, h = (h + 1) & (kSent - 1)) {
    Sent& s = sent_[h];
    const uint32_t cur = s.id.load(std::memory_order_relaxed);
    if (cur == id) {
      s.value.store(value, std::memory_order_relaxed);
      return;
    }
    if (cur == kNoId) {
      s.value.store(value, std::memory_order_relaxed);
      s.id.store(id, std::memory_order_release);  // the value first: the reader loads the id with acquire
      return;
    }
  }
}

bool HostedPlugin::processFn(void* user, const engine::PluginCall& c) noexcept {  // RT-safe
  return static_cast<HostedPlugin*>(user)->run(c);
}

bool HostedPlugin::run(const engine::PluginCall& c) noexcept {  // RT-safe
  runs_.fetch_add(1, std::memory_order_relaxed);
  if (!inst_ || !inst_->active()) return false;
  if (inst_->stopPending()) {  // VP.13a (review L1): stop_processing here, on the audio thread
    inst_->stopOnAudioThread();
    return false;
  }
  uint32_t n = 0;
  const bool laterParams = c.numParams != 0 && c.params[c.numParams - 1].offset != 0;  // PX.8
  for (uint32_t k = 0; k < c.numParams && n < kMaxEventsPerBlock; ++k) {
    PluginEvent& e = events_[n++];
    e = PluginEvent{};
    e.offset = c.params[k].offset;  // PX.8: ascending (a cable-driven param every 64 frames)
    e.kind = PluginEvent::Kind::Param;
    e.paramId = c.params[k].id;
    e.value = c.params[k].value;
    if (sent_) delivered(c.params[k].id, c.params[k].value);  // review M3
  }
  const uint32_t paramEvents = n;
  // Notes (VP.5): the pitch-out translator (pitch_out.h).
  if (desc_.noteIn > 0) {
    const PitchOutMode mode = pitchMode_.load(std::memory_order_relaxed);
    pitch_.setMts(mtsOut_.load(std::memory_order_relaxed), mtsChannel_.load(std::memory_order_relaxed));  // VP.11
    n = pitch_.run(mode, c.ctx != nullptr ? c.ctx->events : nullptr, c.frames, events_, n, kMaxEventsPerBlock);
    if (mode == PitchOutMode::MtsEsp) offTable_.store(pitch_.offTable(), std::memory_order_relaxed);
    // PX.8: params past offset 0 and the notes are each ascending: merge them in place (a stable insertion sort; the
    // CLAP event list must be in time order). Only in a call with such params and notes.
    if (laterParams && n > c.numParams)
      for (uint32_t i = 1; i < n; ++i) {
        const PluginEvent e = events_[i];
        uint32_t j = i;
        for (; j > 0 && events_[j - 1].offset > e.offset; --j) events_[j] = events_[j - 1];
        events_[j] = e;
      }
  }
  // Idle by tail (header comment). VP.13a (review M5): a wake request calls it this block.
  const uint32_t tail = tail_.load(std::memory_order_relaxed);
  const bool woken = wake_.load(std::memory_order_relaxed) && wake_.exchange(false, std::memory_order_acq_rel);
  const bool playing = c.ctx != nullptr && c.ctx->transport.playing;
  const bool started = playing && !wasPlaying_;  // BR22.M: a sequencer inside it may begin
  wasPlaying_ = playing;
  const bool editor = editorOpen_.load(std::memory_order_relaxed);
  const bool quietIn = c.inSilent && n == 0 && pitch_.held() == 0 && !inst_->hasPendingParams() && !woken && !started && !editor;
  // BR22.M: the tail it reports is a lower bound.
  const uint64_t window = (tail == kInfiniteTail ? minTail_ : std::max<uint64_t>(tail, minTail_)) +
                          latency_.load(std::memory_order_relaxed) + c.frames;
  // Something to ring from: sound, a note, a hand in its editor (a knob, a wake or Play alone: only if it then sounds,
  // so an export's settling does not wait 10 s for a plugin that has played nothing).
  const bool fed = !c.inSilent || n > paramEvents || pitch_.held() != 0 || editor;
  if (!quietIn) {
    quietFrames_ = 0;
    sleeping_ = false;
  } else if (sleeping_ || (quietFrames_ >= window && !(playing && tail == kInfiniteTail))) {
    slot_->setRinging(false);
    for (uint32_t ch = 0; ch < c.numOut; ++ch)
      if (c.out[ch] != nullptr) std::memset(c.out[ch], 0, sizeof(float) * c.frames);
    idleBlocks_.fetch_add(1, std::memory_order_relaxed);
    return true;
  }
  ProcessBlock b;
  b.frames = c.frames;
  b.in = c.in;
  b.inChannels = desc_.mainIn > 0 ? engine::kPluginChannels : 0;
  b.sidechain = c.sc;
  b.sidechainChannels = desc_.sidechainIn > 0 ? engine::kPluginChannels : 0;
  b.out = c.out;
  b.outChannels = c.numOut;
  b.events = events_;
  b.eventCount = n;
  if (c.ctx != nullptr) {
    const engine::TransportSnapshot& t = c.ctx->transport;
    b.transport.tempo = t.bpm;
    b.transport.ppqPos = t.beat;
    b.transport.samplePos = t.songSample;  // SW.1 (review SW-B-02): the song's, not the engine's running count
    b.transport.steadyPos = c.ctx->sampleTime;
    b.transport.playing = t.playing;
    b.transport.timeSigNum = t.barNumerator;
    b.transport.timeSigDen = t.barDenominator;
    b.transport.barStartPpq = t.barStartBeat;
    b.transport.loopActive = t.loopActive;
    b.transport.loopStartPpq = t.loopStartBeat;
    b.transport.loopEndPpq = t.loopEndBeat;
    b.transport.loopStartSample = t.loopStartSample;
    b.transport.loopEndSample = t.loopEndSample;
  }
  const ProcessStatus st = inst_->process(b);
  if (st == ProcessStatus::Error || st == ProcessStatus::NotActive) return false;
  if (fed) {
    ringFrames_ = 0;
    slot_->setRinging(true);
  } else {
    float peak = 0.0f;
    for (uint32_t ch = 0; ch < c.numOut; ++ch) {
      if (c.out[ch] == nullptr) continue;  // VP.13a (review L8): as the idle path above
      for (uint32_t f = 0; f < c.frames; ++f) peak = std::max(peak, std::fabs(c.out[ch][f]));
    }
    if (quietIn) {
      quietFrames_ = peak == 0.0f ? quietFrames_ + c.frames : 0;
      sleeping_ = peak == 0.0f && st == ProcessStatus::Sleep;
    }
    // BR22.M: for the engine's gate anything under -120 dB is silence, as there (a plugin's dither is no tail).
    ringFrames_ = peak <= 1e-6f ? ringFrames_ + c.frames : 0;
    slot_->setRinging(!sleeping_ && ringFrames_ < window);
  }
  return true;
}

}  // namespace pq::plugins
