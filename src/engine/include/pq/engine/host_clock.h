#pragma once

// The engine's time and the host's (T6.4; VS.26: out of LiveInput, for the transport's reports too). Every device callback
// is stamped at its start (AudioBlock::hostTime); the stamps jitter with the thread's wake-ups, and some drivers call twice
// close together and then leave a gap. This is the steady line through them: a first-order filter that follows the
// device's drift. Per callback a few additions and a comparison. One thread (the audio thread). RT-safe.

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace pq::engine {

class HostClock {
public:
  static constexpr double kGain = 1.0 / 64.0;  // the share of a callback's measured error taken, once settled
  static constexpr double kJump = 0.010;       // seconds: a larger error starts again there (a reopened device, a stall) …
  static constexpr double kJumpCallbacks = 1.5;  // … or this many callbacks, if they are longer: two in one go are no stall
  static constexpr double kOff = 0.002;        // seconds: a short gap in the stream shows as callbacks further off than this,
                                               // all by the same (within this) …
  static constexpr int kOffRun = 4;            // … at least so many in a row, for so long (seconds). A thread held up for a
  static constexpr double kOffLasts = 0.050;   // moment comes back sooner, and callbacks that come on another clock's tick
                                               // drift off and back: neither may pull the notes about
  static constexpr double kLateFade = 1.0 / 512.0;  // a callback: how fast a late one is forgotten

  // `clockHz`: ticks of the host clock per second (qpcNow100ns: 1e7).
  void prepare(double clockHz, double sampleRate) noexcept {
    *this = HostClock{};
    ticksPerFrame_ = clockHz / sampleRate;
    framesPerTick_ = sampleRate / clockHz;
    hz_ = clockHz;
  }

  // The callback stamped `host` begins at engine frame `frame`. More blocks of the same callback, or no stamp (0): nothing.
  void update(int64_t host, int64_t frame) noexcept {  // RT-safe
    if (host == 0 || (seen_ != 0 && host == last_)) return;
    last_ = host;
    const auto at = static_cast<double>(host);
    if (seen_ != 0) {
      const double ran = static_cast<double>(frame - frame_) * ticksPerFrame_;  // the callback before
      const double predicted = host_ + ran, err = at - predicted;
      const double off = std::fabs(err), alike = kOff * hz_;
      least_ = std::min(least_, err), most_ = std::max(most_, err);
      if (off <= alike) run_ = 0;
      else if (run_ == 0 || most_ - least_ > alike) run_ = 1, since_ = at, least_ = most_ = err;
      else ++run_;
      const bool moved = run_ >= kOffRun && at - since_ >= kOffLasts * hz_;
      if (ran >= 0.0 && off <= std::max(kJump * hz_, kJumpCallbacks * ran) && !moved) {
        frame_ = frame;
        host_ = predicted + err * std::max(kGain, 1.0 / static_cast<double>(seen_ + 1));  // (the mean of the first ones)
        if (seen_ < 64) ++seen_;
        late_ = std::max(err * framesPerTick_, late_ * (1.0 - kLateFade));
        return;
      }
    }
    seen_ = 1;
    run_ = 0;
    frame_ = frame;
    host_ = at;
  }

  bool known() const noexcept { return seen_ != 0; }  // RT-safe
  int64_t frameAt(int64_t host) const noexcept {       // RT-safe; known() only
    return frame_ + static_cast<int64_t>(std::llround((static_cast<double>(host) - host_) * framesPerTick_));
  }
  double hostAt(int64_t frame) const noexcept { return host_ + static_cast<double>(frame - frame_) * ticksPerFrame_; }  // RT-safe; known() only
  // How many frames after its time a callback comes at worst, lately.
  double lateFrames() const noexcept { return late_; }  // RT-safe

private:
  uint32_t seen_ = 0;  // callbacks since it started (again), at most 64; 0: none
  int run_ = 0;        // so many in a row off by the same: the first at since_, their errors from least_ to most_
  double since_ = 0.0, least_ = 0.0, most_ = 0.0;
  int64_t last_ = 0;   // the last stamp
  int64_t frame_ = 0;  // engine frame frame_ is at host time host_ (double: below a tick)
  double host_ = 0.0;
  double late_ = 0.0;
  double hz_ = 0.0, ticksPerFrame_ = 0.0, framesPerTick_ = 0.0;
};

}  // namespace pq::engine
