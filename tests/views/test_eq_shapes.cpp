// VS.42 (docs/plans/VS.md): the shapes of the EQ tools in the Visualizer, through the real pointer and key dispatch.
//   the strip    the shape's button and its menu, by the EQ's own names; the controls are that kind's
//   EQ Line      a click draws the shape: as steep, wide or strong as the strip says; a picked-up line is turned into another one, one just
//                drawn is let go; there is one High Pass and one Low Pass
//   EQ Brush     the drawn line is the filter's movement: seen while it is drawn, one undo step, nothing before and after it; drawn over again
//                it is another one there, no second filter; its slope, width and strength afterwards; Esc; a press that draws nothing; in 3D
//   the eraser   (VS.41) stands beside every shape: a drag over a drawn filter leaves it, a click takes it whole; the shape's button puts it down
//   the pen      back over the line, under a still hand while the song runs, a loop's seam, a jump
//   "eq shape pictures" leaves eq_shapes_*.png in the working directory for a person to look at
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "../../src/views/src/visualizer/eq_brush_tool.h"
#include "../../src/views/src/visualizer/eq_lines.h"
#include "../../src/views/src/visualizer/eq_path.h"
#include "../../src/views/src/visualizer/print_pane.h"
#include "../../src/views/src/visualizer/turn_view.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "pq/document/commands.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/modules_eq.h"
#include "pq/document/paint_eq.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/fake_transport.h"
#include "pq/views/visualizer.h"
#include "views_test_util.h"
#include "visualizer_fixture.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;
using pq::views::vtest::TestVisualizerPort;

namespace {

constexpr double kBeat = static_cast<double>(kPpq);
constexpr uint32_t kLow = 0, kHigh = 1, kLowShelf = 5, kHighShelf = 6;  // dsp::SvfMode: Low Pass, High Pass

struct Stage {
  FakeTransport transport;
  ViewContext ctx{transport};
  TestVisualizerPort port;
  TestDriver d;
  VisualizerWindow* w = nullptr;
  OverlayLayer* layer = nullptr;
  doc::TrackId a;

  // One track printed for 16 beats, EQ Line or EQ Brush in hand.
  explicit Stage(PlotMode mode) : d(1000, 420) {
    ctx.newProject();
    std::vector<doc::TrackId> old;
    for (const doc::TrackPtr& t : ctx.doc()->tracks) old.push_back(t->id);
    for (const doc::TrackId t : old) REQUIRE(ctx.store().dispatch(doc::RemoveTrack{t}).ok());
    ctx.setVisualizerPort(&port);
    auto& root = d.setRoot<Widget>("root");
    root.setLayout(LayoutKind::Stack);
    Widget& from = root.add<Widget>("app");
    layer = &root.add<OverlayLayer>("overlay");
    d.tree().layoutNow();
    doc::Track t = doc::makeTrack(ctx.store().ids().track(), doc::TrackKind::Audio, "Pad");
    a = t.id;
    REQUIRE(ctx.store().dispatch(doc::AddTrack{std::make_shared<const doc::Track>(std::move(t)), {}}).ok());
    VisualizerSource s;
    s.track = a, s.name = "Pad", s.rgb = 0x8499F0;
    s.paint = std::make_shared<const PaintLog>(PaintLog{PaintState{1, {}}});  // (heard without an EQ: without that there are no marks)
    port.list.push_back(s);
    vtest::print(port.store, 0, 1, "Pad", 0.0, 16.0);
    ViewPrefs p = ctx.viewPrefs();
    p.visualizerX = p.visualizerY = 0.0f, p.visualizerW = 1000.0f, p.visualizerH = 420.0f, p.visualizerStereo = false, p.visualizerFollow = false;
    ctx.setViewPrefs(p);
    toggleVisualizer(from, ctx);
    w = findVisualizer(from);
    REQUIRE(w != nullptr);
    d.tree().layoutNow();
    w->print().setTimeView(0.0, w->print().plotRect().w / (16.0 * kBeat));
    d.click(centre(control(mode == PlotMode::EqLine ? "eq-line" : "eq-brush")->rect()));
    d.advance(0.1);
    REQUIRE(w->tools().mode() == mode);
  }
  ~Stage() { d.tree().setRoot(std::make_unique<Widget>()); }

  static Vec2 centre(const IRect& r) { return {static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)}; }
  Widget* control(const char* name) const {
    Widget* c = w->tools().find(name);
    REQUIRE(c != nullptr);
    return c;
  }
  void pick(const char* shape) {
    d.click(centre(control("shape")->rect()));
    d.tree().layoutNow();
    test::clickMenuItem(d, *layer, shape);
    d.tree().layoutNow();
  }
  void set(void (*f)(PaintSettings&)) {
    PaintSettings s = w->tools().settings();
    f(s);
    w->tools().setSettings(s);
  }
  Vec2 at(double beat, double hz) const {
    const IRect r = w->print().plotRect();
    return {static_cast<float>(r.x + beat / 16.0 * r.w), w->print().yOfRow(dsp::sourceRowOf(static_cast<float>(hz)))};
  }
  // From place to place, `n` steps between two.
  void draw(const std::vector<std::pair<double, double>>& way, bool letGo = true, int n = 12) {
    d.down(at(way[0].first, way[0].second));
    for (size_t i = 1; i < way.size(); ++i)
      for (int k = 1; k <= n; ++k) {
        const double x = static_cast<double>(k) / n;
        d.move(at(way[i - 1].first + (way[i].first - way[i - 1].first) * x, way[i - 1].second * std::pow(way[i].second / way[i - 1].second, x)));
        d.advance(0.016);
      }
    if (letGo) d.up(at(way.back().first, way.back().second));
  }
  std::optional<doc::PaintEq> eq() const { return doc::paintEq(*ctx.doc(), a); }
  std::vector<doc::PaintBand> bands() const { return eq() ? eq()->bands : std::vector<doc::PaintBand>{}; }
  std::vector<doc::PaintedStroke> strokes() const { return eq() ? doc::paintedStrokes(*eq()) : std::vector<doc::PaintedStroke>{}; }
  double cutoff(uint32_t type, double beat) const {
    for (const doc::PaintBand& b : bands())
      if (b.type == type) return b.frequency.at(beat * kBeat);
    FAIL("no such band");
    return 0.0;
  }
  bool open(uint32_t type, double beat) const {
    for (const doc::PaintBand& b : bands())
      if (b.type == type) return doc::bandOpen(type, static_cast<float>(b.frequency.positionAt(beat * kBeat)));
    FAIL("no such band");
    return false;
  }
  size_t steps() { return ctx.store().history().cursor(); }
  // In 3D, its land laid: that takes a GPU and some frames (visualizer_turned.h).
  void turned() {
    REQUIRE(d.enableGpu().ok());
    w->print().turn().setMode(TurnMode::Turned);
    d.advance(1.5);
    for (int i = 0; i < 3; ++i) {
      REQUIRE(d.render().ok());
      d.advance(0.02);
    }
  }
};

bool close(double hz, double to) { return std::fabs(std::log2(hz / to)) < 0.08; }

// A picture for the pen alone: 100 px are a beat.
constexpr double kPx = kBeat / 100.0;
PlotMap plain() {
  PlotMap m;
  m.rect = {0, 0, 1000, 400};
  m.tick0 = 0.0, m.ticksPerPx = kPx;
  m.row0 = 0.0, m.row1 = static_cast<double>(dsp::sourceRowOf(20000.0f));
  return m;
}

}  // namespace

TEST_CASE("VS.42 strip: the shape's menu has the EQ's names, and the controls are that shape's") {
  Stage s(PlotMode::EqLine);
  const auto there = [&](const char* name) { return s.control(name)->visible() && !s.control(name)->rect().empty(); };
  CHECK(s.w->tools().settings().shape == kBell);
  CHECK((there("strength") && there("width") && there("cut")));
  CHECK_FALSE((there("slope") || there("range")));
  for (const uint32_t type : kShapes) CHECK(std::string(doc::kBandTypeItems).find(shapeName(type)) != std::string::npos);
  s.pick("Low Pass");
  CHECK(s.w->tools().settings().shape == kLow);
  CHECK(there("slope"));
  CHECK_FALSE((there("strength") || there("cut") || there("boost") || there("width") || there("range")));
  s.pick("Band Pass");
  CHECK((there("slope") && there("range")));
  CHECK_FALSE((there("strength") || there("width")));
  s.pick("High Shelf");
  CHECK((there("strength") && there("cut")));
  CHECK_FALSE((there("slope") || there("range")));
  // One choice for both tools. Of a brush's Bell there is a size; a line that is drawn has none.
  s.d.click(Stage::centre(s.control("eq-brush")->rect()));
  s.d.tree().layoutNow();
  CHECK(s.w->tools().settings().shape == kHighShelf);
  CHECK((there("strength") && !there("strength-pass") && !there("size") && !there("softness")));
  s.pick("Bell");
  CHECK((there("strength-pass") && there("size") && there("softness")));
  CHECK(s.w->tools().settings().strength == doctest::Approx(1.0));  // (of a pass: as it was)
}

TEST_CASE("VS.42 lines: a click draws the shape that is picked, one undo step each") {
  Stage s(PlotMode::EqLine);
  s.set([](PaintSettings& p) { p.slope = 48.0, p.range = 2.0, p.strength = 6.0; });
  size_t before = s.steps();
  s.pick("High Pass");
  s.d.click(s.at(8, 100));
  s.pick("Band Pass");
  s.d.click(s.at(8, 1000));
  s.pick("High Shelf");
  s.d.click(s.at(8, 8000));
  CHECK(s.steps() == before + 3);
  REQUIRE(s.bands().size() == 3);
  for (const doc::PaintBand& b : s.bands()) {
    CAPTURE(b.type);
    CHECK(b.still());
    const double hz = b.frequency.at(0.0);
    if (b.type == kHigh) CHECK((close(hz, 100.0) && b.stages == 4 && b.q.at(0.0) == doctest::Approx(0.7071).epsilon(0.01)));
    if (b.type == kBandPass) CHECK((close(hz, 1000.0) && b.stages == 8 && widthOfQ(b.q.at(0.0), b.stages) == doctest::Approx(2.0).epsilon(0.02)));
    if (b.type == kHighShelf) CHECK((close(hz, 8000.0) && b.gain.at(0.0) == doctest::Approx(-6.0).epsilon(0.01)));
  }
  // The High Pass there is comes to where it is drawn next.
  s.pick("High Pass");
  before = s.steps();
  s.d.click(s.at(3, 300));
  CHECK(s.steps() == before + 1);
  CHECK(s.bands().size() == 3);
  CHECK(close(s.cutoff(kHigh, 0.0), 300.0));
}

TEST_CASE("VS.42 lines: before the click the picture shows the shape that is picked, and the box at the pointer names it") {
  Stage s(PlotMode::EqLine);
  s.set([](PaintSettings& p) { p.strength = 6.0, p.range = 2.0, p.slope = 24.0; });
  const auto at = [&](const char* shape) {
    s.pick(shape);
    s.d.move(s.at(3, 1100));
    s.d.move(s.at(3, 1000));
    std::string out;
    for (const PointerLine& l : s.w->print().pointerLines())
      if (l.text.find("Click") != std::string::npos) out += l.text;
    return out;
  };
  // Where its lines are, Hz (PlotTool::lines: what 3D draws of it, too).
  const auto lines = [&] {
    std::vector<double> out;
    const PlotMap m = s.w->print().plotMap();
    s.w->lines().lines(m, [&](const PlotTool::Line& l) { out.push_back(static_cast<double>(m.hzAt(l.points[0].y))); });
    std::sort(out.begin(), out.end());
    return out;
  };
  CHECK(at("Low Pass") == "Click: Low Pass on Pad");
  CHECK((lines().size() == 1 && close(lines()[0], 1000.0)));
  CHECK(at("Band Pass") == "Click: Band Pass on Pad");
  CHECK((lines().size() == 2 && close(lines()[0], 500.0) && close(lines()[1], 2000.0)));
  CHECK(at("High Shelf") == "Click: High Shelf \xE2\x88\x92" "6 dB on Pad");
  CHECK((lines().size() == 1 && close(lines()[0], 1000.0)));
  CHECK(at("Bell") == "Click: \xE2\x88\x92" "6 dB on Pad");
  CHECK((lines().size() == 1 && close(lines()[0], 1000.0)));
}

TEST_CASE("VS.42 lines: a line that is picked up is turned into another shape; one just drawn is let go") {
  Stage s(PlotMode::EqLine);
  s.d.click(s.at(8, 500));
  REQUIRE(s.bands().size() == 1);
  const doc::DeviceId line = s.bands()[0].id;
  s.pick("Low Shelf");
  CHECK_FALSE(s.w->lines().selected().valid());
  CHECK(s.bands()[0].type == kBell);
  s.d.click(s.at(3, 500));
  REQUIRE(s.w->lines().selected() == line);
  CHECK(s.w->tools().kind() == kBell);  // (what it is; drawn next is a shelf)
  CHECK(s.w->tools().settings().shape == kLowShelf);
  const size_t before = s.steps();
  const double db = s.bands()[0].gain.at(0.0);
  s.pick("High Shelf");
  CHECK(s.steps() == before + 1);
  CHECK((s.bands()[0].type == kHighShelf && s.bands()[0].gain.at(0.0) == doctest::Approx(db)));
  s.pick("Low Pass");
  CHECK((s.bands()[0].type == kLow && s.bands()[0].stages == 2));
  CHECK(s.w->lines().selected() == line);
  REQUIRE((s.ctx.store().undo() && s.ctx.store().undo()));
  CHECK(s.bands()[0].type == kBell);
}

TEST_CASE("VS.42 lines: there is one Low Pass also when a line is turned into it; a Band Pass is as wide and as steep as the strip says") {
  Stage s(PlotMode::EqLine);
  s.d.click(s.at(8, 500));
  s.pick("Low Pass");
  s.d.click(s.at(8, 9000));
  REQUIRE(s.bands().size() == 2);
  s.d.click(s.at(3, 500));
  REQUIRE(s.w->tools().kind() == kBell);
  const size_t before = s.steps();
  s.pick("High Shelf");
  s.pick("Low Pass");
  CHECK(s.steps() == before + 2);
  REQUIRE(s.bands().size() == 1);
  CHECK((s.bands()[0].type == kLow && close(s.cutoff(kLow, 0.0), 500.0) && s.w->lines().selected() == s.bands()[0].id));
  REQUIRE((s.ctx.store().undo() && s.ctx.store().undo()));
  CHECK(s.bands().size() == 2);
  CHECK(close(s.cutoff(kLow, 0.0), 9000.0));
  s.d.press("Escape");
  s.pick("Band Pass");
  s.set([](PaintSettings& p) { p.range = PaintSettings::kMaxRange, p.slope = PaintSettings::kMaxSlope; });
  s.d.click(s.at(8, 1500));
  const auto band = [&] {
    for (const doc::PaintBand& b : s.bands())
      if (b.type == kBandPass) return b;
    FAIL("no Band Pass");
    return doc::PaintBand{};
  };
  CHECK(band().stages == 64);
  const auto* slope = dynamic_cast<const DragBox*>(s.control("slope"));
  REQUIRE(slope != nullptr);
  CHECK(slope->value() == doctest::Approx(384.0));
  // So steep it is not 8 octaves wide: the EQ's Q ends before. The strip says what it is, and the wheel over it leaves it there.
  const auto* range = dynamic_cast<const DragBox*>(s.control("range"));
  REQUIRE(range != nullptr);
  const auto wide = [&] { return widthOfQ(band().q.at(0.0), band().stages); };
  CHECK(wide() == doctest::Approx(1.44).epsilon(0.01));
  CHECK(range->value() == doctest::Approx(wide()).epsilon(0.01));
  s.d.move(s.at(8, 1500));
  s.d.wheel(s.at(8, 1500), 1.0f);
  CHECK(wide() == doctest::Approx(1.44).epsilon(0.01));
  // Less steep it can be wider.
  s.d.press("Escape");
  s.set([](PaintSettings& p) { p.range = PaintSettings::kMaxRange, p.slope = 12.0; });
  CHECK(range->value() == doctest::Approx(widestPass(2)).epsilon(0.01));
  CHECK(widestPass(2) == doctest::Approx(5.44).epsilon(0.01));
  s.d.click(Stage::centre(s.control("eq-brush")->rect()));
  s.d.tree().layoutNow();
  CHECK(range->value() == doctest::Approx(PaintSettings::kMaxRange));  // (two filters: nothing ends there)
}

TEST_CASE("VS.42 brush: a falling line closes a Low Pass, seen as it is drawn; before and after it nothing is done") {
  Stage s(PlotMode::EqBrush);
  s.pick("Low Pass");
  const doc::Snapshot was = s.ctx.doc();
  const size_t before = s.steps();
  s.draw({{4, 8000}, {8, 500}}, false);
  CHECK(s.ctx.doc() == was);
  REQUIRE(s.w->brush().preview() != nullptr);
  const TickSpan acts = s.w->brush().preview()->acts();
  CHECK(acts.from == doctest::Approx(4.0 * kBeat).epsilon(0.03));
  CHECK(acts.to == doctest::Approx(8.0 * kBeat).epsilon(0.03));
  alignas(32) std::array<float, kRows> power{};
  REQUIRE(s.w->brush().preview()->over(6.0 * kBeat, 6.0 * kBeat + 1.0, power.data()) != 0);
  const auto db = [&](float hz) { return 10.0f * std::log10(std::max(1e-12f, power[static_cast<size_t>(dsp::sourceRowOf(hz))])); };
  CHECK(db(8000.0f) < -20.0f);            // (gone there …
  CHECK(std::fabs(db(200.0f)) < 0.5f);  // … and not there)
  s.d.up(s.at(8, 500));
  CHECK(s.w->brush().preview() == nullptr);
  CHECK(s.steps() == before + 1);
  REQUIRE((s.bands().size() == 1 && s.strokes().size() == 1));
  CHECK(close(s.cutoff(kLow, 4.05), 8000.0));
  CHECK(close(s.cutoff(kLow, 6.0), 2000.0));
  CHECK(close(s.cutoff(kLow, 7.95), 500.0));
  CHECK((s.open(kLow, 3.8) && s.open(kLow, 8.2) && s.open(kLow, 0.0) && s.open(kLow, 15.0)));
  REQUIRE(s.ctx.store().undo());
  CHECK(*s.ctx.doc() == *was);
}

TEST_CASE("VS.42 brush: drawn over again the movement is another one there; no second filter") {
  Stage s(PlotMode::EqBrush);
  s.pick("High Pass");
  s.draw({{2, 100}, {10, 100}});
  const size_t before = s.steps();
  s.draw({{5, 1000}, {7, 1000}});
  CHECK(s.steps() == before + 1);
  CHECK((s.bands().size() == 1 && s.strokes().size() == 1));
  CHECK((close(s.cutoff(kHigh, 3.0), 100.0) && close(s.cutoff(kHigh, 6.0), 1000.0) && close(s.cutoff(kHigh, 9.0), 100.0)));
  // Somewhere else: the same band again.
  s.draw({{13, 400}, {15, 400}});
  CHECK((s.bands().size() == 1 && s.strokes().size() == 2));
}

TEST_CASE("VS.42 brush: a Band Pass is one stroke of two sides, a shelf has the strip's strength") {
  Stage s(PlotMode::EqBrush);
  s.pick("Band Pass");
  s.set([](PaintSettings& p) { p.range = 2.0; });
  s.draw({{2, 500}, {6, 2000}});
  REQUIRE((s.bands().size() == 2 && s.strokes().size() == 1));
  CHECK((close(s.cutoff(kHigh, 4.0), 500.0) && close(s.cutoff(kLow, 4.0), 2000.0)));
  s.pick("Low Shelf");
  s.set([](PaintSettings& p) { p.boost = true, p.strength = 9.0; });
  s.draw({{9, 200}, {12, 400}});
  REQUIRE(s.strokes().size() == 2);
  CHECK(s.strokes()[1].db() == doctest::Approx(9.0).epsilon(0.01));
  // Each strength is there again: a shelf's, a pass's.
  s.pick("Bell");
  CHECK(s.w->tools().settings().strength == doctest::Approx(1.0));
  s.pick("High Shelf");
  CHECK(s.w->tools().settings().strength == doctest::Approx(9.0));
  CHECK(s.w->brush().perPass() == doctest::Approx(1.0));
}

TEST_CASE("VS.42 brush: selected, its slope and width are the strip's; moved; removed") {
  Stage s(PlotMode::EqBrush);
  s.pick("Band Pass");
  s.draw({{2, 1000}, {8, 1000}});
  s.pick("Low Shelf");  // (what is drawn next is something else)
  s.d.click(s.at(5, 1500), mod::kCtrl);  // (neither on a side nor where it was drawn)
  CHECK(s.w->brush().selected() == nullptr);
  s.d.click(s.at(5, 1000), mod::kCtrl);
  REQUIRE(s.w->brush().selected() != nullptr);
  CHECK(s.w->tools().kind() == kBandPass);
  CHECK((s.w->tools().settings().slope == doctest::Approx(24.0) && s.w->tools().settings().range == doctest::Approx(2.0).epsilon(0.02)));
  s.d.wheel(Stage::centre(s.control("slope")->rect()), 2.0f);
  s.d.advance(1.0);
  REQUIRE(s.w->brush().selected() != nullptr);
  for (const doc::PaintBand& b : s.bands()) CHECK(b.stages == 4);
  s.d.drag(s.at(5, 1000), s.at(7, 2000), 6, mod::kCtrl);
  REQUIRE(s.strokes().size() == 1);
  CHECK((close(s.cutoff(kHigh, 7.0), 1000.0) && close(s.cutoff(kLow, 7.0), 4000.0)));
  CHECK((s.open(kHigh, 3.0) && s.open(kLow, 3.0)));
  s.d.press("Delete");
  CHECK(s.strokes().empty());
  CHECK(s.bands().empty());
}

TEST_CASE("VS.42 brush: the wheel is the slope; Esc in the middle, or a press that draws nothing, leaves the document as it was") {
  Stage s(PlotMode::EqBrush);
  s.pick("Low Pass");
  const doc::Snapshot was = s.ctx.doc();
  s.d.move(s.at(5, 1000));
  s.d.wheel(s.at(5, 1000), 1.0f);
  CHECK(s.w->tools().settings().slope == doctest::Approx(36.0));
  s.draw({{4, 8000}, {8, 500}}, false);
  s.d.press("Escape");
  CHECK(s.w->brush().preview() == nullptr);
  s.d.up(s.at(8, 500));
  CHECK(s.ctx.doc() == was);
  s.ctx.setStatus("");
  s.d.click(s.at(5, 1000));
  CHECK(s.ctx.doc() == was);
  CHECK(s.ctx.status().find("Draw Low Pass") == 0);
  s.draw({{4, 8000}, {8, 500}});
  CHECK(s.bands().at(0).stages == 3);
}

TEST_CASE("VS.42 the eraser beside a shape: a drag over a drawn filter leaves it, a click takes it; a shape that is picked is drawn next") {
  Stage s(PlotMode::EqBrush);
  s.w->brush().turnMs = s.w->brush().finishMs = std::numeric_limits<double>::infinity();
  const auto there = [&](const char* name) { return s.control(name)->visible() && !s.control(name)->rect().empty(); };
  const auto landed = [&] {
    for (int i = 0; i < 1000 && s.w->brush().waiting() != 0; ++i) s.d.advance(0.016);
    REQUIRE(s.w->brush().waiting() == 0);
  };
  const auto erase = [&] {
    s.d.click(Stage::centre(s.control("erase")->rect()));
    s.d.tree().layoutNow();
  };
  s.pick("Low Pass");
  CHECK((there("erase") && there("slope")));
  CHECK_FALSE((there("cut") || there("boost")));
  s.draw({{4, 2000}, {10, 2000}});
  REQUIRE(s.strokes().size() == 1);
  erase();
  CHECK((s.w->tools().settings().erase && s.w->tools().settings().shape == kLow));
  CHECK((there("shape") && there("erase") && there("strength-erase") && there("size") && there("softness")));
  CHECK_FALSE((there("slope") || there("cut") || there("boost") || there("strength") || there("strength-pass")));
  const doc::Snapshot drawn = s.ctx.doc();
  s.draw({{3, 2000}, {12, 2000}});
  landed();
  CHECK(s.ctx.doc() == drawn);
  s.d.move(s.at(7, 2000));
  s.d.click(s.at(7, 2000));
  landed();
  CHECK(s.strokes().empty());
  REQUIRE(s.ctx.store().undo());
  s.d.advance(0.1);
  // Alone in its place it is a switch: pressed again, the Low Pass is in hand as before.
  erase();
  CHECK_FALSE(s.w->tools().settings().erase);
  CHECK(there("slope"));
  s.draw({{5, 500}, {8, 500}});
  CHECK((s.strokes().size() == 1 && close(s.cutoff(kLow, 6.0), 500.0)));
  // So is a shape that is picked while the eraser is there, also when a stroke is selected in between.
  erase();
  s.pick("High Shelf");
  CHECK((!s.w->tools().settings().erase && s.w->tools().settings().shape == kHighShelf));
  CHECK((there("cut") && there("boost") && there("erase") && there("strength")));
  erase();
  s.d.click(s.at(9, 2000), mod::kCtrl);
  REQUIRE(s.w->brush().selected() != nullptr);
  s.pick("High Pass");
  CHECK(s.w->brush().selected() == nullptr);
  CHECK_FALSE(s.w->tools().settings().erase);
  s.draw({{5, 100}, {8, 100}});
  CHECK((s.bands().size() == 2 && close(s.cutoff(kHigh, 6.0), 100.0)));
}

TEST_CASE("VS.42 brush: a line is drawn on the land in 3D too") {
  Stage s(PlotMode::EqBrush);
  s.pick("Low Pass");
  s.turned();
  REQUIRE(s.w->tools().mode() == PlotMode::EqBrush);
  const IRect r = s.w->print().plotRect();
  const Vec2 c = Stage::centre(r);
  REQUIRE(s.w->print().turn().spotAt({c.x - 0.15f * static_cast<float>(r.w), c.y}).has_value());  // (on the land)
  const size_t before = s.steps();
  s.d.down({c.x - 0.15f * static_cast<float>(r.w), c.y});
  for (int i = 1; i <= 20; ++i) s.d.move({c.x + (-0.15f + 0.015f * static_cast<float>(i)) * static_cast<float>(r.w), c.y + 0.004f * static_cast<float>(i * r.h)}), s.d.advance(0.016);
  CHECK(s.w->brush().preview() != nullptr);
  s.d.up({c.x + 0.15f * static_cast<float>(r.w), c.y + 0.08f * static_cast<float>(r.h)});
  CHECK(s.steps() == before + 1);
  CHECK(s.strokes().size() == 1);
}

TEST_CASE("VS.42 pen: one value at a time; back over it that part is drawn anew") {
  const PlotMap m = plain();
  PathPen pen;
  const auto y = [&](double hz) { return m.yOfHz(static_cast<float>(hz)); };
  pen.down({500.0f, y(1000.0)}, m);
  CHECK(pen.pieces().empty());
  for (float x = 510.0f; x <= 700.0f; x += 10.0f) CHECK(pen.to({x, y(1000.0)}, m));
  REQUIRE(pen.pieces().size() == 1);
  CHECK((pen.pieces()[0].front().tick == doctest::Approx(500.0 * kPx) && pen.pieces()[0].back().tick == doctest::Approx(700.0 * kPx)));
  CHECK(pen.to({700.0f, y(4000.0)}, m));
  for (float x = 690.0f; x >= 600.0f; x -= 10.0f) CHECK(pen.to({x, y(4000.0)}, m));
  REQUIRE(pen.pieces().size() == 1);
  double last = -1.0;
  for (const doc::EqPath::Point& p : pen.pieces()[0]) {
    CHECK(p.tick > last);
    last = p.tick;
    if (p.tick < 600.0 * kPx - 1.01 * PathPen::kStep) CHECK(close(p.hz, 1000.0));
    if (p.tick > 599.9 * kPx) CHECK(close(p.hz, 4000.0));
  }
  CHECK((pen.pieces()[0].front().tick == doctest::Approx(500.0 * kPx) && last == doctest::Approx(700.0 * kPx)));
}

TEST_CASE("VS.42 pen: under a still hand the line goes on with the song; over a loop's seam it goes on, at a jump it ends") {
  PlotMap m = plain();
  const float y = m.yOfHz(1000.0f);
  PathPen pen;
  pen.down({500.0f, y}, m);
  for (int i = 0; i < 20; ++i) {
    m.tick0 += 5.0 * kPx;
    CHECK(pen.to({500.0f, y}, m));
  }
  REQUIRE(pen.pieces().size() == 1);
  CHECK(pen.pieces()[0].back().tick == doctest::Approx(600.0 * kPx));
  SUBCASE("a jump") {
    m.tick0 = 0.0, ++m.run;
    CHECK_FALSE(pen.to({500.0f, y}, m));
    m.tick0 = 5.0 * kPx;
    CHECK(pen.to({500.0f, y}, m));
    // (That is over what is there already: one piece still, as all of it is at 1 kHz.)
    CHECK(pen.pieces().size() == 1);
    m.tick0 = 2000.0 * kPx, ++m.run;
    CHECK_FALSE(pen.to({500.0f, y}, m));
    m.tick0 = 2010.0 * kPx;
    CHECK(pen.to({500.0f, y}, m));
    CHECK(pen.pieces().size() == 2);
  }
  SUBCASE("a loop from 200 to 620 px: what is shown after its end is its beginning") {
    m.ends = 620.0 * kPx, m.after = -420.0 * kPx;
    CHECK(pen.to({540.0f, y}, m));  // to 640: 20 px of it in the next round
    REQUIRE(pen.pieces().size() == 2);
    CHECK(pen.pieces()[0].back().tick == doctest::Approx(620.0 * kPx));
    CHECK((pen.pieces()[1].front().tick == doctest::Approx(200.0 * kPx) && pen.pieces()[1].back().tick == doctest::Approx(220.0 * kPx)));
  }
}

TEST_CASE("VS.42 eq shape pictures") {
  // (Some frames go by first: a stroke that has landed has its marks with the next one.)
  const auto save = [](Stage& s, const char* name) {
    s.d.advance(0.3);
    Image img;
    for (int i = 0; i < 4; ++i) {
      auto r = s.d.render();
      REQUIRE_MESSAGE(r.ok(), (r.ok() ? "" : r.error().message));
      img = std::move(*r);
    }
    REQUIRE(writePng(std::string("eq_shapes_") + name + ".png", img).ok());
    return img;
  };
  {
    Stage s(PlotMode::EqLine);
    for (const auto& [shape, name] : {std::pair{"Bell", "line_bell"}, std::pair{"Low Pass", "line_low_pass"}, std::pair{"Band Pass", "line_band_pass"}, std::pair{"High Shelf", "line_high_shelf"}}) {
      s.pick(shape);
      s.d.move(s.at(5, 1500));
      (void)save(s, name);
    }
  }
  Stage s(PlotMode::EqBrush);
  s.d.click(Stage::centre(s.control("shape")->rect()));
  (void)save(s, "menu");
  s.d.press("Escape");
  s.pick("Low Pass");
  const Image before = save(s, "before");
  s.draw({{2, 9000}, {5, 3000}, {8, 350}}, false);
  (void)save(s, "low_pass_drawing");
  s.d.up(s.at(8, 350));
  s.pick("High Shelf");
  s.set([](PaintSettings& p) { p.boost = true, p.strength = 12.0; });
  s.draw({{10, 8000}, {14, 1500}});
  s.pick("Band Pass");
  s.d.move(s.at(12, 900));
  const Image drawn = save(s, "drawn");
  // Their marks stay: where the Low Pass takes away, where the shelf boosts; nothing between the two.
  const auto changed = [&](double beat, double hz) {
    const Vec2 p = s.at(beat, hz);
    int most = 0;
    for (int k = 0; k < 3; ++k)
      most = std::max(most, std::abs(before.pixel(static_cast<uint32_t>(p.x), static_cast<uint32_t>(p.y))[k] - drawn.pixel(static_cast<uint32_t>(p.x), static_cast<uint32_t>(p.y))[k]));
    return most;
  };
  CHECK(changed(6.5, 5000.0) > 6);
  CHECK(changed(13.0, 8000.0) > 6);
  CHECK(changed(9.0, 5000.0) == 0);
  s.turned();
  (void)save(s, "turned");
}
