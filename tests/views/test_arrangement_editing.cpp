// T3.9 arrangement editing: selection (click, Shift / Ctrl, rubber band = time selection, Ctrl+A, track headers),
// clip move with relative snap on a 7-tuplet grid, Alt-drag copy, cross-track drag, edge resize, split, duplicate,
// consolidate, delete, the time edits, Ctrl+Shift+M, Ctrl+L, `0`, the clipboard, the right-click grid menu and
// Ctrl+1–5, double-click into the clip view; every edit exactly one undo step, a 60-frame drag one undo entry and no
// document change while it runs; a drag frame damages only the dragged clip's old and new rects; partial redraws
// during drags equal full ones; the `arrangement-selection` golden.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ostream>
#include <string>

#include "pq/document/automation_curve.h"
#include "pq/ui/image.h"
#include "pq/ui/offscreen.h"
#include "pq/ui/overlay.h"
#include "pq/ui/renderer.h"
#include "pq/ui/scene_textures.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/arrangement/automation.h"
#include "pq/views/fake_transport.h"
#include "pq/views/mixer/mixer.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_scenes.h"
#include "../../src/views/src/shell/shell_widgets.h"
#include "../ui/golden_check.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

constexpr Ticks kBar = kTicksPerWhole;  // 4/4 in the fixture's first 16 bars
constexpr const char* kArr = "main/body/top/track-area/arrangement";

struct Fixture {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d;
  std::unique_ptr<Shell> shell;
  ArrangementView* arr = nullptr;
  explicit Fixture(uint32_t w = 1280, uint32_t h = 800) : d(w, h) {
    REQUIRE(ctx.openProject(views::test::fixtureDir("arrangement")).ok());
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    arr = dynamic_cast<ArrangementView*>(d.find(kArr));
    REQUIRE(arr != nullptr);
    d.tree().layoutNow();
  }
  ~Fixture() { d.tree().setRoot(std::make_unique<Widget>()); }  // widgets before the context they observe

  size_t history() const { return ctx.store().history().cursor(); }
  const doc::Track& track(std::string_view name) const {
    const doc::Track* found = nullptr;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      if (!found && t.name == name) found = &t;
    });
    REQUIRE(found != nullptr);
    return *found;
  }
  int32_t row(std::string_view name) const {
    const auto rows = arr->rows();
    for (size_t i = 0; i < rows.size(); ++i)
      if (rows[i].track->name == name) return static_cast<int32_t>(i);
    FAIL("no row " << name);
    return -1;
  }
  // The i-th clip of a track (in time order).
  doc::ClipRef clip(std::string_view trackName, size_t i) const {
    const doc::Track& t = track(trackName);
    REQUIRE(i < t.clips.size());
    return {t.id, t.clips[i].id};
  }
  // The clip with this id wherever it is now (nullptr: gone).
  const doc::NoteClip* find(doc::ClipId id, doc::TrackId* on = nullptr) const {
    const doc::NoteClip* c = nullptr;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      for (const doc::ClipSlot& s : t.clips)
        if (s.id == id) {
          c = s.clip.get();
          if (on) *on = t.id;
        }
    });
    return c;
  }
  const doc::NoteClip& get(const doc::ClipRef& r) const {
    const doc::NoteClip* c = find(r.clip);
    REQUIRE(c != nullptr);
    return *c;
  }
  // Points in a clip's title strip / body, `dt` ticks after its start; in a row's lane at a tick.
  Vec2 title(const doc::ClipRef& r, Ticks dt) {
    const IRect lane = arr->rowLaneRect(rowOfTrack(r.track));
    return {arr->xOfTick(static_cast<double>(get(r).start + dt)) + 0.5f, static_cast<float>(lane.y + 7)};
  }
  Vec2 body(const doc::ClipRef& r, Ticks dt) {
    const IRect lane = arr->rowLaneRect(rowOfTrack(r.track));
    return {arr->xOfTick(static_cast<double>(get(r).start + dt)) + 0.5f, static_cast<float>(lane.bottom() - 8)};
  }
  Vec2 lane(std::string_view rowName, Ticks t) {
    // RT.4: the default row is three header lines tall, so the lower rows can start below the view: scroll to it.
    arr->revealRow(row(rowName));
    d.tree().layoutNow();
    const IRect lane = arr->rowLaneRect(row(rowName));
    return {arr->xOfTick(static_cast<double>(t)) + 0.5f, static_cast<float>(lane.bottom() - 8)};
  }
  int32_t rowOfTrack(doc::TrackId id) const {
    const auto rows = arr->rows();
    for (size_t i = 0; i < rows.size(); ++i)
      if (rows[i].id == id) return static_cast<int32_t>(i);
    FAIL("track is not a row");
    return -1;
  }
  std::vector<Ticks> starts(std::string_view trackName) const {
    std::vector<Ticks> v;
    for (const doc::ClipSlot& s : track(trackName).clips) v.push_back(s.clip->start);
    return v;
  }
  bool selected(const doc::ClipRef& r) const { return arr->clipSelected(r.clip); }
};

}  // namespace

TEST_CASE("arrangement editing: click selects and shows the clip; Shift adds, Ctrl toggles; marker; Ctrl+A; headers") {
  Fixture f;
  const size_t h0 = f.history();
  const doc::ClipRef bassA = f.clip("Bass", 0), bassB = f.clip("Bass", 1);
  f.d.click(f.title(bassA, kBar));
  REQUIRE(f.arr->selection().clips.size() == 1);
  CHECK(f.selected(bassA));
  CHECK(f.ctx.detailClip().clip == bassA.clip);  // the clip view shows it (Live)
  REQUIRE(f.arr->timeSelection().has_value());
  CHECK(*f.arr->timeSelection() == TickRange{0, 4 * kBar});
  CHECK(f.arr->selection().tracks == std::vector<doc::TrackId>{bassA.track});
  CHECK(f.d.tree().focus() == f.arr);

  f.d.click(f.title(bassB, kBar), mod::kShift);
  CHECK(f.arr->selection().clips.size() == 2);
  CHECK(*f.arr->timeSelection() == TickRange{0, 8 * kBar});
  CHECK(f.ctx.detailClip().clip == bassB.clip);
  f.d.click(f.title(bassA, kBar), mod::kCtrl);
  CHECK_FALSE(f.selected(bassA));
  CHECK(f.selected(bassB));
  f.d.click(f.title(bassA, kBar), mod::kCtrl);
  CHECK(f.selected(bassA));
  // A click on one clip of a multiple selection selects just it.
  f.d.click(f.title(bassB, kBar / 2));
  CHECK(f.arr->selection().clips.size() == 1);
  CHECK(f.selected(bassB));
  // BR22.H: Shift extends over the clips between (the highlight did, while a copy took only the two clicked).
  CHECK(f.d.press("ctrl+d") != KeyResult::Unhandled);
  f.d.step();
  const doc::ClipRef bassC = f.clip("Bass", 2);
  f.d.click(f.title(bassA, kBar));
  f.d.click(f.title(bassC, kBar), mod::kShift);
  CHECK(f.selected(bassA));
  CHECK(f.selected(bassB));
  CHECK(f.selected(bassC));
  CHECK(*f.arr->timeSelection() == TickRange{0, 12 * kBar});
  REQUIRE(f.ctx.undo());
  f.d.step();

  // Empty lane space: the insert marker (snapped: the adaptive 1/4 grid at the default zoom) on that track.
  f.d.click(f.lane("Strings", kBar + 300));
  CHECK(f.arr->selection().clips.empty());
  REQUIRE(f.arr->selection().time.has_value());
  CHECK(*f.arr->selection().time == TickRange{kBar, kBar});
  CHECK(f.arr->selection().tracks == std::vector<doc::TrackId>{f.track("Strings").id});
  CHECK_FALSE(f.arr->timeSelection().has_value());  // a marker is not a range (Z fits the song)

  // A click in a clip's body selects it and puts the marker there. BR17.C (ticket 2026-12-17_18-33-33): the time
  // selection is the clip's span (it was the marker: an empty selection); the marker is Selection::insert.
  f.d.click(f.body(bassB, kBar + 200));
  CHECK(f.selected(bassB));
  CHECK(*f.arr->selection().time == TickRange{f.get(bassB).start, f.get(bassB).start + f.get(bassB).length});
  CHECK(f.arr->selection().insert == std::optional<Ticks>{5 * kBar});

  // Ctrl+A: every clip (the folded group's too).
  CHECK(f.d.press("Ctrl+A") == KeyResult::Action);
  size_t all = 0;
  doc::forEachTrack(*f.ctx.doc(), [&](const doc::Track& t, const doc::Track*) { all += t.clips.size(); });
  CHECK(f.arr->selection().clips.size() == all);
  CHECK(all == 12);

  // A track header click selects the track (and nothing else).
  const IRect hdr = f.d.rect(std::string(kArr) + "/tracks/track[3]");  // Piano
  f.d.click({static_cast<float>(hdr.x + 40), static_cast<float>(hdr.y + 5)});
  CHECK(f.arr->selection().clips.empty());
  CHECK(f.arr->selection().tracks == std::vector<doc::TrackId>{f.track("Piano").id});
  CHECK(f.history() == h0);  // selection is not undoable (Q15)
}

// BR.AD (ticket 12-12_09-07-23): a click on a MIDI clip's title strip starts Play at the clip's start; a click on its
// body at the (snapped) click. Selected or not, stopped or playing (playback goes on). Audio clips: test_arrangement_audio.
TEST_CASE("arrangement editing (BR.AD, real dispatch): a MIDI clip's title click puts the start marker at the clip start, a body click at the click") {
  Fixture f;
  const doc::ClipRef bassB = f.clip("Bass", 1);
  const Ticks s = f.get(bassB).start;
  REQUIRE(s > 0);
  f.d.click(f.title(bassB, kBar + 300));  // unselected
  f.d.step();
  CHECK(f.selected(bassB));
  CHECK(f.ctx.startMarker() == s);
  CHECK(f.port.playhead().tick == s);
  f.d.click(f.body(bassB, kBar));  // the body: at the click (on the grid)
  f.d.step();
  CHECK(f.ctx.startMarker() == s + kBar);
  f.d.click(f.title(bassB, 2 * kBar));  // selected
  f.d.step();
  CHECK(f.ctx.startMarker() == s);
  f.ctx.playFrom(0);
  f.d.step();
  REQUIRE(f.port.playhead().playing);
  f.d.click(f.body(bassB, kBar));
  f.d.step();
  CHECK(f.ctx.startMarker() == s + kBar);
  f.d.click(f.title(bassB, 3 * kBar));
  f.d.step();
  CHECK(f.port.playhead().playing);
  CHECK(f.ctx.startMarker() == s);
  // Ctrl+click is no click in that sense: it puts the marker neither at the pointer nor at the clip it is on. Until SEL.1 it never
  // moved it. The user (ticket 2026-12-24_09-42-32): "Highlighted sections should always have the playhead on the very leftmost
  // highlighted point": an earlier clip added to the highlight takes the marker to its new left edge.
  f.ctx.stopButton();
  f.d.step();
  f.d.click(f.body(bassB, kBar));
  REQUIRE(f.ctx.startMarker() == s + kBar);
  f.d.click(f.title(f.clip("Bass", 0), kBar), mod::kCtrl);
  f.d.step();
  CHECK(f.ctx.startMarker() == f.get(f.clip("Bass", 0)).start);
}

// ---- T3.x-fix-edit (M3 review L19) --------------------------------------------------------------------------

TEST_CASE("arrangement editing: window focus loss cancels a clip drag and a volume drag; nothing recorded, undo usable") {
  Fixture f;
  const doc::ClipRef bassB = f.clip("Bass", 1);
  const doc::Snapshot before = f.ctx.doc();
  const size_t h0 = f.history();
  // A clip move in progress, then the window loses focus (alt-tab).
  const Vec2 from = f.title(bassB, 5000);
  f.d.move(from);
  f.d.down(from);
  f.d.move({from.x + 120.0f, from.y});
  REQUIRE(f.arr->dragging());
  f.shell->cancelInteraction();
  CHECK_FALSE(f.arr->dragging());
  CHECK(f.d.tree().captured() == nullptr);
  f.d.move({from.x + 200.0f, from.y});  // the pointer comes back with the button still down: nothing follows it
  f.d.up({from.x + 200.0f, from.y});
  CHECK(f.ctx.doc() == before);
  CHECK(f.history() == h0);
  // A volume drag (a document gesture): cancelled, the gesture is gone, undo works again.
  TrackHeader* h = f.arr->header(f.track("Bass").id);
  REQUIRE(h != nullptr);
  auto& strip = static_cast<MixerStrip&>(h->mixerSection().child(0));
  const IRect vb = strip.volume()->rect();
  const Vec2 c{static_cast<float>(vb.x + vb.w / 2), static_cast<float>(vb.y + vb.h / 2)};
  const float vol0 = f.track("Bass").mixer.volumeDb;
  const double box0 = strip.volume()->value();  // the box's own units (fader position)
  f.d.move(c);
  f.d.down(c);
  f.d.move({c.x, c.y - 25.0f});
  REQUIRE(f.ctx.store().inGesture());
  CHECK(f.track("Bass").mixer.volumeDb != vol0);
  f.shell->cancelInteraction();
  CHECK_FALSE(f.ctx.store().inGesture());
  CHECK(f.track("Bass").mixer.volumeDb == vol0);
  CHECK(strip.volume()->value() == doctest::Approx(box0));
  f.d.up({c.x, c.y - 25.0f});
  CHECK(f.ctx.doc() == before);
  CHECK(f.history() == h0);
  // Undo is not blocked by a dangling gesture.
  REQUIRE(f.ctx.store().dispatch(doc::SetTrackPan{f.track("Bass").id, 0.3f}).ok());
  CHECK(f.ctx.undo());
}

TEST_CASE("arrangement editing: capture loss cancels an automation drag; Esc during a range drag restores the selection") {
  Fixture f;
  const doc::TrackId bass = f.track("Bass").id;
  ArrangementAutomation& au = f.arr->automation();
  au.showLanes(bass, true);
  f.d.tree().layoutNow();
  f.d.step();
  const auto band = au.band(bass, doc::ParamRef::track(doc::ParamKind::TrackVolume, bass), false);
  REQUIRE(band.has_value());
  const doc::Snapshot before = f.ctx.doc();
  const size_t h0 = f.history();
  // A press on the (unautomated) line starts a breakpoint drag; the capture ends without a release.
  const Vec2 p{f.arr->xOfTick(2.0 * static_cast<double>(kBar)), au.yOfValue(*band, f.track("Bass").mixer.volumeDb)};
  f.d.move(p);
  f.d.down(p);
  f.d.move({p.x + 30.0f, p.y - 10.0f});
  REQUIRE(au.dragging());
  f.d.tree().releaseCapture();
  CHECK_FALSE(au.dragging());  // before T3.x-fix-edit the drag kept following the pointer
  f.d.move({p.x + 60.0f, p.y - 15.0f});
  f.d.up({p.x + 60.0f, p.y - 15.0f});
  CHECK(f.ctx.doc() == before);
  CHECK(f.history() == h0);

  // A selected clip, then a range drag in an empty lane cancelled by Esc: the clip selection comes back.
  const doc::ClipRef bassA = f.clip("Bass", 0);
  f.d.click(f.title(bassA, 2000));
  REQUIRE(f.selected(bassA));
  const ArrangementView::Selection sel0 = f.arr->selection();
  const Vec2 a = f.lane("Strings", kBar / 2), b = f.lane("Strings", 3 * kBar);  // empty lane space
  const Ticks start0 = f.ctx.startMarker();
  f.d.move(a);
  f.d.down(a);
  CHECK(f.ctx.startMarker() != start0);  // the press puts the start marker there
  f.d.move({(a.x + b.x) / 2, (a.y + b.y) / 2});
  f.d.move(b);
  REQUIRE(f.arr->selection().range);
  CHECK(f.d.press("Escape") == KeyResult::Widget);
  CHECK(f.ctx.startMarker() == start0);  // SW-A-22: Esc puts it back with the selection
  f.d.up(b);
  CHECK(f.ctx.startMarker() == start0);
  CHECK(f.selected(bassA));
  CHECK_FALSE(f.arr->selection().range);
  CHECK(f.arr->selection().clips.size() == sel0.clips.size());
}

TEST_CASE("arrangement editing (SW-A-21, real dispatch): a clip move survives a change elsewhere; a change to the dragged "
          "clip ends it with a status") {
  Fixture f;
  const doc::ClipRef bassA = f.clip("Bass", 0);
  const Ticks s0 = f.get(bassA).start;
  const doc::TrackId strings = f.track("Strings").id;
  const float bar = f.arr->xOfTick(static_cast<double>(kBar)) - f.arr->xOfTick(0.0);
  size_t h = f.history();
  Vec2 from = f.title(bassA, kBar / 2);
  f.d.move(from);
  f.d.down(from);
  f.d.move({from.x + bar * 0.5f, from.y});
  // Another view's edit (a track rename: not a mixer value) mid-drag.
  REQUIRE(f.ctx.store().dispatch(doc::RenameTrack{strings, "Pads"}).ok());
  f.d.step();
  f.d.move({from.x + bar + 2.0f, from.y});
  f.d.up({from.x + bar + 2.0f, from.y});
  CHECK(f.history() == h + 2);  // the rename and the move
  CHECK(f.get(bassA).start == s0 + kBar);
  // A change to the dragged clip itself: the drag ends (no move on release) and the status says so.
  h = f.history();
  from = f.title(bassA, kBar / 2);
  f.d.move(from);
  f.d.down(from);
  f.d.move({from.x + bar * 0.5f, from.y});
  REQUIRE(f.ctx.store().dispatch(doc::RenameClip{bassA, "Renamed"}).ok());
  f.d.step();
  CHECK(f.ctx.status().find("stopped") != std::string::npos);
  f.d.move({from.x + bar + 2.0f, from.y});
  f.d.up({from.x + bar + 2.0f, from.y});
  CHECK(f.history() == h + 1);  // only the rename
  CHECK(f.get(bassA).start == s0 + kBar);
}

TEST_CASE("arrangement editing (SW-A-23, real dispatch): Alt pressed mid-drag copies at once, without another move") {
  Fixture f;
  const doc::ClipRef bassA = f.clip("Bass", 0);
  const Ticks s0 = f.get(bassA).start;
  const size_t clips0 = f.track("Bass").clips.size();
  f.arr->setTimeView(0.0, 40.0 / static_cast<double>(kBar));
  f.d.step();
  const size_t h = f.history();
  const Vec2 from = f.title(bassA, kBar / 2), to{from.x + 16.0f * 40.0f, from.y};
  f.d.move(from);
  f.d.down(from);
  f.d.move({(from.x + to.x) * 0.5f, from.y});
  f.d.move(to);
  (void)f.d.keyDown(key::kLAlt, mod::kAlt);  // no pointer move after it
  f.d.up(to, PointerButton::Left, mod::kAlt);
  f.d.keyUp(key::kLAlt);
  CHECK(f.history() == h + 1);
  CHECK(f.track("Bass").clips.size() == clips0 + 1);  // a copy
  CHECK(f.get(bassA).start == s0);                    // the original stays
  // And Alt let go mid-drag is a move again.
  REQUIRE(f.ctx.undo());
  f.d.move(from);
  f.d.down(from, PointerButton::Left, mod::kAlt);
  f.d.move({(from.x + to.x) * 0.5f, from.y}, mod::kAlt);
  f.d.move(to, mod::kAlt);
  f.d.keyUp(key::kLAlt);
  f.d.up(to);
  CHECK(f.track("Bass").clips.size() == clips0);
  CHECK(f.get(bassA).start == s0 + 16 * kBar);
}

TEST_CASE("arrangement editing: view-state changes (fold, track and lane heights, lane visibility) mark the project dirty") {
  Fixture f;
  REQUIRE_FALSE(f.ctx.dirty());
  uint32_t projectBits = 0;
  auto sub = f.ctx.observe([&](uint32_t bits) { projectBits |= bits & view_change::kProject; });
  f.arr->setTrackHeight(f.track("Bass").id, 90.0f);
  CHECK(f.ctx.dirty());
  CHECK(projectBits != 0);
  // Saving cleans it; a fold makes it dirty again.
  const std::string dir = views::test::tempDir("viewstate_dirty");
  REQUIRE(f.ctx.saveProjectAs(dir).ok());
  CHECK_FALSE(f.ctx.dirty());
  const doc::Track* group = nullptr;
  doc::forEachTrack(*f.ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
    if (!group && t.kind == doc::TrackKind::Group) group = &t;
  });
  REQUIRE(group != nullptr);
  f.arr->toggleFold(group->id);
  CHECK(f.ctx.dirty());
  REQUIRE(f.ctx.saveProject().ok());
  CHECK_FALSE(f.ctx.dirty());
  // An automation lane's height (view state once the lane exists) and its visibility.
  const doc::TrackId bass = f.track("Bass").id;
  ArrangementAutomation& au = f.arr->automation();
  const doc::ParamRef vol = doc::ParamRef::track(doc::ParamKind::TrackVolume, bass);
  doc::AutomationLane lane;
  lane.id = f.ctx.store().ids().lane();
  lane.param = vol;
  doc::Breakpoint bp;
  bp.tick = kBar;
  bp.value = -6.0f;
  bp.id = f.ctx.store().ids().breakpoint();
  lane.points.push_back(bp);
  REQUIRE(f.ctx.store().dispatch(doc::AddAutomationLane{bass, std::make_shared<const doc::AutomationLane>(lane)}).ok());
  REQUIRE(f.ctx.saveProject().ok());
  CHECK_FALSE(f.ctx.dirty());
  au.showLanes(bass, true);
  au.setLaneHeight(bass, vol, 80.0f);
  CHECK(f.ctx.dirty());
  REQUIRE(f.ctx.saveProject().ok());
  CHECK_FALSE(f.ctx.dirty());
  au.hideLane(bass, 0);
  CHECK(f.ctx.dirty());
}

TEST_CASE("arrangement editing: drag-move with snap on a 7-tuplet grid lands on exact ticks; 60 frames = one undo step") {
  Fixture f;
  GridSpec g;
  g.mode = GridMode::Fixed;
  g.fixedExp = 4;  // 1/16
  g.tuplet = 7;    // 7 lines per quarter: every kPpq / 7 ticks
  f.ctx.setGrid(g);
  constexpr Ticks kCell = kPpq / 7;
  static_assert(kCell * 7 == kPpq);
  const doc::ClipRef bassB = f.clip("Bass", 1);
  const Ticks start0 = f.get(bassB).start;
  REQUIRE(start0 == 4 * kBar);
  f.arr->setTimeView(static_cast<double>(start0 - 2000), 24.0 / static_cast<double>(kCell));  // a cell = 24 px
  f.d.step();

  for (const float dx : {137.0f, -61.0f, 300.0f}) {
    const Ticks before = f.get(bassB).start;
    const size_t h0 = f.history();
    const doc::Snapshot snap0 = f.ctx.doc();
    const Vec2 from = f.title(bassB, 5000);
    const Vec2 to{from.x + dx, from.y};
    f.d.move(from);
    f.d.down(from);
    for (int i = 1; i <= 60; ++i) {
      f.d.move({from.x + dx * static_cast<float>(i) / 60.0f, from.y});
      f.d.step();
      CHECK(f.ctx.doc() == snap0);  // previewed, not dispatched
    }
    CHECK(f.arr->dragging());
    f.d.up(to);
    CHECK_FALSE(f.arr->dragging());
    CHECK(f.history() == h0 + 1);
    const Grid grid(g, f.ctx.doc()->timeline->sigMap, f.arr->pxPerTick());
    const auto raw = static_cast<Ticks>(std::llround(f.arr->tickAtX(to.x) - f.arr->tickAtX(from.x)));
    const Ticks expected = before + grid.snapDelta(before, raw);
    CHECK(f.get(bassB).start == expected);
    CHECK(expected != before);
    CHECK(expected % kCell == 0);  // on a 7-tuplet line (bars are whole quarters here)
    CHECK(f.selected(bassB));      // the moved clip stays selected
  }
  // Undo three times: back where it was.
  for (int i = 0; i < 3; ++i) REQUIRE(f.ctx.undo());
  CHECK(f.get(bassB).start == start0);

  // Esc cancels a drag: nothing dispatched, the release does nothing.
  const size_t h1 = f.history();
  const doc::Snapshot snap1 = f.ctx.doc();
  const Vec2 from = f.title(bassB, 5000);
  f.d.move(from);
  f.d.down(from);
  f.d.move({from.x + 50.0f, from.y});
  f.d.move({from.x + 90.0f, from.y});
  CHECK(f.arr->dragging());
  CHECK(f.d.press("Escape") == KeyResult::Widget);
  CHECK_FALSE(f.arr->dragging());
  f.d.up({from.x + 90.0f, from.y});
  CHECK(f.history() == h1);
  CHECK(f.ctx.doc() == snap1);
}

TEST_CASE("arrangement editing (SW.7 SW-A-12, real dispatch): Shift held during a clip move bypasses the grid; let go, "
          "it snaps again") {
  Fixture f;
  GridSpec g;
  g.mode = GridMode::Fixed;
  g.fixedExp = 2;  // 1/4: a cell = kPpq
  f.ctx.setGrid(g);
  const doc::ClipRef bassB = f.clip("Bass", 1);
  const Ticks start0 = f.get(bassB).start;
  f.arr->setTimeView(static_cast<double>(start0 - 2000), 40.0 / static_cast<double>(kPpq));  // a quarter = 40 px
  f.d.step();
  const Vec2 from = f.title(bassB, 500);
  const Vec2 to{from.x + 57.0f, from.y};  // 1.425 quarters: off the grid
  const auto raw = static_cast<Ticks>(std::llround(f.arr->tickAtX(to.x) - f.arr->tickAtX(from.x)));
  REQUIRE(raw % kPpq != 0);
  // Shift pressed after the press (the press's Shift would add to the selection): read live during the drag.
  f.d.move(from);
  f.d.down(from);
  f.d.move({from.x + 20.0f, from.y});
  f.d.move(to, mod::kShift);
  f.d.up(to, PointerButton::Left, mod::kShift);
  CHECK(f.get(bassB).start == start0 + raw);  // exactly where the pointer went
  REQUIRE(f.ctx.undo());
  // Without Shift the same drag lands on the grid.
  f.d.drag(from, to, 4);
  CHECK(f.get(bassB).start % kPpq == 0);
  CHECK(f.get(bassB).start != start0 + raw);
}

TEST_CASE("arrangement editing: Alt-drag copies, a vertical drag moves across tracks, edges resize (one undo step each)") {
  Fixture f;
  // Alt-drag copy of Bass A to bar 17 (empty), zoomed out to 40 px per bar (1-bar adaptive cells).
  f.arr->setTimeView(0.0, 40.0 / static_cast<double>(kBar));
  f.d.step();
  const doc::ClipRef bassA = f.clip("Bass", 0);
  const size_t clips0 = f.track("Bass").clips.size();
  const size_t notes0 = f.get(bassA).notes.size();
  size_t h = f.history();
  Vec2 from = f.title(bassA, kBar / 2);
  f.d.drag(from, {from.x + 16.0f * 40.0f, from.y}, 12, mod::kAlt);
  CHECK(f.history() == h + 1);
  REQUIRE(f.track("Bass").clips.size() == clips0 + 1);
  CHECK(f.get(bassA).start == 0);  // the original stays
  const doc::ClipSlot& copy = f.track("Bass").clips.back();
  CHECK(copy.clip->start == 16 * kBar);
  CHECK(copy.id != bassA.clip);
  CHECK(copy.clip->notes.size() == notes0);
  CHECK(f.selected({f.track("Bass").id, copy.id}));  // the copy is selected (Live)
  REQUIRE(f.ctx.undo());
  CHECK(f.track("Bass").clips.size() == clips0);

  // Cross-track: the Drums' Fill (bars 9–10) dragged one row down onto Bass at the same time.
  f.arr->setTimeView(0.0, arrangement_metrics::kDefaultPxPerTick);
  f.d.step();
  const doc::ClipRef fill = f.clip("Drums", 1);
  REQUIRE(f.get(fill).start == 8 * kBar);
  h = f.history();
  from = f.title(fill, kBar / 2);
  const IRect bassLane = f.arr->rowLaneRect(f.row("Bass"));
  f.d.drag(from, {from.x, static_cast<float>(bassLane.y + 7)}, 6);
  CHECK(f.history() == h + 1);
  doc::TrackId on;
  REQUIRE(f.find(fill.clip, &on) != nullptr);
  CHECK(on == f.track("Bass").id);
  CHECK(f.get(fill).start == 8 * kBar);
  CHECK(f.track("Drums").clips.size() == 2);
  REQUIRE(f.ctx.undo());
  REQUIRE(f.find(fill.clip, &on) != nullptr);
  CHECK(on == f.track("Drums").id);

  // A drag onto a group row is not a move target: the clip stays on its track.
  h = f.history();
  const IRect keysLane = f.arr->rowLaneRect(f.row("Keys"));
  const doc::ClipRef bassB = f.clip("Bass", 1);
  from = f.title(bassB, kBar);
  f.d.drag(from, {from.x, static_cast<float>(keysLane.y + 7)}, 6);
  CHECK(f.history() == h);  // no move at all (time unchanged, row rejected)

  // Resize: Bass B's end one bar earlier (1/4 adaptive grid at 96 px / bar).
  h = f.history();
  Vec2 edge{f.arr->xOfTick(static_cast<double>(8 * kBar)) - 2.0f, f.title(bassB, 0).y};
  f.d.drag(edge, {edge.x - 96.0f, edge.y}, 8);
  CHECK(f.history() == h + 1);
  CHECK(f.get(bassB).start == 4 * kBar);
  CHECK(f.get(bassB).length == 3 * kBar);
  // Its start one bar later: notes keep their time (the start marker moves with the edge).
  const Ticks cs0 = f.get(bassB).contentStart;
  edge = {f.arr->xOfTick(static_cast<double>(4 * kBar)) + 2.0f, edge.y};
  f.d.drag(edge, {edge.x + 96.0f, edge.y}, 8);
  CHECK(f.history() == h + 2);
  CHECK(f.get(bassB).start == 5 * kBar);
  CHECK(f.get(bassB).length == 2 * kBar);
  CHECK(f.get(bassB).contentStart == cs0 + kBar);
}

TEST_CASE("arrangement editing: split, duplicate, consolidate, Ctrl+Shift+D (one undo step each)") {
  Fixture f;
  const doc::ClipRef bassA = f.clip("Bass", 0), bassB = f.clip("Bass", 1);
  // Split at the insert marker (a click in the body at bar 3).
  size_t h = f.history();
  f.d.click(f.body(bassA, 2 * kBar + 300));
  CHECK(f.arr->selection().insert == std::optional<Ticks>{2 * kBar});  // BR17.C: the marker inside the clicked clip
  CHECK(f.d.press("Ctrl+E") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK(f.starts("Bass") == std::vector<Ticks>{0, 2 * kBar, 4 * kBar, 8 * kBar, 12 * kBar});
  CHECK(f.get(bassA).length == 2 * kBar);
  REQUIRE(f.ctx.undo());
  CHECK(f.starts("Bass") == std::vector<Ticks>{0, 4 * kBar, 8 * kBar, 12 * kBar});

  // Split at a time selection's edges (a body drag over bars 2–3 of Bass A).
  h = f.history();
  f.d.drag(f.body(bassA, kBar + 200), f.body(bassA, 3 * kBar + 200), 6);
  REQUIRE(f.arr->selection().range);
  CHECK(*f.arr->selection().time == TickRange{kBar, 3 * kBar});
  f.d.press("Ctrl+E");
  CHECK(f.history() == h + 1);
  CHECK(f.starts("Bass") == std::vector<Ticks>{0, kBar, 3 * kBar, 4 * kBar, 8 * kBar, 12 * kBar});
  REQUIRE(f.ctx.undo());

  // Duplicate: Bass B copied right after itself (over the deactivated clip there).
  h = f.history();
  f.d.click(f.title(bassB, kBar));
  CHECK(f.d.press("Ctrl+D") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK(f.starts("Bass") == std::vector<Ticks>{0, 4 * kBar, 8 * kBar, 12 * kBar});
  const doc::ClipSlot& dup = f.track("Bass").clips[2];
  CHECK(dup.id != bassB.clip);
  CHECK(dup.clip->name == "Bass B");
  CHECK(dup.clip->active);
  CHECK(f.selected({bassB.track, dup.id}));
  REQUIRE(f.ctx.undo());

  // Consolidate Bass A + Bass B into one clip over bars 1–9.
  h = f.history();
  f.d.click(f.title(bassA, kBar));
  f.d.click(f.title(bassB, kBar), mod::kShift);
  CHECK(f.d.press("Ctrl+J") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK(f.starts("Bass") == std::vector<Ticks>{0, 8 * kBar, 12 * kBar});
  CHECK(f.track("Bass").clips[0].clip->length == 8 * kBar);
  CHECK(f.track("Bass").clips[0].clip->notes.size() == 64);
  REQUIRE(f.ctx.undo());

  // Ctrl+Shift+D: a time selection over bars 2–3 duplicated after itself on every track; the copy is selected.
  h = f.history();
  f.d.drag(f.body(bassA, kBar + 200), f.body(bassA, 3 * kBar + 200), 6);
  CHECK(f.d.press("Ctrl+Shift+D") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK(f.get(bassB).start == 6 * kBar);                           // later material moves by the range
  CHECK(f.track("Piano").clips.back().clip->start == 6 * kBar);    // on every track (Just Chords was at bar 5)
  CHECK(*f.arr->selection().time == TickRange{3 * kBar, 5 * kBar});
  CHECK(f.arr->selection().range);
  REQUIRE(f.ctx.undo());
  CHECK(f.get(bassB).start == 4 * kBar);
}

TEST_CASE("arrangement editing: delete, delete / insert time, Ctrl+L, Ctrl+Shift+M, 0, clipboard (one undo step each)") {
  Fixture f;
  const doc::ClipRef bassA = f.clip("Bass", 0), bassB = f.clip("Bass", 1);
  // Delete a clip.
  size_t h = f.history();
  f.d.click(f.title(bassB, kBar));
  CHECK(f.d.press("Delete") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK(f.find(bassB.clip) == nullptr);
  CHECK(f.arr->selection().clips.empty());
  REQUIRE(f.ctx.undo());
  // Delete inside a time selection: the clip is cut around it.
  h = f.history();
  f.d.drag(f.body(bassA, kBar + 200), f.body(bassA, 3 * kBar + 200), 6);
  f.d.press("Delete");
  CHECK(f.history() == h + 1);
  CHECK(f.starts("Bass") == std::vector<Ticks>{0, 3 * kBar, 4 * kBar, 8 * kBar, 12 * kBar});
  CHECK(f.get(bassA).length == kBar);
  REQUIRE(f.ctx.undo());

  // Delete time (Ctrl+Shift+X) and insert time (Ctrl+I) over bars 2–3.
  f.d.drag(f.body(bassA, kBar + 200), f.body(bassA, 3 * kBar + 200), 6);
  h = f.history();
  CHECK(f.d.press("Ctrl+Shift+Delete") != KeyResult::Action);  // BR25.B: its key until then
  CHECK(f.history() == h);
  CHECK(f.d.press("Ctrl+Shift+X") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK(f.get(bassB).start == 2 * kBar);
  CHECK(*f.arr->selection().time == TickRange{kBar, kBar});
  REQUIRE(f.ctx.undo());
  f.d.drag(f.body(bassA, kBar + 200), f.body(bassA, 3 * kBar + 200), 6);
  h = f.history();
  CHECK(f.d.press("Ctrl+I") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK(f.get(bassB).start == 6 * kBar);
  REQUIRE(f.ctx.undo());

  // Ctrl+L: the arrangement loop = the time selection.
  f.d.drag(f.body(bassA, kBar + 200), f.body(bassA, 3 * kBar + 200), 6);
  h = f.history();
  CHECK(f.d.press("Ctrl+L") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK(f.ctx.doc()->loop.start == kBar);
  CHECK(f.ctx.doc()->loop.end == 3 * kBar);
  CHECK(f.ctx.doc()->loop.enabled);

  // Ctrl+Shift+M: at the insert marker one bar, over a time selection exactly it.
  const size_t strings0 = f.track("Strings").clips.size();
  f.d.click(f.lane("Strings", kBar));
  h = f.history();
  CHECK(f.d.press("Ctrl+Shift+M") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  REQUIRE(f.track("Strings").clips.size() == strings0 + 1);
  CHECK(f.track("Strings").clips[0].clip->start == kBar);
  CHECK(f.track("Strings").clips[0].clip->length == kBar);
  CHECK(f.track("Strings").clips[0].clip->notes.size() == 0);
  REQUIRE(f.ctx.undo());
  f.d.drag(f.lane("Strings", 200), f.lane("Strings", 3 * kBar + 200), 6);
  f.d.press("Ctrl+Shift+M");
  REQUIRE(f.track("Strings").clips.size() == strings0 + 1);
  CHECK(f.track("Strings").clips[0].clip->length == 3 * kBar);
  REQUIRE(f.ctx.undo());

  // 0 (Q15): deactivates the selected clip, again reactivates it; with a track selected, its activator, which is the
  // track's mute since T3.10 (Q15's answer: the activator mutes, a Param; it was SetTrackActive, a recompile).
  f.d.click(f.title(bassA, kBar));
  h = f.history();
  CHECK(f.d.press("0") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK_FALSE(f.get(bassA).active);
  f.d.press("0");
  CHECK(f.history() == h + 2);
  CHECK(f.get(bassA).active);
  const IRect hdr = f.d.rect(std::string(kArr) + "/tracks/track[1]");  // Bass
  f.d.click({static_cast<float>(hdr.x + 40), static_cast<float>(hdr.y + 5)});
  f.d.press("0");
  CHECK(f.history() == h + 3);
  CHECK(f.track("Bass").mixer.mute);
  CHECK(f.track("Bass").active);
  CHECK(f.ctx.store().history().entries()[f.history() - 1].changes.paramOnly());
  REQUIRE(f.ctx.undo());
  CHECK_FALSE(f.track("Bass").mixer.mute);

  // Clipboard: copy Bass A, paste on Strings at bar 1 (twice: the second goes after the first), cut.
  f.d.click(f.title(bassA, kBar));
  h = f.history();
  CHECK(f.d.press("Ctrl+C") == KeyResult::Action);
  CHECK(f.history() == h);
  f.d.click(f.lane("Strings", 0));
  CHECK(f.d.press("Ctrl+V") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  REQUIRE(f.track("Strings").clips.size() == strings0 + 1);
  const doc::NoteClip& pasted = *f.track("Strings").clips[0].clip;
  CHECK(pasted.start == 0);
  CHECK(pasted.length == 4 * kBar);
  CHECK(pasted.notes.size() == f.get(bassA).notes.size());
  CHECK(pasted.id != bassA.clip);
  CHECK(pasted.notes.begin()->id != f.get(bassA).notes.begin()->id);  // fresh note ids
  f.d.press("Ctrl+V");
  CHECK(f.history() == h + 2);
  CHECK(f.starts("Strings") == std::vector<Ticks>{0, 4 * kBar, 8 * kBar});  // the second overwrote Pad 31's start
  h = f.history();
  f.d.click(f.title(bassB, kBar));
  CHECK(f.d.press("Ctrl+X") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK(f.find(bassB.clip) == nullptr);
  f.arr->setTimeView(static_cast<double>(10 * kBar), f.arr->pxPerTick());
  f.d.step();
  f.d.click(f.lane("Bass", 16 * kBar));
  f.d.press("Ctrl+V");
  CHECK(f.history() == h + 2);
  CHECK(f.starts("Bass").back() == 16 * kBar);
}

TEST_CASE("arrangement editing (AU.3, real dispatch): cut, copy, paste, duplicate and delete take the clips of a folded group along") {
  Fixture f;
  // FX is folded; beside its Riser a second track with a clip of its own.
  doc::DocumentStore& st = f.ctx.store();
  const auto run = [&](const doc::ops::EditResult& e) {
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
    return *e;
  };
  const doc::TrackId boom = run(doc::ops::createTrack(*f.ctx.doc(), st.ids(), doc::TrackKind::Midi, f.track("Riser").id, "Boom")).tracks.at(0);
  REQUIRE(f.track("FX").children.size() == 2);
  run(doc::ops::insertEmptyClip(*f.ctx.doc(), st.ids(), boom, 7 * kBar, 9 * kBar, "Boom"));
  f.arr->setTimeView(0.0, 40.0 / static_cast<double>(kBar));
  f.d.step();
  const auto clips = [&] {  // "Track start+length …", in bars
    std::string s;
    doc::forEachTrack(*f.ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      for (const doc::ClipSlot& c : t.clips)
        s += t.name + " " + std::to_string(c.start() / kBar) + "+" + std::to_string(c.length() / kBar) + ", ";
    });
    return s;
  };
  // One undo step from `was` to `now`, there and back.
  const auto oneStep = [&](size_t h, const std::string& was, const std::string& now) {
    CHECK(f.history() == h + 1);
    CHECK(clips() == now);
    REQUIRE(f.ctx.undo());
    CHECK(clips() == was);
    REQUIRE(f.ctx.redo());
    CHECK(clips() == now);
  };
  const std::string all = clips();
  REQUIRE(all.find("Riser 6+2, Riser 14+2, Boom 7+2, ") != std::string::npos);

  // Everything: cut and pasted, it is where it was, in the folded group too.
  f.d.click(f.lane("Drums", 0));
  f.d.press("Ctrl+A");
  size_t h = f.history();
  CHECK(f.d.press("Ctrl+X") == KeyResult::Action);
  oneStep(h, all, "");
  h = f.history();
  CHECK(f.d.press("Ctrl+V") == KeyResult::Action);
  oneStep(h, "", all);

  // A time range over the folded group alone.
  const auto range = [&] {
    f.d.drag(f.lane("FX", 6 * kBar), f.lane("FX", 10 * kBar), 6);
    REQUIRE(f.arr->selection().range);
    REQUIRE(*f.arr->selection().time == TickRange{6 * kBar, 10 * kBar});
    REQUIRE(f.arr->selection().tracks == std::vector<doc::TrackId>{f.track("FX").id});
  };
  const std::string rest = all.substr(0, all.find("Riser"));
  range();
  h = f.history();
  CHECK(f.d.press("Delete") == KeyResult::Action);
  oneStep(h, all, rest + "Riser 14+2, ");
  REQUIRE(f.ctx.undo());
  range();
  h = f.history();
  CHECK(f.d.press("Ctrl+X") == KeyResult::Action);
  oneStep(h, all, rest + "Riser 14+2, ");
  h = f.history();
  CHECK(f.d.press("Ctrl+V") == KeyResult::Action);
  oneStep(h, rest + "Riser 14+2, ", all);
  range();
  h = f.history();
  CHECK(f.d.press("Ctrl+D") == KeyResult::Action);
  oneStep(h, all, rest + "Riser 6+2, Riser 10+2, Riser 14+2, Boom 7+2, Boom 11+2, ");
  REQUIRE(f.ctx.undo());
  // Copied, and pasted at another time by a click on the folded group; the status line says that they are out of sight.
  range();
  h = f.history();
  CHECK(f.d.press("Ctrl+C") == KeyResult::Action);
  CHECK(f.history() == h);
  f.d.click(f.lane("FX", 18 * kBar));
  const Ticks at = f.arr->selection().time->start;
  CHECK(f.d.press("Ctrl+V") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK(f.starts("Riser") == std::vector<Ticks>{6 * kBar, 14 * kBar, at});
  CHECK(f.starts("Boom") == std::vector<Ticks>{7 * kBar, at + kBar});
  CHECK(f.ctx.status() == "Paste: 2 clips in a folded group");
  // Over clips that lie there: it says how many.
  h = f.history();
  f.d.click(f.lane("FX", 14 * kBar));
  CHECK(f.d.press("Ctrl+V") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK(f.ctx.status() == "Paste: 2 clips in a folded group, over 1 clip that lay there");
  REQUIRE(f.ctx.undo());
  CHECK(f.starts("Riser") == std::vector<Ticks>{6 * kBar, 14 * kBar, at});
}

TEST_CASE("arrangement editing (AU.3, real dispatch): pasted again and again, clips copied from below an empty track stay on their track") {
  Fixture f;
  doc::DocumentStore& st = f.ctx.store();
  std::vector<doc::ClipRef> drums;
  for (size_t i = 0; i < f.track("Drums").clips.size(); ++i) drums.push_back(f.clip("Drums", i));
  if (!drums.empty()) {
    const auto e = doc::ops::deleteClips(*st.current(), drums);
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
  }
  f.arr->setTimeView(0.0, 30.0 / static_cast<double>(kBar));
  f.d.step();
  f.d.drag(f.lane("Drums", 4 * kBar), f.lane("Bass", 8 * kBar), 6);
  REQUIRE(f.arr->selection().range);
  REQUIRE(f.arr->selection().tracks == std::vector<doc::TrackId>{f.track("Drums").id, f.track("Bass").id});
  CHECK(f.d.press("Ctrl+C") == KeyResult::Action);
  const size_t bass = f.track("Bass").clips.size(), piano = f.track("Piano").clips.size();
  f.d.click(f.lane("Drums", 24 * kBar));
  const size_t h = f.history();
  for (size_t n = 1; n <= 3; ++n) {
    INFO(n);
    CHECK(f.d.press("Ctrl+V") == KeyResult::Action);
    CHECK(f.history() == h + n);
    CHECK(f.track("Drums").clips.empty());
    CHECK(f.track("Bass").clips.size() == bass + n);
    CHECK(f.track("Piano").clips.size() == piano);
  }
  for (int n = 0; n < 3; ++n) REQUIRE(f.ctx.undo());
  CHECK(f.track("Bass").clips.size() == bass);
  for (int n = 0; n < 3; ++n) REQUIRE(f.ctx.redo());
  CHECK(f.track("Bass").clips.size() == bass + 3);
}

TEST_CASE("arrangement editing (AU.7, real dispatch): a right click chooses where its menu's Paste, Insert MIDI Clip and Split go; "
          "inside the selection it leaves it alone") {
  Fixture f;
  f.arr->setTimeView(0.0, 60.0 / static_cast<double>(kBar));
  f.d.step();
  const auto right = [&](Vec2 p, std::string_view pick) {  // right click, then the item (empty: Escape)
    f.d.click(p, mod::kNone, PointerButton::Right);
    OverlayLayer* layer = OverlayLayer::of(*f.arr);
    REQUIRE(layer != nullptr);
    auto* menu = dynamic_cast<Menu*>(layer->top());
    REQUIRE(menu != nullptr);
    int32_t at = -1;
    for (size_t i = 0; i < menu->items().size(); ++i)
      if (menu->items()[i].label == pick) at = static_cast<int32_t>(i);
    if (pick.empty()) {
      f.d.press("Escape");
    } else {
      REQUIRE(at >= 0);
      menu->choose(at);
    }
    f.d.step();
  };
  const auto oneStep = [&](size_t h, const auto& now) {
    CHECK(f.history() == h + 1);
    now(true);
    REQUIRE(f.ctx.undo());
    now(false);
    REQUIRE(f.ctx.redo());
    now(true);
    REQUIRE(f.ctx.undo());
  };
  // Copied from the Bass; the marker at the start of the Strings, whose first clip is at bar 5.
  const doc::ClipRef bassA = f.clip("Bass", 0), bassB = f.clip("Bass", 1);
  f.d.click(f.title(bassA, kBar));
  f.d.press("Ctrl+C");
  f.d.click(f.lane("Drums", 0));
  f.ctx.placeStart(kBar);
  const std::vector<Ticks> strings = f.starts("Strings");
  REQUIRE(strings == std::vector<Ticks>{4 * kBar});
  size_t h = f.history();
  right(f.lane("Strings", 13 * kBar), "Paste");
  oneStep(h, [&](bool done) { CHECK(f.starts("Strings") == (done ? std::vector<Ticks>{4 * kBar, 13 * kBar} : strings)); });
  CHECK(f.ctx.startMarker() == kBar);  // Play starts where it did
  f.d.click(f.lane("Drums", 0));
  f.ctx.placeStart(kBar);
  h = f.history();
  right(f.lane("Strings", kBar), "Insert MIDI Clip");
  oneStep(h, [&](bool done) { CHECK(f.starts("Strings") == (done ? std::vector<Ticks>{kBar, 4 * kBar} : strings)); });

  // A clip that is not selected: selected, with the cut at the pointer (its title or its body).
  const std::vector<Ticks> bass = f.starts("Bass");
  for (const bool title : {true, false}) {
    INFO(title);
    f.d.click(f.lane("Drums", 0));
    f.ctx.placeStart(kBar);
    h = f.history();
    right(title ? f.title(bassB, 2 * kBar) : f.body(bassB, 2 * kBar), "Split");
    oneStep(h, [&](bool done) { CHECK(f.starts("Bass").size() == bass.size() + (done ? 1u : 0u)); });
    CHECK(f.ctx.startMarker() == kBar);
  }

  // Inside a selected range, and on one of several selected clips: as it was.
  f.d.drag(f.lane("Strings", kBar), f.lane("Strings", 3 * kBar), 6);
  const ArrangementView::Selection range = f.arr->selection();
  REQUIRE(range.range);
  right(f.lane("Strings", 2 * kBar), "");
  CHECK(f.arr->selection().range);
  CHECK(f.arr->selection().time == range.time);
  right(f.lane("Strings", 14 * kBar), "");  // outside it
  CHECK_FALSE(f.arr->selection().range);
  CHECK(*f.arr->selection().time == TickRange{14 * kBar, 14 * kBar});
  // On a clip that reaches out of the range: beside the range the pointer chooses, in it the range stays.
  const auto part = [&] {
    f.d.drag(f.body(bassB, kBar), f.body(bassB, 2 * kBar), 6);
    REQUIRE(f.arr->selection().range);
    REQUIRE(*f.arr->selection().time == TickRange{5 * kBar, 6 * kBar});
    REQUIRE(f.selected(bassB));
  };
  part();
  right(f.body(bassB, kBar + kBar / 2), "");
  CHECK(f.arr->selection().range);
  CHECK(*f.arr->selection().time == TickRange{5 * kBar, 6 * kBar});
  h = f.history();
  right(f.body(bassB, 3 * kBar), "Split");
  oneStep(h, [&](bool done) {
    const std::vector<Ticks> now = f.starts("Bass");
    CHECK(now.size() == bass.size() + (done ? 1u : 0u));
    CHECK((std::find(now.begin(), now.end(), 7 * kBar) != now.end()) == done);
  });
  f.d.click(f.title(bassA, kBar));
  f.d.click(f.title(bassB, kBar), mod::kCtrl);
  REQUIRE(f.arr->selection().clips.size() == 2);
  right(f.title(bassA, kBar), "");
  CHECK(f.arr->selection().clips.size() == 2);
}

TEST_CASE("arrangement editing (AU.15, real dispatch): Split and Copy with nothing to act on say so, and change nothing") {
  Fixture f;
  const doc::Snapshot before = f.ctx.doc();
  const auto says = [&](std::string_view key, std::string_view text) {
    INFO(std::string(key));
    f.ctx.setStatus("");
    CHECK(f.d.press(key) == KeyResult::Action);
    CHECK(f.ctx.status() == text);
    CHECK(f.ctx.doc() == before);
  };
  // A whole clip picked by its title; the marker where the track has no clip.
  f.d.click(f.title(f.clip("Bass", 0), kBar));
  says("Ctrl+E", "Split: click in a clip or select a time range");
  f.d.click(f.lane("Strings", kBar));
  says("Ctrl+E", "Split: click in a clip or select a time range");
  // A time range without a clip in it: the clipboard keeps what it held, and a cut cuts nothing.
  f.d.drag(f.lane("Strings", kBar), f.lane("Strings", 3 * kBar), 6);
  REQUIRE(f.arr->selection().range);
  says("Ctrl+C", "No clips in the selection: nothing was copied");
  says("Ctrl+X", "No clips in the selection: nothing was copied");
}

TEST_CASE("arrangement editing: the right-click grid menu (every item) and Ctrl+1–5 edit the grid, not the document") {
  Fixture f;
  const size_t h0 = f.history();
  const Vec2 p = f.lane("Strings", kBar);
  // Opens the menu, highlights `top` (a submenu when `sub` is non-empty) and chooses the item labelled `label`.
  auto choose = [&](std::string_view top, std::string_view sub = {}) {
    f.d.click(p, mod::kNone, PointerButton::Right);
    OverlayLayer* layer = OverlayLayer::of(*f.arr);
    REQUIRE(layer != nullptr);
    auto* menu = dynamic_cast<Menu*>(layer->top());
    REQUIRE(menu != nullptr);
    auto index = [](const Menu& m, std::string_view label) {
      for (size_t i = 0; i < m.items().size(); ++i)
        if (m.items()[i].label == label) return static_cast<int32_t>(i);
      FAIL("no menu item " << label);
      return -1;
    };
    const int32_t i = index(*menu, top);
    if (sub.empty()) {
      menu->choose(i);
    } else {
      menu->setHighlighted(i);
      Menu* s = menu->openSubmenu();
      REQUIRE(s != nullptr);
      s->choose(index(*s, sub));
    }
    f.d.step();
    CHECK(layer->openCount() == 0);
  };
  for (int l = kGridLevelMin; l <= kGridLevelMax; ++l) {
    choose("Adaptive Grid", adaptiveLevelName(l));
    CHECK(f.ctx.grid().mode == GridMode::Adaptive);
    CHECK(f.ctx.grid().level == l);
    CHECK_FALSE(f.ctx.grid().off);
  }
  for (int x = kGridFixedExpMin; x <= kGridFixedExpMax; ++x) {
    choose("Fixed Grid", fixedValueName(x));
    CHECK(f.ctx.grid().mode == GridMode::Fixed);
    CHECK(f.ctx.grid().fixedExp == x);
  }
  for (const auto& [n, label] : {std::pair{3, "Triplet"}, std::pair{5, "5-Tuplet"}, std::pair{7, "7-Tuplet"},
                                 std::pair{11, "11-Tuplet"}, std::pair{1, "Straight"}}) {
    choose(label);
    CHECK(f.ctx.grid().tuplet == n);
  }
  const bool snap0 = f.ctx.grid().snap;
  choose("Snap to Grid");
  CHECK(f.ctx.grid().snap == !snap0);
  choose("Snap to Grid");
  CHECK(f.ctx.grid().snap == snap0);
  choose("Off");
  CHECK(f.ctx.grid().off);
  // The menu shows the state: Off checked now.
  f.d.click(p, mod::kNone, PointerButton::Right);
  auto* menu = dynamic_cast<Menu*>(OverlayLayer::of(*f.arr)->top());
  REQUIRE(menu != nullptr);
  bool offChecked = false;
  for (const MenuItem& it : menu->items())
    if (it.label == "Off") offChecked = it.checked;
  CHECK(offChecked);
  OverlayLayer::of(*f.arr)->closeAll();
  f.d.step();
  choose("Off");
  CHECK_FALSE(f.ctx.grid().off);
  // The menu's edit items run the arrangement's actions (Delete on a selected clip).
  const doc::ClipRef bassA = f.clip("Bass", 0);
  f.d.click(f.title(bassA, kBar));
  f.d.click(f.title(bassA, kBar), mod::kNone, PointerButton::Right);
  auto* m2 = dynamic_cast<Menu*>(OverlayLayer::of(*f.arr)->top());
  REQUIRE(m2 != nullptr);
  CHECK(f.history() == h0);  // the grid is view state
  for (size_t i = 0; i < m2->items().size(); ++i)
    if (m2->items()[i].label == "Delete") m2->choose(static_cast<int32_t>(i));
  f.d.step();
  CHECK(f.history() == h0 + 1);
  CHECK(f.find(bassA.clip) == nullptr);
  REQUIRE(f.ctx.undo());

  // Ctrl+1–5 with the arrangement focused.
  f.d.tree().setFocus(f.arr);
  GridSpec g = f.ctx.grid();
  f.d.press("Ctrl+1");
  CHECK(f.ctx.grid() == g.narrowed());
  g = f.ctx.grid();
  f.d.press("Ctrl+2");
  CHECK(f.ctx.grid() == g.widened());
  g = f.ctx.grid();
  f.d.press("Ctrl+3");
  CHECK(f.ctx.grid() == g.tripletToggled());
  g = f.ctx.grid();
  f.d.press("Ctrl+4");
  CHECK(f.ctx.grid() == g.snapToggled());
  g = f.ctx.grid();
  f.d.press("Ctrl+5");
  CHECK(f.ctx.grid() == g.modeToggled());
  CHECK(f.history() == h0);
}

TEST_CASE("arrangement editing: double-click opens the clip in the detail view and focuses the clip view") {
  Fixture f;
  f.ctx.setDetailVisible(false);
  f.ctx.setDetailMode(DetailMode::Device);
  const doc::ClipRef bassB = f.clip("Bass", 1);
  f.d.doubleClick(f.title(bassB, kBar));
  CHECK(f.ctx.detailVisible());
  CHECK(f.ctx.detailMode() == DetailMode::Clip);
  CHECK(f.ctx.detailClip().clip == bassB.clip);
  Widget* notes = f.d.find("main/body/bottom/detail/clip/clip-view/notes");
  REQUIRE(notes != nullptr);
  CHECK(f.d.tree().focus() == notes);
}

TEST_CASE("arrangement editing: at 150 % UI scale a title drag moves by grid cells and an edge drag resizes") {
  FakeTransport port;
  ViewContext ctx(port);
  REQUIRE(ctx.openProject(views::test::fixtureDir("arrangement")).ok());
  TestDriver d(1280, 800, 1.5f);
  auto shell = Shell::create(d.tree(), ctx);
  REQUIRE(shell.ok());
  d.tree().layoutNow();
  auto* arr = dynamic_cast<ArrangementView*>(d.find(kArr));
  REQUIRE(arr != nullptr);
  const doc::Track& bassT = *ctx.doc()->tracks[1];
  REQUIRE(bassT.name == "Bass");
  const doc::ClipRef bassB{bassT.id, bassT.clips[1].id};
  const IRect box = arr->clipRect(bassB);
  REQUIRE_FALSE(box.empty());
  const float beatPx = static_cast<float>(kPpq * arr->devicePxPerTick());  // the adaptive 1/4 grid at this zoom
  const Vec2 grab{static_cast<float>(box.x) + 40.0f, static_cast<float>(box.y) + 9.0f};  // title strip (21 device px)
  d.drag(grab, {grab.x + 2.0f * beatPx + 3.0f, grab.y}, 6);
  auto start = [&] {
    const doc::Track& t = *ctx.doc()->tracks[1];
    return t.clips[static_cast<size_t>(doc::findClipIndex(t, bassB.clip))].clip->start;
  };
  CHECK(start() == 4 * kBar + 2 * kPpq);
  // Bass A's end (bar 5, visible: Bass B's end is past the view at this scale) one beat earlier.
  const doc::ClipRef bassA{bassT.id, bassT.clips[0].id};
  const IRect a = arr->clipRect(bassA);
  REQUIRE(a.right() < arr->lanesViewport().right());
  const Vec2 edge{static_cast<float>(a.right()) - 2.0f, grab.y};  // inside the 6-device-px end zone
  d.drag(edge, {edge.x - beatPx, edge.y}, 6);
  const doc::Track& t = *ctx.doc()->tracks[1];
  CHECK(t.clips[static_cast<size_t>(doc::findClipIndex(t, bassA.clip))].clip->length == 4 * kBar - kPpq);
  CHECK(ctx.store().history().cursor() == 2);
  d.tree().setRoot(std::make_unique<Widget>());
}

TEST_CASE("arrangement editing: a drag frame damages only the dragged clip's old and new rects") {
  Fixture f;
  f.d.step();
  const doc::ClipRef bassB = f.clip("Bass", 1);
  f.d.click(f.title(bassB, kBar));
  f.d.step();
  const Vec2 from = f.title(bassB, kBar);
  f.d.move(from);
  f.d.down(from);
  f.d.move({from.x + 30.0f, from.y});  // first frame: the original's columns and the time overlay go
  f.d.step();
  const IRect lv = f.arr->lanesViewport();
  const IRect lane = f.arr->rowLaneRect(f.row("Bass"));
  const int64_t clipArea = int64_t{4} * 96 * lane.h;  // a 4-bar clip at 96 px per bar
  for (int i = 2; i <= 10; ++i) {
    f.d.move({from.x + 30.0f + 24.0f * static_cast<float>(i), from.y});
    const Damage& dm = f.d.tree().damage();
    REQUIRE_FALSE(dm.full());
    int64_t area = 0;
    for (const ClipRect& r : dm.rects()) {
      CHECK(r.x0 >= lv.x);
      CHECK(r.x1 <= lv.right());
      CHECK(r.y0 >= lane.y);
      CHECK(r.y1 <= lane.bottom());
      area += static_cast<int64_t>(r.x1 - r.x0) * (r.y1 - r.y0);
    }
    CHECK(area > 0);
    CHECK(area <= 2 * clipArea + 8 * lane.h);  // old + new rect (they overlap: usually less)
    f.d.step();
  }
  f.d.up({from.x + 270.0f, from.y});
}

TEST_CASE("render: arrangement drags repaint only damage, and equal a full repaint at every step") {
  GpuOptions go;
  go.validation = true;
  auto gpu = GpuContext::create(go);
  REQUIRE_MESSAGE(gpu.ok(), (gpu.ok() ? "" : gpu.error().message));
  auto renderer = Renderer::create(**gpu, OffscreenTarget::kFormat, 3);
  REQUIRE(renderer.ok());
  auto tex = createSceneTextures(**renderer);
  REQUIRE(tex.ok());
  const PaintResources res = paintResources(*tex);
  constexpr uint32_t W = 1280, H = 800;

  FakeTransport port;
  ViewContext ctx(port);
  REQUIRE(ctx.openProject(views::test::fixtureDir("arrangement")).ok());
  UiTree tree;
  tree.setViewport(W, H);
  tree.setResources(&res);
  auto shell = Shell::create(tree, ctx);
  REQUIRE(shell.ok());
  tree.layoutNow();
  auto* arr = dynamic_cast<ArrangementView*>(tree.find(kArr));
  REQUIRE(arr != nullptr);

  auto partial = OffscreenTarget::create(**gpu, W, H, 1);
  auto full = OffscreenTarget::create(**gpu, W, H, 1);
  REQUIRE((partial.ok() && full.ok()));
  DrawList dl;
  const DrawLayer layer{&dl, kTransientLayer, 0};
  FrameDesc ff;
  ff.layers = {&layer, 1};
  ff.clear = kSceneClearColor;
  double now = 0.0;
  // Settle (note previews are built over the first frames), then one full paint into the partial target.
  for (int i = 0; i < 64 && (tree.needsFrame() || i == 0); ++i) {
    tree.update(now += 1.0 / 144.0);
    tex->text->beginFrame();
    dl.reset(W, H);
    tree.paint(dl, res, now);
  }
  REQUIRE((*partial)->draw(**renderer, ff).ok());

  uint64_t partialFrames = 0;
  auto frame = [&] {
    now += 1.0 / 144.0;
    tree.update(now);
    const Damage& d = tree.damage();
    if (!d.needsFrame()) return;
    tex->text->beginFrame();
    dl.reset(W, H);
    if (d.full()) {
      tree.paint(dl, res, now);
      REQUIRE((*partial)->draw(**renderer, ff).ok());
      return;
    }
    ClipRect rects[Damage::kMaxRects];
    const uint32_t n = views::test::paintDamage(tree, dl, res, now, rects);
    FrameDesc pf = ff;
    pf.full = false;
    pf.damage = {rects, n};
    REQUIRE((*partial)->draw(**renderer, pf).ok());
    ++partialFrames;
  };
  auto compare = [&](const std::string& what) {
    tex->text->beginFrame();
    dl.reset(W, H);
    tree.paint(dl, res, now);
    REQUIRE((*full)->draw(**renderer, ff).ok());
    auto a = (*partial)->read();
    auto b = (*full)->read();
    REQUIRE((a.ok() && b.ok()));
    const ImageDiff diff = compareImages(*a, *b, 0);
    if (diff.pixelsOverTolerance != 0) {
      (void)writePng(what + ".partial.png", *a);
      (void)writePng(what + ".full.png", *b);
    }
    CHECK_MESSAGE(diff.pixelsOverTolerance == 0, what << ": " << diff.pixelsOverTolerance << " px differ");
  };
  auto pointer = [&](PointerType t, Vec2 p, Mods m = mod::kNone) {
    PointerEvent e;
    e.type = t;
    e.pos = p;
    e.mods = m;
    e.button = (t == PointerType::Down || t == PointerType::Up) ? PointerButton::Left : PointerButton::None;
    e.clickCount = 1;
    tree.dispatchPointer(e);
    frame();
  };
  auto rowNamed = [&](std::string_view n) {
    const auto rows = arr->rows();
    for (size_t i = 0; i < rows.size(); ++i)
      if (rows[i].track->name == n) return static_cast<int32_t>(i);
    return -1;
  };
  const IRect bass = arr->rowLaneRect(rowNamed("Bass"));
  const IRect piano = arr->rowLaneRect(rowNamed("Piano"));
  const IRect strings = arr->rowLaneRect(rowNamed("Strings"));
  auto x = [&](double bars) { return arr->xOfTick(bars * static_cast<double>(kBar)) + 0.5f; };
  struct Gesture {
    const char* what;
    Vec2 from;
    Vec2 step;  // per move
    Mods mods;
  };
  // Range (rubber band) over Piano … Strings; move Bass B; Alt-copy it a row up; resize its end; cross-track move.
  const Gesture gestures[] = {
      {"range", {x(4.1), static_cast<float>(piano.bottom() - 8)}, {14.0f, 6.0f}, mod::kNone},
      {"move", {x(5.0), static_cast<float>(bass.y + 7)}, {9.0f, 0.0f}, mod::kNone},
      {"copy", {x(5.5), static_cast<float>(bass.y + 7)}, {-7.0f, -4.0f}, mod::kAlt},
      {"resize", {x(8.0) - 3.0f, static_cast<float>(bass.y + 7)}, {-8.0f, 0.0f}, mod::kNone},
      {"cross-track", {x(4.5), static_cast<float>(piano.y + 7)}, {5.0f, 7.0f}, mod::kNone},
  };
  (void)strings;
  for (const Gesture& g : gestures) {
    pointer(PointerType::Move, g.from, g.mods);
    pointer(PointerType::Down, g.from, g.mods);
    for (int i = 1; i <= 12; ++i)
      pointer(PointerType::Move, {g.from.x + g.step.x * static_cast<float>(i), g.from.y + g.step.y * static_cast<float>(i)}, g.mods);
    compare(std::string(g.what) + "-mid");
    pointer(PointerType::Up, {g.from.x + g.step.x * 12.0f, g.from.y + g.step.y * 12.0f}, g.mods);
    compare(std::string(g.what) + "-done");
  }
  // A selection change by clicks (selected rows' tint, the outline, the marker).
  pointer(PointerType::Down, {x(1.3), static_cast<float>(strings.bottom() - 8)});
  pointer(PointerType::Up, {x(1.3), static_cast<float>(strings.bottom() - 8)});
  compare("marker");
  CHECK(partialFrames > 30);
  CHECK((*gpu)->validationErrorCount() == 0);
  tree.setRoot(std::make_unique<Widget>());
}

TEST_CASE("render: arrangement-selection over tests/views/fixtures/arrangement matches the golden image") {
  constexpr const char* scene = "arrangement-selection";
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize(scene, w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene(scene, views::test::fixtureDir("arrangement"), w, h, {}, o);
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const std::string path = std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + scene + ".png";
  auto ref = readPng(path);
  if (!ref) (void)writePng(std::string(scene) + ".actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden(scene, *img, *ref, true, &d));
  MESSAGE(std::string(scene) << ": " << pq::ui::test::describe(d));
}

TEST_CASE("arrangement editing: the arrangement-selection scene is a range selection and an Alt-drag in progress") {
  FakeTransport port;
  ViewContext ctx(port);
  REQUIRE(ctx.openProject(views::test::fixtureDir("arrangement")).ok());
  TestDriver d(1280, 800);
  auto shell = buildViewScene("arrangement-selection", d.tree(), ctx);
  REQUIRE_MESSAGE(shell.ok(), (shell.ok() ? "" : shell.error().message));
  auto* arr = dynamic_cast<ArrangementView*>(d.find(kArr));
  REQUIRE(arr != nullptr);
  const ArrangementView::Selection& s = arr->selection();
  // The band over Piano … Strings, bars 5–7, selected the clips it touches.
  REQUIRE(s.time.has_value());
  CHECK(*s.time == TickRange{4 * kBar, 6 * kBar});
  CHECK(s.range);
  REQUIRE(s.tracks.size() == 3);
  std::vector<std::string> names;
  for (const doc::ClipRef& r : s.clips) {
    const doc::Track* t = doc::findTrackPtr(*ctx.doc(), r.track);
    REQUIRE(t != nullptr);
    names.push_back(t->name + "/" + t->clips[static_cast<size_t>(doc::findClipIndex(*t, r.clip))].clip->name);
  }
  std::sort(names.begin(), names.end());
  CHECK(names == std::vector<std::string>{"Piano/Just Chords", "Strings/Pad 31"});
  // The Alt-drag is still running; nothing dispatched. Releasing it copies both clips two rows up, two bars later.
  REQUIRE(arr->dragging());
  const size_t h = ctx.store().history().cursor();
  d.up({arr->xOfTick(6.5 * static_cast<double>(kBar)), static_cast<float>(arr->rowLaneRect(1).y + 7)}, PointerButton::Left, mod::kAlt);
  CHECK(ctx.store().history().cursor() == h + 1);
  auto startsOn = [&](std::string_view name) {
    std::vector<std::pair<Ticks, std::string>> v;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      if (t.name == name)
        for (const doc::ClipSlot& c : t.clips) v.emplace_back(c.clip->start, c.clip->name);
    });
    return v;
  };
  const auto bass = startsOn("Bass");
  CHECK(std::find(bass.begin(), bass.end(), std::pair<Ticks, std::string>{6 * kBar, "Just Chords"}) != bass.end());
  const auto piano = startsOn("Piano");
  CHECK(std::find(piano.begin(), piano.end(), std::pair<Ticks, std::string>{6 * kBar, "Pad 31"}) != piano.end());
  CHECK(std::find(piano.begin(), piano.end(), std::pair<Ticks, std::string>{4 * kBar, "Just Chords"}) != piano.end());
  d.tree().setRoot(std::make_unique<Widget>());
}

// CB.2 (user 2026-12-09: "in arrangement view, clicking the mouse button should let you drag the view around like you can
// in circuit view"): the circuit canvas pans with a middle-button drag; so does the arrangement.
TEST_CASE("arrangement (CB.2, real dispatch): a middle-button drag pans the view in time and through the tracks, 1:1 under "
          "the pointer — on a clip, on the ruler, past the view's edge — and selects, edits and records nothing") {
  Fixture f;
  const doc::ClipRef drums = f.clip("Drums", 0), bassA = f.clip("Bass", 0);
  f.d.click(f.title(drums, kBar));  // a selection that must survive
  REQUIRE(f.selected(drums));
  const std::optional<TickRange> time0 = f.arr->timeSelection();
  const size_t h0 = f.history();
  const doc::Snapshot doc0 = f.ctx.doc();
  const double k = f.arr->devicePxPerTick();
  const Vec2 from = f.body(bassA, 2 * kBar);
  const double tick0 = f.arr->tickAtX(from.x), origin0 = f.arr->originTick();
  const int32_t y0 = f.arr->scrollY();

  f.d.move(from);
  CHECK(f.d.tree().cursor() != Cursor::Move);
  REQUIRE(f.d.down(from, PointerButton::Middle));
  CHECK(f.arr->panning());
  CHECK(f.d.tree().cursor() == Cursor::Move);  // the circuit canvas's pan cursor
  CHECK(f.arr->originTick() == origin0);       // the press alone moves nothing
  for (int i = 1; i <= 6; ++i) f.d.move({from.x - 15.0f * static_cast<float>(i), from.y - 5.0f * static_cast<float>(i)});
  // 90 px left, 30 px up: the view shows 90 px later and 30 px further down; the tick that was under the pointer still is.
  CHECK(f.arr->originTick() == doctest::Approx(origin0 + 90.0 / k));
  CHECK(f.arr->scrollY() == y0 + 30);
  CHECK(f.arr->tickAtX(from.x - 90.0f) == doctest::Approx(tick0));
  CHECK(f.d.tree().cursor() == Cursor::Move);
  // Out of the view, over the transport bar (the press captured the pointer): it goes on.
  CHECK(f.d.widgetAt({from.x - 120.0f, 5.0f}) != f.d.widgetAt(from));
  f.d.move({from.x - 120.0f, 5.0f});
  CHECK(f.arr->originTick() == doctest::Approx(origin0 + 120.0 / k));
  CHECK(f.d.tree().cursor() == Cursor::Move);
  // Back right and down: 1:1 both ways.
  f.d.move({from.x - 20.0f, from.y - 10.0f});
  CHECK(f.arr->originTick() == doctest::Approx(origin0 + 20.0 / k));
  CHECK(f.arr->scrollY() == y0 + 10);
  REQUIRE(f.d.up({from.x - 20.0f, from.y - 10.0f}, PointerButton::Middle));
  CHECK_FALSE(f.arr->panning());
  CHECK(f.d.tree().captured() == nullptr);
  // A move after the release pans nothing.
  f.d.move({from.x + 60.0f, from.y + 20.0f});
  CHECK(f.arr->originTick() == doctest::Approx(origin0 + 20.0 / k));
  CHECK(f.d.tree().cursor() != Cursor::Move);
  // Nothing selected, edited or recorded: the same document, the same history, the same selection.
  CHECK(f.ctx.doc() == doc0);
  CHECK(f.history() == h0);
  CHECK(f.arr->selection().clips.size() == 1);
  CHECK(f.selected(drums));
  CHECK_FALSE(f.selected(bassA));
  CHECK(f.arr->timeSelection() == time0);

  // On the ruler: the same pan (no loop brace drawn, no locator moved, the playhead where it was).
  {
    const IRect lv = f.arr->lanesViewport();
    const Vec2 rp{static_cast<float>(lv.x + lv.w / 2), static_cast<float>(lv.y - 6)};
    const double o1 = f.arr->originTick();
    const doc::LoopRegion loop0 = f.ctx.doc()->loop;
    f.d.move(rp);
    REQUIRE(f.d.down(rp, PointerButton::Middle));
    f.d.move({rp.x - 25.0f, rp.y});
    f.d.move({rp.x - 50.0f, rp.y + 4.0f});
    REQUIRE(f.d.up({rp.x - 50.0f, rp.y + 4.0f}, PointerButton::Middle));
    CHECK(f.arr->originTick() == doctest::Approx(o1 + 50.0 / k));
    CHECK(f.ctx.doc() == doc0);
    CHECK(f.ctx.doc()->loop.start == loop0.start);
    CHECK(f.history() == h0);
  }
  // Capture lost mid-pan (the window loses focus): the pan ends; the next move is a hover.
  {
    const Vec2 p = f.body(f.clip("Bass", 1), kBar);
    f.d.move(p);
    REQUIRE(f.d.down(p, PointerButton::Middle));
    f.d.move({p.x - 10.0f, p.y});
    f.d.tree().releaseCapture();
    CHECK_FALSE(f.arr->panning());
    const double o2 = f.arr->originTick();
    f.d.move({p.x - 80.0f, p.y});
    CHECK(f.arr->originTick() == o2);
    (void)f.d.up({p.x - 80.0f, p.y}, PointerButton::Middle);
  }
  CHECK(f.history() == h0);
}

TEST_CASE("arrangement editing (LK.1, real dispatch): automation follows a nudged, dragged, duplicated and pasted clip; "
          "the control bar's Lock keeps it in place") {
  Fixture f;
  f.arr->setTimeView(0.0, 40.0 / static_cast<double>(kBar));  // 40 px per bar
  f.d.step();
  const doc::ClipRef bassA = f.clip("Bass", 0);
  // A volume ramp on Bass under Bass A: -24 dB at 0 rising to 0 dB at bar 4.
  doc::AutomationLane lane;
  lane.id = f.ctx.store().ids().lane();
  lane.param = doc::ParamRef::track(doc::ParamKind::TrackVolume, bassA.track);
  lane.points = {{0, -24.0f, 0.0f, f.ctx.store().ids().breakpoint()}, {4 * kBar, 0.0f, 0.0f, f.ctx.store().ids().breakpoint()}};
  REQUIRE(f.ctx.store().dispatch(doc::AddAutomationLane{bassA.track, std::make_shared<const doc::AutomationLane>(lane)}).ok());
  const doc::AutomationLane before = lane;
  auto vol = [&](Ticks t) {
    for (const doc::LanePtr& l : f.track("Bass").lanes)
      if (l->id == lane.id) return doc::automationValueAt(l->points, t);
    FAIL("no lane");
    return 0.0;
  };
  auto was = [&](Ticks t) { return doc::automationValueAt(before.points, t); };
  auto* lock = dynamic_cast<shell::TransportButton*>(f.d.find("main/control-bar/lock-envelopes"));  // LK.1b: a padlock
  REQUIRE(lock != nullptr);
  CHECK_FALSE(lock->on());
  CHECK_FALSE(f.ctx.doc()->lockEnvelopes);

  // Nudge (Right: one grid cell): the ramp moves with the clip, one undo step.
  size_t h = f.history();
  f.d.click(f.title(bassA, kBar / 2));
  REQUIRE(f.selected(bassA));
  CHECK(f.d.press("Right") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  const Ticks dt = f.get(bassA).start;
  REQUIRE(dt > 0);
  CHECK(vol(dt + kBar) == doctest::Approx(was(kBar)).epsilon(1e-4));
  REQUIRE(f.ctx.undo());

  // Locked (the button): the same nudge leaves the ramp where it is.
  h = f.history();
  f.d.click(f.d.center("main/control-bar/lock-envelopes"));
  CHECK(f.ctx.doc()->lockEnvelopes);
  CHECK(lock->on());
  CHECK(f.history() == h + 1);
  f.d.click(f.title(bassA, kBar / 2));
  CHECK(f.d.press("Right") == KeyResult::Action);
  CHECK(f.get(bassA).start == dt);
  CHECK(vol(kBar) == doctest::Approx(was(kBar)).epsilon(1e-4));
  REQUIRE(f.ctx.undo());
  f.d.click(f.d.center("main/control-bar/lock-envelopes"));  // unlocked again
  CHECK_FALSE(f.ctx.doc()->lockEnvelopes);

  // A drag two bars right: one step, the ramp two bars later.
  h = f.history();
  const Vec2 from = f.title(bassA, kBar / 2);
  f.d.drag(from, {from.x + 2.0f * 40.0f, from.y}, 8);
  CHECK(f.history() == h + 1);
  REQUIRE(f.get(bassA).start == 2 * kBar);
  for (Ticks t = 2 * kBar; t < 6 * kBar; t += kBar / 3) CHECK(vol(t) == doctest::Approx(was(t - 2 * kBar)).epsilon(1e-4));
  REQUIRE(f.ctx.undo());

  // Ctrl+D: the copy right after it carries the ramp.
  h = f.history();
  f.d.click(f.title(bassA, kBar / 2));
  CHECK(f.d.press("Ctrl+D") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK(vol(4 * kBar + kBar) == doctest::Approx(was(kBar)).epsilon(1e-4));
  CHECK(vol(kBar) == doctest::Approx(was(kBar)).epsilon(1e-4));
  REQUIRE(f.ctx.undo());

  // Copy, then paste at bar 16 of the same track: the ramp comes along (one step).
  f.d.click(f.title(bassA, kBar / 2));
  CHECK(f.d.press("Ctrl+C") == KeyResult::Action);
  f.d.click(f.lane("Bass", 16 * kBar));
  h = f.history();
  CHECK(f.d.press("Ctrl+V") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK(vol(16 * kBar + kBar) == doctest::Approx(was(kBar)).epsilon(1e-4));
  CHECK(vol(16 * kBar + 3 * kBar) == doctest::Approx(was(3 * kBar)).epsilon(1e-4));
  REQUIRE(f.ctx.undo());

  // TB.1: into another project whose track has the same id: the clip alone (that track's envelopes are not the copied ones).
  f.ctx.store().reset(f.ctx.doc());
  f.d.tree().layoutNow();
  f.d.step();
  const size_t clips = f.track("Bass").clips.size();
  f.d.click(f.lane("Bass", 16 * kBar));
  CHECK(f.d.press("Ctrl+V") == KeyResult::Action);
  CHECK(f.track("Bass").clips.size() == clips + 1);
  CHECK(vol(16 * kBar + kBar) == doctest::Approx(was(8 * kBar)).epsilon(1e-4));
}

// BR17.C (ticket 2026-12-17_18-33-33: "clicking on a sample should highlight it, and ctrl l should loop around the
// length of that sample").
TEST_CASE("arrangement (BR17.C, real dispatch): a click in a clip's body selects it with its span as the time selection "
          "(Play still starts at the click); Ctrl+L loops the clip, again: off; Ctrl+E and a paste use the click; a click "
          "on the loop brace selects its span") {
  Fixture f;
  const doc::ClipRef bassA = f.clip("Bass", 0);
  const Ticks a0 = f.get(bassA).start, a1 = a0 + f.get(bassA).length;
  f.d.click(f.body(bassA, kBar + 200));
  f.d.step();
  {
    const auto& sel = f.arr->selection();
    REQUIRE(sel.clips.size() == 1);
    CHECK(sel.clips[0].clip == bassA.clip);
    REQUIRE(sel.time.has_value());
    CHECK(*sel.time == TickRange{a0, a1});  // highlighted: the clip's span
    CHECK_FALSE(sel.range);
    REQUIRE(sel.insert.has_value());
    CHECK(*sel.insert == f.ctx.startMarker());  // the click is where Play starts
    CHECK(*sel.insert > a0);
    CHECK(*sel.insert < a1);
  }
  // Ctrl+L: the loop is the clip.
  size_t h = f.history();
  CHECK(f.d.press("Ctrl+L") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK(f.ctx.doc()->loop == doc::LoopRegion{a0, a1, true});
  CHECK(f.d.press("Ctrl+L") == KeyResult::Action);  // again: off, the brace stays
  CHECK(f.history() == h + 2);
  CHECK(f.ctx.doc()->loop == doc::LoopRegion{a0, a1, false});
  CHECK(f.d.press("Ctrl+L") == KeyResult::Action);
  CHECK(f.ctx.doc()->loop == doc::LoopRegion{a0, a1, true});

  // A click on the loop brace selects the loop's span over every row.
  namespace am = arrangement_metrics;
  const IRect ruler = f.d.rect(std::string(kArr) + "/ruler");
  const float yLoop = static_cast<float>(ruler.y) + am::kRulerNumberRow + am::kRulerLoopRow * 0.5f;
  f.d.click(f.lane("Strings", 6 * kBar));  // somewhere else first
  f.d.step();
  h = f.history();
  f.d.click({f.arr->xOfTick(static_cast<double>(a0 + (a1 - a0) / 2)), yLoop});
  f.d.step();
  CHECK(f.history() == h);
  {
    const auto& sel = f.arr->selection();
    REQUIRE(sel.time.has_value());
    CHECK(*sel.time == TickRange{a0, a1});
    CHECK(sel.range);
    CHECK(sel.tracks.size() == f.arr->rows().size());
    CHECK(std::any_of(sel.clips.begin(), sel.clips.end(), [&](const doc::ClipRef& c) { return c.clip == bassA.clip; }));
  }

  // Ctrl+E after a click in the body cuts the clip at the click.
  f.d.click(f.body(bassA, kBar + 200));
  f.d.step();
  const Ticks at = *f.arr->selection().insert;
  const size_t n0 = f.track("Bass").clips.size();
  CHECK(f.d.press("Ctrl+E") == KeyResult::Action);
  REQUIRE(f.track("Bass").clips.size() == n0 + 1);
  CHECK(f.track("Bass").clips[1].start() == at);
}

// BR23.A (ticket 2026-12-22_18-03-31): tracks are dragged by their headers, between, out of and into groups, as in Live.
// The fixture: Drums, Bass, Keys [Piano, Pads [Strings]], FX [Riser] (folded).
TEST_CASE("arrangement (BR23.A, real dispatch): a header drag moves tracks out of and into groups; the drop place shows; one undo step; Esc") {
  Fixture f(1280, 1400);
  const auto tree = [&] {  // "Drums Bass Keys(Piano Pads(Strings)) FX(Riser)"
    std::string s;
    auto walk = [&](auto& self, const std::vector<doc::TrackPtr>& l) -> void {
      for (const doc::TrackPtr& t : l) {
        if (!s.empty() && s.back() != '(') s += ' ';
        s += t->name;
        if (t->kind == doc::TrackKind::Group) {
          s += '(';
          self(self, t->children);
          s += ')';
        }
      }
    };
    walk(walk, std::vector<doc::TrackPtr>(f.ctx.doc()->tracks.begin(), f.ctx.doc()->tracks.end()));
    return s;
  };
  const std::string start = tree();
  REQUIRE(start == "Drums Bass Keys(Piano Pads(Strings)) FX(Riser)");
  // A point on `name`'s header, `part` of the way down its row.
  auto at = [&](std::string_view name, float part) {
    TrackHeader* h = f.arr->header(f.track(name).id);
    REQUIRE(h != nullptr);
    const IRect t = h->titleRect(), r = h->rect();
    return Vec2{static_cast<float>(t.right() - 30), static_cast<float>(r.y) + part * static_cast<float>(r.h)};
  };
  auto grip = [&](std::string_view name) {
    const IRect t = f.arr->header(f.track(name).id)->titleRect();
    return Vec2{static_cast<float>(t.x + t.w / 2), static_cast<float>(t.y + t.h / 2)};
  };
  auto drag = [&](std::string_view from, Vec2 to, std::string_view expect) {
    INFO(from << " -> " << expect);
    const size_t h = f.history();
    f.d.drag(grip(from), to, 8);
    f.d.step();
    f.d.tree().layoutNow();
    CHECK(tree() == expect);
    CHECK(f.history() == h + 1);
    CHECK(f.track(from).id == f.arr->selection().tracks.at(0));  // the moved track stays selected
    REQUIRE(f.ctx.undo());
    f.d.step();
    f.d.tree().layoutNow();
    CHECK(tree() == start);
  };
  // Out of its group: onto the upper half of the group's own header, before another track, under the last track.
  drag("Piano", at("Keys", 0.3f), "Drums Bass Piano Keys(Pads(Strings)) FX(Riser)");
  drag("Strings", at("Bass", 0.2f), "Drums Strings Bass Keys(Piano Pads()) FX(Riser)");
  const IRect last = f.arr->header(f.track("FX").id)->rect();
  drag("Piano", {static_cast<float>(last.x + 60), static_cast<float>(last.bottom() + 20)}, "Drums Bass Keys(Pads(Strings)) FX(Riser) Piano");
  // Into a group: first in an open one, between its tracks, onto a folded one.
  drag("Drums", at("Keys", 0.8f), "Bass Keys(Drums Piano Pads(Strings)) FX(Riser)");
  drag("Drums", at("Piano", 0.8f), "Bass Keys(Piano Drums Pads(Strings)) FX(Riser)");
  drag("Drums", at("FX", 0.5f), "Bass Keys(Piano Pads(Strings)) FX(Riser Drums)");
  // After the last track of nested groups: in the innermost, then the group around it, then the top level.
  drag("Drums", at("Strings", 0.55f), "Bass Keys(Piano Pads(Strings Drums)) FX(Riser)");
  drag("Drums", at("Strings", 0.75f), "Bass Keys(Piano Pads(Strings) Drums) FX(Riser)");
  drag("Drums", at("Strings", 0.95f), "Bass Keys(Piano Pads(Strings)) Drums FX(Riser)");
  // A whole group goes with its tracks; never into itself.
  drag("Keys", at("Drums", 0.2f), "Keys(Piano Pads(Strings)) Drums Bass FX(Riser)");
  const size_t h0 = f.history();
  f.d.drag(grip("Keys"), at("Strings", 0.55f), 8);
  CHECK(tree() == start);
  f.d.drag(grip("Bass"), at("Drums", 0.9f), 8);  // where it is already
  CHECK(tree() == start);
  CHECK(f.history() == h0);
  // Several selected tracks go together; a click on one of them selects it alone.
  f.d.click(grip("Drums"));
  f.d.click(grip("Piano"), mod::kCtrl);
  REQUIRE(f.arr->selection().tracks.size() == 2);
  f.d.drag(grip("Piano"), at("FX", 0.9f), 8);
  f.d.step();
  CHECK(tree() == "Bass Keys(Pads(Strings)) FX(Riser) Drums Piano");
  CHECK(f.arr->selection().tracks.size() == 2);
  CHECK(f.history() == h0 + 1);
  f.d.tree().layoutNow();
  f.d.click(grip("Drums"));
  CHECK(f.arr->selection().tracks == std::vector<doc::TrackId>{f.track("Drums").id});
  REQUIRE(f.ctx.undo());
  f.d.step();
  f.d.tree().layoutNow();
  // The place is drawn while the drag runs; Esc: nothing moved, nothing left on the screen.
  REQUIRE(f.d.enableGpu().ok());
  f.d.click(grip("Piano"));
  f.d.tree().invalidateAll();
  Result<Image> before = f.d.render();
  REQUIRE(before.ok());
  const Vec2 to = at("Bass", 0.05f);
  const IRect bass = f.arr->header(f.track("Bass").id)->rect();
  f.d.down(grip("Piano"));
  f.d.move({to.x, to.y + 20.0f});
  f.d.move(to);
  CHECK(f.ctx.status() == "Move Track");
  Result<Image> during = f.d.render();
  REQUIRE(during.ok());
  const uint32_t lx = static_cast<uint32_t>(bass.right() - 20), ly = static_cast<uint32_t>(bass.y);
  CHECK(std::memcmp(before->pixel(lx, ly), during->pixel(lx, ly), 3) != 0);
  CHECK(f.d.press("Escape") != KeyResult::Unhandled);
  f.d.up(to);
  f.d.step();
  CHECK(tree() == start);
  Result<Image> after = f.d.render();
  REQUIRE(after.ok());
  CHECK(std::memcmp(before->pixel(lx, ly), after->pixel(lx, ly), 3) == 0);
}

// SEL.1 (ticket 2026-12-24_09-42-32: "Highlighted sections should always have the playhead on the very leftmost highlighted
// point"): a range dragged from right to left left the start marker at its right end, where the drag began.
TEST_CASE("arrangement (SEL.1, real dispatch): whichever way a time range is made or grown, Play starts at its left edge; "
          "nothing moves under the drag, and playback goes on") {
  Fixture f;
  using Call = FakeTransport::Call;
  const auto seeks = [&] {  // what would move the playhead
    return std::count_if(f.port.calls.begin(), f.port.calls.end(), [](const FakeTransport::Record& r) { return r.call == Call::Locate || r.call == Call::Play; });
  };
  const auto expect = [&](TickRange want, const std::string& what) {
    CAPTURE(what);
    REQUIRE(f.arr->selection().time.has_value());
    CHECK(f.arr->selection().time->start == want.start);
    CHECK(f.arr->selection().time->end == want.end);
    CHECK(f.ctx.startMarker() == want.start);
    CHECK(f.port.playhead().tick == want.start);  // stopped: the playhead too
    CHECK(f.arr->stoppedLine() == std::optional<Ticks>(want.start));
  };
  // Right to left, step by step: the marker waits at the press, and goes to the left edge when the drag ends.
  const Vec2 a = f.lane("Strings", 3 * kBar), b = f.lane("Strings", kBar);
  f.d.move(a);
  f.d.down(a);
  const auto pressed = seeks();
  for (int i = 1; i <= 4; ++i) f.d.move({a.x + 0.25f * static_cast<float>(i) * (b.x - a.x), a.y});
  REQUIRE(f.arr->selection().range);
  CHECK(f.ctx.startMarker() == 3 * kBar);
  CHECK(seeks() == pressed);
  f.d.up(b);
  expect({kBar, 3 * kBar}, "right to left");
  CHECK(seeks() == pressed + 1);
  // Shift+click before the range: it grows to the left. After it: the right end moves alone.
  f.d.click(f.lane("Strings", 0), mod::kShift);
  expect({0, 3 * kBar}, "Shift+click to the left");
  f.d.drag(f.lane("Strings", 2 * kBar), f.lane("Strings", 3 * kBar), 4);
  expect({2 * kBar, 3 * kBar}, "left to right");
  f.d.click(f.lane("Strings", 7 * kBar / 2), mod::kShift);
  expect({2 * kBar, 7 * kBar / 2}, "Shift+click to the right");
  // From inside a clip, over its start.
  const doc::ClipRef bassA = f.clip("Bass", 0), bassB = f.clip("Bass", 1);
  const Ticks s = f.get(bassB).start, e = s + f.get(bassB).length;
  f.d.drag(f.body(bassB, kBar), f.body(bassA, kBar), 4);
  expect({f.get(bassA).start + kBar, s + kBar}, "from one clip into the one before");
  // A click in a clip starts Play at the click (BR17.C). Shift+Right then makes a range of the clip and a cell more.
  f.d.click(f.body(bassB, kBar + 200));
  CHECK(f.ctx.startMarker() == s + kBar);
  CHECK(f.d.press("Shift+Right") == KeyResult::Action);
  expect({s, e + kBar / 4}, "Shift+Right after a click in a clip");
  // Shift+click on the clip before: both, and all between, are highlighted.
  f.d.click(f.title(bassB, kBar));
  f.d.click(f.title(bassA, kBar), mod::kShift);
  expect({f.get(bassA).start, e}, "Shift+click on the clip before");
  // The loop brace: its span.
  const doc::LoopRegion loop = f.ctx.doc()->loop;
  namespace am = arrangement_metrics;
  const IRect ruler = f.d.rect(std::string(kArr) + "/ruler");
  f.d.click(f.lane("Strings", kBar / 2));
  f.d.click({f.arr->xOfTick(static_cast<double>(loop.start + (loop.end - loop.start) / 2)), static_cast<float>(ruler.y) + am::kRulerNumberRow + am::kRulerLoopRow * 0.5f});
  expect({loop.start, loop.end}, "the loop brace");

  // Playing: the same marker, and the playback is left alone; the next Play starts at the left edge.
  f.ctx.playFrom(6 * kBar);
  f.port.setPlayheadTick(7 * kBar);
  const auto playing = seeks();
  f.d.drag(f.lane("Strings", 3 * kBar), f.lane("Strings", kBar), 6);
  CHECK(f.ctx.startMarker() == kBar);
  CHECK(seeks() == playing);
  CHECK(f.port.playhead().playing);
  CHECK(f.port.playhead().tick == 7 * kBar);
  CHECK(f.d.press("Space") == KeyResult::Action);
  CHECK(f.d.press("Space") == KeyResult::Action);
  REQUIRE(f.port.last(Call::Play) != nullptr);
  CHECK(f.port.last(Call::Play)->tick == kBar);
}

TEST_CASE("arrangement (SEL.1, real dispatch): a range drawn from right to left in an automation lane puts the start marker at its left edge") {
  Fixture f;
  const doc::TrackId bass = f.track("Bass").id;
  ArrangementAutomation& au = f.arr->automation();
  au.showLanes(bass, true);
  f.d.tree().layoutNow();
  f.d.step();
  const auto band = au.band(bass, doc::ParamRef::track(doc::ParamKind::TrackVolume, bass), false);
  REQUIRE(band.has_value());
  const float line = au.yOfValue(*band, f.track("Bass").mixer.volumeDb);  // (a press near it draws a breakpoint)
  const float y = line - band->top > band->bottom - line ? band->top + 3.0f : band->bottom - 3.0f;
  const Vec2 a{f.arr->xOfTick(3.0 * static_cast<double>(kBar)) + 0.5f, y}, b{f.arr->xOfTick(static_cast<double>(kBar)) + 0.5f, y};
  const size_t h = f.history();
  f.d.move(a);
  f.d.down(a);
  f.d.move({0.5f * (a.x + b.x), y});
  f.d.move(b);
  CHECK(f.ctx.startMarker() == 3 * kBar);
  f.d.up(b);
  REQUIRE(au.timeSelection().has_value());
  CHECK(*au.timeSelection() == TickRange{kBar, 3 * kBar});
  CHECK(f.ctx.startMarker() == kBar);
  CHECK(f.port.playhead().tick == kBar);
  CHECK(f.history() == h);
  // A click still puts it at the click.
  f.d.click(a);
  CHECK(f.ctx.startMarker() == 3 * kBar);
}

// SEL.1: where a command takes the highlight, the start marker goes with it.
TEST_CASE("arrangement (SEL.1, real dispatch): Ctrl+D twice, then Space: it plays from the second copy; Duplicate Time too; "
          "a paste and Ctrl+A leave the marker; playback goes on") {
  Fixture f;
  using Call = FakeTransport::Call;
  const auto expect = [&](TickRange want, const std::string& what) {
    CAPTURE(what);
    REQUIRE(f.arr->selection().time.has_value());
    CHECK(f.arr->selection().time->start == want.start);
    CHECK(f.arr->selection().time->end == want.end);
    CHECK(f.ctx.startMarker() == want.start);
    if (!f.port.playhead().playing) CHECK(f.port.playhead().tick == want.start);
  };
  const auto plays = [&](Ticks want) {
    CHECK(f.d.press("Space") == KeyResult::Action);
    REQUIRE(f.port.last(Call::Play) != nullptr);
    CHECK(f.port.last(Call::Play)->tick == want);
    CHECK(f.d.press("Space") == KeyResult::Action);
    CHECK_FALSE(f.port.playhead().playing);
  };
  const doc::ClipRef bassA = f.clip("Bass", 0), bassB = f.clip("Bass", 1);
  // A range in a clip, drawn from right to left.
  f.d.drag(f.body(bassA, 2 * kBar + 200), f.body(bassA, kBar + 200), 4);
  expect({kBar, 2 * kBar}, "the range");
  CHECK(f.d.press("Ctrl+D") == KeyResult::Action);
  expect({2 * kBar, 3 * kBar}, "Ctrl+D");
  CHECK(f.d.press("Ctrl+D") == KeyResult::Action);
  expect({3 * kBar, 4 * kBar}, "Ctrl+D again");
  plays(3 * kBar);
  REQUIRE(f.ctx.undo());
  REQUIRE(f.ctx.undo());
  REQUIRE(f.starts("Bass") == std::vector<Ticks>{0, 4 * kBar, 8 * kBar, 12 * kBar});
  // A range with nothing in it: the highlight goes on all the same.
  f.d.drag(f.lane("Strings", kBar), f.lane("Strings", 2 * kBar), 4);
  (void)f.d.press("Ctrl+D");
  expect({2 * kBar, 3 * kBar}, "Ctrl+D on an empty range");
  // A clip clicked in its body: Play starts at the click; its copies are highlighted from their start.
  f.d.click(f.body(bassA, kBar + 200));
  CHECK(f.ctx.startMarker() == kBar);
  CHECK(f.d.press("Ctrl+D") == KeyResult::Action);
  expect({4 * kBar, 8 * kBar}, "a clip's copy");
  CHECK(f.d.press("Ctrl+D") == KeyResult::Action);
  expect({8 * kBar, 12 * kBar}, "a clip's second copy");
  plays(8 * kBar);
  REQUIRE(f.ctx.undo());
  REQUIRE(f.ctx.undo());
  // Duplicate Time.
  f.d.drag(f.body(bassA, kBar + 200), f.body(bassA, 3 * kBar + 200), 6);
  expect({kBar, 3 * kBar}, "two bars");
  CHECK(f.d.press("Ctrl+Shift+D") == KeyResult::Action);
  expect({3 * kBar, 5 * kBar}, "Duplicate Time");
  REQUIRE(f.ctx.undo());
  // Consolidate over a range that begins before the clip: what is highlighted then is the clip it made.
  f.d.drag(f.lane("Strings", 3 * kBar), f.lane("Strings", 6 * kBar), 6);
  expect({3 * kBar, 6 * kBar}, "a range from before the clip");
  CHECK(f.d.press("Ctrl+J") == KeyResult::Action);
  expect({4 * kBar, 6 * kBar}, "Consolidate");
  REQUIRE(f.ctx.undo());

  // Pasted: it begins at the insert marker; the start marker stays where it was put since. Ctrl+A is no place.
  f.d.click(f.title(bassA, kBar));
  CHECK(f.d.press("Ctrl+C") == KeyResult::Action);
  f.d.click(f.lane("Strings", kBar));
  f.ctx.placeStart(3 * kBar);
  CHECK(f.d.press("Ctrl+V") == KeyResult::Action);
  CHECK(*f.arr->selection().time == TickRange{kBar, 5 * kBar});
  CHECK(f.ctx.startMarker() == 3 * kBar);
  REQUIRE(f.ctx.undo());
  CHECK(f.d.press("Ctrl+A") == KeyResult::Action);
  CHECK(f.arr->selection().time->start == 0);
  CHECK(f.ctx.startMarker() == 3 * kBar);

  // Playing: the marker goes on with the copy, the playback is left alone.
  f.d.click(f.title(bassB, kBar));
  f.ctx.playFrom(4 * kBar);
  f.port.setPlayheadTick(5 * kBar);
  const size_t calls = f.port.calls.size();
  CHECK(f.d.press("Ctrl+D") == KeyResult::Action);
  expect({8 * kBar, 12 * kBar}, "Ctrl+D while playing");
  CHECK(std::none_of(f.port.calls.begin() + static_cast<std::ptrdiff_t>(calls), f.port.calls.end(),
                     [](const FakeTransport::Record& r) { return r.call == Call::Locate || r.call == Call::Play; }));
  CHECK(f.port.playhead().tick == 5 * kBar);
}

TEST_CASE("arrangement (SEL.1, real dispatch): clips moved or trimmed take their highlight and the start marker along, by keys or by a "
          "drag when it ends; undo and redo take both back and there") {
  Fixture f;
  const doc::ClipRef bassB = f.clip("Bass", 1);
  const Ticks cell = kBar / 4;
  const auto expect = [&](TickRange want, Ticks marker, const std::string& what) {
    CAPTURE(what);
    CHECK(f.get(bassB).start == want.start);
    CHECK(f.get(bassB).length == want.end - want.start);
    REQUIRE(f.arr->selection().time.has_value());
    CHECK(f.arr->selection().time->start == want.start);
    CHECK(f.arr->selection().time->end == want.end);
    CHECK(f.ctx.startMarker() == marker);
    CHECK(f.port.playhead().tick == marker);
  };
  const TickRange home{4 * kBar, 8 * kBar}, by1{home.start + cell, home.end + cell}, by2{home.start + 2 * cell, home.end + 2 * cell};
  f.d.click(f.title(bassB, kBar));
  expect(home, home.start, "clicked");
  CHECK(f.d.press("Right") == KeyResult::Action);
  CHECK(f.d.press("Right") == KeyResult::Action);
  expect(by2, by2.start, "Right, twice");
  CHECK(f.d.press("Ctrl+Z") == KeyResult::Action);
  expect(by1, by1.start, "undo");
  CHECK(f.d.press("Ctrl+Z") == KeyResult::Action);
  expect(home, home.start, "undo again");
  CHECK(f.d.press("Ctrl+Y") == KeyResult::Action);
  expect(by1, by1.start, "redo");
  CHECK(f.d.press("Ctrl+Z") == KeyResult::Action);

  // By its title: nothing moves under the drag.
  const Vec2 from = f.title(bassB, kBar), to{f.arr->xOfTick(static_cast<double>(6 * kBar)) + 0.5f, from.y};
  f.d.move(from);
  f.d.down(from);
  f.d.move({0.5f * (from.x + to.x), from.y});
  f.d.move(to);
  CHECK(f.ctx.startMarker() == home.start);
  f.d.up(to);
  expect({5 * kBar, 9 * kBar}, 5 * kBar, "dragged a bar to the right");
  CHECK(f.d.press("Ctrl+Z") == KeyResult::Action);
  expect(home, home.start, "the drag undone");

  // Its right end: it still begins where it did, so a marker put inside it stays; its left end takes the marker along.
  f.d.click(f.body(bassB, kBar + 200));
  const float y = f.title(bassB, 0).y;
  Vec2 edge{f.arr->xOfTick(static_cast<double>(home.end)) - 2.0f, y};
  f.d.drag(edge, {edge.x - (f.arr->xOfTick(static_cast<double>(kBar)) - f.arr->xOfTick(0.0)), y}, 8);
  expect({home.start, 7 * kBar}, 5 * kBar, "its right end trimmed");
  edge = {f.arr->xOfTick(static_cast<double>(home.start)) + 2.0f, y};
  f.d.drag(edge, {edge.x + (f.arr->xOfTick(static_cast<double>(kBar)) - f.arr->xOfTick(0.0)), y}, 8);
  expect({5 * kBar, 7 * kBar}, 5 * kBar, "its left end trimmed");
  CHECK(f.d.press("Ctrl+Z") == KeyResult::Action);
  expect({home.start, 7 * kBar}, home.start, "that undone");

  // An undo of something else leaves the marker where it was put since.
  f.ctx.placeStart(6 * kBar);
  f.d.click(f.d.center("main/control-bar/lock-envelopes"));
  f.ctx.placeStart(6 * kBar);
  REQUIRE(f.ctx.undo());
  expect({home.start, 7 * kBar}, 6 * kBar, "another edit undone");
}

TEST_CASE("arrangement (SEL.1, real dispatch): a clip dragged to another track and another time: undo and redo take the highlight, its "
          "track and the start marker along") {
  Fixture f;
  const doc::ClipRef bassB = f.clip("Bass", 1);
  const doc::TrackId bass = bassB.track, strings = f.track("Strings").id;
  const auto expect = [&](doc::ClipId clip, doc::TrackId track, TickRange want, Ticks marker, const std::string& what) {
    CAPTURE(what);
    doc::TrackId on;
    const doc::NoteClip* const c = f.find(clip, &on);
    REQUIRE(c != nullptr);
    CHECK(on == track);
    CHECK(c->start == want.start);
    const ArrangementView::Selection& s = f.arr->selection();
    REQUIRE(s.clips.size() == 1);
    CHECK(s.clips.front().clip == clip);
    CHECK(s.clips.front().track == track);
    CHECK(s.tracks == std::vector<doc::TrackId>{track});
    REQUIRE(s.time.has_value());
    CHECK(s.time->start == want.start);
    CHECK(s.time->end == want.end);
    CHECK(f.ctx.startMarker() == marker);
    CHECK(f.port.playhead().tick == marker);
  };
  const auto titleY = [&](std::string_view row) { return static_cast<float>(f.arr->rowLaneRect(f.row(row)).y + 7); };
  // Four bars earlier, onto the Strings (free there).
  const TickRange home{4 * kBar, 8 * kBar}, there{0, 4 * kBar};
  const Vec2 from = f.title(bassB, kBar);
  size_t h = f.history();
  f.d.drag(from, {f.arr->xOfTick(static_cast<double>(kBar)) + 0.5f, titleY("Strings")}, 8);
  REQUIRE(f.history() == h + 1);
  expect(bassB.clip, strings, there, there.start, "dragged");
  CHECK(f.d.press("Ctrl+Z") == KeyResult::Action);
  expect(bassB.clip, bass, home, home.start, "undone");
  CHECK(f.d.press("Ctrl+Y") == KeyResult::Action);
  expect(bassB.clip, strings, there, there.start, "done again");
  CHECK(f.d.press("Ctrl+Z") == KeyResult::Action);
  expect(bassB.clip, bass, home, home.start, "undone again");

  // Straight down: the same time, so a marker put inside the clip stays; the highlight changes its track, there and back.
  const doc::ClipRef bassA = f.clip("Bass", 0);
  f.d.click(f.body(bassA, kBar + 200));
  REQUIRE(f.ctx.startMarker() == kBar);
  const Vec2 a = f.title(bassA, 2 * kBar);
  h = f.history();
  f.d.drag(a, {a.x, titleY("Strings")}, 8);
  REQUIRE(f.history() == h + 1);
  expect(bassA.clip, strings, there, kBar, "straight down");
  CHECK(f.d.press("Ctrl+Z") == KeyResult::Action);
  expect(bassA.clip, bass, there, kBar, "that undone");
}

TEST_CASE("arrangement (SEL.1, real dispatch): Ctrl+click that moves the highlight's left edge takes the start marker along, clips added or "
          "taken out; a later clip leaves it; playback goes on") {
  Fixture f;
  using Call = FakeTransport::Call;
  const doc::ClipRef bassA = f.clip("Bass", 0), bassB = f.clip("Bass", 1), bassC = f.clip("Bass", 2);
  const Ticks a = f.get(bassA).start, b = f.get(bassB).start, c = f.get(bassC).start;
  REQUIRE((a < b && b < c));
  const auto expect = [&](Ticks left, Ticks end, Ticks marker, const std::string& what) {
    CAPTURE(what);
    REQUIRE(f.arr->selection().time.has_value());
    CHECK(f.arr->selection().time->start == left);
    CHECK(f.arr->selection().time->end == end);
    CHECK(f.ctx.startMarker() == marker);
    if (!f.port.playhead().playing) CHECK(f.port.playhead().tick == marker);
  };
  const Ticks endB = b + f.get(bassB).length, endC = c + f.get(bassC).length;
  // A later clip: the highlight still begins where it did, so a marker put inside it stays.
  f.d.click(f.body(bassB, kBar + 200));
  expect(b, endB, b + kBar, "a click in a clip");
  f.d.click(f.title(bassC, kBar / 2), mod::kCtrl);
  expect(b, endC, b + kBar, "Ctrl+click on a later clip");
  // An earlier one, by its body; taken out again; then the earliest of what is left.
  f.d.click(f.body(bassA, 2 * kBar), mod::kCtrl);
  expect(a, endC, a, "Ctrl+click on an earlier clip");
  f.d.click(f.title(bassA, kBar), mod::kCtrl);
  expect(b, endC, b, "the earliest taken out");
  f.d.click(f.title(bassB, kBar), mod::kCtrl);
  expect(c, endC, c, "the next one taken out");
  // The last one: nothing is highlighted, the marker stays.
  f.d.click(f.title(bassC, kBar / 2), mod::kCtrl);
  CHECK(f.arr->selection().clips.empty());
  CHECK(f.ctx.startMarker() == c);
  // The first one, from an insert marker at the very same time, with Play started from elsewhere since.
  f.d.click(f.lane("FX", b));
  REQUIRE(f.arr->selection().clips.empty());
  REQUIRE(*f.arr->selection().time == TickRange{b, b});
  f.ctx.placeStart(kBar);
  (void)f.lane("Bass", 0);  // scrolled back to it
  f.d.click(f.title(bassB, kBar), mod::kCtrl);
  expect(b, endB, b, "the first clip");
  // Playing: only the marker.
  f.ctx.playFrom(b);
  f.port.setPlayheadTick(b + kBar);
  const size_t calls = f.port.calls.size();
  f.d.click(f.title(bassA, kBar), mod::kCtrl);
  expect(a, endB, a, "while playing");
  CHECK(std::none_of(f.port.calls.begin() + static_cast<std::ptrdiff_t>(calls), f.port.calls.end(),
                     [](const FakeTransport::Record& r) { return r.call == Call::Locate || r.call == Call::Play; }));
  CHECK(f.port.playhead().tick == b + kBar);
}
