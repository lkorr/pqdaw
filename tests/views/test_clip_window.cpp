// PR.1: the floating clip editor (pq/views/piano_roll/clip_window.h), through the real pointer and key dispatch:
//   Docked (the default): a click on a MIDI clip shows it in the detail view, no window (unchanged).
//   Floating: a click on a MIDI clip opens it in a window holding the SAME ClipView (moved out of the detail view, which
//   shows the device chain); notes are drawn and edited there with the roll's keys (Ctrl+D, Esc deselects and leaves
//   the window open), the transport keys still work; the window moves by its title and resizes by its corner (its place
//   is the setting); another clip retargets it; pinned, another clip opens a second window with its own view, and the
//   keys act on the view last pressed in; × closes each, the docked view goes home; switching back to Docked closes
//   them; a deleted clip's window closes.

#include <doctest/doctest.h>

#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "pq/document/commands.h"
#include "pq/document/devices.h"
#include "pq/ui/gpu.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/audio_clip/sample_window.h"
#include "pq/views/fake_transport.h"
#include "pq/views/piano_roll/clip_view.h"
#include "pq/views/piano_roll/clip_window.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/tethers.h"
#include "pq/views/view_scenes.h"
#include "../ui/golden_check.h"
#include "pq/views/shell/shell.h"
#include "views_test_util.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_notes.h"
#include "pq/document/edit_tracks.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

constexpr Ticks kQ = kPpq;
constexpr const char* kArr = "main/body/top/track-area/arrangement";
constexpr const char* kDocked = "main/body/bottom/detail/clip/clip-view";
constexpr const char* kClipSlot = "main/body/bottom/detail/clip";
constexpr const char* kDeviceSlot = "main/body/bottom/detail/device";

const doc::DeviceLibrary& library() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

Vec2 centreOf(const IRect& r) { return {static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)}; }

// The shell over the empty project with one MIDI track holding two empty one-bar clips (bars 1 and 3).
struct Fx {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1280, 800};
  std::unique_ptr<Shell> shell;
  ArrangementView* arr = nullptr;
  ClipView* docked = nullptr;
  doc::ClipRef a{}, b{};

  Fx() {
    ctx.setDeviceLibrary(&library());  // (the project patch view: PR.2's tethers to its lanes)
    REQUIRE(ctx.openProject(views::test::fixtureDir("empty")).ok());
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    doc::DocumentStore& st = ctx.store();
    auto t = doc::ops::createTrack(*ctx.doc(), st.ids(), doc::TrackKind::Midi, {}, "Keys", doc::Colour{0x5FA8D8});
    REQUIRE(t.ok());
    REQUIRE(st.dispatch(t->command).ok());
    auto c1 = doc::ops::insertEmptyClip(*ctx.doc(), st.ids(), t->tracks.at(0), 0, kTicksPerWhole, "First");
    REQUIRE(c1.ok());
    REQUIRE(st.dispatch(c1->command).ok());
    auto c2 = doc::ops::insertEmptyClip(*ctx.doc(), st.ids(), t->tracks.at(0), 2 * kTicksPerWhole, 3 * kTicksPerWhole, "Second");
    REQUIRE(c2.ok());
    REQUIRE(st.dispatch(c2->command).ok());
    a = c1->clips.at(0);
    b = c2->clips.at(0);
    arr = dynamic_cast<ArrangementView*>(d.find(kArr));
    REQUIRE(arr != nullptr);
    docked = dynamic_cast<ClipView*>(d.find(kDocked));
    REQUIRE(docked != nullptr);
    d.tree().layoutNow();
  }
  ~Fx() { d.tree().setRoot(std::make_unique<Widget>()); }  // widgets before the context they observe

  void setFloating(bool on, bool place = true) {
    ViewPrefs p = ctx.viewPrefs();
    p.floatingClipEditor = on;
    if (place) p.clipWindowX = 260.0f, p.clipWindowY = 300.0f, p.clipWindowW = 900.0f, p.clipWindowH = 400.0f, p.clipWindowPlaced = true;  // clear of the clips
    ctx.setViewPrefs(p);
    d.step();
  }
  ClipWindows& windows() {
    ClipWindows* w = clipWindows(*shell);
    REQUIRE(w != nullptr);
    return *w;
  }
  void clickClip(const doc::ClipRef& c) {
    const IRect r = arr->clipRect(c);
    REQUIRE_FALSE(r.empty());
    d.click({static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.bottom()) - 4.0f});
    d.step();
  }
  const doc::NoteClip& clip(const doc::ClipRef& c) const {
    const doc::Track* t = doc::findTrackPtr(*ctx.doc(), c.track);
    REQUIRE(t != nullptr);
    const int32_t i = doc::findClipIndex(*t, c.clip);
    REQUIRE(i >= 0);
    return *t->clips[static_cast<size_t>(i)].clip;
  }
  static Vec2 titlePoint(const ClipWindow& w) { return {static_cast<float>(w.rect().x) + 60.0f, static_cast<float>(w.rect().y) + 0.5f * FloatingWindow::kTitleH}; }
  // A double-click on an empty spot of the window's roll (a note there), the roll focused.
  void drawNote(ClipWindow& w, float fx) {
    Widget* notes = w.view().find("notes");
    REQUIRE(notes != nullptr);
    const IRect r = notes->rect();
    REQUIRE_FALSE(r.empty());
    d.doubleClick({static_cast<float>(r.x) + fx * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)});
    d.step();
  }
};

}  // namespace

TEST_CASE("clip window: Docked (the default) shows a clicked MIDI clip in the detail view and opens no window") {
  Fx f;
  CHECK_FALSE(f.ctx.viewPrefs().floatingClipEditor);
  f.clickClip(f.a);
  CHECK(f.windows().windows().empty());
  CHECK(f.d.find(kDocked) == f.docked);
  CHECK(f.docked->hasClip());
  CHECK(f.docked->clip().clip == f.a.clip);
  CHECK(f.ctx.detailVisible());
  CHECK(f.d.find(kClipSlot)->visible());
  f.clickClip(f.b);
  CHECK(f.docked->clip().clip == f.b.clip);
  CHECK(f.shell->overlay().openCount() == 0);
}

TEST_CASE("clip window: Floating opens the same ClipView in a window; edit, keys, move, resize, retarget, pin, close") {
  Fx f;
  f.setFloating(true);
  f.clickClip(f.a);
  std::vector<ClipWindow*> ws = f.windows().windows();
  REQUIRE(ws.size() == 1);
  ClipWindow& w = *ws[0];
  // The same widget: the detail view's ClipView moved into the window.
  CHECK(&w.view() == f.docked);
  CHECK(w.holdsDocked());
  CHECK(f.d.find(kDocked) == nullptr);
  CHECK(f.docked->hasClip());
  CHECK(f.docked->clip().clip == f.a.clip);
  CHECK(w.title() == "Keys \xC2\xB7 First");
  CHECK(f.ctx.liveEditedClip().clip == f.a.clip);
  // The detail view shows the device chain.
  CHECK_FALSE(f.d.find(kClipSlot)->visible());
  CHECK(f.d.find(kDeviceSlot)->visible());

  // Edit: a double-click draws a note, Ctrl+D duplicates it (the window's roll has the keys).
  f.drawNote(w, 0.15f);
  REQUIRE(f.clip(f.a).notes.size() == 1);
  CHECK(f.d.tree().focus() == w.view().find("notes"));
  f.docked->selectAll();
  f.d.step();
  CHECK(f.d.press("Ctrl+D") == KeyResult::Action);
  f.d.step();
  CHECK(f.clip(f.a).notes.size() == 2);
  // Esc in the roll deselects; the window stays.
  CHECK(f.d.press("Escape") == KeyResult::Action);
  f.d.step();
  CHECK(f.docked->selection().empty());
  REQUIRE(f.windows().windows().size() == 1);
  // Transport keys reach the app.
  f.port.calls.clear();
  (void)f.d.press("Space");
  CHECK(f.port.count(FakeTransport::Call::Play) == 1);
  (void)f.d.press("Space");

  // Moved by its title: the place is the setting.
  const IRect before = w.rect();
  f.d.drag(Fx::titlePoint(w), {Fx::titlePoint(w).x - 120.0f, Fx::titlePoint(w).y - 50.0f}, 5);
  f.d.step();
  CHECK(w.rect().x == before.x - 120);
  CHECK(w.rect().y == before.y - 50);
  CHECK(f.ctx.viewPrefs().clipWindowX == doctest::Approx(w.geometry().x));
  CHECK(f.ctx.viewPrefs().clipWindowY == doctest::Approx(w.geometry().y));
  // Resized by its bottom-right corner; the roll follows.
  const Vec2 corner{static_cast<float>(w.rect().right()) - 3.0f, static_cast<float>(w.rect().bottom()) - 3.0f};
  f.d.drag(corner, {corner.x - 200.0f, corner.y - 60.0f}, 5);
  f.d.step();
  CHECK(w.rect().w == before.w - 200);
  CHECK(w.rect().h == before.h - 60);
  CHECK(f.ctx.viewPrefs().clipWindowW == doctest::Approx(w.geometry().w));
  CHECK(w.view().rect().right() <= w.rect().right());
  CHECK(w.view().rect().bottom() <= w.rect().bottom());

  // Another clip retargets it.
  f.clickClip(f.b);
  REQUIRE(f.windows().windows().size() == 1);
  CHECK(f.docked->clip().clip == f.b.clip);
  CHECK(w.title() == "Keys \xC2\xB7 Second");

  // Pinned, another clip opens a second window with a view of its own; the first keeps its clip.
  f.d.click(centreOf(w.pinButton().rect()));
  f.d.step();
  CHECK(w.pinned());
  f.clickClip(f.a);
  ws = f.windows().windows();
  REQUIRE(ws.size() == 2);
  ClipWindow& w2 = *ws[1];
  CHECK(&w2.view() != f.docked);
  CHECK_FALSE(w2.holdsDocked());
  CHECK(w2.view().clip().clip == f.a.clip);
  CHECK(f.docked->clip().clip == f.b.clip);
  CHECK(w2.name() != w.name());
  // Clicking the same clip again keeps the two windows.
  f.clickClip(f.a);
  CHECK(f.windows().windows().size() == 2);
  // The keys act on the view last pressed in: a note drawn in the first window's roll (clip B), Ctrl+A there selects
  // B's notes only.
  w2.setGeometry({720.0f, 10.0f, 540.0f, 260.0f});  // (top right, off the first one's roll)
  f.d.step();
  f.drawNote(w, 0.3f);
  REQUIRE(f.clip(f.b).notes.size() == 1);
  CHECK(f.ctx.activeClipView() == f.docked);
  (void)f.d.press("Ctrl+A");
  f.d.step();
  CHECK(f.docked->selection().size() == 1);
  CHECK(w2.view().selection().empty());
  // And in the second one, Ctrl+D duplicates A's notes.
  f.drawNote(w2, 0.25f);
  CHECK(f.ctx.activeClipView() == &w2.view());
  REQUIRE(f.clip(f.a).notes.size() == 3);
  w2.view().selectAll();
  CHECK(f.d.press("Ctrl+D") == KeyResult::Action);
  CHECK(f.clip(f.a).notes.size() == 6);
  CHECK(f.clip(f.b).notes.size() == 1);

  // × closes each; the docked view goes home (following the detail clip again).
  f.d.click(centreOf(w2.closeButton().rect()));
  f.d.step();
  REQUIRE(f.windows().windows().size() == 1);
  CHECK(f.ctx.activeClipView() == f.docked);
  f.d.click(centreOf(w.closeButton().rect()));
  f.d.step();
  CHECK(f.windows().windows().empty());
  CHECK(f.d.find(kDocked) == f.docked);
  CHECK_FALSE(f.docked->target().has_value());
  CHECK(f.ctx.clipViews().size() == 1);
  // ZW.6: closed, it stays closed whichever clip is clicked; Ctrl+Alt+E opens it on the last one.
  f.clickClip(f.b);
  f.clickClip(f.a);
  CHECK(f.windows().windows().empty());
  CHECK(f.d.press("Ctrl+Alt+E") == KeyResult::Action);
  f.d.step();
  REQUIRE(f.windows().windows().size() == 1);
  CHECK(f.windows().windows()[0]->clip().clip == f.a.clip);
}

TEST_CASE("clip window: Esc on its title closes it; switching back to Docked closes the windows; a deleted clip's window closes") {
  Fx f;
  f.setFloating(true);
  f.clickClip(f.a);
  REQUIRE(f.windows().windows().size() == 1);
  ClipWindow* w = f.windows().windows()[0];
  // A click on the title gives the window the keys; Esc closes it.
  f.d.click(Fx::titlePoint(*w));
  f.d.step();
  CHECK(f.d.press("Escape") == KeyResult::Widget);
  f.d.step();
  CHECK(f.windows().windows().empty());
  CHECK(f.d.find(kDocked) == f.docked);
  CHECK_FALSE(f.ctx.viewPrefs().clipWindowOpen);
  f.ctx.setClipWindowOpen(true);

  // The setting back to Docked through the preferences window: the windows close, the detail view shows the clip.
  f.clickClip(f.b);
  REQUIRE(f.windows().windows().size() == 1);
  f.windows().windows()[0]->setPinned(true);
  f.clickClip(f.a);
  REQUIRE(f.windows().windows().size() == 2);
  f.setFloating(false, false);
  CHECK(f.windows().windows().empty());
  f.d.step();
  CHECK(f.d.find(kDocked) == f.docked);
  CHECK(f.ctx.clipViews().size() == 1);
  f.clickClip(f.b);
  CHECK(f.windows().windows().empty());
  CHECK(f.d.find(kClipSlot)->visible());
  CHECK(f.docked->clip().clip == f.b.clip);

  // Floating again: the clip shown docked moves into a window at once; deleting the clip closes it.
  f.setFloating(true, false);
  REQUIRE(f.windows().windows().size() == 1);
  CHECK(f.docked->clip().clip == f.b.clip);
  REQUIRE(f.ctx.store().dispatch(doc::RemoveClip{f.b}).ok());
  f.d.step();
  CHECK(f.windows().windows().empty());
  CHECK(f.d.find(kDocked) == f.docked);
}

// ---- PR.2: tethers ---------------------------------------------------------------------------------------------------

namespace {

bool onBorder(Vec2 p, const IRect& r) {
  const float x0 = static_cast<float>(r.x), y0 = static_cast<float>(r.y), x1 = static_cast<float>(r.right()), y1 = static_cast<float>(r.bottom());
  const bool inX = p.x >= x0 - 1.0f && p.x <= x1 + 1.0f, inY = p.y >= y0 - 1.0f && p.y <= y1 + 1.0f;
  return inX && inY && (std::abs(p.x - x0) <= 1.0f || std::abs(p.x - x1) <= 1.0f || std::abs(p.y - y0) <= 1.0f || std::abs(p.y - y1) <= 1.0f);
}
bool within(Vec2 p, const Rect& r) { return p.x >= r.x0 - 1.0f && p.x <= r.x1 + 1.0f && p.y >= r.y0 - 1.0f && p.y <= r.y1 + 1.0f; }

void checkGolden(const char* scene) {
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize(scene, w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene(scene, views::test::fixtureDir("empty"), w, h, {}, o, &library());
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const std::string path = std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + scene + ".png";
  auto ref = readPng(path);
  if (!ref) (void)writePng(std::string(scene) + ".actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  ImageDiff diff;
  CHECK(pq::ui::test::matchesGolden(scene, *img, *ref, true, &diff));
  MESSAGE(std::string(scene) << ": " << pq::ui::test::describe(diff));
}

}  // namespace

TEST_CASE("tethers (PR.2): tetherPath runs from the window's border to the target, an arrow when it is off screen") {
  const Rect win{500, 400, 900, 700};
  // On screen: from the window's top-left corner to the clip's nearest corner.
  auto p = tetherPath(win, {100, 100, 200, 130}, {0, 50, 1000, 380});
  REQUIRE(p.has_value());
  CHECK(p->a.x == 500.0f);
  CHECK(p->a.y == 400.0f);
  CHECK(p->b.x == 200.0f);
  CHECK(p->b.y == 130.0f);
  CHECK_FALSE(p->arrow);
  // Off screen to the left: ends at the visible area's left edge, the arrow pointing left.
  p = tetherPath(win, {-300, 100, -200, 130}, {0, 50, 1000, 380});
  REQUIRE(p.has_value());
  CHECK(p->arrow);
  CHECK(p->b.x == 0.0f);
  CHECK(p->dir.x < -0.99f);
  // Under the window: none.
  CHECK_FALSE(tetherPath(win, {600, 500, 700, 530}, {}).has_value());
  // Partly under it (a lane across the window): to the part beside it (here the left one, the bigger).
  p = tetherPath(win, {0, 500, 1000, 540}, {});
  REQUIRE(p.has_value());
  CHECK(p->a.x == 500.0f);
  CHECK(p->b.x == 250.0f);
  CHECK(p->b.y == 520.0f);
}

// ZW.4: a clip in view is joined to its window by the sample window's lens (a tether was drawn there before); the tether is
// left for a clip out of view.
TEST_CASE("clip window (ZW.4): joined to its clip by the lens; follows moves and scrolls, a tether when it is out of view; idle "
          "costs nothing") {
  Fx f;
  TetherLayer& layer = tetherLayer(*f.shell);
  CHECK(layer.paths().empty());
  // Docked: neither.
  f.clickClip(f.a);
  CHECK(layer.paths().empty());
  auto lens = [&]() -> SampleLens& {
    auto* l = dynamic_cast<SampleLens*>(f.shell->slot(ShellSlot::Cables).find("clip-lens-1"));
    REQUIRE(l != nullptr);
    return *l;
  };
  auto box = [&](const doc::ClipRef& c) { return intersect(f.arr->clipRect(c), f.arr->lanesViewport()); };
  f.setFloating(true);
  f.clickClip(f.a);
  REQUIRE(f.windows().windows().size() == 1);
  ClipWindow& w = *f.windows().windows()[0];
  f.d.step();
  CHECK(layer.paths().empty());
  CHECK(lens().from() == box(f.a));
  CHECK(lens().to() == w.rect());
  CHECK(w.colour() == hex(0x5FA8D8));  // (the clip's: its edge and the lens)

  // Idle: nothing changes, no frame is drawn.
  f.d.advance(0.5);
  const uint64_t changes = layer.changes();
  const uint64_t frames = f.d.framesDrawn();
  f.d.advance(1.0);
  CHECK(layer.changes() == changes);
  CHECK(f.d.framesDrawn() == frames);

  // The window dragged by its title: the lens follows.
  f.d.drag(Fx::titlePoint(w), {Fx::titlePoint(w).x + 150.0f, Fx::titlePoint(w).y + 40.0f}, 5);
  f.d.step();
  CHECK(lens().to() == w.rect());

  // Another clip: the lens glides to it, then rests.
  f.clickClip(f.b);
  CHECK(lens().from() == box(f.b));
  f.d.advance(0.5);
  CHECK_FALSE(lens().gliding());
  CHECK_FALSE(f.d.step());

  // The arrangement scrolled past the clip: the tether ends at the lanes' left edge with an arrow.
  f.arr->setTimeView(static_cast<double>(8 * kTicksPerWhole), f.arr->pxPerTick());
  f.d.step();
  REQUIRE(layer.paths().size() == 1);
  CHECK(layer.paths()[0].arrow);
  CHECK(lens().from().empty());
  CHECK(onBorder(layer.paths()[0].a, w.rect()));
  CHECK(std::abs(layer.paths()[0].b.x - static_cast<float>(f.arr->lanesViewport().x)) <= 1.0f);
  f.arr->setTimeView(0.0, f.arr->pxPerTick());
  f.d.step();
  CHECK(layer.paths().empty());
  CHECK(lens().from() == box(f.b));

  // The project patch view shown: the join goes to the clip in its lane (the window small at the top right, off it).
  w.setGeometry({860.0f, 40.0f, 420.0f, 220.0f});
  project_patch::ProjectPatchView* patch = findProjectPatch(*f.shell);
  REQUIRE(patch != nullptr);
  patch->setShown(true, false);
  f.d.step();
  patch->focusBand(f.b.track, false);
  f.d.step();
  const Rect lane = patch->clipLaneRect(f.b);
  REQUIRE(lane.x1 > lane.x0);
  const bool seen = !lens().from().empty();
  if (seen) CHECK(within({static_cast<float>(lens().from().x), static_cast<float>(lens().from().y)}, lane));
  else REQUIRE(layer.paths().size() == 1);
  // Panning the canvas (a middle drag) moves it.
  const IRect onPatch = lens().from();
  const std::vector<TetherPath> wasPaths(layer.paths().begin(), layer.paths().end());
  const IRect cv = patch->canvas().rect();
  const Vec2 from{static_cast<float>(cv.x) + 40.0f, static_cast<float>(cv.y) + 40.0f};
  f.d.drag(from, {from.x + 30.0f, from.y + 50.0f}, 4, mod::kNone, PointerButton::Middle);
  f.d.step();
  const Rect laneNow = patch->clipLaneRect(f.b);
  REQUIRE(std::abs(laneNow.y0 - lane.y0 - 50.0f) <= 1.0f);  // with the pointer
  CHECK(laneNow.x0 >= lane.x0 - 1.0f);  // (over a lane it is the time that moves, and that stops at 0)
  if (const IRect now = lens().from(); !now.empty()) {  // in view: the lens, where the lane is now
    CHECK(now != onPatch);
    CHECK(within({static_cast<float>(now.x), static_cast<float>(now.y)}, laneNow));
  } else {  // out of view: the tether
    REQUIRE(layer.paths().size() == 1);
    if (!wasPaths.empty()) CHECK_FALSE(layer.paths()[0] == wasPaths[0]);
  }
  patch->setShown(false, false);
  f.d.step();

  // Closed: neither.
  f.d.click(centreOf(w.closeButton().rect()));
  f.d.step();
  CHECK(layer.paths().empty());
  CHECK(lens().from().empty());
}

// TT.1: the tether is a loose cable (the circuit's rope): it hangs below its chord; dragging the window by its title
// (real dispatch) swings it, the frames while it swings damage only the cable (not the whole window), and once it has
// settled the UI is idle again (no frames).
TEST_CASE("tethers (TT.1): a loose hanging cable; a window drag swings it with tight damage; idle once settled") {
  Fx f;
  TetherLayer& layer = tetherLayer(*f.shell);
  f.setFloating(true);
  f.clickClip(f.a);
  REQUIRE(f.windows().windows().size() == 1);
  ClipWindow& w = *f.windows().windows()[0];
  f.arr->setTimeView(static_cast<double>(8 * kTicksPerWhole), f.arr->pxPerTick());  // (ZW.4: the clip out of view: the tether)
  f.d.advance(0.5);
  REQUIRE(layer.paths().size() == 1);
  CHECK_FALSE(layer.moving());
  // The rope hangs: its middle lies below the straight chord between its ends (logical px; y grows down).
  auto sagOf = [&] {
    REQUIRE(layer.paths().size() == 1);
    const auto P = layer.cablePoints(0);
    REQUIRE(P.size() >= 3);
    const graph::Point2 a = P.front(), b = P.back(), m = P[P.size() / 2];
    return m.y - 0.5f * (a.y + b.y);
  };
  const float sag = sagOf();
  CHECK(sag > 2.0f);
  {  // its ends are the path's (device px / scale)
    const float sc = f.d.tree().scale();
    const auto P = layer.cablePoints(0);
    CHECK(std::abs(P.front().x * sc - layer.paths()[0].a.x) < 0.5f);
    CHECK(std::abs(P.back().y * sc - layer.paths()[0].b.y) < 0.5f);
  }

  // A drag by the title: the rope swings after it.
  const uint64_t frames0 = f.d.framesDrawn();
  const Vec2 from = Fx::titlePoint(w);
  f.d.drag(from, {from.x + 120.0f, from.y + 60.0f}, 6);
  f.d.step();
  REQUIRE(layer.paths().size() == 1);
  CHECK(layer.moving());
  // Frames run while it swings; each repaints the cable's neighbourhood, not the whole window.
  const float full = static_cast<float>(f.d.tree().width()) * static_cast<float>(f.d.tree().height());
  int swingFrames = 0;
  for (int i = 0; i < 40 && layer.moving(); ++i) {
    // The frame's update (the rope steps, damaging what moved), its damage read, then the frame drawn.
    f.d.tree().update(f.d.now() + 1.0 / 144.0);
    IRect rects[Damage::kMaxRects];
    int64_t area = 0;
    if (f.d.tree().damageRects(rects, area) > 0) {
      CHECK_FALSE(f.d.tree().damage().full());
      CHECK(static_cast<float>(area) < 0.5f * full);
      ++swingFrames;
    }
    f.d.advance(1.0 / 144.0);
  }
  CHECK(swingFrames > 0);
  CHECK(f.d.framesDrawn() > frames0);
  // It settles within the cable's limit, back on its rest shape (as loose as before for a similar span), and the UI
  // is idle again.
  f.d.advance(2.5);
  CHECK_FALSE(layer.moving());
  CHECK(sagOf() > 2.0f);
  const uint64_t frames1 = f.d.framesDrawn();
  f.d.advance(1.0);
  CHECK(f.d.framesDrawn() == frames1);
  MESSAGE("swing frames checked: " << swingFrames);

  // Not animated (tests / goldens): a move lands on the rest shape at once, no frames.
  layer.setAnimated(false);
  w.setGeometry({700.0f, 420.0f, 420.0f, 220.0f});
  f.d.step();
  CHECK_FALSE(layer.moving());
}

TEST_CASE("render: clip-window (the floating clip editor over the arrangement, tethered to its clip) matches the golden image") {
  checkGolden("clip-window");
}
TEST_CASE("render: clip-window-offscreen (the clip scrolled left of the lanes: the tether's arrow) matches the golden image") {
  checkGolden("clip-window-offscreen");
}
TEST_CASE("render: clip-window-patch (tethered to the clip's lane in the project patch view) matches the golden image") {
  checkGolden("clip-window-patch");
}

namespace {

constexpr Ticks kBar = kTicksPerWhole;

// A 32-bar clip at bar 1: a note every half bar, two equaves down in its first 14 bars, two up after.
struct CentreFixture : Fx {
  doc::ClipRef c{};
  uint32_t low = 0, high = 0;  // the notes at bars 8 and 20
  bool floating;
  explicit CentreFixture(bool f) : floating(f) {
    doc::DocumentStore& st = ctx.store();
    auto t = doc::ops::createTrack(*ctx.doc(), st.ids(), doc::TrackKind::Midi, a.track, "Long", doc::Colour{0x5FA8D8});
    REQUIRE(t.ok());
    REQUIRE(st.dispatch(t->command).ok());
    auto e = doc::ops::insertEmptyClip(*ctx.doc(), st.ids(), t->tracks.at(0), 0, 32 * kBar, "Long");
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
    c = e->clips.at(0);
    std::vector<doc::Note> notes;
    for (int i = 0; i < 64; ++i) {
      doc::Note n;
      n.start = i * kBar / 2;
      n.length = kBar / 4;
      n.pitch = tuning::PitchId::fromDegree(0, i < 28 ? -2 : 2);
      n.velocity = 100.0f;
      notes.push_back(n);
    }
    auto added = doc::ops::addNotes(*ctx.doc(), st.ids(), c, notes);
    REQUIRE(added.ok());
    REQUIRE(st.dispatch(added->command).ok());
    for (const doc::Note& n : clip(c).notes) {
      if (n.start == 8 * kBar) low = n.id.value;
      if (n.start == 20 * kBar) high = n.id.value;
    }
    setFloating(floating);
    arr->setTimeView(0.0, 1000.0 / (33.0 * static_cast<double>(kBar)));
    d.tree().layoutNow();
    d.step();
  }
  Vec2 point(Ticks at) const {
    const IRect r = arr->clipRect(c);
    return {arr->xOfTick(static_cast<double>(at)), static_cast<float>(r.bottom()) - 6.0f};
  }
  void click(Ticks at) {
    d.click(point(at));
    d.step();
    d.tree().layoutNow();
    d.step();
  }
  ClipView* view() {
    if (!floating) return docked;
    const auto w = windows().windows();
    return w.empty() ? nullptr : &w.back()->view();
  }
  double span(ClipView& v) const { return static_cast<double>(v.find("notes")->rect().w) / v.pxPerTick(); }
  double middle(ClipView& v) const { return v.scrollTick() + 0.5 * span(v); }
  bool shows(ClipView& v, uint32_t note) const {  // its box inside the note area
    const IRect area = v.find("notes")->rect();
    const IRect r = v.noteRect(doc::NoteId{note});
    return !r.empty() && r.y >= area.y && r.bottom() <= area.bottom();
  }
};

}  // namespace

// BR23.A (ticket 2026-12-22_17-23-18): a click on a note clip brings the clip view up centred on the click: time, and the
// notes around it. Docked and floating; a clip that is on show already too.
TEST_CASE("clip view (BR23.A, real dispatch): a click on a clip centres the piano roll on the clicked time and its notes") {
  for (const bool floating : {false, true}) {
    CAPTURE(floating);
    CentreFixture f(floating);
    // A long clip: a stretch of it around the click, not the whole.
    f.click(20 * kBar);
    ClipView* v = f.view();
    REQUIRE(v != nullptr);
    CHECK(f.middle(*v) == doctest::Approx(20.0 * kBar).epsilon(0.02));
    CHECK(f.span(*v) <= 4.05 * kBar);
    CHECK(f.shows(*v, f.high));  // the note there, two equaves up
    CHECK_FALSE(f.shows(*v, f.low));
    // The same clip again, elsewhere: its zoom stays.
    v->setZoom(v->pxPerTick() * 2.0, 20.0 * kBar);
    const double zoom = v->pxPerTick();
    f.click(8 * kBar);
    CHECK(v == f.view());
    CHECK(v->pxPerTick() == doctest::Approx(zoom));
    CHECK(f.middle(*v) == doctest::Approx(8.0 * kBar).epsilon(0.02));
    CHECK(f.shows(*v, f.low));
    CHECK_FALSE(f.shows(*v, f.high));
    // Near its start: the view stops at the clip's start.
    f.click(kBar / 8);
    CHECK(v->scrollTick() == doctest::Approx(0.0));
    // A drag over the clip (a time selection) leaves the view alone.
    const double at = v->scrollTick();
    f.d.drag(f.point(10 * kBar), f.point(14 * kBar), 6);
    f.d.step();
    CHECK(v->scrollTick() == doctest::Approx(at));
  }
}
