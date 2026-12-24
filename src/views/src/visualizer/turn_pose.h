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
//   lens      one scale for both directions of the screen, and perspective by the depth on the floor alone, as through a shift lens: what
//             is upright stands upright at every angle, and the floor's two axes are those of one rotation. (Until VS.22 the turned
//             picture was stretched to the pane: peaks leaned by up to 33° in a wide one, and the floor was sheared.)
//   lengths   The pane is filled by the box' own lengths instead, a different one along each axis: from above as long and as wide as the
//             picture, from the front as wide and as high as the display, between them a land that is deeper than it is high; the change
//             goes along with the turn. A low pane is looked at from lower down (home()), so the land fills it.
// No perspective at the two ends: from above the terrain has to be the picture, from the front the EQ's display.

#include <algorithm>
#include <cmath>

#include "../meta/camera3d.h"
#include "pq/dsp/source_analyzer.h"

namespace pq::views::visualizer {

namespace turn {

inline constexpr cam3d::Pose kFlat{90.0f, 90.0f}, kFront{0.0f, 0.0f};
inline constexpr cam3d::Limits kLimits{-60.0f, 90.0f, 0.0f, 90.0f};
inline constexpr float kHeight = 0.58f, kPerspective = 0.34f;
inline constexpr float kZoom0 = 0.5f, kZoom1 = 8.0f;

inline float smooth(float x) noexcept {
  x = std::clamp(x, 0.0f, 1.0f);
  return x * x * (3.0f - 2.0f * x);
}
// How far from Flat it is (0 there, 1 from 45° on), and how far from Front (from 28° on).
inline float awayOf(const cam3d::Pose& p) noexcept { return smooth(std::max(std::fabs(90.0f - p.yaw), std::fabs(90.0f - p.pitch)) / 45.0f); }
inline float frontOf(const cam3d::Pose& p) noexcept { return 1.0f - smooth(std::max(std::fabs(p.yaw), std::fabs(p.pitch)) / 28.0f); }

// How the land stands in a pane, by the pane's height over its width: a low one is looked at from lower down and has low ridges, a tall
// one has high ones.
struct Stand {
  float yaw = 33.0f, pitch = 32.0f;  // where 3D opens
  float deep = 0.95f, high = 0.25f;  // half its length in time, half its height; half its length in frequency is 1
  float pane = 1.0f;
};
inline Stand standIn(const ui::Rect& turned) noexcept {
  const float w = turned.x1 - turned.x0, h = turned.y1 - turned.y0;
  if (!(w > 1.0f) || !(h > 1.0f)) return {};
  constexpr float kLow = 0.27f, kEven = 0.9f, kTallHigher = 2.0f;
  const float pane = h / w, t = std::clamp(std::log(pane / kLow) / std::log(kEven / kLow), -0.45f, 1.0f), u = std::clamp(std::log2(pane / kEven), 0.0f, 1.0f);
  const float high = 0.117f * std::pow(0.25f / 0.117f, t) * std::pow(1.6f, u) * std::pow(kTallHigher, smooth(std::log2(pane / 0.6f)));
  return {28.0f + 5.0f * t, 12.0f + 20.0f * t + 10.0f * u, 0.85f + 0.1f * t + 0.3f * u, high, pane};
}
inline cam3d::Pose home(const ui::Rect& turned) noexcept {
  const Stand s = standIn(turned);
  return {s.yaw, s.pitch};
}

// The view of the box: turned, each axis with its own length, one scale.
struct Lens {
  float R[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};  // the rotation (cam3d::rotation; no roll: R[1] = 0)
  float len[3] = {1.0f, 1.0f, 1.0f};         // what 1 is along F, H, T
  float s = 1.0f, cx = 0.0f, cy = 0.0f, perspK = 0.0f;
  ui::Vec2 operator()(float f, float h, float t) const noexcept {
    f *= len[0], h *= len[1], t *= len[2];
    const float w = 1.0f / std::max(0.35f, 1.0f - perspK * (R[6] * f + R[8] * t));  // (the floor's part of the depth)
    return {cx + (R[0] * f + R[1] * h + R[2] * t) * w * s, cy - (R[3] * f + R[4] * h + R[5] * t) * w * s};
  }
  // + towards the viewer; along every line of sight the order of what lies on it.
  float depth(float f, float h, float t) const noexcept { return R[6] * f * len[0] + R[7] * h * len[1] + R[8] * t * len[2]; }
};

// … at `p`, its angles alone: all of the box is in the rect, the highest peak there can be included, and fills it in one direction. `flat`: the rect at Flat, `turned`: once turned.
// `outline`: where it is seen. `top`: as high as what stands in the box (VS.25: the EQ's plane is over the land).
inline Lens fitted(const cam3d::Pose& p, const ui::Rect& flat, const ui::Rect& turned, ui::Rect& outline, float top = kHeight) noexcept {
  const float k = awayOf(p), front = frontOf(p);
  const auto mix = [k](float a, float b) { return a + (b - a) * k; };
  const ui::Rect r{mix(flat.x0, turned.x0), mix(flat.y0, turned.y0), mix(flat.x1, turned.x1), mix(flat.y1, turned.y1)};
  Lens out;
  cam3d::rotation(p.yaw, p.pitch, 0.0f, out.R);
  if (p.yaw == kFlat.yaw && p.pitch == kFlat.pitch) {  // (exactly: cos 90° in floats is not 0)
    constexpr float kR[9] = {0, 0, 1, 1, 0, 0, 0, 1, 0};
    std::copy_n(kR, 9, out.R);
  }
  // As long as time lies across the pane, the lengths are the flat picture's; they become the land's as frequency turns there.
  const Stand land = standIn(turned);
  const float turnedBy = smooth((90.0f - p.yaw) / 57.0f), wide = std::max(1.0f, flat.x1 - flat.x0), tall = std::max(1.0f, flat.y1 - flat.y0);
  const float a = std::pow(tall / wide, 1.0f - turnedBy), b = std::pow(land.deep, turnedBy), h = std::pow(land.high, 1.0f - front) * std::pow(land.pane, front), one = 1.0f / std::max(a, b);
  out.len[0] = a * one, out.len[1] = h * one / kHeight, out.len[2] = b * one;
  out.perspK = kPerspective * k * (1.0f - front);
  float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
  for (const float f : {-1.0f, 1.0f})
    for (const float high : {-kHeight, top})
      for (const float t : {-1.0f, 1.0f}) {
        const ui::Vec2 c = out(f, high, t);  // (scale 1, no offset yet)
        x0 = std::min(x0, c.x), x1 = std::max(x1, c.x), y0 = std::min(y0, c.y), y1 = std::max(y1, c.y);
      }
  out.s = std::min((r.x1 - r.x0) / std::max(x1 - x0, 1e-3f), (r.y1 - r.y0) / std::max(y1 - y0, 1e-3f));
  out.cx = 0.5f * (r.x0 + r.x1) - 0.5f * (x0 + x1) * out.s, out.cy = 0.5f * (r.y0 + r.y1) - 0.5f * (y0 + y1) * out.s;
  outline = {out.cx + x0 * out.s, out.cy + y0 * out.s, out.cx + x1 * out.s, out.cy + y1 * out.s};
  return out;
}

// … zoomed about the middle of `turned`, then moved (panX, panY: in halves of `turned`, right and up).
inline Lens projector(const cam3d::Pose& p, const ui::Rect& flat, const ui::Rect& turned, float top = kHeight) noexcept {
  ui::Rect outline;
  Lens out = fitted(p, flat, turned, outline, top);
  if (p.zoom == 1.0f && p.panX == 0.0f && p.panY == 0.0f) return out;
  const float mx = 0.5f * (turned.x0 + turned.x1), my = 0.5f * (turned.y0 + turned.y1);
  out.cx = mx + (out.cx - mx) * p.zoom + p.panX * 0.5f * (turned.x1 - turned.x0);
  out.cy = my + (out.cy - my) * p.zoom - p.panY * 0.5f * (turned.y1 - turned.y0);
  out.s *= p.zoom;
  return out;
}

// The way from one view to another (Orbit::turnTo): out of Flat it first tips back and then turns, into Flat the other way round, so the
// picture stays as wide as the pane. (Both at once it would shrink to a third in the middle of the way.)
inline float leadOf(const cam3d::Pose& from, const cam3d::Pose& to) noexcept {
  constexpr float kAhead = 0.35f;
  return kAhead * (awayOf(to) - awayOf(from));
}

// Moved by `d` px.
inline void moveBy(cam3d::Pose& p, ui::Vec2 d, const ui::Rect& turned) noexcept {
  p.panX += 2.0f * d.x / std::max(1.0f, turned.x1 - turned.x0), p.panY -= 2.0f * d.y / std::max(1.0f, turned.y1 - turned.y0);
}
// Zoomed: what is seen at `at` stays there.
inline void zoomAt(cam3d::Pose& p, float times, ui::Vec2 at, const ui::Rect& turned) noexcept {
  const float to = std::clamp(p.zoom * times, kZoom0, kZoom1), by = to / p.zoom;
  const float x = 2.0f * (at.x - 0.5f * (turned.x0 + turned.x1)) / std::max(1.0f, turned.x1 - turned.x0), y = 2.0f * (0.5f * (turned.y0 + turned.y1) - at.y) / std::max(1.0f, turned.y1 - turned.y0);
  p.panX = p.panX * by + x * (1.0f - by), p.panY = p.panY * by + y * (1.0f - by);
  p.zoom = std::fabs(to - 1.0f) < 1e-3f ? 1.0f : to;
}
// The land stays in the pane: at least a third of it, or a third of the pane where that is less.
inline void keepIn(cam3d::Pose& p, const ui::Rect& flat, const ui::Rect& turned, float top = kHeight) noexcept {
  ui::Rect o;
  (void)fitted(p, flat, turned, o, top);
  const auto keep = [zoom = p.zoom](float& pan, float o0, float o1, float r0, float r1) {
    const float half = 0.5f * std::max(1.0f, r1 - r0), mid = 0.5f * (r0 + r1), lo = (o0 - mid) * zoom, hi = (o1 - mid) * zoom;
    const float least = std::min(hi - lo, 2.0f * half) / 3.0f;
    pan = std::clamp(pan, (least - half - hi) / half, (half - least - lo) / half);
  };
  keep(p.panX, o.x0, o.x1, turned.x0, turned.x1);
  float down = -p.panY;
  keep(down, o.y0, o.y1, turned.y0, turned.y1);
  p.panY = -down;
}

// Where in the plane T = t the pointer is. False: it looks along the plane.
inline bool onPlane(const Lens& v, ui::Vec2 at, float t, float& F, float& H) noexcept {
  // x (1 − k (R₆ f + R₈ t)) = R₀·q and the same for y, linear in f and h (the box' own lengths).
  const float x = (at.x - v.cx) / v.s, y = (v.cy - at.y) / v.s, k = v.perspK;
  t *= v.len[2];
  const float a = v.R[0] + k * x * v.R[6], b = v.R[1], c = x - (v.R[2] + k * x * v.R[8]) * t;
  const float d = v.R[3] + k * y * v.R[6], e = v.R[4], f = y - (v.R[5] + k * y * v.R[8]) * t;
  const float det = a * e - b * d;
  if (std::fabs(det) < 1e-4f) return false;
  F = (c * e - b * f) / det / v.len[0], H = (a * f - c * d) / det / v.len[1];
  return true;
}

// The way of a drag that takes the flat picture: any way it is pulled it lifts off, and to the left it turns as well. (By the way of
// every other drag, right and down would do nothing there: it cannot be seen from beyond above.) `d`: px from the press, logical.
inline cam3d::Pose lifted(ui::Vec2 d, float degreesPerPx) noexcept {
  const float aside = 150.0f * (1.0f - std::exp(-std::fabs(d.x) / 150.0f));
  return {std::clamp(90.0f + degreesPerPx * d.x, kLimits.yaw0, kLimits.yaw1), std::clamp(90.0f - degreesPerPx * std::hypot(d.y, aside), kLimits.pitch0, kLimits.pitch1)};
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
