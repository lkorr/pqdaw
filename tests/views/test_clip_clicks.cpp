// BR25.D (ticket 2026-12-23_23-31-30: "half the time I'm trying to click on this one MIDI bounce thing, [the marker] isn't
// moving to the nearest division, it's just staying stuck"): a click on a clip puts the marker at the division nearest the
// pointer, wherever on the clip it lands (on the title strip: at the clip's start) and however quickly it follows the last
// one. The clicks go through the window's dispatch on a raster over the clips' ends, their middles and every height, counted
// the way SDL counts quick ones (1, 2, 3 … : the second used to open the clip and leave the marker behind, and the fade and
// gain handles took any). A press that slipped but moved nothing is a click too; a drag that did something is none.

#include <doctest/doctest.h>

#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "pq/core/grid.h"
#include "pq/document/commands.h"
#include "pq/document/edit_clips.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/fake_transport.h"
#include "pq/views/shell/shell.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

constexpr Ticks kBar = kTicksPerWhole;
constexpr double kPxPerBar = 200.0;
constexpr Ticks kElsewhere = 40 * kBar + 777;  // on no division, far from every clip

struct Fixture {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1280, 900};
  std::unique_ptr<Shell> shell;
  ArrangementView* arr = nullptr;
  explicit Fixture(bool sampleWindow = true) {
    REQUIRE(ctx.openProject(views::test::fixtureDir("audio")).ok());
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    arr = dynamic_cast<ArrangementView*>(d.find("main/body/top/track-area/arrangement"));
    REQUIRE(arr != nullptr);
    ViewPrefs p = ctx.viewPrefs();
    p.sampleWindow = sampleWindow;
    p.clipWindowPlaced = true;  // below the rows, where the user of the ticket had it
    p.clipWindowX = 40.0f, p.clipWindowY = 560.0f, p.clipWindowW = 700.0f, p.clipWindowH = 320.0f;
    ctx.setViewPrefs(p);
    arr->setTimeView(-0.2 * static_cast<double>(kBar), kPxPerBar / static_cast<double>(kBar));
    d.tree().layoutNow();
    d.step();
  }
  ~Fixture() { d.tree().setRoot(std::make_unique<Widget>()); }

  const doc::Track& track(std::string_view name) const {
    const doc::Track* found = nullptr;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      if (found == nullptr && t.name == name) found = &t;
    });
    REQUIRE_MESSAGE(found != nullptr, std::string(name));
    return *found;
  }
  doc::ClipRef clip(std::string_view name, size_t i) const { return {track(name).id, track(name).clips.at(i).id}; }
  const doc::ClipSlot& slot(const doc::ClipRef& r) const {
    const doc::Track* t = doc::findTrackPtr(*ctx.doc(), r.track);
    REQUIRE(t != nullptr);
    const int32_t i = doc::findClipIndex(*t, r.clip);
    REQUIRE(i >= 0);
    return t->clips[static_cast<size_t>(i)];
  }
  size_t history() const { return ctx.store().history().cursor(); }
  Ticks division(float x) const {
    const Grid g(ctx.grid(), ctx.doc()->timeline->sigMap, kPxPerBar / static_cast<double>(kBar));
    return std::max<Ticks>(0, g.snap(static_cast<Ticks>(std::llround(arr->tickAtX(x)))));
  }
  void press(Vec2 p, int count) {
    d.move(p);
    d.down(p, PointerButton::Left, mod::kNone, static_cast<uint8_t>(count));
  }
  void click(Vec2 p, int count) {
    press(p, count);
    d.up(p, PointerButton::Left, mod::kNone, static_cast<uint8_t>(count));
  }
};

// One click per point of a raster over the clip's columns [x0, x1) at every height of its row; each the `count`th of a quick
// series (0: 1, 2, 3, 1 …). A line of the map per height: '.' the nearest division, 's' the clip's start (the title), 'X' the
// marker stayed, 'o' it went somewhere else, 'c' the clip is not the one selected, 'i' no insert marker there, 'E' edited.
int wrongOver(Fixture& f, const doc::ClipRef& ref, float x0, float x1, int count, std::string& map) {
  int wrong = 0, n = 0;
  const IRect box = f.arr->clipRect(ref);
  REQUIRE(box.h > 40);
  const int32_t titleB = box.y + 1 + 14;  // (the title strip at scale 1)
  for (int32_t y = box.y + 2; y < box.bottom() - 2; y += 2) {
    std::string line;
    for (float x = x0; x < x1; x += 3.0f) {
      f.ctx.setStartMarker(kElsewhere);
      const Vec2 p{std::floor(x) + 0.5f, static_cast<float>(y) + 0.5f};
      const Ticks start = f.slot(ref).start(), near = f.division(p.x);
      const size_t h = f.history();
      f.click(p, count > 0 ? count : 1 + n++ % 3);
      const Ticks got = f.ctx.startMarker();
      const auto& sel = f.arr->selection();
      const bool title = y < titleB;
      char c = '.';
      if (f.history() != h) c = 'E';
      else if (got == kElsewhere) c = 'X';
      else if (sel.clips.size() != 1 || sel.clips.front().clip != ref.clip) c = 'c';
      else if (got == near && sel.insert == std::optional<Ticks>(near)) c = '.';
      else if (title && got == start) c = 's';
      else c = got == near ? 'i' : 'o';
      wrong += c != '.' && !(c == 's' && title);
      line += c;
    }
    map += line + "\n";
  }
  return wrong;
}

}  // namespace

TEST_CASE("clip clicks (real dispatch): the marker goes to the nearest division from anywhere on a clip, also with quick clicks") {
  Fixture f;
  // One clip of each kind; no gain set, so a double click on the gain handle (0 dB) edits nothing.
  std::vector<doc::ClipRef> clips{f.clip("Drums", 0), f.clip("Drums", 2), f.clip("Vox", 0), f.clip("Keys", 0), f.clip("Lost", 0)};
  {
    std::vector<doc::ClipRef> audio;
    for (const doc::ClipRef& r : clips)
      if (f.slot(r).isAudio()) audio.push_back(r);
    const auto e = doc::ops::setAudioClipGain(*f.ctx.doc(), audio, 0.0f);
    REQUIRE(e.ok());
    if (!e->empty()) REQUIRE(f.ctx.store().dispatch(e->command).ok());
  }
  for (const doc::ClipRef& r : clips)
    for (const int count : {1, 2, 0}) {
      const float a = f.arr->xOfTick(static_cast<double>(f.slot(r).start())), b = f.arr->xOfTick(static_cast<double>(f.slot(r).end()));
      const float mid = std::round(0.5f * (a + b));
      std::string left, middle, right;
      INFO("clip " << f.slot(r).name() << ", the click " << (count == 0 ? "1st, 2nd, 3rd of a quick series" : count == 1 ? "alone" : "the 2nd of two"));
      CHECK_MESSAGE(wrongOver(f, r, a + 1.0f, a + 40.0f, count, left) == 0, "its left end:\n" << left);
      CHECK_MESSAGE(wrongOver(f, r, mid - 20.0f, mid + 20.0f, count, middle) == 0, "its middle:\n" << middle);
      CHECK_MESSAGE(wrongOver(f, r, b - 40.0f, b - 1.0f, count, right) == 0, "its right end:\n" << right);
    }
}

TEST_CASE("clip clicks (real dispatch): the ticket's: quick clicks a few px on each time, every one moves the marker; a double click "
          "still opens the clip") {
  Fixture f;
  const doc::ClipRef vox = f.clip("Vox", 0);
  const IRect box = f.arr->clipRect(vox);
  const float y = static_cast<float>(box.y + box.h * 2 / 3);
  const float at = f.arr->xOfTick(static_cast<double>(f.slot(vox).start() + kBar));
  int count = 0;
  for (const float dx : {0.0f, 18.0f, 24.0f, 24.0f, 14.0f, 19.0f, 11.0f, 20.0f, -30.0f, 60.0f, 45.0f}) {
    INFO("click " << count + 1 << " at " << dx);
    f.click({at + dx, y}, ++count);
    CHECK(f.ctx.startMarker() == f.division(at + dx));
    CHECK(f.arr->selection().insert == std::optional<Ticks>(f.division(at + dx)));
    f.d.advance(0.2);
  }
  CHECK(f.history() == 0);
  int opened = 0;
  auto was = f.arr->onOpenClip;
  f.arr->onOpenClip = [&] { ++opened; };
  f.click({at + 5.0f, y}, 1);
  CHECK(opened == 0);
  f.click({at + 5.0f, y}, 2);
  CHECK(opened == 1);
  // A quick second press that goes on into a drag: the time selection, as from a first one.
  f.press({at, y}, 2);
  for (const float dx : {20.0f, 60.0f, 100.0f}) f.d.move({at + dx, y});
  f.d.up({at + 100.0f, y}, PointerButton::Left, mod::kNone, 2);
  REQUIRE(f.arr->selection().time.has_value());
  CHECK(f.arr->selection().range);
  CHECK(*f.arr->selection().time == TickRange{f.division(at), f.division(at + 100.0f)});
  f.arr->onOpenClip = std::move(was);
}

TEST_CASE("clip clicks (real dispatch): a press that slipped and moved nothing is a click; a drag that edited is none") {
  Fixture f(false);
  const doc::ClipRef vox = f.clip("Vox", 0);
  const IRect box = f.arr->clipRect(vox);
  const float a = f.arr->xOfTick(static_cast<double>(f.slot(vox).start())), b = f.arr->xOfTick(static_cast<double>(f.slot(vox).end()));
  const float low = static_cast<float>(box.y + box.h * 2 / 3);
  const auto slip = [&](Vec2 p, float dx, float dy) {
    f.ctx.setStartMarker(kElsewhere);
    f.press(p, 1);
    f.d.move({p.x + 0.5f * dx, p.y + 0.5f * dy});
    f.d.move({p.x + dx, p.y + dy});
    f.d.up({p.x + dx, p.y + dy});
  };
  const size_t h = f.history();
  // 5 px along an edge (the grid is 25 px wide here): the marker at the edge, the clip as it was.
  for (const float x : {a + 2.5f, b - 2.5f}) {
    INFO("edge at " << x);
    slip({x, low}, 5.0f, 0.0f);
    CHECK(f.ctx.startMarker() == f.division(x));
    CHECK(f.arr->selection().insert == std::optional<Ticks>(f.division(x)));
  }
  // In the body: the clip stays selected (it was let go: nothing was selected any more).
  slip({a + 80.5f, low}, 4.0f, -1.0f);
  CHECK(f.ctx.startMarker() == f.division(a + 80.5f));
  REQUIRE(f.arr->selection().clips.size() == 1);
  CHECK(f.arr->selection().clips.front().clip == vox.clip);
  CHECK(f.arr->selection().insert == std::optional<Ticks>(f.division(a + 80.5f)));
  CHECK(f.history() == h);
  // An edge that did move, and one dragged away and back: no click.
  slip({b - 2.5f, low}, -100.0f, 0.0f);
  CHECK(f.history() == h + 1);
  CHECK(f.ctx.startMarker() == kElsewhere);
  REQUIRE(f.ctx.undo());
  f.ctx.setStartMarker(kElsewhere);
  f.press({b - 2.5f, low}, 1);
  f.d.move({b - 120.0f, low});
  f.d.move({b - 2.5f, low});
  f.d.up({b - 2.5f, low});
  CHECK(f.history() == h);
  CHECK(f.ctx.startMarker() == kElsewhere);
  // The gain handle, dragged: an edit, the marker stays.
  const Rect g = f.arr->audioHandleRect(vox, ArrangementView::AudioHandle::Gain);
  REQUIRE(g.x1 > g.x0);
  slip({0.5f * (g.x0 + g.x1), 0.5f * (g.y0 + g.y1)}, 0.0f, -30.0f);
  CHECK(f.history() == h + 1);
  CHECK(f.ctx.startMarker() == kElsewhere);
}

TEST_CASE("clip clicks (real dispatch): a frozen track's clip offers no drag, a click on it still puts the marker") {
  Fixture f;
  const doc::ClipRef keys = f.clip("Keys", 0);
  REQUIRE(f.ctx.store().dispatch(doc::SetTrackFrozen{keys.track, true}).ok());
  f.d.tree().layoutNow();
  f.d.step();
  const IRect box = f.arr->clipRect(keys);
  const float b = f.arr->xOfTick(static_cast<double>(f.slot(keys).end())), low = static_cast<float>(box.y + box.h * 2 / 3);
  for (const float x : {b - 2.5f, b - 60.5f}) {
    INFO("at " << x);
    f.ctx.setStartMarker(kElsewhere);
    f.click({x, low}, 1);
    CHECK(f.ctx.startMarker() == f.division(x));
  }
  f.ctx.setStartMarker(kElsewhere);
  f.click({b - 60.5f, static_cast<float>(box.y + 7)}, 1);  // its title
  CHECK(f.ctx.startMarker() == f.slot(keys).start());
}
