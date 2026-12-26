// GU2.1 / GR.14 (docs/plans/GU2.md): the arrangement's grooves, driven through the real window dispatch. The groove
// WINDOW: G, the control bar's Groove button and the ruler's chip open it on the selection (tracks x time range) with a
// DRAFT (nothing stored); the first warp stores one section per groove in one undo step; a node drag in its curve, its
// faders, circle and pattern length edit every section of the set alike; a track that shares its groove with an
// unselected one gets a copy first; the window follows the selection; Remove Groove straightens the range; Esc closes.
// The rows' MARKS: a line and a label where a groove plays, in the ruler when every track plays it alike; a click opens
// the window there. The curves on the rows (View menu, GR.14's groove mode) keep their gestures. Goldens
// `arrangement-groove` / `arrangement-groove-mode`.
// GL.5: grooves are named project grooves the tracks use (docs/plans/BR14.md "GL.5"). The fixture gives every track its
// OWN groove (named after it), so the per-track behaviour these tests check is the per-groove one; the strip's targets
// are grooves (Fixture::grooveOf). The GL.5 cases at the end use the Master and shared grooves.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

#include "pq/document/audio_sequence.h"
#include "pq/document/commands.h"
#include "pq/document/edit_clips.h"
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
#include "../../src/views/src/arrangement/groove_window.h"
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

template <class S>
auto vec(const S& s) {
  return std::vector<std::remove_cv_t<typename S::element_type>>(s.begin(), s.end());
}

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
  // A widget of the groove window by its name (null: the window is closed or has none).
  Widget* part(std::string_view name) const {
    struct Find {
      std::string_view name;
      Widget* operator()(Widget& w) const {
        if (w.name() == name) return &w;
        for (size_t i = 0; i < w.childCount(); ++i)
          if (Widget* r = (*this)(w.child(i))) return r;
        return nullptr;
      }
    };
    Widget* win = d.find("overlay/groove-window");
    return win != nullptr ? Find{name}(*win) : nullptr;
  }
  template <class T>
  T* get(std::string_view name) const {
    auto* w = dynamic_cast<T*>(part(name));
    REQUIRE_MESSAGE(w != nullptr, "no " << name);
    return w;
  }
  void press(std::string_view name) {
    Widget* w = part(name);
    REQUIRE_MESSAGE(w != nullptr, "no " << name);
    d.click(mid(w->rect()));
    d.step();
    d.tree().layoutNow();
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
  // The set's first warp, in the window's curve: the first off-beat node to 2/3 of the beat.
  void warpInStrip() { dragNode(0, 2.0 / 3.0); }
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
    auto* dd = get<Dropdown>(control);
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

TEST_CASE("GU2.1 groove window: the chip opens it on the selection with a draft (nothing stored); the first warp stores one undo step; undo shows the draft again") {
  Fixture f;
  CHECK(f.arr->grooveChipRect().x1 <= f.arr->grooveChipRect().x0);  // no time selection: no chip
  const IRect lanesBefore = f.arr->lanesViewport();
  f.selectRange();
  const size_t h0 = f.history();
  f.clickChip();
  REQUIRE(f.arr->grooveStripOpen());
  REQUIRE(f.d.find("overlay/groove-window") != nullptr);
  CHECK(f.arr->grooveMode());                           // GU3: the window and the lines on the rows are one mode
  CHECK(f.arr->lanesViewport().y == lanesBefore.y);     // and where they were
  const GrooveStrip& gs = f.arr->grooveStrip();
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass");
  REQUIRE(gs.draft());
  CHECK(f.regions().empty());
  CHECK(f.history() == h0);
  CHECK(vec(gs.targets()) == std::vector<doc::GrooveId>{f.grooveOf(drums), f.grooveOf(bass)});
  REQUIRE(gs.region() != nullptr);
  CHECK(gs.region()->range == TickRange{kBar, 5 * kBar});
  CHECK(gs.region()->groove.beat == doc::grooveStart(kQ, 2));  // GU3.1: 1L 1s at 1:1
  CHECK(gs.trackLabel() == "Drums, Bass");
  CHECK(gs.rangeLabel() == "bars 2 \xE2\x80\x93 5");
  REQUIRE(gs.groups().size() == 1);
  CHECK(gs.groups()[0].straight);
  f.warpInStrip();
  CHECK_FALSE(gs.draft());
  REQUIRE(f.regions().size() == 2);
  for (const doc::TrackId t : {drums, bass}) {
    CHECK(f.regionOf(t).range == TickRange{kBar, 5 * kBar});
    REQUIRE(doc::grooveNodes(f.regionOf(t).groove.beat).size() == 1);
    CHECK(doc::grooveNodes(f.regionOf(t).groove.beat)[0].dst == 2 * kQ / 3);
  }
  CHECK(f.history() == h0 + 1);
  REQUIRE(f.ctx.store().undo());
  f.d.step();
  CHECK(f.regions().empty());
  CHECK(f.arr->grooveStripOpen());  // still here, straight again
  CHECK(gs.draft());
  CHECK(gs.region()->range == TickRange{kBar, 5 * kBar});
  f.press("done");
  CHECK_FALSE(f.arr->grooveStripOpen());
  CHECK_FALSE(f.arr->grooveMode());
}

TEST_CASE("GU2.1 groove window: G opens it on the selection and closes it; the control bar's button does the same") {
  Fixture f;
  f.selectRow("Bass");
  (void)f.d.press("G");
  f.d.step();
  f.d.tree().layoutNow();
  REQUIRE(f.arr->grooveStripOpen());
  CHECK(vec(f.arr->grooveStrip().tracks()) == std::vector<doc::TrackId>{f.trackId("Bass")});
  (void)f.d.press("G");
  f.d.step();
  CHECK_FALSE(f.arr->grooveStripOpen());
  f.d.click(mid(f.d.rect("main/control-bar/groove")));
  f.d.step();
  CHECK(f.arr->grooveStripOpen());
  f.d.click(mid(f.d.rect("main/control-bar/groove")));
  f.d.step();
  CHECK_FALSE(f.arr->grooveStripOpen());
  // Opened from the button with the keyboard elsewhere (nothing focused): Esc still closes it.
  f.d.tree().setFocus(nullptr);
  f.d.click(mid(f.d.rect("main/control-bar/groove")));
  f.d.step();
  REQUIRE(f.arr->grooveStripOpen());
  (void)f.d.press("Escape");
  f.d.step();
  CHECK_FALSE(f.arr->grooveStripOpen());
}

TEST_CASE("GU2.1 groove window: with nothing selected it opens on every track, the whole song; a track without a range means the whole song") {
  Fixture f;
  f.arr->setSelection({});
  f.d.step();
  REQUIRE(f.arr->grooveStrip().openFromSelection());  // GU3: G always enters the mode
  CHECK(f.arr->grooveStrip().tracks().size() > 2);
  CHECK(f.arr->grooveStrip().region()->range.end >= f.arr->songEnd());
  f.arr->grooveStrip().close();
  ArrangementView::Selection s;
  s.tracks = {f.trackId("Bass")};
  f.arr->setSelection(s);
  REQUIRE(f.arr->grooveStrip().openFromSelection());
  CHECK(f.arr->grooveStrip().region()->range.start == 0);
  CHECK(f.arr->grooveStrip().region()->range.end >= f.arr->songEnd());
}

TEST_CASE("GU2.1 groove window: a node drag edits every section alike in one undo step (snap, Shift, Esc puts it back)") {
  Fixture f;
  f.create();
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass");
  const size_t h0 = f.history();
  // Esc in the draft's first drag: nothing stored.
  Vec2 p = f.arr->grooveNodePos(0, 0);
  REQUIRE(f.d.down(p));
  REQUIRE(f.d.move({p.x + 8.0f, p.y}));
  REQUIRE(f.d.move({p.x + 14.0f, p.y}));
  f.d.step();
  CHECK(f.regions().size() == 2);  // the preview plays
  (void)f.d.press("Escape");
  (void)f.d.up({p.x + 14.0f, p.y});
  f.d.step();
  CHECK(f.regions().empty());
  CHECK(f.history() == h0);
  REQUIRE(f.arr->grooveStripOpen());
  CHECK(f.arr->grooveStrip().draft());
  f.warpInStrip();
  CHECK(f.history() == h0 + 1);
  f.dragNode(2, 0.58, mod::kShift);  // another beat of the bar: the same pattern, free
  const Ticks free = doc::grooveNodes(f.regionOf(drums).groove.beat)[0].dst;
  CHECK(std::abs(static_cast<double>(free) - 0.58 * static_cast<double>(kQ)) < 0.02 * static_cast<double>(kQ));
  CHECK(f.regionOf(bass).groove.beat == f.regionOf(drums).groove.beat);
  CHECK(f.history() == h0 + 2);
  const doc::Groove before = f.regionOf(drums).groove.beat;
  p = f.arr->grooveNodePos(0, 0);
  REQUIRE(f.d.down(p));
  REQUIRE(f.d.move({p.x - 8.0f, p.y}));
  REQUIRE(f.d.move({p.x - 14.0f, p.y}));
  f.d.step();
  CHECK_FALSE(f.regionOf(drums).groove.beat == before);
  (void)f.d.press("Escape");
  (void)f.d.up({p.x - 14.0f, p.y});
  f.d.step();
  CHECK(f.regionOf(drums).groove.beat == before);
  CHECK(f.regionOf(bass).groove.beat == before);
  CHECK(f.history() == h0 + 2);
  CHECK(f.arr->grooveStripOpen());
  (void)f.d.press("Escape");
  f.d.step();
  CHECK_FALSE(f.arr->grooveStripOpen());
}

TEST_CASE("GU2.1 groove window: the swing fader swings every section (one undo step), its value as a number; the rows' label says so") {
  Fixture f;
  f.create();
  auto* swing = f.get<Fader>("swing");
  auto* number = f.get<Label>("swing-value");
  CHECK(number->text() == "0%");
  const size_t h0 = f.history();
  const Vec2 from = mid(swing->thumbRect());
  f.d.drag(from, {from.x + 0.3f * static_cast<float>(swing->rect().w), from.y}, 6);
  f.d.step();
  CHECK(swing->value() > 0.0);
  const std::string pct = std::to_string(std::lround(swing->value())) + "%";
  CHECK(number->text() == pct);
  CHECK(f.history() == h0 + 1);
  REQUIRE(f.regions().size() == 2);
  for (const char* n : {"Drums", "Bass"}) {
    CHECK(doc::grooveNodes(f.regionOf(f.trackId(n)).groove.beat)[0].dst > kQ / 2);
    const auto marks = f.arr->grooveStrip().rowMarks(f.trackId(n));
    REQUIRE(marks.size() == 1);
    CHECK(marks[0].range == TickRange{kBar, 5 * kBar});
    CHECK(marks[0].label == "Swing " + pct);
  }
  CHECK(f.arr->grooveStrip().rowMarks(f.trackId("Piano")).empty());
  CHECK(f.arr->grooveStrip().rulerMarks().empty());
}

TEST_CASE("GU2.1 groove window: a two-step pattern's point is its swing: dragging it moves the fader and the label") {
  Fixture f;
  f.createStored();  // the off-beat at 2/3 of the beat
  const doc::Groove& g = f.regionOf(f.trackId("Bass")).groove.beat;
  CHECK(g.offsets.empty());
  CHECK(doc::grooveNodes(g)[0].dst == 2 * kQ / 3);
  CHECK(f.get<Fader>("swing")->value() == doctest::Approx(200.0 / 3.0).epsilon(0.02));
  CHECK(f.arr->grooveStrip().rowMarks(f.trackId("Bass"))[0].label == "Swing 67%");
}

TEST_CASE("GU2.1 groove window: a fader dragged over a section that a curve elsewhere holds flat follows at every frame") {
  Fixture f;
  f.createStored();
  const doc::TrackId bass = f.trackId("Bass");
  GrooveStrip& gs = f.arr->grooveStrip();
  std::vector<doc::Breakpoint> pts(2);
  pts[0].tick = kBar;
  pts[0].value = 0.0f;
  pts[1].tick = 3 * kBar;
  pts[1].value = 0.4f;
  REQUIRE(gs.setAutomationCurve(doc::ParamKind::GrooveSwing, pts));
  REQUIRE(gs.edit({f.trackId("Drums"), bass}, {6 * kBar, 8 * kBar}));  // another section of the same grooves
  f.d.step();
  auto* swing = f.get<Fader>("swing");
  const Vec2 t0 = mid(swing->thumbRect());
  REQUIRE(f.d.down(t0));
  for (int i = 1; i <= 5; ++i) {
    REQUIRE(f.d.move({t0.x + 8.0f * static_cast<float>(i), t0.y}));
    f.d.step();
  }
  (void)f.d.up({t0.x + 40.0f, t0.y});
  f.d.step();
  const doc::GrooveSlot* g = doc::findGroove(*f.ctx.doc(), f.grooveOf(bass));
  REQUIRE(g->sections.size() == 2);
  const doc::GrooveSection& s = g->sections[1];
  CHECK(s.groove.beat.swing > 0.05f);
  const auto lanes = doc::grooveLanes(*f.ctx.doc(), g->id);
  for (Ticks t = s.range.start; t < s.range.end; t += kQ)
    CHECK(static_cast<double>(doc::grooveLayersAt(s.groove, lanes, t).beat.swing) == doctest::Approx(static_cast<double>(s.groove.beat.swing)));
}

TEST_CASE("GU2.1 groove window: the pattern length picks the layer; the bar pattern keeps the beat's swing; Automation Too") {
  Fixture f;
  f.createStored();
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass");
  GrooveStrip& gs = f.arr->grooveStrip();
  const doc::Groove beat = f.regionOf(drums).groove.beat;
  size_t h = f.history();
  CHECK(f.get<Toggle>("span-0")->on());
  f.press("span-1");  // Bar
  CHECK(gs.layer() == doc::GrooveLayer::Bar);
  CHECK(f.get<Toggle>("span-1")->on());
  CHECK_FALSE(f.get<Toggle>("span-0")->on());
  for (const doc::TrackId t : {drums, bass}) {
    CHECK(f.regionOf(t).groove.bar.period == kBar);
    CHECK(f.regionOf(t).groove.beat == beat);
    CHECK(f.regionOf(t).range == TickRange{kBar, 5 * kBar});
  }
  CHECK(f.history() == ++h);
  CHECK(gs.showsComposed());
  f.press("span-0");
  CHECK(gs.layer() == doc::GrooveLayer::Beat);
  h = f.history();
  // GR.15: off until asked for, for every target; one undo step each way.
  Toggle* automation = f.get<Toggle>("automation");
  CHECK_FALSE(automation->on());
  CHECK_FALSE(automation->tooltip().empty());
  CHECK_FALSE(f.regionOf(drums).warpsAutomation);
  f.press("automation");
  CHECK(automation->on());
  CHECK(f.regionOf(drums).warpsAutomation);
  CHECK(f.regionOf(bass).warpsAutomation);
  CHECK(f.history() == ++h);
  f.press("automation");
  CHECK_FALSE(f.regionOf(drums).warpsAutomation);
  CHECK_FALSE(f.regionOf(bass).warpsAutomation);
  CHECK(f.history() == ++h);
}

TEST_CASE("GU2.1 groove window: a track that shares its groove gets its own copy; the unselected one keeps playing what it did") {
  Fixture f;
  f.createStored();
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass");
  auto share = doc::ops::assignGroove(*f.ctx.doc(), std::vector<doc::TrackId>{bass}, doc::GrooveAssignment::mainGroove(f.grooveOf(drums)));
  REQUIRE(share.ok());
  REQUIRE(f.ctx.store().dispatch(share->command).ok());
  f.arr->grooveStrip().close();
  f.selectRow("Bass");
  f.clickChip();
  REQUIRE(f.arr->grooveStripOpen());
  const size_t h0 = f.history();
  const doc::GrooveId shared = f.grooveOf(drums);
  CHECK(f.grooveOf(bass) == shared);  // opening edits nothing
  f.dragNode(0, 0.75);
  CHECK(f.history() == h0 + 1);  // the copy and the drag: one step
  CHECK(f.grooveOf(drums) == shared);
  CHECK(f.grooveOf(bass) != shared);
  CHECK(doc::grooveNodes(f.regionOf(drums).groove.beat)[0].dst == 2 * kQ / 3);
  CHECK(doc::grooveNodes(f.regionOf(bass).groove.beat)[0].dst == 3 * kQ / 4);
  REQUIRE(f.ctx.store().undo());
  f.d.step();
  CHECK(f.grooveOf(bass) == shared);
}

TEST_CASE("GU2.1 groove window: it follows the selection; applying over part of a groove replaces that part only") {
  Fixture f;
  f.createStored();  // Drums + Bass, bars 2-5
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass");
  const float y = f.bodyY("Bass");
  f.d.drag({f.arr->xOfTick(2.0 * kBar) + 0.5f, y}, {f.arr->xOfTick(4.0 * kBar) + 0.5f, y}, 8);
  f.d.step();
  const GrooveStrip& gs = f.arr->grooveStrip();
  REQUIRE(f.arr->grooveStripOpen());
  CHECK(vec(gs.tracks()) == std::vector<doc::TrackId>{bass});
  CHECK(gs.region()->range == TickRange{2 * kBar, 4 * kBar});
  CHECK(gs.draft());
  CHECK(doc::grooveNodes(gs.shown())[0].dst == 2 * kQ / 3);  // what plays there now
  f.dragNode(0, 0.75);
  const auto regs = f.regions();
  std::vector<TickRange> b;
  for (const Fixture::Region& r : regs)
    if (r.target == bass) b.push_back(r.range);
  CHECK(b == std::vector<TickRange>{{kBar, 2 * kBar}, {2 * kBar, 4 * kBar}, {4 * kBar, 5 * kBar}});
  CHECK(f.regionOf(drums).range == TickRange{kBar, 5 * kBar});
  // Remove Groove: that part straight, both sides stay; the window stays for another try.
  f.press("remove");
  b.clear();
  for (const Fixture::Region& r : f.regions())
    if (r.target == bass) b.push_back(r.range);
  CHECK(b == std::vector<TickRange>{{kBar, 2 * kBar}, {4 * kBar, 5 * kBar}});
  CHECK(f.arr->grooveStripOpen());
  CHECK(gs.draft());
}

TEST_CASE("GU2.1 marks: a row's label opens the window on every track of that groove (real dispatch); opening edits nothing") {
  Fixture f;
  f.createStored();
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass");
  auto share = doc::ops::assignGroove(*f.ctx.doc(), std::vector<doc::TrackId>{bass}, doc::GrooveAssignment::mainGroove(f.grooveOf(drums)));
  REQUIRE(share.ok());
  REQUIRE(f.ctx.store().dispatch(share->command).ok());
  GrooveStrip& gs = f.arr->grooveStrip();
  gs.close();
  f.arr->setSelection({});
  f.d.step();
  REQUIRE(f.d.enableGpu().ok());  // (the label's width is its text's)
  f.d.step();
  const auto marks = gs.rowMarks(bass);
  REQUIRE(marks.size() == 1);
  const Rect l = gs.markLabelRect(bass, marks[0]);
  REQUIRE(l.x1 > l.x0);
  const size_t h0 = f.history();
  f.d.click(mid(l));
  f.d.step();
  REQUIRE(f.arr->grooveStripOpen());
  CHECK(f.history() == h0);
  CHECK_FALSE(gs.draft());
  CHECK(vec(gs.tracks()) == std::vector<doc::TrackId>{drums, bass});
  CHECK(f.arr->selection().tracks == std::vector<doc::TrackId>{drums, bass});
  REQUIRE(f.arr->selection().time.has_value());
  CHECK(*f.arr->selection().time == TickRange{kBar, 5 * kBar});
}

TEST_CASE("OPT B6 marks: a row has the groove doc::trackGroove says: through nested groups, off, a disabled one, none with a section") {
  Fixture f;
  GrooveStrip& gs = f.arr->grooveStrip();
  const doc::TrackId keys = f.trackId("Keys"), pads = f.trackId("Pads"), strings = f.trackId("Strings"), piano = f.trackId("Piano");
  f.arr->setGrooveMode(true);  // (every section on its row)
  const auto asSaid = [&] {
    doc::forEachTrack(*f.ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      CAPTURE(t.name);
      const doc::GrooveSlot* g = doc::trackGroove(*f.ctx.doc(), t.id);
      const auto marks = gs.shownMarks(t.id);
      REQUIRE(marks.size() == (g != nullptr && g->enabled ? g->sections.size() : 0u));
      for (const GrooveStrip::Mark& m : marks) CHECK(m.groove == g->id);
    });
  };
  const auto assign = [&](doc::TrackId t, doc::GrooveAssignment a) {
    const auto e = doc::ops::assignGroove(*f.ctx.doc(), std::vector<doc::TrackId>{t}, a);
    REQUIRE(e.ok());
    REQUIRE(f.ctx.store().dispatch(e->command).ok());
  };
  asSaid();
  CHECK(gs.shownMarks(strings).empty());  // (the grooves have no sections yet)
  doc::GrooveSlot slot = *doc::findGroove(*f.ctx.doc(), f.grooveOf(keys));
  doc::GrooveSection sec;
  sec.range = {kBar, 5 * kBar};
  sec.groove.beat.period = kQ;
  sec.groove.beat.divisions = 2;
  sec.groove.beat.swing = 0.25f;
  slot.sections = {sec};
  REQUIRE(f.ctx.store().dispatch(doc::SetGroove{slot}).ok());
  for (const doc::TrackId t : {pads, strings, piano}) assign(t, doc::GrooveAssignment::inherit());
  asSaid();
  CHECK(gs.shownMarks(strings).size() == 1);  // Keys' through Pads
  CHECK(gs.shownMarks(piano).size() == 1);
  assign(pads, doc::GrooveAssignment::off());
  asSaid();
  CHECK(gs.shownMarks(strings).empty());
  CHECK(gs.shownMarks(piano).size() == 1);  // (beside Pads)
  doc::GrooveSlot other = *doc::findGroove(*f.ctx.doc(), f.grooveOf(f.trackId("Bass")));
  other.sections = {sec};  // (so that some groove has a section once Keys' is off)
  REQUIRE(f.ctx.store().dispatch(doc::SetGroove{other}).ok());
  slot.enabled = false;
  REQUIRE(f.ctx.store().dispatch(doc::SetGroove{slot}).ok());
  asSaid();
  CHECK(gs.shownMarks(piano).empty());
  CHECK(gs.shownMarks(f.trackId("Bass")).size() == 1);
}

TEST_CASE("GU2.1 marks: a groove most tracks play alike is one line in the ruler, the rows show only the exceptions; a click opens it") {
  Fixture f;
  std::vector<doc::TrackId> all;
  doc::forEachTrack(*f.ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
    if (t.kind == doc::TrackKind::Midi || t.kind == doc::TrackKind::Audio || t.kind == doc::TrackKind::Group) all.push_back(t.id);
  });
  REQUIRE(all.size() > 2);
  REQUIRE(f.arr->grooveStrip().edit(all, {kBar, 5 * kBar}));
  REQUIRE(f.arr->grooveStrip().setGroove(doc::grooveSwing(f.arr->grooveStrip().shown(), 1.0 / 3.0), "Groove"));
  f.d.step();
  GrooveStrip& gs = f.arr->grooveStrip();
  REQUIRE(gs.rulerMarks().size() == 1);
  for (const doc::TrackId t : all) CHECK(gs.rowMarks(t).empty());
  gs.close();
  f.arr->setSelection({});
  f.d.step();
  REQUIRE(f.d.enableGpu().ok());  // (the label's width is its text's)
  f.d.step();
  const Rect b = f.arr->grooveBracketRect(kBar);
  REQUIRE(b.x1 > b.x0);
  f.d.click(mid(b));
  f.d.step();
  REQUIRE(f.arr->grooveStripOpen());
  CHECK(gs.tracks().size() == all.size());
  // One track changed: only its row says so; the ruler keeps what the others play.
  REQUIRE(gs.edit({f.trackId("Bass")}, {kBar, 5 * kBar}));
  REQUIRE(gs.setGroove(doc::grooveSwing(gs.shown(), 0.5), "Groove"));
  CHECK(gs.rulerMarks().size() == 1);
  CHECK(gs.rowMarks(f.trackId("Drums")).empty());
  REQUIRE(gs.rowMarks(f.trackId("Bass")).size() == 1);
  CHECK(gs.rowMarks(f.trackId("Bass"))[0].label == "Swing 100%");
  // A part of a track: that part only (the pieces beside it still play what the ruler says).
  REQUIRE(gs.edit({f.trackId("Drums")}, {2 * kBar, 3 * kBar}));
  REQUIRE(gs.setGroove(doc::grooveSwing(gs.shown(), 0.25), "Groove"));
  REQUIRE(gs.rowMarks(f.trackId("Drums")).size() == 1);
  CHECK(gs.rowMarks(f.trackId("Drums"))[0].range == TickRange{2 * kBar, 3 * kBar});
  // Straightened: the row says Straight there; its label opens the window on that stretch.
  REQUIRE(gs.removeGroove());
  REQUIRE(gs.rowMarks(f.trackId("Drums")).size() == 1);
  const GrooveStrip::Mark straight = gs.rowMarks(f.trackId("Drums"))[0];
  CHECK(straight.label == "Straight");
  CHECK(straight.range == TickRange{2 * kBar, 3 * kBar});
  gs.close();
  REQUIRE(gs.openMark(straight));
  CHECK(vec(gs.tracks()) == std::vector<doc::TrackId>{f.trackId("Drums")});
  CHECK(gs.draft());
}

TEST_CASE("GU2.1 groove window: a range that starts inside a beat takes the whole beat (no straight scraps in the groove around it)") {
  Fixture f;
  f.createStored();
  const doc::TrackId bass = f.trackId("Bass");
  GrooveStrip& gs = f.arr->grooveStrip();
  REQUIRE(gs.edit({bass}, {2 * kBar + kQ / 2, 3 * kBar + kQ / 2}));
  CHECK(gs.region()->range == TickRange{2 * kBar, 3 * kBar + kQ});
  REQUIRE(gs.setGroove(doc::grooveSwing(gs.shown(), -0.3), "Groove"));
  std::vector<TickRange> b;
  for (const Fixture::Region& r : f.regions())
    if (r.target == bass) b.push_back(r.range);
  CHECK(b == std::vector<TickRange>{{kBar, 2 * kBar}, {2 * kBar, 3 * kBar + kQ}, {3 * kBar + kQ, 5 * kBar}});
}

TEST_CASE("GU2.1 groove window: a selected group stands for itself and every track inside it (one undo step)") {
  Fixture f;
  f.selectRange();
  ArrangementView::Selection s = f.arr->selection();
  s.tracks = {f.trackId("Keys")};
  f.arr->setSelection(s);
  f.d.step();
  const size_t h0 = f.history();
  f.clickChip();
  REQUIRE(f.arr->grooveStripOpen());
  const GrooveStrip& gs = f.arr->grooveStrip();
  REQUIRE(gs.tracks().size() >= 3);
  CHECK(std::find(gs.tracks().begin(), gs.tracks().end(), f.trackId("Strings")) != gs.tracks().end());
  f.warpInStrip();
  CHECK(f.history() == h0 + 1);
  CHECK(f.regions().size() == gs.targets().size());
}

TEST_CASE("GU2.1 groove window: Vary Over Time draws the swing across the range (click, drag, double-click), one undo step each; no lane appears on the tracks") {
  Fixture f;
  f.createStored();
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass");
  REQUIRE(f.arr->grooveStrip().setGroove(doc::grooveSwing(doc::grooveDivide(kQ, 2), 0.2), "Groove"));
  f.press("vary");
  auto* env = f.get<arrangement::GrooveEnvelope>("envelope");
  REQUIRE(env->visible());
  const size_t rows0 = f.arr->rows().size(), h0 = f.history();
  const Vec2 a = env->posOf(static_cast<double>(3 * kBar), 0.0);
  f.d.click(a);
  f.d.step();
  CHECK(f.history() == h0 + 1);
  REQUIRE(env->points().size() == 3);  // the ends keep what was there
  CHECK(env->points()[1].tick == 3 * kBar);
  CHECK(static_cast<double>(env->points()[1].value) == doctest::Approx(0.0));
  auto swingAt = [&](doc::TrackId t, Ticks at) {
    const doc::GrooveId g = f.grooveOf(t);
    return static_cast<double>(doc::grooveLayersAt(f.regionOf(t).groove, doc::grooveLanes(*f.ctx.doc(), g), at).beat.swing);
  };
  for (const doc::TrackId t : {drums, bass}) {
    CHECK(swingAt(t, 3 * kBar) == doctest::Approx(0.0));
    CHECK(swingAt(t, kBar) > 0.1);
  }
  CHECK(f.arr->rows().size() == rows0);
  // Drag it up, then Esc a second drag.
  const Vec2 to = env->posOf(static_cast<double>(3 * kBar), 0.25);
  f.d.drag(env->posOf(static_cast<double>(3 * kBar), 0.0), to, 5);
  f.d.step();
  CHECK(f.history() == h0 + 2);
  CHECK(swingAt(bass, 3 * kBar) == doctest::Approx(0.25).epsilon(0.02));
  REQUIRE(f.d.down(to));
  REQUIRE(f.d.move({to.x, to.y + 20.0f}));
  (void)f.d.press("Escape");
  (void)f.d.up({to.x, to.y + 20.0f});
  f.d.step();
  CHECK(f.history() == h0 + 2);
  CHECK(f.arr->grooveStripOpen());
  CHECK(static_cast<double>(env->points()[1].value) == doctest::Approx(0.25).epsilon(0.02));
  // The swing fader with a curve drawn moves the whole curve (several frames, one undo step).
  auto* swing = f.get<Fader>("swing");
  const double mid0 = static_cast<double>(env->points()[1].value), end0 = static_cast<double>(env->points()[0].value);
  const Vec2 t0 = mid(swing->thumbRect());
  REQUIRE(f.d.down(t0));
  for (int i = 1; i <= 5; ++i) {
    REQUIRE(f.d.move({t0.x - 6.0f * static_cast<float>(i), t0.y}));
    f.d.step();
  }
  (void)f.d.up({t0.x - 30.0f, t0.y});
  f.d.step();
  CHECK(f.history() == h0 + 3);
  REQUIRE(env->points().size() == 3);
  const double by = static_cast<double>(env->points()[1].value) - mid0;
  CHECK(by < -0.02);
  CHECK(static_cast<double>(env->points()[0].value) - end0 == doctest::Approx(by).epsilon(0.01));
  CHECK(f.arr->grooveStrip().rowMarks(bass)[0].label.find("varies") != std::string::npos);
  REQUIRE(f.ctx.store().undo());
  f.d.step();
  // A right click removes it.
  f.d.click(to, mod::kNone, PointerButton::Right);
  f.d.step();
  CHECK(f.history() == h0 + 3);
  CHECK(swingAt(bass, 3 * kBar) == doctest::Approx(swingAt(bass, kBar)));
  // A point put exactly on the line is still a point.
  f.d.click(env->posOf(static_cast<double>(3 * kBar), 0.2));
  f.d.step();
  CHECK(env->points().size() == 3);
}

// ---- GR.14: groove mode (the rows' overlays) ------------------------------------------------------------------------

TEST_CASE("groove curves on the rows: the View menu's action toggles them (status line); they and automation mode exclude each other") {
  Fixture f;
  f.headerClick("Bass", mod::kNone);  // the arrangement has the keyboard
  auto toggle = [&] {
    REQUIRE(f.ctx.actions().invoke(f.ctx.actions().find("arrangement.toggleGrooveMode")));
    f.d.step();
  };
  CHECK_FALSE(f.arr->grooveMode());
  toggle();
  CHECK(f.arr->grooveMode());
  (void)f.d.press("A");  // automation mode takes the rows
  CHECK(f.arr->automation().mode());
  CHECK_FALSE(f.arr->grooveMode());
  toggle();
  CHECK(f.arr->grooveMode());
  CHECK_FALSE(f.arr->automation().mode());
  f.selectRange();  // (with the curves on, the release opens the window's draft)
  REQUIRE(f.arr->grooveStripOpen());
  toggle();
  CHECK(f.arr->grooveMode());  // GU3: the open window keeps them; closing it takes them away
  REQUIRE(f.arr->grooveStripOpen());
  f.arr->grooveStrip().close();
  CHECK_FALSE(f.arr->grooveMode());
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
  CHECK(gs.region()->groove.beat == doc::grooveStart(kQ, 2));  // GU3.1: 1L 1s at 1:1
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
  f.arr->grooveStrip().close();  // GU3: the open window is the mode too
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

// The groove window on Drums + Bass, with the lines on the rows.
TEST_CASE("render: arrangement-groove over tests/views/fixtures/arrangement matches the golden image") { checkGrooveGolden("arrangement-groove"); }
// Groove mode alone: every row's groove over its clips (sections on Drums, Bass and Piano; flat lines elsewhere).
TEST_CASE("render: arrangement-groove-mode over tests/views/fixtures/arrangement matches the golden image") {
  checkGrooveGolden("arrangement-groove-mode");
}

// GU3: three different grooves in the selection: a row for each and the All row.
TEST_CASE("render: arrangement-groove-many over tests/views/fixtures/arrangement matches the golden image") {
  checkGrooveGolden("arrangement-groove-many");
}

TEST_CASE("render: arrangement-groove-overflow over tests/views/fixtures/arrangement matches the golden image") {
  checkGrooveGolden("arrangement-groove-overflow");
}

// ---- GU3 (docs/plans/GU3.md): several grooves in one selection -----------------------------------------------------

namespace {
doc::Groove swung(double by) { return doc::grooveSwing(doc::grooveDivide(kQ, 2), by); }
double swingOf(const doc::GrooveSection& r) { return doc::ops::grooveParamValue(r.groove.beat, doc::ParamKind::GrooveSwing); }

// Drums and Bass the same groove, Piano another, bars 2-5; the three selected.
void threeTracks(Fixture& f) {
  f.add(f.trackId("Drums"), kBar, 5 * kBar, swung(0.2));
  f.add(f.trackId("Bass"), kBar, 5 * kBar, swung(0.2));
  f.add(f.trackId("Piano"), kBar, 5 * kBar, swung(0.4));
  ArrangementView::Selection s;
  s.tracks = {f.trackId("Drums"), f.trackId("Bass"), f.trackId("Piano")};
  s.time = TickRange{kBar, 5 * kBar};
  s.range = true;
  f.arr->setSelection(s);
  f.d.step();
}
arrangement::GrooveWindow& window(Fixture& f) {
  auto* w = dynamic_cast<arrangement::GrooveWindow*>(f.d.find("overlay/groove-window"));
  REQUIRE(w != nullptr);
  return *w;
}
void dragFader(Fixture& f, Fader& fader, float dx) {
  const Vec2 t = mid(fader.thumbRect());
  f.d.drag(t, {t.x + dx, t.y}, 6);
  f.d.step();
  f.d.tree().layoutNow();
}
}  // namespace

TEST_CASE("GU3 groove window: a selection with two grooves lists both with their tracks; a row's fader edits its own tracks only (one undo step)") {
  Fixture f;
  threeTracks(f);
  f.clickChip();
  REQUIRE(f.arr->grooveStripOpen());
  const GrooveStrip& gs = f.arr->grooveStrip();
  REQUIRE(gs.groups().size() == 2);
  CHECK(gs.tracksOf(0) == "Drums, Bass");
  CHECK(gs.tracksOf(1) == "Piano");
  CHECK_FALSE(gs.groups()[0].colour == gs.groups()[1].colour);
  auto& w = window(f);
  REQUIRE(w.rowCount() == 2);
  CHECK_FALSE(w.detail());  // the list alone: the tracks stay in view
  const size_t h0 = f.history();
  dragFader(f, w.row(1).swing(), -15.0f);
  CHECK(f.history() == h0 + 1);
  CHECK(gs.focused() == 1);  // pressing a row's control picks it
  CHECK(swingOf(f.regionOf(f.trackId("Piano"))) < 0.35);
  CHECK(f.regionOf(f.trackId("Drums")).groove.beat == swung(0.2));
  CHECK(f.regionOf(f.trackId("Bass")).groove.beat == swung(0.2));
  // The big controls edit the picked one: the first row, by a click on its text.
  const IRect r = w.row(0).rect();
  f.d.click({static_cast<float>(r.x) + 30.0f, static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)});
  f.d.step();
  f.d.tree().layoutNow();
  CHECK(gs.focused() == 0);
  CHECK(w.detail());
  CHECK(f.history() == h0 + 1);
  const doc::Groove piano = f.regionOf(f.trackId("Piano")).groove.beat;
  f.dragNode(0, 0.75);
  CHECK(f.history() == h0 + 2);
  CHECK(f.regionOf(f.trackId("Drums")).groove == f.regionOf(f.trackId("Bass")).groove);
  CHECK_FALSE(f.regionOf(f.trackId("Drums")).groove.beat == swung(0.2));
  CHECK(f.regionOf(f.trackId("Piano")).groove.beat == piano);
}

TEST_CASE("GU3 groove window: two grooves one after the other on ONE track are two rows; editing one leaves the other and its bars alone") {
  Fixture f;
  const doc::TrackId bass = f.trackId("Bass");
  f.add(bass, kBar, 3 * kBar, swung(0.2));
  f.add(bass, 3 * kBar, 5 * kBar, swung(0.5));
  f.selectRow("Bass");
  f.clickChip();
  GrooveStrip& gs = f.arr->grooveStrip();
  REQUIRE(gs.groups().size() == 2);
  CHECK(gs.barsOf(0) == "bars 2 \xE2\x80\x93 3");
  CHECK(gs.barsOf(1) == "bars 4 \xE2\x80\x93 5");
  gs.focus(1);
  REQUIRE(gs.setGroove(swung(-0.3), "Groove"));
  const auto& ss = doc::findGroove(*f.ctx.doc(), f.grooveOf(bass))->sections;
  REQUIRE(ss.size() == 2);
  CHECK(ss[0].range == TickRange{kBar, 3 * kBar});
  CHECK(ss[0].groove.beat == swung(0.2));
  CHECK(ss[1].range == TickRange{3 * kBar, 5 * kBar});
  CHECK(ss[1].groove.beat == swung(-0.3));
}

TEST_CASE("GU3 groove window: the bars where nothing plays are a Straight row; the edit fills them alone") {
  Fixture f;
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass");
  f.add(drums, kBar, 5 * kBar, swung(0.2));
  f.selectRange();
  f.clickChip();
  GrooveStrip& gs = f.arr->grooveStrip();
  REQUIRE(gs.groups().size() == 2);
  CHECK_FALSE(gs.groups()[0].straight);
  CHECK(gs.groups()[1].straight);
  CHECK(gs.tracksOf(1) == "Bass");
  gs.focus(1);
  CHECK(gs.draft());
  REQUIRE(gs.setGroove(swung(0.4), "Groove"));
  CHECK(f.regionOf(drums).groove.beat == swung(0.2));
  CHECK(f.regionOf(bass).groove.beat == swung(0.4));
}

TEST_CASE("GU3 groove window: All moves every groove's swing by the same amount in one undo step; Esc puts them back") {
  Fixture f;
  threeTracks(f);
  f.clickChip();
  auto* all = f.get<Fader>("all-swing");
  const size_t h0 = f.history();
  dragFader(f, *all, 12.0f);
  CHECK(f.history() == h0 + 1);
  const double a = swingOf(f.regionOf(f.trackId("Drums"))) - 0.2, b = swingOf(f.regionOf(f.trackId("Piano"))) - 0.4;
  CHECK(a > 0.02);
  CHECK(a == doctest::Approx(b).epsilon(0.02));
  CHECK(f.regionOf(f.trackId("Bass")).groove == f.regionOf(f.trackId("Drums")).groove);
  CHECK(all->value() == doctest::Approx(0.0));
  const doc::Groove kept = f.regionOf(f.trackId("Piano")).groove.beat;
  const Vec2 t = mid(all->thumbRect());
  REQUIRE(f.d.down(t));
  REQUIRE(f.d.move({t.x - 15.0f, t.y}));
  REQUIRE(f.d.move({t.x - 25.0f, t.y}));
  f.d.step();
  CHECK_FALSE(f.regionOf(f.trackId("Piano")).groove.beat == kept);
  (void)f.d.press("Escape");
  (void)f.d.up({t.x - 25.0f, t.y});
  f.d.step();
  CHECK(f.regionOf(f.trackId("Piano")).groove.beat == kept);
  CHECK(f.history() == h0 + 1);
  REQUIRE(f.ctx.store().undo());
  CHECK(f.regionOf(f.trackId("Piano")).groove.beat == swung(0.4));
}

TEST_CASE("GU3 groove window: Make All the Same plays the picked groove everywhere in the selection, one undo step; one groove is left and the list goes") {
  Fixture f;
  threeTracks(f);
  f.clickChip();
  auto& w = window(f);
  f.arr->grooveStrip().focus(1);
  const size_t h0 = f.history();
  f.press("same");
  CHECK(f.history() == h0 + 1);
  for (const char* t : {"Drums", "Bass", "Piano"}) CHECK(f.regionOf(f.trackId(t)).groove.beat == swung(0.4));
  CHECK(f.arr->grooveStrip().groups().size() == 1);
  CHECK(w.rowCount() == 0);
  CHECK(w.detail());  // the one groove's controls
}

TEST_CASE("GU3 groove window: Make All the Same is heard on every track: lanes that say another value and curves of the others go; a curve of the picked groove comes along") {
  Fixture f;
  threeTracks(f);
  const doc::TrackId drums = f.trackId("Drums"), piano = f.trackId("Piano");
  const auto automate = [&](std::vector<doc::Breakpoint> pts) {
    auto lane = std::make_shared<doc::AutomationLane>();
    lane->id = f.ctx.store().ids().lane();
    lane->param = doc::ParamRef::groove(doc::ParamKind::GrooveSwing, f.grooveOf(drums), doc::GrooveLayer::Beat);
    for (doc::Breakpoint& b : pts) b.id = f.ctx.store().ids().breakpoint();
    lane->points = std::move(pts);
    REQUIRE(f.ctx.store().dispatch(doc::AddAutomationLane{drums, lane}).ok());
    f.d.step();
  };
  const auto heard = [&](doc::TrackId t, Ticks at) {
    return static_cast<double>(doc::grooveLayersAt(f.regionOf(t).groove, doc::grooveLanes(*f.ctx.doc(), f.grooveOf(t)), at).beat.swing);
  };
  const auto makeSame = [&](std::string_view as) {
    f.clickChip();
    GrooveStrip& gs = f.arr->grooveStrip();
    bool found = false;
    for (size_t i = 0; i < gs.groups().size() && !found; ++i)
      if (gs.tracksOf(i) == as) {
        gs.focus(i);
        found = true;
      }
    REQUIRE(found);
    const size_t h0 = f.history();
    f.press("same");
    CHECK(f.history() == h0 + 1);
  };
  SUBCASE("a point where no section is") {
    automate({{40 * kBar, 0.7f, 0.0f, {}}});
    REQUIRE(heard(drums, 2 * kBar) == doctest::Approx(0.7));
    makeSame("Piano");
    CHECK(f.regionOf(drums).groove.beat == swung(0.4));
    for (Ticks t = kBar; t < 5 * kBar; t += kBar) CHECK(heard(drums, t) == doctest::Approx(0.4));
  }
  SUBCASE("a ramp") {
    automate({{kBar, 0.0f, 0.0f, {}}, {4 * kBar, 0.6f, 0.0f, {}}});
    REQUIRE(heard(drums, 4 * kBar) == doctest::Approx(0.6));
    makeSame("Piano");
    for (Ticks t = kBar; t < 5 * kBar; t += kBar) CHECK(heard(drums, t) == doctest::Approx(0.4));
  }
  SUBCASE("the picked groove has the ramp") {
    automate({{kBar, 0.0f, 0.0f, {}}, {4 * kBar, 0.6f, 0.0f, {}}});
    makeSame("Drums");
    for (Ticks t = kBar; t < 5 * kBar; t += kBar) {
      CHECK(heard(drums, t) == doctest::Approx(0.2 * static_cast<double>(t / kBar - 1)));
      CHECK(heard(piano, t) == doctest::Approx(heard(drums, t)));
    }
    CHECK(f.arr->grooveStrip().groups().size() == 1);
  }
}

TEST_CASE("GU3 groove window: Make All the Same with sections of different ranges: the picked curve inside the selection, what was heard after it") {
  Fixture f;
  const doc::TrackId drums = f.trackId("Drums"), piano = f.trackId("Piano");
  const auto automate = [&](doc::TrackId t, doc::Breakpoint a, doc::Breakpoint b) {
    auto lane = std::make_shared<doc::AutomationLane>();
    lane->id = f.ctx.store().ids().lane();
    lane->param = doc::ParamRef::groove(doc::ParamKind::GrooveSwing, f.grooveOf(t), doc::GrooveLayer::Beat);
    a.id = f.ctx.store().ids().breakpoint();
    b.id = f.ctx.store().ids().breakpoint();
    lane->points = {a, b};
    REQUIRE(f.ctx.store().dispatch(doc::AddAutomationLane{t, lane}).ok());
    f.d.step();
  };
  const auto heard = [&](doc::TrackId t, Ticks at) {
    for (const doc::GrooveSection& s : doc::findGroove(*f.ctx.doc(), f.grooveOf(t))->sections)
      if (at >= s.range.start && at < s.range.end)
        return static_cast<double>(doc::grooveLayersAt(s.groove, doc::grooveLanes(*f.ctx.doc(), f.grooveOf(t)), at).beat.swing);
    FAIL("no section plays there");
    return 0.0;
  };
  const auto makeSameAsDrums = [&](Ticks end) {
    ArrangementView::Selection s;
    s.tracks = {drums, piano};
    s.time = TickRange{kBar, end};
    s.range = true;
    f.arr->setSelection(s);
    f.d.step();
    f.clickChip();
    GrooveStrip& gs = f.arr->grooveStrip();
    REQUIRE(gs.groups().size() >= 2);
    REQUIRE(gs.tracksOf(0) == "Drums");
    REQUIRE_FALSE(gs.groups()[0].straight);
    gs.focus(0);
    const size_t h0 = f.history();
    f.press("same");
    CHECK(f.history() == h0 + 1);
  };
  SUBCASE("the other section begins later and ends after the selection") {
    f.add(drums, kBar, 5 * kBar, swung(0.2));
    f.add(piano, 3 * kBar, 9 * kBar, swung(0.4));
    automate(drums, {kBar, 0.0f, 0.0f, {}}, {4 * kBar, 0.6f, 0.0f, {}});
    automate(piano, {3 * kBar, 0.1f, 0.0f, {}}, {8 * kBar, 0.6f, 0.0f, {}});
    std::vector<double> before;
    for (Ticks t = 3 * kBar; t < 9 * kBar; t += kQ) before.push_back(heard(piano, t));
    makeSameAsDrums(5 * kBar);
    for (Ticks t = kBar; t < 5 * kBar; t += kQ) {
      const double want = std::min(0.6, 0.2 * static_cast<double>(t - kBar) / static_cast<double>(kBar));
      CHECK(heard(drums, t) == doctest::Approx(want).epsilon(0.001));
      CHECK(heard(piano, t) == doctest::Approx(want).epsilon(0.001));
    }
    for (Ticks t = 5 * kBar; t < 9 * kBar; t += kQ) CHECK(heard(piano, t) == doctest::Approx(before[static_cast<size_t>((t - 3 * kBar) / kQ)]).epsilon(0.001));
    REQUIRE(f.ctx.store().undo());
    for (Ticks t = 3 * kBar; t < 9 * kBar; t += kQ) CHECK(heard(piano, t) == doctest::Approx(before[static_cast<size_t>((t - 3 * kBar) / kQ)]));
  }
  SUBCASE("a long pattern's ramp goes on past the stored section") {
    // The selection is bars 1-6: a 4-bar pattern is stored over 1-5, and the picked piece is the whole cycle 4-8.
    const auto longSwing = [](double by) { return doc::grooveSwing(doc::grooveDivide(4 * kBar, 2), by); };
    f.add(drums, 4 * kBar, 8 * kBar, longSwing(0.2));
    f.add(piano, kBar, 5 * kBar, longSwing(0.4));
    automate(drums, {4 * kBar, 0.1f, 0.0f, {}}, {8 * kBar, 0.5f, 0.0f, {}});
    makeSameAsDrums(6 * kBar);
    for (const doc::TrackId t : {drums, piano}) {
      CHECK(f.regionOf(t).range == TickRange{kBar, 5 * kBar});
      CHECK(heard(t, 2 * kBar) == doctest::Approx(0.1).epsilon(0.001));
      CHECK(heard(t, 4 * kBar) == doctest::Approx(0.1).epsilon(0.001));
      CHECK(heard(t, 4 * kBar + 2 * kQ) == doctest::Approx(0.15).epsilon(0.001));
      CHECK(heard(t, 5 * kBar - 1) == doctest::Approx(0.2).epsilon(0.001));
    }
  }
}

TEST_CASE("GU3 groove window: on the tracks, a click on a section picks its groove in the open window and a drag of its point edits it; the selection stays") {
  Fixture f;
  threeTracks(f);
  f.clickChip();
  const GrooveStrip& gs = f.arr->grooveStrip();
  REQUIRE(gs.groups().size() == 2);
  REQUIRE(gs.focused() == 0);
  const size_t h0 = f.history();
  const auto sel = f.arr->selection();
  f.d.click({f.arr->xOfTick(static_cast<double>(kBar) + 1.2 * kQ), f.bodyY("Piano")});
  f.d.step();
  CHECK(gs.focused() == 1);
  CHECK(gs.groups().size() == 2);
  CHECK(f.arr->selection().tracks == sel.tracks);
  CHECK(f.arr->selection().time == sel.time);
  CHECK(f.history() == h0);
  const Vec2 n = f.rowNode("Bass", kBar);  // of the other group
  f.d.drag(n, {n.x - 6.0f, n.y}, 6);
  f.d.step();
  CHECK(f.history() == h0 + 1);
  CHECK(gs.focused() == 0);
  CHECK_FALSE(f.regionOf(f.trackId("Bass")).groove.beat == swung(0.2));
  CHECK(f.regionOf(f.trackId("Bass")).groove == f.regionOf(f.trackId("Drums")).groove);
  CHECK(f.regionOf(f.trackId("Piano")).groove.beat == swung(0.4));
}

TEST_CASE("GU3 groove window: a selected track that shares its stored groove with an unselected one is picked by a click and edited alone") {
  Fixture f;
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass"), piano = f.trackId("Piano");
  f.add(drums, kBar, 5 * kBar, swung(0.2));
  f.add(piano, kBar, 5 * kBar, swung(0.4));
  auto share = doc::ops::assignGroove(*f.ctx.doc(), std::vector<doc::TrackId>{bass}, doc::GrooveAssignment::mainGroove(f.grooveOf(drums)));
  REQUIRE(share.ok());
  REQUIRE(f.ctx.store().dispatch(share->command).ok());
  ArrangementView::Selection s;
  s.tracks = {piano, bass};
  s.time = TickRange{kBar, 5 * kBar};
  s.range = true;
  f.arr->setSelection(s);
  f.d.step();
  f.clickChip();
  GrooveStrip& gs = f.arr->grooveStrip();
  REQUIRE(gs.groups().size() == 2);
  for (const char* t : {"Piano", "Bass"}) {
    f.d.click({f.arr->xOfTick(static_cast<double>(kBar) + 1.2 * kQ), f.bodyY(t)});
    f.d.step();
    REQUIRE(gs.groups().size() == 2);
    CHECK(gs.trackLabel() == t);
  }
  REQUIRE(gs.setGroove(swung(-0.3), "Groove"));
  CHECK(f.regionOf(bass).groove.beat == swung(-0.3));
  CHECK(f.regionOf(drums).groove.beat == swung(0.2));
  CHECK(f.regionOf(piano).groove.beat == swung(0.4));
}

TEST_CASE("GU3 groove window: ten grooves: the list scrolls and the window stays on screen, every control reachable") {
  Fixture f;
  const doc::TrackId bass = f.trackId("Bass");
  for (int i = 0; i < 10; ++i) f.add(bass, i * kBar, (i + 1) * kBar, swung(0.045 * (i + 1)));
  ArrangementView::Selection s;
  s.tracks = {bass};
  s.time = TickRange{0, 10 * kBar};
  s.range = true;
  f.arr->setSelection(s);
  f.d.step();
  REQUIRE(f.arr->grooveStrip().openFromSelection());
  f.d.step();
  f.d.tree().layoutNow();
  auto& w = window(f);
  REQUIRE(w.rowCount() == 10);
  const IRect screen = f.d.rect("overlay"), r = w.rect();
  CHECK(r.y >= screen.y);
  CHECK(r.bottom() <= screen.bottom());
  const IRect list = f.get<ScrollView>("grooves")->rect();
  CHECK(w.row(0).rect().h >= 40);
  CHECK(list.h < 5 * w.row(0).rect().h);
  CHECK(w.row(9).rect().y >= list.bottom());  // below the fold ...
  REQUIRE(f.d.wheel(mid(list), -40.0f));
  f.d.step();
  f.d.tree().layoutNow();
  CHECK(w.row(9).rect().bottom() <= list.bottom() + 1);  // ... and in it once scrolled
  const size_t h0 = f.history();
  dragFader(f, w.row(9).swing(), -10.0f);
  CHECK(f.history() == h0 + 1);
  CHECK(f.arr->grooveStrip().focused() == 9);
  const auto& ss = doc::findGroove(*f.ctx.doc(), f.grooveOf(bass))->sections;
  REQUIRE(ss.size() == 10);
  CHECK(swingOf(ss[9]) < 0.44);
  CHECK(ss[8].groove.beat == swung(0.045 * 9));
  // Its controls open under the list, on screen; the same click closes them.
  auto clickRow = [&] {
    const IRect q = w.row(9).rect();
    f.d.click({static_cast<float>(q.x) + 30.0f, static_cast<float>(q.y) + 0.5f * static_cast<float>(q.h)});
    f.d.step();
    f.d.tree().layoutNow();
  };
  const int32_t low = w.rect().h;
  clickRow();
  REQUIRE(w.detail());
  CHECK(w.rect().h > low);
  CHECK(w.rect().y >= screen.y);
  CHECK(w.rect().bottom() <= screen.bottom());
  CHECK(f.part("remove")->rect().bottom() <= w.rect().bottom());
  clickRow();
  CHECK_FALSE(w.detail());
  CHECK(w.rect().h == low);
}

TEST_CASE("GU3 groove mode: G shows the lines and the window and G hides both; automation mode comes back if it was on") {
  Fixture f;
  f.selectRow("Bass");
  f.arr->automation().setMode(true);
  (void)f.d.press("G");
  f.d.step();
  CHECK(f.arr->grooveStripOpen());
  CHECK(f.arr->grooveMode());
  CHECK_FALSE(f.arr->automation().mode());
  (void)f.d.press("G");
  f.d.step();
  CHECK_FALSE(f.arr->grooveStripOpen());
  CHECK_FALSE(f.arr->grooveMode());
  CHECK(f.arr->automation().mode());
}

TEST_CASE("GU3 groove mode: Ctrl+C and Ctrl+V copy the grooves, not the clips: a row onto every selected track, at its bars; one undo step") {
  Fixture f;
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass"), piano = f.trackId("Piano");
  f.add(drums, kBar, 3 * kBar, swung(0.2));
  f.add(drums, 3 * kBar, 5 * kBar, swung(0.5));
  f.add(piano, 8 * kBar, 10 * kBar, swung(-0.4));  // partly replaced by the paste
  const size_t clips = doc::findTrackPtr(*f.ctx.doc(), bass)->clips.size();
  f.selectRow("Drums");
  (void)f.d.press("G");
  f.d.step();
  REQUIRE(f.arr->grooveStripOpen());
  (void)f.d.press("Ctrl+C");
  f.d.step();
  CHECK(f.ctx.status().find("Copied 2 grooves from 1 track") != std::string::npos);
  ArrangementView::Selection s;
  s.tracks = {bass, piano};
  s.time = TickRange{6 * kBar, 7 * kBar};
  s.range = true;
  f.arr->setSelection(s);
  f.d.step();
  const size_t h0 = f.history();
  (void)f.d.press("Ctrl+V");
  f.d.step();
  CHECK(f.history() == h0 + 1);
  for (const doc::TrackId t : {bass, piano}) {
    const auto& ss = doc::findGroove(*f.ctx.doc(), f.grooveOf(t))->sections;
    REQUIRE(ss.size() == 2);
    CHECK(ss[0].range == TickRange{6 * kBar, 8 * kBar});
    CHECK(ss[0].groove.beat == swung(0.2));
    CHECK(ss[1].range == TickRange{8 * kBar, 10 * kBar});
    CHECK(ss[1].groove.beat == swung(0.5));
  }
  CHECK(doc::findTrackPtr(*f.ctx.doc(), bass)->clips.size() == clips);
  CHECK(*f.arr->selection().time == TickRange{6 * kBar, 10 * kBar});
  // Again: right after it.
  (void)f.d.press("Ctrl+V");
  f.d.step();
  CHECK(doc::findGroove(*f.ctx.doc(), f.grooveOf(bass))->sections.size() == 4);
  CHECK(*f.arr->selection().time == TickRange{10 * kBar, 14 * kBar});
  // Delete: those bars straight, the clips stay.
  (void)f.d.press("Delete");
  f.d.step();
  CHECK(doc::findGroove(*f.ctx.doc(), f.grooveOf(bass))->sections.size() == 2);
  CHECK(doc::findTrackPtr(*f.ctx.doc(), bass)->clips.size() == clips);
}

TEST_CASE("GU3 groove mode (TB.10): grooves copied in one project are pasted in another; copying clips anywhere puts the clips first") {
  Fixture a, b;
  const auto shared = std::make_shared<Clipboards>();
  a.ctx.setClipboards(shared);
  b.ctx.setClipboards(shared);
  a.add(a.trackId("Drums"), kBar, 3 * kBar, swung(0.2));
  a.selectRow("Drums");
  (void)a.d.press("G");
  a.d.step();
  (void)a.d.press("Ctrl+C");
  a.d.step();
  const doc::TrackId bass = b.trackId("Bass");
  ArrangementView::Selection s;
  s.tracks = {bass};
  s.time = TickRange{6 * kBar, 7 * kBar};
  s.range = true;
  b.arr->setSelection(s);
  b.d.step();
  const size_t h = b.history(), clips = doc::findTrackPtr(*b.ctx.doc(), bass)->clips.size();
  (void)b.d.press("Ctrl+V");
  b.d.step();
  CHECK(b.history() == h + 1);
  const auto& ss = doc::findGroove(*b.ctx.doc(), b.grooveOf(bass))->sections;
  REQUIRE(ss.size() == 1);
  CHECK(ss[0].range.start == 6 * kBar);
  CHECK(ss[0].groove.beat == swung(0.2));
  CHECK(doc::findTrackPtr(*b.ctx.doc(), bass)->clips.size() == clips);
  // Clips copied in the first project: Ctrl+V in the second pastes those.
  (void)a.d.press("G");
  a.d.step();
  REQUIRE_FALSE(shared->grooveRange.rows.empty());
  a.headerClick("Bass", mod::kNone);  // the arrangement has the keyboard
  ArrangementView::Selection c;
  const doc::Track& from = *doc::findTrackPtr(*a.ctx.doc(), a.trackId("Bass"));
  c.tracks = {from.id};
  c.clips = {{from.id, from.clips.front().id}};
  a.arr->setSelection(c);
  a.d.step();
  CHECK(a.d.press("Ctrl+C") == KeyResult::Action);
  CHECK(shared->grooveRange.rows.empty());
  CHECK(shared->clips.clips.size() == 1);
}

TEST_CASE("GU3 groove mode: a copied groove takes its over-time curve along") {
  Fixture f;
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass");
  f.add(drums, kBar, 5 * kBar, swung(0.2));
  f.selectRow("Drums");
  f.clickChip();
  GrooveStrip& gs = f.arr->grooveStrip();
  std::vector<doc::Breakpoint> pts(2);
  pts[0].tick = kBar;
  pts[0].value = 0.0f;
  pts[1].tick = 4 * kBar;
  pts[1].value = 0.6f;
  REQUIRE(gs.setAutomationCurve(doc::ParamKind::GrooveSwing, pts));
  REQUIRE(gs.copy());
  ArrangementView::Selection s;
  s.tracks = {bass};
  s.time = TickRange{8 * kBar, 9 * kBar};
  s.range = true;
  f.arr->setSelection(s);
  REQUIRE(gs.paste());
  bool found = false;
  for (const doc::AutomationLane* l : doc::grooveLanes(*f.ctx.doc(), f.grooveOf(bass))) {
    if (l->param.kind != doc::ParamKind::GrooveSwing) continue;
    for (const doc::Breakpoint& b : l->points)
      if (b.tick == 11 * kBar) {
        found = true;
        CHECK(static_cast<double>(b.value) == doctest::Approx(0.6));
      }
  }
  CHECK(found);
}

TEST_CASE("GU3 groove mode: bars copied out of the middle of a ramp take their part of it along, bent as it was; a plain groove pasted beside a curve plays its own value") {
  Fixture f;
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass"), piano = f.trackId("Piano");
  f.add(drums, kBar, 9 * kBar, swung(0.2));
  const doc::GrooveId ramped[1] = {f.grooveOf(drums)};
  const std::vector<doc::Breakpoint> pts = {{kBar, 0.0f, 0.5f, {}}, {8 * kBar, 0.6f, 0.0f, {}}};
  const auto ramp = doc::ops::setGrooveAutomation(*f.ctx.doc(), f.ctx.store().ids(), ramped, doc::ParamKind::GrooveSwing, doc::GrooveLayer::Beat,
                                                  {kBar, 9 * kBar}, pts);
  REQUIRE(ramp.ok());
  REQUIRE(f.ctx.store().dispatch(ramp->command).ok());
  f.d.step();
  const auto swingAt = [&](doc::TrackId t, Ticks at) {
    const doc::GrooveSlot& g = *doc::trackGroove(*f.ctx.doc(), t);
    for (const doc::GrooveSection& s : g.sections)
      if (at >= s.range.start && at < s.range.end) return static_cast<double>(doc::grooveLayersAt(s.groove, doc::grooveLanes(*f.ctx.doc(), g.id), at).beat.swing);
    return -1.0;
  };
  const auto copyPaste = [&](doc::TrackId from, TickRange r, doc::TrackId to, Ticks at) {
    ArrangementView::Selection s;
    s.tracks = {from};
    s.time = r;
    s.range = true;
    f.arr->setSelection(s);
    f.d.step();
    (void)f.d.press("Ctrl+C");
    f.d.step();
    s.tracks = {to};
    s.time = TickRange{at, at + kBar};
    f.arr->setSelection(s);
    f.d.step();
    const size_t h = f.history();
    (void)f.d.press("Ctrl+V");
    f.d.step();
    CHECK(f.history() == h + 1);
  };
  f.arr->setGrooveMode(true);
  f.d.step();
  copyPaste(drums, {3 * kBar, 5 * kBar}, bass, 12 * kBar);
  REQUIRE(swingAt(drums, 4 * kBar) > swingAt(drums, 3 * kBar) + 0.01);
  for (const Ticks t : {Ticks{0}, kBar / 2, kBar, 3 * kBar / 2})
    CHECK(swingAt(bass, 12 * kBar + t) == doctest::Approx(swingAt(drums, 3 * kBar + t)).epsilon(1e-3));
  // A groove without a curve after that one, on the same track.
  f.add(piano, 0, kBar, swung(0.45));
  copyPaste(piano, {0, kBar}, bass, 16 * kBar);
  CHECK(swingAt(bass, 16 * kBar) == doctest::Approx(0.45));
  CHECK(swingAt(bass, 13 * kBar) == doctest::Approx(swingAt(drums, 4 * kBar)).epsilon(1e-3));
  // Pasted after a ramp whose last point lies on its section's end: the ramp stays.
  auto l = std::make_shared<doc::AutomationLane>();
  l->id = f.ctx.store().ids().lane();
  l->param = doc::ParamRef::groove(doc::ParamKind::GrooveSwing, f.grooveOf(piano), doc::GrooveLayer::Beat);
  l->points = {{0, 0.45f, 0.0f, f.ctx.store().ids().breakpoint()}, {kBar, 0.85f, 0.0f, f.ctx.store().ids().breakpoint()}};
  REQUIRE(f.ctx.store().dispatch(doc::AddAutomationLane{piano, l}).ok());
  f.d.step();
  REQUIRE(swingAt(piano, kBar / 2) == doctest::Approx(0.65));
  copyPaste(bass, {16 * kBar, 17 * kBar}, piano, 4 * kBar);
  CHECK(swingAt(piano, 4 * kBar) == doctest::Approx(0.45));
  CHECK(swingAt(piano, kBar / 2) == doctest::Approx(0.65));
}

TEST_CASE("GU3 marks: the same settings have the same colour on every track, different ones on one track two; in groove mode each section is named") {
  Fixture f;
  const doc::TrackId drums = f.trackId("Drums"), bass = f.trackId("Bass");
  f.add(drums, kBar, 3 * kBar, swung(0.2));
  f.add(drums, 3 * kBar, 5 * kBar, swung(0.5));
  f.add(bass, 6 * kBar, 8 * kBar, swung(0.5));
  const GrooveStrip& gs = f.arr->grooveStrip();
  f.arr->setGrooveMode(true);
  const auto d = gs.shownMarks(drums), b = gs.shownMarks(bass);
  REQUIRE(d.size() == 2);
  REQUIRE(b.size() == 1);
  CHECK_FALSE(d[0].colour == d[1].colour);
  CHECK(d[1].colour == b[0].colour);
  CHECK(d[0].label != d[1].label);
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

TEST_CASE("GU3.1 groove window (real dispatch): a new groove starts on a half-and-half MOS at 1:1, nothing moving; Steps keeps to it and keeps the hardness") {
  Fixture f;
  const doc::TrackId drums = f.trackId("Drums");
  const doc::Snapshot before = f.ctx.doc();
  f.create();
  CHECK(f.ctx.doc() == before);  // opening edits nothing
  GrooveStrip& gs = f.arr->grooveStrip();
  auto* tiles = f.get<groove::MosPicker>("mos-picker");
  auto* hard = f.get<groove::HardnessSlider>("hardness");
  auto line = [&] { return f.get<Label>("text")->text(); };
  auto tile = [&] { return tiles->slotLabel(static_cast<size_t>(tiles->selectedSlot())); };
  auto unmoved = [&] { return doc::RegionWarps(*f.ctx.doc()).noteWarp(drums).identity(); };
  CHECK(gs.shown() == doc::grooveStart(kQ, 2));
  CHECK(tile() == "1L 1s");
  CHECK(tiles->slotLabel(0) == "Even");  // still there to pick
  CHECK(hard->enabled());
  CHECK(hard->ratioText() == "1:1");
  CHECK(line() == "Straight, so nothing moves yet: drag Hardness or Swing");
  // Steps: 3, 4, 5, 6, 7, each on its own start, straight.
  const size_t h0 = f.history();
  for (const auto& [n, name] : {std::pair{3, "2L 1s"}, std::pair{4, "2L 2s"}, std::pair{5, "3L 2s"}, std::pair{6, "3L 3s"}, std::pair{7, "4L 3s"}}) {
    CAPTURE(n);
    f.press("divisions-up");
    CHECK(f.regionOf(drums).groove.beat == doc::grooveStart(kQ, n));
    CHECK(tile() == std::string(name));
    CHECK(unmoved());
  }
  CHECK(f.history() == h0 + 5);
  CHECK(line() == "Straight, so nothing moves yet: drag Hardness or Swing");
  CHECK(gs.spanLabel() == "7 per beat");  // (a division: its MOS is not heard yet)
  // The circle: seven equal steps with the letters they get.
  groove::GrooveCircle& c = gs.window()->circle();
  CHECK(c.word() == doc::grooveWord(doc::grooveStart(kQ, 7)));
  const auto& ring = c.ring(doc::GrooveLayer::Beat);
  REQUIRE(ring.cls.size() == 7);
  CHECK(std::count(ring.cls.begin(), ring.cls.end(), uint8_t{0}) == 4);
  for (size_t k = 0; k < 7; ++k) CHECK(ring.onset[k] == doctest::Approx(static_cast<double>(k) / 7.0).epsilon(1e-4));
  // One drag of Hardness, one undo step: uneven.
  const float y = mid(hard->rect()).y;
  f.d.drag({hard->xOf(0.0), y}, {hard->xOf(1.0 / 3.0), y}, 6);
  f.d.step();
  CHECK(f.history() == h0 + 6);
  CHECK(f.regionOf(drums).groove.beat.mos == doc::GrooveMos{4, 3, 0});
  CHECK(f.regionOf(drums).groove.beat.hardness == doc::grooveHardnessOfRatio(2, 1));
  CHECK_FALSE(unmoved());
  CHECK(gs.spanLabel() == "7 per beat \xC2\xB7 4L 3s");
  // Another step count keeps it; left of the middle too.
  f.press("divisions-down");
  CHECK(f.regionOf(drums).groove.beat.mos == doc::GrooveMos{3, 3, 0});
  CHECK(hard->ratioText() == "2:1");
  f.d.drag({hard->xOf(1.0 / 3.0), y}, {hard->xOf(-0.5), y}, 6);
  f.d.step();
  f.press("divisions-down");
  CHECK(f.regionOf(drums).groove.beat.mos == doc::GrooveMos{3, 2, 0});
  CHECK(f.regionOf(drums).groove.beat.hardness == -0.5f);
  // Even is a pick, and stays one until the steps change.
  f.d.click(mid(tiles->slotRect(0)));
  f.d.step();
  CHECK(f.regionOf(drums).groove.beat == doc::grooveDivide(kQ, 5));
  CHECK(tile() == "Even");
  CHECK(line() == "Straight, so nothing moves yet: drag Swing or pick a pattern");
  f.press("divisions-up");
  CHECK(f.regionOf(drums).groove.beat == doc::grooveStart(kQ, 6));
}

TEST_CASE("GU3.1 groove window (real dispatch): opening an Even groove leaves it Even; a two-step point is still its swing, and the circle says so") {
  Fixture f;
  const doc::TrackId drums = f.trackId("Drums");
  f.add(drums, kBar, 5 * kBar, doc::grooveDivide(kQ, 3));
  const doc::Snapshot before = f.ctx.doc();
  f.selectRow("Drums");
  f.clickChip();
  REQUIRE(f.arr->grooveStripOpen());
  CHECK(f.arr->grooveStrip().shown() == doc::grooveDivide(kQ, 3));
  CHECK(f.get<groove::MosPicker>("mos-picker")->selectedSlot() == 0);
  f.arr->grooveStrip().close();
  f.d.step();
  CHECK(f.ctx.doc() == before);
  // A new one with its point dragged: the swing fader, not a hidden hand offset, with the MOS still at 1:1 under it.
  f.selectRow("Bass");
  f.clickChip();
  f.warpInStrip();
  const doc::Groove& g = f.regionOf(f.trackId("Bass")).groove.beat;
  CHECK(g.mos == doc::GrooveMos{1, 1, 0});
  CHECK(g.hardness == 0.0f);
  CHECK(g.offsets.empty());
  CHECK(doc::grooveNodes(g)[0].dst == 2 * kQ / 3);
  CHECK(f.arr->grooveStrip().window()->circle().titleText().find("swing 67%") != std::string::npos);
}

// BR23.A (ticket 2026-12-22_17-08-03): the click on a groove selects its bars, and Ctrl+E still cuts at the click.
// Ticket 2026-12-23 "Groove doesn't seem to work at all": 8ths, the grid drawn as 32nds by the zoom, a bounce of them.
TEST_CASE("BR25.C groove window: on notes and on a bounce of them one press moves the off-beats, and a line says what moves or what keeps it") {
  Fixture f;
  const doc::TrackId bass = f.trackId("Bass");
  doc::IdSource& ids = f.ctx.store().ids();
  {
    doc::Batch b{"eighths", {}};
    for (const doc::ClipSlot& c : doc::findTrackPtr(*f.ctx.doc(), bass)->clips) b.commands.push_back(doc::RemoveClip{{bass, c.id}});
    doc::NoteClip c;
    c.id = ids.clip();
    c.length = 6 * kBar;
    std::vector<doc::Note> notes;
    for (Ticks at = 0; at < c.length; at += kQ / 2) {
      doc::Note n;
      n.id = ids.note();
      n.start = at;
      n.length = kQ / 4;
      notes.push_back(n);
    }
    c.notes = std::move(doc::NoteSeq::fromNotes(std::move(notes))).value();
    b.commands.push_back(doc::AddClip{bass, std::make_shared<const doc::NoteClip>(std::move(c))});
    REQUIRE(f.ctx.store().dispatch(b).ok());
    doc::SampleRef s;
    s.id = ids.sample();
    s.path = "samples/none.wav";
    s.rate = 48000.0;
    s.channels = 1;
    s.frames = static_cast<int64_t>(f.ctx.doc()->timeline->tempoMap.ticksToSeconds(6 * kBar) * s.rate) + 1;
    s.displayName = "Bounce";
    const doc::ops::RenderRegion all[] = {{0, 6 * kBar}};
    auto e = doc::ops::bounceToNewTrack(*f.ctx.doc(), ids, bass, s, 0, all);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(f.ctx.store().dispatch(e->command).ok());
  }
  GridSpec g;
  g.mode = GridMode::Fixed;
  g.fixedExp = 5;  // 1/32
  f.ctx.setGrid(g);
  f.d.step();
  const doc::TrackId bounce = f.trackId("Bass Bounce");
  const Ticks off = kBar + kQ / 2;
  auto line = [&] { return f.get<Label>("text")->text(); };
  auto offered = [&] { return f.part("act")->visible() ? f.get<Button>("act")->text() : std::string(); };

  // The notes: two steps a beat, for 8ths, and one press swings them.
  f.selectRow("Bass");
  f.clickChip();
  REQUIRE(f.arr->grooveStripOpen());
  CHECK(f.arr->grooveStrip().divisions() == 2);
  CHECK(line().starts_with("Straight"));
  CHECK(offered() == "Add Swing");
  size_t h0 = f.history();
  f.press("act");
  CHECK(f.history() == h0 + 1);
  const doc::RegionWarps swung(*f.ctx.doc());
  CHECK(swung.noteWarp(bass).fwd(off) == kBar + kQ * 5 / 8);  // (50 %: a quarter of the half beat)
  CHECK(line().starts_with("Moves 16 of 32 notes, up to "));
  CHECK(offered().empty());
  // The slider says 50 % and goes on from there; the line follows it.
  auto* swing = f.get<Fader>("swing");
  CHECK(swing->value() == doctest::Approx(50.0));
  const std::string before = line();
  const Vec2 from = mid(swing->thumbRect());
  f.d.drag(from, {from.x + 0.2f * static_cast<float>(swing->rect().w), from.y}, 6);
  f.d.step();
  CHECK(line() != before);
  CHECK(line().starts_with("Moves 16 of 32 notes, up to "));
  // Finer steps than the 8ths: nothing to move, and the way back.
  REQUIRE(f.arr->grooveStrip().setDivisions(8));
  f.d.step();
  CHECK(line().starts_with("Nothing moves: these steps are finer"));
  CHECK(offered() == "Use 2 Steps");
  f.press("act");
  CHECK(line().starts_with("Moves 16 of 32 notes"));

  // The bounce: straight, then swung, then warped so that what is in it moves.
  f.selectRow("Bass Bounce");
  f.d.step();
  REQUIRE(f.arr->grooveStripOpen());
  CHECK(offered() == "Add Swing");
  CHECK(f.arr->grooveStrip().divisions() == 2);  // (what is in it is not known: steps that move all of it)
  f.press("act");
  CHECK(line() == "Nothing moves: Warp is off on 1 audio clip, so only its start can");
  CHECK(offered() == "Move It Too");
  h0 = f.history();
  const doc::Snapshot was = f.ctx.doc();
  f.press("act");
  CHECK(f.history() == h0 + 1);
  CHECK(line().starts_with("Moves 1 audio clip, up to "));
  CHECK(offered().empty());
  auto playsAt = [&](Ticks t) {
    const doc::Project& p = *f.ctx.doc();
    const doc::RegionWarps w(p);
    WarpPool pool;
    std::vector<WarpRange> r;
    doc::audioClipWarps(doc::lowerAudioTrack(p, *doc::findTrack(p, bounce)), w.noteWarp(bounce), pool, r);
    REQUIRE(r.size() == 1);
    return pool.view(r[0]).fwd(t);
  };
  CHECK(playsAt(off) == kBar + kQ * 5 / 8);
  CHECK(playsAt(2 * kBar) == 2 * kBar);
  REQUIRE(f.ctx.store().undo());
  CHECK(f.ctx.doc() == was);
  f.d.step();
  CHECK(offered() == "Move It Too");
}

TEST_CASE("groove mode (BR23.A): Ctrl+E after a click on a groove cuts the MIDI clip there, one undo step") {
  Fixture f;
  const doc::TrackId bass = f.trackId("Bass");
  f.add(bass, 0, 8 * kBar, doc::grooveSwing(doc::grooveDivide(kQ, 2), 1.0 / 3.0));
  f.arr->setGrooveMode(true);
  f.d.step();
  const size_t h0 = f.history(), n0 = doc::findTrackPtr(*f.ctx.doc(), bass)->clips.size();
  f.d.click({f.arr->xOfTick(static_cast<double>(2 * kBar) + 0.1 * kQ), f.bodyY("Bass")});
  f.d.step();
  CHECK(f.arr->selection().range);  // the groove's bars, as before
  CHECK(f.d.press("Ctrl+E") != KeyResult::Unhandled);  // (the window has the keys, and hands it on)
  CHECK(f.history() == h0 + 1);
  const doc::Track& t = *doc::findTrackPtr(*f.ctx.doc(), bass);
  REQUIRE(t.clips.size() == n0 + 1);
  CHECK(t.clips[0].end() == 2 * kBar);
  CHECK(t.clips[1].start() == 2 * kBar);
}

TEST_CASE("groove mode (SEL.1, real dispatch): a range dragged from right to left opens the window and Play starts at its left edge; "
          "so does a groove picked by its label; a click on a groove keeps the click") {
  Fixture f;
  const doc::TrackId bass = f.trackId("Bass");
  f.arr->setGrooveMode(true);
  f.d.step();
  f.d.drag({f.arr->xOfTick(5.0 * kBar) + 0.5f, f.bodyY("Bass")}, {f.arr->xOfTick(static_cast<double>(kBar)) + 0.5f, f.bodyY("Drums")}, 8);
  f.d.step();
  f.d.tree().layoutNow();
  REQUIRE(f.arr->grooveStripOpen());
  REQUIRE(f.arr->selection().time.has_value());
  CHECK(*f.arr->selection().time == TickRange{kBar, 5 * kBar});
  CHECK(f.ctx.startMarker() == kBar);
  f.arr->grooveStrip().close();
  f.add(bass, 2 * kBar, 5 * kBar, doc::grooveSwing(doc::grooveDivide(kQ, 2), 1.0 / 3.0));
  REQUIRE(f.d.enableGpu().ok());  // (the label's width is its text's)
  f.arr->setSelection({});
  f.d.step();
  const auto marks = f.arr->grooveStrip().rowMarks(bass);
  REQUIRE(marks.size() == 1);
  const Rect l = f.arr->grooveStrip().markLabelRect(bass, marks[0]);
  REQUIRE(l.x1 > l.x0);
  f.ctx.setStartMarker(7 * kBar);
  f.d.click(mid(l));
  f.d.step();
  REQUIRE(f.arr->selection().time.has_value());
  CHECK(*f.arr->selection().time == TickRange{2 * kBar, 5 * kBar});
  CHECK(f.ctx.startMarker() == 2 * kBar);
  // BR23.A: Ctrl+E cuts at the click, so the marker is there.
  f.arr->grooveStrip().close();
  f.arr->setGrooveMode(true);
  f.arr->setSelection({});
  f.d.step();
  f.d.tree().layoutNow();
  f.d.click({f.arr->xOfTick(3.0 * kBar + 0.5 * kQ) + 0.5f, f.bodyY("Bass")});
  CHECK(f.ctx.startMarker() == 3 * kBar + kQ / 2);
}
