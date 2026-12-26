#pragma once

// OPT D7: when a buffer that keeps its capacity between frames has been too large for long enough to start again smaller. One frame
// of a zoomed-out project needs several times what the others do, and what it grew stayed for the session.

#include <algorithm>
#include <cstdint>

namespace pq::ui {

class KeptSize {
public:
  static constexpr uint64_t kKeepBytes = uint64_t(4) << 20;  // never smaller than this: an ordinary full frame (150k vertices) fits
  static constexpr double kSmallFor = 5.0;                   // s without a frame that needed a quarter of it
  static constexpr double kRest = 0.25;                      // s without any frame: no drag, no animation is under way

  // A frame at `now` (s) needs `need` of `capacity` bytes. Returns the bytes to start again with, or 0: keep it.
  uint64_t use(uint64_t need, uint64_t capacity, double now) noexcept {
    if (capacity <= kKeepBytes) return 0;
    const bool rested = now - usedAt_ > kRest;
    usedAt_ = now;
    if (bigAt_ < 0.0 || need > capacity / 4) {  // (the first look at it: it has only just grown)
      bigAt_ = now;
      peak_ = need > capacity / 4 ? 0 : need;
      return 0;
    }
    peak_ = std::max(peak_, need);
    if (!rested || now - bigAt_ < kSmallFor) return 0;
    bigAt_ = -1.0;
    return std::max(peak_, kKeepBytes);
  }

private:
  double usedAt_ = 0.0, bigAt_ = -1.0;
  uint64_t peak_ = 0;  // the most a frame needed since the last large one
};

// Seconds of the steady clock.
double keptClock() noexcept;

}  // namespace pq::ui
