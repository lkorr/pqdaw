// VS.37 (PlotTool::middles, the Marks menu's Lines): what the EQ tools draw over the Visualizer's picture themselves, as pixels, by real
// dispatch, flat and turned.
//   off           with the marks off not a pixel of the picture is a tool's, with the switch on too; the one line or stroke that is
//                 pointed at, selected or dragged is there, and it alone
//   the switch    with every look: a line along each, and nothing else; without it none. A filter's with Find in hand, too
//   Ctrl          over a pointer that lies still shows what it would take, and gives the brush back
//   the menu      one click, the marks come with it, remembered with the window. (Ctrl+Z: test_view_undo.cpp)
// "What is seen without the tool" is the same window with nothing in the pane's hand: its strip, its rows and the land stay as they are.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "../../src/views/src/visualizer/edge_filter.h"
#include "pq/document/paint_eq.h"
#include "pq/dsp/svf_design.h"
#include "pq/ui/overlay.h"
#include "visualizer_turned.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;
using pq::views::vtest::apart;
using pq::views::vtest::centre;
using pq::views::vtest::inSight;
using pq::views::vtest::kBar;
using pq::views::vtest::Turned;

namespace {

constexpr double kB = static_cast<double>(kBar);
constexpr double kLine[2] = {150.0, 1200.0};           // two EQ lines …
constexpr double kFrom[2] = {6.0, 9.5}, kHigh = 5000.0;  // … and two strokes, 0.8 bars each: a cut and a boost of both

struct Painted : Turned {
  doc::DeviceId lines[2];
  Painted() {
    two();
    show(4, 12);
    ctx.setStartMarker(12 * kBar);
    alone("Pad");
    turn().setPlaneOn(false);  // (it has its own picture of the EQ)
    hold(PlotMode::EqBrush);
    for (const size_t i : {size_t{0}, size_t{1}}) {
      brushOf(12.0, 22.0, 0.5, i == 1);
      d.drag(flatAt(kFrom[i] * kB, kHigh), flatAt((kFrom[i] + 0.8) * kB, kHigh), 8);
    }
    landed();
    REQUIRE(strokesOf("Pad").size() == 2);
    // (Not 12 dB: the contours have a line of their own around the top of one, and what lies on that is hardly another colour.)
    lines[0] = bell("Pad", kLine[0], -10.0, 3.0), lines[1] = bell("Pad", kLine[1], 9.0, 3.0);
    hold(PlotMode::Find);
  }
  bool flat() const { return turn().mode() == TurnMode::Flat; }
  IRect pane() const { return w->print().rect(); }
  Image still() {
    d.leave();
    settle(flat() ? 0.05 : 0.15);
    return picture();
  }
  // The same without anything that a tool draws.
  Image bare() {
    PlotTool* const tool = w->print().tool();
    const IRect was = pane();
    w->print().setTool(nullptr), w->print().setEdges(nullptr);
    Image out = still();
    w->print().setTool(tool), w->print().setEdges(&w->edges());
    CHECK(pane() == was);
    return out;
  }
  // Places on the line across the song at `hz`: turned where it was seen the last time it was drawn (EQ Line in hand).
  std::vector<Vec2> across(double hz) const {
    std::vector<Vec2> out;
    if (flat()) {
      const IRect r = w->print().plotRect();
      for (int32_t x = r.x + 20; x < r.right() - 20; x += 24) out.push_back({static_cast<float>(x), flatAt(0.0, hz).y});
      return out;
    }
    const float F = turn().across().at(static_cast<double>(dsp::sourceRowOf(static_cast<float>(hz))));
    for (size_t i = 0; i < turn().grips().size(); i += 4)
      if (const TurnView::Grip& g = turn().grips()[i]; g.on && std::fabs(g.at.F - F) < 0.01f) out.push_back(g.px);
    return out;
  }
  // … along a stroke.
  std::vector<Vec2> along(size_t stroke) const {
    std::vector<Vec2> out;
    for (double at = 0.1; at < 0.75; at += 0.05) {
      const double tick = (kFrom[stroke] + at) * kB;
      out.push_back(flat() ? flatAt(tick, kHigh) : turn().onLand(tick, kHigh));
    }
    return out;
  }
  std::vector<Vec2> placesOf(PlotMode tool, size_t i) const { return tool == PlotMode::EqLine ? across(kLine[i]) : along(i); }
  // Where the pointer takes hold of it.
  Vec2 handle(PlotMode tool, size_t i) {
    if (tool == PlotMode::EqLine) {
      const std::vector<Vec2> all = across(kLine[i]);
      REQUIRE(all.size() > 6);
      return all[all.size() / 2];
    }
    for (double at = 0.4; at < 0.7; at += 0.02)
      for (const double hz : {kHigh, 1.04 * kHigh, kHigh / 1.04})
        if (const double tick = (kFrom[i] + at) * kB; flat() || inSight(*this, tick, hz)) return flat() ? flatAt(tick, hz) : turn().onLand(tick, hz);
    FAIL("the stroke is not in sight");
    return {};
  }
  // How many of the places are other ones, 0 … 1. A stroke's line lies over the highest of what is near it (TurnView::layOver).
  double changed(const Image& a, const Image& b, std::span<const Vec2> at, int least = 12) const {
    REQUIRE_FALSE(at.empty());
    const int32_t above = flat() ? 3 : 30;
    int n = 0;
    for (const Vec2 p : at) n += apart(a, b, {static_cast<int32_t>(p.x) - 2, static_cast<int32_t>(p.y) - above, 5, above + 4}).first > least ? 1 : 0;
    return static_cast<double>(n) / static_cast<double>(at.size());
  }
  // The largest difference in the pane outside of `theirs`.
  int elsewhere(const Image& a, const Image& b, std::span<const IRect> theirs) const {
    const IRect r = pane();
    int most = 0;
    for (int32_t y = r.y; y < r.bottom(); ++y)
      for (int32_t x = r.x; x < r.right(); ++x) {
        if (std::any_of(theirs.begin(), theirs.end(), [&](const IRect& l) { return x >= l.x && x < l.right() && y >= l.y && y < l.bottom(); })) continue;
        const uint8_t *p = a.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y)), *q = b.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
        for (int k = 0; k < 3; ++k) most = std::max(most, std::abs(int{p[k]} - int{q[k]}));
      }
    return most;
  }
  // Where their lines may be in the flat picture.
  std::vector<IRect> rects(PlotMode tool) const {
    const IRect r = w->print().plotRect();
    std::vector<IRect> out;
    for (const size_t i : {size_t{0}, size_t{1}}) {
      const std::vector<Vec2> p = placesOf(tool, i);
      const auto y = static_cast<int32_t>(p.front().y);
      if (tool == PlotMode::EqLine) out.push_back({r.x, y - 4, r.w, 9});
      else {  // (as wide as its two ends, which the brush's own width is beyond)
        const auto x0 = static_cast<int32_t>(flatAt(kFrom[i] * kB, kHigh).x) - 26, x1 = static_cast<int32_t>(flatAt((kFrom[i] + 0.8) * kB, kHigh).x) + 26;
        out.push_back({x0, y - 6, x1 - x0, 13});
      }
    }
    return out;
  }
  Menu& menu() {
    press("marks-look");
    auto* m = dynamic_cast<Menu*>(layer->top());
    REQUIRE(m != nullptr);
    return *m;
  }
  void pick(const std::string& label) {
    Menu& m = menu();
    for (int32_t i = 0; i < static_cast<int32_t>(m.items().size()); ++i)
      if (m.items()[static_cast<size_t>(i)].label == label) {
        d.click(centre(m.itemRect(i)));
        return settle(0.1);
      }
    FAIL("no " << label);
  }
  std::string ticked() {
    std::string out;
    for (const MenuItem& i : menu().items())
      if (i.checked) out += (out.empty() ? "" : ", ") + i.label;
    d.press({key::kEscape, mod::kNone});
    settle(0.1);
    return out;
  }
};

constexpr const char* kViews[2] = {"flat", "turned"};

}  // namespace

TEST_CASE("VS.37 marks off: whatever is in hand, not a pixel of the picture is a tool's, with the Lines switch on too") {
  for (const bool wished : {false, true}) {
    CAPTURE(wished);
    Painted s;
    if (wished) s.w->setMarkLines(true);
    s.w->setMarks(MarkLook::Off);
    for (const char* view : kViews) {
      CAPTURE(std::string(view));
      s.to(view);
      for (const PlotMode tool : {PlotMode::EqLine, PlotMode::EqBrush, PlotMode::Find}) {
        CAPTURE(static_cast<int>(tool));
        s.hold(tool);
        const Image bare = s.bare();
        CHECK(apart(bare, s.still(), s.pane()).first == 0);
        if (tool != PlotMode::EqBrush) continue;
        s.brush().setSelecting(true);  // (choosing among them: they are found by the pointer)
        CHECK(apart(bare, s.still(), s.pane()).first == 0);
        s.brush().setSelecting(false);
      }
    }
  }
}

TEST_CASE("VS.37 Lines: with every look a line along each and nothing else, without the switch none") {
  Painted s;
  for (const char* view : kViews) {
    CAPTURE(std::string(view));
    s.to(view);
    for (const MarkLook look : {MarkLook::Cloud, MarkLook::Outline, MarkLook::Contours}) {
      CAPTURE(static_cast<int>(look));
      s.w->setMarks(look);
      for (const PlotMode tool : {PlotMode::EqLine, PlotMode::EqBrush}) {
        CAPTURE(static_cast<int>(tool));
        s.hold(tool);
        const Image bare = s.bare();
        CHECK(apart(bare, s.still(), s.pane()).first == 0);
        s.w->setMarkLines(true);
        const Image with = s.still();
        for (const size_t i : {size_t{0}, size_t{1}}) {
          CAPTURE(i);
          const double drawn = s.changed(bare, with, s.placesOf(tool, i));
          MESSAGE(std::string(view) << ", look " << static_cast<int>(look) << ", tool " << static_cast<int>(tool) << ", the " << std::string(i == 0 ? "first" : "second") << ": drawn " << drawn);
          CHECK(drawn >= (s.flat() ? 0.9 : 0.6));  // (turned, a ridge may stand before some of it)
        }
        if (s.flat()) CHECK(s.elsewhere(bare, with, s.rects(tool)) == 0);
        s.w->setMarkLines(false);
        CHECK(apart(bare, s.still(), s.pane()).first == 0);
      }
    }
  }
}

TEST_CASE("VS.37 marks off: the one that is pointed at, selected or dragged is there, and it alone") {
  for (const PlotMode tool : {PlotMode::EqLine, PlotMode::EqBrush})
    for (const char* view : kViews) {
      CAPTURE(static_cast<int>(tool));
      CAPTURE(std::string(view));
      Painted s;
      s.w->setMarks(MarkLook::Off);
      s.hold(tool);
      s.to(view);
      const Mods with = tool == PlotMode::EqBrush ? mod::kCtrl : mod::kNone;  // (the brush chooses)
      const Image rest = s.still();
      const std::vector<Vec2> own = s.placesOf(tool, 1), other = s.placesOf(tool, 0);
      const Vec2 p = s.handle(tool, 1);
      const size_t steps = s.steps();
      const double most = s.flat() ? 0.9 : 0.6;
      const auto there = [&](const char* how) {
        CAPTURE(std::string(how));
        const Image now = s.picture();
        CHECK(s.changed(rest, now, own) >= most);
        CHECK(s.changed(rest, now, other) == 0.0);
      };
      s.d.move(p, with);
      s.settle(0.1);
      there("pointed at");
      CHECK(apart(rest, s.still(), s.pane()).first == 0);  // (left: gone)
      s.d.click(p, with);
      (void)s.still();
      there("selected");
      s.d.press({key::kEscape, mod::kNone});
      CHECK(apart(rest, s.still(), s.pane()).first == 0);
      REQUIRE(s.w->tools().mode() == tool);

      // Dragged: where it goes. (What the EQ does goes with it: only what is as strong as a line counts beside it.)
      s.d.move(p, with), s.d.down(p, PointerButton::Left, with);
      const Vec2 q{p.x, p.y - 30.0f};
      s.d.move(q, with);
      s.settle(0.1);
      const Image now = s.picture();
      if (tool == PlotMode::EqLine) {
        double hz = 0.0;
        for (const doc::PaintBand& b : s.bandsOf("Pad"))
          if (b.id == s.lines[1]) hz = b.frequency.at(0.0);
        REQUIRE(std::fabs(std::log2(hz / kLine[1])) > 0.05);
        CHECK(s.changed(rest, now, s.across(hz)) >= most);
      } else if (s.flat()) {
        std::vector<Vec2> to = own;
        for (Vec2& v : to) v.y -= 30.0f;
        CHECK(s.changed(rest, now, to) >= most);
      } else {
        size_t n = 0, parts = 0;  // (one for each of its bands)
        s.brush().lines(s.turn().landMap(), [&](const PlotTool::Line&) { ++n; });
        for (const doc::PaintedStroke& o : s.strokesOf("Pad"))
          if (static_cast<double>(o.from) > 8.0 * kB) parts = o.parts.size();
        CHECK(n > 0);
        CHECK(n == parts);
      }
      CHECK(s.changed(rest, now, other, 40) == 0.0);
      s.d.press({key::kEscape, mod::kNone});
      s.d.up(q, PointerButton::Left, with);
      CHECK(s.steps() == steps);
    }
}

TEST_CASE("VS.37 Ctrl over a pointer that lies still shows the stroke it would take at once, and gives the brush back") {
  for (const char* view : kViews) {
    CAPTURE(std::string(view));
    Painted s;
    s.w->setMarks(MarkLook::Off);
    s.hold(PlotMode::EqBrush);
    s.brushOf(12.0, 6.0, 0.5);  // (small: turned, the stroke is not much longer than the ring it was painted with)
    s.to(view);
    (void)s.still();
    s.d.tree().setFocus(&s.w->print());
    s.d.move(s.handle(PlotMode::EqBrush, 1));
    s.settle(0.1);
    const Image brush = s.picture();
    s.d.keyDown(key::kLCtrl, mod::kCtrl);
    s.settle(0.1);
    const Image choosing = s.picture();
    std::vector<Vec2> beside;  // (beyond the ring)
    const Vec2 p = s.handle(PlotMode::EqBrush, 1);
    for (const Vec2 v : s.along(1))
      if (std::hypot(v.x - p.x, v.y - p.y) > 12.0f) beside.push_back(v);
    REQUIRE(beside.size() >= 4);
    CHECK(s.changed(brush, choosing, beside) >= (s.flat() ? 0.9 : 0.5));
    CHECK(s.changed(brush, choosing, s.along(0)) == 0.0);
    s.d.keyUp(key::kLCtrl, mod::kNone);
    s.settle(0.1);
    CHECK(apart(brush, s.picture(), s.pane()).first == 0);
  }
}

TEST_CASE("VS.37 a filter's line, with Find in hand: with the marks off only while it is pointed at or selected, with Lines always") {
  Painted s;
  constexpr double kCut = 10000.0;
  {
    doc::ops::PaintBandEdit e;
    e.type = static_cast<uint32_t>(dsp::SvfMode::Lowpass), e.hz = kCut;
    const auto r = doc::ops::paintBands(*s.ctx.doc(), s.ctx.store().ids(), s.trackOf("Pad"), std::span(&e, 1), "Elsewhere");
    REQUIRE(r.ok());
    REQUIRE(s.ctx.store().dispatch(r->command).ok());
  }
  s.w->setMarks(MarkLook::Off);
  s.hold(PlotMode::Find);
  const std::vector<Vec2> own = s.across(kCut);
  const Image off = s.bare();
  CHECK(apart(off, s.still(), s.pane()).first == 0);
  s.d.move(own[own.size() / 2]);
  s.settle(0.1);
  CHECK(s.changed(off, s.picture(), own) >= 0.9);
  CHECK(apart(off, s.still(), s.pane()).first == 0);

  // Lines: its line and no more. Off again: none.
  s.w->setMarkLines(true);
  const Image bare = s.bare(), with = s.still();
  CHECK(s.changed(bare, with, own) >= 0.9);
  const IRect r = s.w->print().plotRect();
  const IRect line[1] = {{r.x, static_cast<int32_t>(own.front().y) - 4, r.w, 9}};
  CHECK(s.elsewhere(bare, with, line) == 0);
  s.w->setMarks(MarkLook::Off);
  CHECK(apart(off, s.still(), s.pane()).first == 0);

  // Selected it stays, until a press elsewhere lets go of it.
  s.d.click(own[own.size() / 2]);
  CHECK(s.changed(off, s.still(), own) >= 0.9);
  s.d.click(s.flatAt(8.0 * kB, 500.0));
  CHECK(apart(s.bare(), s.still(), s.pane()).first == 0);
}

TEST_CASE("VS.37 menu: Lines is one click, brings the marks with it, goes and comes with them, and is remembered") {
  Painted s;
  const auto lines = [&] { return s.w->edges().middles; };  // (what every tool has: PrintPane::setMarks)
  const auto look = [&] { return s.w->print().picture().marks().look; };
  const auto kept = [&] { return s.ctx.viewPrefs().visualizerMarkLines; };
  CHECK(s.ticked() == "Cloud");
  CHECK_FALSE(lines());
  s.pick("Lines");
  CHECK(lines());
  CHECK(kept());
  CHECK(look() == MarkLook::Cloud);
  CHECK(s.ticked() == "Cloud, Lines");
  s.pick("Contours");  // (another look has them too)
  CHECK(lines());
  CHECK(s.ticked() == "Contours, Lines");
  s.hold(PlotMode::EqBrush);  // (one that is taken in hand later knows)
  REQUIRE(s.w->print().tool() != nullptr);
  CHECK(s.w->print().tool()->middles);
  s.press("marks");
  CHECK_FALSE(lines());
  CHECK_FALSE(s.w->print().tool()->middles);
  CHECK(kept());
  CHECK(s.ticked() == "Off");
  s.press("marks");
  CHECK(lines());
  CHECK(s.ticked() == "Contours, Lines");

  // The next window has it, one that is opened with the marks off as soon as they are on again.
  for (const bool on : {true, false}) {
    CAPTURE(on);
    if (!on) s.press("marks");
    toggleVisualizer(*s.from, s.ctx);
    s.d.advance(0.1);
    s.w = &s.open();
    s.d.advance(0.1);
    CHECK(lines() == on);
    if (!on) s.press("marks");
    CHECK(lines());
    CHECK(look() == MarkLook::Contours);
  }

  // Asked for while the marks are off: both. Taken back: the marks stay.
  s.pick("Off");
  s.pick("Lines");
  CHECK(lines());
  CHECK(look() == MarkLook::Contours);
  s.pick("Lines");
  CHECK_FALSE(lines());
  CHECK_FALSE(kept());
  CHECK(s.ticked() == "Contours");
}
