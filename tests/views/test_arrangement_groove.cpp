// GR.8 / GR.11 / GR.12: the arrangement's groove strip (docs/plans/GR.md "GR.8", "GR.11", "Round 3"), driven through
// the real window dispatch: a time selection's Groove chip adds one section per selected track (a selected group = it
// and every track inside it; no track selected: refused with a reason; one undo step) and opens the strip on them —
// inline above the track's row for one track, under the ruler for several (the other rows dimmed); a node drag (snap,
// one undo step, Esc) and the header values edit every section of the set alike; Ctrl-clicked headers keep the time
// selection; Esc closes; a bracket in the ruler opens its one section above its track; Delete removes the set; undo
// closes a strip whose sections went; the `arrangement-groove` / `arrangement-groove-track` goldens.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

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
#include "../../src/views/src/arrangement/groove_strip.h"
#include "../../src/views/src/common/region_warp.h"
#include "../ui/golden_check.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using pq::views::arrangement::GrooveStrip;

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
  size_t row(std::string_view name) const {
    for (size_t i = 0; i < arr->rows().size(); ++i)
      if (arr->rows()[i].track->name == name) return i;
    FAIL("no row " << name);
    return 0;
  }
  const doc::GrooveRegion& regionOf(doc::TrackId t) const {
    for (const doc::GrooveRegion& r : regions())
      if (r.target == t && r.range.start == kBar) return r;
    FAIL("no region");
    return regions().front();
  }
  // The strip's lane and its chips: under the ruler (the view's children) or inline (the track list's).
  std::string strip() const { return arr->grooveStrip().inlined() ? path("tracks/groove-strip") : path("groove-strip"); }
  std::string chip(std::string_view control) const {
    return (arr->grooveStrip().inlined() ? path("tracks/groove-header/") : path("groove-header/")) + std::string(control);
  }
  // A click on a track header's name area (Shift adds, Ctrl toggles).
  void headerClick(std::string_view name, Mods m) {
    const IRect hdr = d.rect(path("tracks/track[" + std::to_string(row(name)) + "]"));
    REQUIRE(hdr.w > 0);
    d.click({static_cast<float>(hdr.x + 40), static_cast<float>(hdr.y + 5)}, m);
    d.step();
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
  // A range drag inside one row, bars 2–5: that track and the time selection [1, 5) bars.
  void selectRow(std::string_view name) {
    d.drag({arr->xOfTick(static_cast<double>(kBar)) + 0.5f, bodyY(name)}, {arr->xOfTick(5.0 * kBar) + 0.5f, bodyY(name)}, 8);
    d.step();
    REQUIRE(arr->selection().time.has_value());
    REQUIRE(arr->selection().time->start == kBar);
    REQUIRE(arr->selection().time->end == 5 * kBar);
    REQUIRE(arr->selection().tracks.size() == 1);
  }
  void clickChip() {
    const Rect chip = arr->grooveChipRect();
    REQUIRE(chip.x1 > chip.x0);
    d.click(mid(chip));
    d.step();
    d.tree().layoutNow();
  }
  // Selects the range over Drums and Bass and adds their regions through the chip.
  void create() {
    selectRange();
    clickChip();
    REQUIRE(arr->grooveStripOpen());
    REQUIRE(regions().size() == 2);
  }
  void pick(std::string_view control, std::string_view item) {
    auto* dd = dynamic_cast<Dropdown*>(d.find(chip(control)));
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

TEST_CASE("groove strip: two tracks selected: one region per track (one undo step), the strip under the ruler, the rest dimmed") {
  Fixture f;
  CHECK(f.arr->grooveChipRect().x1 <= f.arr->grooveChipRect().x0);  // no time selection: no chip
  CHECK_FALSE(f.arr->grooveStripOpen());
  CHECK(f.arr->grooveLaneWidget().visible() == false);
  const IRect lanesBefore = f.arr->lanesViewport();
  f.selectRange();
  const size_t h0 = f.history();
  f.clickChip();
  REQUIRE(f.arr->grooveStripOpen());
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass");
  REQUIRE(f.regions().size() == 2);  // Drums and Bass, one each
  for (const doc::TrackId t : {drums, bass}) {
    const doc::GrooveRegion& r = f.regionOf(t);
    CHECK(r.range.start == kBar);
    CHECK(r.range.end == 5 * kBar);
    CHECK(r.groove == doc::grooveDivide(kQ, 2));  // a beat, the grid's eighths, straight
    CHECK(r.warpsAutomation);
  }
  CHECK(f.history() == h0 + 1);
  // The strip sits under the ruler (the lanes moved down by its height), its chips beside it; it says what it edits.
  CHECK_FALSE(f.arr->grooveStrip().inlined());
  CHECK(f.arr->grooveLaneWidget().parent() == f.arr);
  const IRect strip = f.d.rect(f.strip());
  CHECK(strip.h > 100);
  CHECK(f.arr->lanesViewport().y >= lanesBefore.y + strip.h);
  CHECK(f.d.find(f.chip("swing"))->visible());
  auto* label = dynamic_cast<Label*>(f.d.find(f.chip("target")));
  REQUIRE(label != nullptr);  // GR.11: no target chip; the selection decided
  CHECK(label->text() == "2 tracks");
  // Every other row is dimmed while it is open; the targets are not.
  const GrooveStrip& gs = f.arr->grooveStrip();
  CHECK(gs.dimming());
  CHECK_FALSE(gs.dimsRow(f.arr->rows(), f.row("Drums")));
  CHECK_FALSE(gs.dimsRow(f.arr->rows(), f.row("Bass")));
  CHECK(gs.dimsRow(f.arr->rows(), f.row("Keys")));
  CHECK(gs.dimsRow(f.arr->rows(), f.row("Piano")));
  // One undo takes both regions back, and the strip closes with them.
  REQUIRE(f.ctx.store().undo());
  f.d.step();
  f.d.tree().layoutNow();
  CHECK(f.regions().empty());
  CHECK_FALSE(f.arr->grooveStripOpen());
  CHECK_FALSE(gs.dimming());
  CHECK(f.arr->lanesViewport().y == lanesBefore.y);
}

TEST_CASE("groove strip: a node drag edits every region of the set identically in one undo step (snap, any cycle, Esc)") {
  Fixture f;
  f.create();
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass");
  const size_t h0 = f.history();
  // The node of the cycle at bar 2 (the regions' first beat), dragged near 2/3 of the beat: it snaps there.
  const Vec2 n0 = f.arr->grooveNodePos(kBar, 0);
  CHECK(n0.x == doctest::Approx(f.arr->xOfTick(static_cast<double>(kBar) + 0.5 * kQ)).epsilon(1e-4));
  f.d.drag(n0, {f.arr->xOfTick(static_cast<double>(kBar) + 2.0 * kQ / 3.0) + 2.0f, n0.y + 3.0f}, 6);
  f.d.step();
  REQUIRE(f.regions().size() == 2);
  for (const doc::TrackId t : {drums, bass}) {
    const doc::GrooveRegion& r = f.regionOf(t);
    REQUIRE(r.groove.nodes.size() == 1);
    CHECK(r.groove.nodes[0].src == kQ / 2);
    CHECK(r.groove.nodes[0].dst == 2 * kQ / 3);
    CHECK(r.range.start == kBar);
    CHECK(r.range.end == 5 * kBar);
  }
  CHECK(f.history() == h0 + 1);
  // Another cycle (the 6th beat) edits the same pattern, Shift: free.
  const Ticks c5 = kBar + 5 * kQ;
  const Vec2 n5 = f.arr->grooveNodePos(c5, 0);
  CHECK(n5.x == doctest::Approx(f.arr->xOfTick(static_cast<double>(c5) + 2.0 * kQ / 3.0)).epsilon(1e-4));
  f.d.drag(n5, {f.arr->xOfTick(static_cast<double>(c5) + 0.58 * kQ), n5.y}, 6, mod::kShift);
  f.d.step();
  const Ticks free = f.regionOf(drums).groove.nodes[0].dst;
  CHECK(std::abs(static_cast<double>(free) - 0.58 * static_cast<double>(kQ)) < 0.02 * static_cast<double>(kQ));
  CHECK(f.regionOf(bass).groove == f.regionOf(drums).groove);
  CHECK(f.history() == h0 + 2);
  // One undo puts both back as they were after the first drag.
  REQUIRE(f.ctx.store().undo());
  f.d.step();
  CHECK(f.regionOf(drums).groove.nodes[0].dst == 2 * kQ / 3);
  CHECK(f.regionOf(bass).groove.nodes[0].dst == 2 * kQ / 3);
  REQUIRE(f.ctx.store().redo());
  f.d.step();
  // Esc during a drag: the document as at the press, no history; the strip stays open.
  const doc::Groove before = f.regionOf(drums).groove;
  const Vec2 p = f.arr->grooveNodePos(kBar, 0);
  REQUIRE(f.d.down(p));
  REQUIRE(f.d.move({p.x - 8.0f, p.y}));
  REQUIRE(f.d.move({p.x - 12.0f, p.y}));
  f.d.step();  // a frame: the live preview reaches the document (both regions)
  CHECK_FALSE(f.regionOf(drums).groove == before);
  CHECK(f.regionOf(bass).groove == f.regionOf(drums).groove);
  (void)f.d.press("Escape");
  (void)f.d.up({p.x - 12.0f, p.y});
  f.d.step();
  CHECK(f.regionOf(drums).groove == before);
  CHECK(f.regionOf(bass).groove == before);
  CHECK(f.history() == h0 + 2);
  CHECK(f.arr->grooveStripOpen());
}

TEST_CASE("groove strip: the swing fader swings every region of the set (one undo step)") {
  Fixture f;
  f.create();
  auto* swing = dynamic_cast<Fader*>(f.d.find(f.chip("swing")));
  REQUIRE(swing != nullptr);
  const size_t h0 = f.history();
  const Vec2 from = mid(swing->thumbRect());
  const IRect track = f.d.rect(f.chip("swing"));
  f.d.drag(from, {from.x + 0.3f * static_cast<float>(track.w), from.y}, 6);
  f.d.step();
  CHECK(swing->value() > 0.0);
  const doc::Groove want = doc::grooveSwing(doc::grooveDivide(kQ, 2), swing->value() / 100.0);
  for (const doc::TrackId t : {f.trackId("Drums"), f.trackId("Bass")}) {
    REQUIRE(f.regionOf(t).groove.nodes.size() == 1);
    CHECK(f.regionOf(t).groove.nodes[0].dst == want.nodes[0].dst);
    CHECK(f.regionOf(t).groove.nodes[0].dst > kQ / 2);
  }
  CHECK(f.history() == h0 + 1);
}

TEST_CASE("groove strip: the automation toggle and the period edit every region of the set") {
  Fixture f;
  f.create();
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass");
  size_t h = f.history();
  auto* autom = dynamic_cast<Toggle*>(f.d.find(f.chip("automation")));
  REQUIRE(autom != nullptr);
  CHECK(autom->on());
  f.d.click(mid(f.d.rect(f.chip("automation"))));
  f.d.step();
  CHECK_FALSE(f.regionOf(drums).warpsAutomation);
  CHECK_FALSE(f.regionOf(bass).warpsAutomation);
  CHECK_FALSE(autom->on());
  CHECK(f.history() == ++h);
  // Period: a bar (the shape scaled, the range still 4 bars from its start), both.
  f.pick("period", "Bar");
  for (const doc::TrackId t : {drums, bass}) {
    const doc::GrooveRegion& r = f.regionOf(t);
    CHECK(r.groove.period == kBar);
    REQUIRE(r.groove.nodes.size() == 1);
    CHECK(r.groove.nodes[0].src == kBar / 2);
    CHECK(r.range.start == kBar);
    CHECK(r.range.end == 5 * kBar);
    CHECK_FALSE(r.warpsAutomation);
  }
  CHECK(f.regions().size() == 2);
  CHECK(f.history() == ++h);
  CHECK(f.arr->grooveStripOpen());
}

TEST_CASE("groove strip: one track selected: the strip opens inline above its row; a drag edits that track alone") {
  Fixture f;
  const int32_t bassRow = static_cast<int32_t>(f.row("Bass")), drumsRow = static_cast<int32_t>(f.row("Drums"));
  const IRect lanesBefore = f.arr->lanesViewport();
  const IRect bassBefore = f.arr->rowLaneRect(bassRow), drumsBefore = f.arr->rowLaneRect(drumsRow);
  f.selectRow("Bass");
  const size_t h0 = f.history();
  f.clickChip();
  REQUIRE(f.arr->grooveStripOpen());
  const doc::TrackId bass = f.trackId("Bass");
  REQUIRE(f.regions().size() == 1);
  CHECK(f.regions().front().target == bass);
  CHECK(f.history() == h0 + 1);
  // Inline, inside the track list: directly above Bass's row; the rows above stay, Bass and below move down by its
  // height; nothing under the ruler, nothing dimmed.
  REQUIRE(f.arr->grooveStrip().inlined());
  CHECK(f.arr->grooveLaneWidget().parent() != f.arr);
  CHECK(f.strip() == path("tracks/groove-strip"));
  const IRect strip = f.d.rect(f.strip());
  CHECK(strip.h > 100);
  CHECK(f.arr->lanesViewport().y == lanesBefore.y);
  CHECK(f.arr->rowLaneRect(drumsRow).y == drumsBefore.y);
  CHECK(strip.y == f.arr->rowLaneRect(drumsRow).bottom());
  CHECK(strip.bottom() == f.arr->rowLaneRect(bassRow).y);
  CHECK(f.arr->rowLaneRect(bassRow).y == bassBefore.y + strip.h);
  CHECK(strip.x == f.arr->lanesViewport().x);
  const IRect chips = f.d.rect(path("tracks/groove-header"));
  CHECK(chips.y == strip.y);
  CHECK(chips.x >= strip.right());
  CHECK(dynamic_cast<Label*>(f.d.find(f.chip("target")))->text() == "Bass");
  CHECK_FALSE(f.arr->grooveStrip().dimming());
  // A node drag: Bass's region only.
  const Vec2 n0 = f.arr->grooveNodePos(kBar, 0);
  CHECK(n0.y > static_cast<float>(strip.y));
  CHECK(n0.y < static_cast<float>(strip.bottom()));
  f.d.drag(n0, {f.arr->xOfTick(static_cast<double>(kBar) + 2.0 * kQ / 3.0) + 2.0f, n0.y}, 6);
  f.d.step();
  REQUIRE(f.regions().size() == 1);
  CHECK(f.regions().front().target == bass);
  CHECK(f.regions().front().groove.nodes[0].dst == 2 * kQ / 3);
  CHECK(f.history() == h0 + 2);
  // Esc closes it: the rows go back.
  (void)f.d.press("Escape");
  f.d.step();
  f.d.tree().layoutNow();
  CHECK_FALSE(f.arr->grooveStripOpen());
  CHECK(f.arr->rowLaneRect(bassRow).y == bassBefore.y);
}

TEST_CASE("groove strip: Ctrl-clicked headers: tracks that are not neighbours get a region each; Delete removes them all") {
  Fixture f;
  f.selectRow("Drums");
  f.headerClick("Piano", mod::kCtrl);  // adds Piano (in Keys); the time selection stays
  const doc::TrackId drums = f.trackId("Drums"), piano = f.trackId("Piano");
  REQUIRE(f.arr->selection().tracks == std::vector<doc::TrackId>{drums, piano});
  REQUIRE(f.arr->selection().time.has_value());
  CHECK(f.arr->selection().time->start == kBar);
  const size_t h0 = f.history();
  f.clickChip();
  REQUIRE(f.arr->grooveStripOpen());
  REQUIRE(f.regions().size() == 2);
  CHECK(f.regionOf(drums).groove == f.regionOf(piano).groove);
  CHECK(f.history() == h0 + 1);
  CHECK_FALSE(f.arr->grooveStrip().inlined());
  // Dimmed: Bass, the group Keys (not a target itself) and Pads / Strings; not Drums or Piano.
  const GrooveStrip& gs = f.arr->grooveStrip();
  CHECK_FALSE(gs.dimsRow(f.arr->rows(), f.row("Drums")));
  CHECK_FALSE(gs.dimsRow(f.arr->rows(), f.row("Piano")));
  CHECK(gs.dimsRow(f.arr->rows(), f.row("Bass")));
  CHECK(gs.dimsRow(f.arr->rows(), f.row("Keys")));
  CHECK(gs.dimsRow(f.arr->rows(), f.row("Strings")));
  // The wash is painted: a pixel of Bass's header is darker than the same pixel with the strip closed.
  REQUIRE(f.d.enableGpu().ok());
  const IRect bh = f.d.rect(path("tracks/track[" + std::to_string(f.row("Bass")) + "]"));
  const Vec2 probe{static_cast<float>(bh.right() - 6), static_cast<float>(bh.bottom() - 6)};
  auto dimmed = f.d.render();
  REQUIRE(dimmed.ok());
  // Delete: both regions go in one undo step, and the strip closes.
  f.d.click(mid(f.d.rect(f.chip("delete"))));
  f.d.step();
  f.d.tree().layoutNow();
  CHECK(f.regions().empty());
  CHECK_FALSE(f.arr->grooveStripOpen());
  CHECK(f.history() == h0 + 2);
  // (Bass's header moved up by the strip's height once it closed: the same spot of the header, not the same pixel.)
  const IRect bh2 = f.d.rect(path("tracks/track[" + std::to_string(f.row("Bass")) + "]"));
  const Vec2 probe2{static_cast<float>(bh2.right() - 6), static_cast<float>(bh2.bottom() - 6)};
  auto plain = f.d.render();
  REQUIRE(plain.ok());
  auto luma = [](const Image& im, Vec2 p) {
    const uint8_t* px = im.pixel(static_cast<uint32_t>(p.x), static_cast<uint32_t>(p.y));
    return 0.299 * px[0] + 0.587 * px[1] + 0.114 * px[2];
  };
  CHECK(luma(*dimmed, probe) < luma(*plain, probe2) - 4.0);
  REQUIRE(f.ctx.store().undo());
  f.d.step();
  CHECK(f.regions().size() == 2);
}

TEST_CASE("groove strip: a bracket opens its one region above its track; opening edits nothing") {
  Fixture f;
  f.create();  // Drums + Bass
  (void)f.d.press("Escape");
  f.d.step();
  f.d.tree().layoutNow();
  CHECK_FALSE(f.arr->grooveStripOpen());
  CHECK(f.regions().size() == 2);
  CHECK(f.arr->selection().time.has_value());  // Esc closed the strip only
  // Bass alone selected: its bracket shows; a click opens Bass's region alone, inline above Bass.
  f.headerClick("Bass", mod::kNone);
  const doc::TrackId bass = f.trackId("Bass");
  const Rect b = f.arr->grooveBracketRect(bass, kBar);
  REQUIRE(b.x1 > b.x0);
  CHECK_FALSE(f.arr->grooveBracketRect(f.trackId("Drums"), kBar).x1 > f.arr->grooveBracketRect(f.trackId("Drums"), kBar).x0);
  const size_t h0 = f.history();
  f.d.click({b.x0 + 12.0f, 0.5f * (b.y0 + b.y1)});
  f.d.step();
  f.d.tree().layoutNow();
  REQUIRE(f.arr->grooveStripOpen());
  CHECK(f.history() == h0);
  CHECK(f.arr->grooveStrip().inlined());
  REQUIRE(f.arr->grooveStrip().targets().size() == 1);
  CHECK(f.arr->grooveStrip().targets()[0] == bass);
  CHECK(f.d.rect(f.strip()).bottom() == f.arr->rowLaneRect(static_cast<int32_t>(f.row("Bass"))).y);
  // Its edits reach Bass only (the regions are independent once the set closed).
  f.pick("period", "Bar");
  CHECK(f.regionOf(bass).groove.period == kBar);
  CHECK(f.regionOf(f.trackId("Drums")).groove.period == kQ);
  // Delete: Bass's region only.
  f.d.click(mid(f.d.rect(f.chip("delete"))));
  f.d.step();
  REQUIRE(f.regions().size() == 1);
  CHECK(f.regions().front().target == f.trackId("Drums"));
}

TEST_CASE("groove strip: no track selected: the chip refuses with a reason (a groove belongs to a track)") {
  Fixture f;
  f.selectRange();
  ArrangementView::Selection s = f.arr->selection();
  s.tracks.clear();
  f.arr->setSelection(s);
  f.d.step();
  const size_t h0 = f.history();
  f.clickChip();
  CHECK_FALSE(f.arr->grooveStripOpen());
  CHECK(f.regions().empty());
  CHECK(f.history() == h0);
  CHECK(f.ctx.status().find("Groove: select the tracks") != std::string::npos);
}

TEST_CASE("groove strip: a selected group stands for itself and every track inside it (one section each, one undo step)") {
  Fixture f;
  // Keys holds Piano and Pads; Pads holds Strings.
  const doc::TrackId keys = f.trackId("Keys");
  std::vector<doc::TrackId> want{keys};
  struct Inside {
    std::vector<doc::TrackId>& out;
    void operator()(const doc::Track& t) {
      for (const doc::TrackPtr& c : t.children) {
        out.push_back(c->id);
        (*this)(*c);
      }
    }
  } inside{want};
  inside(*doc::findTrackPtr(*f.ctx.doc(), keys));
  REQUIRE(want.size() >= 3);
  REQUIRE(std::find(want.begin(), want.end(), f.trackId("Strings")) != want.end());
  f.selectRange();
  ArrangementView::Selection s = f.arr->selection();
  s.tracks = {keys};
  f.arr->setSelection(s);
  f.d.step();
  const size_t h0 = f.history();
  f.clickChip();
  REQUIRE(f.arr->grooveStripOpen());
  CHECK(f.history() == h0 + 1);
  REQUIRE(f.regions().size() == want.size());
  for (const doc::TrackId t : want) {
    CAPTURE(t.value);
    CHECK(f.regionOf(t).range.end == 5 * kBar);
  }
  const GrooveStrip& gs = f.arr->grooveStrip();
  CHECK_FALSE(gs.inlined());
  CHECK(dynamic_cast<Label*>(f.d.find(f.chip("target")))->text() == std::to_string(want.size()) + " tracks");
  CHECK_FALSE(gs.dimsRow(f.arr->rows(), f.row("Keys")));
  CHECK_FALSE(gs.dimsRow(f.arr->rows(), f.row("Piano")));
  CHECK_FALSE(gs.dimsRow(f.arr->rows(), f.row("Strings")));
  CHECK(gs.dimsRow(f.arr->rows(), f.row("Drums")));
  CHECK(gs.dimsRow(f.arr->rows(), f.row("Bass")));
}

TEST_CASE("groove sections: a track's display warp is its own sections only (nothing inherited from its groups)") {
  Fixture f;
  // Strings sits in Pads in Keys; Piano in Keys. Keys: off-beats at 1/4 over bars 3–4; Strings: at 3/4 over bar 4;
  // Bass: at 2/3 over bars 1–8.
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
  add(bass, 0, 8 * kBar, 1.0 / 3.0);
  add(keys, 2 * kBar, 4 * kBar, -0.5);
  add(strings, 3 * kBar, 4 * kBar, 0.5);
  auto offBeat = [&](doc::TrackId t, Ticks bar) {
    TrackRegionWarp w;
    (void)w.update(*f.ctx.doc(), t);
    return w.warp().fwd(bar * kBar + kQ / 2) - bar * kBar;
  };
  CHECK(offBeat(strings, 3) == 3 * kQ / 4);  // its own
  CHECK(offBeat(strings, 2) == kQ / 2);      // Keys' section does not reach it
  CHECK(offBeat(strings, 0) == kQ / 2);
  CHECK(offBeat(piano, 3) == kQ / 2);        // nor Piano
  CHECK(offBeat(keys, 2) == kQ / 4);         // the group's own lane
  CHECK(offBeat(bass, 3) == 2 * kQ / 3);
  CHECK(offBeat(bass, 9) == kQ / 2);         // past its section: straight
  // update() recompiles only when the sections changed (not on any other document change).
  TrackRegionWarp w;
  CHECK(w.update(*f.ctx.doc(), bass));
  CHECK_FALSE(w.update(*f.ctx.doc(), bass));
  REQUIRE(f.ctx.store().dispatch(doc::AddLocator{{f.ctx.store().ids().locator(), 2 * kBar, "Here"}}).ok());
  CHECK_FALSE(w.update(*f.ctx.doc(), bass));
  add(bass, 9 * kBar, 10 * kBar, 0.5);
  CHECK(w.update(*f.ctx.doc(), bass));
  CHECK(w.warp().fwd(9 * kBar + kQ / 2) - 9 * kBar == 3 * kQ / 4);
}

namespace {
void checkGrooveGolden(const char* name) {
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize(name, w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene(name, views::test::fixtureDir("arrangement"), w, h, {}, o);
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const std::string file = std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + name + ".png";
  auto ref = readPng(file);
  if (!ref) (void)writePng(std::string(name) + ".actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden(name, *img, *ref, true, &d));
  MESSAGE(std::string(name) << ": " << pq::ui::test::describe(d));
}
}  // namespace

// Two tracks: the strip under the ruler (division lines), the other rows dimmed.
TEST_CASE("render: arrangement-groove over tests/views/fixtures/arrangement matches the golden image") { checkGrooveGolden("arrangement-groove"); }
// One track: the strip inline above Bass's row (GR.11).
TEST_CASE("render: arrangement-groove-track over tests/views/fixtures/arrangement matches the golden image") {
  checkGrooveGolden("arrangement-groove-track");
}
