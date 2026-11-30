#include "pq/plugins/hosted_plugin.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "pq/engine/note_events.h"
#include "pq/engine/program_image.h"

namespace pq::plugins {

int16_t nearestKey(float hz) noexcept {  // RT-safe
  if (!(hz > 0.0f)) return 0;
  const double k = std::round(69.0 + 12.0 * std::log2(double(hz) / 440.0));
  return static_cast<int16_t>(std::clamp(k, 0.0, 127.0));
}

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
  numHeld_ = 0;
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
  // Notes (VP.4: plain on / off, the nearest 12-TET key; VP.5 adds the pitch-out modes).
  const engine::EventList* list = c.ctx != nullptr ? c.ctx->events : nullptr;
  if (list != nullptr && desc_.noteIn > 0) {
    for (uint32_t i = 0; i < list->count && n < kMaxEventsPerBlock; ++i) {
      const engine::NoteEvent& ne = list->events[i];
      const uint32_t at = std::min(ne.frame, c.frames > 0 ? c.frames - 1 : 0u);
      switch (ne.kind) {
        case engine::NoteEventKind::NoteOn: {
          const int16_t key = nearestKey(ne.hz);
          if (numHeld_ == kHeld) {  // forget the oldest
            std::memmove(held_, held_ + 1, sizeof(Held) * (kHeld - 1));
            --numHeld_;
          }
          held_[numHeld_++] = Held{ne.noteId, key};
          PluginEvent& e = events_[n++];
          e = PluginEvent{};
          e.offset = at;
          e.kind = PluginEvent::Kind::NoteOn;
          e.key = key;
          e.noteId = static_cast<int32_t>(ne.noteId & 0x7FFFFFFFu);
          e.value = std::clamp(double(ne.velocity), 0.0, 1.0);
          break;
        }
        case engine::NoteEventKind::NoteOff: {
          for (uint32_t h = 0; h < numHeld_; ++h) {
            if (held_[h].id != ne.noteId) continue;
            PluginEvent& e = events_[n++];
            e = PluginEvent{};
            e.offset = at;
            e.kind = PluginEvent::Kind::NoteOff;
            e.key = held_[h].key;
            e.noteId = static_cast<int32_t>(ne.noteId & 0x7FFFFFFFu);
            e.value = std::clamp(double(ne.velocity), 0.0, 1.0);
            held_[h] = held_[--numHeld_];
            break;
          }
          break;
        }
        case engine::NoteEventKind::AllNotesOff:
        case engine::NoteEventKind::AllSoundOff: {
          for (uint32_t h = 0; h < numHeld_ && n < kMaxEventsPerBlock; ++h) {
            PluginEvent& e = events_[n++];
            e = PluginEvent{};
            e.offset = at;
            e.kind = PluginEvent::Kind::NoteOff;
            e.key = held_[h].key;
            e.noteId = static_cast<int32_t>(held_[h].id & 0x7FFFFFFFu);
          }
          numHeld_ = 0;
          break;
        }
        case engine::NoteEventKind::Pitch:
        case engine::NoteEventKind::Gain:
        case engine::NoteEventKind::Sync:
        case engine::NoteEventKind::Pressure:  // VP.10b: per-note expression goes out with VP.5 (pitch out)
        case engine::NoteEventKind::Timbre: break;  // VP.5 (pitch out)
      }
    }
  }
  // Idle by tail (header comment).
  const uint32_t tail = tail_.load(std::memory_order_relaxed);
  const bool quietIn = c.inSilent && n == 0 && numHeld_ == 0 && tail != kInfiniteTail && !inst_->hasPendingParams();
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
