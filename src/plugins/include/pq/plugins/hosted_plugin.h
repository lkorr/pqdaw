#pragma once

// A plugin as the engine plays it (VP.4, docs/plans/VP.md D3; ARCHITECTURE "Plugin hosting"): one PluginInstance (or
// none: a missing plugin) behind one engine::PluginSlot, the slot's ProcessFn translating a `plugin` op's call into
// the instance's ProcessBlock: the bus buffers as they are (planar, in place), the changed params as Param events at
// offset 0, the block's note events through its PitchOut (VP.5, pq/plugins/pitch_out.h: Mpe / Tuning / Raw), the
// transport. Owned by the app's PluginPool (pq/app/plugin_pool.h), outside every compiled image.
//
// Idle by tail: with silent input, no events, no held note, no param value set on the instance since its last block
// (VP.4b: an editor's or the host's setParam wakes it) and a silent output, the instance is not called once in and out
// have been silent for its tail, at least kMinTailSeconds, + latency + one block (CLAP_PROCESS_SLEEP: skipped from that
// block on); its outputs are zero meanwhile. BR22.M: the reported tail is a lower bound only (delays report 0 and play
// their first echo after a silent gap); the count starts again when the transport starts; an infinite tail is always
// called while the transport runs and ends like any other when it stands. VP.13a (review M5): wake() — the pump's
// answer to a CLAP request_process / params.request_flush — makes the next block call it whatever the rule says.
// BR22.M: while its editor is open (setEditorOpen) it is called in every block (its keys, pads and previews sound).
// Until a plugin has been under -120 dB for that long, or its editor closes, its slot says it rings
// (PluginSlot::ringing): the engine's idle gate waits for it.
//
// VP.13a (review M3): the param values the processor was given (its points: knobs, automation, modulation, mappings)
// are kept in a small fixed table the main thread reads at UI rate (syncController): a VST3 edit controller hears them
// through setParamNormalized, so its editor shows the host's values.
//
// Threads: create / restart / setTail / setLatency on the main thread; process (through the slot) on any one audio
// worker. RT: the ProcessFn is RT-safe in our code; the plugin call runs under RtTrapSuspend (instance.h).

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>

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
  // restartComponent). The slot passes through meanwhile. VP.13a: `rescan` (review L5: VST3 kReloadComponent /
  // kIoChanged, CLAP request_restart / ports rescan) reads the plugin's buses again while it is inactive; what the
  // activation itself raises (review M1: a latency / tail it announces in every activate, as CLAP allows) is taken here,
  // so it never asks for another restart.
  Status restart(double sampleRate, uint32_t maxBlockFrames, bool offline = false, bool rescan = false);
  // Main thread: the instance destroyed (deactivated, unloaded); the slot passes through from now on and stays valid
  // (an image may still call it).
  void shutdown();
  // Main thread (VP.13a, review L2): a state loaded into the live instance with the slot suspended (one block of
  // pass-through), not beside a process call. Errors: loadState's (another plugin's blob is refused).
  Status loadState(std::span<const uint8_t> blob);
  // Main thread (VP.13a, review M4): CLAP params.rescan(INFO): the instance's param table read again, slot suspended.
  void rebuildParams();
  // Main thread: what the plugin reports now (also refreshed by restart()).
  uint32_t latency() const noexcept { return latency_.load(std::memory_order_relaxed); }
  void refreshLatencyAndTail();
  // Any thread (VP.13a, review M5): the next block calls the plugin even when the idle rule would skip it.
  void wake() noexcept { wake_.store(true, std::memory_order_release); }
  // Any thread (BR22.M): its editor is open (the pool's pump follows PluginInstance::editorOpen).
  void setEditorOpen(bool on) noexcept { editorOpen_.store(on, std::memory_order_relaxed); }
  // The shortest silence after which a plugin is taken to have nothing more to say.
  static constexpr double kMinTailSeconds = 10.0;
  // Main thread (VP.13a, review M3): every param value the processor was given since the last call that the VST3 edit
  // controller has not heard yet goes to it (setControllerParam). CLAP: nothing (one object). How many were sent.
  uint32_t syncController();
  // Main thread: the values delivered so far count as heard (the plugin changed its params itself — review M4 — so
  // older host values must not go to its controller over them).
  void controllerHeard();

  // VP.13a (review L1): the CLAP stop_processing on the audio thread. requestStop asks the next block's call to stop
  // the plugin; awaitStops waits (≤ ~100 ms; at once when no call comes for ~12 ms: the audio is not running it) until
  // every listed one stopped. restart / shutdown do both; the pool asks all of a batch first. Main thread.
  void requestStop() noexcept;
  static void awaitStops(std::span<HostedPlugin* const> plugins);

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

  // The delivered-values table (header comment): one entry per param id the processor was given, at most kSent.
  static constexpr uint32_t kSent = 256;  // = doc::kMaxExposedPluginParams

private:
  HostedPlugin() = default;
  static bool processFn(void* user, const engine::PluginCall& c) noexcept;  // RT-safe
  bool run(const engine::PluginCall& c) noexcept;                           // RT-safe
  void delivered(uint32_t id, float value) noexcept;                        // RT-safe
  void awaitStop();

  PluginDescriptor desc_;
  std::unique_ptr<PluginInstance> inst_;
  std::unique_ptr<engine::PluginSlot> slot_;
  bool offline_ = false;
  std::atomic<uint32_t> latency_{0};
  std::atomic<uint32_t> tail_{0};
  std::atomic<uint64_t> idleBlocks_{0};
  std::atomic<uint64_t> runs_{0};       // ProcessFn calls (awaitStops: is the audio calling it at all)
  std::atomic<bool> wake_{false};       // VP.13a (review M5)
  std::atomic<bool> editorOpen_{false}; // BR22.M
  uint64_t minTail_ = 480000;           // BR22.M: kMinTailSeconds in frames (set while nothing calls run())
  void resetIdle() noexcept;            // while nothing calls run(): the idle rule starts anew
  std::atomic<PitchOutMode> pitchMode_{PitchOutMode::Mpe};
  std::atomic<const engine::MtsOutput*> mtsOut_{nullptr};  // VP.11
  std::atomic<uint8_t> mtsChannel_{0};
  std::atomic<uint64_t> offTable_{0};
  // VP.13a (review M3): open addressing on the id (written by the audio thread only, read by the main thread).
  struct Sent {
    std::atomic<uint32_t> id{0xFFFFFFFFu};
    std::atomic<float> value{0.0f};
  };
  std::unique_ptr<Sent[]> sent_;        // kSent entries; VST3 only (null: CLAP)
  std::unique_ptr<float[]> heard_;      // main thread: what the controller was told (NaN: nothing yet)
  // Audio-thread state.
  PluginEvent events_[kMaxEventsPerBlock];
  PitchOut pitch_;  // VP.5
  uint64_t quietFrames_ = 0;
  static constexpr uint64_t kNeverRang = uint64_t{1} << 62;
  uint64_t ringFrames_ = kNeverRang;    // BR22.M: ... since it was fed or sounded over -120 dB
  bool wasPlaying_ = false;
  bool sleeping_ = false;
};

}  // namespace pq::plugins
