#include "pq/plugins/hosted_plugin.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "pq/engine/note_events.h"
#include "pq/engine/program_image.h"

namespace pq::plugins {

Result<std::unique_ptr<HostedPlugin>> HostedPlugin::create(const PluginDescriptor& d, double sampleRate,
                                                           uint32_t maxBlockFrames, bool offline,
                                                           const std::function<void(PluginInstance&)>& prepare) {
  auto inst = PluginInstance::create(d);
  if (!inst) return std::move(inst).error();
  std::unique_ptr<HostedPlugin> h(new HostedPlugin());
  h->desc_ = d;
  h->inst_ = std::move(*inst);
  if (prepare) prepare(*h->inst_);  // VP.4b: state and values before the first activation
  if (Status s = h->inst_->activate(sampleRate, maxBlockFrames, offline); !s.ok()) return s.error();
  h->slot_ = std::make_unique<engine::PluginSlot>(maxBlockFrames, &HostedPlugin::processFn, h.get(),
                                                  d.category == PluginCategory::Effect);
  h->pitchMode_.store(d.noteExpressionTuning ? PitchOutMode::Tuning : PitchOutMode::Mpe, std::memory_order_relaxed);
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
  if (slot_) slot_->suspend();
  inst_.reset();  // deactivates, closes its editor, unloads
}

void HostedPlugin::shutdown() {
  slot_->suspend();
  inst_.reset();
}

Status HostedPlugin::restart(double sampleRate, uint32_t maxBlockFrames, bool offline) {
  if (!inst_) return Ok{};
  slot_->suspend();
  inst_->deactivate();
  Status s = inst_->activate(sampleRate, maxBlockFrames, offline);
  // The audio thread's note table and idle state describe the old activation.
  pitch_.reset();
  quietFrames_ = 0;
  sleeping_ = false;
  refreshLatencyAndTail();
  slot_->resume();
  return s;
}

void HostedPlugin::refreshLatencyAndTail() {
  if (!inst_ || !inst_->active()) return;
  latency_.store(inst_->latency(), std::memory_order_relaxed);
  tail_.store(inst_->tail(), std::memory_order_relaxed);
}

bool HostedPlugin::processFn(void* user, const engine::PluginCall& c) noexcept {  // RT-safe
  return static_cast<HostedPlugin*>(user)->run(c);
}

bool HostedPlugin::run(const engine::PluginCall& c) noexcept {  // RT-safe
  if (!inst_ || !inst_->active()) return false;
  uint32_t n = 0;
  for (uint32_t k = 0; k < c.numParams && n < kMaxEventsPerBlock; ++k) {
    PluginEvent& e = events_[n++];
    e = PluginEvent{};
    e.offset = 0;
    e.kind = PluginEvent::Kind::Param;
    e.paramId = c.params[k].id;
    e.value = c.params[k].value;
  }
  // Notes (VP.5): the pitch-out translator (pitch_out.h).
  if (desc_.noteIn > 0) {
    const PitchOutMode mode = pitchMode_.load(std::memory_order_relaxed);
    pitch_.setMts(mtsOut_.load(std::memory_order_relaxed), mtsChannel_.load(std::memory_order_relaxed));  // VP.11
    n = pitch_.run(mode, c.ctx != nullptr ? c.ctx->events : nullptr, c.frames, events_, n, kMaxEventsPerBlock);
    if (mode == PitchOutMode::MtsEsp) offTable_.store(pitch_.offTable(), std::memory_order_relaxed);
  }
  // Idle by tail (header comment).
  const uint32_t tail = tail_.load(std::memory_order_relaxed);
  const bool quietIn = c.inSilent && n == 0 && pitch_.held() == 0 && tail != kInfiniteTail && !inst_->hasPendingParams();
  if (!quietIn) {
    quietFrames_ = 0;
    sleeping_ = false;
  } else if (sleeping_ ||
             quietFrames_ >= uint64_t(tail) + latency_.load(std::memory_order_relaxed) + c.frames) {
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
    b.transport.samplePos = c.ctx->sampleTime;
    b.transport.playing = t.playing;
    b.transport.timeSigNum = std::max(1, static_cast<int32_t>(std::lround(t.beatsPerBar)));
  }
  const ProcessStatus st = inst_->process(b);
  if (st == ProcessStatus::Error || st == ProcessStatus::NotActive) return false;
  if (quietIn) {
    bool outSilent = true;
    for (uint32_t ch = 0; ch < c.numOut && outSilent; ++ch)
      for (uint32_t f = 0; f < c.frames; ++f)
        if (c.out[ch][f] != 0.0f) {
          outSilent = false;
          break;
        }
    quietFrames_ = outSilent ? quietFrames_ + c.frames : 0;
    sleeping_ = outSilent && st == ProcessStatus::Sleep;
  }
  return true;
}

}  // namespace pq::plugins
