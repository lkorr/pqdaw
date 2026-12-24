// VS.5 (docs/plans/VS.md "EQ: brush mode"): the EQ brush in the Visualizer's spectrogram, through the real pointer and key dispatch.
//   painting     one undo step at the release, nothing in the document before; the size and place on the screen are the
//                stroke's ticks and octaves; Esc: no edit; the picture shows it before it is in the document
//   the brush    wheel: size; Alt + drag: size and softness; Cut | Boost and the strength from the strip
//   strokes      Ctrl + click selects, drag moves (Shift: one axis), the strip's strength changes it, Delete and right click
//                remove it; one undo step each, undone exactly
//   waiting      a stroke whose bands take several frames to find keeps its tint and its picture until its lanes are there; the
//                next one can be painted; undo, from the keys or a menu, takes it back and nothing else; saving, freezing, a
//                press elsewhere, any other command and the window closed find it done; another project, another track, a gesture
//                that is going on in the meantime
//   whose EQ     the user's own on the track, its bands untouched; the master's while everything is shown; with all bands taken a
//                press says so and paints nothing, with one free a stroke makes do with it; one new EQ for all that wait for one
//   late         behind a Track Delay (VS.15): written on the sound that is under the brush; drawn, predicted, found and moved where that
//                is heard; it stays on its sound when the delay is changed
//   heard        a stroke never switches off its own automation (VS.24: a band's knob and its lane in one step); where a hand has
//                switched off strokes the next stroke, or a change of one, lets all of them on again, and nothing of the user's
//   the gain     what the preview says is the mask, and while a stroke is moved what the document will be
//   "eq brush perf" (perf) prints what a pointer move, the preview, the turns of a fit and the drawing cost; "eq brush pictures" leaves
//   eq_brush_*.png in the working directory for a person to look at
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <utility>
#include <string>
#include <string_view>
#include <vector>

#include "../support/blocks.h"
#include "../../src/views/src/visualizer/eq_brush_gain.h"
#include "../../src/views/src/visualizer/eq_brush_tool.h"
#include "../../src/views/src/visualizer/eq_shape.h"
#include "../../src/views/src/visualizer/print_pane.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "pq/core/aligned_buffer.h"
#include "pq/document/commands.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_modules.h"
#include "pq/document/paint_eq.h"
#include "pq/document/serialize.h"
#include "pq/ui/actions.h"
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

struct Stage {
  FakeTransport transport;
  ViewContext ctx{transport};
  TestVisualizerPort port;
  Keymap keys;
  TestDriver d;
  Widget* from = nullptr;
  VisualizerWindow* w = nullptr;
  OverlayLayer* layer = nullptr;
  doc::TrackId a, b;

  // Two tracks printed for 16 beats, the first shown alone, the brush in hand.
  Stage() : d(1000, 420) {
    ctx.newProject();
    REQUIRE(keys.bind("global", "Ctrl+Z", "edit.undo").ok());
    REQUIRE(keys.bind("global", "Ctrl+S", "file.save").ok());
    d.tree().setKeymap(&ctx.actions(), &keys);
    std::vector<doc::TrackId> old;
    for (const doc::TrackPtr& t : ctx.doc()->tracks) old.push_back(t->id);
    for (const doc::TrackId t : old) REQUIRE(ctx.store().dispatch(doc::RemoveTrack{t}).ok());
    ctx.setVisualizerPort(&port);
    auto& root = d.setRoot<Widget>("root");
    root.setLayout(LayoutKind::Stack);
    from = &root.add<Widget>("app");
    layer = &root.add<OverlayLayer>("overlay");
    d.tree().layoutNow();
    a = track("Pad", 0x8499F0), b = track("Bass", 0x4BB416);
    ViewPrefs p = ctx.viewPrefs();
    p.visualizerX = p.visualizerY = 0.0f, p.visualizerW = 1000.0f, p.visualizerH = 420.0f;
    p.visualizerStereo = false;
    p.visualizerFollow = false;  // the names pick for themselves; with the arrangement: test_visualizer_follow.cpp
    ctx.setViewPrefs(p);
    toggleVisualizer(*from, ctx);
    w = findVisualizer(*from);
    REQUIRE(w != nullptr);
    d.tree().layoutNow();
    w->print().setTimeView(0.0, w->print().plotRect().w / (16.0 * kBeat));
    d.click(centre(w->legend().itemRect(0)));
    w->tools().setMode(PlotMode::EqBrush);
    d.advance(0.1);
    REQUIRE(w->print().tool() == &brush());
    brush().turnMs = std::numeric_limits<double>::infinity();  // (found at the release, however slow this machine is)
  }
  ~Stage() { d.tree().setRoot(std::make_unique<Widget>()); }

  doc::TrackId track(const std::string& name, uint32_t rgb) {
    doc::Track t = doc::makeTrack(ctx.store().ids().track(), doc::TrackKind::Audio, name);
    t.colour = doc::Colour{rgb};
    const doc::TrackId id = t.id;
    REQUIRE(ctx.store().dispatch(doc::AddTrack{std::make_shared<const doc::Track>(std::move(t)), {}}).ok());
    VisualizerSource s;
    s.source = static_cast<uint32_t>(port.list.size());
    s.track = id;
    s.name = name;
    s.rgb = rgb;
    port.list.push_back(s);
    vtest::print(port.store, s.source, 1, name, 0.0, 16.0);
    return id;
  }
  static Vec2 centre(const IRect& r) { return {static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)}; }
  EqBrushTool& brush() const { return w->brush(); }
  Vec2 at(double beat, double hz) const {
    const IRect r = w->print().plotRect();
    return {static_cast<float>(r.x + beat / 16.0 * r.w), w->print().yOfRow(dsp::sourceRowOf(static_cast<float>(hz)))};
  }
  std::vector<doc::PaintedStroke> strokes() const {
    const auto e = doc::paintEq(*ctx.doc(), a);
    return e ? doc::paintedStrokes(*e) : std::vector<doc::PaintedStroke>{};
  }
  size_t steps() { return ctx.store().history().cursor(); }
  void settings(double strength, double size, double softness, bool boost = false) {
    PaintSettings s = w->tools().settings();
    s.strength = strength, s.size = size, s.softness = softness, s.boost = boost;
    w->tools().setSettings(s);
  }
  // To and fro over the picture: some work for the fit.
  void scribble(double beat, double beats, int ways = 12, bool letGo = true) {
    d.down(at(beat, 200));
    for (int i = 1; i <= ways; ++i) d.move(at(beat + beats * ((i * 5) % 7) / 7.0, 80.0 * std::exp2(((i * 3) % 8) * 0.8)));
    if (letGo) d.up(at(beat + 0.5 * beats, 500));
  }
  int frames(size_t left) {  // until there are only so many waiting
    int n = 0;
    for (; brush().waiting() > left && n < 100000; ++n) d.advance(0.016);
    return n;
  }
  bool invoke(std::string_view action) { return ctx.actions().invoke(ctx.actions().find(action)); }  // a menu's item, a mapped button
  double octPerPx() const {
    return std::log2(1000.0) / std::fabs(at(0, 20000).y - at(0, 20).y);
  }
};

}  // namespace

TEST_CASE("VS.5 brush tool: a dab is a stroke of the brush's size, one undo step, nothing before the release") {
  Stage s;
  CHECK(s.w->tools().settings().strength == doctest::Approx(3.098).epsilon(0.001));  // 30 %
  s.settings(6.0, 40.0, 1.0);
  const doc::Snapshot before = s.ctx.doc();
  const size_t steps = s.steps();
  CHECK(s.brush().preview() == nullptr);
  s.d.move(s.at(8, 300));
  s.d.down(s.at(8, 300));
  CHECK(s.brush().painting());
  CHECK(s.brush().preview() != nullptr);
  CHECK(s.ctx.doc() == before);
  s.d.up(s.at(8, 300));
  CHECK(s.brush().preview() == nullptr);
  CHECK(s.steps() == steps + 1);
  REQUIRE(s.strokes().size() == 1);
  const doc::PaintedStroke k = s.strokes()[0];
  const double perPx = 16.0 * kBeat / s.w->print().plotRect().w;
  CHECK(k.from == doctest::Approx(8.0 * kBeat - 40.0 * perPx).epsilon(0.002));
  CHECK(k.to == doctest::Approx(8.0 * kBeat + 40.0 * perPx).epsilon(0.002));
  REQUIRE(k.parts.size() == 1);
  CHECK(k.db() == doctest::Approx(-6.0).epsilon(0.01));
  CHECK(k.parts[0].hz == doctest::Approx(300.0).epsilon(0.02));
  CHECK(doc::bellHalfWidth(k.parts[0].q) == doctest::Approx(0.5 * 40.0 * s.octPerPx()).epsilon(0.03));
  REQUIRE(s.ctx.store().undo());
  CHECK(*s.ctx.doc() == *before);
  s.d.advance(0.05);
  CHECK(s.brush().strokes().empty());
  // The other track: not touched by any of it.
  CHECK_FALSE(doc::paintEqOf(*s.ctx.doc(), s.b).valid());
}

TEST_CASE("VS.5 brush tool: dragging paints the way; Esc in the middle leaves the document as it was") {
  Stage s;
  s.settings(4.0, 24.0, 1.0);
  const doc::Snapshot before = s.ctx.doc();
  const size_t steps = s.steps();
  s.d.down(s.at(4, 400));
  for (int i = 1; i <= 10; ++i) s.d.move(s.at(4 + 0.5 * i, 400));
  s.d.advance(0.05);
  CHECK(s.brush().painting());
  s.d.press({key::kEscape, mod::kNone});
  CHECK_FALSE(s.brush().painting());
  CHECK(s.brush().preview() == nullptr);
  s.d.move(s.at(12, 400));
  s.d.up(s.at(12, 400));
  CHECK(s.ctx.doc() == before);
  CHECK(s.steps() == steps);
  CHECK(findVisualizer(*s.from) == s.w);  // (Esc was the stroke's, the window stays)

  s.d.drag(s.at(4, 400), s.at(9, 1600), 20);
  CHECK(s.steps() == steps + 1);
  REQUIRE(s.strokes().size() == 1);
  const doc::PaintEq eq = *doc::paintEq(*s.ctx.doc(), s.a);
  REQUIRE(eq.bands.size() == 1);
  CHECK(eq.bands[0].frequency.at(5.25 * kBeat) == doctest::Approx(566.0).epsilon(0.08));
  CHECK(eq.bands[0].frequency.at(7.75 * kBeat) == doctest::Approx(1131.0).epsilon(0.08));
  // A second one elsewhere in time: into the same band. Boost this time.
  s.settings(4.0, 24.0, 1.0, true);
  s.d.click(s.at(13, 3000));
  CHECK(s.strokes().size() == 2);
  CHECK(doc::paintEq(*s.ctx.doc(), s.a)->bands.size() == 1);
  CHECK(s.strokes()[1].db() == doctest::Approx(4.0).epsilon(0.01));
}

TEST_CASE("VS.5 brush tool: the wheel makes it larger, Alt + drag larger and softer, neither edits anything") {
  Stage s;
  s.settings(4.0, 20.0, 0.5);
  const size_t steps = s.steps();
  s.d.move(s.at(8, 1000));
  s.d.wheel(s.at(8, 1000), 4.0f);
  CHECK(s.w->tools().settings().size == doctest::Approx(40.0));
  s.d.wheel(s.at(8, 1000), -100.0f);
  CHECK(s.w->tools().settings().size == PaintSettings::kMinSize);
  s.settings(4.0, 20.0, 0.5);
  const Vec2 p = s.at(8, 1000);
  s.d.down(p, PointerButton::Left, mod::kAlt);
  s.d.move({p.x + 30.0f, p.y - 30.0f}, mod::kAlt);
  CHECK(s.w->tools().settings().size == doctest::Approx(50.0));
  CHECK(s.w->tools().settings().softness == doctest::Approx(0.75));
  s.d.up({p.x + 30.0f, p.y - 30.0f}, PointerButton::Left, mod::kAlt);
  s.d.down(p, PointerButton::Left, mod::kAlt);
  s.d.move({p.x - 10.0f, p.y}, mod::kAlt);
  s.d.press({key::kEscape, mod::kNone});  // as it was at the press
  CHECK(s.w->tools().settings().size == doctest::Approx(50.0));
  s.d.up(p, PointerButton::Left, mod::kAlt);
  CHECK(s.steps() == steps);
  // Ctrl + wheel is the picture's zoom, as without a tool.
  s.d.wheel(p, 2.0f, 0.0f, mod::kCtrl);
  CHECK(s.w->tools().settings().size == doctest::Approx(50.0));
}

TEST_CASE("VS.5 brush tool: strokes selected, moved, made stronger and removed") {
  Stage s;
  s.settings(6.0, 30.0, 1.0);
  s.d.click(s.at(4, 300));
  s.d.click(s.at(11, 2000));
  REQUIRE(s.strokes().size() == 2);
  CHECK(s.brush().selected() == nullptr);  // (painting selects nothing: the strip is the next stroke's)
  size_t steps = s.steps();

  // Ctrl + click on nothing, then on the first.
  s.d.click(s.at(8, 9000), mod::kCtrl);
  CHECK(s.brush().selected() == nullptr);
  s.d.click(s.at(4, 310), mod::kCtrl);
  REQUIRE(s.brush().selected() != nullptr);
  CHECK(s.brush().selected()->same(s.strokes()[0]));
  CHECK(s.w->tools().settings().strength == doctest::Approx(6.0).epsilon(0.01));
  CHECK(s.steps() == steps);

  // Dragged: the preview only, then one step. Down two octaves, two beats later.
  const doc::Snapshot before = s.ctx.doc();
  const doc::PaintedStroke was = s.strokes()[0];
  s.d.down(s.at(4, 300), PointerButton::Left, mod::kCtrl);
  for (int i = 1; i <= 8; ++i) s.d.move(s.at(4 + 0.25 * i, 300 * std::exp2(-0.25 * i)), mod::kCtrl);
  CHECK(s.brush().preview() != nullptr);
  CHECK(s.ctx.doc() == before);
  s.d.up(s.at(6, 75), PointerButton::Left, mod::kCtrl);
  CHECK(s.steps() == ++steps);
  REQUIRE(s.brush().selected() != nullptr);
  CHECK(s.brush().selected()->from == doctest::Approx(was.from + 2.0 * kBeat).epsilon(0.002));
  CHECK(s.brush().selected()->parts[0].hz == doctest::Approx(75.0).epsilon(0.03));
  CHECK(s.brush().preview() == nullptr);
  // Shift: along one axis only. Esc: back.
  s.d.down(s.at(6, 75), PointerButton::Left, mod::kCtrl);
  s.d.move(s.at(8, 80), mod::kCtrl | mod::kShift);
  s.d.press({key::kEscape, mod::kNone});
  s.d.up(s.at(8, 80));
  CHECK(s.steps() == steps);
  s.d.down(s.at(6, 75), PointerButton::Left, mod::kCtrl);
  s.d.move(s.at(7, 80), mod::kCtrl | mod::kShift);
  s.d.up(s.at(7, 80), PointerButton::Left, mod::kCtrl | mod::kShift);
  CHECK(s.steps() == ++steps);
  CHECK(s.brush().selected()->parts[0].hz == doctest::Approx(75.0).epsilon(0.03));

  // The strip: the selected one's strength, a drag of the control one step.
  ToolStrip& strip = s.w->tools();
  REQUIRE(strip.onSettings);
  strip.onSettings(ToolStrip::Phase::Begin);
  for (const double db : {8.0, 10.0, 12.0}) {
    s.settings(db, 30.0, 1.0);
    strip.onSettings(ToolStrip::Phase::Change);
  }
  strip.onSettings(ToolStrip::Phase::End);
  CHECK(s.steps() == ++steps);
  CHECK(s.brush().selected()->db() == doctest::Approx(-12.0).epsilon(1e-3));
  s.settings(12.0, 30.0, 1.0, true);  // Boost
  strip.onSettings(ToolStrip::Phase::Begin), strip.onSettings(ToolStrip::Phase::Change), strip.onSettings(ToolStrip::Phase::End);
  CHECK(s.steps() == ++steps);
  CHECK(s.brush().selected()->db() == doctest::Approx(12.0).epsilon(1e-3));
  CHECK(s.strokes().size() == 2);

  // Delete the selected one; right click the other.
  s.d.press({key::kDelete, mod::kNone});
  CHECK(s.steps() == ++steps);
  REQUIRE(s.strokes().size() == 1);
  CHECK(s.brush().selected() == nullptr);
  s.d.click(s.at(11, 2000), mod::kNone, PointerButton::Right);
  CHECK(s.strokes().empty());
  for (int i = 0; i < 6; ++i) REQUIRE(s.ctx.store().undo());
  CHECK(*s.ctx.doc() == *before);
}

TEST_CASE("VS.15 brush tool: behind a Track Delay a stroke is on the sound that was painted over, and is there in the picture") {
  for (const double late : {0.5, -0.5}) {  // seconds: a beat
    CAPTURE(late);
    Stage s;
    const double beats = 2.0 * late, perPx = 16.0 / s.w->print().plotRect().w;
    const auto delayed = [&](double by) {
      s.port.list[0].late = by;
      s.port.changed();
      s.d.advance(0.05);
    };
    s.port.list[0].paint = std::make_shared<const PaintLog>(PaintLog{{1, {}}});  // (printed through no EQ)
    delayed(late);
    s.settings(6.0, 30.0, 1.0);
    const auto middle = [](const TickSpan& t) { return 0.5 * (t.from + t.to) / kBeat; };
    const auto drawn = [&] { return middle(visualizer::differs(s.w->print().sources()[0].now.get(), nullptr)); };
    s.d.move(s.at(8, 300));
    s.d.down(s.at(8, 300));
    CHECK(drawn() == doctest::Approx(8.0).epsilon(perPx / 8.0));  // (while it is painted)
    s.d.up(s.at(8, 300));
    REQUIRE(s.strokes().size() == 1);
    const doc::PaintedStroke was = s.strokes()[0];
    CHECK(0.5 * static_cast<double>(was.from + was.to) / kBeat == doctest::Approx(8.0 - beats).epsilon(perPx / 8.0));
    CHECK(drawn() == doctest::Approx(8.0).epsilon(perPx / 8.0));

    // Found and moved where it is drawn, not where its lanes are.
    s.d.click(s.at(8.0 - beats, 300), mod::kCtrl);
    CHECK(s.brush().selected() == nullptr);
    s.d.click(s.at(8, 300), mod::kCtrl);
    REQUIRE(s.brush().selected() != nullptr);
    s.d.down(s.at(8, 300), PointerButton::Left, mod::kCtrl);
    for (int i = 1; i <= 4; ++i) s.d.move(s.at(8 + 0.5 * i, 300), mod::kCtrl);
    // (the picture is what it was, but for the two places)
    CHECK(drawn() == doctest::Approx(9.0).epsilon(2.0 * perPx / 9.0));
    s.d.up(s.at(10, 300), PointerButton::Left, mod::kCtrl);
    REQUIRE(s.strokes().size() == 1);
    CHECK(static_cast<double>(s.strokes()[0].from - was.from) / kBeat == doctest::Approx(2.0).epsilon(0.01));
    CHECK(drawn() == doctest::Approx(10.0).epsilon(perPx / 8.0));

    // Another delay: the lanes stay, on their sound, and are drawn where that is now.
    const doc::Snapshot doc = s.ctx.doc();
    delayed(0.0);
    CHECK(s.ctx.doc() == doc);
    CHECK(drawn() == doctest::Approx(10.0 - beats).epsilon(perPx / 8.0));
    delayed(late);
    s.d.click(s.at(10.0 - beats, 300), mod::kNone, PointerButton::Right);
    CHECK(s.strokes().size() == 1);
    s.d.click(s.at(10, 300), mod::kNone, PointerButton::Right);
    CHECK(s.strokes().empty());
  }
}

TEST_CASE("VS.5 brush tool: a stroke that takes more than one frame stays on the picture until its lanes are there") {
  Stage s;
  s.settings(6.0, 24.0, 1.0);
  s.brush().turnMs = 0.0;  // (the smallest pieces)
  const doc::Snapshot before = s.ctx.doc();
  const size_t steps = s.steps();
  s.scribble(2, 6);
  CHECK_FALSE(s.brush().painting());
  REQUIRE(s.brush().waiting() == 1);
  const auto preview = s.brush().preview();
  REQUIRE(preview != nullptr);
  CHECK(s.ctx.doc() == before);
  int n = 0;
  for (; s.brush().waiting() > 0; ++n) {
    CHECK(s.brush().preview() == preview);
    CHECK(s.ctx.doc() == before);
    REQUIRE(n < 100000);
    s.d.advance(0.016);
  }
  CHECK(n > 20);
  CHECK(s.brush().preview() == nullptr);
  CHECK(s.steps() == steps + 1);
  REQUIRE(s.strokes().size() == 1);
  const doc::PaintedStroke once = s.strokes()[0];
  REQUIRE(s.ctx.store().undo());
  CHECK(*s.ctx.doc() == *before);
  // The same as all at once.
  s.brush().turnMs = std::numeric_limits<double>::infinity();
  s.scribble(2, 6);
  REQUIRE(s.strokes().size() == 1);
  const doc::PaintedStroke again = s.strokes()[0];
  CHECK(again.from == once.from);
  CHECK(again.to == once.to);
  REQUIRE(again.parts.size() == once.parts.size());
  for (size_t i = 0; i < once.parts.size(); ++i) {
    CHECK(again.parts[i].hz == once.parts[i].hz);
    CHECK(again.parts[i].q == once.parts[i].q);
    CHECK(again.parts[i].db == once.parts[i].db);
  }
}

TEST_CASE("VS.5 brush tool: strokes painted while others wait enter in their order; Ctrl + Z takes back the newest") {
  Stage s;
  s.settings(6.0, 24.0, 1.0);
  s.brush().turnMs = 0.0;
  const size_t steps = s.steps();
  s.scribble(1, 4);
  s.scribble(9, 4);
  REQUIRE(s.brush().waiting() == 2);
  // The first one's lanes come while a third is being painted: that goes on.
  s.d.down(s.at(6.5, 3000));
  CHECK(s.brush().waiting() == 2);  // (it does not wait for them)
  s.frames(1);
  CHECK(s.steps() == steps + 1);
  CHECK(s.brush().painting());
  REQUIRE(s.strokes().size() == 1);
  CHECK(s.strokes()[0].from < 5 * kBeat);
  s.d.up(s.at(6.5, 3000));
  REQUIRE(s.brush().waiting() == 2);
  // The third is taken back before it is there, the second is not touched.
  s.d.press({'z', mod::kCtrl});
  CHECK(s.brush().waiting() == 1);
  CHECK(s.steps() == steps + 1);
  s.frames(0);
  CHECK(s.steps() == steps + 2);
  REQUIRE(s.strokes().size() == 2);
  CHECK(s.strokes()[1].from > 7 * kBeat);
  CHECK(s.brush().preview() == nullptr);
  // From a menu, which says what goes: the same.
  s.scribble(5, 2);
  s.scribble(12, 2);
  REQUIRE(s.brush().waiting() == 2);
  const doc::Snapshot is = s.ctx.doc();
  CHECK(s.ctx.store().undoLabel() == "EQ Brush");
  REQUIRE(s.invoke("edit.undo"));
  CHECK(s.brush().waiting() == 1);
  CHECK(s.brush().preview() != nullptr);
  REQUIRE(s.invoke("edit.undo"));
  CHECK(s.brush().waiting() == 0);
  CHECK(s.brush().preview() == nullptr);
  CHECK(s.ctx.doc() == is);
  REQUIRE(s.invoke("edit.undo"));  // now those that are there
  CHECK(s.strokes().size() == 1);
  // Something to redo is still there after one was taken back, not after one came in.
  s.scribble(5, 2);
  REQUIRE(s.invoke("edit.undo"));
  REQUIRE(s.invoke("edit.redo"));
  CHECK(s.strokes().size() == 2);
  REQUIRE(s.invoke("edit.undo"));
  s.scribble(5, 2);
  REQUIRE(s.brush().waiting() == 1);
  (void)s.invoke("edit.redo");
  CHECK(s.brush().waiting() == 0);
  CHECK(s.strokes().size() == 2);
  CHECK(s.strokes()[1].to < 9 * kBeat);
  CHECK_FALSE(s.ctx.store().history().canRedo());
}

TEST_CASE("VS.5 brush tool: a waiting stroke goes to its own track, not into a gesture, and is there when the window closes") {
  Stage s;
  s.settings(6.0, 24.0, 1.0);
  s.brush().turnMs = 0.0;
  size_t steps = s.steps();
  // Another track is shown before it is found.
  s.scribble(2, 5);
  s.w->drawOn(s.b, {});
  s.w->tools().setMode(PlotMode::EqBrush);
  REQUIRE(s.brush().target().track == s.b);
  REQUIRE(s.brush().waiting() == 1);
  CHECK(s.brush().preview() == nullptr);  // (nothing of it on the other's picture)
  s.frames(0);
  CHECK(s.steps() == ++steps);
  CHECK(s.strokes().size() == 1);
  CHECK_FALSE(doc::paintEqOf(*s.ctx.doc(), s.b).valid());
  // With the legend: the press finds it done.
  s.d.click(Stage::centre(s.w->legend().itemRect(0)));
  REQUIRE(s.brush().target().track == s.a);
  s.scribble(6, 2);
  REQUIRE(s.brush().waiting() == 1);
  s.d.click(Stage::centre(s.w->legend().itemRect(1)));  // (alone again: that one)
  CHECK(s.brush().waiting() == 0);
  REQUIRE(s.brush().target().track == s.b);
  CHECK(s.steps() == ++steps);
  CHECK(s.strokes().size() == 2);
  CHECK_FALSE(doc::paintEqOf(*s.ctx.doc(), s.b).valid());
  REQUIRE(s.ctx.undoEdit());  // (the stroke. Ctrl+Z would first take back the click on the name, which came after it)
  s.d.click(Stage::centre(s.w->legend().itemRect(0)));
  REQUIRE(s.brush().target().track == s.a);

  // A gesture of the store: it waits for its end.
  REQUIRE(s.ctx.store().beginGesture("elsewhere").ok());
  s.scribble(9, 4);
  s.brush().turnMs = std::numeric_limits<double>::infinity();
  for (int i = 0; i < 5; ++i) s.d.advance(0.016);
  CHECK(s.brush().waiting() == 1);
  REQUIRE(s.ctx.store().commitGesture().ok());
  s.d.advance(0.016);
  CHECK(s.brush().waiting() == 0);
  CHECK(s.strokes().size() == 2);

  // The window closed.
  s.brush().turnMs = 0.0;
  s.scribble(6.5, 1);
  REQUIRE(s.brush().waiting() == 1);
  toggleVisualizer(*s.from, s.ctx);
  s.d.advance(0.1);
  CHECK(findVisualizer(*s.from) == nullptr);
  CHECK(s.strokes().size() == 3);
  CHECK(s.ctx.store().lateEdits() == nullptr);
}

TEST_CASE("VS.5 brush tool: whatever comes next finds the strokes done, wherever it comes from") {
  Stage s;
  s.settings(6.0, 24.0, 1.0);
  s.brush().turnMs = 0.0;
  const auto wait = [&](double beat, size_t there) {
    s.scribble(beat, 1);
    REQUIRE(s.brush().waiting() == 1);
    REQUIRE(s.strokes().size() == there);
  };
  const std::string dir = views::test::tempDir("vs5_brush");
  const auto saved = [&] {
    const auto back = doc::loadProject(dir);
    REQUIRE(back.ok());
    const auto e = doc::paintEq(*back->project, s.a);
    return e ? doc::paintedStrokes(*e).size() : 0;
  };
  // Saving: a dialog's, and the key.
  wait(1, 0);
  REQUIRE(s.ctx.saveProjectAs(dir).ok());
  CHECK(s.brush().waiting() == 0);
  CHECK(saved() == 1);
  CHECK_FALSE(s.ctx.dirty());
  wait(3, 1);
  CHECK(s.ctx.dirty());  // (quitting asks)
  s.d.press({'s', mod::kCtrl});
  CHECK(s.brush().waiting() == 0);
  CHECK(saved() == 2);
  CHECK_FALSE(s.ctx.dirty());
  // A command reads a document that has them before it works anything out.
  size_t seen = 0;
  REQUIRE(s.ctx.actions().add("test.read", [&] { seen = s.strokes().size(); }).ok());
  wait(13, 2);
  REQUIRE(s.invoke("test.read"));
  CHECK(seen == 3);
  REQUIRE(s.ctx.undo());
  // An edit from anywhere (a mapped knob), a gesture.
  wait(5, 2);
  size_t steps = s.steps();
  REQUIRE(s.ctx.store().dispatch(doc::SetTrackVolume{s.b, -3.0f}).ok());
  CHECK(s.strokes().size() == 3);
  CHECK(s.steps() == steps + 2);
  CHECK(s.ctx.store().undoLabel() == "Set Volume");
  // A line taken away beside them, straight from the mouse: worked out on the EQ that has them.
  doc::ops::PaintBandEdit line;
  line.hz = 9000.0, line.gainDb = -3.0;
  const auto made = doc::ops::paintBands(*s.ctx.doc(), s.ctx.store().ids(), s.a, std::span(&line, 1), "EQ Line");
  REQUIRE(made.ok());
  REQUIRE(s.ctx.store().dispatch(made->command).ok());
  wait(7, 3);
  s.w->tools().setMode(PlotMode::EqLine);
  REQUIRE(s.brush().waiting() == 1);
  s.d.click(s.at(12, 9000), mod::kNone, PointerButton::Right);
  CHECK(s.brush().waiting() == 0);
  const std::optional<doc::PaintEq> eq = doc::paintEq(*s.ctx.doc(), s.a);
  REQUIRE(eq.has_value());
  CHECK(eq->known);
  CHECK(std::all_of(eq->bands.begin(), eq->bands.end(), [](const doc::PaintBand& b) { return b.strokes && b.known; }));
  CHECK(s.strokes().size() == 4);
  s.w->tools().setMode(PlotMode::EqBrush);
  s.d.advance(0.05);
  // Its own: one moved, or removed, while another waits.
  wait(9, 4);
  const doc::PaintedStroke first = s.strokes()[0];
  s.d.click(s.at(0.5 * static_cast<double>(first.from + first.to) / kBeat, first.parts[0].hz), mod::kNone, PointerButton::Right);
  CHECK(s.brush().waiting() == 0);
  CHECK(s.strokes().size() == 4);
  CHECK(s.strokes().back().to > 9 * kBeat);
  // Freezing: it renders them.
  wait(11, 4);
  REQUIRE(s.ctx.setTracksFrozen(std::span(&s.a, 1), true));
  CHECK(s.brush().waiting() == 0);
  CHECK(s.strokes().size() == 5);
  CHECK(doc::findTrackPtr(*s.ctx.doc(), s.a)->frozen);
}

TEST_CASE("VS.5 brush tool: a stroke that waits long breathes: it is not heard yet") {
  Stage s;
  s.settings(24.0, 24.0, 1.0);
  const auto pixels = [&] {
    auto r = s.d.render();
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? "" : r.error().message));
    return std::move(*r);
  };
  const auto differ = [](const Image& a, const Image& b) { return a.rgba != b.rgba; };
  for (int i = 0; i < 4; ++i) (void)pixels();
  s.brush().turnMs = 0.0;
  s.scribble(2, 6, 40);
  s.brush().leave();  // (the ring)
  s.d.advance(0.016);
  const Image fresh = pixels();
  s.d.advance(0.1);
  REQUIRE(s.brush().waiting() == 1);
  CHECK_FALSE(differ(fresh, pixels()));
  s.d.advance(EqBrushTool::kPatience + 0.5 * EqBrushTool::kBreath);
  REQUIRE(s.brush().waiting() == 1);
  CHECK(differ(fresh, pixels()));
  s.brush().turnMs = std::numeric_limits<double>::infinity();
  s.frames(0);
  CHECK(s.strokes().size() == 1);
}

TEST_CASE("VS.5 brush tool: on the user's own EQ beside their bands, and on the master's while everything is shown") {
  Stage s;
  const doc::DeviceId own = test_blocks::addModule(s.ctx.store(), s.a, "eq");
  s.d.advance(0.1);
  const std::vector<doc::PaintBand> theirs = doc::paintEq(*s.ctx.doc(), s.a)->bands;
  REQUIRE(theirs.size() == 4);
  CHECK(s.brush().strokes().empty());
  s.settings(9.0, 30.0, 1.0);
  size_t steps = s.steps();
  s.d.click(s.at(4, 300));
  CHECK(s.steps() == ++steps);
  CHECK(s.brush().target() == doc::PaintTarget(s.a, own));
  CHECK(s.w->target() == s.brush().target());
  const auto now = doc::paintEq(*s.ctx.doc(), s.a);
  CHECK(now->id == own);
  CHECK(now->bands.size() == 5);
  for (const doc::PaintBand& b : theirs) CHECK(std::find(now->bands.begin(), now->bands.end(), b) != now->bands.end());
  REQUIRE(s.brush().strokes().size() == 1);
  // Two strokes wait for one new EQ on the master: one is made, not two.
  s.d.click(Stage::centre(s.w->legend().itemRect(0)));  // (again: everything)
  s.d.advance(0.1);
  CHECK(s.w->tools().mode() == PlotMode::Find);  // (VS.18: put away, more is shown)
  s.w->tools().setMode(PlotMode::EqBrush);
  const doc::TrackId master = s.ctx.doc()->master->id;
  REQUIRE(s.brush().target().track == master);
  CHECK(s.brush().strokes().empty());
  s.brush().turnMs = 0.0;
  s.scribble(2, 3);
  s.scribble(9, 3);
  REQUIRE(s.brush().waiting() == 2);
  s.frames(0);
  CHECK(s.steps() == steps + 2);
  REQUIRE(doc::paintEqs(*s.ctx.doc(), master).size() == 1);
  CHECK(s.brush().strokes().size() == 2);
  CHECK(s.strokes().size() == 1);
}

TEST_CASE("VS.24 brush tool: a stroke does not switch its own automation off: its width changes, it is moved into a copy of its band") {
  Stage s;
  s.settings(9.0, 40.0, 1.0);
  const auto laned = [&](auto&& member) {
    const auto e = doc::paintEq(*s.ctx.doc(), s.a);
    return e && std::any_of(e->bands.begin(), e->bands.end(), [&](const doc::PaintBand& b) { return (b.*member).lane != nullptr; });
  };
  // Up and down on the spot, then on: tall, then thin.
  s.d.down(s.at(3, 200));
  for (int i = 1; i <= 8; ++i) s.d.move(s.at(3, 200 * std::exp2(0.4 * i)));
  for (int i = 1; i <= 12; ++i) s.d.move(s.at(3 + 0.4 * i, 200 * std::exp2(3.2 - 0.1 * i)));
  s.d.up(s.at(7.8, 200 * std::exp2(2.0)));
  REQUIRE(s.strokes().size() == 1);
  REQUIRE(laned(&doc::PaintBand::q));
  CHECK_FALSE(s.ctx.anyAutomationOverridden());
  // One that goes up; its band is set by hand (Stages: no other one is like it); moved over another stroke in it: a copy.
  while (s.steps() > 0 && !s.strokes().empty()) REQUIRE(s.ctx.store().undo());
  const auto rising = [&](double beat, double hz) {
    s.d.down(s.at(beat, hz));
    for (int i = 1; i <= 6; ++i) s.d.move(s.at(beat + 0.4 * i, hz * std::exp2(0.25 * i)));
    s.d.up(s.at(beat + 2.4, hz * std::exp2(1.5)));
  };
  rising(2, 200), rising(10, 200);
  std::vector<doc::PaintedStroke> two = s.strokes();
  REQUIRE(two.size() == 2);
  REQUIRE(two[0].parts.size() == 1);
  REQUIRE(two[0].parts[0].band == two[1].parts[0].band);
  const auto stages = doc::ops::setBandStages(*s.ctx.doc(), two[0].parts[0].band, 2);
  REQUIRE(stages.ok());
  REQUIRE(s.ctx.store().dispatch(stages->command).ok());
  const Vec2 from = s.at(3, 283);
  REQUIRE(s.brush().strokes().size() == 2);
  s.d.down(from, PointerButton::Left, mod::kCtrl);
  REQUIRE(s.brush().selected() != nullptr);
  const Vec2 to{from.x + s.at(7, 1000).x - s.at(0, 1000).x, from.y + s.at(0, 2000).y - s.at(0, 200).y};
  for (int i = 1; i <= 6; ++i) s.d.move({from.x + (to.x - from.x) * static_cast<float>(i) / 6.0f, from.y + (to.y - from.y) * static_cast<float>(i) / 6.0f}, mod::kCtrl);
  s.d.up(to, PointerButton::Left, mod::kCtrl);
  two = s.strokes();
  REQUIRE(two.size() == 2);
  CHECK(two[0].parts[0].band != two[1].parts[0].band);
  CHECK(laned(&doc::PaintBand::frequency));
  CHECK_FALSE(s.ctx.anyAutomationOverridden());
}

TEST_CASE("VS.24 brush tool: strokes that a hand switched off are on again with the next stroke, or a change of one; the user's own stay as they are") {
  Stage s;
  (void)test_blocks::addModule(s.ctx.store(), s.a, "eq");
  s.d.advance(0.1);
  // The user's own band, automated and then turned by hand.
  const doc::ParamRef own = doc::ParamRef::device(doc::paintEq(*s.ctx.doc(), s.a)->bands[0].gain.block, std::string(doc::kValueParam));
  auto lane = std::make_shared<doc::AutomationLane>();
  lane->id = s.ctx.store().ids().lane();
  lane->param = own;
  lane->paramName = std::string(doc::kValueParam);
  lane->points = {doc::Breakpoint{0, 0.4f, 0.0f, s.ctx.store().ids().breakpoint()}, doc::Breakpoint{kPpq, 0.6f, 0.0f, s.ctx.store().ids().breakpoint()}};
  REQUIRE(s.ctx.store().dispatch(doc::AddAutomationLane{s.a, lane}).ok());
  const auto turn = [&](const doc::ParamRef& r, double v) { REQUIRE(s.ctx.store().dispatch(doc::SetDeviceParam{doc::DeviceId{r.owner}, std::string(doc::kValueParam), v}).ok()); };
  turn(own, 0.7);
  REQUIRE(s.ctx.automationOverridden(own));
  s.settings(9.0, 30.0, 1.0);
  s.d.click(s.at(4, 300));
  REQUIRE(s.strokes().size() == 1);
  CHECK(s.ctx.automationOverrides().size() == 1);
  // Its Gain, in the circuit: the stroke is off, as any automation.
  const auto painted = [&] {
    const auto e = doc::paintEq(*s.ctx.doc(), s.a);
    for (const doc::PaintBand& b : e->bands)
      if (b.strokes) return doc::ParamRef::device(b.gain.block, std::string(doc::kValueParam));
    FAIL("no painted band");
    return doc::ParamRef{};
  };
  const doc::ParamRef gain = painted();
  double by = 0.55;
  const auto off = [&] {
    turn(gain, by += 0.01);
    s.ctx.setStatus("");
    REQUIRE(s.ctx.automationOverridden(gain));
  };
  const auto on = [&] {
    CHECK_FALSE(s.ctx.automationOverridden(gain));
    CHECK(s.ctx.automationOverridden(own));
    CHECK(s.ctx.status().find("on again") != std::string::npos);
  };
  off();
  s.d.click(s.at(11, 2000));  // painted
  REQUIRE(s.strokes().size() == 2);
  on();
  off();
  s.d.down(s.at(4, 300), PointerButton::Left, mod::kCtrl);  // moved
  s.d.move(s.at(5, 400), mod::kCtrl), s.d.move(s.at(6, 500), mod::kCtrl);
  s.d.up(s.at(6, 500), PointerButton::Left, mod::kCtrl);
  REQUIRE(s.brush().selected() != nullptr);
  on();
  off();
  ToolStrip& strip = s.w->tools();  // made stronger
  strip.onSettings(ToolStrip::Phase::Begin);
  s.settings(14.0, 30.0, 1.0);
  strip.onSettings(ToolStrip::Phase::Change), strip.onSettings(ToolStrip::Phase::End);
  on();
  // Undone: they stay on. Taken away: nothing is said, nothing let on.
  REQUIRE(s.ctx.store().undo());
  CHECK_FALSE(s.ctx.automationOverridden(gain));
  off();
  s.d.click(s.at(11, 2000), mod::kNone, PointerButton::Right);
  CHECK(s.strokes().size() == 1);
  CHECK(s.ctx.status().empty());
}

TEST_CASE("VS.5 brush tool: strokes that wait for a new EQ make one between them, also after an undo and beside a line") {
  Stage s;
  s.settings(9.0, 24.0, 1.0);
  const auto eqs = [&] { return doc::paintEqs(*s.ctx.doc(), s.a).size(); };
  const auto let = [&](int n) {  // n strokes that wait
    s.brush().turnMs = 0.0;
    for (int i = 0; i < n; ++i) s.scribble(1 + 5 * i, 3);
    REQUIRE(s.brush().waiting() == static_cast<size_t>(n));
    CHECK(eqs() == (s.strokes().empty() ? 0 : 1));
    s.brush().turnMs = std::numeric_limits<double>::infinity();
  };
  let(3);
  s.brush().turn();  // the first is in, and made the EQ
  REQUIRE(s.brush().waiting() == 2);
  CHECK(eqs() == 1);
  CHECK(s.strokes().size() == 1);
  // All of it undone, the newest first: no EQ comes back.
  REQUIRE(s.ctx.undo());
  CHECK(s.brush().waiting() == 1);
  CHECK(eqs() == 1);
  REQUIRE(s.ctx.undo());
  REQUIRE(s.ctx.undo());
  CHECK(s.brush().waiting() == 0);
  s.d.advance(0.1);
  CHECK(eqs() == 0);
  REQUIRE(s.ctx.store().redo());
  CHECK(eqs() == 1);
  CHECK(s.strokes().size() == 1);
  REQUIRE(s.ctx.store().undo());
  // Painted again, where the tool still knows the EQ that is gone.
  let(2);
  s.frames(0);
  CHECK(eqs() == 1);
  CHECK(s.strokes().size() == 2);
  // "New EQ at the end", for the strokes and then for a line that is drawn before they are in: it finds theirs.
  const auto chooseNew = [&] {
    s.d.click(Stage::centre(s.w->tools().eq().rect()));
    auto* m = dynamic_cast<Menu*>(s.layer->top());
    REQUIRE(m != nullptr);
    for (int32_t i = 0; i < static_cast<int32_t>(m->items().size()); ++i)
      if (m->items()[static_cast<size_t>(i)].label == "New EQ at the end") return s.d.click(Stage::centre(m->itemRect(i)));
    FAIL("no such item");
  };
  chooseNew();
  s.w->tools().setMode(PlotMode::EqBrush);
  s.d.advance(0.05);
  REQUIRE(s.brush().target().fresh);
  s.brush().turnMs = 0.0;
  s.scribble(1, 3), s.scribble(6, 3);
  REQUIRE(s.brush().waiting() == 2);
  CHECK(eqs() == 1);
  s.w->tools().setMode(PlotMode::EqLine);
  s.d.click(s.at(14, 2000));
  CHECK(s.brush().waiting() == 0);
  CHECK(eqs() == 2);
  const std::optional<doc::PaintEq> last = doc::paintEq(*s.ctx.doc(), s.w->target());
  REQUIRE(last.has_value());
  CHECK(doc::paintedStrokes(*last).size() == 2);
  CHECK(std::count_if(last->bands.begin(), last->bands.end(), [](const doc::PaintBand& b) { return !b.strokes; }) == 1);
}

TEST_CASE("VS.5 brush tool: with all bands taken a press says so; with one free a stroke makes do with it") {
  Stage s;
  s.settings(9.0, 30.0, 1.0);
  std::vector<doc::ops::PaintBandEdit> lines(doc::kMaxBandsPerChain - 1);
  for (size_t i = 0; i < lines.size(); ++i) lines[i].hz = 100.0 * static_cast<double>(i + 1), lines[i].gainDb = -1.0;
  const auto made = doc::ops::paintBands(*s.ctx.doc(), s.ctx.store().ids(), s.a, lines, "EQ Lines");
  REQUIRE(made.ok());
  REQUIRE(s.ctx.store().dispatch(made->command).ok());
  s.d.advance(0.1);
  size_t steps = s.steps();
  // A forked one, two bands if it could have them.
  s.d.down(s.at(6, 100));
  s.d.move(s.at(2, 110));
  s.d.move(s.at(2, 5000));
  s.d.move(s.at(6, 6000));
  s.d.up(s.at(6, 6000));
  CHECK(s.steps() == ++steps);
  REQUIRE(s.strokes().size() == 1);
  CHECK(s.strokes()[0].parts.size() == 1);
  // Now none is free here: nothing is painted, a line says why. Further on there is.
  s.d.down(s.at(4, 1000));
  CHECK_FALSE(s.brush().painting());
  CHECK(s.brush().preview() == nullptr);
  CHECK(s.ctx.status().find("32 bands") != std::string::npos);
  s.d.up(s.at(4, 1000));
  CHECK(s.steps() == steps);
  s.d.click(s.at(12, 1000));
  CHECK(s.steps() == steps + 1);
  CHECK(s.strokes().size() == 2);
  // Painted from there into the full stretch: refused as a whole.
  s.d.down(s.at(12, 1000));
  CHECK_FALSE(s.brush().painting());
  s.d.up(s.at(12, 1000));
  s.d.down(s.at(8.8, 1000));
  REQUIRE(s.brush().painting());
  s.d.move(s.at(4, 1000));
  s.d.up(s.at(4, 1000));
  CHECK(s.brush().waiting() == 0);
  CHECK(s.brush().preview() == nullptr);
  CHECK(s.steps() == steps + 1);
}

TEST_CASE("VS.5 brush tool: while a stroke grows or moves only what changes is coloured again, however long it is") {
  Stage s;
  s.settings(6.0, 40.0, 1.0);
  s.d.click(s.at(1, 3000));  // (the track has an EQ: the paint is one of two gains in a row)
  s.d.advance(0.1);
  const auto columns = [&] { return static_cast<double>(s.w->print().picture().stats().columns); };
  const float px = static_cast<float>(s.w->print().plotRect().w) / 16.0f;  // a beat
  s.d.down(s.at(2, 300));
  for (int i = 1; i <= 60; ++i) s.d.move(s.at(2 + 0.2 * i, 300)), s.d.step();
  // Each further move: the ring's width and a tile of the picture, not the twelve beats before it.
  double was = columns();
  for (int i = 1; i <= 10; ++i) s.d.move(s.at(14 + 0.05 * i, 300)), s.d.step();
  const double each = (columns() - was) / 10.0;
  CHECK(each > 0.0);
  CHECK(each < 2.0 * 40.0 + 0.05 * static_cast<double>(px) + 64.0);
  // To and fro on the same way: the second time there is nothing left to add.
  const auto toAndFro = [&] {
    for (int i = 9; i >= 0; --i) s.d.move(s.at(14 + 0.05 * i, 300)), s.d.step();
    for (int i = 1; i <= 10; ++i) s.d.move(s.at(14 + 0.05 * i, 300)), s.d.step();
  };
  toAndFro();
  was = columns();
  toAndFro();
  CHECK(columns() == was);
  s.d.up(s.at(14.5, 300));
}

TEST_CASE("VS.5 brush tool: another project: what waits stays out of it") {
  Stage s;
  s.settings(6.0, 24.0, 1.0);
  s.brush().turnMs = 0.0;
  s.scribble(2, 5);
  REQUIRE(s.brush().waiting() == 1);
  s.ctx.newProject();
  const doc::Snapshot fresh = s.ctx.doc();
  if (findVisualizer(*s.from) == s.w) CHECK(s.brush().waiting() == 0);
  s.d.advance(0.2);
  CHECK(s.ctx.doc() == fresh);
}

TEST_CASE("VS.5 brush tool: the preview is the paint; a moved stroke's what the document will be") {
  doc::EqBrush b{kBeat, 1.0, 1.0, -9.0};
  auto g = std::make_shared<GrowingStroke>(b);
  g->mask.moveTo(8 * kBeat, 500.0);
  doc::BrushMask::Range r = g->mask.takeChanged();
  g->painted.push_back({r.from, r.to});
  const BrushGain first(g);
  CHECK(first.acts().from == doctest::Approx(7 * kBeat));
  CHECK(first.acts().to == doctest::Approx(9 * kBeat));
  AlignedBuffer<float> out(kRows);
  const double tick = 8.25 * kBeat, node = static_cast<double>(dsp::PrintStore::kColumnTicks);
  (void)first.over(tick, tick + node, out.data());
  for (uint32_t row = 0; row < kRows; row += 11)
    CHECK(10.0 * std::log10(out.data()[row]) == doctest::Approx(g->mask.db(tick + 0.5 * node, dsp::sourceRowHz(static_cast<float>(row) + 0.5f))).epsilon(0.01).scale(3.0));
  (void)first.over(2 * kBeat, 3 * kBeat, out.data());
  CHECK(std::all_of(out.data(), out.data() + kRows, [](float v) { return v == 1.0f; }));
  // Only what was painted since is drawn again.
  g->mask.moveTo(10 * kBeat, 500.0);
  r = g->mask.takeChanged();
  g->painted.push_back({r.from, r.to});
  const BrushGain second(g);
  const TickSpan more = second.differs(first);
  CHECK(more.from == doctest::Approx(r.from));
  CHECK(more.to == doctest::Approx(11 * kBeat));
  CHECK(second.differs(BrushGain(g)).empty());
  // Two strokes: both, and what sets it apart from one alone is where the other is.
  auto h = std::make_shared<GrowingStroke>(b);
  h->mask.moveTo(8.5 * kBeat, 900.0);
  r = h->mask.takeChanged();
  h->painted.push_back({r.from, r.to});
  const BrushGain both(std::vector<std::shared_ptr<const GrowingStroke>>{g, h});
  CHECK(both.acts().to == doctest::Approx(11 * kBeat));
  CHECK(both.differs(second).from == doctest::Approx(7.5 * kBeat));
  CHECK(both.differs(second).to == doctest::Approx(9.5 * kBeat));
  CHECK(second.differs(both).to == doctest::Approx(9.5 * kBeat));
  (void)both.over(tick, tick + node, out.data());
  for (uint32_t row = 0; row < kRows; row += 11) {
    const double hz = dsp::sourceRowHz(static_cast<float>(row) + 0.5f), at = tick + 0.5 * node;
    CHECK(10.0 * std::log10(out.data()[row]) == doctest::Approx(g->mask.db(at, hz) + h->mask.db(at, hz)).epsilon(0.01).scale(3.0));
  }

  // Moving: (the EQ as it will be) over (as it is), times the EQ as it is.
  Stage s;
  s.settings(9.0, 40.0, 1.0);
  s.d.click(s.at(4, 300));
  const EqShape is(*doc::paintEq(*s.ctx.doc(), s.a), 48000.0);
  s.d.down(s.at(4, 300), PointerButton::Left, mod::kCtrl);
  s.d.move(s.at(5, 400), mod::kCtrl);
  s.d.move(s.at(6, 600), mod::kCtrl);
  const auto preview = s.brush().preview();
  REQUIRE(preview != nullptr);
  s.d.up(s.at(6, 600), PointerButton::Left, mod::kCtrl);
  const EqShape will(*doc::paintEq(*s.ctx.doc(), s.a), 48000.0);
  AlignedBuffer<float> now(kRows), then(kRows), ratio(kRows);
  double worst = 0.0;
  for (double beat = 2.0; beat < 8.0; beat += 0.2) {
    (void)is.over(beat * kBeat, beat * kBeat + node, now.data());
    (void)will.over(beat * kBeat, beat * kBeat + node, then.data());
    (void)preview->over(beat * kBeat, beat * kBeat + node, ratio.data());
    for (uint32_t row = 0; row < kRows; ++row)
      worst = std::max(worst, static_cast<double>(std::fabs(10.0f * std::log10(now.data()[row] * ratio.data()[row] / then.data()[row]))));
  }
  CHECK(worst < 0.01);
}

TEST_CASE("VS.5 brush tool: put away in the middle of a stroke, or its track gone: no edit; the strip keeps each tool's settings") {
  Stage s;
  s.settings(5.0, 50.0, 0.8);
  s.d.down(s.at(8, 300));
  s.d.move(s.at(9, 300));
  const size_t steps = s.steps();
  s.w->tools().setMode(PlotMode::Find);
  s.d.up(s.at(9, 300));
  CHECK(s.steps() == steps);
  CHECK_FALSE(s.brush().painting());
  CHECK(s.w->print().tool() == nullptr);
  CHECK(s.w->tools().settings().strength != doctest::Approx(5.0));
  s.w->tools().setMode(PlotMode::EqBrush);
  CHECK(s.w->tools().settings().strength == doctest::Approx(5.0));
  CHECK(s.w->tools().settings().size == doctest::Approx(50.0));
}

TEST_CASE("VS.5 eq brush pictures") {
  Stage s;
  const auto save = [&](const char* name) {
    Image img;
    for (int i = 0; i < 4; ++i) {
      auto r = s.d.render();
      REQUIRE_MESSAGE(r.ok(), (r.ok() ? "" : r.error().message));
      img = std::move(*r);
    }
    REQUIRE(writePng(std::string("eq_brush_") + name + ".png", img).ok());
  };
  s.settings(12.0, 40.0, 1.0);
  s.d.down(s.at(3, 250));
  for (int i = 1; i <= 30; ++i) s.d.move(s.at(3 + 0.2 * i, 250 * std::exp2(0.9 * std::sin(i * 0.3))));
  save("painting");
  s.d.up(s.at(9, 250));
  s.settings(9.0, 30.0, 0.5, true);
  s.d.click(s.at(13, 2500));
  s.d.click(s.at(2, 5000));
  save("painted");
  s.d.click(s.at(13, 2500), mod::kCtrl);
  s.d.down(s.at(13, 2500), PointerButton::Left, mod::kCtrl);
  s.d.move(s.at(12, 1500), mod::kCtrl);
  s.d.move(s.at(11.5, 1200), mod::kCtrl);
  save("moving");
}

TEST_CASE("VS.5 eq brush perf" * doctest::test_suite("perf")) {
  Stage s;
  s.settings(6.0, 60.0, 1.0);
  const auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
  const auto now = [] { return std::chrono::steady_clock::now(); };
  REQUIRE(s.d.render().ok());
  s.d.down(s.at(2, 300));
  double move = 0.0, worstMove = 0.0, frame = 0.0, worstFrame = 0.0;
  const int n = 100;
  for (int i = 1; i <= n; ++i) {
    const auto t0 = now();
    s.d.move(s.at(2 + 0.12 * i, 300 * std::exp2(1.5 * std::sin(i * 0.15))));
    const auto t1 = now();
    s.d.step();
    const auto t2 = now();
    move += ms(t0, t1), worstMove = std::max(worstMove, ms(t0, t1));
    frame += ms(t1, t2), worstFrame = std::max(worstFrame, ms(t1, t2));
  }
  s.brush().turnMs = EqBrushTool::kTurnMs;
  const auto t0 = now();
  s.d.up(s.at(14, 300));
  const auto t1 = now();
  MESSAGE("painting, 120 px brush: a pointer move " << move / n << " ms (worst " << worstMove << "), its frame " << frame / n << " ms (worst " << worstFrame << "); the release "
                                                    << ms(t0, t1) << " ms");
  s.frames(0);
  // Scribbles, up to one no hand paints: the release, the turns that look for its bands, the one with its edit, and the frame that
  // draws the picture with it.
  for (const int ways : {12, 40, 160}) {
    s.settings(6.0, ways > 100 ? 8.0 : 20.0, 1.0);
    s.scribble(1, 14, ways, false);
    s.d.step();
    const auto a = now();
    s.d.up(s.at(8, 500));
    const double release = ms(a, now());
    double longest = 0.0, last = 0.0;
    int count = 0;
    for (; s.brush().waiting() > 0; ++count) {
      const auto b = now();
      s.brush().turn();
      longest = std::max(longest, std::exchange(last, ms(b, now())));
    }
    const auto b = now();
    s.d.step();
    const auto c = now();
    MESSAGE("a scribble of " << ways << " ways: let go in " << release << " ms, " << count << " turns after it, the longest " << longest << " ms, its edit " << last << " ms, the frame "
                             << ms(b, c) << " ms");
    REQUIRE(s.ctx.undo());
    s.d.step();
  }
  REQUIRE(s.strokes().size() == 1);
  const doc::PaintedStroke k = s.strokes()[0];
  const double beat = 0.5 * static_cast<double>(k.from + k.to) / kBeat;
  const doc::PaintEq eq = *doc::paintEq(*s.ctx.doc(), s.a);
  const double midHz = eq.bands[0].frequency.at(beat * kBeat);
  s.d.down(s.at(beat, midHz), PointerButton::Left, mod::kCtrl);
  REQUIRE(s.brush().selected() != nullptr);
  move = worstMove = 0.0;
  for (int i = 1; i <= 30; ++i) {
    const auto a = now();
    s.d.move(s.at(beat + 0.05 * i, midHz * std::exp2(0.03 * i)), mod::kCtrl);
    s.d.step();
    move += ms(a, now()), worstMove = std::max(worstMove, ms(a, now()));
  }
  s.d.up(s.at(beat + 1.5, midHz * std::exp2(0.9)), PointerButton::Left, mod::kCtrl);
  MESSAGE("moving that stroke: a pointer move with its frame " << move / 30 << " ms (worst " << worstMove << ")");
}
