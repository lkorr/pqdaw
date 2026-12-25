#pragma once

// ZW.8b: the lines of a sample's hits (its transients) over its waveform, where a grid is drawn too. With a loop that is in time
// the grid's line falls on the same column or one beside it, and the two look like one thick line, half dashed. So there is one
// line: the hit's, at its own column (a click takes the hit), in the grid line's ink if that is the stronger one, else in its own.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

#include "pq/ui/color.h"

namespace pq::views {

struct HitLines {
  std::span<const float> x;  // their columns, ascending (device px)
  std::span<ui::Rgba> ink;   // the line of each
  ui::Rgba ground = 0;       // what they are drawn on, without a clip's or a stretch's tint: a bar keeps its ink on any of them
  float top = 0.0f;          // they go from here down: above it the grid's lines stay
  float reach = 0.0f;        // px

  // A grid line in `line` at column `at`: whether a hit is within reach, whose line is it then too.
  bool take(float at, ui::Rgba line) const noexcept {
    const auto i = std::lower_bound(x.begin(), x.end(), at);
    auto n = static_cast<size_t>(i - x.begin());
    if (n == x.size() || (n > 0 && at - x[n - 1] < x[n] - at)) {
      if (n == 0) return false;
      --n;
    }
    if (std::abs(x[n] - at) > reach) return false;
    if (strength(line) > strength(ink[n])) ink[n] = line;
    return true;
  }

private:
  uint32_t strength(ui::Rgba c) const noexcept {
    const auto d = [](uint32_t a, uint32_t b) { return a > b ? a - b : b - a; };
    return ui::alphaOf(c) * (d(ui::redOf(c), ui::redOf(ground)) + d(ui::greenOf(c), ui::greenOf(ground)) + d(ui::blueOf(c), ui::blueOf(ground)));
  }
};

}  // namespace pq::views
