// AU.6: a drag past the visible part scrolls the view along, and a view that scrolls or zooms during a drag (the edge, the
// wheel) keeps what is dragged under the pointer: clips, time selections, breakpoints and notes, through real pointer events.
// The mechanism itself (ui::Widget::dragScrolls, UiTree::contentMoved): tests/ui/test_drag.cpp.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <vector>

#include "piano_roll_fix.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/arrangement/automation.h"

using namespace roll_fix;

namespace {

constexpr Ticks kBar = kTicksPerWhole;

struct Arr {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1280, 620};
  std::unique_ptr<Shell> shell;
  ArrangementView* arr = nullptr;
  Arr() {
    REQUIRE(ctx.openProject(views::test::fixtureDir("arrangement")).ok());
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    arr = dynamic_cast<ArrangementView*>(d.find("main/body/top/track-area/arrangement"));
    REQUIRE(arr != nullptr);
    d.tree().layoutNow();
    arr->setTimeView(0.0, 60.0 / static_cast<double>(kBar));
    d.step();
  }
  ~Arr() { d.tree().setRoot(std::make_unique<Widget>()); }

  const doc::Track& bass() const {
    const doc::Track* found = nullptr;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      if (t.name == "Bass") found = &t;
    });
    REQUIRE(found != nullptr);
    return *found;
  }
  const doc::ClipSlot& clip(doc::ClipId id) const {
    const int32_t i = doc::findClipIndex(bass(), id);
    REQUIRE(i >= 0);
    return bass().clips[static_cast<size_t>(i)];
  }
  size_t history() const { return ctx.store().history().cursor(); }
  IRect lane(int32_t row) {
    d.tree().layoutNow();
    return arr->rowLaneRect(row);
  }
  float x(Ticks t) const { return arr->xOfTick(static_cast<double>(t)) + 0.5f; }
  double tick(float at) const { return arr->tickAtX(at); }
  void grab(Vec2 p) {
    d.move(p);
    d.down(p);
  }
  void go(Vec2 from, Vec2 to, int steps = 6) {
    for (int i = 1; i <= steps; ++i) {
      const float u = static_cast<float>(i) / static_cast<float>(steps);
      d.move({from.x + (to.x - from.x) * u, from.y + (to.y - from.y) * u});
      d.step();
    }
  }
};

constexpr int32_t kBassRow = 1;

}  // namespace

TEST_CASE("drag scroll (AU.6, real dispatch): a clip held at the lanes' edge scrolls them and stays under the pointer; no frames while it rests elsewhere") {
  Arr f;
  const doc::ClipId id = f.bass().clips[1].id;  // bars 5 to 8
  REQUIRE(f.clip(id).start() == 4 * kBar);
  const IRect lv = f.arr->lanesViewport();
  const Vec2 press{f.x(5 * kBar), static_cast<float>(f.lane(kBassRow).y + 7)};
  const doc::Snapshot before = f.ctx.doc();
  const size_t h = f.history();
  f.grab(press);
  // In the middle: a drag, and nothing to draw while the pointer rests.
  const Vec2 middle{press.x + 60.0f, press.y};
  f.go(press, middle);
  CHECK(f.arr->dragging());
  CHECK_FALSE(f.d.tree().needsFrame());
  f.d.advance(0.3);
  CHECK(f.arr->originTick() == 0.0);
  // At the right edge.
  const Vec2 edge{static_cast<float>(lv.right() - 4), press.y};
  f.go(middle, edge);
  CHECK(f.d.tree().needsFrame());
  f.d.advance(1.0);
  const double origin = f.arr->originTick();
  CHECK(origin > 5.0 * static_cast<double>(kBar));  // about 750 px in a second
  CHECK(f.ctx.doc() == before);
  f.d.up(edge);
  CHECK(f.history() == h + 1);
  const Ticks landed = f.clip(id).start();
  CHECK(std::fabs(static_cast<double>(landed + kBar) - f.tick(edge.x)) < 0.5 * static_cast<double>(kBar));
  // Let go: it is over.
  f.d.step();
  CHECK_FALSE(f.d.tree().needsFrame());
  f.d.advance(0.3);
  CHECK(f.arr->originTick() == origin);
  REQUIRE(f.ctx.undo());
  CHECK(f.clip(id).start() == 4 * kBar);
  REQUIRE(f.ctx.redo());
  CHECK(f.clip(id).start() == landed);
}

TEST_CASE("drag scroll (AU.6, real dispatch): the wheel during a clip drag, and just before the release, moves the clip along; a press beside the edge scrolls nothing") {
  Arr f;
  const doc::ClipId id = f.bass().clips[1].id;
  const Vec2 press{f.x(5 * kBar), static_cast<float>(f.lane(kBassRow).y + 7)};
  const Vec2 to{press.x + 40.0f, press.y};
  const size_t h = f.history();
  f.grab(press);
  f.go(press, to);
  REQUIRE(f.d.wheel(to, -3.0f, 0.0f, mod::kShift));  // later
  REQUIRE(f.arr->originTick() > 0.0);
  f.d.up(to);  // no move, no frame in between
  CHECK(f.history() == h + 1);
  CHECK(std::fabs(static_cast<double>(f.clip(id).start() + kBar) - f.tick(to.x)) < 0.5 * static_cast<double>(kBar));
  REQUIRE(f.ctx.undo());
  // Zoomed: the same.
  f.arr->setTimeView(0.0, 60.0 / static_cast<double>(kBar));
  f.d.step();
  f.grab(press);
  f.go(press, to);
  REQUIRE(f.d.wheel(to, 2.0f, 0.0f, mod::kCtrl));
  f.d.move({to.x + 1.0f, to.y});
  f.d.up({to.x + 1.0f, to.y});
  CHECK(std::fabs(static_cast<double>(f.clip(id).start() + kBar) - f.tick(to.x)) < 0.5 * static_cast<double>(kBar));
  REQUIRE(f.ctx.undo());

  // A clip pressed 6 px from the right edge and moved by a few px: the view stays.
  const IRect lv = f.arr->lanesViewport();
  f.arr->setTimeView(0.0, static_cast<double>(lv.w - 6) / static_cast<double>(5 * kBar));
  f.d.step();
  const Vec2 near{f.x(5 * kBar), static_cast<float>(f.lane(kBassRow).y + 7)};
  REQUIRE(near.x > static_cast<float>(lv.right() - 24));
  f.grab(near);
  f.go(near, {near.x - 6.0f, near.y});
  REQUIRE(f.arr->dragging());
  f.d.advance(0.5);
  CHECK(f.arr->originTick() == 0.0);
  f.d.press("Escape");
  f.d.up({near.x - 6.0f, near.y});
}

TEST_CASE("drag scroll (AU.6, real dispatch): a clip's edge and a time selection go on past the visible part, the selection through the tracks too") {
  Arr f;
  const doc::ClipSlot& last = f.bass().clips.back();  // bars 13 to 16
  const doc::ClipId id = last.id;
  const Ticks start = last.start(), end = last.end();
  const IRect lv = f.arr->lanesViewport();
  f.arr->setTimeView(static_cast<double>(end) - 0.5 * static_cast<double>(lv.w) / f.arr->devicePxPerTick(), f.arr->pxPerTick());
  f.d.step();
  const double origin = f.arr->originTick();
  const Vec2 grip{f.x(end) - 3.0f, static_cast<float>(f.lane(kBassRow).y + 7)}, edge{static_cast<float>(lv.right() - 4), grip.y};
  size_t h = f.history();
  f.grab(grip);
  f.go(grip, edge);
  f.d.advance(0.5);
  CHECK(f.arr->originTick() > origin);
  f.d.up(edge);
  CHECK(f.history() == h + 1);
  CHECK(f.clip(id).start() == start);
  CHECK(std::fabs(static_cast<double>(f.clip(id).end()) - f.tick(edge.x)) < 0.5 * static_cast<double>(kBar));
  REQUIRE(f.ctx.undo());
  CHECK(f.clip(id).end() == end);
  REQUIRE(f.ctx.redo());
  REQUIRE(f.ctx.undo());

  // A time selection from the first lane down and to the right.
  f.arr->setTimeView(0.0, 60.0 / static_cast<double>(kBar));
  f.d.step();
  const Vec2 from{f.x(2 * kBar), static_cast<float>(f.lane(0).bottom() - 8)};
  const Vec2 corner{static_cast<float>(lv.right() - 4), static_cast<float>(lv.bottom() - 4)};
  h = f.history();
  f.grab(from);
  f.go(from, corner);
  f.d.advance(3.0);
  CHECK(f.arr->scrollY() > 0);
  CHECK(f.arr->originTick() > 0.0);
  f.d.up(corner);
  const ArrangementView::Selection& sel = f.arr->selection();
  REQUIRE(sel.range);
  CHECK(sel.time->start == 2 * kBar);
  CHECK(std::fabs(static_cast<double>(sel.time->end) - f.tick(corner.x)) < 0.5 * static_cast<double>(kBar));
  REQUIRE_FALSE(f.arr->rows().empty());
  CHECK(std::find(sel.tracks.begin(), sel.tracks.end(), f.arr->rows()[0].id) != sel.tracks.end());
  CHECK(std::find(sel.tracks.begin(), sel.tracks.end(), f.arr->rows().back().id) != sel.tracks.end());
  CHECK(f.history() == h);
}

TEST_CASE("drag scroll (AU.6, real dispatch): a breakpoint goes on past the visible part, and stays under the pointer when its lane scrolls") {
  Arr f;
  const doc::TrackId bass = f.bass().id;
  ArrangementAutomation& au = f.arr->automation();
  au.showLanes(bass, true);
  f.d.tree().layoutNow();
  f.d.step();
  const doc::ParamRef volume = doc::ParamRef::track(doc::ParamKind::TrackVolume, bass);
  const auto points = [&] {
    std::vector<doc::Breakpoint> out;
    if (const auto b = au.band(bass, volume, false); b && b->lane) out.assign(b->lane->points.begin(), b->lane->points.end());
    return out;
  };
  REQUIRE(points().empty());
  auto band = au.band(bass, volume, false);
  REQUIRE(band.has_value());
  const Vec2 press{f.x(4 * kBar), au.yOfValue(*band, f.bass().mixer.volumeDb)};
  const Vec2 edge{static_cast<float>(f.arr->lanesViewport().right() - 4), press.y + 10.0f};
  size_t h = f.history();
  f.grab(press);
  f.go(press, edge);
  f.d.advance(0.5);
  CHECK(f.arr->originTick() > 0.0);
  f.d.up(edge);
  CHECK(f.history() == h + 1);
  REQUIRE(points().size() == 1);
  CHECK(std::fabs(static_cast<double>(points()[0].tick) - f.tick(edge.x)) < 0.5 * static_cast<double>(kBar));
  REQUIRE(f.ctx.undo());
  CHECK(points().empty());
  REQUIRE(f.ctx.redo());
  REQUIRE(points().size() == 1);
  // The tracks scroll under a drag of it: its value stays the pointer's. (First into view: the grid is whole 3/4 bars there,
  // so it snapped to a line past the right edge, under the track headers.)
  f.arr->setTimeView(static_cast<double>(points()[0].tick - 5 * kBar), f.arr->pxPerTick());
  f.d.step();
  band = au.band(bass, volume, false);
  REQUIRE(band.has_value());
  const double value = points()[0].value;
  const Vec2 at{f.x(points()[0].tick), au.yOfValue(*band, points()[0].value)};
  const Vec2 up{at.x, at.y - 8.0f};
  const int32_t y0 = f.arr->scrollY();
  REQUIRE(f.arr->lanesViewport().contains(at));
  h = f.history();
  f.grab(at);
  REQUIRE(au.dragging());
  f.go(at, up);
  REQUIRE(f.d.wheel(up, -0.25f));  // 12 px
  f.d.step();
  const int32_t moved = f.arr->scrollY() - y0;
  REQUIRE(moved > 0);
  f.d.up(up);
  CHECK(f.history() == h + 1);
  band = au.band(bass, volume, false);
  REQUIRE(band.has_value());
  REQUIRE(points().size() == 1);
  CHECK(std::fabs(au.yOfValue(*band, points()[0].value) - up.y) < 1.5f);
  const double dragged = points()[0].value;
  REQUIRE(f.ctx.undo());
  REQUIRE(points().size() == 1);
  CHECK(points()[0].value == value);
  REQUIRE(f.ctx.redo());
  REQUIRE(points().size() == 1);
  CHECK(points()[0].value == dragged);
}

TEST_CASE("drag scroll (AU.6, real dispatch): notes and a selection band go on past the visible part of the piano roll, in time and through the rows") {
  Roll u;
  const std::vector<doc::NoteId> ids = u.addNotes({Roll::plain(kQ, kQ, 6), Roll::plain(9 * kQ, kQ, 6)});
  u.view->setZoom(240.0 / static_cast<double>(kQ), 0.0);
  u.view->scrollToTick(0.0);
  u.d.step();
  const IRect a = u.d.rect("main/body/bottom/detail/clip/clip-view/notes");
  const auto tickAt = [&](float x) {
    const double x0 = u.view->xOfTick(0.0), x1 = u.view->xOfTick(static_cast<double>(kQ));
    return (static_cast<double>(x) - x0) / (x1 - x0) * static_cast<double>(kQ);
  };
  const auto go = [&](Vec2 from, Vec2 to) {
    for (int i = 1; i <= 6; ++i) {
      const float t = static_cast<float>(i) / 6.0f;
      u.d.move({from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t});
      u.d.step();
    }
  };
  const Vec2 press = u.at(1.5 * static_cast<double>(kQ), 6);
  const Vec2 edge{static_cast<float>(a.right() - 4), press.y};
  size_t h = u.history();
  u.d.move(press);
  u.d.down(press);
  go(press, {press.x + 80.0f, press.y});
  CHECK_FALSE(u.d.tree().needsFrame());
  CHECK(u.view->scrollTick() == doctest::Approx(0.0));
  go({press.x + 80.0f, press.y}, edge);
  CHECK(u.d.tree().needsFrame());
  u.d.advance(0.5);
  CHECK(u.view->scrollTick() > static_cast<double>(kQ));
  u.d.up(edge);
  CHECK(u.history() == h + 1);
  const Ticks landed = u.note(ids[0]).start;
  CHECK(std::fabs(static_cast<double>(landed) + 0.5 * static_cast<double>(kQ) - tickAt(edge.x)) <= 0.51 * static_cast<double>(kQ));
  CHECK(u.note(ids[0]).pitch == PitchId::fromDegree(6, 0));
  REQUIRE(u.ctx.undo());
  CHECK(u.note(ids[0]).start == kQ);
  REQUIRE(u.ctx.redo());
  CHECK(u.note(ids[0]).start == landed);
  REQUIRE(u.ctx.undo());

  // Down past the lowest row shown.
  u.view->scrollToTick(0.0);
  u.d.step();
  const Vec2 grip = u.at(1.5 * static_cast<double>(kQ), 6), bottom{grip.x, static_cast<float>(a.bottom() - 4)};
  const float y6 = u.view->yOfDegree(6);
  h = u.history();
  u.d.move(grip);
  u.d.down(grip);
  go(grip, bottom);
  u.d.advance(0.3);
  CHECK(u.view->yOfDegree(6) < y6 - kRow);
  u.d.up(bottom);
  CHECK(u.history() == h + 1);
  CHECK(u.note(ids[0]).start == kQ);
  const PitchId low = u.note(ids[0]).pitch;
  REQUIRE(low.kind() == tuning::PitchKind::Degree);
  CHECK(std::fabs(u.view->yOfDegree(low.degree() + 12 * low.equave()) - bottom.y) <= kRow);
  REQUIRE(u.ctx.undo());
  u.view->centreOnDegree(6);
  u.d.step();

  // The wheel under a drag, then the release at once.
  const Vec2 g2 = u.at(1.5 * static_cast<double>(kQ), 6), to{g2.x + 60.0f, g2.y};
  u.d.move(g2);
  u.d.down(g2);
  go(g2, to);
  REQUIRE(u.d.wheel(to, -4.0f, 0.0f, mod::kShift));
  REQUIRE(u.view->scrollTick() > 0.0);
  u.d.up(to);
  CHECK(std::fabs(static_cast<double>(u.note(ids[0]).start) + 0.5 * static_cast<double>(kQ) - tickAt(to.x)) <= 0.51 * static_cast<double>(kQ));
  REQUIRE(u.ctx.undo());

  // A selection band from before the first note reaches the note at beat 10, out of view at the press; the first stays in.
  u.view->scrollToTick(0.0);
  u.d.step();
  const Vec2 from{u.view->xOfTick(0.5 * static_cast<double>(kQ)), u.view->yOfDegree(9)};
  const Vec2 far{static_cast<float>(a.right() - 4), u.view->yOfDegree(3)};
  u.d.move(from);
  u.d.down(from);
  go(from, far);
  CHECK(u.view->selection().size() == 1);
  u.d.advance(3.0);
  CHECK(u.view->selection().size() == 2);
  u.d.up(far);
  CHECK(u.view->selection().size() == 2);
}
