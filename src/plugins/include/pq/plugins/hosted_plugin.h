#pragma once

// A plugin as the engine plays it (VP.4, docs/plans/VP.md D3; ARCHITECTURE "Plugin hosting"): one PluginInstance (or
// none: a missing plugin) behind one engine::PluginSlot, the slot's ProcessFn translating a `plugin` op's call into
// the instance's ProcessBlock: the bus buffers as they are (planar, in place), the changed params as Param events at
// offset 0, the block's note events through its PitchOut (VP.5, pq/plugins/pitch_out.h: Mpe / Tuning / Raw), the
// transport. Owned by the app's PluginPool (pq/app/plugin_pool.h), outside every compiled image.
//
// Idle by tail: with silent input, no events, no held note, no param value set on the instance since its last block
// (VP.4b: an editor's or the host's setParam wakes it) and a silent output, the instance is not called once the
// input has been silent for its tail + latency + one block (an infinite tail: always called; CLAP_PROCESS_SLEEP:
// skipped from that block on); its outputs are zero meanwhile.
//
// Threads: create / restart / setTail / setLatency on the main thread; process (through the slot) on any one audio
// worker. RT: the ProcessFn is RT-safe in our code; the plugin call runs under RtTrapSuspend (instance.h).

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>

#include "pq/core/result.h"
#include "pq/engine/plugin_slot.h"
#include "pq/plugins/descriptor.h"
#include "pq/plugins/events.h"
#include "pq/plugins/instance.h"
#include "pq/plugins/pitch_out.h"

namespace pq::plugins {

class HostedPlugin {
public:
  // Creates and activates the instance (main thread). Errors: the instance's (the plugin is missing or fails).
  // VP.4b: `prepare` runs on the created instance before it is activated (its state and the document's values: a
  // latency they set is reported from the first activation on, also by a CLAP, which applies params at once while
  // inactive and asks for a restart while active).
  static Result<std::unique_ptr<HostedPlugin>> create(const PluginDescriptor& d, double sampleRate,
                                                      uint32_t maxBlockFrames, bool offline = false,
                                                      const std::function<void(PluginInstance&)>& prepare = {});
  // A plugin that is not there: a slot that passes the main input through (an effect) or gives silence (an
  // instrument), never blocking a project from loading.
  static std::unique_ptr<HostedPlugin> missing(const PluginDescriptor& d, uint32_t maxBlockFrames);
  ~HostedPlugin();
  HostedPlugin(const HostedPlugin&) = delete;
  HostedPlugin& operator=(const HostedPlugin&) = delete;

  engine::PluginSlot& slot() noexcept { return *slot_; }
  PluginInstance* instance() noexcept { return inst_.get(); }
  const PluginDescriptor& descriptor() const noexcept { return desc_; }
  bool isMissing() const noexcept { return inst_ == nullptr; }

  // Main thread: deactivate → activate at a new rate / block / mode (a device restart, an offline render, a VST3
  // restartComponent). The slot passes through meanwhile.
  Status restart(double sampleRate, uint32_t maxBlockFrames, bool offline = false);
  // Main thread: the instance destroyed (deactivated, unloaded); the slot passes through from now on and stays valid
  // (an image may still call it).
  void shutdown();
  // Main thread: what the plugin reports now (also refreshed by restart()).
  uint32_t latency() const noexcept { return latency_.load(std::memory_order_relaxed); }
  void refreshLatencyAndTail();

  // Statistics (relaxed): blocks skipped by the idle rule, note events dropped (the block's table was full).
  uint64_t idleBlocks() const noexcept { return idleBlocks_.load(std::memory_order_relaxed); }

  // VP.5: the pitch-out mode the next block plays (any thread; the document's setting through PluginPool::sync). A
  // change ends every held note in the old mode first.
  void setPitchOut(PitchOutMode m) noexcept { pitchMode_.store(m, std::memory_order_relaxed); }
  PitchOutMode pitchOutMode() const noexcept { return pitchMode_.load(std::memory_order_relaxed); }
  // VP.11 (pitch_out.h MtsEsp; any thread): the MTS-ESP output its key choice reads (the link's; null: none) and the
  // table / MIDI channel its notes use (0: the default table; k: channel k's multi-channel table).
  void setMts(const engine::MtsOutput* out, uint8_t channel) noexcept {
    mtsOut_.store(out, std::memory_order_relaxed);
    mtsChannel_.store(channel, std::memory_order_relaxed);
  }
  uint8_t mtsChannel() const noexcept { return mtsChannel_.load(std::memory_order_relaxed); }
  // VP.11: notes played at their key's table pitch in MtsEsp mode (PitchOut::offTable; any thread, relaxed).
  uint64_t offTableNotes() const noexcept { return offTable_.load(std::memory_order_relaxed); }
  // Tests: the audio thread's translator (read between blocks).
  const PitchOut& pitchOut() const noexcept { return pitch_; }

private:
  HostedPlugin() = default;
  static bool processFn(void* user, const engine::PluginCall& c) noexcept;  // RT-safe
  bool run(const engine::PluginCall& c) noexcept;                           // RT-safe

  PluginDescriptor desc_;
  std::unique_ptr<PluginInstance> inst_;
  std::unique_ptr<engine::PluginSlot> slot_;
  std::atomic<uint32_t> latency_{0};
  std::atomic<uint32_t> tail_{0};
  std::atomic<uint64_t> idleBlocks_{0};
  std::atomic<PitchOutMode> pitchMode_{PitchOutMode::Mpe};
  std::atomic<const engine::MtsOutput*> mtsOut_{nullptr};  // VP.11
  std::atomic<uint8_t> mtsChannel_{0};
  std::atomic<uint64_t> offTable_{0};
  // Audio-thread state.
  PluginEvent events_[kMaxEventsPerBlock];
  PitchOut pitch_;  // VP.5
  uint64_t quietFrames_ = 0;
  bool sleeping_ = false;
};

}  // namespace pq::plugins
