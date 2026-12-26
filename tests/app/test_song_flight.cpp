// SS.3: to another song of the songs folder in the app itself (ShellApp, a real folder in %TEMP%, the reading thread, the link playing into the null
// device): the file is read while the view flies, this song plays until the other's tab is up, and every way out leaves it as it was.
// What is seen and pressed on the way, with the reads held as a test wants them: tests/views/test_song_space.cpp "SS.3".

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>

#include "../../src/views/src/project_patch/space_layer.h"
#include "pq/app/project_link.h"
#include "pq/app/user_settings.h"
#include "pq/core/file_io.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/lower.h"
#include "pq/document/serialize.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/leave_card.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/song_space.h"
#include "song_flight.h"
#include "tabs_app.h"

using namespace tabs_app;
using views::project_patch::ProjectPatchView;
using views::project_patch::SpaceLayer;

namespace {

struct Songs : App {
  std::string drive, moth, lift;
  uint32_t first = 0;  // the tab of "Night drive"
  Songs() : App({}, [](App& a) {
          fs::create_directories(a.home / "projects");
          REQUIRE(saveSongsFolderSetting(userSettingsPath(), utf8(a.home / "projects")).ok());
        }) {
    drive = saved("Night drive"), moth = saved("Moth"), lift = saved("Slow lift");
    app->openTab(drive);
    pump();
    REQUIRE(app->tabCount() == 1);
    first = app->front().id();
    out();
  }
  ProjectPatchView& view() {
    ProjectPatchView* v = views::findProjectPatch(app->front().shell());
    REQUIRE(v != nullptr);
    return *v;
  }
  SpaceLayer& layer() {
    REQUIRE(view().songsAround() != nullptr);
    return *view().songsAround();
  }
  bool until(const std::function<bool()>& done, double seconds = 20.0) {  // the reading thread's time is real
    for (const uint64_t end = SDL_GetTicksNS() + static_cast<uint64_t>(seconds * 1e9); SDL_GetTicksNS() < end; SDL_Delay(1)) {
      pass(1.0 / 60.0);
      if (done()) return true;
    }
    return false;
  }
  // Among the songs of the folder, its circuit open.
  void out() {
    if (!view().shown()) REQUIRE(press('w', mod::kCtrl) != ui::KeyResult::Unhandled);
    pass(0.6);
    shown->setFocus(&view().canvas());
    for (int i = 0; i < 3 && !layer().out(); ++i) {
      REQUIRE(press('q') != ui::KeyResult::Unhandled);
      REQUIRE(until([&] { return layer().out() || !view().animatingView(); }));
    }
    REQUIRE(until([&] { return layer().out() && !view().animatingView() && layer().geo().size() > 3; }));
  }
  ui::Vec2 on(const std::string& dir) {
    const uint32_t i = app->front().context().songSpace()->map().find(dir);
    REQUIRE(i != SpaceLayer::kNone);
    const auto r = layer().geo().rect(i);
    const auto& v = view().canvas().view();
    const ui::IRect cv = view().canvas().rect();
    return {static_cast<float>(cv.x + (r.cx() - v.x) * v.zoom), static_cast<float>(cv.y + (r.cy() - v.y) * v.zoom)};
  }
  using App::press;
  void click(ui::Vec2 p) {
    REQUIRE(view().canvas().rect().contains(p));
    press(p);
  }
  void press(ui::Vec2 p) {
    ui::InputEvent in;
    in.kind = ui::InputKind::Pointer;
    in.pointer.pos = p;
    in.pointer.type = ui::PointerType::Move;
    (void)shown->dispatch(in);
    in.pointer.button = ui::PointerButton::Left;
    in.pointer.clickCount = 1;
    for (const ui::PointerType t : {ui::PointerType::Down, ui::PointerType::Up}) in.pointer.type = t, (void)shown->dispatch(in);
  }
  bool framed() {  // the whole song, as large as fits
    const auto s = layer().geo().song();
    const auto& v = view().canvas().view();
    const double w = view().canvas().rect().w / v.zoom, h = view().canvas().rect().h / v.zoom;
    return s.x0 >= v.x && s.y0 >= v.y && s.x1 <= v.x + w && s.y1 <= v.y + h && (s.w() > 0.85 * w || s.h() > 0.85 * h || v.zoom >= 1.5);
  }
  std::string names() const {
    std::string s;
    for (const views::ProjectTabs::Tab& t : app->tabs()) s += (s.empty() ? "" : " | ") + t.name + (t.shown ? "*" : "");
    return s;
  }
  // The card that asks (SS.4), and what is said to it.
  views::LeaveCard* card() { return dynamic_cast<views::LeaveCard*>(app->front().shell().overlay().top()); }
  void say(const char* button) {
    REQUIRE(until([&] { return card() != nullptr; }));
    CHECK(app->flight().on);
    shown->layoutNow();
    const ui::Widget* b = card()->find(std::string("buttons/") + button);
    REQUIRE(b != nullptr);
    const ui::IRect r = b->rect();
    press({static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)});
    CHECK(card() == nullptr);
  }
  // To a song; `button`: this one has changes, and that is what is said of them.
  void fly(const std::string& dir, const char* button = nullptr) {
    if (!layer().out()) out();
    click(on(dir));
    pump();
    if (button != nullptr) say(button);
    CHECK(card() == nullptr);
    REQUIRE(until([&] { return views::sameFolder(ctx().projectDir(), dir) && arrived(); }));
    REQUIRE(until([&] { return front().context().songSpace()->arriving.expired(); }));
    pass(0.1);
  }
  ProjectTab& front() { return app->front(); }
  bool arrived() { return !app->flight().on && layer().covered() == 0.0f && !view().animatingView(); }
};

std::string pathText(const std::string& dir) {
  std::ifstream in(pathFromUtf8(dir) / "project.pqd", std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}
void damage(const std::string& dir) { std::ofstream(pathFromUtf8(dir) / "project.pqd", std::ios::binary | std::ios::trunc) << "{\"schemaVersion\": 1, \"tra"; }

}  // namespace

TEST_CASE("song flight (SS.3): read on the way there; the song plays until the other's tab is up, which has it lying where its island lay") {
  Songs a;
  a.change(a.ctx());
  ProjectLink& left = *a.app->front().link();
  REQUIRE(left.waitSettled(20.0));
  SDL_Delay(200);
  a.ctx().play();
  REQUIRE(a.until([&] { return left.playhead().playing && left.playhead().tick > 0; }));
  const doc::Snapshot was = a.ctx().doc();
  a.click(a.on(a.moth));
  a.pump();
  REQUIRE(a.app->flight().on);
  a.say("keep");
  REQUIRE(a.until([&] { return a.app->flight().ready; }));
  CHECK(a.view().animatingView());  // (small songs: read long before the view is there)
  CHECK(a.names() == "Night drive*");
  CHECK(left.playhead().playing);
  ui::Rect island{};
  REQUIRE(a.until([&] {
    if (a.app->front().id() != a.first) return true;
    CHECK(left.playhead().playing);
    const ui::Vec2 mid = a.on(a.moth);  // (its middle; the same frame is the last one of this tab)
    island = {mid.x, mid.y, mid.x, mid.y};
    return false;
  }));
  CHECK(a.names() == "Night drive | Moth*");
  CHECK(a.view().shown());
  CHECK_FALSE(left.playhead().playing);
  CHECK_FALSE(a.app->front().link()->playhead().playing);  // it waits to be played
  CHECK(hasTrack(a.ctx(), "Moth"));
  CHECK(a.layer().covered() > 0.0f);
  const auto master = a.layer().geo().song();
  const auto& v = a.view().canvas().view();
  const ui::IRect cv = a.view().canvas().rect();
  CHECK(std::fabs(cv.x + (master.cx() - v.x) * v.zoom - island.x0) < 0.5);
  CHECK(std::fabs(cv.y + (master.cy() - v.y) * v.zoom - island.y0) < 0.5);
  REQUIRE(a.until([&] { return a.arrived(); }));
  CHECK(a.framed());
  // The one that was left: in its tab with its changes and its undo step, inside its own song again.
  a.app->showTab(a.first);
  a.pump();
  CHECK(a.ctx().doc() == was);
  CHECK(a.ctx().dirty());
  CHECK(a.ctx().store().canUndo());
  CHECK_FALSE(a.layer().out());
  CHECK(a.dialogs.asked.empty());
  // … and back to it by the same way: that song is open already, nothing is read.
  a.app->showTab(a.app->tabs()[1].id);
  a.pump();
  a.out();
  a.click(a.on(a.drive));
  a.pump();
  CHECK(a.card() == nullptr);  // (this one has no changes)
  CHECK(a.app->flight().ready);
  REQUIRE(a.until([&] { return a.app->front().id() == a.first && a.arrived(); }));
  CHECK(a.app->tabCount() == 2);
  CHECK(a.ctx().doc() == was);
}

TEST_CASE("song flight (SS.7): zoomed into, the song comes up as close as its picture was, and stays so") {
  Songs a;
  const auto window = [&] {
    for (ui::Widget* w = &a.view(); w != nullptr; w = w->parent())
      if (auto* f = dynamic_cast<ui::FloatingWindow*>(w)) return f;
    return static_cast<ui::FloatingWindow*>(nullptr);
  };
  SUBCASE("in its place") { CHECK(window() == nullptr); }
  SUBCASE("in a window as large as the app's (another size than the new tab's has at first)") {
    views::ViewPrefs p = a.ctx().viewPrefs();
    p.circuitMode = views::CircuitMode::Floating;
    a.ctx().setViewPrefs(p);
    a.pass(0.6);
    REQUIRE(window() != nullptr);
    window()->setFilled(true);
    a.pass(0.5);
    a.out();
  }
  const auto scale = [&] { return static_cast<double>(a.view().canvas().deviceScale()); };  // device px of a world unit
  const auto middle = [&] {
    const ui::IRect cv = a.view().canvas().rect();
    const auto& v = a.view().canvas().view();
    const double k = 0.5 * v.zoom / scale();
    return std::pair{v.x + cv.w * k / v.zoom, v.y + cv.h * k / v.zoom};
  };
  // Its middle in the middle, a little less than all of it.
  const uint32_t i = a.app->front().context().songSpace()->map().find(a.moth);
  const auto r = a.layer().geo().rect(i);
  auto v = a.view().canvas().view();
  v.zoom *= 0.9 / a.layer().closeness(i);
  a.view().canvas().setView(v);
  v.x += r.cx() - middle().first, v.y += r.cy() - middle().second;
  a.view().canvas().setView(v);
  a.pass(0.5);
  CHECK_FALSE(a.app->flight().on);
  const ui::IRect cv = a.view().canvas().rect();
  while (a.layer().closeness(i) < 1.4) {
    a.view().canvas().zoomAt({static_cast<float>(cv.x) + 0.5f * static_cast<float>(cv.w), static_cast<float>(cv.y) + 0.5f * static_cast<float>(cv.h)}, 1.1);
    a.pump();
  }
  CHECK_FALSE(a.app->flight().on);
  const double w = r.w() * scale(), h = r.h() * scale();
  REQUIRE(a.until([&] { return a.app->front().id() != a.first; }));
  CHECK(a.names() == "Night drive | Moth*");
  const auto placed = [&] {
    CHECK(a.view().canvas().rect() == cv);
    const auto master = a.layer().geo().song();
    CHECK(std::min(std::fabs(master.w() * scale() - w), std::fabs(master.h() * scale() - h)) < 1.0);  // as large as its place lets it
    CHECK((master.w() * scale() < w + 1.0 && master.h() * scale() < h + 1.0));
    CHECK(std::fabs(master.cx() - middle().first) * scale() < 1.0);
    CHECK(std::fabs(master.cy() - middle().second) * scale() < 1.0);
  };
  placed();
  a.pump();
  placed();
  REQUIRE(a.until([&] { return a.arrived(); }));
  a.pass(0.5);
  placed();
}

TEST_CASE("song flight (SS.3): a file that cannot be read: nothing is closed, nothing stops, the view is back among the songs") {
  Songs a;
  a.change(a.ctx());
  ProjectLink& left = *a.app->front().link();
  REQUIRE(left.waitSettled(20.0));
  a.ctx().play();
  REQUIRE(a.until([&] { return left.playhead().playing; }));
  const doc::Snapshot was = a.ctx().doc();
  SUBCASE("damaged") { damage(a.moth); }
  SUBCASE("gone since the folder was read") { fs::rename(pathFromUtf8(a.moth) / "project.pqd", a.home / "elsewhere.pqd"); }
  a.click(a.on(a.moth));
  a.pump();
  CHECK(a.app->flight().on);
  REQUIRE(a.until([&] { return !a.app->flight().on && !a.view().animatingView(); }));
  CHECK(a.names() == "Night drive*");
  CHECK(a.layer().out());
  CHECK(a.card() == nullptr);  // (it asked, and nobody answered: there is nothing to answer any more)
  CHECK(a.ctx().status().find("Could not open") != std::string::npos);
  CHECK(left.playhead().playing);
  CHECK(a.ctx().doc() == was);
  CHECK(a.ctx().store().canUndo());
  if (const uint32_t i = a.ctx().songSpace()->map().find(a.moth); a.layer().whyNot(i) != nullptr) CHECK(a.layer().whyNot(i)->find("Could not open") == 0);
  else CHECK_FALSE(a.ctx().songSpace()->map()[i].here);  // (looked at again meanwhile: it is no song any more)
}

TEST_CASE("song flight (SS.3): what is done with the window meanwhile ends it: the tabs, New, closing, quitting") {
  Songs a;
  a.click(a.on(a.moth));
  a.pump();
  REQUIRE(a.app->flight().on);
  a.pass(0.2);
  const auto over = [&](const std::string& tabs) {
    CHECK_FALSE(a.app->flight().on);
    a.pass(2.0);
    SDL_Delay(20);
    a.pass(0.1);
    CHECK(a.names() == tabs);
  };
  SUBCASE("New") {
    a.app->newTab();
    a.pump();
    over("Night drive | Untitled*");
  }
  SUBCASE("another project opened from the browser") {
    a.app->openTab(a.lift);
    a.pump();
    over("Night drive | Slow lift*");
  }
  SUBCASE("this one closed") {
    a.app->closeTab(0);
    a.pump();
    over("Untitled*");
  }
  SUBCASE("closing it, and then not") {
    a.change(a.ctx());
    a.app->closeTab(0);
    a.pump();
    CHECK(a.dialogs.asked == std::vector<std::string>{"Night drive"});
    over("Night drive*");
    CHECK(a.layer().out());
    CHECK_FALSE(a.view().levels().back().kind == ProjectPatchView::Level::Kind::Away);
  }
  SUBCASE("quitting, and then not") {
    a.change(a.ctx());
    CHECK_FALSE(a.askQuit());
    over("Night drive*");
  }
  SUBCASE("quitting") {
    CHECK(a.askQuit());
    CHECK_FALSE(a.app->flight().on);
  }
  SUBCASE("the window gone without a word") { a.app.reset(); }  // (its read is waited for, what that posts is dropped)
}

TEST_CASE("song flight (SS.3): the newest song wins; one saved while the view was on its way comes as it was saved") {
  Songs a;
  const std::string untitled = "Slow lift";
  a.click(a.on(a.moth));
  a.pump();
  SUBCASE("another one, on the way") {
    a.pass(0.05);
    a.click(a.on(a.lift));
    a.pump();
    REQUIRE(a.until([&] { return a.app->tabCount() == 2 && a.arrived(); }));
    CHECK(a.names() == "Night drive | Slow lift*");
    a.pass(1.0);
    CHECK(a.app->tabCount() == 2);
  }
  SUBCASE("saved meanwhile") {
    REQUIRE(a.until([&] { return a.app->flight().ready; }));
    SimulatedTransport t{[] { return 0.0; }};
    views::ViewContext c(t);
    REQUIRE(c.openProject(a.moth).ok());
    auto e = doc::ops::createTrack(*c.doc(), c.store().ids(), doc::TrackKind::Midi, {}, "Later");
    REQUIRE(e.ok());
    REQUIRE(c.store().dispatch(e->command).ok());
    REQUIRE(c.saveProject().ok());
    REQUIRE(a.app->tabCount() == 1);
    REQUIRE(a.until([&] { return a.app->tabCount() == 2 && a.arrived(); }));
    CHECK(hasTrack(a.ctx(), "Later"));
  }
  SUBCASE("saved as that one meanwhile, over it: it is there already") {
    REQUIRE(a.ctx().saveProjectAs(a.moth).ok());
    REQUIRE(a.until([&] { return !a.app->flight().on && a.arrived(); }));
    a.pass(1.0);
    CHECK(a.names() == "Moth*");
    CHECK(a.framed());
  }
}

TEST_CASE("song flight (SS.3): a recording ends with the click, as closing the tab ends it") {
  Songs a;
  ProjectLink& left = *a.app->front().link();
  auto e = doc::ops::createTrack(*a.ctx().doc(), a.ctx().store().ids(), doc::TrackKind::Audio, {}, "Voice");
  REQUIRE(e.ok());
  REQUIRE(a.ctx().store().dispatch(e->command).ok());
  REQUIRE(a.ctx().store().dispatch(doc::SetTrackArm{e->tracks.at(0), true}).ok());
  a.pump();
  REQUIRE(left.waitSettled(20.0));
  left.record(0);
  REQUIRE(a.until([&] { return left.recordingActive() && left.playhead().playing && left.playhead().tick > 0; }));
  a.click(a.on(a.moth));
  CHECK(left.recordingActive());  // (not from inside the click)
  a.pump();
  CHECK_FALSE(left.recordingActive());
  CHECK_FALSE(left.takeWaits());
  CHECK(a.app->flight().on);
  a.say("keep");  // (what was recorded is in the song by now, and asked about with the rest)
  CHECK(a.names() == "Night drive*");
  REQUIRE(a.until([&] { return a.app->tabCount() == 2 && a.arrived(); }));
  CHECK(a.names() == "Night drive | Moth*");
}

TEST_CASE("song flight (SS.3): the untouched empty project gives its place, as for an opened one") {
  Songs a;
  a.app->newTab();
  a.pump();
  REQUIRE(a.names() == "Night drive | Untitled*");
  a.out();
  a.click(a.on(a.moth));
  a.pump();
  REQUIRE(a.until([&] { return a.names() == "Night drive | Moth*" && a.arrived(); }));
  CHECK(a.framed());
  CHECK(hasTrack(a.ctx(), "Moth"));
}

TEST_CASE("song flight (AU1225 B5): the link and the circuits of a tab share one cable plan of its song") {
  App a;
  const std::string moth = a.saved("Moth");
  a.change(a.ctx());  // (it keeps its tab)
  const uint64_t made = doc::cablePlansMade();
  a.app->openTab(moth);
  a.pump();
  REQUIRE(a.app->tabCount() == 2);
  REQUIRE(hasTrack(a.ctx(), "Moth"));
  REQUIRE(a.ctx().cablePlan() != nullptr);
  // The one of the empty project its link starts with: the song's is made where it is read (OPT I7; it was 2 here).
  CHECK(doc::cablePlansMade() - made == 1);
}

TEST_CASE("song flight (SS.8): the cable plan is made on the way there, none where the song opens") {
  Songs a;
  SUBCASE("in a tab of its own") {
    const uint64_t made = doc::cablePlansMade();
    a.fly(a.moth);
    CHECK(a.names() == "Night drive | Moth*");
    REQUIRE(a.ctx().cablePlan() != nullptr);
    CHECK(doc::cablePlansMade() - made == 1);  // the one of the empty project its link starts with
    CHECK(a.ctx().deviceLibrary() == a.app->tabById(a.first)->context().deviceLibrary());  // one for all tabs
  }
  SUBCASE("in the place of an untouched one") {
    a.app->newTab();
    a.pump();
    a.out();
    REQUIRE(a.ctx().cablePlan() != nullptr);
    const uint64_t made = doc::cablePlansMade();
    a.fly(a.moth);
    CHECK(a.names() == "Night drive | Moth*");
    REQUIRE(a.ctx().cablePlan() != nullptr);
    CHECK(doc::cablePlansMade() == made);
  }
}

// ---- SS.4: what becomes of the song that was left ------------------------------------------------------------------------

TEST_CASE("song flight (SS.4): Keep It Open: in its tab as it is; Save and Go: saved") {
  Songs a;
  a.change(a.ctx());
  const doc::Snapshot was = a.ctx().doc();
  const std::string file = pathText(a.drive);
  bool keep = false;
  SUBCASE("keep") { keep = true; }
  SUBCASE("save") {}
  a.fly(a.moth, keep ? "keep" : "save");
  CHECK(a.names() == "Night drive | Moth*");
  CHECK((pathText(a.drive) == file) == keep);
  a.app->showTab(a.first);
  a.pump();
  CHECK(a.ctx().doc() == was);
  CHECK(a.ctx().dirty() == keep);
  CHECK(a.ctx().store().canUndo());
  CHECK(a.dialogs.asked.empty());
}

TEST_CASE("song flight (SS.4): Don't Save: the tab goes once the other song is there and lies still, nothing is asked again") {
  Songs a;
  a.change(a.ctx());
  const std::string file = pathText(a.drive);
  a.click(a.on(a.moth));
  a.pump();
  a.say("discard");
  SUBCASE("and that is that") {
    REQUIRE(a.until([&] {
      if (a.app->tabCount() == 1 && a.app->front().id() == a.first) return false;
      if (!a.app->front().context().songSpace()->arriving.expired()) CHECK(a.names() == "Night drive | Moth*");
      return a.app->tabCount() == 1;
    }));
    CHECK(a.names() == "Moth*");
    CHECK(a.framed());
    CHECK(a.ctx().status() == "Opened Moth");
  }
  SUBCASE("not under somebody's hands: closing a large song takes a moment") {
    REQUIRE(a.until([&] { return a.app->tabCount() == 2; }));
    const auto moved = [] {
      SDL_Event e{};
      e.type = SDL_EVENT_MOUSE_MOTION;
      REQUIRE(SDL_PushEvent(&e));
    };
    for (const uint64_t end = SDL_GetTicksNS() + 1'500'000'000; SDL_GetTicksNS() < end; SDL_Delay(5)) moved(), a.pass(1.0 / 60.0);
    CHECK(a.names() == "Night drive | Moth*");
    CHECK(a.app->front().context().songSpace()->arriving.expired());
    CHECK(a.until([&] { return a.app->tabCount() == 1; }));
  }
  SUBCASE("gone back to before it has: it stays, with its changes") {
    REQUIRE(a.until([&] { return a.app->tabCount() == 2; }));
    a.app->showTab(a.first);
    a.pump();
    a.pass(1.0);
    SDL_Delay(200);
    a.pass(0.2);
    CHECK(a.names() == "Night drive* | Moth");
    CHECK(a.ctx().dirty());
  }
  SUBCASE("quitting before it has gone") {
    REQUIRE(a.until([&] { return a.app->tabCount() == 2; }));
    CHECK(a.askQuit());
  }
  SUBCASE("changed once more on the way: it stays") {
    a.pass(0.1);
    const doc::Snapshot was = a.ctx().doc();
    a.change(a.ctx(), 8);
    REQUIRE(a.ctx().doc() != was);
    REQUIRE(a.until([&] { return a.app->tabCount() == 2 && a.arrived(); }));
    a.pass(1.0);
    SDL_Delay(100);
    a.pass(0.1);
    CHECK(a.names() == "Night drive | Moth*");
    CHECK(a.app->tabs()[0].changed);
  }
  SUBCASE("the other song turns out not to open: it is all there") {
    REQUIRE(a.until([&] { return a.app->flight().ready; }));
    damage(a.moth);  // (read again as the view has landed)
    REQUIRE(a.until([&] { return !a.app->flight().on && !a.view().animatingView(); }));
    CHECK(a.names() == "Night drive*");
    CHECK(a.ctx().dirty());
    CHECK(a.ctx().store().canUndo());
    CHECK(a.layer().out());
  }
  CHECK(pathText(a.drive) == file);
  CHECK(a.dialogs.asked.empty());
}

TEST_CASE("song flight (SS.4): a song without changes stays as the way back, until a third one has come") {
  Songs a;
  a.fly(a.moth);
  CHECK(a.names() == "Night drive | Moth*");
  SUBCASE("on to a third: the first goes") {
    a.fly(a.lift);
    CHECK(a.until([&] { return a.app->tabCount() == 2; }));
    CHECK(a.names() == "Moth | Slow lift*");
    a.fly(a.drive);
    CHECK(a.until([&] { return a.app->tabCount() == 2; }));
    CHECK(a.names() == "Slow lift | Night drive*");
  }
  SUBCASE("back, and there again: both stay") {
    a.fly(a.drive);
    a.fly(a.moth);
    CHECK(a.names() == "Night drive | Moth*");
  }
  SUBCASE("changed since, in its tab: it stays") {
    a.change(a.app->tabById(a.first)->context());
    a.fly(a.lift);
    a.pass(0.5);
    CHECK(a.names() == "Night drive | Moth | Slow lift*");
  }
  SUBCASE("shown since by its tab: it is no way back any more, and stays") {
    a.app->showTab(a.first);
    a.pump();
    a.app->showTab(a.app->tabs()[1].id);
    a.pump();
    a.fly(a.lift);
    a.pass(0.5);
    CHECK(a.names() == "Night drive | Moth | Slow lift*");
  }
  SUBCASE("closed by hand: nothing is left to close") {
    a.app->closeTab(a.first);
    a.pump();
    a.fly(a.lift);
    CHECK(a.names() == "Moth | Slow lift*");
  }
  CHECK(a.dialogs.asked.empty());
}

TEST_CASE("song flight (SS.4): what is done with the window while it asks: the card goes, the song stays; an untitled one") {
  Songs a;
  a.change(a.ctx());
  const doc::Snapshot was = a.ctx().doc();
  a.click(a.on(a.moth));
  a.pump();
  REQUIRE(a.until([&] { return a.card() != nullptr; }));
  SUBCASE("a project dropped on it") {
    a.app->openTab(a.lift);
    a.pump();
    CHECK(a.names() == "Night drive | Slow lift*");
  }
  SUBCASE("quitting, and then not") {
    CHECK_FALSE(a.askQuit());
    CHECK(a.dialogs.asked == std::vector<std::string>{"Night drive"});  // (the window itself still asks in the system's box)
    CHECK(a.card() == nullptr);
  }
  SUBCASE("Save, but there is nothing to save to any more") {
    std::error_code ec;
    fs::remove_all(pathFromUtf8(a.drive), ec);
    std::ofstream(pathFromUtf8(a.drive)) << "in the way";
    a.say("save");
  }
  CHECK_FALSE(a.app->flight().on);
  a.pass(1.0);
  views::ViewContext& c = a.app->tabById(a.first)->context();
  CHECK(c.doc() == was);
  CHECK(c.dirty());
  CHECK(hasTrack(c, "Moth") == false);
}

TEST_CASE("song flight (SS.4): Don't Save for an untitled song: it is gone, as closing its tab leaves it") {
  Songs a;
  a.app->newTab();
  a.pump();
  a.change(a.ctx());
  a.fly(a.moth, "discard");
  REQUIRE(a.until([&] { return a.app->tabCount() == 2; }));
  CHECK(a.names() == "Night drive | Moth*");
  CHECK(a.dialogs.asked.empty());
}

TEST_CASE("song flight (SS.3): the flight by itself: one read at a time, each heard once, at the end none") {
  const fs::path home = freshDir("pq_ss3_");
  std::vector<std::string> dirs;
  for (int i = 0; i < 6; ++i) {
    dirs.push_back(utf8(home / ("Song " + std::to_string(i))));
    REQUIRE(doc::saveProject(dirs.back(), doc::DocumentStore{}).ok());
  }
  std::mutex mutex;
  std::vector<std::function<void()>> posted;
  const auto run = [&] {
    std::vector<std::function<void()>> now;
    {
      const std::lock_guard lock(mutex);
      now.swap(posted);
    }
    for (const auto& f : now) f();
  };
  std::vector<std::string> opened, stopped;
  bool wanted = true;
  std::string refuse;
  auto flight = std::make_unique<SongFlight>(SongFlight::Host{
      [&](std::function<void()> fn) {
        const std::lock_guard lock(mutex);
        posted.push_back(std::move(fn));
      },
      [&](const std::string& dir) { return dir == dirs[5]; }, [] {},
      [&](const SongFlight::Flight& f, ReadProject* read) {
        opened.push_back(utf8(pathFromUtf8(f.path).filename()) + (read != nullptr && read->project.project ? " read" : ""));
        return refuse;
      }});
  const auto to = [&](const std::string& dir, bool set = false) {
    flight->start({.path = dir, .liveSet = set, .begin = [] {}, .arriving = [&] { return wanted; }, .stopped = [&](const std::string& why) { stopped.push_back(why); }});
  };
  const auto read = [&] {
    for (int i = 0; i < 5000 && !flight->state().ready; ++i) SDL_Delay(1), run();
    REQUIRE(flight->state().ready);
  };
  for (int i = 0; i < 5; ++i) to(dirs[static_cast<size_t>(i)]);  // each takes the place of the last
  flight->land();
  for (int i = 0; i < 5000 && opened.empty(); ++i) SDL_Delay(1), run();
  CHECK(opened == std::vector<std::string>{"Song 4 read"});
  CHECK(stopped.empty());
  CHECK_FALSE(flight->state().on);
  opened.clear();
  to(dirs[5]);  // open in a tab
  CHECK(flight->state().ready);
  CHECK(opened.empty());
  flight->land();
  CHECK(opened == std::vector<std::string>{"Song 5"});
  opened.clear();
  to(dirs[0]);
  read();
  CHECK(flight->state().read == 1.0f);
  SUBCASE("nobody waits for it any more") {
    wanted = false;
    flight->land();
    CHECK(opened.empty());
    CHECK(stopped.empty());
  }
  SUBCASE("it is read, but no tab can be made") {
    refuse = "no engine";
    flight->land();
    CHECK(opened.size() == 1);
    CHECK(stopped == std::vector<std::string>{"no engine"});
  }
  SUBCASE("ended") {
    flight->end();
    CHECK(stopped == std::vector<std::string>{""});
    flight->land();
    CHECK(opened.empty());
  }
  SUBCASE("cancelled") {
    flight->cancel();
    flight->end();
    flight->land();
    CHECK(stopped.empty());
    CHECK(opened.empty());
  }
  SUBCASE("a Live Set: nothing to read") {
    to(utf8(home / "Boats.als"), true);
    CHECK(flight->state().ready);
    flight->land();
    CHECK(opened == std::vector<std::string>{"Boats.als"});
  }
  CHECK_FALSE(flight->state().on);
  to(dirs[1]);
  flight.reset();  // in the middle of a read
  run();
  CHECK(opened.size() <= 1);
  std::error_code ec;
  fs::remove_all(home, ec);
}

TEST_CASE("song flight (SS.8): what is made of a song on the reading thread is what its circuits ask for first, the same as made there; nothing outlives the library") {
  const fs::path home = freshDir("pq_ss8_");
  const std::string dir = utf8(home / "Song");
  std::shared_ptr<const doc::DeviceLibrary> lib;
  {
    auto loaded = loadDeviceLibrary();
    REQUIRE(loaded.ok());
    lib = std::move(*loaded);
  }
  const std::weak_ptr<const doc::DeviceLibrary> alive = lib;
  SimulatedTransport t{[] { return 0.0; }};
  {
    views::ViewContext c(t);
    c.setDeviceLibrary(lib.get());
    for (const char* name : {"Bass", "Voice"}) {
      auto e = doc::ops::createTrack(*c.doc(), c.store().ids(), doc::TrackKind::Audio, {}, name);
      REQUIRE(e.ok());
      REQUIRE(c.store().dispatch(e->command).ok());
      const doc::TrackId track = e->tracks.at(0);
      auto eq = doc::ops::addDevice(*c.doc(), c.store().ids(), track, "module:eq", doc::DeviceKind::AudioEffect);
      REQUIRE(eq.ok());
      REQUIRE(c.store().dispatch(eq->command).ok());
    }
    REQUIRE(c.saveProjectAs(dir).ok());
  }
  std::mutex mutex;
  std::vector<std::function<void()>> posted;
  const auto run = [&] {
    std::vector<std::function<void()>> now;
    {
      const std::lock_guard lock(mutex);
      now.swap(posted);
    }
    for (const auto& f : now) f();
  };
  std::optional<ReadProject> got;
  auto flight = std::make_unique<SongFlight>(SongFlight::Host{
      [&](std::function<void()> fn) {
        const std::lock_guard lock(mutex);
        posted.push_back(std::move(fn));
      },
      [](const std::string&) { return false; }, [] {},
      [&](const SongFlight::Flight&, ReadProject* read) {
        REQUIRE(read != nullptr);
        got = std::move(*read);
        return std::string();
      },
      lib});
  const auto start = [&] { flight->start({.path = dir, .begin = [] {}, .arriving = [] { return true; }, .stopped = [](const std::string& why) { FAIL_CHECK(why); }}); };
  const uint64_t made = doc::cablePlansMade();
  start();
  for (int i = 0; i < 5000 && !flight->state().ready; ++i) SDL_Delay(1), run();
  flight->land();
  REQUIRE(got.has_value());
  CHECK(got->devices == lib);
  const std::weak_ptr<const doc::CablePlan> plan = got->plan;
  const std::weak_ptr<const doc::LoweredProject> lowered = got->lowered;
  REQUIRE_FALSE(plan.expired());
  REQUIRE_FALSE(lowered.expired());
  {
    views::ViewContext c(t);
    SUBCASE("of the very song") {
      c.setDeviceLibrary(lib.get());
      got->giveTo(c, got->project.project);
      c.openProject(dir, std::move(got->project), got->repairs);
      CHECK(c.cablePlan() == plan.lock());
      const auto low = c.viewLowering();
      REQUIRE(low.ok());
      CHECK(*low == lowered.lock());
      CHECK(doc::cablePlansMade() == made);  // (this thread's)
      const doc::CablePlan fresh(*c.doc(), *lib);
      const auto params = c.cablePlan()->params(*c.doc()), freshParams = fresh.params(*c.doc());
      REQUIRE(params.size() == freshParams.size());
      CHECK_FALSE(params.empty());
      for (size_t i = 0; i < params.size(); ++i) {
        CHECK(params[i].key == freshParams[i].key);
        CHECK(params[i].value == freshParams[i].value);
      }
      CHECK(c.cablePlan()->wireStates().size() == fresh.wireStates().size());
      const auto again = doc::lower(*c.doc(), doc::viewLowerOptions(lib.get()));
      REQUIRE(again.ok());
      const doc::LoweredProject& is = **low;
      CHECK(is.trackIds == again->trackIds);
      CHECK(is.master == again->master);
      CHECK(is.wires.size() == again->wires.size());
      REQUIRE(is.params.size() == again->params.size());
      for (size_t i = 0; i < is.params.size(); ++i) {
        CHECK(is.params[i].key == again->params[i].key);
        CHECK(is.params[i].value == again->params[i].value);
      }
      REQUIRE(is.patches.size() == again->patches.size());
      for (size_t i = 0; i < is.patches.size(); ++i) CHECK(is.patches[i]->patch.nodeCount() == again->patches[i]->patch.nodeCount());
    }
    SUBCASE("changed on the way in (a sample found elsewhere): made anew") {
      c.setDeviceLibrary(lib.get());
      const std::shared_ptr<const doc::LoweredProject> was = got->lowered;
      got->giveTo(c, got->project.project);
      c.openProject(dir, std::move(got->project), got->repairs);
      auto e = doc::ops::createTrack(*c.doc(), c.store().ids(), doc::TrackKind::Midi, {}, "Later");
      REQUIRE(e.ok());
      REQUIRE(c.store().dispatch(e->command).ok());
      const auto low = c.viewLowering();
      REQUIRE(low.ok());
      CHECK(*low != was);
      CHECK((*low)->trackIds.size() > was->trackIds.size());
    }
    SUBCASE("a tab with a library of its own takes nothing of it") {
      auto own = loadDeviceLibrary();
      REQUIRE(own.ok());
      c.setDeviceLibrary(own->get());
      const std::shared_ptr<const doc::LoweredProject> was = got->lowered;
      got->giveTo(c, got->project.project);
      c.openProject(dir, std::move(got->project), got->repairs);
      const auto low = c.viewLowering();
      REQUIRE(low.ok());
      CHECK(*low != was);
      c.setDeviceLibrary(nullptr);  // (it goes before the context)
    }
  }
  got.reset();
  CHECK(plan.expired());
  CHECK(lowered.expired());
  // Given up, and the app gone, in the middle of it: what is still being made holds its library.
  start();
  flight->cancel();
  start();
  lib.reset();
  flight.reset();
  run();
  CHECK(alive.expired());
  CHECK_FALSE(got.has_value());
  std::error_code ec;
  fs::remove_all(home, ec);
}
