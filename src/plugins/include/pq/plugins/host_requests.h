#pragma once

// What a plugin asks of its host outside the process call (VP.3; VP.4 wires the main-thread pump): flags raised from
// any thread (the plugin's GUI thread, its own threads, the audio thread inside process) and a queue of parameter
// edits (VST3 performEdit / beginEdit / endEdit and output parameter changes, CLAP param gesture / value output
// events). Lock-free: raising a flag is one atomic or; an edit is one MpscQueue push (both RT-safe). The main thread
// drains them each loop turn (PluginInstance::pumpMainThread).

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include "pq/core/mpsc_queue.h"

namespace pq::plugins {

namespace request {
inline constexpr uint32_t kRestart = 1u << 0;          // VST3 restartComponent(kReloadComponent / IoChanged …), CLAP request_restart
inline constexpr uint32_t kLatencyChanged = 1u << 1;   // VST3 kLatencyChanged, CLAP latency.changed
inline constexpr uint32_t kParamsChanged = 1u << 2;    // VST3 kParamTitlesChanged / kParamValuesChanged, CLAP params.rescan
inline constexpr uint32_t kCallback = 1u << 3;         // CLAP request_callback: call on_main_thread
inline constexpr uint32_t kProcess = 1u << 4;          // CLAP request_process: wake a sleeping plugin
inline constexpr uint32_t kParamFlush = 1u << 5;       // CLAP params.request_flush
inline constexpr uint32_t kGuiResize = 1u << 6;        // VST3 IPlugFrame::resizeView, CLAP gui.request_resize (guiSize())
inline constexpr uint32_t kGuiClosed = 1u << 7;        // CLAP gui.closed (floating window closed by the user)
inline constexpr uint32_t kStateDirty = 1u << 8;       // VST3 IComponentHandler2::setDirty, CLAP state.mark_dirty
inline constexpr uint32_t kTailChanged = 1u << 9;      // CLAP tail.changed
inline constexpr uint32_t kNoteNamesChanged = 1u << 10;
// VP.13a (review M4): CLAP params.rescan with CLAP_PARAM_RESCAN_INFO / _ALL — the param list or ranges changed (the
// host's id → cookie / range table is rebuilt with the slot suspended); kParamsChanged comes with it.
inline constexpr uint32_t kParamInfoChanged = 1u << 11;
}  // namespace request

// Begin / Value / End: a user gesture in the plugin's editor (one undo step per Begin … End, Q?-VP-e). Output: a
// value the audio processor reported (VST3 output parameter changes, e.g. a meter or an internal change) that the
// host forwards to the controller / document without an undo step.
struct ParamEdit {
  enum class Kind : uint8_t { Begin, Value, End, Output };
  Kind kind = Kind::Value;
  uint32_t paramId = 0;
  double value = 0;  // normalised 0 … 1 (Value only)
};

class HostRequests {
public:
  HostRequests() : edits_(1024) {}

  // Any thread, RT-safe.
  void raise(uint32_t flags) noexcept {
    flags_.fetch_or(flags, std::memory_order_acq_rel);
    wake();
  }
  void raiseGuiResize(uint32_t w, uint32_t h) noexcept {
    guiSize_.store((uint64_t(w) << 32) | h, std::memory_order_relaxed);
    guiSerial_.fetch_add(1, std::memory_order_release);
    raise(request::kGuiResize);
  }
  // False when the queue is full (1024 edits between two pumps; the edit is dropped).
  bool pushEdit(const ParamEdit& e) noexcept {
    const bool ok = edits_.tryPush(e);
    if (!ok) dropped_.fetch_add(1, std::memory_order_relaxed);
    wake();
    return ok;
  }

  // Main thread.
  uint32_t takeFlags() noexcept { return flags_.exchange(0, std::memory_order_acq_rel); }
  // VP.13a (review M1): only the flags in `mask` (what a call the host just made raised, e.g. an activate's latency).
  uint32_t takeFlags(uint32_t mask) noexcept { return flags_.fetch_and(~mask, std::memory_order_acq_rel) & mask; }
  uint32_t peekFlags() const noexcept { return flags_.load(std::memory_order_acquire); }
  bool popEdit(ParamEdit& out) noexcept { return edits_.tryPop(out); }
  uint32_t guiWidth() const noexcept { return uint32_t(guiSize_.load(std::memory_order_relaxed) >> 32); }
  uint32_t guiHeight() const noexcept { return uint32_t(guiSize_.load(std::memory_order_relaxed)); }
  uint64_t droppedEdits() const noexcept { return dropped_.load(std::memory_order_relaxed); }
  // VP.6: how many resize requests the editor made so far (the editor host compares it with the last one it applied:
  // the kGuiResize flag itself is taken by PluginPool::pump).
  uint32_t guiResizeSerial() const noexcept { return guiSerial_.load(std::memory_order_acquire); }

  // The main loop's wake-up (VP.4: an SDL user event). Called after a raise / push from a thread that is not an
  // audio thread (an audio-thread raise is seen at the next loop turn instead: waking may lock); the function must be
  // thread-safe. Main thread; any time (VP.13a, review L3: the pair is one immutable record behind an atomic pointer,
  // so a plugin thread raising meanwhile reads either the old pair or the new one; records live as long as this).
  using Waker = void (*)(void* user) noexcept;
  void setWaker(Waker w, void* user) {
    wakes_.push_back(std::make_unique<const Wake>(Wake{w, user}));
    wake_.store(wakes_.back().get(), std::memory_order_release);
  }

private:
  void wake() noexcept;

  std::atomic<uint32_t> flags_{0};
  std::atomic<uint64_t> guiSize_{0};
  std::atomic<uint32_t> guiSerial_{0};
  std::atomic<uint64_t> dropped_{0};
  MpscQueue<ParamEdit> edits_;
  struct Wake {
    Waker fn = nullptr;
    void* user = nullptr;
  };
  std::atomic<const Wake*> wake_{nullptr};
  std::vector<std::unique_ptr<const Wake>> wakes_;  // main thread (setWaker)
};

// True on a thread inside PluginInstance::process (CLAP thread_check.is_audio_thread). RT-safe.
bool onAudioThread() noexcept;

}  // namespace pq::plugins
