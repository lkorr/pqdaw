// VS.35: a High-pass and a Low-pass that are dragged in from the bottom and the top edge of the flat spectrogram, whatever tool is in
// hand (edge_filter.h; what is made of them: EqLines::pull / pullTo / letGo / slope). All of it by real dispatch.
#include <doctest/doctest.h>

#include <cmath>
#include <cstdlib>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "../../src/views/src/visualizer/edge_filter.h"
#include "../../src/views/src/visualizer/eq_brush_tool.h"
#include "../../src/views/src/visualizer/eq_lines.h"
#include "../../src/views/src/visualizer/highlight_readout.h"
#include "../../src/views/src/visualizer/turn_view.h"
#include "pq/document/edit_modules.h"
#include "pq/document/paint_eq.h"
#include "pq/dsp/svf_design.h"
#include "visualizer_stage.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;
using End = EqLines::End;

namespace {

constexpr uint32_t kLow = static_cast<uint32_t>(dsp::SvfMode::Highpass), kHigh = static_cast<uint32_t>(dsp::SvfMode::Lowpass);

struct Edges : vtest::Stage {
  doc::TrackId pad;
  VisualizerWindow* w = nullptr;
  explicit Edges(float scale = 1.0f) : Stage(static_cast<uint32_t>(1000 * scale), static_cast<uint32_t>(520 * scale), scale) {
    pad = track("Pad", 0x8499F0, doc::TrackKind::Audio);
    port.list.back().paint = std::make_shared<const PaintLog>(PaintLog{{1, {}}});  // (printed without an EQ: what one does is seen at once)
    vtest::print(port.store, 0, 1, "Pad", 0.0, 32.0);
    w = &open({0.0f, 0.0f, 1000.0f, 520.0f});
    bars(*w, 0.0, 8.0);
    d.advance(0.1);
  }
  IRect plot() const { return w->print().plotRect(); }
  float mid() const { return vtest::centre(plot()).x; }
  Vec2 top(float in = 3.0f) const { return {mid(), static_cast<float>(plot().y) + in * scale()}; }
  Vec2 bottom(float in = 3.0f) const { return {mid(), static_cast<float>(plot().bottom()) - in * scale()}; }
  Vec2 at(double hz) const { return {mid(), w->print().plotMap().yOfHz(static_cast<float>(hz))}; }
  float scale() const { return w->print().plotMap().scale; }
  void take(const char* tool) {
    Widget* c = w->tools().find(tool);
    REQUIRE(c != nullptr);
    d.click(vtest::centre(c->rect()));
  }
  std::vector<doc::PaintBand> bands() const {
    const auto e = doc::paintEq(*ctx.doc(), pad);
    return e ? e->bands : std::vector<doc::PaintBand>{};
  }
  // The one of that kind (they lie in the EQ in the order of its own).
  doc::PaintBand the(uint32_t type) const {
    for (const doc::PaintBand& b : bands())
      if (b.type == type) return b;
    FAIL("no such band");
    return {};
  }
  double cutoff(uint32_t type) const { return the(type).frequency.at(0.0); }
  bool highlighted() {
    d.advance(0.3);  // (its card comes with the next frames)
    return !w->readout().card().empty();
  }
  size_t steps() { return ctx.store().history().cursor(); }
  Cursor cursor(Vec2 p) {
    d.move(p);
    Widget* c = d.widgetAt(p);
    return c != nullptr ? c->cursorAt(p) : Cursor::Arrow;
  }
  doc::DeviceId elsewhere(const doc::ops::PaintBandEdit& e) {
    const auto r = doc::ops::paintBands(*ctx.doc(), ctx.store().ids(), pad, std::span(&e, 1), "Elsewhere");
    REQUIRE(r.ok());
    REQUIRE(ctx.store().dispatch(r->command).ok());
    return r->devices.at(1);
  }
  doc::DeviceId filter(uint32_t type, double hz) {
    doc::ops::PaintBandEdit e;
    e.type = type, e.hz = hz;
    return elsewhere(e);
  }
};

}  // namespace

TEST_CASE("VS.35 edges: a low-pass from the top and a high-pass from the bottom, whatever is in hand") {
  for (const char* tool : {"find", "eq-line", "eq-brush"}) {
    CAPTURE(tool);
    Edges s;
    if (std::string(tool) != "find") s.take(tool);
    const PlotMode mode = s.w->tools().mode();
    const size_t before = s.steps();
    const Ticks marker = s.ctx.startMarker();
    CHECK(s.cursor(s.top()) == Cursor::ResizeNS);
    CHECK(s.w->edges().shownAt() == End::High);
    CHECK(s.cursor(s.bottom()) == Cursor::ResizeNS);
    CHECK(s.w->edges().shownAt() == End::Low);
    CHECK(s.steps() == before);

    s.d.down(s.top());
    CHECK(s.bands().empty());
    s.d.move(s.at(9000.0));
    s.d.advance(0.02);
    REQUIRE(s.bands().size() == 1);  // (it is heard and seen while it is dragged)
    CHECK(s.bands()[0].type == kHigh);
    CHECK(s.cutoff(kHigh) == doctest::Approx(9000.0).epsilon(0.01));
    s.d.move(s.at(6000.0));
    s.d.up(s.at(6000.0));
    REQUIRE(s.bands().size() == 1);
    CHECK(s.cutoff(kHigh) == doctest::Approx(6000.0).epsilon(0.01));
    CHECK(s.steps() == before + 1);
    CHECK(s.w->lines().selected() == s.bands()[0].id);

    s.d.drag(s.bottom(), s.at(150.0));
    REQUIRE(s.bands().size() == 2);
    CHECK(s.cutoff(kLow) == doctest::Approx(150.0).epsilon(0.01));
    CHECK(s.steps() == before + 2);

    // The second time it is the same one.
    const doc::DeviceId high = s.the(kHigh).id;
    s.d.drag(s.top(), s.at(3000.0));
    REQUIRE(s.bands().size() == 2);
    CHECK(s.the(kHigh).id == high);
    CHECK(s.cutoff(kHigh) == doctest::Approx(3000.0).epsilon(0.01));
    CHECK(s.steps() == before + 3);

    CHECK(s.w->tools().mode() == mode);
    CHECK_FALSE(s.highlighted());
    CHECK(s.ctx.startMarker() == marker);
    // One step each.
    REQUIRE(s.ctx.store().undo());
    CHECK(s.cutoff(kHigh) == doctest::Approx(6000.0).epsilon(0.01));
    REQUIRE(s.ctx.store().undo());
    CHECK(s.bands().size() == 1);
    REQUIRE(s.ctx.store().undo());
    CHECK(doc::paintEqs(*s.ctx.doc(), s.pad).empty());
  }
}

TEST_CASE("VS.35 edges: a click brings one in, once") {
  Edges s(1.5f);
  const size_t before = s.steps();
  s.d.click(s.top());
  REQUIRE(s.bands().size() == 1);
  CHECK(s.cutoff(kHigh) == doctest::Approx(12000.0).epsilon(0.001));
  CHECK(s.w->lines().selected() == s.the(kHigh).id);
  s.d.click(s.bottom());
  REQUIRE(s.bands().size() == 2);
  CHECK(s.cutoff(kLow) == doctest::Approx(40.0).epsilon(0.001));
  CHECK(s.steps() == before + 2);
  // Again, with a hand that shakes: it is picked up, nothing else.
  s.d.down(s.top());
  s.d.move(s.top(7.5f));
  s.d.move(s.top(2.0f));
  s.d.up(s.top(2.0f));
  CHECK(s.w->lines().selected() == s.the(kHigh).id);
  s.d.click(s.top());
  CHECK(s.bands().size() == 2);
  CHECK(s.cutoff(kHigh) == doctest::Approx(12000.0).epsilon(0.001));
  CHECK(s.steps() == before + 2);
  // Delete takes the one that is picked up away; Esc lets go of it.
  s.d.press("Delete");
  REQUIRE(s.bands().size() == 1);
  CHECK(s.bands()[0].type == kLow);
  s.d.click(s.bottom());
  REQUIRE(s.w->lines().selected().valid());
  s.d.press("Escape");
  CHECK_FALSE(s.w->lines().selected().valid());
  CHECK(findVisualizer(*s.from) != nullptr);
  s.d.press("Delete");
  CHECK(s.bands().size() == 1);
  // So does a press elsewhere.
  s.d.click(s.bottom());
  s.d.click(s.at(1000.0));
  CHECK_FALSE(s.w->lines().selected().valid());
}

TEST_CASE("VS.35 edges: back at the edge it is gone") {
  Edges s;
  const size_t before = s.steps();
  // One that was only just made: there is nothing to undo, not even the EQ.
  s.d.down(s.top());
  s.d.move(s.at(5000.0));
  s.d.advance(0.02);
  REQUIRE(s.bands().size() == 1);
  s.d.move(s.top(1.0f));
  s.d.advance(0.02);
  CHECK(s.bands().empty());
  s.d.up(s.top(1.0f));
  CHECK(doc::paintEqs(*s.ctx.doc(), s.pad).empty());
  CHECK(s.steps() == before);
  // Out, back and out again, beyond the picture too: one step.
  s.d.down(s.top());
  for (const Vec2 p : {s.at(5000.0), Vec2{s.mid(), static_cast<float>(s.plot().y) - 30.0f}, s.at(4000.0), s.top(0.0f), s.at(2000.0)}) {
    s.d.move(p);
    s.d.advance(0.02);
  }
  s.d.up(s.at(2000.0));
  REQUIRE(s.bands().size() == 1);
  CHECK(s.cutoff(kHigh) == doctest::Approx(2000.0).epsilon(0.01));
  CHECK(s.steps() == before + 1);
  // One that was there goes, by its line too; undo brings it back where it was.
  const doc::DeviceId id = s.bands()[0].id;
  s.d.drag(s.at(2000.0), s.top(1.0f));
  CHECK(s.bands().empty());
  CHECK(s.steps() == before + 2);
  REQUIRE(s.ctx.store().undo());
  REQUIRE(s.bands().size() == 1);
  CHECK(s.bands()[0].id == id);
  CHECK(s.cutoff(kHigh) == doctest::Approx(2000.0).epsilon(0.01));
  // Pushed out and brought back in the same drag it is still that one.
  s.d.down(s.top());
  for (const Vec2 p : {s.at(5000.0), s.top(1.0f), s.at(4000.0)}) {
    s.d.move(p);
    s.d.advance(0.02);
  }
  s.d.up(s.at(4000.0));
  REQUIRE(s.bands().size() == 1);
  CHECK(s.bands()[0].id == id);
  CHECK(s.w->lines().selected() == id);
  CHECK(s.cutoff(kHigh) == doctest::Approx(4000.0).epsilon(0.01));
  // Along the edge and never in: nothing.
  const size_t now = s.steps();
  s.d.drag(s.bottom(), {s.mid() + 200.0f, s.bottom().y});
  CHECK(s.bands().size() == 1);
  CHECK(s.steps() == now);
}

TEST_CASE("VS.35 edges: Esc and a lost pointer leave everything as it was") {
  Edges s;
  const doc::DeviceId id = s.filter(kHigh, 5000.0);
  const size_t before = s.steps();
  s.d.down(s.top());
  s.d.move(s.at(1000.0));
  s.d.advance(0.02);
  CHECK(s.cutoff(kHigh) == doctest::Approx(1000.0).epsilon(0.01));
  s.d.press("Escape");
  CHECK(s.cutoff(kHigh) == doctest::Approx(5000.0).epsilon(0.001));
  s.d.move(s.at(500.0));
  s.d.up(s.at(500.0));
  CHECK(s.cutoff(kHigh) == doctest::Approx(5000.0).epsilon(0.001));
  CHECK(s.steps() == before);
  // The same while it is out.
  s.d.down(s.at(5000.0));
  s.d.move(s.at(2000.0));
  s.d.move(s.top(0.0f));
  s.d.advance(0.02);
  CHECK(s.bands().empty());
  s.d.press("Escape");
  s.d.up(s.top(0.0f));
  REQUIRE(s.bands().size() == 1);
  CHECK(s.bands()[0].id == id);
  CHECK(s.steps() == before);
}

TEST_CASE("VS.35 edges: its line is taken with every tool, another band's only with EQ Line; Find begins its loop beside them") {
  for (const char* tool : {"find", "eq-line", "eq-brush"}) {
    CAPTURE(tool);
    Edges s;
    const doc::DeviceId low = s.filter(kLow, 200.0);
    doc::ops::PaintBandEdit bell;
    bell.hz = 1000.0, bell.gainDb = -12.0;
    const doc::DeviceId mid = s.elsewhere(bell);
    if (std::string(tool) != "find") s.take(tool);
    const size_t before = s.steps();
    const Vec2 line = s.at(200.0);
    CHECK(s.cursor({line.x, line.y + 5.0f}) == Cursor::ResizeNS);
    // Taken beside it, it does not jump.
    const PlotMap m = s.w->print().plotMap();
    s.d.drag({line.x, line.y + 5.0f}, {line.x, line.y - 35.0f});
    REQUIRE(s.bands().size() == 2);
    CHECK(s.the(kLow).id == low);
    CHECK(s.cutoff(kLow) == doctest::Approx(static_cast<double>(m.hzAt(line.y - 40.0f))).epsilon(0.01));
    CHECK(s.w->lines().selected() == low);
    CHECK(s.steps() == before + 1);
    CHECK_FALSE(s.highlighted());
    if (std::string(tool) == "find") {
      s.d.drag(s.at(1000.0), {s.mid() + 90.0f, s.at(1000.0).y + 60.0f}, 6, mod::kShift);  // a box from the bell's line
      CHECK(s.highlighted());
      CHECK(s.steps() == before + 1);
      // … and one that begins right beside the edge.
      s.d.press("Escape");
      REQUIRE_FALSE(s.highlighted());
      s.d.drag(s.top(EdgeFilter::kZone + 1.0f), {s.mid() + 90.0f, s.top().y + 90.0f}, 6, mod::kShift);
      CHECK(s.highlighted());
      CHECK(s.steps() == before + 1);
    } else if (std::string(tool) == "eq-line") {
      s.d.drag(s.at(1000.0), s.at(2000.0));
      CHECK(s.w->lines().selected() == mid);
      REQUIRE(s.bands().size() == 2);
      CHECK(s.cutoff(kBell) == doctest::Approx(2000.0).epsilon(0.02));
    }
  }
}

TEST_CASE("VS.35 edges: a filter whose cutoff lies outside the picture is taken at the edge, and named there") {
  Edges s;
  const doc::DeviceId low = s.filter(kLow, 60.0);
  s.w->print().setRows(static_cast<double>(dsp::sourceRowOf(200.0f)), static_cast<double>(dsp::sourceRowOf(4000.0f)));
  s.d.advance(0.1);
  const doc::PaintBand* there = s.w->lines().filterAt(End::Low);
  REQUIRE(there != nullptr);
  CHECK(there->id == low);
  CHECK(EqLines::filterText(*there) == "High-pass  60 Hz  12 dB/oct");
  s.d.click(s.bottom());
  CHECK(s.cutoff(kLow) == doctest::Approx(60.0).epsilon(0.001));  // (picked up, not moved)
  CHECK(s.w->lines().selected() == low);
  s.d.drag(s.bottom(), s.at(400.0));
  REQUIRE(s.bands().size() == 1);
  CHECK(s.cutoff(kLow) == doctest::Approx(400.0).epsilon(0.01));
  // A click where there is none: 12 kHz is not in this picture, it comes in where it is seen.
  s.d.click(s.top());
  REQUIRE(s.bands().size() == 2);
  CHECK(s.cutoff(kHigh) < 4000.0);
  CHECK(s.cutoff(kHigh) > 3000.0);
  // The nearest to the edge if there are two.
  const doc::DeviceId second = s.filter(kLow, 300.0);
  CHECK(s.w->lines().filterAt(End::Low)->id == second);
}

TEST_CASE("VS.35 edges: the wheel over one is its slope") {
  for (const char* tool : {"find", "eq-line"}) {
    CAPTURE(tool);
    Edges s;
    if (std::string(tool) != "find") s.take(tool);
    const doc::DeviceId id = s.filter(kHigh, 3000.0);
    const double q = s.bands()[0].q.at(0.0);
    const size_t before = s.steps();
    const double rows = s.w->print().row0();
    s.d.move(s.at(3000.0));
    for (int i = 0; i < 3; ++i) s.d.wheel(s.at(3000.0), 1.0f);
    CHECK(s.bands()[0].stages == 4);
    CHECK(EqLines::filterText(s.bands()[0]) == "Low-pass  3.00 kHz  48 dB/oct");
    s.d.move({s.mid() + 9.0f, s.at(3000.0).y});
    s.d.wheel(s.at(3000.0), -1.0f);
    CHECK(s.bands()[0].stages == 3);
    for (int i = 0; i < 4; ++i) s.d.wheel(s.at(3000.0), 0.25f);  // (a touchpad's)
    CHECK(s.bands()[0].stages == 4);
    CHECK(s.bands()[0].q.at(0.0) == doctest::Approx(q));
    CHECK(s.steps() == before + 1);
    CHECK(s.w->print().row0() == rows);
    CHECK(s.w->lines().selected() == id);
    REQUIRE(s.ctx.store().undo());
    CHECK(s.bands()[0].stages == 1);
    s.d.wheel(s.at(3000.0), 1.0f);
    CHECK(s.bands()[0].stages == 2);
    for (int i = 0; i < 9; ++i) s.d.wheel(s.at(3000.0), -1.0f);
    CHECK(s.bands()[0].stages == 1);
    // While it is dragged: part of that step.
    const size_t now = s.steps();
    s.d.down(s.at(3000.0));
    s.d.move(s.at(2000.0));
    s.d.wheel(s.at(2000.0), 1.0f);
    s.d.up(s.at(2000.0));
    CHECK(s.bands()[0].stages == 2);
    CHECK(s.cutoff(kHigh) == doctest::Approx(2000.0).epsilon(0.01));
    CHECK(s.steps() == now + 1);
    // The right button.
    s.d.click(s.at(2000.0), mod::kNone, PointerButton::Right);
    CHECK(s.bands().empty());
    CHECK(s.steps() == now + 2);
  }
}

TEST_CASE("VS.35 edges: where nothing can be drawn there is no handle, and it is said why") {
  Edges s;
  s.d.drag(s.top(), s.at(5000.0));  // (from now on it is this EQ that is drawn on)
  const doc::DeviceId eq = doc::paintEqOf(*s.ctx.doc(), s.pad);
  const auto split = doc::ops::setEqMode(*s.ctx.doc(), s.ctx.store().ids(), eq, doc::EqMode::LeftRight);
  REQUIRE(split.ok());
  REQUIRE(s.ctx.store().dispatch(split->command).ok());
  s.d.advance(0.1);
  const size_t before = s.steps();
  s.ctx.setStatus("");
  CHECK(s.cursor(s.top()) != Cursor::ResizeNS);
  CHECK_FALSE(s.w->edges().shownAt().has_value());
  CHECK(s.ctx.status().find("Low-pass: ") == 0);
  CHECK(s.cursor(s.at(5000.0)) != Cursor::ResizeNS);
  s.d.drag(s.top(), {s.mid() + 90.0f, s.top().y + 90.0f}, 6, mod::kShift);
  CHECK(s.highlighted());  // (it is Find's there)
  CHECK(s.steps() == before);
}

TEST_CASE("VS.35 edges: with EQ Line in hand a bell at the edge is taken back from there, and the next line has the strip's width") {
  Edges s;
  s.take("eq-line");
  const double width = s.w->tools().settings().width;
  s.d.drag(s.at(1000.0), s.top(0.5f));
  REQUIRE(s.bands().size() == 1);
  CHECK(s.cutoff(kBell) > 19000.0);
  s.d.drag(s.top(2.0f), s.at(4000.0));
  REQUIRE(s.bands().size() == 1);
  CHECK(s.cutoff(kBell) == doctest::Approx(4000.0).epsilon(0.05));
  s.d.drag(s.bottom(), s.at(100.0));
  REQUIRE(s.bands().size() == 2);
  CHECK(s.cutoff(kLow) == doctest::Approx(100.0).epsilon(0.02));
  s.d.click(s.at(500.0));
  REQUIRE(s.bands().size() == 3);
  REQUIRE(s.w->lines().selectedBand() != nullptr);
  CHECK(s.w->lines().selectedBand()->type == kBell);
  CHECK(widthOfQ(s.w->lines().selectedBand()->q.at(0.0)) == doctest::Approx(width).epsilon(0.02));
  // … and a filter that is taken shows its slope and leaves that alone (VS.42).
  s.d.click(s.at(100.0));
  REQUIRE(s.w->lines().selected() == s.the(kLow).id);
  CHECK(s.w->tools().find("slope")->visible());
  CHECK_FALSE(s.w->tools().find("width")->visible());
  CHECK(s.w->tools().settings().width == doctest::Approx(width).epsilon(0.02));
  s.d.press("Escape");
  CHECK(s.w->tools().settings().width == doctest::Approx(width).epsilon(0.02));
}

TEST_CASE("VS.35 edges: only flat; at rest nothing is drawn again") {
  Edges s;
  (void)s.filter(kHigh, 5000.0);
  s.d.move(s.top());
  s.d.advance(0.5);
  const uint64_t frames = s.d.framesDrawn();
  s.d.advance(1.0);
  CHECK(s.d.framesDrawn() == frames);
  s.w->print().turn().setMode(TurnMode::Turned);
  s.d.advance(1.0);
  const size_t before = s.steps();
  s.d.drag(s.top(), s.at(1000.0));
  CHECK(s.steps() == before);
}

// To look at, on demand (PQ_VISUALIZER_PICTURES=<folder>).
TEST_CASE("VS.35 pictures: the handle, a filter while it is dragged, at rest") {
  const char* dir = std::getenv("PQ_VISUALIZER_PICTURES");
  if (dir == nullptr) return;
  const std::string to(dir);
  Edges s;
  REQUIRE(s.d.enableGpu().ok());
  const auto save = [&](const char* name) { REQUIRE(writePng(to + "/" + name + ".png", s.picture()).ok()); };
  s.d.move(s.top());
  save("edge_hover");
  s.d.down(s.top());
  s.d.move(s.at(3000.0));
  s.d.advance(0.02);
  save("edge_drag");
  s.d.up(s.at(3000.0));
  s.d.drag(s.bottom(), s.at(150.0));
  s.d.move(s.top());
  save("edge_there");
  s.d.click(s.at(1000.0));
  s.d.move(s.at(1000.0));
  save("edge_rest");
}
