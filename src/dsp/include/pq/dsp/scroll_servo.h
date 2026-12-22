#pragma once

// VS.0: the motion of a scrolling display, ported from PQ Meter (src/dsp/scroll_servo.h). Used by the Spectrogram, the
// Waterfall and the Stereo Spectrogram (src/views/src/meta/scroll.h). Pure arithmetic: no allocation, no clock.
//
// ScrollServo: the draw position, in samples. Audio reaches a display a device buffer and a worker's look at a time, on
// clocks unrelated to the display's, so the newest position moves 0, 480, 480, 1440, … samples a frame. Drawing there is
// visible stutter; so is easing toward it (an ease passes on a fraction of every buffer's sawtooth). This plays the
// stream as an audio player does: the position runs at the audio's own rate, a small margin behind the newest sample, and
// what is controlled is the margin's SMALLEST value over a window — a number the sawtooth does not appear in — with a
// speed trim of a few percent. The motion per frame is constant to within the trim, whatever the buffer size.
// The position never passes the audio (there is no picture for it), so after a stop it runs out to the last sample and
// stands there (step it until pos() is the target); when
// the audio comes back it waits until the margin is there again, once, instead of stuttering along the edge.
// Added over PQ Meter's: here a worker stands between the audio and the display and looks at its own ~60 Hz, which slips a
// whole look against the display's every second or few — more rarely than the window sees. A margin that ran out, or
// nearly, while the audio was only late, not stopped, raises the reserve by what was missing: that slip is waited for
// once, then covered. (Simulated, 432 mixes of buffer, look, jitter and refresh rate, 2 min each: 4 holds after the first
// 20 s in all of them; 56 when only the misses taught.)
//
// FrameClock: a frame's time step with the scheduler's jitter taken out. Frames are SHOWN on refresh boundaries but timed
// when the loop happened to wake, a millisecond or so either side.

#include <algorithm>
#include <cmath>

namespace pq::dsp {

class ScrollServo {
public:
  static constexpr double kGap = 0.25;  // s: not stepped for longer than this = the host had nothing to show meanwhile
  void reset() noexcept { *this = ScrollServo{}; }
  bool valid() const noexcept { return valid_; }
  double pos() const noexcept { return pos_; }

  // `target`: the newest audio position (samples); `dt`: seconds since the last call; `rate`: the nominal sample rate.
  double step(double target, double dt, double rate) noexcept {
    rate = std::max(1.0, rate);
    // Faces are not polled while they rest (PQ Meter's modules run every frame): nothing measured spans such a gap, and
    // the position waits for its margin as after a stop.
    const bool gap = dt > kGap;
    if (gap) dt = 0.0;
    // A seek, a rebuilt stream or a long hitch: a jump in the audio is a jump in the picture. Backwards needs no
    // tolerance: the position is never ahead.
    if (!valid_ || target < pos_ || target > pos_ + 0.25 * rate + rate * dt) {
      const double learned = guard_;
      reset();
      guard_ = learned;  // (the worker and the device are still the same)
      valid_ = waiting_ = true;  // at the newest audio (a picture at rest is complete), moving once the margin is there
      return pos_ = last_ = bucketStart_ = target;
    }
    if (gap) {
      prevMin_ = bucketMin_ = 1e9;
      bucketMax_ = bucketT_ = stalled_ = short_ = trim_ = 0.0;
      bucketStart_ = target;
      bucketBad_ = waiting_ = true;
    }
    if (target > last_) {
      if (stalled_ <= kStall) guard_ = std::min(guard_ + short_, kMaxGuard);  // (not at a stop: that always runs out)
      stalled_ = short_ = 0.0;
    } else {
      stalled_ += dt;
    }
    last_ = target;

    // The rate the audio really arrives at: nominal unless it is clearly something else (an offline host), since the
    // nominal rate is exact and a measured one is only good to a buffer per window.
    bucketT_ += dt;
    if (stalled_ > kStall) bucketBad_ = true;
    if (bucketT_ >= kBucket) {
      if (!bucketBad_) {
        const double r = (target - bucketStart_) / bucketT_ / rate;
        ratio_ = std::fabs(r - 1.0) < 0.15 ? 1.0 : std::clamp(r, 0.05, 20.0);
        spread_ = std::clamp(bucketMax_ - bucketMin_, 0.004, 0.040);
      }
      prevMin_ = bucketBad_ ? 1e9 : bucketMin_;
      bucketMin_ = 1e9;
      bucketMax_ = bucketT_ = 0.0;
      bucketStart_ = target;
      bucketBad_ = false;
    }
    if (waiting_) {
      const bool stopped = stalled_ > kStall;
      if (stopped) late_ = false;            // not late
      if (late_ && target > pos_) {          // here again: that much more in hand would have covered it
        guard_ = std::min(guard_ + missed_, kMaxGuard);
        late_ = false;
      }
      missed_ += dt;
      // Audio lands a buffer at a time: right after one the margin is at its widest, and the reserve is what must be
      // left when the next is due. (Stopped, it never comes: what there is runs out.)
      if (target - pos_ <= (stopped ? 0.0 : (spread_ + guard_) * rate)) return pos_;
      waiting_ = false;
    }
    const double next = pos_ + rate * ratio_ * (1.0 + trim_) * dt;
    const double margin = (target - next) / rate;  // seconds in hand
    if (margin < 0.0) {
      pos_ = target;
      waiting_ = late_ = true;
      missed_ = kNear - margin;
      trim_ = 0.0;
      bucketBad_ = true;  // (the hold is not this stream's normal spread)
      return pos_;
    }
    pos_ = next;
    if (const double seen = std::min(kNear, bucketMin_); margin < seen) short_ += seen - margin;
    bucketMin_ = std::min(bucketMin_, margin);
    bucketMax_ = std::max(bucketMax_, margin);
    const double low = std::min(prevMin_, bucketMin_);
    // A backlog (a source that went quiet, then came back in one lump) may run down faster than the ordinary trim.
    const double cap = low > 0.050 ? 0.20 : 0.03;
    trim_ += (std::clamp(low - guard_, -cap, cap) - trim_) * (1.0 - std::exp(-dt / 0.3));
    return pos_;
  }

private:
  static constexpr double kBucket = 0.5;   // s: the window the margin and the rate are measured over
  static constexpr double kStall = 0.080;  // s without audio = not flowing (a 21 ms buffer behind a 23 ms look: up to 67)
  static constexpr double kGuard = 0.003, kMaxGuard = 0.030;  // s kept in hand at the tightest: at first, at most
  static constexpr double kNear = 0.002;   // s: a margin this small was luck, and teaches like a miss

  double pos_ = 0.0, last_ = 0.0;
  double trim_ = 0.0, ratio_ = 1.0;
  double spread_ = 0.012;  // s: the sawtooth's height
  double guard_ = kGuard, missed_ = 0.0, short_ = 0.0;  // the reserve; by how much it was too small, once the audio is back
  double prevMin_ = 1e9, bucketMin_ = 1e9, bucketMax_ = 0.0;
  double bucketT_ = 0.0, bucketStart_ = 0.0, stalled_ = 0.0;
  bool valid_ = false, bucketBad_ = false, waiting_ = false, late_ = false;
};

class FrameClock {
public:
  // `raw`: the measured step (s); `period`: the display's refresh period (s; 0: unknown). A step close to a whole number
  // of refreshes is taken as that many; the error is carried, so the sum never drifts from real time.
  double step(double raw, double period) noexcept {
    if (period < 1.0 / 1000.0 || period > 1.0 / 20.0 || raw <= 0.0 || raw > 0.25) {
      debt_ = 0.0;
      return raw;
    }
    // Not running at the refresh rate (a throttled or unpaced loop, a wrong idea of the rate): real time is the only
    // honest answer.
    if (std::fabs(raw - std::max(1.0, std::round(raw / period)) * period) > 0.35 * period) {
      debt_ = 0.0;
      return raw;
    }
    const double due = raw + debt_;
    const double whole = std::max(1.0, std::round(due / period)) * period;
    // The error is paid back a little each frame: a whole refresh at once would be a visible jump every time a period
    // that is slightly off (59.94 read as 60) had added up to one.
    const double out = whole + 0.05 * (due - whole);
    debt_ = due - out;
    return out;
  }

private:
  double debt_ = 0.0;
};

}  // namespace pq::dsp
