// BR22.L (ticket 2026-12-22_07-44-57): the rhythm circle's markers dragged round the circle in the groove window, through
// the real pointer and key dispatch: the same groove point, snapping, limits, status text and undo step as the curve's
// own drag; the mode drag on the ring between the markers stays. The fixture is test_arrangement_groove.cpp's, reduced.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "pq/document/commands.h"
#include "pq/document/edit_notes.h"
#include "pq/document/region_groove.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/fake_transport.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_scenes.h"
#include "../../src/views/src/arrangement/groove_strip.h"
#include "../../src/views/src/arrangement/groove_window.h"
#include "../../src/views/src/common/groove_controls.h"
#include "views_test_util.h"
#include "../document/groove_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using pq::views::arrangement::GrooveStrip;
using pq::views::arrangement::GrooveWindow;

namespace {

constexpr Ticks kBar = kTicksPerWhole;  // 4/4 in the fixture's first 16 bars
constexpr Ticks kQ = kPpq;
constexpr const char* kArr = "main/body/top/track-area/arrangement";

Vec2 mid(const Rect& r) { return {0.5f * (r.x0 + r.x1), 0.5f * (r.y0 + r.y1)}; }

struct Fixture {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1280, 800};
  std::unique_ptr<Shell> shell;
  ArrangementView* arr = nullptr;
  Fixture() {
    REQUIRE(ctx.openProject(views::test::fixtureDir("arrangement")).ok());
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    arr = dynamic_cast<ArrangementView*>(d.find(kArr));
    REQUIRE(arr != nullptr);
    GridSpec g;
    g.mode = GridMode::Fixed;
    g.fixedExp = 3;  // 1/8: a beat's draft has two divisions (one node, at the off-beat)
    ctx.setGrid(g);
    d.tree().layoutNow();
    arr->setTimeView(0.5 * static_cast<double>(kBar), 180.0 / static_cast<double>(kBar));  // 45 logical px per beat
    d.tree().layoutNow();
    // GL.5: every track its own named groove (empty, enabled), named after it.
    std::vector<std::pair<doc::TrackId, std::string>> tracks;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      if (t.kind != doc::TrackKind::Master) tracks.emplace_back(t.id, t.name);  // (the master track keeps the Master)
    });
    for (const auto& [id, name] : tracks) {
      const doc::GrooveId own = groove_test::ownGroove(ctx.store(), id);
      doc::GrooveSlot slot = *doc::findGroove(*ctx.doc(), own);
      slot.name = name;
      REQUIRE(ctx.store().dispatch(doc::SetGroove{slot}).ok());
    }
    baseHistory = history();
    d.step();
  }
  size_t baseHistory = 0;
  // The groove track `t` uses (its own: the constructor).
  doc::GrooveId grooveOf(doc::TrackId t) const {
    const doc::GrooveSlot* g = doc::trackGroove(*ctx.doc(), t);
    REQUIRE(g != nullptr);
    return g->id;
  }
  // The pre-GL.5 view of the sections: per track using an own groove, its sections (sorted by track, then start).
  struct Region {
    TickRange range;
    doc::GrooveLayers groove;
    doc::TrackId target;
    bool warpsAutomation = true;
  };
  ~Fixture() { d.tree().setRoot(std::make_unique<Widget>()); }

  size_t history() const { return ctx.store().history().cursor(); }
  std::vector<Region> regions() const {
    std::vector<Region> out;
    const doc::Project& p = *ctx.doc();
    doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) {
      if (t.groove.mode != doc::GrooveMode::Main || t.groove.main == p.masterGroove) return;
      for (const doc::GrooveSection& s : doc::findGroove(p, t.groove.main)->sections) out.push_back({s.range, s.groove, t.id, s.warpsAutomation});
    });
    std::sort(out.begin(), out.end(), [](const Region& a, const Region& b) { return a.target != b.target ? a.target < b.target : a.range.start < b.range.start; });
    return out;
  }
  doc::TrackId trackId(std::string_view name) const {
    for (const ArrangementRow& r : arr->rows())
      if (r.track->name == name) return r.id;
    FAIL("no row " << name);
    return {};
  }
  const doc::GrooveSection& regionOf(doc::TrackId t) const {
    for (const doc::GrooveSection& r : doc::findGroove(*ctx.doc(), grooveOf(t))->sections)
      if (r.range.start == kBar) return r;
    FAIL("no region");
    return doc::findGroove(*ctx.doc(), grooveOf(t))->sections.front();
  }
  // Drags the node of the pattern's beat `beat` in the window's curve to `frac` of that beat.
  void dragNode(int beat, double frac, Mods m = mod::kNone) {
    const Vec2 a = arr->grooveNodePos(beat * kQ, 0);
    const float x0 = arr->grooveNodePos(0, 0).x, w = arr->grooveNodePos(kQ, 0).x - x0;
    const doc::Groove g = arr->grooveStrip().shown();
    const double at = static_cast<double>(doc::grooveNodes(g)[0].dst) / static_cast<double>(kQ);
    d.drag(a, {a.x + static_cast<float>(frac - at) * w + 1.0f, a.y}, 6, m);
    d.step();
    d.tree().layoutNow();
  }
  // The set's first warp, in the window's curve: the first off-beat node to 2/3 of the beat.
  void warpInStrip() { dragNode(0, 2.0 / 3.0); }
  float bodyY(std::string_view name) const {
    for (size_t i = 0; i < arr->rows().size(); ++i)
      if (arr->rows()[i].track->name == name) return static_cast<float>(arr->rowLaneRect(static_cast<int32_t>(i)).bottom() - 8);
    FAIL("no row " << name);
    return 0.0f;
  }
  // A range drag over Drums … Bass, bars 2–5 (inside clips, off their edges): the time selection [1, 5) bars.
  void selectRange() {
    d.drag({arr->xOfTick(static_cast<double>(kBar)) + 0.5f, bodyY("Drums")}, {arr->xOfTick(5.0 * kBar) + 0.5f, bodyY("Bass")}, 8);
    d.step();
    REQUIRE(arr->selection().time.has_value());
    REQUIRE(arr->selection().time->start == kBar);
    REQUIRE(arr->selection().time->end == 5 * kBar);
    REQUIRE(arr->selection().tracks.size() == 2);
  }
  void clickChip() {
    const Rect chip = arr->grooveChipRect();
    REQUIRE(chip.x1 > chip.x0);
    d.click(mid(chip));
    d.step();
    d.tree().layoutNow();
  }
  // Selects the range over Drums and Bass and opens the strip on them through the chip: a draft, nothing stored.
  void create() {
    selectRange();
    clickChip();
    REQUIRE(arr->grooveStripOpen());
    REQUIRE(arr->grooveStrip().draft());
    REQUIRE(arr->grooveStrip().targets().size() == 2);
    REQUIRE(regions().empty());
  }
  // The same, stored: a triplet swing on both (the first warp), one undo step.
  void createStored() {
    create();
    warpInStrip();
    REQUIRE(regions().size() == 2);
    REQUIRE_FALSE(arr->grooveStrip().draft());
  }
};

}  // namespace

TEST_CASE("BR22.L groove circle: a marker dragged round the circle moves the groove point like the curve does") {
  Fixture f;
  f.createStored();  // the off-beat at 2/3 of the beat
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass");
  groove::GrooveCircle& c = f.arr->grooveStrip().window()->circle();
  constexpr double kTurn = 2.0 * 3.14159265358979323846;
  using L = doc::GrooveLayer;
  auto dst = [&](doc::TrackId t) { return static_cast<double>(doc::grooveNodes(f.regionOf(t).groove.beat)[0].dst) / static_cast<double>(kQ); };
  auto at = [&](double turns) { return c.ringPoint(L::Beat, turns * kTurn); };
  auto drag = [&](double from, double to, Mods m) {  // along the ring
    REQUIRE(f.d.down(at(from), PointerButton::Left, m));
    for (int i = 1; i <= 12; ++i) (void)f.d.move(at(from + (to - from) * i / 12.0), m);
    f.d.step();
  };
  // Hover and cursor; the hit area reaches past the dot.
  const Vec2 dot = at(2.0 / 3.0);
  (void)f.d.move({dot.x + 7.0f, dot.y + 5.0f});
  CHECK(c.hoveredMarker() == 1);
  CHECK(c.cursorAt(dot) == Cursor::Pointer);
  (void)f.d.move(at(0.25));
  CHECK(c.hoveredMarker() == -1);
  // To about a half: it snaps, one undo step, both tracks, the curve's status text.
  const size_t h0 = f.history();
  drag(2.0 / 3.0, 0.505, mod::kNone);
  CHECK(f.ctx.status().find("Groove point at 0.500 of the pattern (snapped") != std::string::npos);
  (void)f.d.up(at(0.505));
  f.d.step();
  CHECK(f.history() == h0 + 1);
  CHECK(dst(drums) == doctest::Approx(0.5));
  CHECK(dst(bass) == doctest::Approx(0.5));
  CHECK(c.ring(L::Beat).onset[1] == doctest::Approx(0.5).epsilon(0.001));
  // Shift: free, the marker under the pointer.
  drag(0.5, 0.58, mod::kShift);
  (void)f.d.up(at(0.58), PointerButton::Left, mod::kShift);
  f.d.step();
  CHECK(dst(drums) == doctest::Approx(0.58).epsilon(0.005));
  CHECK(f.history() == h0 + 2);
  // Esc puts it back and leaves the window open.
  const doc::Groove before = f.regionOf(drums).groove.beat;
  drag(0.58, 0.4, mod::kShift);
  CHECK(dst(drums) < 0.45);
  (void)f.d.press("Escape");
  (void)f.d.up(at(0.4));
  f.d.step();
  CHECK(f.regionOf(drums).groove.beat == before);
  CHECK(f.history() == h0 + 2);
  CHECK(f.arr->grooveStripOpen());
  // The seam: past 12 o'clock it stays just before it, never jumping to the start; back again it follows.
  drag(0.58, 1.2, mod::kShift);
  CHECK(dst(drums) > 0.99);
  CHECK(dst(drums) < 1.0);
  (void)f.d.up(at(1.2), PointerButton::Left, mod::kShift);
  f.d.step();
  // It is under the downbeat's dot now and can still be taken; anticlockwise past 12 o'clock: the start.
  const double end = dst(drums);
  drag(end, 0.7, mod::kShift);
  CHECK(dst(drums) == doctest::Approx(0.7).epsilon(0.005));
  (void)f.d.up(at(0.7), PointerButton::Left, mod::kShift);
  f.d.step();
  drag(0.7, -0.2, mod::kShift);
  CHECK(dst(drums) < 0.01);
  CHECK(dst(drums) > 0.0);
  (void)f.d.up(at(-0.2), PointerButton::Left, mod::kShift);
}

TEST_CASE("BR22.L groove circle: the mode drag keeps the ring between the markers, also in the smallest window; in a nested ring the marker follows the pointer") {
  Fixture f;
  f.create();
  GrooveStrip& s = f.arr->grooveStrip();
  constexpr double kTurn = 2.0 * 3.14159265358979323846;
  using L = doc::GrooveLayer;
  // a bar of 3L 5s, uneven
  REQUIRE(s.setPeriod(GrooveStrip::Period::Bar));
  doc::Groove g = s.shown();
  g.divisions = 8;
  g.mos = {3, 5, 0};
  g.hardness = 0.5f;
  g = doc::normalizeGroove(g);
  REQUIRE(g.mos.on());
  REQUIRE(s.setGroove(g, "test"));
  f.d.step();
  GrooveWindow& w = *s.window();
  FloatingWindow::Geometry geo = w.geometry();
  geo.w = GrooveWindow::kMinW;
  geo.h = GrooveWindow::kMinH;
  w.setGeometry(geo);
  f.d.tree().layoutNow();
  groove::GrooveCircle& c = w.circle();
  REQUIRE(c.modeCount() == 8);
  const auto onset = c.ring(L::Bar).onset;
  for (size_t k = 1; k < onset.size(); ++k) {
    const Vec2 m = c.ringPoint(L::Bar, onset[k] * kTurn);
    CHECK(c.markerHit(m) == static_cast<int>(k));
    CHECK(c.markerHit({m.x + 6.0f, m.y}) == static_cast<int>(k));
    const Vec2 gap = c.ringPoint(L::Bar, 0.5 * (onset[k - 1] + onset[k]) * kTurn);
    CHECK(c.markerHit(gap) == -1);
    CHECK(c.cursorAt(gap) == Cursor::Move);
  }
  // between two markers: the mode
  const double a = 0.5 * (onset[2] + onset[3]);
  const int32_t mode = c.mode();
  REQUIRE(f.d.down(c.ringPoint(L::Bar, a * kTurn)));
  for (int i = 1; i <= 4; ++i) (void)f.d.move(c.ringPoint(L::Bar, (a + i * 0.035) * kTurn));
  (void)f.d.up(c.ringPoint(L::Bar, (a + 0.14) * kTurn));
  f.d.step();
  CHECK(c.mode() != mode);
  // nested: the beat pattern inside that bar; a sub-beat's marker of the third beat goes where the pointer goes
  REQUIRE(s.setPeriod(GrooveStrip::Period::Beat));
  f.d.step();
  const auto& beat = c.ring(L::Beat);
  REQUIRE(beat.on);
  const size_t sub = static_cast<size_t>(doc::grooveMeter(s.shownLayers()).sub);
  REQUIRE(sub >= 2);
  REQUIRE(beat.mark.size() > 2 * sub + 1);
  const size_t k = 2 * sub + 1;
  const double from = beat.onset[k], to = from + 0.6 * (beat.onset[k + 1] - from);  // (past the click slop)
  REQUIRE(c.markerHit(c.ringPoint(L::Beat, from * kTurn)) == static_cast<int>(k));
  CHECK(c.markerHit(c.ringPoint(L::Beat, beat.onset[2 * sub] * kTurn)) != static_cast<int>(2 * sub));  // the bar layer's
  REQUIRE(f.d.down(c.ringPoint(L::Beat, from * kTurn), PointerButton::Left, mod::kShift));
  for (int i = 1; i <= 8; ++i) (void)f.d.move(c.ringPoint(L::Beat, (from + (to - from) * i / 8.0) * kTurn), mod::kShift);
  (void)f.d.up(c.ringPoint(L::Beat, to * kTurn), PointerButton::Left, mod::kShift);
  f.d.step();
  CAPTURE(from);
  CHECK(c.ring(L::Beat).onset[k] == doctest::Approx(to).epsilon(0.003));
}

TEST_CASE("BR22.L groove circle: the small circles of GU3's rows have no marker to hover or drag; the big one of the row picked has") {
  Fixture f;
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass");
  for (const auto& [t, swing] : {std::pair{drums, 0.2f}, std::pair{bass, 0.4f}}) {
    doc::GrooveSection s;
    s.range = {kBar, 5 * kBar};
    doc::Groove g;
    g.period = kQ;
    g.divisions = 2;
    s.groove.beat = doc::grooveSwing(doc::normalizeGroove(g), swing);
    auto e = doc::ops::addGrooveSection(*f.ctx.doc(), f.grooveOf(t), s);
    REQUIRE(e.ok());
    REQUIRE(f.ctx.store().dispatch(e->command).ok());
  }
  f.d.step();
  f.selectRange();
  f.clickChip();
  GrooveWindow& w = *f.arr->grooveStrip().window();
  REQUIRE(w.rowCount() == 2);
  constexpr double kTurn = 2.0 * 3.14159265358979323846;
  using L = doc::GrooveLayer;
  const size_t h0 = f.history();
  for (size_t i = 0; i < 2; ++i) {
    groove::GrooveCircle& c = w.row(i).circle();
    const double from = c.ring(L::Beat).onset[1];
    const Vec2 dot = c.ringPoint(L::Beat, from * kTurn);
    CHECK(c.markerHit(dot) == -1);
    (void)f.d.move(dot);
    CHECK(c.hoveredMarker() == -1);
    CHECK(c.cursorAt(dot) != Cursor::Pointer);
    const doc::Groove a = f.regionOf(drums).groove.beat, b = f.regionOf(bass).groove.beat;
    f.d.drag(dot, c.ringPoint(L::Beat, (from + 0.15) * kTurn), 6);
    f.d.step();
    CHECK(f.history() == h0);
    CHECK(f.regionOf(drums).groove.beat == a);
    CHECK(f.regionOf(bass).groove.beat == b);
  }
  // The second row picked: the big circle moves its groove's point and leaves the first groove alone.
  if (f.arr->grooveStrip().focused() != 1 || !w.detail()) {
    const IRect r = w.row(1).rect();
    f.d.click({static_cast<float>(r.x) + 30.0f, static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)});
    f.d.step();
    f.d.tree().layoutNow();
  }
  REQUIRE(w.detail());
  REQUIRE(f.arr->grooveStrip().focused() == 1);
  groove::GrooveCircle& big = w.circle();
  const doc::Groove first = f.regionOf(drums).groove.beat;
  const double from = big.ring(L::Beat).onset[1];
  REQUIRE(big.markerHit(big.ringPoint(L::Beat, from * kTurn)) == 1);
  REQUIRE(f.d.down(big.ringPoint(L::Beat, from * kTurn), PointerButton::Left, mod::kShift));
  for (int i = 1; i <= 8; ++i) (void)f.d.move(big.ringPoint(L::Beat, (from + (0.8 - from) * i / 8.0) * kTurn), mod::kShift);
  (void)f.d.up(big.ringPoint(L::Beat, 0.8 * kTurn), PointerButton::Left, mod::kShift);
  f.d.step();
  CHECK(f.history() == h0 + 1);
  CHECK(static_cast<double>(doc::grooveNodes(f.regionOf(bass).groove.beat)[0].dst) / static_cast<double>(kQ) == doctest::Approx(0.8).epsilon(0.005));
  CHECK(f.regionOf(drums).groove.beat == first);
}
