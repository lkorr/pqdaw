#pragma once

// BR22.F (ticket 2026-12-21_22-33-16): A VISIBLE DISPLAY NEEDS ITS SIGNAL. What the taps of one engine (TapRing,
// VoiceTap) tell it so that a display on screen keeps moving while nothing is heard: an oscillator that reaches no
// output, an LFO while the transport is stopped. No module type is named anywhere: any tap somebody looks at counts.
//
//   looks    a display that is drawn looks at its tap (TapLook::look: the analysis worker at each step, a voice reader
//            when its visible face asks). A tap not looked at for kLookFrames is nobody's: a face scrolled away costs
//            nothing, whatever readers are still registered.
//   note     a tap written while somebody looks says so, and whether its values MOVED (kMoved: below it nothing can be
//            seen). The engine's idle gate takes both once a block, only while everything else is quiet (engine.h
//            "Idle gate"): it stays awake while a looked-at tap moves, and kHoldSeconds after (a slow square), then sleeps
//            on a picture that stands still.
//   arrival  a display that begins to look (the first reader, or one back on screen) wakes the engine, and every unit
//            runs its next block (ProjectProgram "Idle units"): the tap gets the values there are now. AQ.8: a leased ring
//            asked for again (TapRing::ask) only has the units run that block (refresh): it wakes no sleeping engine.
//
// Off screen, or playing: one relaxed load per watched tap and block. Nothing here changes a sample of the output: the
// idle gate and the idle units only ever skip blocks that change nothing audible.

#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>

namespace pq {

class TapActivity {
public:
  static constexpr double kHoldSeconds = 10.0;
  static constexpr float kMoved = 1e-5f;

  // ---- audio threads (any task of a block; RT-safe) ----
  void note(bool moved) noexcept {
    const uint32_t f = moved ? kSeenBit | kMovedBit : kSeenBit;
    if ((flags_.load(std::memory_order_relaxed) & f) != f) flags_.fetch_or(f, std::memory_order_relaxed);
  }
  // Movement is known already (nothing to compare).
  bool moving() const noexcept { return (flags_.load(std::memory_order_relaxed) & kMovedBit) != 0; }
  struct Seen {
    bool looked = false, moved = false;
  };
  Seen take() noexcept {
    const uint32_t f = flags_.load(std::memory_order_relaxed) != 0 ? flags_.exchange(0, std::memory_order_relaxed) : 0u;
    return {(f & kSeenBit) != 0, (f & kMovedBit) != 0};
  }
  uint32_t arrivals() const noexcept { return arrivals_.load(std::memory_order_acquire); }  // RT-safe

  // ---- other threads ----
  // AQ.8: some ring is wanted again after a while (TapRing::ask): an engine that runs has every unit run a block.
  void refresh() noexcept { arrivals_.fetch_add(1, std::memory_order_release); }
  // A display begins to look: counted, then the hook (the engine's wake).
  void arrived() {
    arrivals_.fetch_add(1, std::memory_order_release);
    std::lock_guard lock(mutex_);
    if (fn_ != nullptr) fn_(user_);
  }
  // Null: none. Once this returns the old hook is not running and is never called again.
  void setHook(void (*fn)(void*), void* user) {
    std::lock_guard lock(mutex_);
    fn_ = fn;
    user_ = user;
  }

private:
  static constexpr uint32_t kSeenBit = 1, kMovedBit = 2;
  std::atomic<uint32_t> flags_{0};
  std::atomic<uint32_t> arrivals_{0};
  std::mutex mutex_;
  void (*fn_)(void*) = nullptr;
  void* user_ = nullptr;
};

// One tap's side of it. Without an activity (a tap outside an engine): nothing.
class TapLook {
public:
  static constexpr uint32_t kLookFrames = 48000;  // not looked at for this long: nobody's

  explicit TapLook(std::shared_ptr<TapActivity> a) noexcept : activity_(std::move(a)) {}
  // Any thread but the audio's.
  void look() noexcept {
    if (activity_ != nullptr) looked_.store(true, std::memory_order_relaxed);
  }
  void arrived() {
    if (activity_ == nullptr) return;
    look();
    activity_->arrived();
  }
  // The tap's one writer, per write: the activity to note this write in, or null (nobody looks). RT-safe.
  TapActivity* watched(uint32_t frames) noexcept {
    if (activity_ == nullptr) return nullptr;
    if (looked_.load(std::memory_order_relaxed)) {
      looked_.store(false, std::memory_order_relaxed);
      unseen_ = 0;
    } else if (unseen_ < kLookFrames) {
      unseen_ += frames;
    }
    return unseen_ < kLookFrames ? activity_.get() : nullptr;
  }

private:
  const std::shared_ptr<TapActivity> activity_;
  std::atomic<bool> looked_{false};
  uint32_t unseen_ = kLookFrames;  // the writer's
};

}  // namespace pq
