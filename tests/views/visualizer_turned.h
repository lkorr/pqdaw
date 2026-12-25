#pragma once

// VS.10 / VS.13: the Visualizer's window with its spectrogram turned, for its tests: Turned (Stage with a GPU, the buttons, tracks that
// can be painted on) and apart (how far two pictures are from each other).

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "../../src/views/src/visualizer/eq_brush_tool.h"
#include "../../src/views/src/visualizer/eq_lines.h"
#include "../../src/views/src/visualizer/print_pane.h"
#include "../../src/views/src/visualizer/turn_view.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "pq/document/commands.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/paint_eq.h"
#include "pq/ui/image.h"
#include "led_to.h"
#include "visualizer_fixture.h"
#include "visualizer_stage.h"

namespace pq::views::vtest {

using visualizer::EqBrushTool;
using visualizer::PaintSettings;
using visualizer::PlotMode;
using visualizer::TurnView;

struct Turned : Stage {
  VisualizerWindow* w = nullptr;
  explicit Turned(uint32_t wide = 1100, uint32_t high = 560) : Stage(wide, high) {}
  // The window over all of the stage, `a` … `b` bars in view.
  void show(double a, double b) {
    w = &open({0, 0, static_cast<float>(d.tree().width()) / d.tree().scale(), static_cast<float>(d.tree().height()) / d.tree().scale()});
    bars(*w, a, b);
    REQUIRE(d.enableGpu().ok());
    settle();
  }
  // Two audio tracks (what is painted on a MIDI track needs an instrument there), 16 bars of them.
  void two() {
    for (const auto& [name, rgb] : {std::pair{"Pad", 0x8499F0u}, std::pair{"Bass", 0x4BB416u}}) {
      (void)track(name, rgb, doc::TrackKind::Audio);
      port.list.back().paint = std::make_shared<const PaintLog>(PaintLog{PaintState{1, {}}});  // (heard without an EQ)
      print(port.store, port.list.back().source, 1, name, 0.0, 64.0);
    }
    ctx.setStartMarker(8 * kBar);
  }
  TurnView& turn() const { return w->turn(); }
  void settle(double seconds = 0.7) {
    d.advance(seconds);
    for (int i = 0; i < 3; ++i) {
      REQUIRE(d.render().ok());
      d.advance(0.02);
    }
  }
  // A tool in hand, and the window drawn as it is with it: its controls have a row of their own.
  void hold(PlotMode m) {
    w->tools().setMode(m);
    settle(0.02);
  }
  // Dragged with the right button by so many degrees (what is still a click comes on top); to a pose.
  void turnBy(double yaw, double pitch, int moves = 8) {
    const double most = std::max(std::fabs(yaw), std::fabs(pitch));
    if (most == 0.0) return;
    const double px = static_cast<double>(d.tree().scale()) * (most / static_cast<double>(TurnView::kTurn) + static_cast<double>(TurnView::kSlop)) / most;
    const Vec2 at = middle();
    d.drag(at, {at.x + static_cast<float>(yaw * px), at.y + static_cast<float>(pitch * px)}, moves, mod::kNone, PointerButton::Right);
  }
  void turnTo(const cam3d::Pose& p) { turnBy(static_cast<double>(p.yaw - turn().pose().yaw), static_cast<double>(p.pitch - turn().pose().pitch)); }
  cam3d::Pose home() const { return turn().home(); }  // where 3D opens
  // A button of the window, one of the tools' strip, of the turned view or of the picture.
  void press(const char* name) {
    const Widget* b = w->find(name);
    if (b == nullptr) b = w->tools().find(name);
    if (b == nullptr) b = turn().find(name);
    if (b == nullptr) b = w->print().find(name);
    REQUIRE(b != nullptr);
    d.click(centre(b->rect()));
  }
  void to(const char* name) {
    press(name);
    settle();
  }
  // One track alone, by its name.
  void alone(const char* name) {
    for (size_t i = 0; i < w->legend().items().size(); ++i)
      if (w->legend().items()[i].name == name) {
        d.click(centre(w->legend().itemRect(i)));
        settle(0.1);
        return;
      }
    FAIL("no " << name);
  }
  size_t steps() { return ctx.store().history().cursor(); }
  doc::TrackId trackOf(const char* name) { return port.byName(name)->track; }
  std::vector<doc::PaintBand> bandsOf(const char* name) {
    const auto e = doc::paintEq(*ctx.doc(), trackOf(name));
    return e ? e->bands : std::vector<doc::PaintBand>{};
  }
  // A bell on a track's paint EQ.
  doc::DeviceId bell(const char* name, double hz, double db, double q = 1.0) { return bellOf(trackOf(name), hz, db, q); }
  doc::DeviceId bellOf(doc::TrackId on, double hz, double db, double q = 1.0) {
    const auto bands = [&] {
      const auto e = doc::paintEq(*ctx.doc(), on);
      return e ? e->bands : std::vector<doc::PaintBand>{};
    };
    std::vector<doc::DeviceId> before;
    for (const doc::PaintBand& b : bands()) before.push_back(b.id);
    doc::ops::PaintBandEdit e;
    e.hz = hz, e.gainDb = db, e.q = q;
    const auto r = doc::ops::paintBands(*ctx.doc(), ctx.store().ids(), on, std::span(&e, 1), "EQ Line");
    REQUIRE(r.ok());
    REQUIRE(ctx.store().dispatch(r->command).ok());
    for (const doc::PaintBand& b : bands())
      if (std::find(before.begin(), before.end(), b.id) == before.end() && b.gain.at(0.0) != 0.0) return b.id;
    return {};
  }
  // That band answers to the sound, with this Gain (VS.11).
  void dynamic(doc::TrackId on, doc::DeviceId band, double db) {
    doc::ops::PaintBandEdit e;
    e.band = band, e.gainDb = db, e.dynamic = true;
    const auto r = doc::ops::paintBands(*ctx.doc(), ctx.store().ids(), on, std::span(&e, 1), "EQ Line");
    REQUIRE(r.ok());
    REQUIRE(ctx.store().dispatch(r->command).ok());
    settle(0.1);
  }
  Vec2 middle() const { return centre(w->print().rect()); }
  // A place of the flat picture.
  Vec2 flatAt(double tick, double hz) const { return {w->print().xOfTick(tick), w->print().yOfRow(static_cast<double>(dsp::sourceRowOf(static_cast<float>(hz))))}; }
  EqBrushTool& brush() const { return w->brush(); }
  void brushOf(double strength, double size, double softness, bool boost = false) {
    PaintSettings p = w->tools().settings();
    p.strength = strength, p.size = size, p.softness = softness, p.boost = boost;
    w->tools().setSettings(p);
  }
  void landed() {  // the strokes that wait are in the document
    for (int i = 0; i < 100000 && brush().waiting() != 0; ++i) d.advance(0.016);
    REQUIRE(brush().waiting() == 0);
  }
  std::vector<doc::PaintedStroke> strokesOf(const char* name) {
    const auto e = doc::paintEq(*ctx.doc(), trackOf(name));
    return e ? doc::paintedStrokes(*e) : std::vector<doc::PaintedStroke>{};
  }
};

// Nothing of the land stands before that place: a pointer there is on it.
inline bool inSight(Turned& s, double tick, double hz) {
  const auto at = s.turn().spotAt(s.turn().onLand(tick, hz));
  return at && std::fabs(at->tick - tick) < 0.05 * static_cast<double>(kBar) && std::fabs(std::log2(at->hz / hz)) < 0.03;
}
// Where a pointer that was pressed there has to go for that place (led_to.h).
inline Vec2 ledTo(Turned& s, Vec2 press, const visualizer::Land::Place& from, double tick, double hz) { return ledTo(s.turn(), press, from, tick, hz); }
inline Vec2 ledTo(Turned& s, Vec2 press, double tick, double hz) {
  const auto from = s.turn().ground().under(press);
  REQUIRE(from.has_value());
  return ledTo(s, press, *from, tick, hz);
}

// Differences of two pictures over a rect: the largest and the mean, 0 … 255.
inline std::pair<int, double> apart(const Image& a, const Image& b, const IRect& r) {
  int most = 0;
  double sum = 0.0;
  for (int32_t y = r.y; y < r.bottom(); ++y)
    for (int32_t x = r.x; x < r.right(); ++x)
      for (uint32_t k = 0; k < 3; ++k) {
        const size_t at = (static_cast<size_t>(y) * a.width + static_cast<size_t>(x)) * 4 + k;
        const int d = std::abs(int{a.rgba[at]} - int{b.rgba[at]});
        most = std::max(most, d), sum += d;
      }
  return {most, sum / (3.0 * r.w * r.h)};
}
// The light line around a highlight as the last frame drew it (HighlightTool::edge: white, fainter where the land hides it).
struct LightLine {
  std::vector<Vec2> points;
  std::vector<std::pair<Vec2, Vec2>> edges;
  explicit LightLine(const DrawList& dl) {
    const auto vertices = dl.vertices();
    const auto light = [&](uint32_t i) { return (vertices[i].col & 0x00FFFFFFu) == 0x00FFFFFFu && (alphaOf(vertices[i].col) == 235 || alphaOf(vertices[i].col) == 94); };
    for (uint32_t i = 0; i < vertices.size(); ++i)
      if (light(i)) points.push_back(vertices[i].pos);
    const auto of = dl.indices();
    for (size_t t = 0; t + 2 < of.size(); t += 3)
      for (size_t k = 0; k < 3; ++k)
        if (const uint32_t p = of[t + k], q = of[t + (k + 1) % 3]; light(p) && light(q)) edges.emplace_back(vertices[p].pos, vertices[q].pos);
  }
  // How far a point of either is from the other one, at most, px.
  static double apart(const LightLine& a, const LightLine& b) { return std::max(a.from(b), b.from(a)); }

private:
  double from(const LightLine& other) const {
    double most = 0.0;
    for (size_t i = 0; i < points.size(); i += 5) {
      const Vec2 p = points[i];
      double least = 1.0e9;
      for (const auto& [a, b] : other.edges) {
        const float dx = b.x - a.x, dy = b.y - a.y, length = dx * dx + dy * dy, t = length > 0.0f ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / length, 0.0f, 1.0f) : 0.0f;
        least = std::min(least, static_cast<double>(std::hypot(p.x - a.x - t * dx, p.y - a.y - t * dy)));
      }
      most = std::max(most, least);
    }
    return most;
  }
};

}  // namespace pq::views::vtest
