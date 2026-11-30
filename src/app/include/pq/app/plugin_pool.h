#pragma once

// The playback link's plugin instances (VP.4, docs/plans/VP.md D3 "Instances live outside images"; ARCHITECTURE
// "Plugin hosting"). One HostedPlugin (pq/plugins/hosted_plugin.h) per plugin device of the document, keyed by its
// DeviceId, created and activated on the main thread by sync() (a structural change), never by a compile: instances
// survive recompiles, topology swaps and hot swaps; the lowering only names their slots (LowerOptions::pluginSlotOf).
//
//   slots      a fixed table of kMaxPluginSlots engine::PluginSlot pointers (Resources::plugins): a device keeps its
//              index while it exists. A removed device's instance is shut down at once (its slot passes through), its
//              state kept for an undo (stateCache), and its slot object lives until the pool is destroyed (an image
//              still fading may call it); its index is reused only kSlotReuseSeconds later.
//   missing    a plugin that is not installed (or fails to load) gets a missing slot: a pass-through effect, a silent
//              instrument; the device keeps its description and state (the status line names it: missing()).
//   state      created from the stateCache (undo of a delete; VP.4b: an offline render's seedStates, the live instances'
//              states when it started), else `<projectDir>/plugins/<PluginRef::state>.bin` (else the fallback folder's:
//              a recovered autosave's); saveStates() writes every live instance's state there (content-addressed:
//              FNV-1a 64) for a save; captureStates() takes them in memory (an autosave, an export's start).
//   params     on creation the document's exposed values are set (setParam: the controller now, the processor at the
//              first block), so a latency param is reported before the first lowering reads it.
//   pump()     the main thread's turn (the app loop's kPluginPump event, a 50 ms poll while plugins exist): every
//              instance's requests — restart (deactivate → activate), latency changed (relower: a new PDC plan), param
//              edits from its editor (returned for the link to dispatch as SetDeviceParam, one undo step per gesture).
//
// Threads: everything on the main thread except slotOf / latencyOf / slots (any thread: the compile worker). VP.4b: a
// pool with Config::mainThread (an offline render's, on a worker) runs sync / reset / restart and its destruction —
// every plugin create, activate, state and destroy call — through it, on the main thread; only process() runs on the
// render's threads.

#include <atomic>
#include <functional>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#include "pq/app/main_thread_calls.h"
#include "pq/core/result.h"
#include "pq/document/model.h"
#include "pq/engine/mts_tables.h"
#include "pq/engine/plugin_slot.h"
#include "pq/plugins/descriptor.h"
#include "pq/plugins/host_requests.h"

namespace pq::plugins {
class HostedPlugin;
}

namespace pq::app {

inline constexpr uint32_t kMaxPluginSlots = 1024;
inline constexpr double kSlotReuseSeconds = 10.0;

// PluginRef (the document's) ↔ PluginDescriptor (the scanner's).
doc::PluginRef pluginRefOf(const plugins::PluginDescriptor& d);
plugins::PluginDescriptor descriptorOf(const doc::PluginRef& r);
// FNV-1a 64 as 16 lower-case hex digits (PluginRef::state).
std::string stateKey(std::span<const uint8_t> blob);

// VP.4b: plugin states in memory, by device (PluginPool::captureStates).
using PluginStates = std::vector<std::pair<doc::DeviceId, std::vector<uint8_t>>>;
// Any thread (file I/O): each state written to `<dir>/plugins/<key>.bin` (an existing file is kept: content-addressed);
// the keys by device. `prune`: every other .bin in that folder is deleted (an autosave folder holds only its states).
Result<std::vector<std::pair<doc::DeviceId, std::string>>> writePluginStates(const std::string& dir,
                                                                             const PluginStates& states,
                                                                             bool prune = false);

class PluginPool {
public:
  struct Config {
    double sampleRate = 48000.0;
    uint32_t maxBlockFrames = 512;
    bool offline = false;  // an offline render's pool (VST3 kOffline, CLAP render offline)
    MainThreadCalls* mainThread = nullptr;  // VP.4b: the plugins' lifecycle calls go through it (header comment)
  };
  explicit PluginPool(const Config& c);
  ~PluginPool();
  PluginPool(const PluginPool&) = delete;
  PluginPool& operator=(const PluginPool&) = delete;

  // Main thread. The wake-up every instance's requests call (HostRequests::setWaker), set before sync().
  void setWaker(plugins::HostRequests::Waker w, void* user) noexcept;  // (the live instances' too)
  // VP.6: called on the main thread right before an instance is shut down (its device removed, a Reset, the pool
  // destroyed): the editor host closes the device's editor and destroys its windows while the instance still lives.
  void setBeforeShutdown(std::function<void(doc::DeviceId)> f) { beforeShutdown_ = std::move(f); }
  // Main thread: where saved states are read from (the project's folder; "" none).
  void setProjectDir(std::string dir) { projectDir_ = std::move(dir); }
  // Main thread (VP.4b): where a state the project folder lacks is looked for (a recovered autosave's folder; "" none).
  void setFallbackDir(std::string dir) { fallbackDir_ = std::move(dir); }
  // Before the first sync (VP.4b): the states instances are created with (an offline render: the live ones).
  void seedStates(const PluginStates& states);
  // Main thread: instances for the plugin devices of `p`, removed ones shut down. True: a slot or a latency the
  // lowering reads changed.
  bool sync(const doc::Project& p);
  // Main thread (VP.11): the MTS-ESP output the MtsEsp pitch out reads and each plugin device's table / MIDI channel
  // (by device id; absent: 0, the default table), applied to the live instances now and to every later one.
  void setMts(const engine::MtsOutput* out, std::map<uint32_t, uint8_t> channels);
  // Main thread: every instance shut down, the state cache dropped (New / Open: device ids restart).
  void reset();
  // Main thread: a new rate / block size (a device restart): every instance deactivated and activated again.
  Status restart(double sampleRate, uint32_t maxBlockFrames);

  // Any thread.
  uint32_t slotOf(doc::DeviceId d) const;     // doc::kNoPluginSlot: none
  uint32_t latencyOf(doc::DeviceId d) const;  // the live instance's (0 for a missing one)
  std::span<engine::PluginSlot* const> slots() const noexcept { return {slots_.get(), kMaxPluginSlots}; }

  struct Edit {
    doc::DeviceId device;
    uint32_t param = 0;
    double value = 0.0;
    plugins::ParamEdit::Kind kind = plugins::ParamEdit::Kind::Value;
  };
  struct PumpResult {
    bool relower = false;      // a latency changed: the link compiles again (a new PDC plan)
    std::vector<Edit> edits;   // editor edits in order (Begin … Value … End per gesture; Output values)
  };
  // Main thread (the header comment).
  PumpResult pump();

  // Main thread: every live instance's state written to `<dir>/plugins/<key>.bin` (existing files are kept); the keys
  // by device. Instances that save nothing are left out.
  Result<std::vector<std::pair<doc::DeviceId, std::string>>> saveStates(const std::string& dir);
  // Main thread (VP.4b): every live instance's state as it is now (autosave, an export's start); none for those that
  // save nothing.
  PluginStates captureStates();

  // Main thread (tests, the status line).
  plugins::HostedPlugin* find(doc::DeviceId d);
  std::vector<doc::DeviceId> missing() const;
  size_t size() const noexcept { return live_.size(); }

private:
  struct Entry {
    uint32_t slot = 0;
    std::string key;  // the PluginRef's identity (format:uid) it was made for
    std::unique_ptr<plugins::HostedPlugin> plugin;
  };
  void retire(uint32_t device, Entry& e);
  std::unique_ptr<plugins::HostedPlugin> make(const doc::Device& d);
  uint32_t takeSlot();
  template <class F>
  void onMain(F&& f) {  // the lifecycle calls (Config::mainThread)
    if (cfg_.mainThread != nullptr) cfg_.mainThread->call(std::function<void()>(std::forward<F>(f)));
    else f();
  }
  bool syncHere(const doc::Project& p);
  void resetHere();

  Config cfg_;
  std::string projectDir_, fallbackDir_;
  plugins::HostRequests::Waker waker_ = nullptr;
  void* wakerUser_ = nullptr;
  std::unique_ptr<engine::PluginSlot*[]> slots_;  // kMaxPluginSlots (fixed: Resources::plugins points into it)
  std::map<uint32_t, Entry> live_;                // by device id
  std::vector<std::unique_ptr<plugins::HostedPlugin>> graveyard_;  // shut down; slots kept alive
  std::vector<std::pair<uint32_t, double>> freed_;                 // slot index, time it was freed
  uint32_t nextSlot_ = 0;
  std::map<uint32_t, std::vector<uint8_t>> stateCache_;  // by device id: a removed instance's state (undo)
  mutable std::mutex mu_;                                // slotOf / latencyOf vs sync
  std::map<uint32_t, std::pair<uint32_t, uint32_t>> lookup_;  // device → (slot, latency), what the lowering reads
  std::map<uint32_t, uint32_t> gesture_;                       // device → open editor gestures
  std::function<void(doc::DeviceId)> beforeShutdown_;          // VP.6
  const engine::MtsOutput* mtsOut_ = nullptr;                  // VP.11
  std::map<uint32_t, uint8_t> mtsChannels_;
};

}  // namespace pq::app
