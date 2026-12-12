// GR.8: the arrangement's groove strip (docs/plans/GR.md "GR.8"), driven through the real window dispatch: a time
// selection's Groove chip adds a region (one undo step) and opens the strip; a node drag (snap, one undo step, Esc);
// the swing fader; the target chip; the automation toggle; Esc closes; a bracket in the ruler opens its region again;
// Delete; undo closes a strip whose region went; the `arrangement-groove` golden.

#include <doctest/doctest.h>

#include <cmath>
#include <string>

#include "pq/document/commands.h"
#include "pq/document/edit_ops.h"
#include "pq/ui/controls.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/fake_transport.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_scenes.h"
#include "../../src/views/src/common/region_warp.h"
#include "../ui/golden_check.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

constexpr Ticks kBar = kTicksPerWhole;  // 4/4 in the fixture's first 16 bars
constexpr Ticks kQ = kPpq;
constexpr const char* kArr = "main/body/top/track-area/arrangement";

std::string path(std::string_view rest) { return std::string(kArr) + "/" + std::string(rest); }
Vec2 mid(const IRect& r) { return {static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)}; }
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
  }
  ~Fixture() { d.tree().setRoot(std::make_unique<Widget>()); }

  size_t history() const { return ctx.store().history().cursor(); }
  const std::vector<doc::GrooveRegion>& regions() const { return ctx.doc()->timeline->grooveRegions; }
  doc::TrackId trackId(std::string_view name) const {
    for (const ArrangementRow& r : arr->rows())
      if (r.track->name == name) return r.id;
    FAIL("no row " << name);
    return {};
  }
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
  // Selects the range and adds the song region through the chip.
  void create() {
    selectRange();
    clickChip();
    REQUIRE(arr->grooveStripOpen());
    REQUIRE(regions().size() == 1);
  }
  const doc::GrooveRegion& region() const {
    REQUIRE(regions().size() == 1);
    return regions().front();
  }
  void pick(std::string_view control, std::string_view item) {
    auto* dd = dynamic_cast<Dropdown*>(d.find(path("groove-header/" + std::string(control))));
    REQUIRE(dd != nullptr);
    int32_t at = -1;
    for (size_t i = 0; i < dd->items().size(); ++i)
      if (dd->items()[i] == item) at = static_cast<int32_t>(i);
    REQUIRE_MESSAGE(at >= 0, "no item " << item);
    d.click(mid(dd->rect()));  // opens its menu
    d.step();
    auto* menu = dynamic_cast<Menu*>(shell->overlay().top());
    REQUIRE(menu != nullptr);
    menu->choose(at);
    d.step();
    d.tree().layoutNow();
  }
};

}  // namespace

TEST_CASE("groove strip: a time selection's Groove chip adds a straight song region (one undo step) and opens the strip") {
  Fixture f;
  CHECK(f.arr->grooveChipRect().x1 <= f.arr->grooveChipRect().x0);  // no time selection: no chip
  CHECK_FALSE(f.arr->grooveStripOpen());
  CHECK(f.d.find(path("groove-strip"))->visible() == false);
  const IRect lanesBefore = f.arr->lanesViewport();
  f.selectRange();
  const size_t h0 = f.history();
  f.clickChip();
  REQUIRE(f.arr->grooveStripOpen());
  const doc::GrooveRegion& r = f.region();
  CHECK(r.song());  // two tracks selected: the song
  CHECK(r.range.start == kBar);
  CHECK(r.range.end == 5 * kBar);
  CHECK(r.groove == doc::grooveDivide(kQ, 2));  // a beat, the grid's eighths, straight
  CHECK(r.warpsAutomation);
  CHECK(f.history() == h0 + 1);
  // The strip sits under the ruler (the lanes moved down by its height), its chips beside it.
  const IRect strip = f.d.rect(path("groove-strip"));
  CHECK(strip.h > 100);
  CHECK(f.arr->lanesViewport().y >= lanesBefore.y + strip.h);
  CHECK(f.d.find(path("groove-header/swing"))->visible());
  // One undo takes the region back, and the strip closes with it.
  REQUIRE(f.ctx.store().undo());
  f.d.step();
  f.d.tree().layoutNow();
  CHECK(f.regions().empty());
  CHECK_FALSE(f.arr->grooveStripOpen());
  CHECK(f.arr->lanesViewport().y == lanesBefore.y);
}

TEST_CASE("groove strip: a node drag edits the region in one undo step (snap, any cycle, Esc)") {
  Fixture f;
  f.create();
  const size_t h0 = f.history();
  // The node of the cycle at bar 2 (the region's first beat), dragged near 2/3 of the beat: it snaps there.
  const Vec2 n0 = f.arr->grooveNodePos(kBar, 0);
  CHECK(n0.x == doctest::Approx(f.arr->xOfTick(static_cast<double>(kBar) + 0.5 * kQ)).epsilon(1e-4));
  f.d.drag(n0, {f.arr->xOfTick(static_cast<double>(kBar) + 2.0 * kQ / 3.0) + 2.0f, n0.y + 3.0f}, 6);
  f.d.step();
  REQUIRE(f.region().groove.nodes.size() == 1);
  CHECK(f.region().groove.nodes[0].src == kQ / 2);
  CHECK(f.region().groove.nodes[0].dst == 2 * kQ / 3);
  CHECK(f.region().range.start == kBar);
  CHECK(f.region().range.end == 5 * kBar);
  CHECK(f.history() == h0 + 1);
  // Another cycle (the region's 6th beat) edits the same pattern, Shift: free.
  const Ticks c5 = kBar + 5 * kQ;
  const Vec2 n5 = f.arr->grooveNodePos(c5, 0);
  CHECK(n5.x == doctest::Approx(f.arr->xOfTick(static_cast<double>(c5) + 2.0 * kQ / 3.0)).epsilon(1e-4));
  f.d.drag(n5, {f.arr->xOfTick(static_cast<double>(c5) + 0.58 * kQ), n5.y}, 6, mod::kShift);
  f.d.step();
  const Ticks free = f.region().groove.nodes[0].dst;
  CHECK(std::abs(static_cast<double>(free) - 0.58 * static_cast<double>(kQ)) < 0.02 * static_cast<double>(kQ));
  CHECK(f.history() == h0 + 2);
  // Esc during a drag: the document as at the press, no history; the strip stays open.
  const doc::Groove before = f.region().groove;
  const Vec2 p = f.arr->grooveNodePos(kBar, 0);
  REQUIRE(f.d.down(p));
  REQUIRE(f.d.move({p.x - 8.0f, p.y}));
  REQUIRE(f.d.move({p.x - 12.0f, p.y}));
  f.d.step();  // a frame: the live preview reaches the document
  CHECK_FALSE(f.region().groove == before);
  (void)f.d.press("Escape");
  (void)f.d.up({p.x - 12.0f, p.y});
  f.d.step();
  CHECK(f.region().groove == before);
  CHECK(f.history() == h0 + 2);
  CHECK(f.arr->grooveStripOpen());
}

TEST_CASE("groove strip: the swing fader swings the region's off-beats (one undo step)") {
  Fixture f;
  f.create();
  auto* swing = dynamic_cast<Fader*>(f.d.find(path("groove-header/swing")));
  REQUIRE(swing != nullptr);
  const size_t h0 = f.history();
  const Vec2 from = mid(swing->thumbRect());
  const IRect track = f.d.rect(path("groove-header/swing"));
  f.d.drag(from, {from.x + 0.3f * static_cast<float>(track.w), from.y}, 6);
  f.d.step();
  REQUIRE(f.region().groove.nodes.size() == 1);
  CHECK(swing->value() > 0.0);
  const doc::Groove want = doc::grooveSwing(doc::grooveDivide(kQ, 2), swing->value() / 100.0);
  CHECK(f.region().groove.nodes[0].dst == want.nodes[0].dst);
  CHECK(f.region().groove.nodes[0].dst > kQ / 2);
  CHECK(f.history() == h0 + 1);
}

TEST_CASE("groove strip: the target chip moves the region to a track, the automation toggle, period and divisions") {
  Fixture f;
  f.create();
  auto* target = dynamic_cast<Dropdown*>(f.d.find(path("groove-header/target")));
  REQUIRE(target != nullptr);
  // The choices: the first selected track (Drums), then the song (Drums is at the top level).
  REQUIRE(target->items().size() == 2);
  CHECK(target->items()[0] == "Drums");
  CHECK(target->items()[1] == "Song");
  CHECK(target->index() == 1);
  size_t h = f.history();
  f.pick("target", "Drums");
  CHECK(f.region().target == f.trackId("Drums"));
  CHECK(f.history() == ++h);
  CHECK(f.arr->grooveStripOpen());  // the strip follows its region to the new target
  CHECK(target->index() == 0);
  // Its bracket: Drums is selected, so the ruler shows it.
  CHECK(f.arr->grooveBracketRect(f.trackId("Drums"), kBar).x1 > f.arr->grooveBracketRect(f.trackId("Drums"), kBar).x0);
  // Automation off.
  auto* autom = dynamic_cast<Toggle*>(f.d.find(path("groove-header/automation")));
  REQUIRE(autom != nullptr);
  CHECK(autom->on());
  f.d.click(mid(f.d.rect(path("groove-header/automation"))));
  f.d.step();
  CHECK_FALSE(f.region().warpsAutomation);
  CHECK_FALSE(autom->on());
  CHECK(f.history() == ++h);
  // Period: a bar (the shape scaled, the range still 4 bars from its start).
  f.pick("period", "Bar");
  CHECK(f.region().groove.period == kBar);
  CHECK(f.region().groove.nodes.size() == 1);
  CHECK(f.region().groove.nodes[0].src == kBar / 2);
  CHECK(f.region().range.start == kBar);
  CHECK(f.region().range.end == 5 * kBar);
  CHECK(f.history() == ++h);
  // Back to the song: the region keeps everything else.
  f.pick("target", "Song");
  CHECK(f.region().song());
  CHECK_FALSE(f.region().warpsAutomation);
  CHECK(f.history() == ++h);
}

TEST_CASE("groove strip: Esc closes it; a bracket in the ruler opens its region again; Delete removes it") {
  Fixture f;
  f.create();
  // Esc (no drag) closes the strip; the region stays (and the time selection too).
  (void)f.d.press("Escape");
  f.d.step();
  f.d.tree().layoutNow();
  CHECK_FALSE(f.arr->grooveStripOpen());
  CHECK(f.regions().size() == 1);
  CHECK(f.arr->selection().time.has_value());
  // Its bracket opens it (clicked off the chip, which sits at the selection's end).
  const Rect b = f.arr->grooveBracketRect({}, kBar);
  REQUIRE(b.x1 > b.x0);
  const size_t h0 = f.history();
  f.d.click({b.x0 + 12.0f, 0.5f * (b.y0 + b.y1)});
  f.d.step();
  f.d.tree().layoutNow();
  CHECK(f.arr->grooveStripOpen());
  CHECK(f.history() == h0);  // opening edits nothing
  // Delete: the region goes (one undo step) and the strip closes.
  f.d.click(mid(f.d.rect(path("groove-header/delete"))));
  f.d.step();
  f.d.tree().layoutNow();
  CHECK(f.regions().empty());
  CHECK_FALSE(f.arr->grooveStripOpen());
  CHECK(f.history() == h0 + 1);
  REQUIRE(f.ctx.store().undo());
  f.d.step();
  CHECK(f.regions().size() == 1);
}

TEST_CASE("groove regions: a track's display warp is the nearest target's per time range (track > groups > song)") {
  Fixture f;
  // Strings sits in Pads in Keys; Piano in Keys. Song: off-beats at 2/3 over bars 1–8; Keys: at 1/4 over bars 3–4;
  // Strings: at 3/4 over bar 4.
  const doc::TrackId keys = f.trackId("Keys"), strings = f.trackId("Strings"), piano = f.trackId("Piano"), bass = f.trackId("Bass");
  auto add = [&](doc::TrackId target, Ticks a, Ticks b, double swing) {
    doc::GrooveRegion r;
    r.range = {a, b};
    r.groove = doc::grooveSwing(doc::grooveDivide(kQ, 2), swing);
    r.target = target;
    auto e = doc::ops::addGrooveRegion(*f.ctx.doc(), r);
    REQUIRE(e.ok());
    REQUIRE(f.ctx.store().dispatch(e->command).ok());
  };
  add({}, 0, 8 * kBar, 1.0 / 3.0);
  add(keys, 2 * kBar, 4 * kBar, -0.5);
  add(strings, 3 * kBar, 4 * kBar, 0.5);
  auto offBeat = [&](doc::TrackId t, Ticks bar) {
    TrackRegionWarp w;
    (void)w.update(*f.ctx.doc(), t);
    return w.warp().fwd(bar * kBar + kQ / 2) - bar * kBar;
  };
  CHECK(offBeat(strings, 0) == 2 * kQ / 3);  // the song's
  CHECK(offBeat(strings, 2) == kQ / 4);      // Keys' (two levels up)
  CHECK(offBeat(strings, 3) == 3 * kQ / 4);  // its own
  CHECK(offBeat(strings, 5) == 2 * kQ / 3);  // the song's again, in its phase
  CHECK(offBeat(piano, 3) == kQ / 4);        // Keys' (Strings' is not Piano's)
  CHECK(offBeat(bass, 3) == 2 * kQ / 3);     // outside Keys: the song's
  CHECK(offBeat(bass, 9) == kQ / 2);         // past every region: straight
  // update() recompiles only when the regions or the track's groups changed (not on any other document change).
  TrackRegionWarp w;
  CHECK(w.update(*f.ctx.doc(), piano));
  CHECK_FALSE(w.update(*f.ctx.doc(), piano));
  REQUIRE(f.ctx.store().dispatch(doc::AddLocator{{f.ctx.store().ids().locator(), 2 * kBar, "Here"}}).ok());
  CHECK_FALSE(w.update(*f.ctx.doc(), piano));
  add(keys, 5 * kBar, 6 * kBar, 0.5);
  CHECK(w.update(*f.ctx.doc(), piano));
  CHECK(w.warp().fwd(5 * kBar + kQ / 2) - 5 * kBar == 3 * kQ / 4);
}

TEST_CASE("render: arrangement-groove over tests/views/fixtures/arrangement matches the golden image") {
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize("arrangement-groove", w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene("arrangement-groove", views::test::fixtureDir("arrangement"), w, h, {}, o);
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const std::string file = std::string(PQ_TEST_DATA_DIR) + "/views/golden/arrangement-groove.png";
  auto ref = readPng(file);
  if (!ref) (void)writePng("arrangement-groove.actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden("arrangement-groove", *img, *ref, true, &d));
  MESSAGE("arrangement-groove: " << pq::ui::test::describe(d));
}
