// GR.8 / GR.12 / GR.14: the arrangement's grooves (docs/plans/GR.md "Round 3", "GR.14"), driven through the real
// window dispatch. The strip (always under the ruler): a time selection's Groove chip opens it on the selected tracks
// with a DRAFT (nothing stored, groove mode on; a selected group = it and every track inside it; no track selected:
// refused with a reason); the first warp stores one section per track in one undo step; a node drag (snap, one undo
// step, Esc) and the header values edit every section of the set alike; its targets are highlighted and the other
// rows dimmed (pixel probes); Ctrl-clicked headers keep the time selection; Esc closes; a bracket in the ruler opens
// its one section; Delete removes the set; undo closes a strip whose sections went. Groove mode (G): the rows'
// overlays: a node drag on a row (one track; a multi-track set: all move, one undo step; Esc), a range drag over rows
// opens the draft and the first warp on a row stores it on every selected track, a click on a section opens its set,
// the clips' body gestures are replaced, leaving the mode closes the strip; note previews drawn as played; the
// `arrangement-groove` / `arrangement-groove-mode` goldens.
// GL.5: grooves are named project grooves the tracks use (docs/plans/BR14.md "GL.5"). The fixture gives every track its
// OWN groove (named after it), so the per-track behaviour these tests check is the per-groove one; the strip's targets
// are grooves (Fixture::grooveOf). The GL.5 cases at the end use the Master and shared grooves.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

#include "pq/document/commands.h"
#include "pq/document/edit_notes.h"
#include "pq/document/region_groove.h"
#include "pq/ui/controls.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/ui/theme.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/fake_transport.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_scenes.h"
#include "../../src/views/src/arrangement/groove_strip.h"
#include "../../src/views/src/common/groove_chip.h"
#include "../../src/views/src/common/groove_controls.h"
#include "../../src/views/src/common/region_warp.h"
#include "../ui/golden_check.h"
#include "views_test_util.h"
#include "../document/groove_util.h"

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
  // The groove track `t` uses (its own, see the top).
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
  size_t row(std::string_view name) const {
    for (size_t i = 0; i < arr->rows().size(); ++i)
      if (arr->rows()[i].track->name == name) return i;
    FAIL("no row " << name);
    return 0;
  }
  const doc::GrooveSection& regionOf(doc::TrackId t) const {
    for (const doc::GrooveSection& r : doc::findGroove(*ctx.doc(), grooveOf(t))->sections)
      if (r.range.start == kBar) return r;
    FAIL("no region");
    return doc::findGroove(*ctx.doc(), grooveOf(t))->sections.front();
  }
  // The strip's lane and its chips: always under the ruler (the view's children).
  std::string strip() const { return path("groove-strip"); }
  std::string chip(std::string_view control) const { return path("groove-header/") + std::string(control); }
  // A stored section (the model's op, one undo step).
  void add(doc::TrackId target, Ticks a, Ticks b, const doc::Groove& g) {
    doc::GrooveSection r;
    r.range = {a, b};
    r.groove.beat = g;
    auto e = doc::ops::addGrooveSection(*ctx.doc(), grooveOf(target), r);
    REQUIRE(e.ok());
    REQUIRE(ctx.store().dispatch(e->command).ok());
    d.step();
  }
  // The first node of the cycle at `cycle`, on `name`'s ROW (groove mode).
  Vec2 rowNode(std::string_view name, Ticks cycle) const {
    const Vec2 n = arr->grooveRowNodePos(trackId(name), cycle, 0);
    REQUIRE((n.x != 0.0f || n.y != 0.0f));
    return n;
  }
  // The open set's first warp, in the strip: the off-beat node of the cycle at bar 2 to 2/3 of the beat.
  void warpInStrip() {
    const Vec2 n0 = arr->grooveNodePos(kBar, 0);
    d.drag(n0, {arr->xOfTick(static_cast<double>(kBar) + 2.0 * kQ / 3.0) + 2.0f, n0.y}, 6);
    d.step();
    d.tree().layoutNow();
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
  static double luma(const Image& im, Vec2 p) {
    const uint8_t* px = im.pixel(static_cast<uint32_t>(p.x), static_cast<uint32_t>(p.y));
    return 0.299 * px[0] + 0.587 * px[1] + 0.114 * px[2];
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

TEST_CASE("groove strip: the chip opens a draft on the selected tracks under the ruler (groove mode on, nothing stored); the first warp stores it in one undo step") {
  Fixture f;
  CHECK(f.arr->grooveChipRect().x1 <= f.arr->grooveChipRect().x0);  // no time selection: no chip
  CHECK_FALSE(f.arr->grooveStripOpen());
  CHECK_FALSE(f.arr->grooveMode());
  CHECK(f.arr->grooveLaneWidget().visible() == false);
  const IRect lanesBefore = f.arr->lanesViewport();
  f.selectRange();
  const size_t h0 = f.history();
  f.clickChip();
  REQUIRE(f.arr->grooveStripOpen());
  CHECK(f.arr->grooveMode());  // the chip turns groove mode on
  const GrooveStrip& gs = f.arr->grooveStrip();
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass");
  // A draft: Drums and Bass over bars 2-5, a beat of straight eighths; the document is untouched.
  REQUIRE(gs.draft());
  CHECK(f.regions().empty());
  CHECK(f.history() == h0);
  REQUIRE(gs.targets().size() == 2);
  CHECK(gs.targets()[0] == f.grooveOf(drums));
  CHECK(gs.targets()[1] == f.grooveOf(bass));
  REQUIRE(gs.region() != nullptr);
  CHECK(gs.region()->range.start == kBar);
  CHECK(gs.region()->range.end == 5 * kBar);
  CHECK(gs.region()->groove.beat == doc::grooveDivide(kQ, 2));
  CHECK(gs.region()->warpsAutomation);
  // The strip sits under the ruler (the lanes moved down by its height), its chips beside it; it says what it edits.
  CHECK(f.arr->grooveLaneWidget().parent() == f.arr);
  const IRect strip = f.d.rect(f.strip());
  CHECK(strip.h > 100);
  CHECK(f.arr->lanesViewport().y >= lanesBefore.y + strip.h);
  CHECK(f.d.find(f.chip("swing"))->visible());
  auto* label = dynamic_cast<Label*>(f.d.find(f.chip("target")));
  REQUIRE(label != nullptr);
  CHECK(label->text() == "2 grooves");  // GL.5: each track its own (the fixture)
  // Every other row is dimmed while it is open; the targets are not.
  CHECK(gs.dimming());
  CHECK_FALSE(gs.dimsRow(f.arr->rows(), f.row("Drums")));
  CHECK_FALSE(gs.dimsRow(f.arr->rows(), f.row("Bass")));
  CHECK(gs.dimsRow(f.arr->rows(), f.row("Keys")));
  CHECK(gs.dimsRow(f.arr->rows(), f.row("Piano")));
  // Header edits that keep it straight change the draft only: the automation toggle, a bar period.
  auto* autom = dynamic_cast<Toggle*>(f.d.find(f.chip("automation")));
  REQUIRE(autom != nullptr);
  f.d.click(mid(f.d.rect(f.chip("automation"))));
  f.d.step();
  CHECK_FALSE(gs.region()->warpsAutomation);
  f.pick("period", "Bar");
  CHECK(gs.region()->groove.bar.period == kBar);
  f.pick("period", "Beat");
  CHECK(gs.draft());
  CHECK(f.regions().empty());
  CHECK(f.history() == h0);
  // The first warp stores the section on both tracks: one undo step.
  f.warpInStrip();
  CHECK_FALSE(gs.draft());
  REQUIRE(f.regions().size() == 2);
  for (const doc::TrackId t : {drums, bass}) {
    const doc::GrooveSection& r = f.regionOf(t);
    CHECK(r.range.start == kBar);
    CHECK(r.range.end == 5 * kBar);
    REQUIRE(doc::grooveNodes(r.groove.beat).size() == 1);
    CHECK(doc::grooveNodes(r.groove.beat)[0].dst == 2 * kQ / 3);
    CHECK_FALSE(r.warpsAutomation);
  }
  CHECK(f.history() == h0 + 1);
  CHECK(f.arr->grooveStripOpen());
  // One undo takes both sections back, and the strip closes with them; groove mode stays on.
  REQUIRE(f.ctx.store().undo());
  f.d.step();
  f.d.tree().layoutNow();
  CHECK(f.regions().empty());
  CHECK_FALSE(f.arr->grooveStripOpen());
  CHECK_FALSE(gs.dimming());
  CHECK(f.arr->grooveMode());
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
    const doc::GrooveSection& r = f.regionOf(t);
    REQUIRE(doc::grooveNodes(r.groove.beat).size() == 1);
    CHECK(doc::grooveNodes(r.groove.beat)[0].src == kQ / 2);
    CHECK(doc::grooveNodes(r.groove.beat)[0].dst == 2 * kQ / 3);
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
  const Ticks free = doc::grooveNodes(f.regionOf(drums).groove.beat)[0].dst;
  CHECK(std::abs(static_cast<double>(free) - 0.58 * static_cast<double>(kQ)) < 0.02 * static_cast<double>(kQ));
  CHECK(f.regionOf(bass).groove.beat == f.regionOf(drums).groove.beat);
  CHECK(f.history() == h0 + 2);
  // One undo puts both back as they were after the first drag.
  REQUIRE(f.ctx.store().undo());
  f.d.step();
  CHECK(doc::grooveNodes(f.regionOf(drums).groove.beat)[0].dst == 2 * kQ / 3);
  CHECK(doc::grooveNodes(f.regionOf(bass).groove.beat)[0].dst == 2 * kQ / 3);
  REQUIRE(f.ctx.store().redo());
  f.d.step();
  // Esc during a drag: the document as at the press, no history; the strip stays open.
  const doc::Groove before = f.regionOf(drums).groove.beat;
  const Vec2 p = f.arr->grooveNodePos(kBar, 0);
  REQUIRE(f.d.down(p));
  REQUIRE(f.d.move({p.x - 8.0f, p.y}));
  REQUIRE(f.d.move({p.x - 12.0f, p.y}));
  f.d.step();  // a frame: the live preview reaches the document (both regions)
  CHECK_FALSE(f.regionOf(drums).groove.beat == before);
  CHECK(f.regionOf(bass).groove.beat == f.regionOf(drums).groove.beat);
  (void)f.d.press("Escape");
  (void)f.d.up({p.x - 12.0f, p.y});
  f.d.step();
  CHECK(f.regionOf(drums).groove.beat == before);
  CHECK(f.regionOf(bass).groove.beat == before);
  CHECK(f.history() == h0 + 2);
  CHECK(f.arr->grooveStripOpen());
}

TEST_CASE("groove strip: Esc during a draft's first warp puts the draft back (nothing stored, no history)") {
  Fixture f;
  f.create();
  const size_t h0 = f.history();
  const Vec2 p = f.arr->grooveNodePos(kBar, 0);
  REQUIRE(f.d.down(p));
  REQUIRE(f.d.move({p.x + 8.0f, p.y}));
  REQUIRE(f.d.move({p.x + 12.0f, p.y}));
  f.d.step();  // the preview stored both sections inside the gesture
  CHECK(f.regions().size() == 2);
  (void)f.d.press("Escape");
  (void)f.d.up({p.x + 12.0f, p.y});
  f.d.step();
  CHECK(f.regions().empty());
  CHECK(f.history() == h0);
  REQUIRE(f.arr->grooveStripOpen());
  CHECK(f.arr->grooveStrip().draft());
  CHECK(f.arr->grooveStrip().region()->groove.beat == doc::grooveDivide(kQ, 2));
}

TEST_CASE("groove strip: the swing fader swings every region of the set (one undo step), its value shown as a number") {
  Fixture f;
  f.create();
  auto* swing = dynamic_cast<Fader*>(f.d.find(f.chip("swing")));
  REQUIRE(swing != nullptr);
  auto* number = dynamic_cast<Label*>(f.d.find(f.chip("swing-value")));
  REQUIRE(number != nullptr);
  CHECK(number->text() == "0%");
  const size_t h0 = f.history();
  const Vec2 from = mid(swing->thumbRect());
  const IRect track = f.d.rect(f.chip("swing"));
  f.d.drag(from, {from.x + 0.3f * static_cast<float>(track.w), from.y}, 6);
  f.d.step();
  CHECK(swing->value() > 0.0);
  CHECK(number->text() == std::to_string(std::lround(swing->value())) + "%");
  const doc::Groove want = doc::grooveSwing(doc::grooveDivide(kQ, 2), doc::grooveSwingOfPercent(swing->value()));
  REQUIRE(f.regions().size() == 2);  // the draft's first warp
  for (const doc::TrackId t : {f.trackId("Drums"), f.trackId("Bass")}) {
    REQUIRE(doc::grooveNodes(f.regionOf(t).groove.beat).size() == 1);
    CHECK(doc::grooveNodes(f.regionOf(t).groove.beat)[0].dst == doc::grooveNodes(want)[0].dst);
    CHECK(doc::grooveNodes(f.regionOf(t).groove.beat)[0].dst > kQ / 2);
  }
  CHECK(f.history() == h0 + 1);
}

// BR.AD (ticket 12-13_17-49-23): Ctrl+wheel zoom left the strip painted at the old scale (markAxisDirty did not damage it).
TEST_CASE("BR.AD groove strip: Ctrl+wheel zoom (real dispatch) repaints the strip; its nodes sit at the new scale") {
  Fixture f;
  f.createStored();
  f.d.step();
  const IRect strip = f.d.rect(f.strip());
  REQUIRE(strip.w > 0);
  const double z0 = f.arr->pxPerTick();
  const Vec2 at = {f.arr->xOfTick(3.0 * kBar), f.bodyY("Drums")};
  REQUIRE(f.d.wheel(at, 2.0f, 0.0f, mod::kCtrl));
  REQUIRE(f.arr->pxPerTick() != doctest::Approx(z0));
  f.d.tree().layoutNow();
  // The frame's damage (disjoint rects) covers the whole strip, not only the rulers and the lanes.
  REQUIRE_FALSE(f.d.tree().damage().full());
  int64_t covered = 0;
  for (const ClipRect& r : f.d.tree().damage().rects()) {
    const IRect i = intersect(strip, IRect{r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0});
    covered += i.empty() ? 0 : static_cast<int64_t>(i.w) * i.h;
  }
  CHECK(covered == static_cast<int64_t>(strip.w) * strip.h);
  // And the painted node is where the new axis puts it: the off-beat node of bar 2's first beat, at 2/3 of the beat.
  f.d.step();
  const Vec2 n0 = f.arr->grooveNodePos(kBar, 0);
  CHECK(std::abs(n0.x - f.arr->xOfTick(static_cast<double>(kBar) + 2.0 * kQ / 3.0)) <= 2.0f);
}

TEST_CASE("GM.2 groove strip: Divisions store the draft; the MOS list, the hardness slider and Reset edit every section of the set") {
  Fixture f;
  f.create();  // a draft on Drums and Bass: a beat of two eighths
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass");
  size_t h = f.history();
  auto* div = dynamic_cast<DragBox*>(f.d.find(f.chip("divisions")));
  auto* mos = dynamic_cast<Dropdown*>(f.d.find(f.chip("mos")));
  auto* hard = dynamic_cast<groove::HardnessSlider*>(f.d.find(f.chip("hardness")));
  auto* reset = dynamic_cast<Button*>(f.d.find(f.chip("reset")));
  REQUIRE(div != nullptr);
  REQUIRE(mos != nullptr);
  REQUIRE(hard != nullptr);
  REQUIRE(reset != nullptr);
  CHECK(div->value() == 2.0);
  CHECK_FALSE(hard->enabled());
  // Divisions to 4: a straight section on both tracks (it declares their grid there), one undo step.
  const float perUnit = static_cast<float>(div->spec().dragPixels / (div->spec().max - div->spec().min));
  const Vec2 c = mid(div->rect());
  f.d.drag(c, {c.x, c.y - 2.2f * perUnit}, 8);
  f.d.step();
  f.d.tree().layoutNow();
  REQUIRE(f.regions().size() == 2);
  CHECK_FALSE(f.arr->grooveStrip().draft());
  CHECK(f.history() == ++h);
  for (const doc::TrackId t : {drums, bass}) {
    CHECK(f.regionOf(t).groove.beat.divisions == 4);
    CHECK(doc::grooveIsStraight(f.regionOf(t).groove.beat));
  }
  // The MOS list of 4, and a pick: 1L 3s at 2:1 on both — the first node at 2/5 of the beat.
  REQUIRE(mos->items().size() == 3);  // GC.1: "—", 1L 3s, 2L 2s (3L 1s is 1L 3s left of centre)
  CHECK(mos->items()[2] == "2L 2s");
  f.pick("mos", "1L 3s");
  CHECK(f.history() == ++h);
  for (const doc::TrackId t : {drums, bass}) {
    const doc::Groove& g = f.regionOf(t).groove.beat;
    CHECK(g.mos == doc::GrooveMos{1, 3, 0});
    CHECK(g.hardness == doc::grooveHardnessOfRatio(2, 1));
    CHECK(doc::grooveNodes(g)[0] == doc::GrooveNode{kQ / 4, 2 * kQ / 5});
  }
  CHECK(hard->enabled());
  CHECK(hard->ratioText() == "2:1");
  // Hardness dragged onto 4:1 (snaps), both tracks, one undo step.
  const float hy = mid(hard->rect()).y;
  f.d.drag({hard->xOf(1.0 / 3.0), hy}, {hard->xOf(0.6) + 1.0f, hy}, 8);
  f.d.step();
  CHECK(hard->ratioText() == "4:1");
  CHECK(f.history() == ++h);
  for (const doc::TrackId t : {drums, bass}) {
    CHECK(f.regionOf(t).groove.beat.hardness == doc::grooveHardnessOfRatio(4, 1));
    CHECK(doc::grooveNodes(f.regionOf(t).groove.beat)[0].dst == 4 * kQ / 7);
  }
  // A node moved by hand in the strip (Shift: free), then the hardness back to 2:1: the offset stays, on both.
  f.d.tree().layoutNow();
  const Vec2 n1 = f.arr->grooveNodePos(kBar, 1);
  f.d.drag(n1, {n1.x + 5.0f, n1.y}, 6, mod::kShift);
  f.d.step();
  const std::vector<Ticks> off = f.regionOf(drums).groove.beat.offsets;
  REQUIRE(off.size() == 3);
  CHECK(off[1] > 0);
  CHECK(f.regionOf(bass).groove.beat.offsets == off);
  CHECK(reset->enabled());
  CHECK(f.history() == ++h);
  f.d.drag({hard->xOf(0.6), hy}, {hard->xOf(1.0 / 3.0), hy}, 8);
  f.d.step();
  CHECK(f.history() == ++h);
  for (const doc::TrackId t : {drums, bass}) {
    const doc::Groove& g = f.regionOf(t).groove.beat;
    CHECK(g.hardness == doc::grooveHardnessOfRatio(2, 1));
    CHECK(g.offsets == off);
    CHECK(doc::grooveNodes(g)[1].dst == 3 * kQ / 5 + off[1]);
  }
  // Reset: the hand offsets go on both; the MOS and hardness stay.
  f.d.click(mid(reset->rect()));
  f.d.step();
  CHECK(f.history() == ++h);
  for (const doc::TrackId t : {drums, bass}) {
    CHECK(f.regionOf(t).groove.beat.offsets.empty());
    CHECK(f.regionOf(t).groove.beat.mos == doc::GrooveMos{1, 3, 0});
  }
  CHECK_FALSE(reset->enabled());
}

TEST_CASE("groove strip: the automation toggle and the period edit every region of the set") {
  Fixture f;
  f.createStored();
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
  // Period: Bar (GL.1) edits the BAR layer over one bar — off until now, it comes on straight (the grid's divisions
  // over the bar); the beat layer keeps its swing; the range still 4 bars from its start; both tracks.
  const doc::Groove beatBefore = f.regionOf(drums).groove.beat;
  f.pick("period", "Bar");
  CHECK(f.arr->grooveStrip().layer() == doc::GrooveLayer::Bar);
  for (const doc::TrackId t : {drums, bass}) {
    const doc::GrooveSection& r = f.regionOf(t);
    CHECK(r.groove.bar.period == kBar);
    CHECK(doc::grooveIsStraight(r.groove.bar));
    CHECK(r.groove.beat == beatBefore);
    CHECK(r.range.start == kBar);
    CHECK(r.range.end == 5 * kBar);
    CHECK_FALSE(r.warpsAutomation);
  }
  CHECK(f.regions().size() == 2);
  CHECK(f.history() == ++h);
  CHECK(f.arr->grooveStripOpen());
}

TEST_CASE("GL.1 groove strip: the Bar | Beat switch, 4 Bars, the span as text; both layers play composed") {
  Fixture f;
  f.createStored();  // Drums + Bass: the beat layer swung to the triplet (2 divisions), the bar layer off
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass");
  GrooveStrip& gs = f.arr->grooveStrip();
  auto span = [&] {
    auto* l = dynamic_cast<Label*>(f.d.find(f.chip("span")));
    REQUIRE(l != nullptr);
    return std::string(l->text());
  };
  CHECK(gs.layer() == doc::GrooveLayer::Beat);
  CHECK(span() == "2 per beat");  // GL.6: a lone beat layer
  const doc::Groove beat = f.regionOf(drums).groove.beat;
  CHECK_FALSE(gs.showsComposed());  // one layer warps: nothing composed to draw
  // The switch: the bar layer (off: its default, straight, GL.6: the signature's 4 beats), nothing stored.
  size_t h = f.history();
  f.d.click(mid(f.d.rect(f.chip("layer-bar"))));
  f.d.step();
  CHECK(gs.layer() == doc::GrooveLayer::Bar);
  CHECK(f.history() == h);
  CHECK(span() == "4 \xC3\x97 2 over 1 bar");
  CHECK(gs.showsComposed());  // the beat layer warps under the edited bar layer
  // 4 Bars: the bar layer over 4 bars (stored, both tracks; the section is already 4 bars long).
  f.pick("period", "4 Bars");
  CHECK(f.history() == ++h);
  for (const doc::TrackId t : {drums, bass}) {
    CHECK(f.regionOf(t).groove.bar.period == 4 * kBar);
    CHECK(f.regionOf(t).groove.beat == doc::grooveSetPeriod(beat, kBar));  // GL.6: nested in the 4 beats, a bar each
    CHECK(f.regionOf(t).range.end == 5 * kBar);
  }
  CHECK(span() == "4 \xC3\x97 2 over 4 bars");
  // A MOS on the bar layer: the span names it; the beat layer keeps its swing.
  REQUIRE(gs.setGroove(doc::grooveSetMos(gs.shown(), 1, 3), "Groove MOS"));
  f.d.step();
  CHECK(f.history() == ++h);
  CHECK(span() == "4 \xC3\x97 2 \xC2\xB7 1L 3s over 4 bars");
  for (const doc::TrackId t : {drums, bass}) {
    CHECK(f.regionOf(t).groove.bar.mos == doc::GrooveMos{1, 3, 0});
    CHECK(f.regionOf(t).groove.beat == doc::grooveSetPeriod(beat, kBar));
  }
  // What plays: the bar layer applied to the beat layer's output (each track's note warp).
  const doc::RegionWarps w(*f.ctx.doc());
  WarpPool pa, pb;
  const doc::GrooveSection& r = f.regionOf(drums);
  const TimeWarp a = pa.view(pa.addWarp(std::vector<WarpPiece>{{doc::addGrooveCycle(pa, r.groove.bar), kBar, 5 * kBar, kBar}}));
  const TimeWarp b = pb.view(pb.addWarp(std::vector<WarpPiece>{{doc::addGrooveCycle(pb, r.groove.beat), kBar, 5 * kBar, kBar}}));
  for (Ticks x = kBar; x < 5 * kBar; x += kQ / 4) CHECK(std::abs(w.noteWarp(drums).fwd(x) - a.fwd(b.fwd(x))) <= 2);
  // Beat again (the menu's Beat): the beat layer edited; the span says so.
  f.pick("period", "Beat");
  CHECK(gs.layer() == doc::GrooveLayer::Beat);
  CHECK(span() == "4 × 2 over 4 bars");  // (GL.6: the section's meter)
  CHECK(gs.showsComposed());  // now the bar layer warps under it
  // The rows draw the edited layer's nodes (the beat layer's off-beat at 2/3 of its beat: GL.6, a bar here).
  const Vec2 n = f.rowNode("Drums", kBar);
  CHECK(std::abs(n.x - f.arr->xOfTick(static_cast<double>(kBar) + 2.0 * kBar / 3.0)) < 2.0f);
}

TEST_CASE("groove strip: one track selected: the strip is under the ruler too; a drag edits that track alone") {
  Fixture f;
  const int32_t bassRow = static_cast<int32_t>(f.row("Bass")), drumsRow = static_cast<int32_t>(f.row("Drums"));
  const IRect lanesBefore = f.arr->lanesViewport();
  const IRect bassBefore = f.arr->rowLaneRect(bassRow), drumsBefore = f.arr->rowLaneRect(drumsRow);
  f.selectRow("Bass");
  const size_t h0 = f.history();
  f.clickChip();
  REQUIRE(f.arr->grooveStripOpen());
  const doc::TrackId bass = f.trackId("Bass");
  const GrooveStrip& gs = f.arr->grooveStrip();
  REQUIRE(gs.targets().size() == 1);
  CHECK(gs.targets()[0] == f.grooveOf(bass));
  // Under the ruler, never among the rows (GR.14: the inline placement is gone): the strip is the view's child at the
  // top of the lanes' columns, the track list starts below it and every row moved down by its height alike.
  CHECK(f.arr->grooveLaneWidget().parent() == f.arr);
  CHECK(f.arr->grooveHeaderWidget().parent() == f.arr);
  const IRect strip = f.d.rect(f.strip());
  CHECK(strip.h > 100);
  CHECK(strip.y == lanesBefore.y);
  CHECK(f.arr->lanesViewport().y == strip.bottom());
  CHECK(f.arr->rowLaneRect(drumsRow).y == drumsBefore.y + strip.h);
  CHECK(f.arr->rowLaneRect(bassRow).y == bassBefore.y + strip.h);
  CHECK(f.arr->rowLaneRect(bassRow).y == f.arr->rowLaneRect(drumsRow).bottom());  // no gap between the rows
  CHECK(strip.x == f.arr->lanesViewport().x);
  const IRect chips = f.d.rect(path("groove-header"));
  CHECK(chips.y == strip.y);
  CHECK(chips.x >= strip.right());
  CHECK(dynamic_cast<Label*>(f.d.find(f.chip("target")))->text() == "Bass \xC2\xB7 1 track");  // GL.5: the groove, its users
  // One track dims the others too.
  CHECK(gs.dimming());
  CHECK_FALSE(gs.dimsRow(f.arr->rows(), f.row("Bass")));
  CHECK(gs.dimsRow(f.arr->rows(), f.row("Drums")));
  // A node drag: Bass's section only.
  const Vec2 n0 = f.arr->grooveNodePos(kBar, 0);
  CHECK(n0.y > static_cast<float>(strip.y));
  CHECK(n0.y < static_cast<float>(strip.bottom()));
  f.d.drag(n0, {f.arr->xOfTick(static_cast<double>(kBar) + 2.0 * kQ / 3.0) + 2.0f, n0.y}, 6);
  f.d.step();
  REQUIRE(f.regions().size() == 1);
  CHECK(f.regions().front().target == bass);
  CHECK(doc::grooveNodes(f.regions().front().groove.beat)[0].dst == 2 * kQ / 3);
  CHECK(f.history() == h0 + 1);
  // Esc closes it: the rows go back; groove mode stays on.
  (void)f.d.press("Escape");
  f.d.step();
  f.d.tree().layoutNow();
  CHECK_FALSE(f.arr->grooveStripOpen());
  CHECK(f.arr->grooveMode());
  CHECK(f.arr->rowLaneRect(bassRow).y == bassBefore.y);
}

TEST_CASE("groove strip: Ctrl-clicked headers: tracks that are not neighbours; targets highlighted, the rest dimmed (pixels); Delete removes them all") {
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
  f.warpInStrip();
  REQUIRE(f.regions().size() == 2);
  CHECK(f.regionOf(drums).groove.beat == f.regionOf(piano).groove.beat);
  CHECK(f.history() == h0 + 1);
  // Dimmed: Bass, the group Keys (not a target itself) and Pads / Strings; not Drums or Piano.
  const GrooveStrip& gs = f.arr->grooveStrip();
  CHECK_FALSE(gs.dimsRow(f.arr->rows(), f.row("Drums")));
  CHECK_FALSE(gs.dimsRow(f.arr->rows(), f.row("Piano")));
  CHECK(gs.dimsRow(f.arr->rows(), f.row("Bass")));
  CHECK(gs.dimsRow(f.arr->rows(), f.row("Keys")));
  CHECK(gs.dimsRow(f.arr->rows(), f.row("Strings")));
  // Painted: a pixel of Bass's header is darker than the same spot with the strip closed (the dim); the left edge of
  // Drums's row and of its header is the accent colour (the targets' edge bar), and Bass's is not.
  REQUIRE(f.d.enableGpu().ok());
  const IRect bh = f.d.rect(path("tracks/track[" + std::to_string(f.row("Bass")) + "]"));
  const Vec2 probe{static_cast<float>(bh.right() - 6), static_cast<float>(bh.bottom() - 6)};
  const IRect dl = f.arr->rowLaneRect(static_cast<int32_t>(f.row("Drums")));
  const IRect dh = f.d.rect(path("tracks/track[" + std::to_string(f.row("Drums")) + "]"));
  const IRect bl = f.arr->rowLaneRect(static_cast<int32_t>(f.row("Bass")));
  auto open = f.d.render();
  REQUIRE(open.ok());
  const PaintResources* res = f.d.tree().resources();
  REQUIRE((res != nullptr && res->theme != nullptr));
  const Rgba accent = res->theme->accent.primary;
  auto isAccent = [&](Vec2 at) {
    const uint8_t* px = open->pixel(static_cast<uint32_t>(at.x), static_cast<uint32_t>(at.y));
    return std::abs(px[0] - static_cast<int>(redOf(accent))) <= 3 && std::abs(px[1] - static_cast<int>(greenOf(accent))) <= 3 &&
           std::abs(px[2] - static_cast<int>(blueOf(accent))) <= 3;
  };
  CHECK(isAccent({static_cast<float>(dl.x + 1), static_cast<float>(dl.y + dl.h / 2)}));
  CHECK(isAccent({static_cast<float>(dh.x + 1), static_cast<float>(dh.y + dh.h / 2)}));
  CHECK_FALSE(isAccent({static_cast<float>(bl.x + 1), static_cast<float>(bl.y + bl.h / 2)}));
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
  CHECK(Fixture::luma(*open, probe) < Fixture::luma(*plain, probe2) - 4.0);
  REQUIRE(f.ctx.store().undo());
  f.d.step();
  CHECK(f.regions().size() == 2);
}

TEST_CASE("groove strip: a bracket opens its one region; opening edits nothing") {
  Fixture f;
  f.createStored();  // Drums + Bass
  (void)f.d.press("Escape");
  f.d.step();
  f.d.tree().layoutNow();
  CHECK_FALSE(f.arr->grooveStripOpen());
  CHECK(f.regions().size() == 2);
  CHECK(f.arr->selection().time.has_value());  // Esc closed the strip only
  // Bass alone selected: its bracket shows; a click opens Bass's region alone.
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
  REQUIRE(f.arr->grooveStrip().targets().size() == 1);
  CHECK(f.arr->grooveStrip().targets()[0] == f.grooveOf(bass));
  CHECK(f.arr->grooveLaneWidget().parent() == f.arr);
  // Its edits reach Bass only (the regions are independent once the set closed).
  f.pick("period", "Bar");
  CHECK(f.regionOf(bass).groove.bar.period == kBar);  // GL.1: the bar layer, on Bass only
  CHECK(f.regionOf(f.trackId("Drums")).groove.bar.period == 0);
  CHECK(f.regionOf(f.trackId("Drums")).groove.beat.period == kQ);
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
  const GrooveStrip& gs = f.arr->grooveStrip();
  CHECK(gs.targets().size() == want.size());
  CHECK(dynamic_cast<Label*>(f.d.find(f.chip("target")))->text() == std::to_string(want.size()) + " grooves");
  f.warpInStrip();
  CHECK(f.history() == h0 + 1);
  REQUIRE(f.regions().size() == want.size());
  for (const doc::TrackId t : want) {
    CAPTURE(t.value);
    CHECK(f.regionOf(t).range.end == 5 * kBar);
  }
  CHECK_FALSE(gs.dimsRow(f.arr->rows(), f.row("Keys")));
  CHECK_FALSE(gs.dimsRow(f.arr->rows(), f.row("Piano")));
  CHECK_FALSE(gs.dimsRow(f.arr->rows(), f.row("Strings")));
  CHECK(gs.dimsRow(f.arr->rows(), f.row("Drums")));
  CHECK(gs.dimsRow(f.arr->rows(), f.row("Bass")));
}

// ---- GR.14: groove mode (the rows' overlays) ------------------------------------------------------------------------

TEST_CASE("groove mode: G toggles it (status line); it and automation mode exclude each other; leaving it closes the strip") {
  Fixture f;
  f.headerClick("Bass", mod::kNone);  // the arrangement has the keyboard
  CHECK_FALSE(f.arr->grooveMode());
  (void)f.d.press("G");
  f.d.step();
  CHECK(f.arr->grooveMode());
  CHECK(f.ctx.status().find("Groove Mode on") != std::string::npos);
  (void)f.d.press("A");  // automation mode takes the rows
  CHECK(f.arr->automation().mode());
  CHECK_FALSE(f.arr->grooveMode());
  (void)f.d.press("G");
  CHECK(f.arr->grooveMode());
  CHECK_FALSE(f.arr->automation().mode());
  // A strip opened in the mode goes with the mode.
  f.selectRange();  // (in groove mode: the release opens the draft)
  f.d.tree().layoutNow();
  REQUIRE(f.arr->grooveStripOpen());
  (void)f.d.press("G");
  f.d.step();
  f.d.tree().layoutNow();
  CHECK_FALSE(f.arr->grooveMode());
  CHECK_FALSE(f.arr->grooveStripOpen());
  CHECK(f.ctx.status().find("Groove Mode off") != std::string::npos);
}

TEST_CASE("groove mode: a node dragged on a row edits that track's section alone (one undo step); the strip opens on it when the drag ends") {
  Fixture f;
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass");
  const doc::Groove straight = doc::grooveDivide(kQ, 2);
  f.add(drums, kBar, 5 * kBar, straight);
  f.add(bass, kBar, 5 * kBar, straight);  // an equal section, but Bass is not selected
  f.arr->setSelection({});
  f.arr->setGrooveMode(true);
  f.d.step();
  const IRect lanesBefore = f.arr->lanesViewport();
  const size_t h0 = f.history();
  // The node sits on Drums's row, under the clips' title strip, at the off-beat of the cycle at bar 2.
  const Vec2 n = f.rowNode("Drums", kBar);
  const IRect row = f.arr->rowLaneRect(static_cast<int32_t>(f.row("Drums")));
  CHECK(n.x == doctest::Approx(f.arr->xOfTick(static_cast<double>(kBar) + 0.5 * kQ)).epsilon(1e-4));
  CHECK(n.y > static_cast<float>(row.y));
  CHECK(n.y < static_cast<float>(row.bottom()));
  const Vec2 to{f.arr->xOfTick(static_cast<double>(kBar) + 2.0 * kQ / 3.0) + 2.0f, n.y};
  REQUIRE(f.d.down(n));
  REQUIRE(f.d.move({0.5f * (n.x + to.x), n.y}));
  REQUIRE(f.d.move(to));
  f.d.step();  // a frame: the preview reaches the document
  CHECK(doc::grooveNodes(f.regionOf(drums).groove.beat)[0].dst == 2 * kQ / 3);
  CHECK(f.regionOf(bass).groove.beat == straight);
  // (the strip is not shown while the pointer is down: the rows stay where they are)
  f.d.tree().layoutNow();
  CHECK_FALSE(f.arr->grooveStripOpen());
  CHECK(f.arr->lanesViewport().y == lanesBefore.y);
  (void)f.d.up(to);
  f.d.step();
  f.d.tree().layoutNow();
  CHECK(doc::grooveNodes(f.regionOf(drums).groove.beat)[0].dst == 2 * kQ / 3);
  CHECK(f.regionOf(bass).groove.beat == straight);
  CHECK(f.history() == h0 + 1);
  REQUIRE(f.arr->grooveStripOpen());
  REQUIRE(f.arr->grooveStrip().targets().size() == 1);
  CHECK(f.arr->grooveStrip().targets()[0] == f.grooveOf(drums));
  REQUIRE(f.ctx.store().undo());
  f.d.step();
  CHECK(f.regionOf(drums).groove.beat == straight);
}

TEST_CASE("groove mode: a node dragged on a row of several selected tracks with equal sections moves all of them (one undo step); Esc: the drag, then the strip") {
  Fixture f;
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass"), piano = f.trackId("Piano");
  const doc::Groove straight = doc::grooveDivide(kQ, 2);
  f.add(drums, kBar, 5 * kBar, straight);
  f.add(bass, kBar, 5 * kBar, straight);
  f.add(piano, kBar, 5 * kBar, doc::grooveDivide(kQ, 4));  // selected too, but not an equal section
  f.headerClick("Drums", mod::kNone);
  f.headerClick("Bass", mod::kCtrl);
  f.headerClick("Piano", mod::kCtrl);
  f.arr->setGrooveMode(true);
  f.d.step();
  const size_t h0 = f.history();
  const Vec2 n = f.rowNode("Bass", kBar + 2 * kQ);  // any cycle
  f.d.drag(n, {f.arr->xOfTick(static_cast<double>(kBar + 2 * kQ) + 2.0 * kQ / 3.0) + 2.0f, n.y}, 6);
  f.d.step();
  f.d.tree().layoutNow();
  CHECK(doc::grooveNodes(f.regionOf(drums).groove.beat)[0].dst == 2 * kQ / 3);
  CHECK(doc::grooveNodes(f.regionOf(bass).groove.beat)[0].dst == 2 * kQ / 3);
  CHECK(f.regionOf(piano).groove.beat == doc::grooveDivide(kQ, 4));
  CHECK(f.history() == h0 + 1);
  // The strip is open on the set the drag moved (the pressed track first).
  REQUIRE(f.arr->grooveStripOpen());
  REQUIRE(f.arr->grooveStrip().targets().size() == 2);
  CHECK(f.arr->grooveStrip().targets()[0] == f.grooveOf(bass));
  CHECK(f.arr->grooveStrip().targets()[1] == f.grooveOf(drums));
  // Now a drag on a row of the strip's set moves the set whatever is selected.
  f.headerClick("Piano", mod::kNone);
  const Vec2 m = f.rowNode("Drums", kBar);
  f.d.drag(m, {f.arr->xOfTick(static_cast<double>(kBar) + 0.75 * kQ) + 1.0f, m.y}, 6);
  f.d.step();
  CHECK(doc::grooveNodes(f.regionOf(drums).groove.beat)[0].dst == 3 * kQ / 4);
  CHECK(doc::grooveNodes(f.regionOf(bass).groove.beat)[0].dst == 3 * kQ / 4);
  CHECK(f.history() == h0 + 2);
  // Esc during a row drag: both back, no history, the strip still open; a second Esc closes the strip; groove mode
  // stays on.
  const doc::Groove before = f.regionOf(drums).groove.beat;
  const Vec2 p = f.rowNode("Drums", kBar);
  REQUIRE(f.d.down(p));
  REQUIRE(f.d.move({p.x - 8.0f, p.y}));
  REQUIRE(f.d.move({p.x - 12.0f, p.y}));
  f.d.step();
  CHECK_FALSE(f.regionOf(drums).groove.beat == before);
  CHECK(f.regionOf(bass).groove.beat == f.regionOf(drums).groove.beat);
  (void)f.d.press("Escape");
  (void)f.d.up({p.x - 12.0f, p.y});
  f.d.step();
  CHECK(f.regionOf(drums).groove.beat == before);
  CHECK(f.regionOf(bass).groove.beat == before);
  CHECK(f.history() == h0 + 2);
  CHECK(f.arr->grooveStripOpen());
  (void)f.d.press("Escape");
  f.d.step();
  CHECK_FALSE(f.arr->grooveStripOpen());
  CHECK(f.arr->grooveMode());
}

TEST_CASE("groove mode: Esc during a row drag that began with the strip closed leaves it closed") {
  Fixture f;
  const doc::TrackId drums = f.trackId("Drums");
  const doc::Groove straight = doc::grooveDivide(kQ, 2);
  f.add(drums, kBar, 5 * kBar, straight);
  f.arr->setSelection({});
  f.arr->setGrooveMode(true);
  f.d.step();
  const size_t h0 = f.history();
  const Vec2 p = f.rowNode("Drums", kBar);
  REQUIRE(f.d.down(p));
  REQUIRE(f.d.move({p.x + 8.0f, p.y}));
  REQUIRE(f.d.move({p.x + 12.0f, p.y}));
  f.d.step();
  CHECK_FALSE(f.regionOf(drums).groove.beat == straight);
  (void)f.d.press("Escape");
  (void)f.d.up({p.x + 12.0f, p.y});
  f.d.step();
  f.d.tree().layoutNow();
  CHECK(f.regionOf(drums).groove.beat == straight);
  CHECK(f.history() == h0);
  CHECK_FALSE(f.arr->grooveStripOpen());
  CHECK(f.arr->grooveStrip().targets().empty());
  CHECK(f.arr->grooveMode());
}

TEST_CASE("groove mode: a range dragged over rows opens the strip on them with a draft; the first warp on a row stores it on every selected track") {
  Fixture f;
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass");
  f.arr->setGrooveMode(true);
  f.d.step();
  const size_t h0 = f.history();
  f.selectRange();  // Drums ... Bass, bars 2-5, pressed inside clips: no chip click
  f.d.tree().layoutNow();
  REQUIRE(f.arr->grooveStripOpen());
  const GrooveStrip& gs = f.arr->grooveStrip();
  REQUIRE(gs.draft());
  REQUIRE(gs.targets().size() == 2);
  CHECK(gs.targets()[0] == f.grooveOf(drums));
  CHECK(gs.targets()[1] == f.grooveOf(bass));
  CHECK(gs.region()->range.start == kBar);
  CHECK(gs.region()->range.end == 5 * kBar);
  CHECK(gs.region()->groove.beat == doc::grooveDivide(kQ, 2));
  CHECK(f.regions().empty());
  CHECK(f.history() == h0);
  // The draft shows on its rows: Bass's node is there to drag; the first warp stores both sections, one undo step.
  const Vec2 n = f.rowNode("Bass", kBar + kQ);
  f.d.drag(n, {f.arr->xOfTick(static_cast<double>(kBar + kQ) + 2.0 * kQ / 3.0) + 2.0f, n.y}, 6);
  f.d.step();
  REQUIRE(f.regions().size() == 2);
  for (const doc::TrackId t : {drums, bass}) {
    const doc::GrooveSection& r = f.regionOf(t);
    CHECK(r.range.end == 5 * kBar);
    REQUIRE(doc::grooveNodes(r.groove.beat).size() == 1);
    CHECK(doc::grooveNodes(r.groove.beat)[0].dst == 2 * kQ / 3);
  }
  CHECK(f.history() == h0 + 1);
  CHECK_FALSE(gs.draft());
  CHECK(f.arr->grooveStripOpen());
  // A new range where sections exist drafts the first existing section's groove (here: over Bass alone, bars 3-4).
  f.d.drag({f.arr->xOfTick(2.0 * kBar) + 0.5f, f.bodyY("Bass")}, {f.arr->xOfTick(4.0 * kBar) + 0.5f, f.bodyY("Bass")}, 8);
  f.d.step();
  REQUIRE(gs.draft());
  REQUIRE(gs.targets().size() == 1);
  CHECK(gs.targets()[0] == f.grooveOf(bass));
  CHECK(gs.region()->range.start == 2 * kBar);
  CHECK(gs.region()->range.end == 4 * kBar);
  CHECK(gs.region()->groove.beat == f.regionOf(bass).groove.beat);
  CHECK(f.history() == h0 + 1);
}

TEST_CASE("groove mode: a click on a section on a row opens the strip on it and on the equal sections of the other selected tracks") {
  Fixture f;
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass"), piano = f.trackId("Piano");
  const doc::Groove swung = doc::grooveSwing(doc::grooveDivide(kQ, 2), 1.0 / 3.0);
  f.add(drums, kBar, 5 * kBar, swung);
  f.add(bass, kBar, 5 * kBar, swung);
  f.add(piano, kBar, 5 * kBar, doc::grooveDivide(kQ, 4));
  f.headerClick("Drums", mod::kNone);
  f.headerClick("Bass", mod::kCtrl);
  f.headerClick("Piano", mod::kCtrl);
  f.arr->setGrooveMode(true);
  f.d.step();
  const size_t h0 = f.history();
  // On Drums's body, inside the section, away from its nodes.
  f.d.click({f.arr->xOfTick(static_cast<double>(kBar) + 1.2 * kQ), f.bodyY("Drums")});
  f.d.step();
  f.d.tree().layoutNow();
  REQUIRE(f.arr->grooveStripOpen());
  const GrooveStrip& gs = f.arr->grooveStrip();
  CHECK_FALSE(gs.draft());
  REQUIRE(gs.targets().size() == 2);  // Drums and its equal on Bass; Piano's differs
  CHECK(gs.targets()[0] == f.grooveOf(drums));
  CHECK(gs.targets()[1] == f.grooveOf(bass));
  CHECK(gs.start() == kBar);
  CHECK(f.history() == h0);
  CHECK(f.arr->selection().tracks.size() == 3);  // the track selection the set came from stays
  // Piano's own section: alone.
  f.d.click({f.arr->xOfTick(static_cast<double>(kBar) + 1.1 * kQ), f.bodyY("Piano")});
  f.d.step();
  REQUIRE(gs.targets().size() == 1);
  CHECK(gs.targets()[0] == f.grooveOf(piano));
  // A click where the track is straight opens nothing new.
  f.d.click({f.arr->xOfTick(7.0 * kBar), f.bodyY("Drums")});
  f.d.step();
  REQUIRE(gs.targets().size() == 1);
  CHECK(gs.targets()[0] == f.grooveOf(piano));
  CHECK(f.history() == h0);
}

TEST_CASE("groove mode: a drag from a clip's edge in the row body selects time instead of trimming the clip; out of the mode it trims") {
  Fixture f;
  const doc::TrackId bass = f.trackId("Bass");
  const doc::Track* t = doc::findTrackPtr(*f.ctx.doc(), bass);
  REQUIRE(t != nullptr);
  REQUIRE_FALSE(t->clips.empty());
  const Ticks end = t->clips.front().end();
  const Vec2 edge{f.arr->xOfTick(static_cast<double>(end)) - 2.0f, f.bodyY("Bass")};
  f.arr->setGrooveMode(true);
  f.d.step();
  const size_t h0 = f.history();
  f.d.drag(edge, {edge.x - 60.0f, edge.y}, 6);
  f.d.step();
  CHECK(f.history() == h0);  // nothing trimmed
  CHECK(doc::findTrackPtr(*f.ctx.doc(), bass)->clips.front().end() == end);
  REQUIRE(f.arr->selection().time.has_value());
  CHECK(f.arr->selection().time->end > f.arr->selection().time->start);
  CHECK(f.arr->grooveStripOpen());  // the range opened the draft
  f.arr->setGrooveMode(false);
  f.d.step();
  f.d.tree().layoutNow();
  const Vec2 edge2{f.arr->xOfTick(static_cast<double>(end)) - 2.0f, f.bodyY("Bass")};
  f.d.drag(edge2, {edge2.x - 60.0f, edge2.y}, 6);
  f.d.step();
  CHECK(f.history() == h0 + 1);
  CHECK(doc::findTrackPtr(*f.ctx.doc(), bass)->clips.front().end() < end);
}

TEST_CASE("groove sections: note-clip previews are drawn as played (a swung section moves the notes' pixels inside it only)") {
  Fixture f;
  REQUIRE(f.d.enableGpu().ok());
  const doc::TrackId bass = f.trackId("Bass");
  // The same section straight, then swung hard: the row's tint is the same in both, so what differs is the notes.
  f.add(bass, kBar, 5 * kBar, doc::grooveDivide(kQ, 2));
  f.d.step();
  f.d.step();
  auto a = f.d.render();
  REQUIRE(a.ok());
  f.add(bass, kBar, 5 * kBar, doc::grooveSwing(doc::grooveDivide(kQ, 2), 0.8));
  f.d.step();
  f.d.step();
  auto b = f.d.render();
  REQUIRE(b.ok());
  const IRect row = f.arr->rowLaneRect(static_cast<int32_t>(f.row("Bass")));
  const IRect view = f.arr->lanesViewport();
  const int32_t x0 = static_cast<int32_t>(f.arr->xOfTick(static_cast<double>(kBar))), x1 = static_cast<int32_t>(f.arr->xOfTick(5.0 * kBar));
  size_t inside = 0, outside = 0;
  for (int32_t y = row.y + 1; y < row.bottom() - 1; ++y)
    for (int32_t x = view.x; x < view.right(); ++x) {
      const uint8_t* pa = a->pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
      const uint8_t* pb = b->pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
      if (pa[0] == pb[0] && pa[1] == pb[1] && pa[2] == pb[2]) continue;
      ++(x >= x0 - 1 && x <= x1 + 1 ? inside : outside);
    }
  CHECK(inside > 0);
  CHECK(outside == 0);
}

TEST_CASE("groove sections: a track's display warp is its groove's sections (its own named groove wins over its groups')") {
  Fixture f;
  // Strings sits in Pads in Keys; Piano in Keys. Keys: off-beats at 1/4 over bars 3–4; Strings: at 3/4 over bar 4;
  // Bass: at 2/3 over bars 1–8.
  const doc::TrackId keys = f.trackId("Keys"), strings = f.trackId("Strings"), piano = f.trackId("Piano"), bass = f.trackId("Bass");
  auto add = [&](doc::TrackId target, Ticks a, Ticks b, double swing) {
    doc::GrooveSection r;
    r.range = {a, b};
    r.groove.beat = doc::grooveSwing(doc::grooveDivide(kQ, 2), swing);
    auto e = doc::ops::addGrooveSection(*f.ctx.doc(), f.grooveOf(target), r);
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

// The strip under the ruler on Drums + Bass (highlighted; the other rows dimmed), groove mode's overlays on the rows.
TEST_CASE("render: arrangement-groove over tests/views/fixtures/arrangement matches the golden image") { checkGrooveGolden("arrangement-groove"); }
// Groove mode alone: every row's groove over its clips (sections on Drums, Bass and Piano; flat lines elsewhere).
TEST_CASE("render: arrangement-groove-mode over tests/views/fixtures/arrangement matches the golden image") {
  checkGrooveGolden("arrangement-groove-mode");
}

namespace {
// GL.5: the groove chip in `name`'s track header (the mixer strip's side column).
groove::GrooveChip* headerChip(Fixture& f, std::string_view name) {
  Widget* hdr = f.d.find(path("tracks/track[" + std::to_string(f.row(name)) + "]"));
  REQUIRE(hdr != nullptr);
  groove::GrooveChip* found = nullptr;
  struct Find {
    groove::GrooveChip*& out;
    void operator()(Widget& w) {
      if (out != nullptr) return;
      if (auto* c = dynamic_cast<groove::GrooveChip*>(&w)) {
        out = c;
        return;
      }
      for (size_t i = 0; i < w.childCount(); ++i) (*this)(w.child(i));
    }
  } find{found};
  find(*hdr);
  REQUIRE(found != nullptr);
  return found;
}
}  // namespace

TEST_CASE("GL.5 track header groove chip: one track, or every selected track in ONE undo step (real dispatch): New Groove, Inherit, a named groove, Off") {
  Fixture f;
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass"), piano = f.trackId("Piano");
  f.headerClick("Drums", mod::kNone);
  f.headerClick("Bass", mod::kCtrl);
  REQUIRE(f.arr->selection().tracks == std::vector<doc::TrackId>{drums, bass});
  groove::GrooveChip* chip = headerChip(f, "Drums");
  REQUIRE(chip->visible());
  CHECK(chip->text() == "Drums");  // its own groove (the fixture)
  auto choose = [&](groove::GrooveChip* c, std::string_view item) {
    f.d.click(mid(c->rect()));
    f.d.step();
    views::test::clickMenuItem(f.d, f.shell->overlay(), item);
    f.d.step();
  };
  size_t h = f.history();
  choose(chip, "New Groove");
  CHECK(f.history() == ++h);
  const doc::GrooveSlot* g = doc::trackGroove(*f.ctx.doc(), drums);
  REQUIRE(g != nullptr);
  CHECK(doc::trackGroove(*f.ctx.doc(), bass) == g);  // both selected tracks, one groove
  CHECK(g->name == "Groove A");
  CHECK(chip->text() == "Groove A");
  CHECK(headerChip(f, "Bass")->text() == "Groove A");
  CHECK(doc::trackGroove(*f.ctx.doc(), piano)->name == "Piano");  // not selected: untouched
  // Inherit: both back to the Master (disabled: its dot a ring).
  choose(chip, "Inherit");
  CHECK(f.history() == ++h);
  CHECK(doc::trackGroove(*f.ctx.doc(), drums)->id == f.ctx.doc()->masterGroove);
  CHECK(doc::trackGroove(*f.ctx.doc(), bass)->id == f.ctx.doc()->masterGroove);
  CHECK(chip->text() == "Master");
  // A named groove: Piano's (shared, linked).
  choose(chip, "Piano");
  CHECK(f.history() == ++h);
  CHECK(doc::trackGroove(*f.ctx.doc(), bass)->id == doc::trackGroove(*f.ctx.doc(), piano)->id);
  // Off; then one undo puts the named groove back on both.
  choose(chip, "Off");
  CHECK(doc::trackGroove(*f.ctx.doc(), drums) == nullptr);
  CHECK(doc::trackGroove(*f.ctx.doc(), bass) == nullptr);
  CHECK(chip->text() == "Off");
  REQUIRE(f.ctx.store().undo());
  f.d.step();
  CHECK(doc::trackGroove(*f.ctx.doc(), drums)->id == doc::trackGroove(*f.ctx.doc(), piano)->id);
  // An unselected track's chip assigns it alone.
  choose(headerChip(f, "Piano"), "Off");
  CHECK(doc::trackGroove(*f.ctx.doc(), piano) == nullptr);
  CHECK(doc::trackGroove(*f.ctx.doc(), drums) != nullptr);
}

TEST_CASE("GL.5 groove strip: tracks sharing the Master are one target; the strip edits the Master (every inheriting row follows)") {
  Fixture f;
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass");
  auto inherit = doc::ops::assignGroove(*f.ctx.doc(), std::vector<doc::TrackId>{drums, bass}, doc::GrooveAssignment::inherit());
  REQUIRE(inherit.ok());
  REQUIRE(f.ctx.store().dispatch(inherit->command).ok());
  auto on = doc::ops::setGrooveEnabled(*f.ctx.doc(), f.ctx.doc()->masterGroove, true);
  REQUIRE(on.ok());
  REQUIRE(f.ctx.store().dispatch(on->command).ok());
  f.d.step();
  f.selectRange();  // the range over Drums and Bass, the chip
  f.clickChip();
  const GrooveStrip& gs = f.arr->grooveStrip();
  REQUIRE(gs.targets().size() == 1);
  CHECK(gs.targets()[0] == f.ctx.doc()->masterGroove);
  CHECK(dynamic_cast<Label*>(f.d.find(f.chip("target")))->text().rfind("Master \xC2\xB7 ", 0) == 0);
  CHECK(gs.isTarget(drums));
  CHECK(gs.isTarget(bass));
  CHECK(gs.isTarget(f.ctx.doc()->master->id));  // the master track inherits it too: a target row
  CHECK_FALSE(gs.isTarget(f.trackId("Piano")));
  const size_t h0 = f.history();
  f.warpInStrip();
  CHECK(f.history() == h0 + 1);
  const doc::GrooveSlot& m = *doc::masterGrooveOf(*f.ctx.doc());
  REQUIRE(m.sections.size() == 1);
  CHECK(doc::grooveNodes(m.sections[0].groove.beat)[0].dst == 2 * kQ / 3);
  // Both rows play it (one shared warp).
  for (const doc::TrackId t : {drums, bass}) {
    TrackRegionWarp w;
    (void)w.update(*f.ctx.doc(), t);
    CHECK(w.warp().fwd(kBar + kQ / 2) == kBar + 2 * kQ / 3);
  }
}

TEST_CASE("GL.6 arrangement: inside a track's groove section the snap grid is its beats (a straight ÷7 bar); a clip drag lands on them") {
  Fixture f;
  const doc::TrackId drums = f.trackId("Drums");
  // A straight bar layer of 7 over the first 8 bars: it warps nothing, it defines the grid.
  doc::GrooveSection s;
  s.range = {0, 8 * kBar};
  s.groove.bar = doc::grooveDivide(kBar, 7);
  auto e = doc::ops::addGrooveSection(*f.ctx.doc(), f.grooveOf(drums), s);
  REQUIRE(e.ok());
  REQUIRE(f.ctx.store().dispatch(e->command).ok());
  f.d.step();
  f.d.tree().layoutNow();
  // The first clip of Drums that starts on a bar line inside the section.
  doc::ClipRef ref{};
  Ticks start = -1;
  for (const doc::ClipSlot& c : doc::findTrackPtr(*f.ctx.doc(), drums)->clips)
    if (start < 0 && c.start() % kBar == 0 && c.start() + 2 * kBar <= 8 * kBar) {
      ref = {drums, c.id};
      start = c.start();
    }
  REQUIRE(start >= 0);
  const IRect box = f.arr->clipRect(ref);
  REQUIRE(box.w > 0);
  // Dragged by 1.15 sevenths of a bar (the global 1/8 grid would give an eighth): it lands on the next seventh.
  const Vec2 from{static_cast<float>(box.x) + 10.0f, static_cast<float>(box.y) + 4.0f};
  const float dx = f.arr->xOfTick(static_cast<double>(start) + 1.15 * static_cast<double>(kBar) / 7.0) - f.arr->xOfTick(static_cast<double>(start));
  const size_t h0 = f.history();
  f.d.drag(from, {from.x + dx, from.y}, 8);
  f.d.step();
  CHECK(f.history() == h0 + 1);
  Ticks now = -1;
  for (const doc::ClipSlot& c : doc::findTrackPtr(*f.ctx.doc(), drums)->clips)
    if (c.id == ref.clip) now = c.start();
  CHECK(now == start + kBar / 7);
}
