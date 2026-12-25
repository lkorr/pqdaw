// VS.5 (docs/plans/VS.md "EQ: brush mode"): the EQ brush in the Visualizer's spectrogram, through the real pointer and key dispatch.
//   painting     one undo step at the release, nothing in the document before; the size and place on the screen are the
//                stroke's ticks and octaves; Esc: no edit; the picture shows it before it is in the document
//   the brush    wheel: size; Alt + drag: size and softness; Cut | Boost and the strength from the strip
//   strokes      Ctrl + click selects, drag moves (Shift: one axis), the strip's strength changes it, Delete and right click
//                remove it; one undo step each, undone exactly
//   passes       (VS.16) every pass adds the strip's strength, within a stroke and over strokes that are there; painted fast in one
//                place they come in one after the other and add up; the strip's strength is a pass's, a selected stroke's is all of it;
//                the box at the pointer says what is painted there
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
//   away         made on another thread (VS.27): the same document to the last id, in their order; undo, edits, a gesture, another library
//   growing      (VS.49) with the button down the stroke is in the document already, by points alone once its bands are made, and the picture is still of what
//                was there before; the end is the stroke as if it had been laid once; Esc, undo, another command and another project while it is one or is
//                being finished; on another thread too, where its bands are made as well; one that begins while the one before is still looked for has
//                nothing to do with that one's bands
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
#include <random>
#include <span>
#include <utility>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "../support/blocks.h"
#include "../../src/views/src/visualizer/eq_brush_gain.h"
#include "../../src/views/src/visualizer/eq_brush_tool.h"
#include "../../src/views/src/visualizer/eq_shape.h"
#include "../../src/views/src/visualizer/print_pane.h"
#include "../../src/views/src/visualizer/stroke_edit.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "pq/core/aligned_buffer.h"
#include "pq/document/commands.h"
#include "pq/document/devices.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_modules.h"
#include "pq/document/lower.h"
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
    brush().turnMs = brush().finishMs = std::numeric_limits<double>::infinity();  // (found at the release, however slow this machine is)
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
  // What the box at the pointer says.
  bool told(std::string_view text) const {
    const std::span<const PointerLine> lines = w->print().pointerLines();
    return std::any_of(lines.begin(), lines.end(), [&](const PointerLine& l) { return l.text.find(text) != std::string::npos; });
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
  CHECK(s.w->tools().settings().strength == 1.0);  // (VS.16: of one pass)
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
  CHECK(s.w->tools().settings().strength == doctest::Approx(6.0));  // (one pass's again: VS.16)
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

    // Late: nothing of the track is heard before its first beat. Painted there is nothing, and not the song's start instead.
    if (late > 0.0) {
      const size_t steps = s.steps();
      s.d.drag(s.at(0.2, 300), s.at(0.6, 300), 4);
      s.d.advance(0.05);
      CHECK(s.brush().waiting() == 0);
      CHECK(s.brush().preview() == nullptr);
      CHECK(s.steps() == steps);
      s.d.drag(s.at(0.2, 300), s.at(4.0, 300), 16);
      CHECK(s.steps() == steps + 1);
      REQUIRE(s.strokes().size() == 1);
      CHECK(s.strokes()[0].from == 0);
      CHECK(s.strokes()[0].db() == doctest::Approx(-6.0).epsilon(0.03));
    }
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
  s.scribble(6.5, 1);  // (beside the one that is there: over it they would be one, VS.16)
  REQUIRE(s.invoke("edit.undo"));
  REQUIRE(s.invoke("edit.redo"));
  CHECK(s.strokes().size() == 2);
  REQUIRE(s.invoke("edit.undo"));
  s.scribble(6.5, 1);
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
  s.scribble(11, 2);  // (not over the first: they would be one, VS.16)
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

namespace {
// Every band the EQ may have has a stroke at beat 4: one more there makes room for itself, one anywhere else has room.
void allBands(Stage& s) {
  for (size_t i = 0; i < doc::kMaxBandsPerChain; ++i) {
    doc::BrushMask m(doc::EqBrush{kBeat, 0.02, 0.6, 2.0});
    m.moveTo(4.0 * kBeat, 40.0 * std::exp2(8.0 * static_cast<double>(i) / (doc::kMaxBandsPerChain - 1)));
    const auto made = doc::ops::paintStroke(*s.ctx.doc(), s.ctx.store().ids(), s.a, doc::fitBrush(m));
    REQUIRE(made.ok());
    REQUIRE(s.ctx.store().dispatch(made->command).ok());
  }
  s.d.advance(0.1);
}
}  // namespace

TEST_CASE("VS.49 brush tool: with all bands taken by strokes the next one is painted all the same, and the box at the pointer says what made room") {
  Stage s;
  s.settings(9.0, 30.0, 1.0);
  allBands(s);
  const auto bands = [&] { return doc::paintEq(*s.ctx.doc(), s.a)->bands.size(); };
  REQUIRE(bands() == doc::kMaxBandsPerChain);
  const size_t steps = s.steps();
  s.d.click(s.at(4, 15000));
  CHECK(s.steps() == steps + 1);
  CHECK(bands() <= doc::kMaxBandsPerChain);
  CHECK(s.told("two became one"));
  CHECK(s.ctx.status().find("to make room") != std::string::npos);
  REQUIRE(s.ctx.store().undo());
  CHECK(bands() == doc::kMaxBandsPerChain);
}

TEST_CASE("VS.49 brush tool: what is said of a stroke that waited never stands at the pointer of the next one, nor on another track") {
  Stage s;
  s.settings(9.0, 30.0, 1.0);
  allBands(s);
  const size_t steps = s.steps();
  constexpr const char* kWord = "two became one";
  // A dab that makes room for itself when its turn comes.
  const auto waits = [&] {
    s.brush().turnMs = 0.0;
    s.d.click(s.at(4, 15000));
    REQUIRE(s.brush().waiting() == 1);
    s.ctx.setStatus("");
  };
  const auto said = [&] { return s.ctx.status().find("to make room") != std::string::npos; };
  const auto back = [&](size_t more) {
    CHECK(s.steps() == steps + more);
    while (s.steps() > steps) REQUIRE(s.ctx.store().undo());
  };
  // It comes in while the next one is painted …
  waits();
  s.d.down(s.at(12, 1000));
  s.d.move(s.at(13, 1000));
  CHECK_FALSE(said());
  s.frames(0);
  REQUIRE(s.brush().painting());
  CHECK(said());
  CHECK_FALSE(s.told(kWord));
  s.d.up(s.at(13, 1000));
  CHECK_FALSE(s.told(kWord));
  s.frames(0);
  CHECK_FALSE(s.told(kWord));
  back(2);
  // … while the next one is painted already and waits behind it …
  waits();
  s.d.drag(s.at(12, 1000), s.at(13, 1000), 8);
  REQUIRE(s.brush().waiting() == 2);
  CHECK_FALSE(said());
  s.frames(1);
  CHECK(said());
  CHECK_FALSE(s.told(kWord));
  s.frames(0);
  CHECK_FALSE(s.told(kWord));
  back(2);
  // … while another track is drawn on …
  waits();
  s.w->drawOn(s.b, {});
  s.w->tools().setMode(PlotMode::EqBrush);  // (it takes the line in hand)
  REQUIRE(s.brush().target().track == s.b);
  REQUIRE(s.brush().waiting() == 1);
  s.d.move(s.at(12, 1000));  // (the pointer is over the picture again: there would be a box for it)
  s.frames(0);
  CHECK(said());
  CHECK_FALSE(s.told(kWord));
  s.w->drawOn(s.a, {});
  s.w->tools().setMode(PlotMode::EqBrush);
  REQUIRE(s.brush().target().track == s.a);
  back(1);
  // … and while nobody is at anything else: there it is said.
  waits();
  s.frames(0);
  CHECK(said());
  CHECK(s.told(kWord));
  back(1);

  // An eraser over nothing comes in with the press of the next one: that one took something.
  s.brush().turnMs = 0.0;
  s.d.click(Stage::centre(s.w->tools().find("erase")->rect()));
  s.d.drag(s.at(11, 200), s.at(14, 200), 8);
  REQUIRE(s.brush().waiting() == 1);
  s.d.down(s.at(3, 1000));
  CHECK(s.brush().waiting() == 0);
  CHECK(s.ctx.status().find("nothing that was painted is under it") != std::string::npos);
  s.d.move(s.at(5, 1000));
  s.d.up(s.at(5, 1000));
  CHECK_FALSE(s.told("Nothing is painted here"));
}

TEST_CASE("VS.49 brush tool: a stroke that had room when it was painted and has none when its turn comes: its word is not the next one's either") {
  Stage s;
  s.settings(9.0, 30.0, 1.0);
  std::vector<doc::ops::PaintBandEdit> lines(doc::kMaxBandsPerChain - 1);
  for (size_t i = 0; i < lines.size(); ++i) lines[i].hz = 100.0 * static_cast<double>(i + 1), lines[i].gainDb = -1.0;
  const auto made = doc::ops::paintBands(*s.ctx.doc(), s.ctx.store().ids(), s.a, lines, "EQ Lines");
  REQUIRE(made.ok());
  REQUIRE(s.ctx.store().dispatch(made->command).ok());
  s.d.advance(0.1);
  const size_t steps = s.steps();
  const std::string taken = "All " + std::to_string(doc::kMaxBandsPerChain) + " bands";
  s.brush().turnMs = 0.0;
  const auto kind = [&](bool dynamic) {  // (not with a click in the strip: that finishes what waits)
    PaintSettings p = s.w->tools().settings();
    p.dynamic = dynamic;
    s.w->tools().setSettings(p);
  };
  // The first one takes the last band, the second is of the other kind.
  const auto two = [&] {
    kind(false);
    s.d.drag(s.at(2, 1000), s.at(6, 1000), 8);
    kind(true);
    s.d.drag(s.at(2, 3000), s.at(6, 3000), 8);
    REQUIRE(s.brush().waiting() == 2);
    kind(false);
    s.ctx.setStatus("");
  };
  two();
  s.d.down(s.at(12, 1000));
  s.d.move(s.at(13, 1000));
  s.frames(0);
  REQUIRE(s.brush().painting());
  CHECK(s.ctx.status().find(taken) != std::string::npos);
  CHECK_FALSE(s.told(taken));
  s.d.up(s.at(13, 1000));
  s.frames(0);
  CHECK_FALSE(s.told(taken));
  CHECK(s.strokes().size() == 2);  // (the first and the third)
  while (s.steps() > steps) REQUIRE(s.ctx.store().undo());
  two();
  s.frames(0);
  CHECK(s.ctx.status().find(taken) != std::string::npos);
  CHECK(s.told(taken));
  CHECK(s.strokes().size() == 1);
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
  // Now none is free here, and what is there is of the other kind: nothing is painted, a line says why. Further on there is one.
  s.d.click(Stage::centre(s.w->tools().find("dynamic")->rect()));
  const std::string taken = "All " + std::to_string(doc::kMaxBandsPerChain) + " bands";
  s.d.down(s.at(4, 1000));
  CHECK_FALSE(s.brush().painting());
  CHECK(s.brush().preview() == nullptr);
  CHECK(s.ctx.status().find(taken) != std::string::npos);
  CHECK(s.told(taken));  // (VS.49: at the pointer too, as long as the button is down and after it …)
  s.d.move(s.at(5, 1000));
  CHECK(s.told(taken));
  s.d.up(s.at(5, 1000));
  CHECK(s.told(taken));
  s.d.move(s.at(5.1, 1000));
  CHECK(s.told(taken));
  s.d.move(s.at(8, 1000));  // … until it is elsewhere
  CHECK_FALSE(s.told(taken));
  s.d.click(Stage::centre(s.w->tools().find("static")->rect()));
  CHECK(s.steps() == steps);
  // Its own kind can be added to (VS.16), a place beside it can't: said when it is let go.
  const doc::PaintedStroke::Part part = s.strokes()[0].parts[0];
  const double was = part.db, at = 0.5 * static_cast<double>(s.strokes()[0].from + s.strokes()[0].to) / kBeat;
  const doc::PaintEq eq = *doc::paintEq(*s.ctx.doc(), s.a);
  const double hz = std::find_if(eq.bands.begin(), eq.bands.end(), [&](const doc::PaintBand& b) { return b.id == part.band; })->frequency.at(at * kBeat);
  s.d.click(s.at(at, hz));
  CHECK(s.steps() == ++steps);
  REQUIRE(s.strokes().size() == 1);
  CHECK(s.strokes()[0].db() < was - 4.0);
  s.ctx.setStatus("");
  s.d.click(s.at(at, hz < 1000.0 ? 12000.0 : 40.0));
  CHECK(s.steps() == steps);
  CHECK(s.ctx.status().find(taken) != std::string::npos);
  CHECK(s.told(taken));
  s.d.click(s.at(at, hz));  // (another press: it is about that one)
  CHECK_FALSE(s.told(taken));
  REQUIRE(s.ctx.store().undo());
  CHECK(s.steps() == steps);
  s.d.click(s.at(12, 1000));
  CHECK(s.steps() == ++steps);
  CHECK(s.strokes().size() == 2);
  s.d.click(s.at(12, 1000));
  CHECK(s.steps() == ++steps);
  CHECK(s.strokes().size() == 2);
  CHECK(s.strokes()[1].db() == doctest::Approx(-18.0).epsilon(0.04));  // (two bells of 9 dB have not quite the shape of one of 18)
  // Painted into the full stretch, from beside what is there: refused as a whole.
  s.d.down(s.at(8.8, 1000));
  REQUIRE(s.brush().painting());
  s.d.move(s.at(5, 1000));
  s.d.up(s.at(5, 1000));
  CHECK(s.brush().waiting() == 0);
  CHECK(s.brush().preview() == nullptr);
  CHECK(s.steps() == steps);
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
  // Held still, however long: nothing.
  was = columns();
  for (int i = 0; i < 20; ++i) s.d.move(s.at(14.5, 300)), s.d.step();
  CHECK(columns() == was);
  // Back over what is painted (VS.16: it adds up): what is under the brush, no more.
  for (int i = 1; i <= 40; ++i) s.d.move(s.at(14.5 - 0.1 * i, 300)), s.d.step();
  was = columns();
  for (int i = 1; i <= 10; ++i) s.d.move(s.at(10.5 - 0.1 * i, 300)), s.d.step();
  const double back = (columns() - was) / 10.0;
  CHECK(back > 0.0);
  CHECK(back < 2.0 * 40.0 + 0.1 * static_cast<double>(px) + 128.0);  // (a tile at each side)
  s.d.up(s.at(9.5, 300));
}

TEST_CASE("VS.16 brush tool: every pass adds, within a stroke and over what is there; the box at the pointer says how much is there") {
  Stage s;
  s.settings(1.0, 30.0, 1.0);
  const auto says = [&](Vec2 p) {
    s.d.move(p);
    std::string out;
    for (const PointerLine& l : s.w->print().pointerLines())
      if (l.text.find("painted") != std::string::npos) out += (out.empty() ? "" : "|") + l.text;
    return out;
  };
  const auto cut = [&](Vec2 p) {  // (its minus sign is not one that is read as a number)
    const std::string text = says(p);
    REQUIRE(text.starts_with("\xE2\x88\x92"));
    return -std::stod(text.substr(3));
  };
  CHECK(says(s.at(6, 500)).empty());
  size_t steps = s.steps();
  // To and fro three times in one stroke.
  s.d.down(s.at(3, 500));
  for (const double to : {9.0, 3.0, 9.0})
    for (int i = 1; i <= 12; ++i) s.d.move(s.at((to > 5.0 ? 3.0 : 9.0) + (to > 5.0 ? 0.5 : -0.5) * i, 500));
  s.d.up(s.at(9, 500));
  CHECK(s.steps() == ++steps);
  REQUIRE(s.strokes().size() == 1);
  CHECK(s.strokes()[0].db() == doctest::Approx(-3.0).epsilon(0.03));
  CHECK(says(s.at(6, 500)) == "\xE2\x88\x92" "3.0 dB painted");
  CHECK(says(s.at(14, 500)).empty());
  CHECK(says(s.at(6, 9000)).empty());
  // Again and again, each its own stroke and undo step, all of them one stroke in one band.
  for (int i = 4; i <= 8; ++i) {
    s.d.drag(s.at(3, 500), s.at(9, 500), 12);
    CHECK(s.steps() == ++steps);
    REQUIRE(s.strokes().size() == 1);
    CHECK(s.strokes()[0].db() == doctest::Approx(-i).epsilon(0.03));
  }
  CHECK(doc::paintEq(*s.ctx.doc(), s.a)->bands.size() == 1);
  CHECK(cut(s.at(6, 500)) == doctest::Approx(-8.0).epsilon(0.03));
  REQUIRE(s.ctx.undo());
  CHECK(s.strokes()[0].db() == doctest::Approx(-7.0).epsilon(0.03));
  // A boost takes some of it back; while its bands are worked out the box has both.
  s.settings(3.0, 30.0, 1.0, true);
  s.brush().turnMs = 0.0;
  s.d.down(s.at(3, 500));
  s.d.move(s.at(9, 500));
  s.d.up(s.at(9, 500));
  REQUIRE(s.brush().waiting() == 1);
  CHECK(cut(s.at(6, 500)) == doctest::Approx(-4.0).epsilon(0.05));
  s.frames(0);
  CHECK(cut(s.at(6, 500)) == doctest::Approx(-4.0).epsilon(0.05));
  // Until nothing is left: no stroke, no band.
  s.brush().turnMs = std::numeric_limits<double>::infinity();
  s.settings(4.0, 30.0, 1.0, true);
  s.d.drag(s.at(3, 500), s.at(9, 500), 12);
  CHECK(s.strokes().empty());
  CHECK(says(s.at(6, 500)).empty());
  const std::optional<doc::PaintEq> eq = doc::paintEq(*s.ctx.doc(), s.a);
  CHECK((!eq || eq->bands.empty()));
}

TEST_CASE("VS.16 brush tool: while it paints the box beside the brush says what is painted under the pointer, more with every pass") {
  Stage s;
  REQUIRE(s.d.enableGpu().ok());  // (the fonts, for its size)
  s.settings(1.0, 40.0, 1.0);
  const std::string minus = "\xE2\x88\x92";
  const auto box = [&] {
    std::string out;
    for (const PointerLine& l : s.w->print().pointerLines()) out += (out.empty() ? "" : "|") + l.text;
    return out;
  };
  // It is there, in the picture, and nothing of it under the brush.
  const auto beside = [&](Vec2 p) {
    const IRect b = s.w->print().pointerRect(), r = s.w->print().plotRect();
    REQUIRE_FALSE(b.empty());
    CHECK(intersect(b, r) == b);
    const float dx = std::max({static_cast<float>(b.x) - p.x, 0.0f, p.x - static_cast<float>(b.right())}), dy = std::max({static_cast<float>(b.y) - p.y, 0.0f, p.y - static_cast<float>(b.bottom())});
    CHECK(std::hypot(dx, dy) > 40.0f * s.d.tree().scale());
    CHECK(std::hypot(dx, dy) < 90.0f * s.d.tree().scale());
  };
  const auto go = [&](double from, double to, const std::string& all, int ends = -1) {  // it says that on the whole way, but for its `ends`
    for (int i = 1; i <= 12; ++i) {
      const Vec2 p = s.at(from + (to - from) * i / 12.0, 500);
      s.d.move(p);
      CAPTURE(i);
      if (i > ends && i < 12 - ends) CHECK(box() == all);
      else if (i == 12) CHECK(box() == minus + "2.0 dB");
      beside(p);
    }
  };
  s.d.down(s.at(3, 500));
  CHECK(box() == minus + "1.0 dB");  // (no names, no frequency: that alone)
  beside(s.at(3, 500));
  go(3, 9, minus + "1.0 dB");
  s.d.move(s.at(3, 500));
  CHECK(box() == minus + "2.0 dB");
  go(3, 9, minus + "3.0 dB", 1);  // (where it turned it was one time less: up to a beat from there)
  // Against the edges of the picture: on the side with room.
  for (const Vec2 p : {s.at(15.9, 500), s.at(12, 19000), s.at(0.1, 21), s.at(15.9, 19000)}) s.d.move(p), beside(p);
  // Esc: nothing is painted, and no box says so.
  s.d.press("Escape");
  CHECK(box().empty());
  CHECK(s.w->print().pointerRect().empty());
  s.d.up(s.at(9, 500));
  CHECK(s.strokes().empty());
  // Over what is there: both. A boost brings it back to nothing and beyond.
  s.settings(2.0, 40.0, 1.0);
  s.d.drag(s.at(2, 500), s.at(10, 500), 12);
  REQUIRE(s.strokes().size() == 1);
  s.settings(1.0, 40.0, 1.0, true);
  s.d.down(s.at(6, 500));
  CHECK(box() == minus + "1.0 dB");
  s.d.move(s.at(12, 500)), s.d.move(s.at(6, 500));
  CHECK(box() == "0.0 dB");
  s.d.move(s.at(12, 500)), s.d.move(s.at(6, 500));
  CHECK(box() == "+1.0 dB");
  s.d.up(s.at(6, 500));
  CHECK(box().find("+1.0 dB painted") != std::string::npos);  // … and goes on as the box of what is there
  CHECK(box().find("Hz") != std::string::npos);
  // A dynamic one: the most it does. Other gestures of the brush have no box.
  s.d.click(Stage::centre(s.w->tools().find("dynamic")->rect()));
  s.settings(1.5, 40.0, 1.0);
  s.d.down(s.at(6, 4000));
  CHECK(box() == "up to " + minus + "1.5 dB");
  s.d.up(s.at(6, 4000));
  s.d.down(s.at(12, 4000), PointerButton::Left, mod::kAlt);
  s.d.move(s.at(12.5, 4000), mod::kAlt);
  CHECK(box().empty());
  s.d.up(s.at(12.5, 4000), PointerButton::Left, mod::kAlt);
}

TEST_CASE("VS.16 brush tool: held still over a picture that goes on it paints on, each place once; where the song leaps back nothing is gone over") {
  Stage s;
  s.settings(1.0, 30.0, 1.0);
  const double perTick = s.w->print().plotRect().w / (16.0 * kBeat);
  const Vec2 p = s.at(4, 500);
  const auto view = [&](double beat) {
    s.w->print().setTimeView(beat * kBeat, perTick);
    s.d.move(p);
  };
  const auto db = [&](double beat) {
    double sum = 0.0;
    const std::optional<doc::PaintEq> eq = doc::paintEq(*s.ctx.doc(), s.a);
    REQUIRE(eq);
    for (const doc::PaintedStroke& k : doc::paintedStrokes(*eq)) sum += doc::strokeDb(*eq, k, beat * kBeat, 500.0);
    return sum;
  };
  const size_t steps = s.steps();
  s.d.down(p);
  REQUIRE(s.brush().painting());
  for (int i = 1; i <= 120; ++i) view(0.05 * i - (i % 10 == 0 ? 0.01 : 0.0));  // (a clock that is not quite even)
  // The loop begins again: the picture glides back, and goes on.
  for (int i = 1; i <= 8; ++i) view(6.0 - 6.0 * (i / 8.0) * (i / 8.0) * (3.0 - 2.0 * (i / 8.0)));
  CHECK(s.brush().painting());
  for (int i = 1; i <= 40; ++i) view(0.05 * i);
  s.d.up(p);
  CHECK(s.steps() == steps + 1);
  CHECK(db(5.0) == doctest::Approx(-2.0).epsilon(0.1));
  CHECK(db(7.5) == doctest::Approx(-1.0).epsilon(0.15));
  CHECK(db(9.5) == doctest::Approx(-1.0).epsilon(0.15));
  // A leap at once, and on: from the fourth beat to the twelfth, nothing between.
  REQUIRE(s.ctx.store().undo());
  view(0.0);
  s.d.down(p);
  for (int i = 1; i <= 20; ++i) view(0.05 * i);
  for (int i = 0; i <= 20; ++i) view(8.0 + 0.05 * i);
  s.d.up(p);
  CHECK(s.steps() == steps + 1);
  CHECK(db(4.5) == doctest::Approx(-1.0).epsilon(0.1));
  CHECK(std::fabs(db(8.5)) < 0.15);
  CHECK(db(12.5) == doctest::Approx(-1.0).epsilon(0.1));
}

// (Turned, the pointer may come off the land with the button held, and on to it again anywhere: the view says leave() then.)
TEST_CASE("VS.16 brush tool: come back to the land in another place, time or pitch, it paints nothing between; in the same place it goes on") {
  Stage s;
  s.settings(1.0, 20.0, 1.0);
  const auto db = [&](double beat, double hz) {
    double sum = 0.0;
    const std::optional<doc::PaintEq> eq = doc::paintEq(*s.ctx.doc(), s.a);
    REQUIRE(eq);
    for (const doc::PaintedStroke& k : doc::paintedStrokes(*eq)) sum += doc::strokeDb(*eq, k, beat * kBeat, hz);
    return sum;
  };
  const auto go = [&](double from, double to, double hz) {
    for (int i = 1; i <= 8; ++i) s.d.move(s.at(from + (to - from) * i / 8.0, hz));
  };
  const auto paint = [&](double beat, double hz) {  // from beat 3 to 8 at 200 Hz, and from (beat, hz) on to beat 13
    s.d.down(s.at(3, 200));
    go(3, 8, 200);
    s.brush().leave();
    REQUIRE(s.brush().painting());
    s.d.move(s.at(beat, hz));
    go(beat, 13, hz);
    s.d.up(s.at(13, hz));
  };
  const size_t steps = s.steps();
  SUBCASE("at another pitch") {
    paint(8.0, 5000.0);
    CHECK(db(5.0, 200.0) == doctest::Approx(-1.0).epsilon(0.15));
    CHECK(db(10.5, 5000.0) == doctest::Approx(-1.0).epsilon(0.15));
    for (const double hz : {600.0, 1000.0, 1700.0}) CHECK(std::fabs(db(8.0, hz)) < 0.1);
  }
  SUBCASE("at another time") {
    paint(11.0, 200.0);
    CHECK(db(5.0, 200.0) == doctest::Approx(-1.0).epsilon(0.15));
    CHECK(db(12.0, 200.0) == doctest::Approx(-1.0).epsilon(0.15));
    CHECK(std::fabs(db(9.5, 200.0)) < 0.1);
  }
  SUBCASE("in the same place") {
    paint(8.05, 201.0);
    for (const double beat : {5.0, 8.0, 10.5}) CHECK(db(beat, 200.0) == doctest::Approx(-1.0).epsilon(0.15));
  }
  CHECK(s.steps() == steps + 1);
}

TEST_CASE("VS.16 brush tool: painted fast in one place, the strokes come in one after the other and add up; the newest can be taken back") {
  Stage s;
  s.settings(1.0, 30.0, 1.0);
  s.brush().turnMs = 0.0;
  const size_t steps = s.steps();
  const auto stroke = [&](double from, double to) {
    s.d.down(s.at(from, 500));
    s.d.move(s.at(to, 500));
    s.d.up(s.at(to, 500));
  };
  for (int i = 0; i < 6; ++i) stroke(i % 2 == 0 ? 3.0 : 9.0, i % 2 == 0 ? 9.0 : 3.0);
  REQUIRE(s.brush().waiting() == 6);
  CHECK(s.steps() == steps);
  // One after the other, each fitted to what those before it made.
  for (size_t left = 6; left-- > 1;) {
    s.frames(left);
    REQUIRE(s.brush().waiting() == left);
    CHECK(s.steps() == steps + 6 - left);
    REQUIRE(s.strokes().size() == 1);
    CHECK(s.strokes()[0].db() == doctest::Approx(-static_cast<double>(6 - left)).epsilon(0.03));
  }
  s.d.press({'z', mod::kCtrl});  // the sixth: it never comes in
  CHECK(s.brush().waiting() == 0);
  s.d.advance(0.1);
  CHECK(s.strokes()[0].db() == doctest::Approx(-5.0).epsilon(0.03));
  // The one before it goes while others wait on it: they are fitted to what is left.
  stroke(3.0, 9.0), stroke(9.0, 3.0);
  s.d.advance(0.016), s.d.advance(0.016);
  REQUIRE(s.brush().waiting() == 2);
  s.brush().finish();
  CHECK(s.strokes()[0].db() == doctest::Approx(-7.0).epsilon(0.03));
  CHECK(s.steps() == steps + 7);
}

TEST_CASE("VS.16 brush tool: a dynamic stroke makes nothing good that static ones left over: it is where it was painted, whatever they were") {
  Stage s;
  s.settings(3.0, 40.0, 1.0);
  s.scribble(0.5, 14.0, 40);
  REQUIRE(!s.strokes().empty());
  const auto kinds = [&](bool dynamic) {
    size_t n = 0;
    for (const doc::PaintedStroke& k : s.strokes()) n += k.threshold().has_value() == dynamic ? 1 : 0;
    return n;
  };
  REQUIRE(kinds(true) == 0);
  PaintSettings p = s.w->tools().settings();
  p.dynamic = true, p.strength = 1.0;
  s.w->tools().setSettings(p);
  s.d.drag(s.at(5, 12000), s.at(10, 12000), 12);
  CHECK(kinds(true) == 1);
  const std::optional<doc::PaintEq> eq = doc::paintEq(*s.ctx.doc(), s.a);
  REQUIRE(eq);
  double there = 0.0, elsewhere = 0.0;
  for (const doc::PaintedStroke& k : s.strokes()) {
    if (!k.threshold()) continue;
    for (double beat = 0.0; beat <= 16.0; beat += 0.25) {
      there = std::max(there, std::fabs(doc::strokeDb(*eq, k, beat * kBeat, 12000.0)));
      for (double hz = 40.0; hz < 4000.0; hz *= 1.1) elsewhere = std::max(elsewhere, std::fabs(doc::strokeDb(*eq, k, beat * kBeat, hz)));
    }
  }
  CHECK(there == doctest::Approx(1.0).epsilon(0.1));
  CHECK(elsewhere < 0.25);
}

TEST_CASE("VS.16 brush tool: played at once after painting, a stroke is found as well as with all the time") {
  Stage s;
  REQUIRE(s.keys.bind("global", "Space", "transport.playStop").ok());
  s.d.tree().setKeymap(&s.ctx.actions(), &s.keys);
  s.settings(3.0, 28.0, 1.0);
  s.scribble(1.0, 12.0, 40);
  const std::vector<doc::PaintedStroke> well = s.strokes();
  REQUIRE(!well.empty());
  REQUIRE(s.ctx.undo());
  s.brush().turnMs = s.brush().finishMs = 0.0;
  s.scribble(1.0, 12.0, 40);
  REQUIRE(s.brush().waiting() == 1);
  for (int i = 0; i < 2; ++i) {  // it plays, and stops
    s.d.press("Space");
    CHECK(s.transport.playhead().playing == (i == 0));
    CHECK(s.brush().waiting() == 1);
  }
  s.frames(0);
  const std::vector<doc::PaintedStroke> now = s.strokes();
  REQUIRE(now.size() == well.size());
  for (size_t i = 0; i < now.size(); ++i) {
    REQUIRE(now[i].parts.size() == well[i].parts.size());
    for (size_t k = 0; k < now[i].parts.size(); ++k) CHECK(now[i].parts[k].db == doctest::Approx(well[i].parts[k].db).epsilon(1e-9));
  }
}

TEST_CASE("VS.16 brush tool: a thin brush in a hand that trembles gives one pass; 6 px back and forth are more") {
  for (const double size : {4.0, 8.0, 28.0}) {
    CAPTURE(size);
    std::mt19937 rng(7);
    const auto any = [&](double a, double b) { return a + (b - a) * (static_cast<double>(rng()) / 4294967295.0); };
    Stage s;
    s.settings(1.0, size, 1.0);
    const Vec2 p = s.at(8, 1000);
    s.d.down(p);
    double x = 0.0, y = 0.0;
    for (int i = 0; i < 300; ++i) {  // each 1 to 2 px from the one before
      double dx = 0.0, dy = 0.0;
      do {
        const double way = any(1.0, 2.0), to = any(0.0, 6.2832);
        dx = way * std::cos(to), dy = way * std::sin(to);
      } while (std::hypot(x + dx, y + dy) > 2.9);
      x += dx, y += dy;
      s.d.move({p.x + static_cast<float>(x), p.y + static_cast<float>(y)});
    }
    s.d.up(p);
    REQUIRE(s.strokes().size() == 1);
    CHECK(s.strokes()[0].db() == doctest::Approx(-1.0).epsilon(0.1));
    // The same place gone over in earnest.
    const float far = static_cast<float>(std::max(16.0, 2.2 * size));
    s.d.down(s.at(3, 1000));
    for (int i = 1; i <= 8; ++i) s.d.move({s.at(3, 1000).x + (i % 2 == 1 ? far : 0.0f), p.y});
    s.d.up(s.at(3, 1000));
    REQUIRE(s.strokes().size() == 2);
    CHECK(s.strokes()[0].db() < -4.0);
  }
}

// (Until VS.49 all strokes together ended at 24 dB: the second one was weaker, the slider stopped, and from there on painting did nothing.)
TEST_CASE("VS.49 brush tool: strokes over each other add up without end; a moved one is as strong as it was, the selected one as strong as the slider says") {
  Stage s;
  ToolStrip& strip = s.w->tools();
  s.settings(24.0, 28.0, 1.0, true);
  const auto sum = [&](double beat) {
    const doc::PaintEq eq = *doc::paintEq(*s.ctx.doc(), s.a);
    double db = 0.0;
    for (const doc::PaintedStroke& k : s.strokes()) db += doc::strokeDb(eq, k, beat * kBeat, 1000.0);
    return db;
  };
  for (int pass = 1; pass <= 4; ++pass) {
    const size_t steps = s.steps();
    s.d.drag(s.at(1, 1000), s.at(5, 1000), 12);
    CHECK(s.steps() == steps + 1);
    CHECK(sum(3.0) == doctest::Approx(24.0 * pass).epsilon(0.04));
  }
  for (int pass = 0; pass < 4; ++pass) REQUIRE(s.ctx.store().undo());
  // Moved onto another.
  s.settings(16.0, 28.0, 1.0, true);
  s.d.drag(s.at(1, 1000), s.at(5, 1000), 12);
  s.d.drag(s.at(9, 1000), s.at(13, 1000), 12);
  REQUIRE(s.strokes().size() == 2);
  const size_t steps = s.steps();
  s.d.drag(s.at(11, 1000), s.at(3.1, 1000), 8, mod::kCtrl);
  CHECK(s.steps() == steps + 1);
  CHECK(sum(3.0) == doctest::Approx(32.0).epsilon(0.04));
  // It is selected: the slider is all of its dB.
  auto* whole = dynamic_cast<Fader*>(strip.find("strength"));
  REQUIRE(whole != nullptr);
  REQUIRE(s.brush().selected() != nullptr);
  const doc::DeviceId band = s.brush().selected()->parts.front().band;
  const Vec2 thumb = Stage::centre(whole->thumbRect());
  s.d.drag(thumb, {thumb.x + 300.0f, thumb.y}, 4);
  double is = 0.0;
  for (const doc::PaintedStroke& k : s.strokes())
    if (k.parts.front().band == band) is = k.db();
  CHECK(is == doctest::Approx(24.0).epsilon(0.001));
  CHECK(strip.settings().strength == doctest::Approx(is).epsilon(0.01));
  CHECK(sum(3.0) == doctest::Approx(40.0).epsilon(0.04));
  CHECK(s.steps() == steps + 2);
}

TEST_CASE("VS.49 brush tool: over a band that somebody made steeper on the EQ's panel it paints as anywhere else") {
  Stage s;
  s.settings(16.0, 28.0, 1.0, true);
  s.d.drag(s.at(1, 1000), s.at(9, 1000), 12);
  REQUIRE(s.strokes().size() == 1);
  const auto stages = doc::ops::setBandStages(*s.ctx.doc(), s.strokes()[0].parts[0].band, 2);
  REQUIRE(stages.ok());
  REQUIRE(s.ctx.store().dispatch(stages->command).ok());
  const size_t steps = s.steps();
  s.d.drag(s.at(3, 1000), s.at(6, 1000), 12);
  CHECK(s.steps() == steps + 1);
  const doc::PaintEq eq = *doc::paintEq(*s.ctx.doc(), s.a);
  double most = 0.0;
  for (const doc::PaintBand& b : eq.bands)
    if (b.stages == 1) most = std::max(most, b.gain.at(4.5 * kBeat));
  CHECK(most == doctest::Approx(16.0).epsilon(0.04));  // (a stroke of its own: his is as he set it)
}

TEST_CASE("VS.49 brush tool: whatever comes to nothing says why at the pointer; the weakest stroke does not; on a frozen track the brush is out of the hand and says so itself") {
  Stage s;
  s.settings(6.0, 28.0, 1.0);
  REQUIRE(s.ctx.store().dispatch(doc::SetTrackFrozen{s.a, true}).ok());
  const Widget* const tool = s.w->tools().find("eq-brush");
  REQUIRE(tool != nullptr);
  CHECK(s.w->tools().mode() == PlotMode::Find);
  CHECK_FALSE(tool->enabled());
  CHECK(std::string(tool->info().body).find("frozen") != std::string::npos);
  const doc::Snapshot frozen = s.ctx.doc();
  s.d.drag(s.at(3, 1000), s.at(5, 1000), 4);
  CHECK(s.ctx.doc() == frozen);
  REQUIRE(s.ctx.store().dispatch(doc::SetTrackFrozen{s.a, false}).ok());
  CHECK(tool->enabled());
  s.w->tools().setMode(PlotMode::EqBrush);
  REQUIRE(s.w->print().tool() == &s.brush());
  s.settings(0.1, 28.0, 1.0);
  size_t steps = s.steps();
  s.d.click(s.at(6, 1000));
  CHECK(s.steps() == steps + 1);  // (the weakest that the strip has is painted: what comes to nothing is less than 0.05 dB)
  CHECK_FALSE(s.told("Too weak"));
  REQUIRE(s.ctx.store().undo());
  s.settings(6.0, 28.0, 1.0);
  s.d.drag(s.at(1, 1000), s.at(3, 1000), 8);
  CHECK_FALSE(s.told("Too weak"));
  steps = s.steps();
  s.d.click(Stage::centre(s.w->tools().find("erase")->rect()));
  s.d.drag(s.at(9, 200), s.at(12, 200), 8);
  CHECK(s.steps() == steps);
  CHECK(s.told("Nothing is painted here"));
  // Esc puts it away.
  s.d.press({key::kEscape, mod::kNone});
  CHECK(s.strokes().size() == 1);
}

TEST_CASE("VS.16 brush tool: the strip's strength is one pass's, a selected stroke's all of it; it is there again the next time") {
  Stage s;
  ToolStrip& strip = s.w->tools();
  auto *pass = dynamic_cast<Fader*>(strip.find("strength-pass")), *whole = dynamic_cast<Fader*>(strip.find("strength"));
  auto* name = dynamic_cast<Label*>(strip.find("strength-name"));
  REQUIRE(pass != nullptr);
  REQUIRE(whole != nullptr);
  REQUIRE(name != nullptr);
  CHECK(pass->visible());
  CHECK_FALSE(whole->visible());
  CHECK(name->text() == "Per pass");
  // Turned by its slider: from a tenth of a dB to 24, most of the way for small ones. No edit.
  const size_t steps = s.steps();
  const auto to = [&](float px) {
    const Vec2 thumb = Stage::centre(pass->thumbRect());
    s.d.drag(thumb, {thumb.x + px, thumb.y}, 4);
    return strip.settings().strength;
  };
  CHECK(to(-300.0f) == doctest::Approx(0.1));
  CHECK(to(300.0f) == doctest::Approx(24.0));
  CHECK(to(-0.5f * static_cast<float>(pass->rect().w)) < 3.0);
  CHECK(s.steps() == steps);
  s.settings(0.5, 30.0, 1.0);
  CHECK(pass->value() > 0.2);  // (a fifth of the way and more, for a fiftieth of the dB)
  for (int i = 0; i < 4; ++i) s.d.drag(s.at(3, 500), s.at(9, 500), 12);
  REQUIRE(s.strokes().size() == 1);
  // Selected: all of its dB; that turned is the stroke's, not the brush's.
  s.d.click(s.at(6, 500), mod::kCtrl);
  REQUIRE(s.brush().selected() != nullptr);
  CHECK(whole->visible());
  CHECK_FALSE(pass->visible());
  CHECK(name->text() == "Strength");
  CHECK(strip.settings().strength == doctest::Approx(2.0).epsilon(0.05));
  CHECK(s.brush().perPass() == 0.5);
  const Vec2 thumb = Stage::centre(whole->thumbRect());
  s.d.drag(thumb, {thumb.x + 300.0f, thumb.y}, 4);
  CHECK(s.strokes()[0].db() == doctest::Approx(-24.0).epsilon(1e-3));
  CHECK(s.steps() == steps + 5);
  s.d.press({key::kEscape, mod::kNone});
  CHECK(s.brush().selected() == nullptr);
  CHECK(name->text() == "Per pass");
  CHECK(strip.settings().strength == 0.5);
  // Painting puts the selection away, and paints with a pass's strength.
  REQUIRE(s.ctx.undo());
  s.d.click(s.at(6, 500), mod::kCtrl);
  REQUIRE(s.brush().selected() != nullptr);
  s.d.drag(s.at(3, 500), s.at(9, 500), 12);
  CHECK(s.brush().selected() == nullptr);
  CHECK(s.strokes()[0].db() == doctest::Approx(-2.5).epsilon(0.04));
  // Another tool has its own; the window opened again has this one's.
  strip.setMode(PlotMode::EqLine);
  CHECK(strip.settings().strength == 6.0);
  CHECK(whole->visible());
  strip.setMode(PlotMode::EqBrush);
  CHECK(strip.settings().strength == 0.5);
  s.d.click(s.at(6, 500), mod::kCtrl);  // (closed with one selected: still the pass's)
  REQUIRE(s.brush().selected() != nullptr);
  toggleVisualizer(*s.from, s.ctx);
  s.d.advance(0.1);
  CHECK(static_cast<double>(s.ctx.viewPrefs().visualizerBrushDb) == 0.5);
  CHECK(static_cast<double>(s.ctx.viewPrefs().visualizerLineDb) == 6.0);
  toggleVisualizer(*s.from, s.ctx);
  VisualizerWindow* again = findVisualizer(*s.from);
  REQUIRE(again != nullptr);
  s.d.tree().layoutNow();
  again->tools().setMode(PlotMode::EqBrush);
  CHECK(again->tools().settings().strength == 0.5);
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

TEST_CASE("VS.27: the EQs of a track are worked out once per document, and are those of that document") {
  Stage s;
  const auto fresh = [&] {
    for (const doc::TrackId t : {s.a, s.b, s.ctx.doc()->master->id}) {
      const std::vector<doc::PaintEq>& eqs = s.ctx.paintEqs(t);
      const std::vector<doc::PaintEq> now = doc::paintEqs(*s.ctx.doc(), t);
      CHECK(eqs == now);
      REQUIRE(eqs.size() == now.size());
      for (size_t i = 0; i < now.size(); ++i) CHECK(eqs[i].id == now[i].id);
      CHECK(&s.ctx.paintEqs(t) == &eqs);
      const doc::PaintEq* e = s.ctx.paintEq(t);
      CHECK((e != nullptr ? e->id : doc::DeviceId{}) == doc::paintEqOf(*s.ctx.doc(), t));
    }
  };
  fresh();
  s.settings(6.0, 24.0, 1.0);
  s.d.drag(s.at(1, 300), s.at(2, 900));
  fresh();
  s.d.drag(s.at(6, 300), s.at(7, 900));
  fresh();
  const doc::DeviceId eq = s.ctx.paintEq(s.a)->id;
  REQUIRE(s.ctx.store().dispatch(doc::SetDeviceActive{eq, false}).ok());
  fresh();
  CHECK(s.ctx.paintEq(s.a) == nullptr);
  CHECK(s.ctx.paintEq({s.a, eq}) != nullptr);
  while (s.ctx.store().undo()) fresh();
  CHECK(s.ctx.paintEq(s.a) == nullptr);
  CHECK(s.ctx.paintEq(doc::PaintTarget{}) == nullptr);
  s.ctx.newProject();
  CHECK(s.ctx.paintEqs(s.a).empty());  // (that track is gone)
}

TEST_CASE("VS.27: the EQs of the document before are kept as well, and those of any other project are read") {
  Stage s;
  s.settings(6.0, 24.0, 1.0);
  s.d.drag(s.at(1, 300), s.at(2, 900));
  const doc::Snapshot one = s.ctx.doc();
  const std::shared_ptr<const doc::TrackEqs> of = s.ctx.trackEqs(*one, s.a);
  CHECK(&of->eqs == &s.ctx.paintEqs(s.a));
  REQUIRE(of->eqs.size() == 1);
  const auto home = s.ctx.paintHome(s.a);
  REQUIRE(home.has_value());
  CHECK(home->eq == of->eqs[0]);
  CHECK(home->joins.empty());
  CHECK_FALSE(s.ctx.paintHome(s.b).has_value());
  CHECK_FALSE(s.ctx.paintHome(doc::PaintTarget{}).has_value());
  REQUIRE(s.ctx.store().dispatch(doc::SetDeviceActive{of->eqs[0].id, false}).ok());
  const std::shared_ptr<const doc::TrackEqs> now = s.ctx.trackEqs(*s.ctx.doc(), s.a);
  CHECK(now != of);
  CHECK_FALSE(now->eqs.at(0).active);
  const auto reads = [](auto&& ask) {
    const uint64_t from = doc::paintEqReads();
    ask();
    return doc::paintEqReads() - from;
  };
  CHECK(reads([&] { CHECK(s.ctx.trackEqs(*one, s.a) == of); }) == 0);
  // Neither of the two: right, and not kept.
  const doc::Project other = *one;
  for (int i = 0; i < 2; ++i) CHECK(reads([&] { CHECK(s.ctx.trackEqs(other, s.a)->eqs == of->eqs); }) == 1);
  CHECK(reads([&] { CHECK(s.ctx.trackEqs(*s.ctx.doc(), s.a) == now); }) == 0);
  // Back to the one before: that is there.
  CHECK(reads([&] {
    REQUIRE(s.ctx.store().undo());
    s.d.advance(0.1);
    CHECK(s.ctx.trackEqs(*s.ctx.doc(), s.a) == of);
  }) == 0);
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

TEST_CASE("VS.16 brush tool: an edit or a save never waits long for a stroke that is still being worked out") {
  Stage s;
  s.settings(3.0, 40.0, 1.0);
  s.brush().turnMs = 0.0;
  const size_t steps = s.steps();
  const auto wild = [&](int seed) {  // all over the picture, thirty ways
    s.d.down(s.at(0.5, 100));
    for (int i = 1; i <= 30; ++i) s.d.move(s.at(0.5 + 15.0 * (((i * 7 + seed) % 11) / 11.0), 60.0 * std::exp2(((i * 5 + seed) % 9) * 0.85)));
    s.d.up(s.at(8, 500));
  };
  const auto most = [&] {
    double out = 0.0;
    for (const doc::PaintedStroke& k : s.strokes()) out = std::max(out, std::fabs(k.db()));
    return out;
  };
  // As found with all the time it takes, and in no time at all.
  s.brush().finishMs = std::numeric_limits<double>::infinity();
  wild(0);
  REQUIRE(s.brush().waiting() == 1);
  s.brush().finish();
  REQUIRE(s.strokes().size() == 1);
  const double well = most();
  REQUIRE(s.ctx.undo());
  s.brush().finishMs = 0.0;
  double longest = 1e9;
  for (int i = 0; i < 3; ++i) {
    wild(0);
    REQUIRE(s.brush().waiting() == 1);
    const auto t0 = std::chrono::steady_clock::now();
    (void)s.ctx.store().dispatch(doc::RenameTrack{s.b, "Bass " + std::to_string(i)});  // (any edit)
    longest = std::min(longest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    CHECK(s.brush().waiting() == 0);
    REQUIRE(s.strokes().size() == 1);
    CHECK(most() == doctest::Approx(well).epsilon(0.25));
    CHECK(s.steps() == steps + 2);  // the stroke, then the name
    REQUIRE(s.ctx.undo());
    REQUIRE(s.ctx.undo());
  }
  MESSAGE("a scribble over the whole picture, for an edit that cannot wait: " << longest << " ms");
#if PQ_OPTIMIZED
  CHECK(longest < 100.0);  // (50 on a machine with nothing else to do)
#endif
  // Several of them painted faster than they are found: more of them are found by fewer moments and bells, not in more time.
  for (const int n : {2, 3, 5}) {
    double all = 1e9;
    for (int round = 0; round < 3; ++round) {
      for (int k = 0; k < n; ++k) wild(k);
      REQUIRE(s.brush().waiting() == static_cast<size_t>(n));
      const auto t0 = std::chrono::steady_clock::now();
      (void)s.ctx.store().dispatch(doc::RenameTrack{s.b, "Bass " + std::to_string(10 * n + round)});
      all = std::min(all, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
      CHECK(s.brush().waiting() == 0);
      CHECK(s.steps() == steps + n + 1);  // each its own step, then the name
      for (int k = 0; k <= n; ++k) REQUIRE(s.ctx.undo());
    }
    MESSAGE(n << " scribbles over the whole picture, for an edit that cannot wait: " << all << " ms");
#if PQ_OPTIMIZED
    CHECK(all < 100.0);  // (50 on a machine with nothing else to do)
#endif
  }
  // Eight seconds of it over a picture that goes on: no event and no frame waits, nor what comes after.
  double event = 0.0, after = 1e9;
  const double perTick = s.w->print().plotRect().w / (16.0 * kBeat);
  const auto timed = [](auto&& f) {
    const auto t0 = std::chrono::steady_clock::now();
    f();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  };
  std::vector<double> events;
  for (int round = 0; round < 3; ++round) {
    s.w->print().setTimeView(0.0, perTick);
    s.d.down(s.at(8, 300));
    for (int i = 1; i <= 480; ++i) {
      const double t = i / 60.0;
      s.w->print().setTimeView(1.5 * t * kBeat, perTick);
      const Vec2 p = {s.at(8.0 + 4.0 * std::sin(2.3 * t), 1000).x, s.at(8, 300.0 * std::exp2(2.5 * std::sin(3.1 * t) + 0.4 * std::sin(17.0 * t))).y};
      events.push_back(timed([&] { s.d.move(p); }));
    }
    CHECK(s.brush().painting());
    s.d.up(s.at(8, 300));
    REQUIRE(s.brush().waiting() == 1);
    after = std::min(after, timed([&] { (void)s.ctx.store().dispatch(doc::RenameTrack{s.b, "Bass " + std::to_string(round)}); }));
    CHECK(s.brush().waiting() == 0);
    REQUIRE(s.strokes().size() == 1);
    REQUIRE(s.ctx.undoEdit());  // (the edits: Ctrl+Z would first take the view back)
    REQUIRE(s.ctx.undoEdit());
  }
  std::sort(events.begin(), events.end());
  event = events[events.size() * 99 / 100];
  MESSAGE("eight seconds of scribble over a picture that goes on: an event " << events[events.size() / 2] << " ms, 99 of 100 within " << event << " ms; an edit that cannot wait: " << after << " ms");
#if PQ_OPTIMIZED
  CHECK(event < 16.0);
  CHECK(after < 100.0);
#endif
}

// VS.27: the same work on another thread (ViewContext::backgroundEdits).
namespace {

struct Away : Stage {
  explicit Away(bool away = true) {
    ctx.setBackgroundEdits(away);
    brush().turnMs = away ? EqBrushTool::kTurnMs : std::numeric_limits<double>::infinity();
    brush().finishMs = std::numeric_limits<double>::infinity();  // (found as well as they can be, also when somebody waits)
  }
  // Frames of real time until only so many wait.
  bool arrive(size_t left = 0, double seconds = 60.0) {
    const auto since = std::chrono::steady_clock::now();
    while (brush().waiting() > left && std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count() < seconds) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      d.advance(0.016);
    }
    return brush().waiting() <= left;
  }
  // What `paint` lets go of waits, however fast the other thread is: nothing goes in while a gesture is open. (An empty one
  // leaves nothing behind.)
  template <class F>
  void held(F&& paint) {
    REQUIRE(ctx.store().beginGesture("Held").ok());
    paint();
    REQUIRE(ctx.store().cancelGesture().ok());
  }
  void dynamic(bool on) {
    PaintSettings p = w->tools().settings();
    p.dynamic = on;
    w->tools().setSettings(p);
  }
};
// Everything the user has: the project with its ids, and what can be undone.
void same(Stage& x, Stage& y) {
  CHECK(*x.ctx.doc() == *y.ctx.doc());
  CHECK(x.ctx.store().ids().peek() == y.ctx.store().ids().peek());
  const auto& a = x.ctx.store().history();
  const auto& b = y.ctx.store().history();
  REQUIRE(a.cursor() == b.cursor());
  for (size_t i = 0; i < a.cursor(); ++i) CHECK(a.entries()[i].label == b.entries()[i].label);
}

}  // namespace

TEST_CASE("VS.27 brush tool: strokes made on another thread are those made here, to the last id") {
  const auto lib = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
  REQUIRE(lib.ok());
  Away x(true), y(false);
  for (Stage* s : {static_cast<Stage*>(&x), static_cast<Stage*>(&y)}) s->ctx.setDeviceLibrary(lib->get());
  const auto both = [&](auto&& paint) {
    paint(x);
    CHECK(x.brush().preview() != nullptr);
    CHECK(x.brush().waiting() == 1);
    REQUIRE(x.arrive());
    paint(y);
    REQUIRE(y.brush().waiting() == 0);
    same(x, y);
    CHECK(x.brush().preview() == nullptr);
    // What was made there too: the plan of this very document.
    const auto plan = x.ctx.cablePlan();
    REQUIRE(plan != nullptr);
    CHECK(plan->wireStates() == doc::wireStates(*x.ctx.doc(), **lib));
  };
  both([](Stage& s) { s.settings(6.0, 24.0, 1.0), s.d.drag(s.at(1, 300), s.at(2, 900)); });     // a new EQ
  both([](Stage& s) { s.settings(9.0, 30.0, 0.4, true), s.scribble(4, 5, 5); });
  both([](Stage& s) { s.settings(6.0, 24.0, 1.0), s.d.drag(s.at(12, 300), s.at(13, 900)); });   // into a band that is there
  CHECK(x.strokes().size() == 3);
  for (int i = 0; i < 3; ++i) both([](Stage& s) { s.settings(3.0, 24.0, 1.0), s.d.drag(s.at(12, 300), s.at(13, 900)); });  // over it, with what each left over
  CHECK(x.strokes().size() == 3);
  // The eraser's work too: over a part of one, and across all there is.
  const auto rub = [&](bool on) {
    for (Stage* s : {static_cast<Stage*>(&x), static_cast<Stage*>(&y)}) {
      PaintSettings p = s->w->tools().settings();
      p.erase = on, p.rub = 1.0, p.size = 34.0, p.softness = 0.6;
      s->w->tools().setSettings(p);
    }
  };
  rub(true);
  const size_t steps = x.steps();
  both([](Stage& s) { s.d.drag(s.at(1.4, 400), s.at(1.8, 1200)); });
  both([](Stage& s) { s.d.drag(s.at(0.5, 350), s.at(15, 350)); });
  CHECK(x.steps() == steps + 2);
  rub(false);
  REQUIRE(x.ctx.store().undo());
  REQUIRE(y.ctx.store().undo());
  same(x, y);
  x.ctx.setDeviceLibrary(nullptr), y.ctx.setDeviceLibrary(nullptr);
}

TEST_CASE("VS.27 brush tool: with a circuit on the screen the stroke brings that one's lowering of the new document along") {
  const auto lib = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
  REQUIRE(lib.ok());
  Away x(true);
  x.ctx.setDeviceLibrary(lib->get());
  x.settings(6.0, 24.0, 1.0);
  CHECK(x.ctx.viewLoweringShown() == nullptr);
  const auto fresh = [&](const doc::Project& p, const std::shared_ptr<const doc::LoweredProject>& got) {
    const auto want = doc::lower(p, doc::viewLowerOptions(lib->get()));
    REQUIRE(want.ok());
    REQUIRE(got != nullptr);
    CHECK(got->trackIds == want->trackIds);
    CHECK(got->wires == want->wires);
    CHECK(got->params.size() == want->params.size());
    REQUIRE(got->patches.size() == want->patches.size());
    for (size_t i = 0; i < want->patches.size(); ++i) CHECK(got->patches[i]->patch == want->patches[i]->patch);
  };
  // By hand, without the window: nothing of it for nobody.
  auto stroke = std::make_shared<GrowingStroke>(doc::EqBrush{kBeat, 0.5, 1.0, -9.0});
  stroke->mask.moveTo(4.0 * kBeat, 500.0), stroke->mask.moveTo(6.0 * kBeat, 900.0);
  StrokeJob job{x.ctx.doc(), x.ctx.store().ids(), x.a, stroke, doc::paintEq(*x.ctx.doc(), x.a), {}, nullptr, std::nullopt, lib->get(), nullptr, std::make_shared<StrokeWork>()};
  StrokeMade made = makeStroke(job);
  REQUIRE(made.applied.has_value());
  CHECK(made.plan != nullptr);
  CHECK(made.lowered == nullptr);
  const auto before = x.ctx.viewLowering();
  REQUIRE(before.ok());
  CHECK(x.ctx.viewLoweringShown() == *before);
  job.shown = *before;
  made = makeStroke(job);
  REQUIRE(made.applied.has_value());
  fresh(*made.applied->after, made.lowered);
  // Somebody waits: the document and no more. Nobody does: nothing.
  CHECK(job.work->found.load());
  job.work->hurry = true;
  made = makeStroke(job);
  REQUIRE(made.applied.has_value());
  CHECK(made.plan == nullptr);
  CHECK(made.lowered == nullptr);
  job.work->stop = true;
  CHECK_FALSE(makeStroke(job).applied.has_value());
  // Through it: a circuit that asks finds the new document's; one that is hidden by then asks for nothing, and gets nothing next time.
  x.d.drag(x.at(1, 300), x.at(2, 900));
  REQUIRE(x.arrive());
  CHECK(x.ctx.viewLoweringShown() == nullptr);
  const auto after = x.ctx.viewLowering();
  REQUIRE(after.ok());
  CHECK(*after != *before);
  fresh(*x.ctx.doc(), *after);
  CHECK(x.ctx.viewLoweringShown() == *after);
  REQUIRE(x.ctx.store().undo());
  fresh(*x.ctx.doc(), *x.ctx.viewLowering());
  x.ctx.setDeviceLibrary(nullptr);
}

TEST_CASE("VS.27 brush tool: the cable plan of the document before a stroke is taken apart on another thread, not in the frame it lands in") {
  const auto lib = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
  REQUIRE(lib.ok());
  Away x(true);
  x.ctx.setDeviceLibrary(lib->get());
  x.settings(6.0, 24.0, 1.0);
  std::weak_ptr<const doc::CablePlan> was = x.ctx.cablePlan();
  for (const double beat : {1.0, 6.0, 6.0}) {  // a new EQ, the next stroke, one over it
    CAPTURE(beat);
    REQUIRE(!was.expired());
    const doc::Snapshot before = x.ctx.doc();
    const uint64_t here = doc::cablePlansFreed();
    x.d.drag(x.at(beat, 300), x.at(beat + 1.0, 900));
    REQUIRE(x.arrive());
    CHECK(x.ctx.doc() != before);
    const std::shared_ptr<const doc::CablePlan> now = x.ctx.cablePlan();
    CHECK(doc::cablePlansFreed() == here);
    CHECK(now != nullptr);
    // It is gone all the same.
    for (int i = 0; i < 10000 && !was.expired(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(was.expired());
    was = now;
  }
  x.ctx.setDeviceLibrary(nullptr);
}

TEST_CASE("VS.27 brush tool: a dynamic stroke made on another thread has its Thresholds from the picture") {
  Away x(true), y(false);
  for (Away* s : {&x, &y}) {
    s->settings(9.0, 30.0, 0.5);
    s->dynamic(true);
    s->d.drag(s->at(2, 400), s->at(6, 1500));
  }
  REQUIRE(x.arrive());
  REQUIRE(y.brush().waiting() == 0);
  same(x, y);
  REQUIRE(x.strokes().size() == 1);
  CHECK(x.strokes()[0].threshold().has_value());
}

TEST_CASE("VS.27 brush tool: strokes that are being made away keep their order; whoever comes in between finds them or takes one back") {
  Away x(true), y(false);
  const auto one = [](Stage& s) { s.settings(6.0, 24.0, 1.0), s.scribble(1, 4); };
  const auto two = [](Stage& s) { s.settings(6.0, 24.0, 1.0, true), s.scribble(9, 4); };
  const auto three = [](Stage& s) { s.settings(9.0, 20.0, 0.5), s.d.drag(s.at(6, 2000), s.at(8, 3000)); };
  x.held([&] { one(x), two(x), three(x); });
  CHECK(x.brush().waiting() == 3);
  // Undo at once, whatever is running: the newest goes, and nobody waits for it.
  REQUIRE(x.invoke("edit.undo"));
  CHECK(x.brush().waiting() == 2);
  REQUIRE(x.arrive());
  one(y), two(y);
  same(x, y);
  // The one that is being made is the one taken back. (Let go, it is the other thread's; the next frame could take it in.)
  three(x);
  CHECK(x.brush().waiting() == 1);
  REQUIRE(x.invoke("edit.undo"));
  CHECK(x.brush().waiting() == 0);
  for (int i = 0; i < 20; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2)), x.d.advance(0.016);
  same(x, y);
  // In the document a moment before, it is a step like any other: the same one goes.
  three(x);
  REQUIRE(x.arrive());
  REQUIRE(x.invoke("edit.undo"));
  three(y);
  REQUIRE(y.invoke("edit.undo"));
  same(x, y);
  // An edit finds them all done, in their order, its own step after theirs.
  x.held([&] { one(x), three(x); });
  one(y), three(y);
  REQUIRE(x.brush().waiting() == 2);
  for (Away* s : {&x, &y}) REQUIRE(s->ctx.store().dispatch(doc::SetTrackPan{s->b, 0.5f}).ok());
  CHECK(x.brush().waiting() == 0);
  same(x, y);
  // … and so does saving.
  two(x), two(y);
  CHECK(x.brush().waiting() == 1);
  CHECK(*x.ctx.settledDoc() == *y.ctx.doc());
  same(x, y);
}

// (In the app a stroke comes back from the other thread; the cases of VS.49 above make it here.)
TEST_CASE("VS.27 brush tool: a stroke made on another thread that takes a band from two others says so at the pointer") {
  Away x(true), y(false);
  for (Away* s : {&x, &y}) {
    s->settings(9.0, 30.0, 1.0);
    for (size_t i = 0; i < doc::kMaxBandsPerChain; ++i) {
      doc::BrushMask m(doc::EqBrush{kBeat, 0.02, 0.6, 2.0});
      m.moveTo(4.0 * kBeat, 40.0 * std::exp2(8.0 * static_cast<double>(i) / (doc::kMaxBandsPerChain - 1)));
      const auto made = doc::ops::paintStroke(*s->ctx.doc(), s->ctx.store().ids(), s->a, doc::fitBrush(m));
      REQUIRE(made.ok());
      REQUIRE(s->ctx.store().dispatch(made->command).ok());
    }
    s->d.advance(0.1);
    REQUIRE(doc::paintEq(*s->ctx.doc(), s->a)->bands.size() == doc::kMaxBandsPerChain);
  }
  same(x, y);
  const size_t steps = x.steps();
  x.d.click(x.at(4, 15000));
  REQUIRE(x.brush().waiting() == 1);
  CHECK_FALSE(x.told("two became one"));
  REQUIRE(x.arrive());
  y.d.click(y.at(4, 15000));
  REQUIRE(y.brush().waiting() == 0);
  CHECK(x.steps() == steps + 1);
  same(x, y);
  for (Away* s : {&x, &y}) {
    CHECK(s->told("two became one"));
    CHECK(s->ctx.status().find("to make room") != std::string::npos);
  }
  CHECK(x.ctx.status() == y.ctx.status());
}

TEST_CASE("VS.27 brush tool: a stroke that finds no room on another thread is refused at the pointer, and nothing of it is left") {
  Away x(true), y(false);
  y.brush().turnMs = 0.0;  // (its second one waits for its turn too)
  const std::string taken = "All " + std::to_string(doc::kMaxBandsPerChain) + " bands";
  for (Away* s : {&x, &y}) {
    s->settings(9.0, 30.0, 1.0);
    std::vector<doc::ops::PaintBandEdit> lines(doc::kMaxBandsPerChain - 1);
    for (size_t i = 0; i < lines.size(); ++i) lines[i].hz = 100.0 * static_cast<double>(i + 1), lines[i].gainDb = -1.0;
    const auto made = doc::ops::paintBands(*s->ctx.doc(), s->ctx.store().ids(), s->a, lines, "EQ Lines");
    REQUIRE(made.ok());
    REQUIRE(s->ctx.store().dispatch(made->command).ok());
    s->d.advance(0.1);
    const size_t steps = s->steps();
    // The first takes the last band; the second is of the other kind, and had room when it was painted.
    s->held([&] {
      s->d.drag(s->at(2, 1000), s->at(6, 1000), 8);
      s->dynamic(true);
      s->d.drag(s->at(2, 3000), s->at(6, 3000), 8);
    });
    REQUIRE(s->brush().waiting() == 2);
    s->ctx.setStatus("");
    CHECK_FALSE(s->told(taken));
    if (s == &x) REQUIRE(x.arrive());
    else (void)y.frames(0);
    CHECK(s->told(taken));
    CHECK(s->ctx.status().find(taken) != std::string::npos);
    CHECK(s->steps() == steps + 1);
    CHECK(s->strokes().size() == 1);
    CHECK(s->brush().preview() == nullptr);
  }
  same(x, y);
  CHECK(x.ctx.status() == y.ctx.status());
}

TEST_CASE("VS.27 brush tool: whoever needs a stroke done does not wait longer for the other thread than for this one") {
  Away x(true);
  x.settings(3.0, 40.0, 1.0);
  const size_t steps = x.steps();
  double longest = 0.0;
  for (const double ms : {0.0, EqBrushTool::kFinishMs, 0.0}) {
    x.brush().finishMs = ms;
    x.d.down(x.at(0.5, 100));  // all over the picture
    for (int i = 1; i <= 30; ++i) x.d.move(x.at(0.5 + 15.0 * ((i * 7 % 11) / 11.0), 60.0 * std::exp2((i * 5 % 9) * 0.85)));
    x.d.up(x.at(8, 500));
    REQUIRE(x.brush().waiting() == 1);
    const auto t0 = std::chrono::steady_clock::now();
    (void)x.ctx.store().dispatch(doc::RenameTrack{x.b, "Bass " + std::to_string(ms)});
    longest = std::max(longest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    CHECK(x.brush().waiting() == 0);
    CHECK(x.strokes().size() == 1);
    CHECK(x.steps() == steps + 2);  // the stroke, then the name
    // What was still being made there comes to nothing.
    const doc::Snapshot now = x.ctx.doc();
    for (int i = 0; i < 20; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2)), x.d.advance(0.016);
    CHECK(x.ctx.doc() == now);
    REQUIRE(x.ctx.undo());
    REQUIRE(x.ctx.undo());
    CHECK(x.strokes().empty());
  }
  MESSAGE("a scribble over the whole picture that is being found on another thread, for an edit that cannot wait: " << longest << " ms");
#if PQ_OPTIMIZED
  CHECK(longest < 200.0);  // (the machine may have other things to do on both threads)
#endif
}

TEST_CASE("VS.27 brush tool: a stroke always lands: also while the document changes under it all the time, or a knob is held") {
  Away x(true);
  x.settings(6.0, 24.0, 1.0);
  const size_t steps = x.steps();
  // Somebody draws an id in every frame (what was made with the ones before is no good then).
  x.d.drag(x.at(1, 300), x.at(2, 900));
  int n = 0;
  for (; x.brush().waiting() > 0 && n < 20000; ++n) {
    (void)x.ctx.store().ids().track();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    x.d.advance(0.016);
  }
  REQUIRE(x.brush().waiting() == 0);
  CHECK(x.strokes().size() == 1);
  CHECK(x.steps() == steps + 1);
  // A gesture that began after the stroke was let go finds it done; one that is there goes first.
  x.d.drag(x.at(4, 300), x.at(5, 900));
  REQUIRE(x.brush().waiting() == 1);
  REQUIRE(x.ctx.store().beginGesture("Turn").ok());
  CHECK(x.strokes().size() == 2);
  REQUIRE(x.ctx.store().dispatch(doc::SetTrackPan{x.b, 0.1f}).ok());
  x.scribble(8, 3, 4);
  for (int i = 0; i < 50; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2)), x.d.advance(0.016);
  CHECK(x.brush().waiting() == 1);
  REQUIRE(x.ctx.store().dispatch(doc::SetTrackPan{x.b, 0.2f}).ok());
  REQUIRE(x.ctx.store().commitGesture().ok());
  REQUIRE(x.arrive());
  CHECK(x.strokes().size() == 3);
  CHECK(x.steps() == steps + 4);
}

TEST_CASE("VS.27 brush tool: another device library, another project and a closed window while a stroke is being made") {
  auto lib = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
  REQUIRE(lib.ok());
  Away x(true);
  x.ctx.setDeviceLibrary(lib->get());
  x.settings(6.0, 24.0, 1.0);
  x.scribble(1, 12, 30);
  REQUIRE(x.brush().waiting() == 1);
  x.ctx.setDeviceLibrary(nullptr);
  lib = Error{ErrorCode::NotFound, "gone", {}};  // (nothing reads it any more)
  REQUIRE(x.arrive());
  CHECK(x.strokes().size() == 1);
  x.scribble(1, 12, 30);
  x.ctx.newProject();
  const doc::Snapshot fresh = x.ctx.doc();
  for (int i = 0; i < 20; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2)), x.d.advance(0.016);
  CHECK(x.ctx.doc() == fresh);
  Away y(true);
  y.settings(6.0, 24.0, 1.0);
  y.scribble(1, 12, 30);
  REQUIRE(y.brush().waiting() == 1);
  toggleVisualizer(*y.from, y.ctx);  // closed
  y.d.advance(0.1);
  CHECK(y.strokes().size() == 1);
}

// VS.49: a stroke that is in the document while the button is down.
namespace {

struct Edits {  // what the store told while it lives
  explicit Edits(doc::DocumentStore& s) : store(s), id(s.subscribe([this](const doc::StoreEvent& e) {
    if (e.kind != doc::StoreEventKind::Dispatch) return;
    if (e.changes.automationOnly()) ++points;
    else ++other;
  })) {}
  ~Edits() { store.unsubscribe(id); }
  Edits(const Edits&) = delete;
  Edits& operator=(const Edits&) = delete;
  doc::DocumentStore& store;
  int points = 0, other = 0;
  doc::ListenerId id;
};
double levelAt(const doc::Project& p, doc::TrackId t, double beat, double hz) {
  double db = 0.0;
  if (const auto eq = doc::paintEq(p, t))
    for (const doc::PaintBand& b : eq->bands) db += doc::bellDb(b.frequency.at(beat * kBeat), b.q.at(beat * kBeat), b.gain.at(beat * kBeat), hz);
  return db;
}
// The same EQ but for the ids: as many bands and lanes, the same level everywhere.
void sameSound(const doc::PaintEq& a, const doc::PaintEq& b) {
  CHECK(a.bands.size() == b.bands.size());
  const auto lanes = [](const doc::PaintEq& e) {
    size_t n = 0;
    for (const doc::PaintBand& x : e.bands)
      for (const doc::PaintParam* p : {&x.frequency, &x.q, &x.gain, &x.threshold}) n += p->lane ? 1 : 0;
    return n;
  };
  CHECK(lanes(a) == lanes(b));
  double off = 0.0;
  for (double beat = 0.0; beat < 20.0; beat += 0.125)
    for (double hz = 40.0; hz < 16000.0; hz *= 1.25) {
      double db[2] = {};
      for (int i = 0; i < 2; ++i)
        for (const doc::PaintBand& x : (i == 0 ? a : b).bands) db[i] += doc::bellDb(x.frequency.at(beat * kBeat), x.q.at(beat * kBeat), x.gain.at(beat * kBeat), hz);
      off = std::max(off, std::fabs(db[0] - db[1]));
    }
  CHECK(off < 0.02);
}
// Painted on, a frame after each move.
void along(Stage& s, double from, double to, int n, double hz0, double hz1) {
  for (int i = 1; i <= n; ++i) {
    s.d.move(s.at(from + (to - from) * i / n, hz0 * std::pow(hz1 / hz0, static_cast<double>(i) / n)));
    s.d.advance(0.016);
  }
}

}  // namespace

TEST_CASE("VS.49 brush tool: with the button down the stroke is in the document, by points alone once its bands are made, and the end is as if it had been laid once") {
  Stage s, once;
  for (Stage* x : {&s, &once}) x->settings(6.0, 24.0, 1.0);
  const doc::Snapshot before = s.ctx.doc();
  const size_t steps = s.steps();
  Edits told(s.ctx.store());
  s.d.down(s.at(3, 400));
  CHECK(s.ctx.doc() == before);  // (a click without a frame between is laid as it always was)
  s.d.advance(0.016);
  REQUIRE(s.brush().painting());
  CHECK(s.ctx.store().inGesture());
  CHECK(told.other == 1);
  CHECK(levelAt(*s.ctx.doc(), s.a, 3.0, 400.0) == doctest::Approx(-6.0).epsilon(0.05));
  CHECK(levelAt(*s.ctx.doc(), s.a, 7.0, 400.0) == 0.0);
  along(s, 3, 9, 12, 400, 1600);
  CHECK(told.other == 1);
  CHECK(told.points >= 12);
  CHECK(levelAt(*s.ctx.doc(), s.a, 6.0, 800.0) == doctest::Approx(-6.0).epsilon(0.1));
  CHECK(s.steps() == steps);
  // The picture is of the document at the press, with the paint on it; nothing is marked as a stroke yet.
  CHECK(s.brush().under() == before);
  CHECK(s.brush().preview() != nullptr);
  CHECK(s.brush().strokes().empty());
  s.d.up(s.at(9, 1600));
  CHECK_FALSE(s.ctx.store().inGesture());
  CHECK(s.brush().under() == nullptr);
  CHECK(s.brush().preview() == nullptr);
  CHECK(s.steps() == steps + 1);
  CHECK(s.ctx.store().history().entries().back().label == "Paint EQ Cut");
  REQUIRE(s.brush().strokes().size() == 1);
  // The same way without a frame: laid once.
  once.d.down(once.at(3, 400));
  for (int i = 1; i <= 12; ++i) once.d.move(once.at(3 + 0.5 * i, 400 * std::pow(4.0, i / 12.0)));
  once.d.up(once.at(9, 1600));
  const auto is = doc::paintEq(*s.ctx.doc(), s.a), should = doc::paintEq(*once.ctx.doc(), once.a);
  REQUIRE(is);
  REQUIRE(should);
  sameSound(*is, *should);
  REQUIRE(s.ctx.store().undo());
  CHECK(s.ctx.doc() == before);
  REQUIRE(s.ctx.store().redo());
  CHECK(s.strokes().size() == 1);
}

TEST_CASE("VS.49 brush tool: Esc with the stroke in the document: the very document of the press; so with a second one over the first") {
  Stage s;
  s.settings(6.0, 24.0, 1.0);
  for (int k = 0; k < 2; ++k) {
    CAPTURE(k);
    const doc::Snapshot before = s.ctx.doc();
    const size_t steps = s.steps();
    s.d.down(s.at(3, 400));
    along(s, 3, 9, 8, 400, 1600);
    CHECK(s.ctx.doc() != before);
    s.d.press({key::kEscape, mod::kNone});
    CHECK(s.ctx.doc() == before);
    CHECK(s.steps() == steps);
    CHECK_FALSE(s.ctx.store().inGesture());
    CHECK(s.brush().preview() == nullptr);
    along(s, 9, 12, 3, 1600, 1600);  // (the button is still down)
    s.d.up(s.at(12, 1600));
    CHECK(s.ctx.doc() == before);
    s.d.drag(s.at(2, 400), s.at(8, 500), 10);
    CHECK(s.steps() == steps + 1);
  }
  // Another track is shown, with the button down.
  const doc::Snapshot before = s.ctx.doc();
  s.d.down(s.at(3, 400));
  along(s, 3, 5, 4, 400, 600);
  CHECK(s.ctx.doc() != before);
  s.brush().setTarget({s.b});
  CHECK(s.ctx.doc() == before);
  CHECK_FALSE(s.ctx.store().inGesture());
  s.d.up(s.at(5, 600));
}

TEST_CASE("VS.49 brush tool: let go and still looked for, the stroke is one for everybody else: undo, another command, a gesture, another project") {
  Stage s;
  s.settings(6.0, 24.0, 1.0);
  const auto painted = [&] {
    s.brush().turnMs = std::numeric_limits<double>::infinity();
    s.d.down(s.at(3, 400));
    along(s, 3, 9, 8, 400, 1600);
    s.brush().turnMs = 0.0;  // (the smallest pieces)
    s.d.up(s.at(9, 1600));
    REQUIRE(s.brush().waiting() == 1);
    CHECK_FALSE(s.ctx.store().inGesture());
    CHECK(s.ctx.store().canUndo());
    CHECK(s.ctx.store().undoLabel() == "EQ Brush");
  };
  const doc::Snapshot before = s.ctx.doc();
  const size_t steps = s.steps();
  painted();
  s.d.press({'z', mod::kCtrl});
  CHECK(s.ctx.doc() == before);
  CHECK(s.steps() == steps);
  CHECK(s.brush().waiting() == 0);
  CHECK(s.brush().preview() == nullptr);

  painted();
  REQUIRE(s.ctx.store().dispatch(doc::RenameTrack{s.b, "Other"}).ok());
  CHECK(s.brush().waiting() == 0);
  CHECK(s.steps() == steps + 2);
  CHECK(s.strokes().size() == 1);
  REQUIRE(s.ctx.store().undo());
  CHECK(s.strokes().size() == 1);
  REQUIRE(s.ctx.store().undo());
  CHECK(s.ctx.doc() == before);

  painted();
  REQUIRE(s.ctx.store().beginGesture("Knob").ok());
  CHECK(s.steps() == steps + 1);
  CHECK(s.strokes().size() == 1);
  REQUIRE(s.ctx.store().cancelGesture().ok());
  CHECK(s.strokes().size() == 1);
  REQUIRE(s.ctx.store().undo());

  // One more is painted while it is looked for: laid when that is through, in their order.
  painted();
  s.d.down(s.at(12, 3000));
  s.d.advance(0.016);
  s.frames(0);
  s.d.up(s.at(12, 3000));
  s.frames(0);
  CHECK(s.steps() == steps + 2);
  CHECK(s.strokes().size() == 2);
  REQUIRE(s.ctx.store().undo());
  REQUIRE(s.ctx.store().undo());
  CHECK(s.ctx.doc() == before);

  // Another track is shown meanwhile: what is under the stroke is what was there at the press.
  painted();
  s.brush().setTarget({s.b});
  CHECK(s.brush().waiting() == 1);
  CHECK(s.brush().under() == before);
  s.brush().setTarget({s.a});
  REQUIRE(s.ctx.store().undo());
  CHECK(s.ctx.doc() == before);

  painted();
  s.ctx.newProject();
  CHECK(s.brush().waiting() == 0);
  CHECK_FALSE(s.ctx.store().inGesture());
  s.d.advance(0.05);
}

TEST_CASE("VS.49 brush tool: somebody else's edit while the button is down stays under the stroke, and a gesture that is open is waited for") {
  Stage s;
  s.settings(6.0, 24.0, 1.0);
  s.d.down(s.at(3, 400));
  along(s, 3, 6, 6, 400, 800);
  REQUIRE(s.ctx.store().dispatch(doc::RenameTrack{s.b, "Other"}).ok());  // (a controller, a plugin)
  along(s, 6, 9, 6, 800, 1600);
  CHECK(levelAt(*s.ctx.doc(), s.a, 8.0, 1270.0) == doctest::Approx(-6.0).epsilon(0.1));
  s.d.up(s.at(9, 1600));
  CHECK(doc::findTrackPtr(*s.ctx.doc(), s.b)->name == "Other");
  CHECK(s.strokes().size() == 1);

  const size_t steps = s.steps();
  REQUIRE(s.ctx.store().beginGesture("Knob").ok());
  const doc::Snapshot before = s.ctx.doc();
  s.d.down(s.at(12, 3000));
  along(s, 12, 14, 4, 3000, 3000);
  CHECK(s.ctx.doc() == before);
  REQUIRE(s.ctx.store().commitGesture().ok());
  along(s, 14, 15, 2, 3000, 3000);
  CHECK(s.ctx.doc() != before);
  s.d.up(s.at(15, 3000));
  CHECK(s.steps() == steps + 1);
  CHECK(s.strokes().size() == 2);
}

TEST_CASE("VS.49 brush tool: heard as it grows with the work on another thread: the same end, and nothing of it left behind") {
  Away x(true), y(false);
  for (const bool dynamic : {false, true})
    for (int k = 0; k < 3; ++k) {
      CAPTURE(dynamic);
      CAPTURE(k);
      const double at = 1.0 + 4.0 * k;
      for (Away* s : {&x, &y}) {
        s->settings(6.0, 24.0, 1.0), s->dynamic(dynamic);
        const doc::Snapshot before = s->ctx.doc();
        s->d.down(s->at(at, 300));
        for (int i = 1; i <= 30; ++i) {
          s->d.move(s->at(at + 0.1 * i, 300 * std::exp2(0.05 * i)));
          std::this_thread::sleep_for(std::chrono::milliseconds(s == &x ? 4 : 0));
          s->d.advance(0.016);
        }
        CHECK(s->ctx.doc() != before);
        s->d.up(s->at(at + 3.0, 300 * std::exp2(1.5)));
        REQUIRE(s->arrive());
        CHECK_FALSE(s->ctx.store().gestureOpen());
      }
      const auto a = doc::paintEq(*x.ctx.doc(), x.a), b = doc::paintEq(*y.ctx.doc(), y.a);
      REQUIRE(a);
      REQUIRE(b);
      sameSound(*a, *b);
      CHECK(x.steps() == y.steps());
    }
  MESSAGE(x.brush().steps() << " steps on another thread, " << y.brush().steps() << " here");
  CHECK(x.brush().steps() > 6);
}

TEST_CASE("VS.49 brush tool: a stroke begun while the one before is still looked for leaves that one's bands and its sound alone, also when it was short of bands") {
  for (const bool away : {false, true}) {
    CAPTURE(away);
    Away s(away);
    s.settings(24.0, 24.0, 1.0);
    const doc::Snapshot before = s.ctx.doc();
    const size_t steps = s.steps();
    Edits told(s.ctx.store());
    const auto frame = [&](int ms) {
      if (away) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
      s.d.advance(0.016);
    };
    const auto heard = [&] { return levelAt(*s.ctx.doc(), s.a, 5.0, 150.0 * std::exp2(0.7)); };
    s.brush().tightFor = std::numeric_limits<double>::infinity();
    s.d.down(s.at(3, 150));
    for (int i = 0; i < 5000 && told.other == 0; ++i) frame(1);
    REQUIRE(told.other == 1);
    // Ten ways over one place, each as loud as one band gives, for eight bands.
    Vec2 last = s.at(3, 150);
    for (int i = 0; i < 30; ++i) {
      const int pass = i / 3;
      const double way = (i % 3 + 1) / 3.0;
      last = s.at(pass % 2 == 0 ? 3.0 + 4.0 * way : 7.0 - 4.0 * way, 150.0 * std::exp2(0.7 * (pass % 8)));
      s.d.move(last);
      frame(i == 29 ? 60 : 4);  // (then another step is asked for, and is not in when the button goes up)
    }
    CHECK(told.other == 1);
    if (!away) s.brush().turnMs = 0.0;  // (the smallest pieces)
    s.d.up(last);
    REQUIRE(s.brush().waiting() == 1);
    const double db = heard();
    CHECK(db < -12.0);
    const int laid = s.brush().steps();
    s.brush().tightFor = 0.0;  // now it would get eight more, were it still being painted
    s.d.down(s.at(12, 3000));
    for (int i = 1; i <= 2; ++i) {
      s.d.move(s.at(12 + i, 3000));
      frame(3);
      if (s.brush().waiting() == 0) break;  // (made on another thread: it may be in by now)
      CHECK(told.other == 1);
      CHECK(s.steps() == steps);
      CHECK(s.brush().steps() == laid);
      CHECK(heard() == db);
    }
    s.d.up(s.at(14, 3000));
    if (!away) {
      REQUIRE(s.brush().waiting() == 2);
      CHECK(s.ctx.store().gestureOpen());  // (the first goes on being heard, though the second is let go too)
      CHECK(heard() == db);
      s.brush().turnMs = std::numeric_limits<double>::infinity();
    }
    REQUIRE(s.arrive());
    CHECK_FALSE(s.ctx.store().gestureOpen());
    CHECK(s.steps() == steps + 2);
    const auto eq = doc::paintEq(*s.ctx.doc(), s.a);
    REQUIRE(eq);
    const std::vector<doc::PaintedStroke> all = doc::paintedStrokes(*eq);
    const auto has = [&](doc::DeviceId id) {
      return std::any_of(all.begin(), all.end(), [&](const doc::PaintedStroke& x) { return std::any_of(x.parts.begin(), x.parts.end(), [&](const doc::PaintedStroke::Part& p) { return p.band == id; }); });
    };
    CHECK(std::all_of(eq->bands.begin(), eq->bands.end(), [&](const doc::PaintBand& b) { return has(b.id); }));  // (none is left at rest)
    CHECK(levelAt(*s.ctx.doc(), s.a, 13.0, 3000.0) < -12.0);
    REQUIRE(s.ctx.store().undo());
    REQUIRE(s.ctx.store().undo());
    CHECK(s.ctx.doc() == before);
  }
}

TEST_CASE("VS.49 brush tool: whoever hears that a stroke got its bands, or of a step of it, may end it there and then") {
  for (const bool points : {false, true}) {
    CAPTURE(points);
    Stage s;
    s.settings(6.0, 24.0, 1.0);
    const doc::Snapshot before = s.ctx.doc();
    const size_t steps = s.steps();
    bool ended = false;
    const doc::ListenerId id = s.ctx.store().subscribe([&](const doc::StoreEvent& e) {
      if (ended || e.kind != doc::StoreEventKind::Dispatch || e.changes.automationOnly() != points) return;
      ended = true;
      (void)s.brush().cancel();
    });
    s.d.down(s.at(3, 400));
    along(s, 3, 6, 4, 400, 800);
    CHECK(ended);
    CHECK(s.ctx.doc() == before);
    CHECK_FALSE(s.ctx.store().gestureOpen());
    s.d.up(s.at(6, 800));
    s.ctx.store().unsubscribe(id);
    CHECK(s.steps() == steps);
    s.d.down(s.at(8, 400));
    along(s, 8, 10, 4, 400, 500);
    CHECK(s.ctx.doc() != before);
    s.d.up(s.at(10, 500));
    CHECK(s.steps() == steps + 1);
    CHECK(s.strokes().size() == 1);
  }
}

TEST_CASE("VS.49 brush tool: the bands a stroke takes are made on the other thread, with the plan and the circuits' lowering; what is painted until they are there is not lost") {
  const auto lib = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
  REQUIRE(lib.ok());
  Away x(true), y(false);
  for (Stage* s : {static_cast<Stage*>(&x), static_cast<Stage*>(&y)}) s->ctx.setDeviceLibrary(lib->get()), s->settings(6.0, 24.0, 1.0);
  const auto shown = x.ctx.viewLowering();  // (a circuit is on the screen)
  REQUIRE(shown.ok());
  // By hand.
  StrokeHeard what;
  what.need.bands = EqBrushTool::kReserve;
  StrokeJob job{x.ctx.doc(), x.ctx.store().ids(), x.a, nullptr, std::nullopt, {}, nullptr, std::nullopt, lib->get(), *shown, std::make_shared<StrokeWork>(), what};
  const StrokeMade made = makeStroke(job);
  REQUIRE(made.applied.has_value());
  const auto eq = doc::paintEq(*made.applied->after, x.a);
  REQUIRE(eq);
  CHECK(eq->bands.size() == EqBrushTool::kReserve);
  REQUIRE(made.plan != nullptr);
  CHECK(made.plan->wireStates() == doc::wireStates(*made.applied->after, **lib));
  const auto want = doc::lower(*made.applied->after, doc::viewLowerOptions(lib->get()));
  REQUIRE(want.ok());
  REQUIRE(made.lowered != nullptr);
  CHECK(made.lowered->trackIds == want->trackIds);
  CHECK(made.lowered->wires == want->wires);
  CHECK(made.lowered->patches.size() == want->patches.size());

  // Through the pointer: the frame after the press does none of it.
  const doc::Snapshot before = x.ctx.doc();
  const size_t steps = x.steps();
  Edits told(x.ctx.store());
  x.d.down(x.at(3, 400));
  x.d.advance(0.016);
  CHECK(x.ctx.store().inGesture());
  CHECK(x.ctx.doc() == before);
  x.d.move(x.at(6, 400));
  x.d.move(x.at(3, 400));  // (there and back, and there is no band yet)
  for (int i = 0; i < 5000 && x.brush().steps() == 0; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    x.d.advance(0.016);
  }
  REQUIRE(x.brush().steps() > 0);
  CHECK(told.other == 1);
  CHECK(levelAt(*x.ctx.doc(), x.a, 4.5, 400.0) == doctest::Approx(-12.0).epsilon(0.1));
  const auto plan = x.ctx.cablePlan();
  REQUIRE(plan != nullptr);
  CHECK(plan->wireStates() == doc::wireStates(*x.ctx.doc(), **lib));
  x.d.press({key::kEscape, mod::kNone});
  x.d.up(x.at(3, 400));
  CHECK(x.ctx.doc() == before);
  CHECK(x.steps() == steps);

  // Taken back before they are there, with Esc or, once the button is up, with Ctrl+Z: they do not come in afterwards.
  for (const bool esc : {true, false}) {
    CAPTURE(esc);
    const auto had = told.other;
    x.d.down(x.at(3, 400));
    x.d.advance(0.016);
    REQUIRE(x.ctx.store().inGesture());
    x.d.move(x.at(6, 400));
    if (esc) x.d.press({key::kEscape, mod::kNone});
    x.d.up(x.at(6, 400));
    if (!esc) x.d.press({'z', mod::kCtrl});
    CHECK_FALSE(x.ctx.store().gestureOpen());
    CHECK(x.brush().waiting() == 0);
    for (int i = 0; i < 40; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      x.d.advance(0.016);
    }
    CHECK(told.other == had);
    CHECK(x.ctx.doc() == before);
    CHECK(x.steps() == steps);
  }

  // Let go before they are there: laid as it always was.
  const int laid = x.brush().steps();
  for (Away* s : {&x, &y}) {
    s->d.down(s->at(3, 400));
    if (s == &x) s->d.advance(0.016);
    s->d.move(s->at(6, 800));
    s->d.move(s->at(9, 1600));
    s->d.up(s->at(9, 1600));
    REQUIRE(s->arrive());
    CHECK_FALSE(s->ctx.store().gestureOpen());
  }
  CHECK(x.brush().steps() == laid);
  CHECK(x.steps() == steps + 1);
  const auto is = doc::paintEq(*x.ctx.doc(), x.a), should = doc::paintEq(*y.ctx.doc(), y.a);
  REQUIRE(is);
  REQUIRE(should);
  sameSound(*is, *should);
  REQUIRE(x.ctx.store().undo());
  CHECK(x.ctx.doc() == before);
  x.ctx.setDeviceLibrary(nullptr), y.ctx.setDeviceLibrary(nullptr);
}
