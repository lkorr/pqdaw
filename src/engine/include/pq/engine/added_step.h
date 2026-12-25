#pragma once

// VS.52: the device's sound where it comes from somewhere else from one block to the next (added_solo.h: its AddedSolo is gone with
// the window, or began anew): the step between the two dies away instead of being a click. Audio thread, RT-safe.

#include <algorithm>
#include <cstdint>

namespace pq::engine {

class AddedStep {
public:
  bool busy() const noexcept { return heard_ || left_ != 0; }
  bool heard() const noexcept { return heard_; }
  // A block of the first two channels: `heard`: an AddedSolo is in it; `broke`: it does not follow on the last one.
  void block(float* const* out, uint32_t channels, uint32_t n, bool heard, bool broke) noexcept {  // RT-safe
    if (n == 0) return;
    const uint32_t ch = std::min(channels, 2u);
    if (broke) {
      for (uint32_t c = 0; c < ch; ++c) step_[c] = last_[c] - out[c][0];
      left_ = kFrames;
    }
    const uint32_t m = std::min(left_, n);
    for (uint32_t c = 0; c < ch; ++c) {
      for (uint32_t f = 0; f < m; ++f) {
        const float g = static_cast<float>(left_ - f) * (1.0f / kFrames);
        out[c][f] += step_[c] * g * g * g;
      }
      const float l = out[c][n - 1];
      last_[c] = l - l == 0.0f ? l : 0.0f;
    }
    left_ -= m;
    heard_ = heard;
  }

private:
  static constexpr uint32_t kFrames = 512;
  bool heard_ = false;
  uint32_t left_ = 0;
  float last_[2] = {}, step_[2] = {};
};

}  // namespace pq::engine
