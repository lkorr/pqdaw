#pragma once

// Plugin slots (VP.4, docs/plans/VP.md D3 "Graph" / "Instances live outside images"; ARCHITECTURE "Plugin hosting"):
// what a `plugin(slot: k)` op calls. A PluginSlot belongs to the app's PluginPool (pq/plugins/hosted_plugin.h), never
// to an image: it survives recompiles, topology swaps and hot swaps, and every image of the unit that plays the device
// reaches the same slot through Resources::plugins[k] (resolved when the image is built; the JIT reads the record
// through its pointer table, so code is shared between units).
//
// One call per block. host::pluginKernel (image_host.h) gives the slot the op's buffers as they are (planar, in
// place: no copies), the params that changed since that image's last block (one point each, at offset 0: block-rate
// modulation, SPEC 53) and the block's ProcessContext (transport, note events). The slot forwards to its ProcessFn —
// one indirect call per block, never per sample. During a crossfade the unit runs two images in the same block: the
// first call (ProcessContext::pluginCache) keeps a copy of its output, the second (ProcessContext::pluginTwin) gets
// that copy instead of processing again (Q?-VP-f): the plugin is never processed twice per block. VP.13a (review L7):
// the slot remembers the block (ProcessContext::sampleTime) it last processed; any later call for that block that is
// not such a twin — the old unit's fading image of a device moved to another track — passes through (repeated()).
//
// Threads: process() on any one audio worker at a time (MT: one instance is one task's; a second concurrent caller —
// never in a correct graph — gets silence and is counted). suspend() / resume() on the main thread: suspend waits for
// a running call to end, then every call passes through until resume (deactivate / restart / sample-rate change).
// RT: process() is RT-safe in pqdaw's own code; the ProcessFn's plugin call is third-party code and runs under
// pq::RtTrapSuspend (ARCHITECTURE "2. Threads" → "The integration contract", item 7).

#include <atomic>
#include <cstdint>
#include <vector>

namespace pq::engine {

struct ProcessContext;

// Channels the graph passes per bus (main in, sidechain, main out): stereo (graph InferOptions::ioChannels). The
// hosted plugin pads / drops to its own bus widths.
inline constexpr uint32_t kPluginChannels = 2;
// PX.8: a param driven per frame (a cable into a plugin knob) is sampled every this many frames of a call (the block
// below 256-frame device buffers), so a 256-frame engine block does not make that modulation coarser.
inline constexpr uint32_t kPluginParamStride = 64;

struct PluginParamPoint {
  uint32_t id = 0;      // VST3 ParamID / clap_id
  float value = 0.0f;   // normalised 0 … 1
  uint32_t offset = 0;  // the frame in the call (PX.8: a cable-driven param gets a point every 64 frames)
};

struct PluginCall {
  uint32_t frames = 0;
  const float* in[kPluginChannels]{};  // frames floats each (zeros when unconnected)
  const float* sc[kPluginChannels]{};
  float* out[kPluginChannels]{};
  uint32_t numOut = 0;
  // Changed since the previous point, ascending by offset: at offset 0, and (PX.8) for a param driven per frame (a
  // cable) at every kPluginParamStride-th frame where it changed, as 64-frame calls would get them.
  const PluginParamPoint* params = nullptr;
  uint32_t numParams = 0;
  const ProcessContext* ctx = nullptr;  // transport, sampleTime, events (null in a bare harness)
  bool inSilent = false;                // main in and sidechain are exactly 0 this block (unconnected or silent)
};

class PluginSlot {
public:
  // Processes `call` into call.out. False: nothing was processed (the slot passes the main input through / silence).
  using ProcessFn = bool (*)(void* user, const PluginCall& call) noexcept;

  // Not RT-safe: allocates the crossfade cache. `passThrough`: what the slot gives while it cannot process (an audio
  // effect: its main input; an instrument: silence).
  PluginSlot(uint32_t maxBlockFrames, ProcessFn fn, void* user, bool passThrough);
  PluginSlot(const PluginSlot&) = delete;
  PluginSlot& operator=(const PluginSlot&) = delete;

  // One block (host::pluginKernel). RT-safe.
  void process(const PluginCall& call) noexcept;  // RT-safe

  // Main thread: after suspend() returns no call is inside the ProcessFn and every later one passes through until
  // resume(). Waits (yields) for a running call.
  void suspend() noexcept;
  void resume() noexcept;
  bool suspended() const noexcept { return suspended_.load(std::memory_order_seq_cst); }
  void setPassThrough(bool p) noexcept { passThrough_.store(p, std::memory_order_relaxed); }

  // BR22.M: whether the plugin may still sound without new input (its ProcessFn says so in each call): the image that
  // calls it reports a tail in progress, so neither the engine's idle gate nor a freeze cuts it. RT-safe.
  void setRinging(bool on) noexcept { ringing_.store(on, std::memory_order_relaxed); }  // RT-safe
  bool ringing() const noexcept { return ringing_.load(std::memory_order_relaxed); }    // RT-safe

  // Statistics (any thread; relaxed).
  uint64_t calls() const noexcept { return calls_.load(std::memory_order_relaxed); }       // ProcessFn calls
  uint64_t reused() const noexcept { return reused_.load(std::memory_order_relaxed); }     // twin calls served
  uint64_t passed() const noexcept { return passed_.load(std::memory_order_relaxed); }     // passed through
  uint64_t contended() const noexcept { return contended_.load(std::memory_order_relaxed); }
  uint64_t repeated() const noexcept { return repeated_.load(std::memory_order_relaxed); }  // VP.13a: passed, block done

  // Writes the pass-through of `call` (main in → out, or zeros). RT-safe.
  static void passThrough(const PluginCall& call, bool through) noexcept;  // RT-safe

private:
  ProcessFn fn_;
  void* user_;
  uint32_t maxFrames_;
  std::atomic<bool> passThrough_;
  std::atomic<bool> busy_{false};
  std::atomic<bool> suspended_{false};
  std::atomic<bool> ringing_{false};
  std::vector<float> cache_;  // kPluginChannels · maxFrames: the first call's output during a crossfade
  uint32_t cacheFrames_ = 0, cacheOut_ = 0;
  int64_t cacheTime_ = -1;  // the cached block's ProcessContext::sampleTime
  int64_t doneTime_ = -1;   // VP.13a: the block the plugin last processed (under busy_, as the cache)
  std::atomic<uint64_t> calls_{0}, reused_{0}, passed_{0}, contended_{0}, repeated_{0};
};

}  // namespace pq::engine
