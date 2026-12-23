#pragma once

// VS.10: how the Visualizer's spectrogram turns (turn_view.h): which way the three axes of the terrain point on the screen at
// every angle, on paper before anything is drawn. Pure functions of a pose.
//
//   box       (F, H, T), each −1 … 1 (H ± kHeight): frequency, level, time; now is at the front, T = +1.
//   Front     yaw 0, pitch 0: F to the right, H up, T towards the viewer.
//   Flat      yaw 90, pitch 90: T to the right, F up, H towards the viewer: the terrain from straight above is the spectrogram.
//   between   both angles fall together. With a = yaw = pitch the axes point (right, up) to
//               F (cos a, sin² a)    T (sin a, −sin a · cos a)    H (0, cos a)
//             so from Flat to Front higher frequencies go from up, by up-right, to the right, louder comes up, and older goes from
//             the left, by up-left, away to the back. Nothing is ever mirrored (the rotation has determinant 1) or upside down (no
//             axis' leading component changes its sign), and nothing rolls: H stays on the screen's vertical. The shortest turn
//             between the two poses, 120° about the box' diagonal, would tip the picture sideways.
//   limits    a drag stays where all of that holds.
// No perspective at the two ends: from above the terrain has to be the picture, from the front the EQ's display.

#include <algorithm>
#include <cmath>

#include "../meta/camera3d.h"
#include "pq/dsp/source_analyzer.h"

namespace pq::views::visualizer {

namespace turn {

inline constexpr cam3d::Pose kFlat{90.0f, 90.0f}, k3D{33.0f, 32.0f}, kFront{0.0f, 0.0f};
inline constexpr cam3d::Limits kLimits{-60.0f, 90.0f, 0.0f, 90.0f};
inline constexpr float kHeight = 0.58f, kPerspective = 0.24f;

inline float smooth(float x) noexcept {
  x = std::clamp(x, 0.0f, 1.0f);
  return x * x * (3.0f - 2.0f * x);
}
// How far from Flat it is (0 there, 1 from 45° on), and how far from Front (from 28° on).
inline float awayOf(const cam3d::Pose& p) noexcept { return smooth(std::max(std::fabs(90.0f - p.yaw), std::fabs(90.0f - p.pitch)) / 45.0f); }
inline float frontOf(const cam3d::Pose& p) noexcept { return 1.0f - smooth(std::max(std::fabs(p.yaw), std::fabs(p.pitch)) / 28.0f); }

// The projection that puts the box' outline, seen at `p`, exactly into a rect: `flat` at Flat, `turned` once it has turned.
inline cam3d::Projector projector(const cam3d::Pose& p, const ui::Rect& flat, const ui::Rect& turned) noexcept {
  const float k = awayOf(p);
  const auto mix = [k](float a, float b) { return a + (b - a) * k; };
  const ui::Rect r{mix(flat.x0, turned.x0), mix(flat.y0, turned.y0), mix(flat.x1, turned.x1), mix(flat.y1, turned.y1)};
  cam3d::Projector out;
  cam3d::rotation(p.yaw, p.pitch, 0.0f, out.R);
  if (p == cam3d::Pose{kFlat.yaw, kFlat.pitch}) {  // (exactly: cos 90° in floats is not 0)
    constexpr float kR[9] = {0, 0, 1, 1, 0, 0, 0, 1, 0};
    std::copy_n(kR, 9, out.R);
  }
  out.perspK = kPerspective * k * (1.0f - frontOf(p));
  float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
  for (const float f : {-1.0f, 1.0f})
    for (const float h : {-kHeight, kHeight})
      for (const float t : {-1.0f, 1.0f}) {
        const ui::Vec2 c = out(f, h, t);  // (scale 1, no offset yet)
        x0 = std::min(x0, c.x), x1 = std::max(x1, c.x), y0 = std::min(y0, c.y), y1 = std::max(y1, c.y);
      }
  out.sx = (r.x1 - r.x0) / std::max(x1 - x0, 1e-3f), out.sy = (r.y1 - r.y0) / std::max(y1 - y0, 1e-3f);
  // (zoomed about the middle of the rect, then moved)
  const float mx = 0.5f * (r.x0 + r.x1), my = 0.5f * (r.y0 + r.y1);
  out.cx = mx + (r.x0 - x0 * out.sx - mx) * p.zoom + p.panX * 0.5f * (r.x1 - r.x0);
  out.cy = my + (r.y0 - y0 * out.sy - my) * p.zoom - p.panY * 0.5f * (r.y1 - r.y0);
  out.sx *= p.zoom, out.sy *= p.zoom;
  return out;
}

// Where in the plane T = t the pointer is. False: it looks along the plane.
inline bool onPlane(const cam3d::Projector& v, ui::Vec2 at, float t, float& F, float& H) noexcept {
  // x (1 − k (R₂·q)) = R₀·q and the same for y, linear in F and H.
  const float x = (at.x - v.cx) / v.sx, y = (v.cy - at.y) / v.sy, k = v.perspK;
  const float a = v.R[0] + k * x * v.R[6], b = v.R[1] + k * x * v.R[7], c = x - (v.R[2] + k * x * v.R[8]) * t;
  const float d = v.R[3] + k * y * v.R[6], e = v.R[4] + k * y * v.R[7], f = y - (v.R[5] + k * y * v.R[8]) * t;
  const float det = a * e - b * d;
  if (std::fabs(det) < 1e-4f) return false;
  F = (c * e - b * f) / det, H = (a * f - c * d) / det;
  return true;
}

// The frequency axis across the box: rows of the picture ↔ F. bend 0: evenly, as Flat has them; 1: as the EQ's display has its
// frequencies (log(1 + Hz / 10)); the same function as the terrain's vertex shader (acrossAt).
struct Across {
  double row0 = 0.0, row1 = static_cast<double>(dsp::SourceColumn::kRows);
  float bend = 0.0f;
  static double bent(double row) noexcept {
    const double hz = static_cast<double>(dsp::SourceColumn::kFMin) *
                      std::pow(static_cast<double>(dsp::SourceColumn::kFMax) / static_cast<double>(dsp::SourceColumn::kFMin), row / static_cast<double>(dsp::SourceColumn::kRows));
    return std::log1p(hz / 10.0);
  }
  float at(double row) const noexcept {
    const double even = 2.0 * (row - row0) / (row1 - row0) - 1.0;
    if (bend == 0.0f) return static_cast<float>(even);
    const double lo = bent(row0), hi = bent(row1), to = 2.0 * (bent(row) - lo) / (hi - lo) - 1.0;
    return static_cast<float>(even + (to - even) * static_cast<double>(bend));
  }
  double rowOf(float f) const noexcept {
    double lo = row0, hi = row1;
    for (int i = 0; i < 40; ++i) {
      const double mid = 0.5 * (lo + hi);
      (at(mid) < f ? lo : hi) = mid;
    }
    return 0.5 * (lo + hi);
  }
};

}  // namespace turn
}  // namespace pq::views::visualizer
