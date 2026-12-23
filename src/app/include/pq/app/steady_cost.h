#pragma once

// AF.2: what a track costs, robust against preemption. The audio thread times its tasks by the clock, so a task that
// Windows takes the core from looks dear, and the average (CPU meter) keeps that for a while, most of all when the PC is
// busy. Such an error only ever ADDS time: so the lowest reading of each short window counts, and those are averaged. (Not
// one low quantile over everything: a track that plays half of the time would read as idle.) UI thread, pure.
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace pq::app {

class SteadyCost {
public:
  static constexpr double kWindow = 0.25;       // s, at least,
  static constexpr uint32_t kReadings = 8;      // and that many readings
  static constexpr double kSmooth = 2.0;        // s
  // A new reading, `dt` seconds after the last one.
  void add(float reading, double dt) noexcept {
    low_ = n_ == 0 ? reading : std::min(low_, reading);
    span_ += dt;
    if (++n_ < kReadings || span_ < kWindow) return;
    value_ = known_ ? value_ + static_cast<float>(1.0 - std::exp(-span_ / kSmooth)) * (low_ - value_) : low_;
    known_ = true;
    n_ = 0;
    span_ = 0.0;
  }
  float value() const noexcept { return known_ ? value_ : low_; }

private:
  float value_ = 0.0f, low_ = 0.0f;
  double span_ = 0.0;
  uint32_t n_ = 0;
  bool known_ = false;
};

}  // namespace pq::app
