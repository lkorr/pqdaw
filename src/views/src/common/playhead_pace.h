#pragma once

// VS.26: when a view that draws the playhead as a line looks at it again (Widget::requestFrameTimer): when the line reaches
// its next pixel, so it is redrawn once per pixel, in the frame that shows it there, and not in between. Shared by the
// arrangement, the piano roll, the sample window, the circuit's lanes and the Visualizer's print.

#include <algorithm>
#include <cmath>

namespace pq::views {

inline constexpr double kPlayheadLook = 0.1;  // seconds between two looks at most: the tempo, the zoom, a stop

// Seconds until a line at device x that moves right by pxPerSecond stands on another pixel (it is drawn at floor(x)); no
// later than when it jumps back (PlayheadSnapshot::jumpsIn).
inline double playheadWait(double x, double pxPerSecond, double jumpsIn) noexcept {
  constexpr double kPast = 1e-4;       // of a pixel, and
  constexpr double kAfterJump = 1e-4;  // seconds: past it for sure
  const double left = std::floor(x) + 1.0 + kPast - x;
  return std::clamp(std::min(left / std::max(1e-9, pxPerSecond), jumpsIn + kAfterJump), 0.0, kPlayheadLook);
}

}  // namespace pq::views
