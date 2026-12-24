#pragma once

// VS.10: what an EQ's response display is made of (docs/plans/EQ.md "Displays (EQ.4)"), out of response_elements.cpp: the
// frequency axis, rules and labels, the bands' and the total's curves, the nodes, the text about one and its menu, how far a node
// reaches and how it follows the pointer. Two draw it: the display in the EQ's panel (response_elements.cpp) and the front of the
// Visualizer's turned picture (visualizer/turn_view.h), larger, over the sources. Units: the painter's.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "elements_internal.h"
#include "pq/document/edit_modules.h"
#include "pq/document/modules_eq.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/input.h"
#include "pq/ui/lines.h"
#include "pq/ui/overlay.h"
#include "pq/ui/theme.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

// ---- the axis ------------------------------------------------------------------------------------------------------
inline constexpr double kAxisHz = doc::kBandAxisHz, kTopHz = doc::kBandMaxHz;
inline const double kAxisSpan = std::log1p(kTopHz / kAxisHz);
inline double tOfHz(double hz) noexcept { return std::log1p(std::max(hz, 0.0) / kAxisHz) / kAxisSpan; }
inline double hzOfT(double t) noexcept { return kAxisHz * std::expm1(std::clamp(t, 0.0, 1.0) * kAxisSpan); }

inline constexpr std::array<std::string_view, 8> kCodes = {"LP", "HP", "BP", "NO", "PK", "LS", "HS", "AP"};
inline Rgba bandColour(uint32_t i) noexcept { return ui::signal_theme::kBands[i % std::size(ui::signal_theme::kBands)]; }

// A filter type's glyph in `r` (a 14 × 9 design box).
inline void typeGlyph(ui::FacePainter& p, const Rect& r, uint32_t type, float thick, Rgba col) {
  struct G {
    uint32_t n;
    Vec2 pt[6];
  };
  static constexpr G kG[8] = {
      {5, {{0, 3}, {7, 3}, {10, 3.6f}, {12, 6}, {14, 9}}},            // Low Pass
      {5, {{0, 9}, {2, 6}, {4, 3.6f}, {7, 3}, {14, 3}}},              // High Pass
      {6, {{0.5f, 9}, {2.5f, 5.5f}, {4.5f, 3}, {9.5f, 3}, {11.5f, 5.5f}, {13.5f, 9}}},  // BP (VS.42: a flat top; it looked like the bell)
      {6, {{0, 3}, {5, 3}, {6.5f, 8.5f}, {7.5f, 8.5f}, {9, 3}, {14, 3}}},  // NO
      {6, {{0, 6}, {4, 6}, {6, 2}, {8, 2}, {10, 6}, {14, 6}}},        // PK (Bell)
      {4, {{0, 2}, {4, 2}, {10, 6}, {14, 6}}},                        // LS
      {4, {{0, 6}, {4, 6}, {10, 2}, {14, 2}}},                        // HS
      {6, {{0, 4.5f}, {5, 4.5f}, {7, 2}, {9, 7}, {11, 4.5f}, {14, 4.5f}}},  // AP
  };
  const G& g = kG[std::min<uint32_t>(type, 7)];
  Vec2 pts[6];
  for (uint32_t i = 0; i < g.n; ++i) pts[i] = {r.x0 + g.pt[i].x / 14.0f * r.width(), r.y0 + g.pt[i].y / 9.0f * r.height()};
  p.polyline({pts, g.n}, thick, col);
}

inline std::string fmt(const char* f, double v) {
  char b[48];
  std::snprintf(b, sizeof b, f, v);
  return b;
}

// The vertical frequency rules (Hz; major: decades) and the labels, in placement priority.
inline constexpr double kRules[] = {10, 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000};
struct FreqLabel {
  double hz;
  std::string_view text;
};
inline constexpr FreqLabel kLabels[] = {{0, "0"},     {20000, "20k"}, {100, "100"}, {1000, "1k"}, {10000, "10k"}, {20, "20"},
                                 {50, "50"},   {200, "200"},   {500, "500"}, {2000, "2k"}, {5000, "5k"}};

// The frequency rules between y0 and y1; xOf(Hz): where (outside 0 … w: none).
template <class X>
void paintFreqRules(ui::FacePainter& p, const ui::Theme& th, float w, float y0, float y1, X&& xOf) {
  for (const double f : kRules) {
    const float x = xOf(f);
    if (!(x >= 0.0f && x <= w)) continue;
    const bool major = f == 100 || f == 1000 || f == 10000;
    p.line({x, y0}, {x, y1}, major ? 0.9f : 0.6f, major ? ui::mulAlpha(th.device.responseGrid, 2.0f) : th.device.responseGrid);
  }
}

// An area's backdrop, frequency rules and labels (y0 … y1 of the element; `rules`: false for a closed area's bar).
inline void paintPlate(ui::FacePainter& p, const ui::Theme& th, float w, float y0, float y1, bool rules = true) {
  const float h = y1 - y0;
  p.roundedRect({0.0f, y0, w, y1}, 4.0f, th.device.display);
  if (!rules) return;
  // A faint teal rise from the bottom.
  const Vec2 haze[2] = {{0.0f, y0 + h * 0.45f}, {w, y0 + h * 0.45f}};
  p.fillUnder(haze, y1, ui::withAlpha(th.device.response, 0), ui::mulAlpha(th.device.response, 0.07f));
  paintFreqRules(p, th, w, y0, y1, [w](double hz) { return static_cast<float>(tOfHz(hz)) * w; });
}

// Their names along y, `px` high, each only where there is room for it.
template <class X>
void paintFreqLabels(ui::FacePainter& p, const ui::Theme& th, float w, float y, float px, X&& xOf) {
  float placed[std::size(kLabels)][2];
  size_t n = 0;
  for (const FreqLabel& l : kLabels) {
    const float tw = 0.56f * px * static_cast<float>(l.text.size());
    float x = xOf(l.hz), x0 = x - tw * 0.5f, align = 0.5f;
    if (!(x >= -0.5f && x <= w + 0.5f)) continue;
    if (l.hz == 0) x = 3.0f, x0 = 3.0f, align = 0.0f;
    else if (l.hz >= kTopHz) x = w - 3.0f, x0 = w - 3.0f - tw, align = 1.0f;
    const float x1 = x0 + tw;
    bool free = x0 >= 1.0f && x1 <= w - 1.0f;
    for (size_t k = 0; free && k < n; ++k) free = x1 + 5.0f < placed[k][0] || x0 > placed[k][1] + 5.0f;
    if (!free) continue;
    placed[n][0] = x0;
    placed[n][1] = x1;
    ++n;
    p.textAligned({x, y}, l.text, px, th.device.displayText, align);
  }
}
inline void paintFreqLabels(ui::FacePainter& p, const ui::Theme& th, float w, float y, float px) {
  paintFreqLabels(p, th, w, y, px, [w](double hz) { return static_cast<float>(tOfHz(hz)) * w; });
}

// ---- the gain axis -------------------------------------------------------------------------------------------------
// Between the rules of a display of ± `zoom` dB; every second one has a name.
inline double dbStep(double zoom) noexcept { return zoom <= 6.0 ? 2.0 : zoom <= 12.0 ? 3.0 : zoom <= 24.0 ? 6.0 : 12.0; }
template <class Y>
void paintDbRules(ui::FacePainter& p, const ui::Theme& th, float w, double zoom, Y&& yOf) {
  for (double db = -zoom; db <= zoom + 1e-9; db += dbStep(zoom)) {
    const float y = yOf(db);
    const bool zero = std::fabs(db) < 1e-9;
    p.line({0.0f, y}, {w, y}, zero ? 0.9f : 0.6f, zero ? ui::mulAlpha(th.device.responseGrid, 2.6f) : th.device.responseGrid);
  }
}
template <class Y>
void paintDbLabels(ui::FacePainter& p, const ui::Theme& th, float w, double zoom, Y&& yOf) {
  const double step = dbStep(zoom);
  for (double db = -zoom + step; db < zoom - 1e-9; db += step) {
    if (std::fmod(std::fabs(db), 2.0 * step) > 1e-9 && std::fabs(db) > 1e-9) continue;
    p.textAligned({w - 3.0f, yOf(db) - 3.0f}, db > 0 ? fmt("+%.0f", db) : fmt("%.0f", db), 6.0f, th.device.displayText, 1.0f);
  }
}

// ---- the curves ----------------------------------------------------------------------------------------------------
// The span [a, b) of its points where a band does something (its tails would show as lines along 0 dB under the total).
// False: nowhere.
inline bool bandSpan(std::span<const float> db, uint32_t& a, uint32_t& b) noexcept {
  const auto n = static_cast<uint32_t>(db.size());
  a = 0, b = n;
  while (a < n && std::fabs(db[a]) < 0.05f) ++a;
  while (b > a && std::fabs(db[b - 1]) < 0.05f) --b;
  if (b <= a) return false;
  a = a > 0 ? a - 1 : 0;
  b = std::min(n, b + 1);
  return true;
}
// VS.26: a fill from the curve down to 0 dB needs a point more between `from` and `to` (dB): it is two triangles from one point to the
// next, and those cross each other where the curve crosses 0 dB, and shade unevenly where one end is much higher.
inline bool fillNeedsPoint(float from, float to) noexcept {
  return std::fabs(to - from) > 0.15f + 0.3f * std::max(std::fabs(from), std::fabs(to));
}
// Of a curve's points (`at`, device px; `db` there) those that its line and its fill need. The walk goes to the right; a curve that is
// seen from behind, as the Visualizer's front edge just beside Flat, runs to the left.
inline void thinCurve(std::span<const Vec2> at, std::span<const float> db, std::vector<Vec2>& out) {
  ui::PxPolyline line(out);
  const float way = !at.empty() && at.back().x < at.front().x ? -1.0f : 1.0f;
  const auto point = [&](size_t k) { return Vec2{way * at[k].x, at[k].y}; };
  size_t kept = 0;
  float from = 0.0f;
  for (size_t k = 0; k < at.size(); ++k) {
    if (k > 0 && fillNeedsPoint(from, db[k])) line.restart(point(k - 1));
    line.add(point(k));
    if (out.size() != kept) kept = out.size(), from = db[k > 0 ? k - 1 : 0];
  }
  line.finish();
  if (way < 0.0f)
    for (Vec2& p : out) p.x = -p.x;
}
// One band's line through `pts` (of `db`): faint, fading out toward 0 dB. `dev`, `cols`: scratch.
inline void paintBandLine(ui::FacePainter& p, std::span<const Vec2> pts, std::span<const float> db, Rgba c, bool sel, std::vector<Vec2>& dev, std::vector<Rgba>& cols) {
  const ui::FaceTransform& ft = p.transform();
  dev.resize(pts.size());
  cols.resize(pts.size());
  for (size_t k = 0; k < pts.size(); ++k) {
    dev[k] = ft.map(pts[k]);
    cols[k] = ui::mulAlpha(c, (sel ? 0.85f : 0.5f) * std::clamp(std::fabs(db[k]) / 1.5f, 0.0f, 1.0f));
  }
  p.gradientLineDevice(dev, cols, std::max(0.75f, 0.9f * ft.scale));  // (through the painter: its ghost / tint)
}
// How much its fill has at the curve; at 0 dB kBandFill0.
inline constexpr float bandFill(bool sel) noexcept { return sel ? 0.30f : 0.18f; }
inline constexpr float kBandFill0 = 0.03f, kTotalFill = 0.16f, kTotalFill0 = 0.02f;
// The total. (WF.2: series — the 768 points are two per device px at 1×: a column per px instead (a third of the vertices
// of the three ribbons, re-made on every analyser frame), a spline where a wide element spreads them out.)
// `thinned` (VS.26): `pts` are only those a line needs, straight in between: no spline is laid through them.
inline void paintTotalLine(ui::FacePainter& p, std::span<const Vec2> pts, Rgba m, bool thinned = false) {
  const auto line = [&](float wide, Rgba c) { thinned ? p.polyline(pts, wide, c) : p.series(pts, wide, c); };
  line(6.0f, ui::mulAlpha(m, 0.06f));
  line(3.2f, ui::mulAlpha(m, 0.14f));
  line(1.5f, m);
}

// ---- the nodes -----------------------------------------------------------------------------------------------------
inline void paintNodeGlow(ui::FacePainter& p, Vec2 c, Rgba col, bool lit) {
  p.beginGlow();
  p.glow(c, lit ? 12.0f : 9.0f, ui::mulAlpha(col, lit ? 0.45f : 0.3f));
  p.endGlow();
}
// `n`: its number, from 1 on; `off`: a ring in `col`.
inline void paintNode(ui::FacePainter& p, const ui::Theme& th, Vec2 c, Rgba col, size_t n, bool off, bool sel, bool hot) {
  if (sel) p.ring(c, 7.2f, 1.3f, th.device.bandSelected);
  else if (hot) p.ring(c, 7.2f, 1.0f, ui::mulAlpha(th.device.bandSelected, 0.55f));
  p.disc(c, 5.4f, th.device.display);
  if (off) p.ring(c, 4.2f, 1.2f, col);
  else p.disc(c, 4.4f, col);
  p.text(c, std::to_string(n), 4.8f, off ? col : th.device.bandText);
}
// … of a band an EQ brush made: smaller and without a number, since it is not set there but painted. `does` (0 … 1): faint at 0, where
// its strokes do nothing.
inline void paintPaintedNode(ui::FacePainter& p, const ui::Theme& th, Vec2 c, Rgba col, bool off, bool sel, bool hot, float does) {
  if (sel) p.ring(c, 5.2f, 1.2f, th.device.bandSelected);
  else if (hot) p.ring(c, 5.2f, 0.9f, ui::mulAlpha(th.device.bandSelected, 0.55f));
  p.disc(c, 3.2f, ui::mulAlpha(th.device.display, sel || hot ? 1.0f : 0.4f + 0.6f * does));
  if (off) p.ring(c, 2.2f, 0.9f, col);
  else p.disc(c, 2.4f, ui::mulAlpha(col, sel || hot ? 1.0f : 0.25f + 0.4f * does));
}
// How far from its middle a node is taken.
inline float nodeReach(float pxPerUnit) noexcept { return std::max(7.0f, 9.0f / std::max(pxPerUnit, 0.1f)); }
// Where it goes from `start` when the pointer went from `from` to `to` (device px); Shift: a tenth of it.
inline Vec2 draggedTo(Vec2 start, Vec2 from, Vec2 to, ui::Mods mods, float pxPerUnit) noexcept {
  const float k = ((mods & ui::mod::kShift) != 0 ? 0.1f : 1.0f) / std::max(pxPerUnit, 0.01f);
  return {start.x + (to.x - from.x) * k, start.y + (to.y - from.y) * k};
}
// What is said about a band (`q`: its text; empty: it has none).
struct BandText {
  double hz = 0.0, db = 0.0;
  bool hasGain = true, hasType = true, off = false;
  std::string q;
  uint32_t type = 4, stages = 1;  // (stages: 1 where the type has none)
  std::string now = {};           // more to say of one that is on
};
// … of one that answers to the sound (VS.11): what it does now, dB.
inline std::string bandNow(double db) { return "now " + fmt("%+.1f dB", db); }
inline void paintBandText(ui::FacePainter& p, const ui::Theme& th, Vec2 at, const BandText& b, Rgba col) {
  std::string s = fmt(b.hz >= 1000.0 ? "%.2f kHz" : "%.0f Hz", b.hz >= 1000.0 ? b.hz / 1000.0 : b.hz);
  if (b.hasGain) s += "   " + fmt("%+.1f dB", b.db);
  if (!b.q.empty()) s += "   Q " + b.q;
  if (b.stages > 1) s += "   \xC3\x97" + std::to_string(b.stages);
  if (b.off) s += "   off";
  else if (!b.now.empty()) s += "   " + b.now;
  if (b.hasType) {
    typeGlyph(p, {at.x, at.y - 3.0f, at.x + 10.0f, at.y + 3.4f}, b.type, 0.9f, col);
    p.textAligned({at.x + 13.0f, at.y}, kCodes[std::min<size_t>(b.type, kCodes.size() - 1)], 5.8f, col, 0.0f);
  }
  p.textAligned({at.x + (b.hasType ? 26.0f : 0.0f), at.y}, s, 5.8f, ui::lerp(col, th.device.bandSelected, 0.5f), 0.0f);
}

// A band's menu. run(op): what a choice does, op(const doc::Project&, doc::IdSource&) being the edit; `remove`: Delete's.
struct BandMenu {
  doc::DeviceId band;
  bool hasType = true, hasStages = true, off = false, solo = false;
  bool inEq = true;  // Solo and Delete are for the bands of an EQ
  uint32_t type = 4, stages = 1;
  bool hasGain = false, dynamic = false;  // VS.11: one with a gain can answer to the sound
};
template <class Run>
std::vector<ui::MenuItem> bandMenu(const BandMenu& b, Run&& run, std::function<void()> remove) {
  const doc::DeviceId g = b.band;
  std::vector<ui::MenuItem> menu;
  if (b.hasType) {
    std::vector<ui::MenuItem> types;
    const std::vector<std::string> names = splitItems(doc::kBandTypeItems);
    for (uint32_t k = 0; k < names.size(); ++k) {
      ui::MenuItem m = ui::MenuItem::item(names[k], run([g, k](const doc::Project& p, doc::IdSource&) { return doc::ops::setBandType(p, g, k); }));
      m.checked = k == b.type;
      types.push_back(std::move(m));
    }
    menu.push_back(ui::MenuItem::sub("Type", std::move(types)));
  }
  if (b.hasStages) {
    std::vector<ui::MenuItem> stages;
    for (const uint32_t s : {1u, 2u, 3u, 4u, 6u, 8u, 12u, 16u, 24u, 32u, 48u, 64u}) {
      if (b.dynamic && s > 1) break;
      ui::MenuItem m = ui::MenuItem::item(std::to_string(s) + (s == 1 ? " stage" : " stages"),
                                          run([g, s](const doc::Project& p, doc::IdSource&) { return doc::ops::setBandStages(p, g, s); }));
      m.checked = s == b.stages;
      stages.push_back(std::move(m));
    }
    if (b.dynamic) {  // (VS.11: a dynamic band has one)
      ui::MenuItem more = ui::MenuItem::item("More: only a static band");
      more.enabled = false;
      stages.push_back(std::move(more));
    }
    menu.push_back(ui::MenuItem::sub("Stages", std::move(stages)));
    if (b.dynamic) menu.back().info = std::string(doc::kBandOneStage);
  }
  const bool off = b.off, solo = b.solo, on = b.dynamic;
  if (b.hasGain) {
    ui::MenuItem dyn = ui::MenuItem::item("Dynamic", run([g, on](const doc::Project& p, doc::IdSource& ids) { return doc::ops::setBandDynamic(p, ids, g, !on); }));
    dyn.checked = on;
    menu.push_back(std::move(dyn));
  }
  ui::MenuItem bypass = ui::MenuItem::item("Bypass", run([g, off](const doc::Project& p, doc::IdSource&) { return doc::ops::setBandBypass(p, g, !off); }));
  bypass.checked = off;
  menu.push_back(std::move(bypass));
  if (b.inEq) {
    ui::MenuItem so = ui::MenuItem::item("Solo", run([g, solo](const doc::Project& p, doc::IdSource&) { return doc::ops::setBandSolo(p, g, !solo); }));
    so.checked = solo;
    menu.push_back(std::move(so));
    menu.push_back(ui::MenuItem::sep());
    menu.push_back(ui::MenuItem::item("Delete", std::move(remove), "Del"));
  }
  return menu;
}

}  // namespace pq::views::panel
