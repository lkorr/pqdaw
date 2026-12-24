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
//   a drag    turns a rigid land on a turntable: yaw and pitch change, nothing else. Its three lengths, its scale and how far away
//             its middle is are those it opened with (opened()), and the point it turns about stays where it is on the screen (Hold): the
//             land's middle, or the middle of what is seen of it once it was moved or zoomed. (Until VS.28 it was fitted into the pane anew at
//             every angle, with other lengths at each: under the hand it grew, shrank, slid and changed its shape, which the eye takes for
//             a roll.)
//   the ends  From above it has to be the flat picture, from the front the EQ's display: as long and as wide as those, without
//             perspective. That change is made on the last kEnds degrees before them, and over the whole way a button turns it (Ends).

#include <algorithm>
#include <cmath>
#include <vector>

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
// The last degrees before Flat and before Front, on which the land becomes what is seen there.
inline constexpr float kEnds = 10.0f;
struct Ends {
  float flat = kEnds, front = kEnds;
  bool operator==(const Ends&) const = default;
};
// (both angles' mean: it goes along with whichever of them turns, so on a way on which one goes ahead the land stays in the pane)
inline float fromFlat(const cam3d::Pose& p) noexcept { return 0.5f * (std::fabs(90.0f - p.yaw) + std::fabs(90.0f - p.pitch)); }
inline float fromFront(const cam3d::Pose& p) noexcept { return 0.5f * (std::fabs(p.yaw) + std::fabs(p.pitch)); }
// How far from Flat it is (0 there, 1 from its last degrees on), and how near to Front (1 there).
inline float awayOf(const cam3d::Pose& p, const Ends& e = {}) noexcept { return smooth(fromFlat(p) / e.flat); }
inline float frontOf(const cam3d::Pose& p, const Ends& e = {}) noexcept { return 1.0f - smooth(fromFront(p) / e.front); }
// A button's way out of one of them or into it takes all of the way for that.
inline Ends endsOf(const cam3d::Pose& from, const cam3d::Pose& to) noexcept {
  const auto reach = [](float a, float b) { return std::min(a, b) == 0.0f ? std::max({kEnds, a, b}) : kEnds; };
  return {reach(fromFlat(from), fromFlat(to)), reach(fromFront(from), fromFront(to))};
}
// … that begins on another one (`now`: its): nothing jumps. What is too long after it is taken back then (TurnView::settle).
inline Ends endsOf(const cam3d::Pose& from, const cam3d::Pose& to, const Ends& now) noexcept {
  const Ends e = endsOf(from, to);
  return {std::max(e.flat, now.flat), std::max(e.front, now.front)};
}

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
  bool operator==(const Lens&) const = default;
  ui::Vec2 operator()(float f, float h, float t) const noexcept {
    f *= len[0], h *= len[1], t *= len[2];
    const float w = 1.0f / std::max(0.35f, 1.0f - perspK * (R[6] * f + R[8] * t));  // (the floor's part of the depth)
    return {cx + (R[0] * f + R[1] * h + R[2] * t) * w * s, cy - (R[3] * f + R[4] * h + R[5] * t) * w * s};
  }
  // + towards the viewer; along every line of sight the order of what lies on it.
  float depth(float f, float h, float t) const noexcept { return R[6] * f * len[0] + R[7] * h * len[1] + R[8] * t * len[2]; }
};

// What the box takes up on the screen. `top`: as high as what stands in it (VS.25: the EQ's plane is over the land).
inline ui::Rect outlineOf(const Lens& v, float top = kHeight) noexcept {
  ui::Rect o{1e9f, 1e9f, -1e9f, -1e9f};
  for (const float f : {-1.0f, 1.0f})
    for (const float h : {-kHeight, top})
      for (const float t : {-1.0f, 1.0f}) {
        const ui::Vec2 c = v(f, h, t);
        o = {std::min(o.x0, c.x), std::min(o.y0, c.y), std::max(o.x1, c.x), std::max(o.y1, c.y)};
      }
  return o;
}

// The land as it opens in a pane: all of the box is in the rect and fills it in one direction, its longer side on the floor is 1.
inline Lens opened(const ui::Rect& turned, float top = kHeight) noexcept {
  const Stand land = standIn(turned);
  Lens out;
  cam3d::rotation(land.yaw, land.pitch, 0.0f, out.R);
  const float one = 1.0f / std::max(1.0f, land.deep);
  out.len[0] = one, out.len[1] = land.high * one / kHeight, out.len[2] = land.deep * one;
  out.perspK = kPerspective;
  const ui::Rect o = outlineOf(out, top);  // (scale 1, no offset yet)
  out.s = std::min((turned.x1 - turned.x0) / std::max(o.x1 - o.x0, 1e-3f), (turned.y1 - turned.y0) / std::max(o.y1 - o.y0, 1e-3f));
  out.cx = 0.5f * (turned.x0 + turned.x1) - 0.5f * (o.x0 + o.x1) * out.s, out.cy = 0.5f * (turned.y0 + turned.y1) - 0.5f * (o.y0 + o.y1) * out.s;
  return out;
}

// … turned to `p` as it is, zoomed, and moved (panX, panY: its middle, in halves of `turned`, right and up).
inline Lens rigid(const cam3d::Pose& p, const ui::Rect& turned, float top = kHeight) noexcept {
  Lens out = opened(turned, top);
  cam3d::rotation(p.yaw, p.pitch, 0.0f, out.R);
  out.s *= p.zoom;
  out.cx += p.panX * 0.5f * (turned.x1 - turned.x0), out.cy -= p.panY * 0.5f * (turned.y1 - turned.y0);
  return out;
}

// What is seen: that, and near the ends more and more what is seen there. `flat`: the picture's rect at Flat, `turned`: the land's once turned.
inline Lens projector(const cam3d::Pose& p, const ui::Rect& flat, const ui::Rect& turned, float top = kHeight, const Ends& e = {}) noexcept {
  Lens out = rigid(p, turned, top);
  const float above = 1.0f - awayOf(p, e), front = std::min(frontOf(p, e), 1.0f - above), land = 1.0f - above - front;
  if (above == 0.0f && front == 0.0f) return out;
  if (fromFlat(p) == 0.0f) {  // (exactly: cos 90° in floats is not 0)
    constexpr float kR[9] = {0, 0, 1, 1, 0, 0, 0, 1, 0};
    std::copy_n(kR, 9, out.R);
  }
  const Stand stand = standIn(turned);
  const float wide = 0.5f * std::max(1.0f, flat.x1 - flat.x0), tall = 0.5f * std::max(1.0f, flat.y1 - flat.y0);
  const float across = 0.5f * std::max(1.0f, turned.x1 - turned.x0) * p.zoom, up = 0.5f * std::max(1.0f, turned.y1 - turned.y0) * p.zoom;
  const float atFlat[3] = {tall, stand.high * wide / kHeight, wide}, atFront[3] = {across, up / kHeight, stand.deep * across};
  float px[3];  // that 1 is along F, H, T
  for (int i = 0; i < 3; ++i) px[i] = std::pow(out.s * out.len[i], land) * std::pow(atFlat[i], above) * std::pow(atFront[i], front);
  const float s = std::max(px[0], px[2]);
  out.perspK *= land * s / out.s;  // (as far away, whatever is 1 now)
  out.s = s;
  for (int i = 0; i < 3; ++i) out.len[i] = px[i] / s;
  const float mx = 0.5f * (turned.x0 + turned.x1) + p.panX * 0.5f * (turned.x1 - turned.x0), my = 0.5f * (turned.y0 + turned.y1) - p.panY * 0.5f * (turned.y1 - turned.y0);
  out.cx = land * out.cx + above * 0.5f * (flat.x0 + flat.x1) + front * mx, out.cy = land * out.cy + above * 0.5f * (flat.y0 + flat.y1) + front * my;
  return out;
}

// Everything in the box on the line of sight through a place on the screen: A + B z, z as Lens::depth.
// The lens' x w = R₀·p, y w = R₁·p, with p in the box' own lengths, z = R₂·p, and w = 1 − k (z − R₇ p₁), the depth without the height's part.
// The rows of R are a basis and R₁ = 0, so p₁ = R₄ y w + R₇ z, and with it w = (1 − k (1 − R₇²) z) / (1 − k R₇ R₄ y): p is linear in z.
struct Sight {
  float A[3], B[3];
  float z0 = -4.0f, z1 = 4.0f;  // (no corner of the box is as far away)
  float over = 1.0f;            // 0 where the floor has its horizon
};
inline Sight sightOf(const Lens& v, ui::Vec2 px) noexcept {
  const float x = (px.x - v.cx) / v.s, y = (v.cy - px.y) / v.s, k = v.perspK, up = v.R[7];
  Sight s;
  s.over = 1.0f - k * up * v.R[4] * y;
  if (std::fabs(s.over) < 1e-4f) s.over = 1e-4f;
  const float w0 = 1.0f / s.over, w1 = -k * (1.0f - up * up) * w0;
  for (int i = 0; i < 3; ++i) {
    const float at = v.R[i] * x + v.R[3 + i] * y;
    s.A[i] = at * w0 / v.len[i], s.B[i] = (at * w1 + v.R[6 + i]) / v.len[i];
  }
  return s;
}

struct Point {
  float F = 0.0f, H = 0.0f, T = 0.0f;  // (the box' middle)
  bool operator==(const Point&) const = default;
};
// The middle of what is seen of the land in `pane`: on the line of sight there, near the ground (its ridges are most often low), or as near to
// the box' middle as that line comes where it goes along the ground.
inline Point middleOf(const Lens& v, const ui::Rect& pane, float top = kHeight) noexcept {
  const ui::Rect o = outlineOf(v, top);
  const auto mid = [](float a0, float a1, float b0, float b1) { return 0.5f * (std::clamp(a0, b0, b1) + std::clamp(a1, b0, b1)); };
  const Sight s = sightOf(v, {mid(o.x0, o.x1, pane.x0, pane.x1), mid(o.y0, o.y1, pane.y0, pane.y1)});
  constexpr float kGround = -0.3f * kHeight, kMost[3] = {1.0f, 10.0f, 1.0f};  // (that much more a way off the ground counts)
  float a = 0.0f, b = 0.0f;
  for (int i = 0; i < 3; ++i) {
    const float n = kMost[i] * v.len[i] * v.len[i];
    a += n * s.B[i] * (s.A[i] - (i == 1 ? kGround : 0.0f)), b += n * s.B[i] * s.B[i];
  }
  const float z = -a / std::max(b, 1e-6f);
  return {std::clamp(s.A[0] + s.B[0] * z, -1.0f, 1.0f), std::clamp(s.A[1] + s.B[1] * z, -kHeight, top), std::clamp(s.A[2] + s.B[2] * z, -1.0f, 1.0f)};
}

// Moved by `d` px.
inline void moveBy(cam3d::Pose& p, ui::Vec2 d, const ui::Rect& turned) noexcept {
  p.panX += 2.0f * d.x / std::max(1.0f, turned.x1 - turned.x0), p.panY -= 2.0f * d.y / std::max(1.0f, turned.y1 - turned.y0);
}

// A drag's hold of the land: `about` stays at `at`. (Without one its middle stays.) On the way into Front and out of it that is so as well when
// it is seen from close by; else Front would be moved up or down by it, away from the EQ's display that it is: there it stays in the land as
// it is between the ends (`between`).
struct Hold {
  Point about;
  ui::Vec2 at, between;
};
inline Hold holdOf(const cam3d::Pose& p, const Point& q, const ui::Rect& flat, const ui::Rect& turned, float top = kHeight, const Ends& e = {}) noexcept {
  return {q, projector(p, flat, turned, top, e)(q.F, q.H, q.T), rigid(p, turned, top)(q.F, q.H, q.T)};
}
// `p`, with other angles than when it was taken hold of, moved as far as it takes.
inline void turnedAbout(cam3d::Pose& p, const Hold& h, const ui::Rect& flat, const ui::Rect& turned, float top = kHeight, const Ends& e = {}) noexcept {
  const Point& q = h.about;
  const ui::Vec2 a = rigid(p, turned, top)(q.F, q.H, q.T), b = projector(p, flat, turned, top, e)(q.F, q.H, q.T);
  const float much = smooth(p.zoom - 1.0f) * awayOf(p, e);  // (Flat is where it is)
  const auto by = [much](float land, float seen) { return land + (seen - land) * much; };
  moveBy(p, {by(h.between.x - a.x, h.at.x - b.x), by(h.between.y - a.y, h.at.y - b.y)}, turned);
}

// The way from one view to another (Orbit::turnTo): out of Flat it first tips back and then turns, into Flat the other way round, so the
// picture stays as wide as the pane.
inline float leadOf(const cam3d::Pose& from, const cam3d::Pose& to) noexcept {
  constexpr float kAhead = 0.35f;
  return kAhead * (awayOf(to) - awayOf(from));
}

// Zoomed: what is seen at `at` stays there. `now`: the lens at p.
inline void zoomAt(cam3d::Pose& p, float times, ui::Vec2 at, const Lens& now, const ui::Rect& turned) noexcept {
  float to = std::clamp(p.zoom * times, kZoom0, kZoom1);
  if (std::fabs(to - 1.0f) < 1e-3f) to = 1.0f;
  const float by = to / p.zoom;
  moveBy(p, {(at.x - now.cx) * (1.0f - by), (at.y - now.cy) * (1.0f - by)}, turned);
  p.zoom = to;
}
// The land stays in the pane: at least a third of it, or a third of the pane where that is less; or as much of it as there was (`o`, its
// outline before; turned about its end it may have been less). `now`: … as it is at `p`.
inline void keepIn(cam3d::Pose& p, const ui::Rect& now, const ui::Rect& turned, const ui::Rect* o = nullptr) noexcept {
  const auto keep = [](float n0, float n1, float r0, float r1, float o0, float o1) {
    const float all = r1 - r0;
    const float share = std::clamp((std::min(o1, r1) - std::max(o0, r0)) / std::max(1.0f, std::min(o1 - o0, all)), 0.0f, 1.0f / 3.0f), least = share * std::min(n1 - n0, all);
    return n1 < r0 + least ? r0 + least - n1 : n0 > r1 - least ? r1 - least - n0 : 0.0f;
  };
  const ui::Rect was = o != nullptr ? *o : turned;
  moveBy(p, {keep(now.x0, now.x1, turned.x0, turned.x1, was.x0, was.x1), keep(now.y0, now.y1, turned.y0, turned.y1, was.y0, was.y1)}, turned);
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
  double row0, row1;  // (not set apart from the rest: what they are bent to goes with them)
  float bend;
  Across() noexcept : Across(0.0, static_cast<double>(dsp::SourceColumn::kRows), 0.0f) {}
  Across(double from, double to, float by) noexcept : row0(from), row1(to), bend(by), lo_(bent(from)), hi_(bent(to)) {}
  bool operator==(const Across&) const = default;
  static double bent(double row) noexcept {
    const double hz = static_cast<double>(dsp::SourceColumn::kFMin) *
                      std::pow(static_cast<double>(dsp::SourceColumn::kFMax) / static_cast<double>(dsp::SourceColumn::kFMin), row / static_cast<double>(dsp::SourceColumn::kRows));
    return std::log1p(hz / 10.0);
  }
  float at(double row) const noexcept {
    const double even = 2.0 * (row - row0) / (row1 - row0) - 1.0;
    if (bend == 0.0f) return static_cast<float>(even);
    const double to = 2.0 * (bent(row) - lo_) / (hi_ - lo_) - 1.0;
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

private:
  double lo_, hi_;
};

// at() for many places: looked up in a row of them (a power and a logarithm each), and evenly from one to the next. A thousandth of a px off.
class AcrossRows {
public:
  void set(const Across& a) {
    if (!at_.empty() && a == of_) return;
    of_ = a;
    at_.resize(dsp::SourceColumn::kRows + 1);
    for (size_t r = 0; r < at_.size(); ++r) at_[r] = a.at(static_cast<double>(r));
  }
  float at(double row) const noexcept {
    if (at_.empty() || !(row >= 0.0 && row < static_cast<double>(at_.size() - 1))) return of_.at(row);
    const auto r = static_cast<size_t>(row);
    return at_[r] + (at_[r + 1] - at_[r]) * static_cast<float>(row - static_cast<double>(r));
  }

private:
  Across of_;
  std::vector<float> at_;
};

}  // namespace turn
}  // namespace pq::views::visualizer
