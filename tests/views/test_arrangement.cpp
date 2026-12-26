// T3.8 arrangement view: rows from the track tree (nested and folded groups), Ctrl+wheel zoom keeps the tick under
// the pointer, Z / X round trip, ruler click locates through the TransportPort, ruler drag zooms, scrolling,
// folding, follow, the playhead read only while playing (and damaging only its columns), virtualisation and the
// note-preview cache, the fixture project and the `arrangement-basic` / `arrangement-zoomed-out` goldens.

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <ostream>
#include <sstream>
#include <string>

#include "../../src/views/src/arrangement/internal.h"
#include "../support/blocks.h"
#include "../support/note_edits.h"
#include "pq/document/serialize.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/fake_transport.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_scenes.h"
#include "../ui/golden_check.h"
#include "arrangement_fixture.h"
#include "views_test_util.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_notes.h"
#include "pq/document/edit_tracks.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

constexpr Ticks kBar = kTicksPerWhole;
constexpr const char* kArr = "main/body/top/track-area/arrangement";
constexpr const char* kRuler = "main/body/top/track-area/arrangement/ruler";
constexpr const char* kTracks = "main/body/top/track-area/arrangement/tracks";  // the rows' scroll view

struct Fixture {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d;
  std::unique_ptr<Shell> shell;
  ArrangementView* arr = nullptr;
  explicit Fixture(bool content = true, uint32_t w = 1280, uint32_t h = 800, float scale = 1.0f) : d(w, h, scale) {
    if (content) REQUIRE(ctx.openProject(views::test::fixtureDir("arrangement")).ok());
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    arr = dynamic_cast<ArrangementView*>(d.find(kArr));
    REQUIRE(arr != nullptr);
    d.tree().layoutNow();
    port.calls.clear();
  }
  ~Fixture() { d.tree().setRoot(std::make_unique<Widget>()); }  // widgets before the context they observe
  Vec2 lanePoint(float fx, float fy) {
    const IRect lv = arr->lanesViewport();
    return {static_cast<float>(lv.x) + fx * static_cast<float>(lv.w), static_cast<float>(lv.y) + fy * static_cast<float>(lv.h)};
  }
};

std::string readText(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

}  // namespace

TEST_CASE("arrangement: the fixture project is what buildArrangementProject makes") {
  doc::DocumentStore store;
  views::test::buildArrangementProject(store);
  auto text = doc::serializeProject(*store.current(), store.view());
  REQUIRE(text.ok());
  const std::string dir = views::test::fixtureSourceDir("arrangement");
  if (const char* u = std::getenv("PQ_UPDATE_FIXTURES"); u && *u == '1') REQUIRE(doc::saveProject(dir, store).ok());
  std::string file = readText(dir + "/project.pqd");
  std::erase(file, '\r');  // git may check text files out with CRLF
  CHECK_MESSAGE(file == *text, "tests/views/fixtures/arrangement is stale: run pq_tests_views with PQ_UPDATE_FIXTURES=1");
}

TEST_CASE("arrangement: installed in the track area, rows follow the track tree") {
  Fixture f;
  CHECK(f.d.tree().focus() == f.arr);  // the arrangement's key scope is active from the start
  const auto rows = f.arr->rows();
  // Drums, Bass, Keys [Piano, Pads [Strings]], FX (folded: Riser hidden).
  REQUIRE(rows.size() == 7);
  const char* names[] = {"Drums", "Bass", "Keys", "Piano", "Pads", "Strings", "FX"};
  const int depth[] = {0, 0, 0, 1, 1, 2, 0};
  for (size_t i = 0; i < rows.size(); ++i) {
    CHECK(rows[i].track->name == names[i]);
    CHECK(rows[i].depth == depth[i]);
  }
  CHECK(rows[2].group);
  CHECK_FALSE(rows[2].folded);
  CHECK(rows[4].parent == 2);
  CHECK(rows[5].parent == 4);
  CHECK(rows[6].group);
  CHECK(rows[6].folded);
  CHECK(rows[0].h == 60);  // ViewState height (logical px at scale 1)
  CHECK(rows[1].h == static_cast<int32_t>(arrangement_metrics::kTrackHeight));  // the default (RT.4: three lines)
  CHECK(rows[1].y == 60);
  // Headers are widgets with stable paths; the lanes are one widget.
  auto* h = dynamic_cast<TrackHeader*>(f.d.find(std::string(kTracks) + "/track[2]"));
  REQUIRE(h != nullptr);
  CHECK(h->trackId() == rows[2].id);
  CHECK(f.d.find(std::string(kTracks) + "/track[2]/fold")->visible());
  CHECK_FALSE(f.d.find(std::string(kTracks) + "/track[0]/fold")->visible());
  CHECK(f.d.find(std::string(kTracks) + "/lanes") != nullptr);
  // Headers sit right of the lanes (Live), each at its row.
  const IRect lanes = f.d.rect(std::string(kTracks) + "/lanes");
  const IRect hr = f.d.rect(std::string(kTracks) + "/track[2]");
  CHECK(hr.x > lanes.right());
  CHECK(hr.y == f.arr->rowLaneRect(2).y);
  CHECK(f.arr->rowAt(static_cast<float>(hr.y + 3)) == 2);
}

TEST_CASE("arrangement (AQ.21): a change of the grid repaints the pinned returns and the master as it does the lanes") {
  Fixture f;
  f.d.step();
  const IRect lanes = f.arr->lanesViewport();
  REQUIRE_FALSE(f.arr->bottomRect().empty());
  const Widget* bottom = f.arr->find("returns");
  REQUIRE(bottom != nullptr);
  const IRect pinned = bottom->child(0).rect();  // (its lanes: below the line above them)
  REQUIRE(pinned.w == lanes.w);
  f.d.tree().damage().clear();
  f.ctx.setGrid(f.ctx.grid().tripletToggled());
  auto repainted = [&](const IRect& part) {
    for (const ClipRect& r : f.d.tree().damage().rects())
      if (r.x0 <= part.x && r.y0 <= part.y && r.x1 >= part.right() && r.y1 >= part.bottom()) return true;
    return false;
  };
  CHECK(repainted(lanes));
  CHECK(repainted(pinned));
}

TEST_CASE("arrangement: folding a group hides its members (view state, not undoable)") {
  Fixture f;
  const size_t undo0 = f.ctx.store().history().cursor();
  f.d.click(f.d.center(std::string(kTracks) + "/track[2]/fold"));  // Keys
  CHECK(f.arr->rows().size() == 4);  // Drums, Bass, Keys, FX
  CHECK(f.arr->rows()[2].folded);
  CHECK(f.ctx.store().view().tracks.at(f.arr->rows()[2].id).folded);
  CHECK(f.ctx.store().history().cursor() == undo0);
  CHECK(f.d.find(std::string(kTracks) + "/track[4]") == nullptr);  // spare headers removed
  f.d.click(f.d.center(std::string(kTracks) + "/track[3]/fold"));  // FX unfolds: Riser appears
  REQUIRE(f.arr->rows().size() == 5);
  CHECK(f.arr->rows()[4].track->name == "Riser");
  CHECK(f.arr->rows()[4].depth == 1);
}

TEST_CASE("arrangement: Ctrl+wheel zoom keeps the tick under the cursor fixed (±1 px)") {
  Fixture f;
  f.arr->setTimeView(6.0 * kBar, f.arr->pxPerTick());
  for (const float fx : {0.1f, 0.37f, 0.5f, 0.83f}) {
    for (const float notches : {1.0f, 3.0f, -2.0f, -1.0f, 0.5f}) {
      const Vec2 p = f.lanePoint(fx, 0.4f);
      const double t0 = f.arr->tickAtX(p.x);
      const double z0 = f.arr->pxPerTick();
      f.d.wheel(p, notches, 0.0f, mod::kCtrl);
      CHECK(f.arr->pxPerTick() != doctest::Approx(z0));
      CHECK(std::abs(f.arr->xOfTick(t0) - p.x) <= 1.0f);
    }
  }
  // Over the ruler too.
  const IRect ruler = f.d.rect(kRuler);
  const Vec2 p{static_cast<float>(ruler.x + 300), static_cast<float>(ruler.y + 10)};
  const double t0 = f.arr->tickAtX(p.x);
  f.d.wheel(p, 2.0f, 0.0f, mod::kCtrl);
  CHECK(std::abs(f.arr->xOfTick(t0) - p.x) <= 1.0f);
}

TEST_CASE("arrangement: Ctrl+wheel zoom keeps the tick fixed at a fractional UI scale") {
  Fixture f(true, 1280, 800, 1.5f);
  f.arr->setTimeView(3.0 * kBar, f.arr->pxPerTick());
  const Vec2 p = f.lanePoint(0.61f, 0.3f);
  const double t0 = f.arr->tickAtX(p.x);
  for (int i = 0; i < 6; ++i) {
    f.d.wheel(p, i % 2 ? -1.0f : 2.0f, 0.0f, mod::kCtrl);
    CHECK(std::abs(f.arr->xOfTick(t0) - p.x) <= 1.0f);
  }
}

TEST_CASE("arrangement: Z / X round trip (and = / - zoom around the centre)") {
  Fixture f;
  f.arr->setTimeView(2.5 * kBar, 150.0 / kBar);
  const double o0 = f.arr->originTick(), z0 = f.arr->pxPerTick();
  CHECK(f.d.press("Z") == KeyResult::Action);
  // No time selection yet (T3.9): Z fits the whole arrangement.
  CHECK(f.arr->originTick() == 0.0);
  const TickRange vis = f.arr->visibleTicks();
  CHECK(std::abs(static_cast<double>(vis.end - f.arr->songEnd())) <= 1.0 / f.arr->devicePxPerTick() + 1.0);
  CHECK(f.d.press("X") == KeyResult::Action);
  CHECK(f.arr->originTick() == o0);
  CHECK(f.arr->pxPerTick() == z0);
  // With a time selection: Z fits it exactly; nested Z, X, X unwinds in order.
  f.arr->setTimeSelection(TickRange{4 * kBar, 6 * kBar});
  f.d.press("Z");
  CHECK(f.arr->originTick() == static_cast<double>(4 * kBar));
  CHECK(std::abs(f.arr->xOfTick(static_cast<double>(6 * kBar)) - static_cast<float>(f.arr->lanesViewport().right())) <= 1.0f);
  const double o1 = f.arr->originTick(), z1 = f.arr->pxPerTick();
  f.arr->setTimeSelection(TickRange{4 * kBar + kBar / 4, 4 * kBar + kBar / 2});
  f.d.press("Z");
  CHECK(f.arr->pxPerTick() > z1);
  f.d.press("X");
  CHECK(f.arr->originTick() == o1);
  CHECK(f.arr->pxPerTick() == z1);
  f.d.press("X");
  CHECK(f.arr->originTick() == o0);
  CHECK(f.arr->pxPerTick() == z0);
  CHECK_FALSE(f.arr->zoomBack());  // nothing left
  // = / -: ×2 / ×½ around the selection's middle (BR22.H; it was always the view's) …
  const double ts = static_cast<double>(4 * kBar) + 0.375 * static_cast<double>(kBar);
  const float sx = f.arr->xOfTick(ts);
  f.d.press("=");
  CHECK(std::abs(f.arr->xOfTick(ts) - sx) <= 1.0f);
  f.d.press("-");
  // … and around the view's centre with neither a selection nor the play start on screen.
  f.arr->setTimeSelection(std::nullopt);
  f.arr->setTimeView(static_cast<double>(3 * kBar), z0);
  const IRect lv = f.arr->lanesViewport();
  const float cx = static_cast<float>(lv.x) + static_cast<float>(lv.w) * 0.5f;
  const double tc = f.arr->tickAtX(cx);
  f.d.press("=");
  CHECK(f.arr->pxPerTick() == doctest::Approx(2.0 * z0));
  CHECK(std::abs(f.arr->xOfTick(tc) - cx) <= 1.0f);
  f.d.press("-");
  CHECK(f.arr->pxPerTick() == doctest::Approx(z0));
}

TEST_CASE("arrangement: a ruler click plays from there (snapped; playing: jumps there) and sets the start marker") {
  // bug-roll-playhead: the ruler is Live's scrub area (it located without playing before).
  Fixture f;
  const IRect ruler = f.d.rect(kRuler);
  // Bar 3 plus a little: the adaptive grid (1/4 at the default zoom) snaps it to 3.1.1.
  const float x = f.arr->xOfTick(static_cast<double>(2 * kBar + kPpq / 5));
  f.d.click({x, static_cast<float>(ruler.y + ruler.h / 2)});
  REQUIRE(f.port.count(FakeTransport::Call::Play) == 1);
  CHECK(f.port.calls.back().tick == 2 * kBar);
  CHECK(f.ctx.startMarker() == 2 * kBar);
  CHECK(f.port.count(FakeTransport::Call::Locate) == 0);
  // Playing, with snapping off: it jumps to the clicked tick.
  GridSpec g = f.ctx.grid();
  g.snap = false;
  f.ctx.setGrid(g);
  const Ticks t = 5 * kBar + 1234;
  f.d.click({f.arr->xOfTick(static_cast<double>(t)) + 0.5f, static_cast<float>(ruler.y + 5)});
  REQUIRE(f.port.count(FakeTransport::Call::Locate) == 1);
  CHECK(f.port.count(FakeTransport::Call::Play) == 1);
  CHECK(std::abs(f.port.calls.back().tick - t) <= static_cast<Ticks>(1.0 / f.arr->devicePxPerTick()) + 1);
  CHECK(f.ctx.startMarker() == f.port.calls.back().tick);
  // Shift (SW.7) with snapping on: unsnapped too.
  g.snap = true;
  f.ctx.setGrid(g);
  f.d.click({f.arr->xOfTick(static_cast<double>(t)) + 0.5f, static_cast<float>(ruler.y + 5)}, mod::kShift);
  CHECK(std::abs(f.port.calls.back().tick - t) <= static_cast<Ticks>(1.0 / f.arr->devicePxPerTick()) + 1);
  // Space stops; Space then plays from the start marker the click left.
  f.d.press("Space");
  f.port.calls.clear();
  f.d.press("Space");
  REQUIRE(f.port.count(FakeTransport::Call::Play) == 1);
  CHECK(f.port.calls.back().tick == f.ctx.startMarker());
}

TEST_CASE("arrangement: a ruler drag up / down zooms around the pressed tick (then sideways scrolls); sideways first scrubs") {
  Fixture f;
  f.arr->setTimeView(4.0 * kBar, f.arr->pxPerTick());
  const IRect ruler = f.d.rect(kRuler);
  const Vec2 from{static_cast<float>(ruler.x + 400), static_cast<float>(ruler.y + 10)};
  const double t0 = f.arr->tickAtX(from.x);
  const double z0 = f.arr->pxPerTick();
  f.d.drag(from, {from.x, from.y + 80.0f}, 8);  // down = zoom in
  CHECK(f.arr->pxPerTick() > z0 * 1.5);
  CHECK(std::abs(f.arr->xOfTick(t0) - from.x) <= 1.0f);
  CHECK(f.port.calls.empty());
  // Started up / down, then sideways: scrolls (the pressed tick follows the pointer), the transport untouched.
  const Vec2 a{static_cast<float>(ruler.x + 500), static_cast<float>(ruler.y + 10)};
  const double ta = f.arr->tickAtX(a.x);
  f.d.down(a);
  f.d.move({a.x, a.y + 6.0f});
  f.d.move({a.x - 100.0f, a.y + 6.0f});
  f.d.move({a.x - 200.0f, a.y + 6.0f});
  f.d.up({a.x - 200.0f, a.y + 6.0f});
  CHECK(std::abs(f.arr->xOfTick(ta) - (a.x - 200.0f)) <= 1.0f);
  CHECK(f.port.calls.empty());
  // Sideways first: scrubs — the view stays, the transport follows the pointer (snapped), the start marker with it.
  const double z1 = f.arr->pxPerTick(), o1 = f.arr->originTick();
  const Vec2 b{static_cast<float>(ruler.x + 300), static_cast<float>(ruler.y + 10)};
  f.d.drag(b, {b.x + 240.0f, b.y}, 8);
  CHECK(f.arr->pxPerTick() == doctest::Approx(z1));
  CHECK(f.arr->originTick() == doctest::Approx(o1));
  REQUIRE(f.port.count(FakeTransport::Call::Play) == 1);
  CHECK(f.port.count(FakeTransport::Call::Locate) >= 2);
  const Ticks end = f.port.calls.back().tick;
  CHECK(std::abs(f.arr->xOfTick(static_cast<double>(end)) - (b.x + 240.0f)) <= static_cast<float>(f.arr->devicePxPerTick() * kPpq) + 1.0f);
  CHECK(f.ctx.startMarker() == end);
}

TEST_CASE("arrangement: wheel scrolls the tracks vertically, Shift+wheel scrolls time") {
  Fixture f(true, 1280, 400);  // short: the rows overflow (400: with the detail view collapsed since T3.x-fix-look they fit 600)
  const Vec2 p = f.lanePoint(0.5f, 0.5f);
  CHECK(f.arr->scrollY() == 0);
  f.d.wheel(p, -1.0f);
  CHECK(f.arr->scrollY() > 0);
  const double o0 = f.arr->originTick();
  f.d.wheel(p, -2.0f, 0.0f, mod::kShift);
  CHECK(f.arr->originTick() > o0);
  f.d.wheel(p, 10.0f, 0.0f, mod::kShift);
  CHECK(f.arr->originTick() == 0.0);  // clamped at the start
}

TEST_CASE("SW.7 (SW-A-11, real dispatch): on the ruler the plain wheel zooms about the pointer, Shift+wheel scrolls") {
  Fixture f;
  f.arr->setTimeView(4.0 * kBar, f.arr->pxPerTick());
  const IRect ruler = f.d.rect(kRuler);
  const Vec2 p{static_cast<float>(ruler.x + 300), static_cast<float>(ruler.y + ruler.h / 2)};
  const double t0 = f.arr->tickAtX(p.x), z0 = f.arr->pxPerTick();
  CHECK(f.d.wheel(p, 1.0f));
  CHECK(f.arr->pxPerTick() > z0 * 1.2);  // a 1.25 step, as Ctrl+wheel
  CHECK(std::abs(f.arr->xOfTick(t0) - p.x) <= 1.0f);
  const double z1 = f.arr->pxPerTick(), o1 = f.arr->originTick();
  CHECK(f.d.wheel(p, -1.0f, 0.0f, mod::kShift));  // Shift + wheel down: later, the zoom kept
  CHECK(f.arr->originTick() > o1);
  CHECK(f.arr->pxPerTick() == doctest::Approx(z1));
  const double o2 = f.arr->originTick();
  CHECK(f.d.wheel(p, 0.0f, 1.0f));  // a sideways wheel scrolls too
  CHECK(f.arr->originTick() > o2);
  CHECK(f.arr->pxPerTick() == doctest::Approx(z1));
}

TEST_CASE("arrangement: the overview moves the view") {
  Fixture f;
  const IRect ov = f.d.rect(std::string(kArr) + "/overview");
  const double len = static_cast<double>(f.arr->songEnd() + 4 * kBar);
  // Click far right of the frame: the view centres there.
  const float x = static_cast<float>(ov.x) + static_cast<float>(ov.w) * 0.8f;
  f.d.click({x, static_cast<float>(ov.y + ov.h / 2)});
  const TickRange vis = f.arr->visibleTicks();
  CHECK(f.arr->originTick() > 0.0);
  const double centre = 0.5 * static_cast<double>(vis.start + vis.end);
  CHECK(std::abs(centre - 0.8 * len) < len * 0.05);
}

TEST_CASE("arrangement: the playhead is read only while playing and damages only its columns; follow pages") {
  Fixture f;
  f.d.advance(0.2);
  const uint64_t reads0 = f.arr->stats().playheadReads;
  const uint64_t frames0 = f.d.framesDrawn();
  f.d.advance(10.0);  // stopped: no reads, no frames, no timers
  CHECK(f.arr->stats().playheadReads == reads0);
  CHECK(f.d.framesDrawn() == frames0);
  CHECK(std::isinf(f.d.tree().nextWakeTime()));

  f.d.press("Space");
  REQUIRE(f.arr->playhead().has_value());
  f.d.advance(0.1);
  const uint64_t reads1 = f.arr->stats().playheadReads;
  CHECK(reads1 > reads0);
  // A move of a few pixels: the damage is the playhead's old and new columns (and the control bar's readout).
  const Ticks t1 = 2 * kBar;
  f.port.setPlayheadTick(t1);
  f.d.tree().update(f.d.now() + 0.15);
  const IRect lv = f.arr->lanesViewport();
  const IRect bar = f.d.rect("main/control-bar");
  for (const ClipRect& r : f.d.tree().damage().rects()) {
    const bool inBar = r.y1 <= bar.bottom();
    // T3.10: the column runs on through the pinned returns / master below the lanes.
    const int32_t columnBottom = f.arr->bottomRect().empty() ? lv.bottom() : f.arr->bottomRect().bottom();
    const bool narrowColumn = r.x1 - r.x0 <= 3 && r.y1 <= columnBottom;
    CHECK_MESSAGE((inBar || narrowColumn), r.x0 << "," << r.y0 << " to " << r.x1 << "," << r.y1);
  }
  CHECK(*f.arr->playhead() == t1);
  f.d.step();

  // Follow: the playhead leaving the view pages it (the playhead at the left edge).
  const Ticks far = f.arr->visibleTicks().end + 3 * kBar;
  f.port.setPlayheadTick(far);
  f.d.advance(0.3);
  CHECK(f.arr->originTick() == static_cast<double>(far));
  // Follow off (Ctrl+Shift+F): the view stays.
  f.d.press("Ctrl+Shift+F");
  CHECK_FALSE(f.arr->follow());
  const double o = f.arr->originTick();
  f.port.setPlayheadTick(far + 40 * kBar);
  f.d.advance(0.3);
  CHECK(f.arr->originTick() == o);

  f.d.press("Space");  // stop: no playhead, no more reads, idle again
  CHECK_FALSE(f.arr->playhead().has_value());
  f.d.advance(0.5);
  const uint64_t reads2 = f.arr->stats().playheadReads;
  const uint64_t frames2 = f.d.framesDrawn();
  f.d.advance(10.0);
  CHECK(f.arr->stats().playheadReads == reads2);
  CHECK(f.d.framesDrawn() == frames2);
}

// BR.E (bug 2026-11-19_20-29-18): zooming in with a ruler drag while playing used to fight follow — each time the
// playhead crossed the right edge follow paged (the playhead to the left edge), the drag's next move put its pressed tick
// back under the pointer, and the next read paged again: the view flipped between the two every frame. The user's view
// wins: no page while a gesture in the view runs, none after the user zoomed away from the playhead, and following
// resumes (at the user's zoom) once the playhead is in the user's view again.
TEST_CASE("arrangement (BR.E): follow never fights a zoom or scroll — the user's view wins, following resumes from it") {
  Fixture f;
  f.d.press("Space");
  REQUIRE(f.arr->follow());
  f.port.setPlayheadTick(kBar);
  f.d.advance(0.2);
  REQUIRE(f.arr->originTick() < static_cast<double>(kBar));
  const IRect ru = f.d.rect(kRuler);
  // A ruler drag (down = zoom in) around a tick left of the playhead, held while the transport plays on.
  const float px = f.arr->xOfTick(static_cast<double>(kBar / 4));
  const Vec2 p0{px, static_cast<float>(ru.y + 3)};
  f.d.down(p0);
  const double ppt0 = f.arr->pxPerTick();
  for (int i = 1; i <= 16; ++i) f.d.move({p0.x, p0.y + 25.0f * static_cast<float>(i)});
  REQUIRE(f.arr->pxPerTick() > 20.0 * ppt0);
  const double userOrigin = f.arr->originTick();
  const double userPpt = f.arr->pxPerTick();
  REQUIRE(f.arr->visibleTicks().end < kBar);  // zoomed in left of the playhead: it is off to the right
  for (int i = 1; i <= 10; ++i) {  // the playhead runs on; the pointer holds still, then moves a little
    const double before = f.arr->originTick();
    f.port.setPlayheadTick(kBar + i * kBar / 16);
    f.d.advance(0.05);
    CHECK(f.arr->originTick() == before);  // no page
    f.d.move({p0.x, p0.y + 400.0f + static_cast<float>(i % 2)});
    CHECK(std::abs(f.arr->originTick() - userOrigin) < static_cast<double>(kBar) / 64.0);
  }
  f.d.up({p0.x, p0.y + 401.0f});
  const double o1 = f.arr->originTick();
  // Released with the playhead out of the user's view: it stays the user's.
  f.port.setPlayheadTick(2 * kBar);
  f.d.advance(0.3);
  CHECK(f.arr->originTick() == o1);
  CHECK(f.arr->pxPerTick() == userPpt);
  // The user brings the playhead into view: follow resumes from there at the user's zoom.
  f.arr->setTimeView(static_cast<double>(2 * kBar) - 10.0 / f.arr->devicePxPerTick(), userPpt);
  f.d.advance(0.1);
  const Ticks past = f.arr->visibleTicks().end + kBar / 8;
  f.port.setPlayheadTick(past);
  f.d.advance(0.2);
  CHECK(f.arr->originTick() == static_cast<double>(past));
  CHECK(f.arr->pxPerTick() == userPpt);
  // A gesture that does not move the view (a press held on empty lane space) holds the page back until it ends.
  const double o2 = f.arr->originTick();
  const Vec2 hold = f.lanePoint(0.5f, 0.95f);
  f.d.down(hold);
  const Ticks next = f.arr->visibleTicks().end + kBar / 8;
  f.port.setPlayheadTick(next);
  f.d.advance(0.2);
  CHECK(f.arr->originTick() == o2);
  f.d.up(hold);
  f.d.advance(0.2);
  CHECK(f.arr->originTick() == static_cast<double>(next));
  f.d.press("Space");
}

TEST_CASE("arrangement: only visible clips emit geometry; previews rebuild only when the clip pointer changes") {
  Fixture f;
  REQUIRE(f.d.enableGpu().ok());
  f.d.tree().invalidateAll();
  f.d.step();
  const auto& st = f.arr->stats();
  const uint32_t painted = st.clipsPainted;
  CHECK(painted > 5);
  const uint64_t builds = st.previewBuilds;
  CHECK(builds > 0);
  // Repainting builds nothing new.
  f.d.tree().invalidateAll();
  f.d.step();
  CHECK(st.previewBuilds == builds);
  CHECK(st.clipsPainted == painted);
  // Count the clips that meet the visible window: exactly those were painted.
  const TickRange vis = f.arr->visibleTicks();
  uint32_t expected = 0;
  for (const ArrangementRow& r : f.arr->rows()) {
    if (r.group) continue;
    for (const doc::ClipSlot& s : r.track->clips)
      if (s.clip->start < vis.end + 1 && s.clip->start + s.clip->length > vis.start - 1) ++expected;
  }
  CHECK(painted == expected);
  // Scrolled far right (past the song): no clip is painted.
  f.arr->setTimeView(static_cast<double>(f.arr->songEnd() + 10 * kBar), f.arr->pxPerTick());
  f.d.step();
  CHECK(st.clipsPainted == 0);
  CHECK(st.previewBuilds == builds);
  f.arr->setTimeView(0.0, f.arr->pxPerTick());
  f.d.step();
  // Editing one clip's notes replaces that clip's pointer only: one preview rebuild.
  const ArrangementRow& bass = f.arr->rows()[1];
  const doc::ClipRef ref{bass.id, bass.track->clips[0].id};
  std::vector<doc::Note> one(1);
  one[0].start = 0;
  one[0].pitch = tuning::PitchId::fromDegree(24);
  auto e = doc::ops::addNotes(*f.ctx.doc(), f.ctx.store().ids(), ref, one);
  REQUIRE(e.ok());
  REQUIRE(f.ctx.store().dispatch(e->command).ok());
  f.d.step();
  CHECK(st.previewBuilds == builds + 1);
  // Undo restores the old clip pointer, whose preview is still cached (keyed by pointer): no rebuild.
  REQUIRE(f.ctx.undo());
  f.d.step();
  CHECK(st.previewBuilds == builds + 1);
  f.d.tree().invalidateAll();
  f.d.step();
  CHECK(st.previewBuilds == builds + 1);
}

TEST_CASE("arrangement: previews are built progressively, skipped while zooming, and the cache is bounded") {
  Fixture f(false, 2560, 1440);  // 16 rows × ~12 clips × 50 notes in view: more than one build budget
  constexpr int kTracksN = 16, kClipsN = 200, kNotesN = 50;
  views::test::buildLargeArrangement(f.ctx.store(), kTracksN, kClipsN, kNotesN);
  REQUIRE(f.d.enableGpu().ok());
  const auto& st = f.arr->stats();
  namespace am = arrangement_metrics;

  // Cold cache: the first paint builds at most one budget of notes (plus the clip that crosses it); the other clips
  // draw their bodies and are built over the next frames without painting; one repaint shows them all.
  f.d.tree().invalidateAll();
  f.d.step();
  CHECK(st.previewBuilds <= am::kPreviewBuildNotesPerPaint / kNotesN + 1);
  CHECK(st.previewsDeferred > 0);
  const uint64_t framesBefore = f.d.framesDrawn();
  int frames = 0;
  while (f.d.tree().needsFrame() && frames < 100) {
    f.d.advance(1.0 / 144.0);
    ++frames;
  }
  CHECK(frames > 1);
  CHECK(f.d.framesDrawn() - framesBefore == 1);  // build-only frames paint nothing; then one repaint
  CHECK(st.previewsDeferred == 0);
  // With a GPU the notes come from preview tiles (T3.8-fix1): every visible clip from its exact tile.
  CHECK(st.tilesDrawn > 0);
  CHECK(st.tilesMissing == 0);
  CHECK(st.tilesStale == 0);
  const uint32_t visibleNotes = st.noteRectsEmitted + st.tileNotes;
  CHECK(visibleNotes > 0);

  // Zooming out: while the zoom changes, clips denser than kZoomPreviewMinPxPerNote draw no notes directly (clips
  // that had a tile draw it stretched, the others only their bodies); after the settle time the tiles at the new
  // zoom are built and the lanes repaint with every preview.
  const Vec2 mid = f.lanePoint(0.5f, 0.5f);
  for (int i = 0; i < 8; ++i) f.arr->zoomAt(mid.x, 0.8);
  f.d.step();
  CHECK(f.arr->zooming());
  CHECK(st.previewsDeferred > 0);
  CHECK(st.tilesStale > 0);
  CHECK(st.noteRectsEmitted == 0);  // 50 notes in a bar of ~16 px: all dense
  f.d.advance(0.5);
  CHECK_FALSE(f.arr->zooming());
  CHECK(st.previewsDeferred == 0);
  CHECK(st.tilesMissing == 0);
  CHECK(st.tilesStale == 0);
  CHECK(st.noteRectsEmitted + st.tileNotes > visibleNotes);
  CHECK_FALSE(f.d.tree().needsFrame());  // idle again

  // The cache stays bounded while scrolling over the whole song (with a small limit to see the bound act).
  f.arr->setTimeView(0.0, am::kDefaultPxPerTick);
  f.d.advance(0.5);
  f.arr->setPreviewCacheLimit(2000);
  for (int i = 0; i < 2000; ++i) {
    f.arr->scrollByPx(40.0);
    f.d.advance(1.0 / 144.0);
  }
  CHECK(st.previewsEvicted > 0);
  CHECK(f.arr->previewCacheNotes() < static_cast<size_t>(kTracksN * kClipsN * kNotesN) / 4);
}

TEST_CASE("BR22.H arrangement (real dispatch): the zoom keys hold the play start in place, so out and in again ends at the song") {
  Fixture f;
  f.d.move(f.lanePoint(0.3f, 0.5f));
  f.arr->setTimeView(0.0, f.arr->pxPerTick());
  f.ctx.setStartMarker(2 * kBar);
  f.d.step();
  const auto x = [&] { return (static_cast<double>(2 * kBar) - f.arr->originTick()) * f.arr->devicePxPerTick(); };
  const double before = x();
  REQUIRE(before > 0.0);
  const double ppt = f.arr->pxPerTick();
  for (int i = 0; i < 3; ++i) f.d.press("=");
  CHECK(f.arr->pxPerTick() > ppt * 7.9);
  CHECK(x() == doctest::Approx(before).epsilon(0.01));
  for (int i = 0; i < 6; ++i) f.d.press("-");
  for (int i = 0; i < 9; ++i) f.d.press("=");
  const double w = f.arr->lanesViewport().w;
  CHECK(x() >= 0.0);
  CHECK(x() <= w);  // the play start is still on screen (it was hundreds of bars to the left)
}

TEST_CASE("BR22.L arrangement: an opened project fills the width with its content; a short or empty one has the default zoom") {
  const std::string dir = views::test::tempDir("fit_on_open"), small = views::test::tempDir("fit_on_open_short");
  {
    FakeTransport port;
    ViewContext ctx{port};
    doc::DocumentStore& st = ctx.store();
    REQUIRE(ctx.saveProjectAs(small).ok());
    const auto t = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Song");
    REQUIRE(t.ok());
    REQUIRE(st.dispatch(t->command).ok());
    for (const Ticks at : {Ticks{0}, 60 * kBar}) {
      const auto c = doc::ops::insertEmptyClip(*st.current(), st.ids(), t->tracks.at(0), at, at + 4 * kBar, "Clip");
      REQUIRE(c.ok());
      REQUIRE(st.dispatch(c->command).ok());
    }
    REQUIRE(ctx.saveProjectAs(dir).ok());
  }
  const auto fits = [](const ArrangementView& a) {
    const double end = (static_cast<double>(64 * kBar) - a.originTick()) * a.devicePxPerTick();
    CHECK(a.originTick() == 0.0);
    CHECK(end < static_cast<double>(a.lanesViewport().w));
    CHECK(end > 0.9 * static_cast<double>(a.lanesViewport().w));
  };
  const double kDefault = 96.0 / static_cast<double>(kBar);
  {  // Opened before the views are built (the app's start), and with the circuit opened first, the arrangement never shown.
    FakeTransport port;
    ViewContext ctx{port};
    REQUIRE(ctx.openProject(dir).ok());
    ctx.fitTimeWindow();  // (as ShellApp::create)
    TestDriver d(1280, 800);
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE(s.ok());
    d.tree().layoutNow();
    auto* arr = dynamic_cast<ArrangementView*>(d.find(kArr));
    REQUIRE(arr != nullptr);
    fits(*arr);
    d.resize(1700, 800);  // the window maximised: still the whole song, not more bars
    d.tree().layoutNow();
    fits(*arr);
    d.tree().setRoot(std::make_unique<Widget>());
  }
  Fixture f(false);
  CHECK(f.arr->pxPerTick() == doctest::Approx(kDefault));
  views::test::ScriptedDialogs dlg;
  f.ctx.setFileDialogs(&dlg);
  dlg.openPath = dir + "/project.pqd";
  CHECK(f.d.press("Ctrl+O") == KeyResult::Action);
  f.d.step();
  fits(*f.arr);
  dlg.openPath = small + "/project.pqd";
  CHECK(f.d.press("Ctrl+O") == KeyResult::Action);
  f.d.step();
  CHECK(f.arr->pxPerTick() == doctest::Approx(kDefault));
  CHECK(f.arr->originTick() == 0.0);
  f.ctx.setFileDialogs(nullptr);
}

TEST_CASE("arrangement: rows only paint where the clip region is (partial redraw)") {
  Fixture f;
  REQUIRE(f.d.enableGpu().ok());
  f.d.tree().invalidateAll();
  f.d.step();
  // A partial paint of a strip inside one row: the lanes paint only that row (and only its clips there).
  const IRect lane = f.arr->rowLaneRect(1);
  const IRect region{lane.x + 10, lane.y + 2, 50, 4};
  DrawList dl;
  dl.reset(f.d.tree().width(), f.d.tree().height());
  f.d.tree().paint(dl, f.d.resources(), f.d.now(), region);
  CHECK(f.arr->stats().rowsPainted == 1);
  CHECK(f.arr->stats().clipsPainted <= 1);
}

TEST_CASE("arrangement: an empty project shows empty lanes and keeps the shell's hotkeys working") {
  Fixture f(false);
  CHECK(f.arr->rows().empty());
  f.d.press("Space");
  CHECK(f.port.count(FakeTransport::Call::Play) == 1);
  CHECK(f.d.press("Z") == KeyResult::Action);
  CHECK(f.d.press("X") == KeyResult::Action);
}

TEST_CASE("arrangement: rebuilding the shell over the same context takes the actions over") {
  FakeTransport port;
  ViewContext ctx(port);
  for (int i = 0; i < 3; ++i) {
    TestDriver d(800, 600);
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE(s.ok());
    auto* arr = dynamic_cast<ArrangementView*>(d.find(kArr));
    REQUIRE(arr != nullptr);
    arr->setTimeView(0.0, 100.0 / kBar);
    d.press("=");
    CHECK(arr->pxPerTick() == doctest::Approx(200.0 / kBar));
    d.tree().setRoot(std::make_unique<Widget>());
  }
  // With no arrangement left, the actions are parked (disabled).
  const ActionIndex z = ctx.actions().find("arrangement.zoomToSelection");
  REQUIRE(z != kNoAction);
  CHECK_FALSE(ctx.actions().enabled(z));
}

namespace {

void checkGolden(const char* scene, const char* fixture) {
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize(scene, w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene(scene, views::test::fixtureDir(fixture), w, h, {}, o);
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const std::string path = std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + scene + ".png";
  auto ref = readPng(path);
  if (!ref) (void)writePng(std::string(scene) + ".actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden(scene, *img, *ref, true, &d));
  MESSAGE(std::string(scene) << ": " << pq::ui::test::describe(d));
}

}  // namespace

TEST_CASE("render: arrangement-basic over tests/views/fixtures/arrangement matches the golden image") {
  checkGolden("arrangement-basic", "arrangement");
}

TEST_CASE("render: arrangement-zoomed-out over tests/views/fixtures/arrangement matches the golden image") {
  checkGolden("arrangement-zoomed-out", "arrangement");
}

// SW.6 (SW-A-30): a clip-content edit (a roll live-drag frame, a clip trim, a fade drag) keeps the rows: the view
// repoints the edited tracks' rows instead of rebuilding every row and re-syncing every header. Timed at 256 tracks.
TEST_CASE("arrangement (SW.6): a clip-content edit at 256 tracks repoints the rows instead of rebuilding them" *
          doctest::test_suite("perf")) {
  Fixture f(false, 1920, 1080);
  constexpr int kTracksN = 256;
  views::test::buildLargeArrangement(f.ctx.store(), kTracksN, 8, 16);
  f.d.tree().layoutNow();
  f.d.step();
  doc::ClipRef ref{};
  int seen = 0;
  doc::forEachTrack(*f.ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
    if (seen++ == 3) ref = {t.id, t.clips[1].id};
  });
  REQUIRE(ref.clip.value != 0);
  const uint64_t rebuilds = f.arr->stats().rowRebuilds;
  std::vector<double> us, dispatchUs;
  for (int i = 0; i < 60; ++i) {
    const Ticks len = (i % 2 == 0) ? kTicksPerWhole - kTicksPerWhole / 16 : kTicksPerWhole;
    const auto t0 = std::chrono::steady_clock::now();
    REQUIRE(f.ctx.store().dispatch(doc::SetClipBounds{ref, 2 * kTicksPerWhole, len, 0}).ok());
    const auto t1 = std::chrono::steady_clock::now();
    f.d.step();
    us.push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count());
    dispatchUs.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
  }
  std::sort(us.begin(), us.end());
  std::sort(dispatchUs.begin(), dispatchUs.end());
  MESSAGE("clip-content edit + frame at " << kTracksN << " tracks: median " << us[us.size() / 2] << " us (dispatch and "
                                          << "the views' notifications " << dispatchUs[dispatchUs.size() / 2] << " us), p90 "
                                          << us[us.size() * 9 / 10] << " us; row rebuilds " << f.arr->stats().rowRebuilds - rebuilds);
  CHECK(f.arr->stats().rowRebuilds == rebuilds);
  CHECK(us[us.size() / 2] < 2000.0);  // (51 ms before SW.6: the Device view's ring scan, then the row rebuild)
  // SW-A-34: the same edits with every clip selected (2048): the selection re-finds its clips per change; and Select
  // All itself (a track already selected: the Device view shows its chain before, not because of Select All).
  f.ctx.setSelectedTrack(f.arr->rows()[0].id);  // (Select All selects the first row's track)
  f.d.step();
  const auto s0 = std::chrono::steady_clock::now();
  f.arr->selectAll();
  const double selectMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - s0).count();
  REQUIRE(f.arr->selection().clips.size() == static_cast<size_t>(kTracksN) * 8);
  f.d.step();
  std::vector<double> sel;
  for (int i = 0; i < 30; ++i) {
    const Ticks len = (i % 2 == 0) ? kTicksPerWhole - kTicksPerWhole / 16 : kTicksPerWhole;
    const auto t0 = std::chrono::steady_clock::now();
    REQUIRE(f.ctx.store().dispatch(doc::SetClipBounds{ref, 2 * kTicksPerWhole, len, 0}).ok());
    f.d.step();
    sel.push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count());
  }
  std::sort(sel.begin(), sel.end());
  MESSAGE("with 2048 clips selected: Select All " << selectMs << " ms; clip edit + frame median " << sel[sel.size() / 2] << " us");
  CHECK(f.arr->selection().clips.size() == static_cast<size_t>(kTracksN) * 8);
}

TEST_CASE("arrangement (SW.6): a clip edit repoints the rows (the clip is drawn at its new size); a new track rebuilds them") {
  Fixture f(false, 1280, 800);
  views::test::buildLargeArrangement(f.ctx.store(), 6, 4, 8);
  f.d.tree().layoutNow();
  f.d.step();
  doc::ClipRef ref{};
  int seen = 0;
  doc::forEachTrack(*f.ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
    if (seen++ == 2) ref = {t.id, t.clips[0].id};
  });
  const IRect before = f.arr->clipRect(ref);
  REQUIRE(before.w > 0);
  const uint64_t rebuilds = f.arr->stats().rowRebuilds, repoints = f.arr->stats().rowRepoints;
  REQUIRE(f.ctx.store().dispatch(doc::SetClipBounds{ref, 0, kTicksPerWhole / 2, 0}).ok());
  f.d.step();
  CHECK(f.arr->stats().rowRebuilds == rebuilds);
  CHECK(f.arr->stats().rowRepoints == repoints + 1);
  const IRect after = f.arr->clipRect(ref);
  CHECK(after.w < before.w * 3 / 4);
  CHECK(f.arr->rows()[2].track == doc::findTrackPtr(*f.ctx.doc(), ref.track));  // the row points at the new node
  // A structural change (a track added) still rebuilds the rows.
  views::test::buildLargeArrangement(f.ctx.store(), 1, 1, 1);
  f.d.step();
  CHECK(f.arr->stats().rowRebuilds > rebuilds);
}

// AQ.21 (audit views-timeline-7): each frame of a note's drag painted every lane and the overview again.
TEST_CASE("arrangement (AQ.21): an edit of a clip's notes repaints its row alone; one of its place the overview too") {
  Fixture f(false, 1280, 800);
  views::test::buildLargeArrangement(f.ctx.store(), 6, 4, 8);
  f.d.tree().layoutNow();
  for (int i = 0; i < 4; ++i) f.d.step();  // (the clips' pictures get built)
  doc::ClipRef ref{};
  doc::Note note;
  int seen = 0;
  doc::forEachTrack(*f.ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
    if (seen++ != 2) return;
    ref = {t.id, t.clips[0].id};
    note = *t.clips[0].clip->notes.begin();
  });
  REQUIRE(f.arr->rows()[2].id == ref.track);
  const IRect lv = f.arr->lanesViewport();
  const IRect clip = f.arr->clipRect(ref);
  const int32_t rowH = f.arr->rows()[2].h;
  const IRect overview = f.d.rect(std::string(kArr) + "/overview");
  REQUIRE(overview.h > 0);
  auto damaged = [&](const IRect& a) {
    if (f.d.tree().damage().full()) return true;
    for (const ClipRect& r : f.d.tree().damage().rects())
      if (static_cast<int32_t>(r.x0) < a.right() && static_cast<int32_t>(r.x1) > a.x && static_cast<int32_t>(r.y0) < a.bottom() &&
          static_cast<int32_t>(r.y1) > a.y)
        return true;
    return false;
  };
  auto rowAt = [&](int32_t rows) { return IRect{lv.x, clip.y + rows * rowH + 4, lv.w, rowH - 8}; };
  f.d.tree().damage().clear();
  REQUIRE(f.ctx.store().dispatch(pq::test_notes::resizeNote(ref, note, std::max<Ticks>(1, note.length / 2))).ok());
  CHECK(damaged(rowAt(0)));
  CHECK_FALSE(damaged(rowAt(-1)));
  CHECK_FALSE(damaged(rowAt(1)));
  CHECK_FALSE(damaged(overview));
  f.d.step();
  f.d.tree().damage().clear();
  REQUIRE(f.ctx.store().dispatch(doc::SetClipBounds{ref, 0, kTicksPerWhole / 2, 0}).ok());
  CHECK(damaged(rowAt(0)));
  CHECK_FALSE(damaged(rowAt(-1)));
  CHECK(damaged(overview));
  f.d.step();
}

namespace {

bool lanesDamaged(Fixture& f) {
  const IRect lv = f.arr->lanesViewport();
  const Damage& d = f.d.tree().damage();
  if (d.full()) return true;
  for (const ClipRect& r : d.rects())
    if (static_cast<int32_t>(r.x0) < lv.right() && static_cast<int32_t>(r.x1) > lv.x && static_cast<int32_t>(r.y0) < lv.bottom() &&
        static_cast<int32_t>(r.y1) > lv.y)
      return true;
  return false;
}

}  // namespace

TEST_CASE("OPT B2: a step of a device's knob, its undo and a commit rebuild no rows and paints no lanes; the rows have the new tracks") {
  Fixture f(false, 1280, 800);
  views::test::buildLargeArrangement(f.ctx.store(), 6, 4, 8);
  doc::DocumentStore& st = f.ctx.store();
  const auto made = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Effects");
  test_blocks::dispatchEdit(st, made);
  const doc::TrackId track = made->tracks.at(0);
  const doc::DeviceId group = test_blocks::addModule(st, track, "utility");
  const doc::DeviceId gain = test_blocks::member(*st.current(), group, "Gain");
  REQUIRE(gain.valid());
  f.d.tree().layoutNow();
  for (int i = 0; i < 4; ++i) f.d.step();
  const uint64_t rebuilds = f.arr->stats().rowRebuilds;
  auto fresh = [&] {
    for (const ArrangementRow& r : f.arr->rows()) CHECK(r.track == doc::findTrackPtr(*f.ctx.doc(), r.id));
    CHECK(f.arr->stats().rowRebuilds == rebuilds);
    CHECK_FALSE(lanesDamaged(f));
  };
  f.d.tree().damage().clear();
  REQUIRE(st.beginGesture("Gain").ok());
  for (int i = 1; i <= 5; ++i) {
    REQUIRE(st.dispatch(doc::SetDeviceParam{gain, std::string(doc::kValueParam), 0.1 * i}).ok());
    fresh();
  }
  REQUIRE(st.commitGesture().ok());
  fresh();
  REQUIRE(f.ctx.undo());
  fresh();
  // As a fader's step always did.
  REQUIRE(st.dispatch(doc::SetTrackVolume{track, -3.0f}).ok());
  fresh();
  // What does show in the lanes still paints them.
  REQUIRE(st.dispatch(doc::SetTrackMute{track, true}).ok());
  CHECK(f.arr->stats().rowRebuilds > rebuilds);
  CHECK(lanesDamaged(f));
}

TEST_CASE("OPT B1: an edit of a module's data (a drawing, a setting of a scope) rebuilds no rows and paints no lanes") {
  Fixture f(false, 1280, 800);
  views::test::buildLargeArrangement(f.ctx.store(), 6, 4, 8);
  doc::DocumentStore& st = f.ctx.store();
  const auto made = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Scopes");
  test_blocks::dispatchEdit(st, made);
  const auto e = doc::ops::addMetaDevice(*st.current(), st.ids(), made->tracks.at(0), "oscilloscope");
  test_blocks::dispatchEdit(st, e);
  const doc::DeviceId scope = e->devices.at(0);
  const auto data = [](double cycles) {
    return std::make_shared<const meta::DataValue>(meta::DataValue::record({{"cyc", meta::DataValue::num(cycles)}}));
  };
  test_blocks::dispatchEdit(st, doc::ops::setMetaData(*st.current(), scope, "", "oscilloscope", data(2.0)));
  f.d.tree().layoutNow();
  for (int i = 0; i < 4; ++i) f.d.step();
  const uint64_t rebuilds = f.arr->stats().rowRebuilds;
  bool dataOnly = false;
  auto sub = f.ctx.subscribe([&](const doc::StoreEvent& ev) { dataOnly = ev.changes.metaDataOnly(); });
  f.d.tree().damage().clear();
  for (const double cycles : {3.0, 4.0}) {
    REQUIRE(st.dispatch(doc::SetMetaData{scope, "", data(cycles)}).ok());
    CHECK(dataOnly);
    CHECK(f.arr->stats().rowRebuilds == rebuilds);
    CHECK_FALSE(lanesDamaged(f));
    for (const ArrangementRow& r : f.arr->rows()) CHECK(r.track == doc::findTrackPtr(*f.ctx.doc(), r.id));
  }
}

// The way it was: each run looked for the one above it among all blocks made so far.
TEST_CASE("OPT B5: the song overview's blocks draw every pixel once, in its colour; a run as the one above it makes no new block") {
  using arrangement::OverviewBlock;
  constexpr int32_t w = 97, h = 15;
  std::vector<OverviewBlock> blocks;
  std::vector<size_t> above, runs;
  uint32_t seed = 7;
  for (int round = 0; round < 20; ++round) {
    std::vector<Rgba> cells(static_cast<size_t>(w) * static_cast<size_t>(h), 0);
    for (int32_t y = 0; y < h; ++y)
      for (int32_t x = 0; x < w; ++x) {
        const size_t at = static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x);
        seed = seed * 1664525u + 1013904223u;
        const uint32_t dice = seed >> 24;
        // Mostly as above or as the left one: tall bands and long runs, with a few edges.
        if (y > 0 && dice < 200) cells[at] = cells[at - static_cast<size_t>(w)];
        else if (x > 0 && dice < 235) cells[at] = cells[at - 1];
        else cells[at] = static_cast<Rgba>(dice % 4);
      }
    arrangement::overviewBlocks(cells, w, blocks, above, runs);
    std::vector<Rgba> drawn(cells.size(), 0);
    size_t twice = 0, split = 0;
    for (const OverviewBlock& b : blocks)
      for (int32_t y = b.y0; y < b.y1; ++y)
        for (int32_t x = b.x0; x < b.x1; ++x) {
          Rgba& c = drawn[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)];
          if (c != 0) ++twice;
          c = b.col;
        }
    for (const OverviewBlock& b : blocks)
      for (const OverviewBlock& o : blocks)
        if (o.y1 == b.y0 && o.x0 == b.x0 && o.x1 == b.x1 && o.col == b.col) ++split;  // (could have been one)
    CHECK(twice == 0);
    CHECK(split == 0);
    CHECK(drawn == cells);
  }
  // Two bands beside each other, the right one a pixel longer from its second row on: three blocks (the old search gave the
  // left band a second one, as it ended at the first block that was over).
  const std::vector<Rgba> two = {1, 1, 0, 2, 0,  //
                                 1, 1, 0, 2, 2,  //
                                 1, 1, 0, 2, 2};
  arrangement::overviewBlocks(two, 5, blocks, above, runs);
  CHECK(blocks.size() == 3);
}
