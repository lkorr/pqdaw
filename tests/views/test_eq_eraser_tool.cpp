// VS.41 (eq_brush_tool.h "Erase"): the eraser in the Visualizer's spectrogram, through the real pointer and key dispatch, in Flat and in 3D.
//   rubbed      what was painted is less in the picture and in the marks at every move, and not in the document before the release: one undo step
//               for all of its bands; static and dynamic strokes at once; Esc: nothing
//   strength    a share with every pass, in the strip and in the box at the pointer
//   beside it   an octave away nothing changes; lines and filters stay as they are, however often it goes over them, also when it is put down on
//               one
//   clicked     the line, or the stroke, that is lit under it goes as a whole, and the box there says so; what has only come to lie there since
//               does not
//   waiting     a stroke that waits is finished before it is erased, and an erasure before the next stroke
//   the strip   Cut | Boost | Erase; the brush's own strength is there again after it; no line tool erases; after a stroke was selected the next
//               drag erases again
//   costs       (perf) a move with 32 bands under it
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

#include "../../src/views/src/visualizer/eq_brush_gain.h"
#include "../../src/views/src/visualizer/eq_brush_tool.h"
#include "../../src/views/src/visualizer/tool_strip.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "pq/core/aligned_buffer.h"
#include "pq/document/commands.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/eq_eraser.h"
#include "pq/document/paint_eq.h"
#include "pq/dsp/svf_design.h"
#include "visualizer_turned.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;
using namespace pq::views::vtest;

namespace {

constexpr double kBarTicks = static_cast<double>(kBar);

struct Rubbed : Turned {
  Rubbed() {
    two();
    show(4, 12);
    ctx.setStartMarker(12 * kBar);
    alone("Pad");
    hold(PlotMode::EqBrush);
    brush().turnMs = brush().finishMs = std::numeric_limits<double>::infinity();  // (found at the release, however slow this machine is)
  }
  Vec2 at(double bar, double hz) const { return flatAt(bar * kBarTicks, hz); }
  // The strip's: a share of what is there with each pass, the brush's radius.
  void eraser(double rub = 1.0, double size = 34.0) {
    PaintSettings p = w->tools().settings();
    p.erase = true, p.rub = rub, p.size = size, p.softness = 0.6;
    w->tools().setSettings(p);
  }
  void stroke(double from, double to, double hz, double db, bool dynamic = false, double size = 34.0) {
    PaintSettings p = w->tools().settings();
    p.erase = false, p.dynamic = dynamic, p.strength = std::fabs(db), p.boost = db > 0.0, p.size = size, p.softness = 0.6;
    w->tools().setSettings(p);
    d.drag(at(from, hz), at(to, hz), 12);
    landed();
  }
  // What the picture would show of the EQ of "Pad" there, dB, with what is not in the document yet.
  double shown(double bar, double hz) {
    const auto e = doc::paintEq(*ctx.doc(), trackOf("Pad"));
    double out = 0.0;
    if (e)
      for (const doc::PaintBand& b : e->bands)
        if (!b.dynamic) out += doc::bellDb(b.frequency.at(bar * kBarTicks), b.q.at(bar * kBarTicks), b.gain.at(bar * kBarTicks), hz);
    if (const auto preview = brush().preview()) {
      AlignedBuffer<float> rows(kRows);
      (void)preview->over(bar * kBarTicks - 1.0, bar * kBarTicks + 1.0, rows.data());
      out += 10.0 * std::log10(static_cast<double>(rows[static_cast<size_t>(dsp::sourceRowOf(static_cast<float>(hz)))]));
    }
    return out;
  }
  size_t strokes() { return strokesOf("Pad").size(); }
  std::string box() const {
    std::string out;
    for (const PointerLine& l : w->print().pointerLines()) out += l.text + "|";
    return out;
  }
  // The button alone: the pointer has not moved.
  void pressHere(Vec2 p) {
    d.down(p);
    d.up(p);
    landed();
  }
};

}  // namespace

TEST_CASE("VS.41 eraser tool: rubbed over a stroke it goes from the picture at every move, and from the document at the release, in one step") {
  Rubbed s;
  for (const bool dynamic : {false, true}) {
    CAPTURE(dynamic);
    s.stroke(6.0, 10.0, 600.0, -9.0, dynamic);
    REQUIRE(s.strokes() == 1);
    const doc::Snapshot painted = s.ctx.doc();
    const size_t steps = s.steps();
    s.eraser();
    s.d.move(s.at(5.8, 600.0));
    s.d.down(s.at(5.8, 600.0));
    for (double bar = 6.0; bar <= 8.01; bar += 0.25) {
      s.d.move(s.at(bar, 600.0));
      if (dynamic) continue;  // (what it does is not in the picture before it is played)
      CHECK(std::fabs(s.shown(bar, 600.0)) < 0.3);
      CHECK(s.shown(9.5, 600.0) == doctest::Approx(-9.0).epsilon(0.1));
    }
    CHECK(s.ctx.doc() == painted);
    // Esc: as if it had not begun.
    s.d.press({key::kEscape, mod::kNone});
    s.d.up(s.at(8.0, 600.0));
    CHECK(s.ctx.doc() == painted);
    CHECK(s.brush().preview() == nullptr);

    s.d.drag(s.at(5.8, 600.0), s.at(8.0, 600.0), 12);
    s.landed();
    CHECK(s.steps() == steps + 1);
    REQUIRE(s.strokes() == 1);
    CHECK(static_cast<double>(s.strokesOf("Pad")[0].from) > 7.8 * kBarTicks);
    CHECK(s.brush().preview() == nullptr);
    s.d.drag(s.at(7.8, 600.0), s.at(10.2, 600.0), 12);
    s.landed();
    CHECK(s.steps() == steps + 2);
    CHECK(s.strokes() == 0);
    CHECK(s.bandsOf("Pad").empty());
    REQUIRE(s.ctx.undoEdit());
    REQUIRE(s.ctx.undoEdit());
    CHECK(*s.ctx.doc() == *painted);
    REQUIRE(s.ctx.undoEdit());
  }
  // Where nothing was painted nothing is done.
  const size_t steps = s.steps();
  s.d.drag(s.at(6.0, 600.0), s.at(8.0, 600.0), 6);
  s.landed();
  CHECK(s.steps() == steps);
  CHECK(s.ctx.status().find("EQ Eraser") != std::string::npos);
}

TEST_CASE("VS.41 eraser tool: at half its strength half is left after a pass; the box says how much; cuts, boosts and dynamic strokes at once") {
  Rubbed s;
  s.stroke(6.0, 10.0, 600.0, -8.0);
  s.stroke(6.5, 9.5, 640.0, 6.0, true);
  REQUIRE(s.strokes() == 2);
  s.eraser(0.5, 60.0);
  s.d.move(s.at(5.8, 600.0));
  s.d.down(s.at(5.8, 600.0));
  for (int i = 1; i <= 16; ++i) s.d.move(s.at(5.8 + 0.2 * i, 600.0));
  std::string says;
  for (const PointerLine& l : s.w->print().pointerLines()) says += l.text + "|";
  CAPTURE(says);
  CHECK(says.find("dB left") != std::string::npos);
  CHECK(says.find("up to +") != std::string::npos);
  CHECK(s.shown(7.5, 600.0) == doctest::Approx(-4.0).epsilon(0.1));
  s.d.up(s.at(9.0, 600.0));
  s.landed();
  double cut = 0.0, boost = 0.0;
  for (const doc::PaintBand& b : s.bandsOf("Pad")) (b.dynamic ? boost : cut) += b.gain.at(7.5 * kBarTicks);
  CHECK(cut == doctest::Approx(-4.0).epsilon(0.08));
  CHECK(boost == doctest::Approx(3.0).epsilon(0.08));
  // To and fro until nothing is left there.
  s.eraser(0.5, 60.0);
  s.d.down(s.at(5.8, 600.0));
  for (int pass = 0; pass < 8; ++pass)
    for (int i = 1; i <= 8; ++i) s.d.move(s.at(pass % 2 == 0 ? 5.8 + 0.55 * i : 10.2 - 0.55 * i, 600.0));
  s.d.up(s.at(5.8, 600.0));
  s.landed();
  CHECK(s.strokes() == 0);
}

TEST_CASE("VS.41 eraser tool: an octave away, on a line, on a filter: what is not under it, and what is not painted, stays") {
  Rubbed s;
  s.stroke(6.0, 10.0, 400.0, -9.0, false, 18.0);
  s.stroke(6.2, 10.2, 1600.0, -9.0, false, 18.0);
  const doc::DeviceId line = s.bell("Pad", 1200.0, -3.0, 2.0);
  doc::ops::PaintBandEdit cut;
  cut.type = static_cast<uint32_t>(dsp::SvfMode::Lowpass), cut.hz = 5000.0;
  const auto made = doc::ops::paintBands(*s.ctx.doc(), s.ctx.store().ids(), s.trackOf("Pad"), std::span(&cut, 1), "Low-pass");
  REQUIRE(made.ok());
  REQUIRE(s.ctx.store().dispatch(made->command).ok());
  const doc::DeviceId filter = made->devices.back();
  s.settle(0.1);
  const auto band = [&](doc::DeviceId id) {
    for (const doc::PaintBand& b : s.bandsOf("Pad"))
      if (b.id == id) return std::optional(b);
    return std::optional<doc::PaintBand>();
  };
  const auto was = band(line), end = band(filter);
  REQUIRE(was);
  REQUIRE(end);
  const double low = s.shown(8.0, 400.0);
  s.eraser(1.0, 18.0);
  s.d.drag(s.at(5.8, 1600.0), s.at(10.6, 1600.0), 16);
  // Up and down through both of them, put down right on each.
  s.d.drag(s.at(11.0, 1200.0), s.at(11.4, 5000.0), 8);
  s.d.drag(s.at(11.4, 5000.0), s.at(11.0, 1000.0), 8);
  s.landed();
  CHECK(s.strokes() == 1);
  CHECK(band(line) == was);
  CHECK(band(filter) == end);
  CHECK(s.shown(8.0, 400.0) == doctest::Approx(low).epsilon(0.03));
  // Clicked, each goes as a whole, one step each.
  size_t steps = s.steps();
  s.d.click(s.at(11.0, 1200.0));
  CHECK(s.steps() == ++steps);
  CHECK_FALSE(band(line));
  s.d.click(s.at(11.2, 5000.0));
  CHECK(s.steps() == ++steps);
  CHECK_FALSE(band(filter));
  CHECK(s.strokes() == 1);
  s.d.click(s.at(7.0, 400.0));
  CHECK(s.steps() == ++steps);
  CHECK(s.strokes() == 0);
}

TEST_CASE("VS.41 eraser tool: a click takes only what is lit under it, not what has come to lie there under a pointer that stood still") {
  Rubbed s;
  s.stroke(5.0, 7.0, 600.0, -9.0, false, 18.0);
  s.stroke(9.0, 11.0, 600.0, -9.0, false, 18.0);
  const doc::DeviceId line = s.bell("Pad", 3000.0, -3.0, 2.0);
  s.settle(0.1);
  REQUIRE(s.strokes() == 2);
  const doc::Snapshot painted = s.ctx.doc();
  const auto lined = [&] { return std::ranges::any_of(s.bandsOf("Pad"), [&](const doc::PaintBand& b) { return b.id == line; }); };
  const auto lit = [&] {
    size_t n = 0;
    s.brush().held([&](const PlotTool::Held&) { ++n; });
    return n;
  };
  const auto back = [&] {
    while (*s.ctx.doc() != *painted) REQUIRE(s.ctx.undoEdit());
    s.d.advance(0.02);
  };
  s.eraser(1.0, 12.0);
  const Vec2 p = s.at(6.0, 600.0);
  s.d.move(p);
  CHECK(lit() == 1);
  CHECK(s.box().find("Click: removes this stroke") != std::string::npos);
  s.d.move(s.at(8.0, 3000.0));
  CHECK(lit() == 0);
  CHECK(s.box().find("Click: removes this line") != std::string::npos);
  s.d.move(s.at(8.0, 150.0));
  CHECK(s.box().find("Click") == std::string::npos);

  // A page is turned: the second stroke is where the first one was. A click there is a dab: a hole in it.
  s.d.move(p);
  PrintPane& print = s.w->print();
  const double origin = print.originTick();
  print.setTimeView(origin + 4.0 * kBarTicks, print.pxPerTick());
  s.pressHere(p);
  CHECK(s.shown(9.4, 600.0) < -6.0);
  CHECK(s.shown(10.6, 600.0) < -6.0);
  CHECK(std::fabs(s.shown(10.0, 600.0)) < 1.0);
  CHECK(s.shown(6.0, 600.0) < -6.0);
  back();
  print.setTimeView(origin, print.pxPerTick());

  // The picture is taken along with the middle button: the light goes out, though the same stroke is still there.
  s.d.move(p);
  REQUIRE(lit() == 1);
  const Vec2 to{p.x - 60.0f, p.y};
  s.d.down(p, PointerButton::Middle);
  for (int i = 1; i <= 4; ++i) s.d.move({p.x - 15.0f * static_cast<float>(i), p.y});
  s.d.up(to, PointerButton::Middle);
  CHECK(lit() == 0);
  CHECK(s.box().find("Click") == std::string::npos);
  s.pressHere(to);
  CHECK(s.shown(5.4, 600.0) < -6.0);
  CHECK(s.shown(6.6, 600.0) < -6.0);
  back();
  // It moves: lit again, and it goes.
  s.d.move({to.x + 1.0f, to.y});
  REQUIRE(lit() == 1);
  const size_t steps = s.steps();
  s.pressHere({to.x + 1.0f, to.y});
  CHECK(s.steps() == steps + 1);
  CHECK(s.strokes() == 1);
  CHECK(std::fabs(s.shown(5.4, 600.0)) < 0.1);
  CHECK(lit() == 0);
  CHECK(lined());

  // The line, scrolled away from under it and there again.
  s.d.move(s.at(8.0, 3000.0));
  REQUIRE(s.box().find("Click: removes this line") != std::string::npos);
  const Vec2 q = s.at(8.0, 3000.0);
  s.d.down(q, PointerButton::Middle);
  s.d.move({q.x + 20.0f, q.y});
  s.d.up({q.x + 20.0f, q.y}, PointerButton::Middle);
  s.pressHere({q.x + 20.0f, q.y});
  CHECK(lined());
}

TEST_CASE("VS.41 eraser tool: what waits is in the document before it is erased, and what was erased before the next stroke") {
  Rubbed s;
  s.brush().turnMs = 0.0;
  PaintSettings p = s.w->tools().settings();
  p.strength = 9.0, p.size = 34.0, p.softness = 0.6;
  s.w->tools().setSettings(p);
  const size_t steps = s.steps();
  s.d.drag(s.at(6.0, 600.0), s.at(10.0, 600.0), 12);
  REQUIRE(s.brush().waiting() == 1);
  s.eraser(1.0, 40.0);
  s.d.down(s.at(5.8, 600.0));
  CHECK(s.brush().waiting() == 0);
  CHECK(s.steps() == steps + 1);
  for (int i = 1; i <= 10; ++i) s.d.move(s.at(5.8 + 0.45 * i, 600.0));
  s.d.up(s.at(10.3, 600.0));
  REQUIRE(s.brush().waiting() == 1);
  CHECK(s.strokes() == 1);                         // (not there yet, but the picture says so)
  CHECK(std::fabs(s.shown(8.0, 600.0)) < 0.3);
  p.erase = false;
  s.w->tools().setSettings(p);
  s.d.down(s.at(6.0, 2000.0));
  CHECK(s.brush().waiting() == 0);
  CHECK(s.steps() == steps + 2);
  CHECK(s.strokes() == 0);
  s.d.up(s.at(6.0, 2000.0));
  s.landed();
  CHECK(s.strokes() == 1);
}

TEST_CASE("VS.41 eraser tool: the strip has Erase beside Cut and Boost, for the brush alone; its strength is a share, the brush's is there again after it") {
  Rubbed s;
  s.stroke(6.0, 10.0, 600.0, -9.0);
  ToolStrip& strip = s.w->tools();
  const auto control = [&](const char* name) { return strip.find(name); };
  const double pass = strip.settings().strength;
  s.press("erase");
  CHECK(strip.settings().erase);
  CHECK(control("strength-erase")->visible());
  CHECK_FALSE(control("strength-pass")->visible());
  if (control("static")->visible()) CHECK_FALSE(control("static")->enabled());
  s.press("cut");
  CHECK_FALSE(strip.settings().erase);
  CHECK(strip.settings().strength == pass);
  CHECK(control("strength-pass")->visible());
  // A stroke that is selected is let go, and is not another one for it.
  s.d.click(s.at(8.0, 600.0), mod::kCtrl);
  REQUIRE(s.brush().selected() != nullptr);
  const size_t steps = s.steps();
  s.press("erase");
  CHECK(s.brush().selected() == nullptr);
  CHECK(s.steps() == steps);
  // Selected while the eraser is in hand: the strip is that stroke's, and the eraser is there again after it.
  s.d.click(s.at(8.0, 600.0), mod::kCtrl);
  REQUIRE(s.brush().selected() != nullptr);
  CHECK_FALSE(strip.settings().erase);
  s.d.press({key::kEscape, mod::kNone});
  CHECK(s.brush().selected() == nullptr);
  CHECK(strip.settings().erase);
  CHECK(strip.settings().strength == pass);
  // Straight from the selection: the next drag takes away, it does not paint.
  s.d.click(s.at(8.0, 600.0), mod::kCtrl);
  REQUIRE(s.brush().selected() != nullptr);
  s.d.drag(s.at(5.8, 600.0), s.at(10.2, 600.0), 12);
  s.landed();
  CHECK(strip.settings().erase);
  CHECK(s.steps() == steps + 1);
  CHECK(s.strokes() == 0);
  s.press("eq-line");
  CHECK_FALSE(control("erase")->visible());
}

TEST_CASE("VS.41 eraser tool: in 3D as in Flat") {
  Rubbed s;
  s.stroke(5.0, 11.0, 600.0, -9.0);
  const doc::Snapshot painted = s.ctx.doc();
  const size_t steps = s.steps();
  s.to("turned");
  s.eraser(1.0, 40.0);
  double from = 0.0;
  for (double bar = 9.0; bar > 5.5 && from == 0.0; bar -= 0.1)
    if (inSight(s, bar * kBarTicks, 600.0)) from = bar;
  REQUIRE(from > 0.0);
  const Vec2 at = s.turn().onLand(from * kBarTicks, 600.0);
  s.d.move(at);
  s.d.down(at);
  for (int i = 1; i <= 8; ++i) s.d.move(ledTo(s, at, (from + 0.15 * i) * kBarTicks, 600.0));
  CHECK(std::fabs(s.shown(from + 0.6, 600.0)) < 0.5);
  CHECK(s.ctx.doc() == painted);
  s.d.up(ledTo(s, at, (from + 1.2) * kBarTicks, 600.0));
  s.landed();
  CHECK(s.steps() == steps + 1);
  CHECK(std::fabs(s.shown(from + 0.6, 600.0)) < 0.5);
  CHECK(s.shown(10.8, 600.0) < -5.0);
  REQUIRE(s.ctx.undoEdit());
  CHECK(*s.ctx.doc() == *painted);
}

TEST_CASE("VS.41 eraser tool perf" * doctest::test_suite("perf")) {
  Rubbed s;
  for (int i = 0; i < 32; ++i) s.stroke(5.0 + 0.05 * i, 9.0 + 0.05 * i, 45.0 * std::exp2(i * 0.26), i % 3 == 0 ? 4.0 : -4.0, false, 8.0);
  s.eraser(1.0, 120.0);
  using Clock = std::chrono::steady_clock;
  const auto ms = [](Clock::time_point a) { return std::chrono::duration<double, std::milli>(Clock::now() - a).count(); };
  double move = 0.0, frame = 0.0;
  s.d.down(s.at(5.0, 800.0));
  constexpr int kMoves = 40;
  for (int i = 1; i <= kMoves; ++i) {
    auto t = Clock::now();
    s.d.move(s.at(5.0 + 0.1 * i, 800.0));
    move += ms(t);
    t = Clock::now();
    REQUIRE(s.d.render().ok());
    frame += ms(t);
  }
  const auto t = Clock::now();
  s.d.up(s.at(9.0, 800.0));
  s.landed();
  MESSAGE("eraser over " << s.bandsOf("Pad").size() << " bands: a move " << move / kMoves << " ms, its frame " << frame / kMoves << " ms, found and in the document " << ms(t) << " ms");
}
