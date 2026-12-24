#pragma once

// Frame pacing on the compositor instead of driver vsync (SPEC §11, PQ Meter main.cpp / window_chrome_win.cpp).
//
// Blocking vsync (FIFO present) lets the NVIDIA driver busy-wait for the vblank; PQ Meter measured a whole
// core burned that way. Instead the swapchain presents without blocking (MAILBOX/IMMEDIATE) and the frame
// loop waits for DwmFlush(), a real kernel wait that returns after the compositor's next pass.
//
// DwmFlush has no timeout and blocks indefinitely when the compositor is idle (e.g. a surface promoted to
// direct scanout / an MPO plane), so it runs on a helper thread and wait() bounds it. Unlike PQ Meter's
// free-running pump, the helper only flushes on request, so an idle UI (no frames) wakes no threads at all.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>

#include "pq/ui/readout_clock.h"

namespace pq::ui {

// OP.1: one present per refresh. The frame loop draws a frame the moment one is due after an idle wait, so input is
// answered at once; but widget timers are independent (playhead, meters, each panel face, the position readout), and
// presenting each one's frame at once gave 85 - 109 presents per second. frameWait() decides whether a frame due at
// `now` must first wait, so that the timers firing meanwhile fold into one frame. All times in seconds on one clock:
//   lastFrame      the previous frame's time (negative: none yet): when the loop started drawing it, or the slot it
//                  was held until (frameTime)
//   lastPass       when FramePacer::wait last returned true, i.e. just after a compositor pass (negative: never)
//   passPeriod     the period of the passes FramePacer::wait waits for (FramePacer::period(); <= 0: no pacer)
//   displayPeriod  the refresh period of the display the window is on (<= 0: unknown, taken as passPeriod)
// A frame at least one period after the previous present is never held back (the first frame after idling).
//
// SYNCED (the display refreshes at the pacer's rate, or faster): waitForPassBeforeFrame().
// - A frame waits for the next pass when it falls into the same pass as the previous present, judged from
//   `lastPass`. A frame due within kPassTolerance of the next pass counts as belonging to it: waiting there would, if
//   the pass has in fact just gone by, skip a whole one (a 2-period gap), whereas a second present in one pass costs
//   only what every frame cost before.
// - With no recent pass time the pacer is asked (which provides one). That is the second frame after a long idle
//   time: it may come up to two periods after the first when a pass went by in between.
// TIMED (the display is slower than the pacer: DwmFlush follows the primary monitor, e.g. 100 Hz, and the window is
// on a 60 Hz one; or there is no pacer): the frame waits until one display period after the previous frame's time.
// Not phase-locked to that display (nothing here knows its vblank), but never more than one present per refresh;
// and frameTime() makes the held frame's time its slot, not the moment the timer returned, so the timer's lateness
// and the draw time do not add up to a lower rate (the frames stay on a grid of one period).
inline constexpr double kPassTolerance = 0.1;  // of a period
inline constexpr double kPassMaxAge = 30.0;    // seconds a pass time predicts later passes (the period is DWM's measured one)
inline constexpr double kSlowerDisplay = 1.2;  // displayPeriod / passPeriod from which the display counts as slower

constexpr bool waitForPassBeforeFrame(double now, double lastFrame, double lastPass, double period) noexcept {
  if (!(period > 0.0) || lastFrame < 0.0 || !(now - lastFrame < period)) return false;
  if (lastPass < 0.0 || !(now - lastPass < kPassMaxAge)) return true;
  // Passes since lastPass (lastFrame may precede it by less than a period: a frame drawn, then a wait).
  const auto passOf = [&](double t) { return static_cast<int64_t>((t - lastPass) / period + kPassTolerance + 1.0); };
  return passOf(now) == passOf(lastFrame);
}

struct FrameWait {
  enum class Kind : uint8_t { None, Pass, Sleep };
  Kind kind = Kind::None;
  double seconds = 0.0;  // Sleep: for how long
};
// TIMED (true) or SYNCED: whether frames are paced by the display's period instead of the pacer's passes.
constexpr bool pacedByTime(double passPeriod, double displayPeriod) noexcept {
  return !(passPeriod > 0.0) || displayPeriod >= kSlowerDisplay * passPeriod;
}
constexpr FrameWait frameWait(double now, double lastFrame, double lastPass, double passPeriod,
                              double displayPeriod) noexcept {
  const bool timed = pacedByTime(passPeriod, displayPeriod);
  if (!timed) return {waitForPassBeforeFrame(now, lastFrame, lastPass, passPeriod) ? FrameWait::Kind::Pass : FrameWait::Kind::None, 0.0};
  if (!(displayPeriod > 0.0) || lastFrame < 0.0 || !(now - lastFrame < displayPeriod)) return {};
  return {FrameWait::Kind::Sleep, lastFrame + displayPeriod - now};
}
// The time of the frame drawn after `w` (the next call's lastFrame); `now` is the clock after the wait. A frame held
// by time takes its slot, one period after the previous one, unless the timer came back more than half a period late.
constexpr double frameTime(FrameWait w, double lastFrame, double now, double displayPeriod) noexcept {
  if (w.kind != FrameWait::Kind::Sleep) return now;
  const double slot = lastFrame + displayPeriod;
  return now - slot > 0.5 * displayPeriod ? now : slot;
}

// AQ.3: how long the frame loop blocks before its next turn. A turn draws when something is damaged; else it only runs
// what is due (widget timers, frame requests). A turn that drew has its pace: frameWait, and the pass waited for after
// it. One that drew nothing had none, so a widget that asked for frame after frame although its picture stayed the same
// (a poll by frame requests: an opened tuning block or the MOS wheel while the transport plays) sent the loop round as
// fast as it could, up to a whole core. Hence: whatever asked for a frame is served one refresh period after a turn
// that drew nothing. It is a bound on a wait for EVENTS, so input still starts a turn at once.
struct TurnState {
  bool drawDue = false;      // something is damaged
  bool framesAsked = false;  // a widget wants the next frame (UiTree::needsFrame)
  bool minimized = false;    // never draws: only an event or a timer starts a turn
  double nextTimer = std::numeric_limits<double>::infinity();  // the earliest widget timer (UiTree::nextWakeTime)
  double idleTurn = -1.0;    // when the last turn ran, if it drew nothing (negative: it drew)
};
// Seconds to wait for an event: 0 (the turn is due), or up to infinity (until one comes). `period`: the display's
// refresh period (<= 0: unknown).
constexpr double turnWait(double now, const TurnState& s, double period) noexcept {
  double at = s.nextTimer;
  if (!s.minimized) {
    if (s.drawDue || (s.framesAsked && s.idleTurn < 0.0)) return 0.0;
    if (s.framesAsked) at = std::min(at, s.idleTurn + (period > 0.0 ? period : 1.0 / 60.0));
  }
  return std::max(at - now, 0.0);
}

// VS.26: the time a frame is drawn for, for what moves with time (the playhead). The clock read when a view happens to be
// asked is uneven by what ran before it and by the thread's wake-up: steps of 5 and 9 ms at 144 Hz where the display takes
// a picture every 6.9. This gives every update of one frame the same time, and consecutive frames times exactly a period
// apart, on a grid that follows the passes (their return jitters by some tenths of a ms) slowly. A frame's updates are the
// one at the readouts' tick half a period before a pass (kReadoutLead) and the one after that pass, when it was waited for;
// its time is the tick's, so it never lies ahead of the clock.
class FrameClock {
public:
  static constexpr double kPull = 1.0 / 16.0;    // the share of a pass's distance from the grid taken over
  // now: the update's time; pass: the last pass's (TIMED: the last frame's time; negative: none), as frameWait's.
  double at(double now, double period, double pass) noexcept {
    if (!(period > 0.0) || pass < 0.0 || !(now - pass < kPassMaxAge)) {
      origin_ = -1.0;
      return now;
    }
    if (origin_ < 0.0) {
      origin_ = pass;
    } else if (pass != pass_) {
      const double off = std::remainder(pass - origin_, period);
      origin_ = pass - off * (1.0 - kPull);
    }
    pass_ = pass;
    return origin_ + (std::floor((now - origin_) / period + kReadoutLead + kFrameEarly) - kReadoutLead) * period;
  }
  // TIMED: what the readouts' ticks are aligned to in place of a pass: the last frame's time while something is drawn in
  // every refresh (kSteady frames in a row held until their slot: frameTime, exactly a period after the one before), so
  // that they lie midway between the slots; else -1: the ticks keep their phase. Asked in every update: it sees every frame.
  static constexpr uint32_t kSteady = 8;
  double slot(double lastFrame, double period) noexcept {
    if (lastFrame != frame_) held_ = lastFrame == frame_ + period ? std::min(held_ + 1, kSteady) : 0, frame_ = lastFrame;
    return held_ == kSteady ? frame_ : -1.0;
  }

private:
  double origin_ = -1.0, pass_ = -1.0;  // a time of the grid near the last pass (negative: none), and that pass
  double frame_ = -1.0;
  uint32_t held_ = 0;
};

class FramePacer {
public:
  FramePacer();
  ~FramePacer();
  FramePacer(const FramePacer&) = delete;
  FramePacer& operator=(const FramePacer&) = delete;

  // True when DWM composition is on (always on Windows 8+) and the helper thread is running.
  bool available() const noexcept;
  // Waits for the next composition pass, at most timeoutMs. Returns false on timeout or when unavailable
  // (the caller then simply continues: a missed pass costs one unpaced frame, never a hang).
  bool wait(uint32_t timeoutMs = 17) noexcept;
  // Number of waits that hit the timeout (diagnostics).
  uint32_t timeouts() const noexcept;
  // The compositor's refresh period in seconds (1/60 when unknown): DWM's measured period (which predicts later
  // passes from one pass time for many seconds) when it agrees with the nominal rate, else the nominal one. Re-read
  // at most once a second, so a display-mode change is followed; costs a tick-count read otherwise.
  double period() const noexcept;
  // Sleeps the calling thread for `seconds` (clamped to 0 … 0.1) on a high-resolution timer: a kernel wait, no spin.
  void sleep(double seconds) noexcept;

private:
  struct Shared;
  std::shared_ptr<Shared> shared_;
  mutable double period_ = 1.0 / 60.0;
  mutable uint64_t periodReadAt_ = 0;  // GetTickCount64 of the last read (0: never)
  void* timer_ = nullptr;              // sleep(): a high-resolution waitable timer (null: Sleep's granularity)
};

}  // namespace pq::ui
