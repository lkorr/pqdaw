// SS.1: the songs around the open one in the circuit (project_patch/space_layer.h): out past Master and in again, another song opened from
// there, places by hand, the orders, all through the window's events, on a real folder in %TEMP%. The places themselves:
// tests/library/test_song_map.cpp; the geometry: test_space_geo.cpp.

#include "islands_ui.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

#include "../../src/views/src/project_patch/space_layer.h"
#include "pq/core/file_io.h"
#include "pq/views/project_tabs.h"
#include "pq/views/song_picture.h"
#include "pq/views/song_pictures.h"
#include "pq/views/song_space.h"

using namespace islands_ui;
namespace fs = std::filesystem;
using library::SongArrange;
using library::SongBox;
using library::SongMap;

namespace {

std::string utf8(const fs::path& p) {
  const std::u8string s = p.u8string();
  return {s.begin(), s.end()};
}

// The app's tabs, as far as a song is opened with them: in place, as in a window whose project nobody touched. A flight goes as the app's does
// (src/app/src/song_flight.h; the real one: tests/app/test_song_flight.cpp): what is asked is done when the event in hand is over (run()).
struct Tabs final : ProjectTabs {
  std::vector<std::string> asked;
  std::function<void(const std::string&)> open;
  std::vector<std::function<void()>> posted;
  std::optional<Flight> to;
  bool landed = false;
  bool behind = false;  // another project's tab is shown
  float read = 1.0f;  // of any file, at once
  std::string why;    // … and it does not open
  std::vector<std::string> given;  // flights that were cancelled
  std::vector<bool> discarded;     // of each that arrived: this project is closed then
  void run() {
    for (int i = 0; i < 8 && !posted.empty(); ++i)
      for (const std::function<void()>& f : std::exchange(posted, {})) f();
  }
  void flyTo(Flight f) override {
    posted.push_back([this, f] {
      to = f, landed = false;
      f.begin();
      arrive();
    });
  }
  FlightState flight() const override { return {to.has_value(), read >= 1.0f, read}; }
  void land() override {
    posted.push_back([this] {
      landed = to.has_value();
      arrive();
    });
  }
  void cancelFlight() override {
    if (to) given.push_back(utf8(pathFromUtf8(std::exchange(to, std::nullopt)->path).filename()));
  }
  void arrive() {
    if (!to || read < 1.0f || (!landed && why.empty())) return;
    const Flight f = *std::exchange(to, std::nullopt);
    if (!why.empty()) return f.stopped(why);
    if (!f.arriving()) return;
    discarded.push_back(f.discards());
    if (f.liveSet) importTab(f.path);
    else openTab(f.path);
  }
  std::vector<Tab> tabs() const override { return {}; }
  size_t tabCount() const override { return 1; }
  bool shows(const ViewContext&) const override { return !behind; }
  void put(bool behindAnother) {
    behind = behindAnother;
    notifyTabs();
  }
  void showTab(uint32_t) override {}
  void stepTab(int) override {}
  void closeTab(uint32_t) override {}
  void newTab() override {}
  void openTab(std::string dir) override {
    asked.push_back("open " + utf8(pathFromUtf8(dir).filename()));
    if (open) open(dir);
    notifyTabs();
  }
  void importTab(std::string als) override { asked.push_back("import " + utf8(pathFromUtf8(als).filename())); }
  void recoverTabs(Sessions, Sessions) override {}
  std::string projectOpenIn(std::string_view, const ViewContext&) const override { return {}; }
};

// Songs/2026: Night drive (open), Moth, Glass harbour, Slow lift; Songs/2025: Tin roof, an Ableton Live Set.
struct Disk {
  fs::path songs, kept;
  Tabs tabs;
  std::mutex mutex;
  std::vector<std::function<void()>> posted;  // the app's event queue
  std::shared_ptr<SongSpace> space;           // (gone before that: its worker posts)
  explicit Disk(const std::string& tag) {
    const fs::path base = pathFromUtf8(pq::views::test::tempDir("songs_" + tag));
    songs = base / "Songs", kept = base / "kept" / "songs.json";
    fs::create_directories(kept.parent_path());
    for (const char* s : {"2026/Glass harbour", "2026/Slow lift", "2025/Tin roof"}) write(songs / s / "project.pqd");
    write(songs / "2025" / "Paper boats.als");
  }
  static void write(const fs::path& p) {
    fs::create_directories(p.parent_path());
    REQUIRE(writeFileAtomic(p, "{}", 2).ok());
  }
  // Every file in the songs folder with its size and time.
  std::map<std::string, std::pair<uintmax_t, fs::file_time_type>> files() const {
    std::map<std::string, std::pair<uintmax_t, fs::file_time_type>> all;
    for (const fs::directory_entry& e : fs::recursive_directory_iterator(songs))
      if (e.is_regular_file()) all[utf8(e.path())] = {e.file_size(), e.last_write_time()};
    return all;
  }
};

enum class How { Chosen, NotChosen, Worker, Pictures };

struct Songs : Disk, Ui {
  explicit Songs(const std::string& tag, How how = How::Chosen)
      : Disk(tag), Ui(true, false, [this, how](ViewContext& context) {
          REQUIRE(context.saveProjectAs(utf8(songs / "2026" / "Moth")).ok());
          REQUIRE(context.saveProjectAs(utf8(songs / "2026" / "Night drive")).ok());
          SongSpace::Poster post;
          if (how == How::Worker) post = [this](std::function<void()> fn) {
            const std::lock_guard lock(mutex);
            posted.push_back(std::move(fn));
          };
          space = std::make_shared<SongSpace>(kept, how == How::NotChosen ? std::string() : utf8(songs), std::move(post), how == How::Pictures ? kept.parent_path() / "pictures" : fs::path());
          context.setSongSpace(space);
          context.setProjectTabs(&tabs);
        }) {
    tabs.open = [this](const std::string& dir) { REQUIRE(ctx.openProject(dir).ok()); };
    open();
  }
  SpaceLayer& layer() const {
    REQUIRE(view().songsAround() != nullptr);
    return *view().songsAround();
  }
  const SongMap& map() const { return space->map(); }
  uint32_t id(const std::string& path) const {
    fs::path p = songs;
    for (const fs::path& part : fs::path(path)) p /= part;
    const uint32_t i = map().find(utf8(p));
    REQUIRE_MESSAGE(i != SongMap::kNone, path);
    return i;
  }
  const SongBox& now(const std::string& path) const { return map()[id(path)].now; }
  Vec2 dev(double x, double y) const {
    const View& v = canvas().view();
    const double k = canvas().deviceScale();  // (the zoom is in it)
    return {static_cast<float>(canvas().rect().x + (x - v.x) * k), static_cast<float>(canvas().rect().y + (y - v.y) * k)};
  }
  Vec2 on(const std::string& path) const {  // the middle of its island
    const SpaceRect r = layer().geo().rect(id(path));
    return dev(r.cx(), r.cy());
  }
  // The app's loop, until the camera has arrived and what is asked of the app was done.
  void rest() {
    for (int i = 0; i < 4; ++i) {
      tabs.run();
      d.advance(1.0);
    }
    REQUIRE_FALSE(view().animatingView());
    REQUIRE(tabs.posted.empty());
  }
  void pass(double seconds) {  // … for so long
    for (const double end = d.now() + seconds; d.now() < end;) {
      tabs.run();
      d.advance(0.01);
    }
  }
  void key(const char* k) {
    CHECK(d.press(k) != KeyResult::Unhandled);
    rest();
  }
  void outTo(const char* where_, const char* k = "Q") {
    for (int i = 0; i < 9 && where() != where_; ++i) key(k);  // (a layer that is not in view as a whole takes two)
    REQUIRE(where() == where_);
  }
  void clickAt(Vec2 p) {
    REQUIRE(canvas().rect().contains(p));
    d.click(p);
    d.step();
    rest();
  }
  // Right click, then through the submenus.
  void menu(Vec2 at, std::initializer_list<const char*> path) {
    d.click(at, mod::kNone, PointerButton::Right);
    d.step();
    pickFrom(path);
  }
  void pickFrom(std::initializer_list<const char*> path) {
    d.tree().layoutNow();
    auto* m = dynamic_cast<Menu*>(shell->overlay().top());
    REQUIRE(m != nullptr);
    for (const char* label : path) {
      int32_t row = -1;
      for (size_t i = 0; i < m->items().size() && row < 0; ++i)
        if (m->items()[i].label.starts_with(label)) row = static_cast<int32_t>(i);
      REQUIRE_MESSAGE(row >= 0, "no menu item " << label);
      REQUIRE(m->selectable(row));
      m->setHighlighted(row);
      if (label != *(path.end() - 1)) {
        m = m->openSubmenu();
        REQUIRE(m != nullptr);
        d.tree().layoutNow();
      }
    }
    CHECK(d.press("Return") == KeyResult::Widget);
    d.step();
    rest();
  }
  bool pump() {  // the event loop; false: nothing was posted
    std::vector<std::function<void()>> all;
    {
      const std::lock_guard lock(mutex);
      all.swap(posted);
    }
    for (const std::function<void()>& f : all) f();
    return !all.empty();
  }
  void pumpUntil(const std::function<bool()>& done) {
    for (int i = 0; i < 500 && !done(); ++i)
      if (!pump()) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(done());
  }
};

constexpr const char* kIn = "Songs > 2026 > Night drive";

}  // namespace

TEST_CASE("songs around (SS.1): Q goes on past the song, out to the songs folder; F is back in the song") {
  Songs u("out");
  CHECK(u.space->scans() == 0);  // the folder is not read for a circuit that is opened
  CHECK(u.where() == "Master");
  const View in = u.canvas().view();
  const size_t h = u.history();
  u.key("Q");
  CHECK(u.space->scans() == 1);
  CHECK(u.where() == "Songs > 2026");
  CHECK(u.layer().out());
  const SpaceRect all = u.layer().geo().rect(u.id("2026"));
  const Vec2 a = u.dev(all.x0, all.y0), b = u.dev(all.x1, all.y1);
  CHECK(u.canvas().rect().contains(a));  // all of the folder is in view
  CHECK(u.canvas().rect().contains(b));
  CHECK(b.x - a.x > 0.5f * static_cast<float>(u.canvas().rect().w));
  u.key("Q");
  CHECK(u.where() == "Songs");
  CHECK(u.layer().alone());
  (void)u.d.press("Q");  // nothing is around that
  u.rest();
  CHECK(u.where() == "Songs");
  u.key("F");
  CHECK(u.where() == kIn);
  CHECK(u.canvas().view() == in);  // the song's place in its world is what it was
  u.key("Escape");
  CHECK(u.where() == "Songs > 2026");
  CHECK(u.history() == h);
}

TEST_CASE("songs around (SS.1): the wheel goes out there and in again, the path bar too") {
  Songs u("wheel");
  u.outTo("Songs > 2026");
  u.key("F");
  const IRect cv = u.canvas().rect();
  const Vec2 mid{static_cast<float>(cv.x) + 0.5f * static_cast<float>(cv.w), static_cast<float>(cv.y) + 0.5f * static_cast<float>(cv.h)};
  std::vector<std::string> seen{u.where()};
  const auto turn = [&](float by, const std::string& until) {
    for (int i = 0; i < 80 && seen.back() != until; ++i) {
      (void)u.d.wheel(mid, by, 0.0f, mod::kCtrl);
      u.d.step();
      if (const std::string w = u.where(); w != seen.back()) seen.push_back(w);
    }
  };
  turn(-1.0f, "Songs");
  CHECK(seen == std::vector<std::string>{kIn, "Songs > 2026", "Songs"});
  u.key("F");
  u.outTo("Songs");
  u.click(u.bar("step0"));  // where the view is: all of it again
  u.rest();
  CHECK(u.where() == "Songs");
  u.key("F");
  u.click(u.bar("step1"));
  u.rest();
  CHECK(u.where() == "Songs > 2026");
  u.click(u.bar("inside1"));  // what is in the folder
  u.pickFrom({"Night drive"});
  CHECK(u.where() == kIn);
}

TEST_CASE("songs around (SS.1): a click goes one layer in, a double click all the way") {
  Songs u("in");
  u.outTo("Songs");
  const Vec2 moth = u.on("2026/Moth");
  SUBCASE("a click: into the folder it is in, nothing is opened") {
    u.clickAt(moth);
    CHECK(u.where() == "Songs > 2026");
    CHECK(u.tabs.asked.empty());
    u.clickAt(u.on("2026/Night drive"));  // the song that is open
    CHECK(u.where() == kIn);
    CHECK(u.tabs.asked.empty());
  }
  SUBCASE("a double click: opened") {
    u.d.doubleClick(moth);
    u.d.step();
    u.rest();
    CHECK(u.tabs.asked == std::vector<std::string>{"open Moth"});
    CHECK(u.where() == "Songs > 2026 > Moth");
  }
  SUBCASE("beside the islands: nothing, and a drag there moves the view") {
    const IRect cv = u.canvas().rect();
    const Vec2 p{static_cast<float>(cv.x) + 3.0f, static_cast<float>(cv.y) + 40.0f};
    const View was = u.canvas().view();
    u.clickAt(p);
    CHECK(u.canvas().view() == was);
    u.d.drag(p, {p.x + 60.0f, p.y + 20.0f});
    u.d.step();
    CHECK(u.canvas().view().x < was.x);
    CHECK_FALSE(u.space->map().canUndo());
  }
}

TEST_CASE("songs around (SS.1): a click on another song flies there, opens it and shows it, all of it") {
  Songs u("open");
  u.outTo("Songs > 2026");
  const Vec2 moth = u.on("2026/Moth");
  u.d.click(moth);
  u.d.step();
  CHECK(u.tabs.asked.empty());  // first the flight
  u.rest();
  CHECK(u.tabs.asked == std::vector<std::string>{"open Moth"});
  CHECK(u.tabs.given.empty());
  CHECK(sameFolder(u.ctx.projectDir(), utf8(u.songs / "2026" / "Moth")));
  CHECK(u.where() == "Songs > 2026 > Moth");
  CHECK(u.frames(song()));
  CHECK_FALSE(u.space->going);
  u.key("Q");  // and the one before lies beside it now
  CHECK(u.where() == "Songs > 2026");
  u.clickAt(u.on("2026/Night drive"));
  CHECK(u.where() == kIn);
}

TEST_CASE("songs around (SS.1): the other song's circuit comes up in the window this one was in") {
  Songs u("window");
  const auto window = [&]() -> FloatingWindow& {
    FloatingWindow* w = nullptr;
    for (Widget* p = u.view().parent(); p != nullptr && w == nullptr; p = p->parent()) w = dynamic_cast<FloatingWindow*>(p);
    REQUIRE(w != nullptr);
    return *w;
  };
  bool filled = false;
  SUBCASE("where it was put") {}
  SUBCASE("as large as the app") { filled = true; }
  const FloatingWindow::Geometry at{90.0f, 70.0f, 820.0f, 560.0f};
  window().setGeometry(at);
  window().setFilled(filled);
  u.d.step();
  u.tabs.open = [&](const std::string& dir) {  // the other tab's window is another one
    window().setFilled(!filled);
    window().setGeometry({200.0f, 160.0f, 640.0f, 420.0f});
    u.d.tree().layoutNow();
    REQUIRE(u.ctx.openProject(dir).ok());
  };
  u.outTo("Songs > 2026");
  u.clickAt(u.on("2026/Moth"));
  CHECK(u.where() == "Songs > 2026 > Moth");
  CHECK(window().filled() == filled);
  CHECK(window().geometry() == at);
  CHECK(u.frames(song()));  // … framed for that size
}

TEST_CASE("songs around (SS.1): a drag puts a song elsewhere, Ctrl+Z takes it back; no file and no edit of the song") {
  Songs u("drag");
  u.outTo("Songs > 2026");
  const auto files = u.files();
  const size_t h = u.history();
  const std::vector<std::string> all{"2026/Glass harbour", "2026/Moth", "2026/Night drive", "2026/Slow lift"};
  std::vector<SongBox> was;
  for (const std::string& s : all) was.push_back(u.now(s));
  const auto lies = [&] {
    std::vector<SongBox> v;
    for (const std::string& s : all) v.push_back(u.now(s));
    return v;
  };
  const SongBox b = u.map().bounds(u.id("2026"));
  // To the right edge of the folder: over that by half of itself, the ground grows with it.
  const auto dragTo = [&](const std::string& s, bool drop) {
    const Vec2 from = u.on(s), to{u.dev(u.layer().geo().rect(u.id("2026")).x1, 0.0).x - 1.0f, from.y};
    REQUIRE(u.canvas().rect().contains(from));
    REQUIRE(u.canvas().rect().contains(to));
    (void)u.d.move(from);
    (void)u.d.down(from);
    for (int i = 1; i <= 8; ++i) {
      const float t = static_cast<float>(i) / 8.0f;
      (void)u.d.move({from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t});
      u.d.step();
    }
    CHECK(u.layer().dragged() == u.id(s));
    const Vec2 at = u.on(s);  // it is under the pointer, the open song too
    CHECK(std::hypot(at.x - to.x, at.y - to.y) < 2.0f);
    if (!drop) CHECK(u.d.press("Escape") != KeyResult::Unhandled);
    (void)u.d.up(to);
    u.d.step();
    u.rest();
    CHECK(u.layer().dragged() == SongMap::kNone);
    CHECK_FALSE(u.layer().gliding());
  };
  SUBCASE("another song") {
    dragTo("2026/Moth", true);
    CHECK(u.now("2026/Moth").x > b.x + 0.5f * b.w);
    CHECK(u.map()[u.id("2026/Moth")].byHand);
    for (const char* s : {"2026/Glass harbour", "2026/Night drive", "2026/Slow lift"}) CHECK_FALSE(u.map()[u.id(s)].byHand);
    CHECK(u.where() == "Songs > 2026");
    CHECK(fs::exists(u.kept));
    CHECK(u.d.press("Ctrl+Z") != KeyResult::Unhandled);
    u.rest();
    CHECK(lies() == was);
    CHECK(u.d.press("Ctrl+Y") != KeyResult::Unhandled);
    u.rest();
    CHECK(u.now("2026/Moth").x > b.x + 0.5f * b.w);
  }
  SUBCASE("the open song") {
    const SpaceRect stands = u.layer().geo().song();
    dragTo("2026/Night drive", true);
    CHECK(u.now("2026/Night drive").x > b.x + 0.5f * b.w);
    CHECK(u.layer().geo().song() == stands);  // (the world is its own: the others went)
  }
  SUBCASE("Esc") {
    const View view = u.canvas().view();
    dragTo("2026/Moth", false);
    CHECK(lies() == was);
    CHECK(u.canvas().view() == view);
    CHECK_FALSE(u.map().canUndo());
  }
  SUBCASE("a folder, on the ground around it") {
    u.outTo("Songs");
    const SongBox at = u.now("2025"), other = u.now("2026");
    const Vec2 from = u.on("2025");
    u.d.drag(from, {from.x + 30.0f, from.y + 12.0f}, 6);
    u.d.step();
    u.rest();
    CHECK_FALSE(u.now("2025") == at);
    CHECK(u.now("2026").w == other.w);
    CHECK(library::apart(u.now("2025"), u.now("2026"), 0.0f));
    CHECK(lies() == was);  // what is in the folders is as it was
  }
  CHECK(u.files() == files);
  CHECK(u.history() == h);
}

TEST_CASE("songs around (SS.1): Arrange in the folder's menu, there and back; Reset Layout; the islands glide") {
  Songs u("arrange");
  u.outTo("Songs > 2026");
  const std::vector<std::string> names{"2026/Glass harbour", "2026/Moth", "2026/Night drive", "2026/Slow lift"};
  std::vector<SongBox> mine;
  for (const std::string& s : names) mine.push_back(u.now(s));
  const Vec2 ground = [&] {  // of the folder, on no song
    const SpaceRect r = u.layer().geo().rect(u.id("2026"));
    for (double y = r.y0; y < r.y1; y += r.h() / 40.0)
      for (double x = r.x0; x < r.x1; x += r.w() / 40.0)
        if (u.layer().levelAt(u.dev(x, y)) == Level{Kind::Folder, u.id("2026")}) return u.dev(x, y);
    FAIL("no ground");
    return Vec2{};
  }();
  u.menu(ground, {"Arrange", "By Name"});
  CHECK(u.map()[u.id("2026")].arrange == SongArrange::Name);
  for (size_t i = 1; i < names.size(); ++i) {  // in reading order
    const SongBox &a = u.now(names[i - 1]), &b = u.now(names[i]);
    CHECK((b.y > a.y + 0.5f * a.h || b.x > a.x));
  }
  CHECK(u.where() == "Songs > 2026");
  u.click(u.bar("inside1"));  // … and in the path bar's
  u.pickFrom({"Arrange", "My Places"});
  for (size_t i = 0; i < names.size(); ++i) CHECK(u.now(names[i]) == mine[i]);

  u.click(u.bar("inside1"));
  u.pickFrom({"Arrange", "Shuffle"});
  CHECK(u.map()[u.id("2026")].arrange == SongArrange::Shuffle);
  CHECK(u.d.press("Ctrl+Z") != KeyResult::Unhandled);
  CHECK(u.layer().gliding());
  u.rest();
  CHECK_FALSE(u.layer().gliding());
  for (size_t i = 0; i < names.size(); ++i) CHECK(u.now(names[i]) == mine[i]);

  // IS.16: … and by the buttons at the end of the bar, which are the song's when the view is in it.
  const auto order = [&] { return dynamic_cast<ui::Button&>(u.bar("order")).text(); };
  CHECK(order() == "Order");
  u.click(u.bar("order"));
  u.pickFrom({"By Date"});
  CHECK(u.map()[u.id("2026")].arrange == SongArrange::Date);
  CHECK(order() == "Order: By Date");
  u.click(u.bar("shuffle"));
  u.rest();
  CHECK(u.map()[u.id("2026")].arrange == SongArrange::Shuffle);
  CHECK(order() == "Order: Shuffle");
  CHECK_FALSE(u.ctx.doc()->circuitPlaces);  // (the song that is open stays as it is)
  u.click(u.bar("order"));
  u.pickFrom({"My Places"});
  u.rest();
  CHECK(order() == "Order");
  for (size_t i = 0; i < names.size(); ++i) CHECK(u.now(names[i]) == mine[i]);

  // Sent elsewhere in the middle of a glide: one of the two has the view.
  REQUIRE(u.space->move(u.id("2026/Moth"), 400.0f, 90.0f));
  u.d.step();
  REQUIRE(u.layer().gliding());
  u.click(u.bar("step0"));
  CHECK_FALSE(u.layer().gliding());
  u.rest();
  CHECK(u.where() == "Songs");
  const SpaceRect all = u.layer().geo().rect(u.id("2026"));
  CHECK(u.canvas().rect().contains(u.dev(all.x0, all.y0)));
  CHECK(u.canvas().rect().contains(u.dev(all.x1, all.y1)));
  u.clickAt(u.on("2026/Moth"));
  REQUIRE(u.where() == "Songs > 2026");
  u.click(u.bar("inside1"));
  u.pickFrom({"Reset Layout"});
  CHECK_FALSE(u.map()[u.id("2026/Moth")].byHand);
}

TEST_CASE("songs around (SS.1): what would edit the song does nothing while it is not looked at") {
  Songs u("keys");
  u.clickAt(u.at(u.a));  // a block selected in the song
  const size_t h = u.history();
  u.outTo("Songs > 2026");
  for (const char* k : {"Delete", "Ctrl+D", "Ctrl+X", "Ctrl+G", "Tab"}) CHECK(u.d.press(k) != KeyResult::Unhandled);
  CHECK(u.d.press("Ctrl+Z") != KeyResult::Unhandled);  // (the places' own: there is none)
  u.d.step();
  CHECK(u.history() == h);
  CHECK(u.where() == "Songs > 2026");
}

TEST_CASE("songs around (SS.1): no songs folder is chosen: Q asks which, Esc does not") {
  Songs u("ask", How::NotChosen);
  std::vector<std::string> set;
  u.space->onFolder = [&](const std::string& f) { set.push_back(f); };
  const View in = u.canvas().view();
  (void)u.d.press("Escape");
  u.rest();
  CHECK(dynamic_cast<Menu*>(u.shell->overlay().top()) == nullptr);
  CHECK(u.canvas().view() == in);
  CHECK(u.d.press("Q") != KeyResult::Unhandled);
  u.d.step();
  u.pickFrom({utf8(u.songs / "2026").c_str()});  // the folder the song is in
  CHECK(set == std::vector<std::string>{utf8(u.songs / "2026")});
  CHECK(u.where() == "2026");
  CHECK(u.layer().out());
}

TEST_CASE("songs around (SS.1): read on the worker; a song that does not come up: back in its folder") {
  Songs u("worker", How::Worker);
  CHECK(u.d.press("Q") != KeyResult::Unhandled);
  CHECK(u.space->state() == SongSpace::State::Reading);
  CHECK(u.where() == "Master");
  u.pumpUntil([&] { return u.layer().out(); });
  u.rest();
  CHECK(u.where() == "Songs > 2026");
  CHECK(u.space->state() == SongSpace::State::Ready);
  u.tabs.open = {};  // (it says it did, but no circuit takes the song over)
  u.clickAt(u.on("2026/Slow lift"));
  CHECK(u.tabs.asked == std::vector<std::string>{"open Slow lift"});
  u.pumpUntil([&] { return !u.space->going; });
  u.rest();
  CHECK(u.where() == "Songs > 2026");
  CHECK(sameFolder(u.ctx.projectDir(), utf8(u.songs / "2026" / "Night drive")));
}

// ---- SS.3: the way to another song ------------------------------------------------------------------------------------

namespace {

struct Flights : Songs {
  size_t steps;
  explicit Flights(const std::string& tag, size_t more = 0) : Songs(tag) {
    fs::copy_file(songs / "2026" / "Moth" / "project.pqd", songs / "2026" / "Slow lift" / "project.pqd", fs::copy_options::overwrite_existing);
    if (more > 0) std::ofstream(songs / "2026" / "Slow lift" / "project.pqd", std::ios::app | std::ios::binary) << std::string(more, ' ');
    outTo("Songs > 2026");
    steps = history();
  }
  void back() {  // among the songs of 2026, from wherever
    d.tree().setFocus(&canvas());
    key("F");
    outTo("Songs > 2026");
  }
  void leaveFor(const std::string& path) {
    const Vec2 p = on(path);
    REQUIRE(canvas().rect().contains(p));
    d.click(p);
  }
  Vec2 middle() const {
    const IRect cv = canvas().rect();
    return {static_cast<float>(cv.x) + 0.5f * static_cast<float>(cv.w), static_cast<float>(cv.y) + 0.5f * static_cast<float>(cv.h)};
  }
  void wasRead() {  // now
    tabs.read = 1.0f;
    tabs.posted.push_back([this] { tabs.arrive(); });
  }
  bool stayed() const { return sameFolder(ctx.projectDir(), utf8(songs / "2026" / "Night drive")) && history() == steps; }
  Rect screen(const SpaceRect& r) const {
    const Vec2 p = dev(r.x0, r.y0), q = dev(r.x1, r.y1);
    return {p.x, p.y, q.x, q.y};
  }
};

}  // namespace

TEST_CASE("songs around (SS.3): the view waits on the island; the song comes up lying just there, the island goes once it was seen") {
  Flights u("arrival");
  u.tabs.read = 0.5f;
  u.leaveFor("2026/Moth");
  u.pass(0.3);
  CHECK(u.where() == "Songs > 2026 > Moth");
  CHECK_FALSE(u.layer().waiting());  // a longer flight than any other
  u.pass(3.4);
  CHECK(u.layer().waiting());
  CHECK(u.layer().ring() == doctest::Approx(0.3f));  // half of the file
  CHECK(u.ctx.status().find("Loading \"Moth\"") != std::string::npos);
  CHECK(u.stayed());
  CHECK(u.tabs.asked.empty());
  u.tabs.read = 1.0f;  // (all of its bytes: the fake's is ready with that)
  u.pass(0.02);
  CHECK(u.layer().ring() == 1.0f);
  const Rect island = u.screen(u.layer().geo().rect(u.id("2026/Moth")));
  const Rect beside = u.screen(u.layer().geo().rect(u.id("2026/Slow lift")));
  const uint64_t drawn = u.d.framesDrawn();
  u.wasRead();
  u.tabs.run();
  CHECK(u.tabs.asked == std::vector<std::string>{"open Moth"});
  CHECK(sameFolder(u.ctx.projectDir(), utf8(u.songs / "2026" / "Moth")));
  CHECK(u.where() == "Songs > 2026 > Moth");

  // The Master as large as fits into the place, in its middle, and what lies round it where it lay.
  const auto fits = [&] {
    const IslandRect m = u.island(song());
    const Rect r = u.screen({m.x0, m.y0, m.x1, m.y1});
    CHECK(0.5f * (r.x0 + r.x1) == doctest::Approx(0.5f * (island.x0 + island.x1)).epsilon(1e-6).scale(5e5));
    CHECK(0.5f * (r.y0 + r.y1) == doctest::Approx(0.5f * (island.y0 + island.y1)).epsilon(1e-6).scale(5e5));
    CHECK(std::min(island.x1 - island.x0 - (r.x1 - r.x0), island.y1 - island.y0 - (r.y1 - r.y0)) == doctest::Approx(0.0f).epsilon(1e-6).scale(5e5));
    const Rect b = u.screen(u.layer().geo().rect(u.id("2026/Slow lift")));
    CHECK(std::fabs(b.x0 - beside.x0) < 1.0f);
    CHECK(std::fabs(b.y1 - beside.y1) < 1.0f);
  };
  fits();
  CHECK(u.layer().covered() == 1.0f);
  u.d.step();  // the song is drawn for the first time: under the island
  CHECK(u.d.framesDrawn() == drawn + 1);
  CHECK(u.layer().covered() == 1.0f);
  fits();
  const std::weak_ptr<const bool>& arriving = u.space->arriving;  // (plugins load when it is over: ProjectTab::framePresented)
  CHECK_FALSE(arriving.expired());
  SUBCASE("then it fades, and the song is framed") {
    float was = 1.0f;
    for (int i = 0; i < 40 && u.layer().covered() > 0.0f; ++i) {
      CHECK(u.layer().covered() <= was);
      was = u.layer().covered();
      fits();
      u.d.advance(0.01);
    }
    CHECK(u.layer().covered() == 0.0f);
    CHECK_FALSE(arriving.expired());
    while (u.view().animatingView()) u.d.advance(0.01);
    CHECK(arriving.expired());
    u.rest();
    CHECK(u.frames(song()));
  }
  SUBCASE("frames as long as all of the fade: still in steps") {
    double at = u.d.now();
    for (const float much : {1.0f, 0.75f, 0.5f, 0.25f, 0.0f}) {
      u.d.tree().update(at += 0.2);
      CHECK(u.layer().covered() == much);
    }
  }
  SUBCASE("laid out anew meanwhile: it lies there again") {
    auto e = doc::ops::createTrack(*u.ctx.doc(), u.ctx.store().ids(), doc::TrackKind::Midi, {}, "New");
    REQUIRE(e.ok());
    REQUIRE(u.ctx.store().dispatch(e->command).ok());
    u.d.step();
    CHECK(u.layer().covered() > 0.0f);
    fits();
    u.rest();
    CHECK(u.frames(song()));
  }
  SUBCASE("a hand on the view: it has it at once") {
    const View was = u.canvas().view();
    (void)u.d.wheel(u.middle(), 1.0f, 0.0f, mod::kCtrl);
    CHECK(u.layer().covered() == 0.0f);
    CHECK(u.canvas().view().zoom > was.zoom);
    const View now = u.canvas().view();
    u.rest();
    CHECK(arriving.expired());
    CHECK(u.canvas().view() == now);
  }
  SUBCASE("Q: out again") {
    u.key("Q");
    CHECK(u.layer().covered() == 0.0f);
    CHECK(u.where() == "Songs > 2026");
  }
  CHECK(u.tabs.asked.size() == 1);
}

TEST_CASE("songs around (AU1225 B3): another tab is shown while a song comes up, or the wheel turns: the others' plugins do not wait for it") {
  Flights u("behind");
  const std::weak_ptr<const bool>& arriving = u.space->arriving;
  SUBCASE("a song that comes up") {
    u.leaveFor("2026/Moth");
    for (int i = 0; i < 600 && arriving.expired(); ++i) u.pass(0.01);
    REQUIRE_FALSE(arriving.expired());
    REQUIRE(u.layer().covered() > 0.0f);
    u.tabs.put(true);
    CHECK(arriving.expired());
    CHECK(u.layer().covered() == 0.0f);
    u.tabs.put(false);
    u.rest();
    CHECK(u.where() == "Songs > 2026 > Moth");
    CHECK_FALSE(u.layer().out());
  }
  SUBCASE("the wheel") {
    u.key("F");
    REQUIRE(arriving.expired());
    (void)u.d.wheel(u.middle(), 1.0f, 0.0f, mod::kCtrl);
    u.d.step();
    REQUIRE_FALSE(arriving.expired());
    u.tabs.put(true);
    CHECK(arriving.expired());
  }
}

TEST_CASE("songs around (SS.3): under the song waited for stands for how long; under a large one a word from the start") {
  Flights u("word", 6'000'000);
  u.tabs.read = 0.5f;
  for (const bool large : {false, true}) {
    CAPTURE(large);
    u.leaveFor(large ? "2026/Slow lift" : "2026/Moth");
    u.pass(0.3);
    CHECK(u.layer().word().empty());  // on the way
    for (int i = 0; i < 100 && !u.layer().waiting(); ++i) u.pass(0.01);
    REQUIRE(u.layer().waiting());
    CHECK(u.layer().word() == (large ? "Opening\xE2\x80\xA6" : ""));
    u.pass(2.3);
    CHECK(u.layer().word() == "Loading\xE2\x80\xA6 2 s");
    u.key("Q");
    CHECK(u.layer().word().empty());
    CHECK(u.stayed());
  }
}

// ---- SS.2, SS.5: a song is seen as what it is: its circuit ----------------------------------------------------------------

namespace {

// Pictures of one colour each, their island all of them, for a canvas of `canvas` to one.
struct Pictures final : SongPictures::Maker {
  Songs& u;
  std::vector<std::vector<std::string>> asked;
  std::map<uint32_t, SongPictures::Wanted> as;  // each as it was asked for last
  void made(const std::string& path) {
    REQUIRE(as.contains(u.id(path)));
    u.space->pictures().made(as.at(u.id(path)), true);
  }
  explicit Pictures(Songs& songs) : u(songs) { u.space->pictures().setMaker(this); }
  ~Pictures() { u.space->pictures().setMaker(nullptr); }
  void make(std::vector<SongPictures::Wanted> songs, const SongLook&, const SongPictures::Canvas&) override {
    asked.emplace_back();
    for (const SongPictures::Wanted& w : songs) asked.back().push_back(utf8(pathFromUtf8(w.song).filename())), as[w.item] = w;
  }
  std::string look() const {
    const ViewPrefs& p = u.ctx.viewPrefs();
    return SongLook{p.theme, p.themeParts, p.islandOrder}.text();
  }
  void write(const std::string& path, uint32_t w, uint32_t h, std::array<uint8_t, 3> rgb, float canvas) {
    const library::SongItem& it = u.map()[u.id(path)];
    SongPictureHead head;
    head.of = {it.key.size, it.changed}, head.look = look(), head.canvas = canvas;
    head.island = {0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h)};
    head.outline = {{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}, {0.0f, 0.0f}};
    Image img;
    img.width = w, img.height = h;
    for (uint32_t i = 0; i < w * h; ++i) img.rgba.insert(img.rgba.end(), {rgb[0], rgb[1], rgb[2], 255});
    REQUIRE(writeSongPicture(u.space->pictures().fileOf(it), head, {img}).ok());
  }
  // Read, handed over and laid out: a few frames.
  void frames() {
    for (int i = 0; i < 6; ++i) {
      u.view().canvas().markDirty();
      u.d.step();
      u.space->pictures().take();
      u.d.advance(0.05);
    }
  }
  bool is(Vec2 at, std::array<uint8_t, 3> rgb) {  // on the screen
    auto img = u.d.render();
    REQUIRE(img.ok());
    const uint8_t* p = img->pixel(static_cast<uint32_t>(at.x), static_cast<uint32_t>(at.y));
    return std::abs(p[0] - rgb[0]) < 12 && std::abs(p[1] - rgb[1]) < 12 && std::abs(p[2] - rgb[2]) < 12;
  }
};
constexpr std::array<uint8_t, 3> kRed{200, 30, 40}, kBlue{30, 60, 210};

}  // namespace

TEST_CASE("songs around (SS.2): a song is its picture, in an island of its shape; one without is a plain island, and its picture is asked for") {
  Songs u("pictures", How::Pictures);
  Pictures pics(u);
  u.outTo("Songs > 2026");
  pics.frames();
  // Moth's file comes when it is known already that there is none: it is looked for again when its maker says so.
  pics.write("2026/Moth", 512, 192, kRed, 1.5f);
  pics.made("2026/Moth");
  pics.frames();
  const SpaceRect moth = u.layer().geo().rect(u.id("2026/Moth")), plain = u.layer().geo().rect(u.id("2026/Glass harbour"));
  CHECK(moth.w() / moth.h() == doctest::Approx(512.0 / 192.0).epsilon(0.001));
  const SongBox& box = u.now("2026/Glass harbour");
  CHECK(plain.w() / plain.h() == doctest::Approx(box.w / box.h).epsilon(0.001));
  CHECK(pics.is(u.on("2026/Moth"), kRed));
  CHECK_FALSE(pics.is(u.on("2026/Glass harbour"), kRed));
  REQUIRE_FALSE(pics.asked.empty());
  const auto last = [&](const std::string& name) { return std::find(pics.asked.back().begin(), pics.asked.back().end(), name) != pics.asked.back().end(); };
  CHECK(last("Glass harbour"));
  CHECK(last("Slow lift"));
  CHECK_FALSE(last("Tin roof"));  // (of another year, a few pixels large)

  // Back in the song: nothing more is asked for, and what was, is not.
  u.key("F");
  pics.frames();
  CHECK(pics.asked.back().empty());
  const size_t n = pics.asked.size();
  pics.frames();
  CHECK(pics.asked.size() == n);
  CHECK(u.space->pictures().own() == 0);
}

TEST_CASE("songs around (SS.2): the circuit is closed while the view is out there: nothing more is drawn") {
  Songs u("pictures_closed", How::Pictures);
  Pictures pics(u);
  u.outTo("Songs > 2026");
  pics.frames();
  REQUIRE_FALSE(pics.asked.empty());
  REQUIRE_FALSE(pics.asked.back().empty());
  u.view().setShown(false, false);
  CHECK(pics.asked.back().empty());
  u.view().setShown(true, false);
}

TEST_CASE("songs around (AU1225 B4): another project's tab is shown while the view is out there: nothing more is drawn, unless that one was gone to from here") {
  Songs u("pictures_behind", How::Pictures);
  Pictures pics(u);
  u.outTo("Songs > 2026");
  pics.frames();
  REQUIRE_FALSE(pics.asked.empty());
  REQUIRE_FALSE(pics.asked.back().empty());
  const size_t n = pics.asked.size();
  u.space->going = SongSpace::Going{"C:\\nowhere"};
  u.tabs.put(true);
  CHECK(pics.asked.size() == n);
  u.space->going.reset();
  u.tabs.put(true);
  REQUIRE(pics.asked.size() == n + 1);
  CHECK(pics.asked.back().empty());
  CHECK(u.space->pictures().own() == 0);
  u.tabs.put(false);  // looked at again
  pics.frames();
  CHECK_FALSE(pics.asked.back().empty());
}

TEST_CASE("songs around (SS.2): the open song, small enough, is its picture as well, if that still has its shape") {
  Songs u("pictures_own", How::Pictures);
  Pictures pics(u);
  u.outTo("Songs > 2026");
  pics.frames();
  const SpaceRect own = u.layer().geo().song();
  const double shape = own.w() / own.h();
  bool same = true;
  SUBCASE("it has") {}
  SUBCASE("it was laid out anew since") { same = false; }
  const auto w = static_cast<uint32_t>(std::lround(256.0 * (same ? shape : 2.0 * shape)));
  pics.write("2026/Night drive", w, 256, kBlue, 1.5f);
  pics.made("2026/Night drive");
  pics.frames();
  u.outTo("Songs");
  pics.frames();
  REQUIRE(u.layer().alone());
  CHECK(pics.is(u.on("2026/Night drive"), kBlue) == same);
  CHECK(u.layer().geo().rect(u.id("2026/Night drive")) == own);
  u.key("F");
  pics.frames();
  CHECK_FALSE(pics.is(u.on("2026/Night drive"), kBlue));  // in it: the song itself
}

TEST_CASE("songs around (SS.5): one that comes up is laid out for the window its picture was drawn for, so nothing on it moves") {
  Songs u("pictures_come", How::Pictures);
  Pictures pics(u);
  u.outTo("Songs > 2026");
  pics.frames();
  CHECK(u.layer().laidOutFor() == 0.0f);
  pics.write("2026/Moth", 512, 256, kRed, 2.75f);
  pics.made("2026/Moth");
  pics.frames();
  u.clickAt(u.on("2026/Moth"));
  REQUIRE(u.where() == "Songs > 2026 > Moth");
  CHECK(u.layer().laidOutFor() == 2.75f);
  // One without a picture: the window's own shape. So for a project that is opened in any other way.
  u.outTo("Songs > 2026");
  u.clickAt(u.on("2026/Night drive"));
  REQUIRE(u.where() == kIn);
  CHECK(u.layer().laidOutFor() == 0.0f);
}

// ---- SS.7: into it by the zoom alone --------------------------------------------------------------------------------------

namespace {
Vec2 middle(const Songs& u) {
  const IRect r = u.canvas().rect();
  return {static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)};
}
double closeness(const Songs& u, const std::string& path) { return u.layer().closeness(u.id(path)); }
// The view on the middle of `path`'s island, `close` (1: all of it).
void lookAt(Songs& u, const std::string& path, double close = 0.7) {
  const SpaceRect r = u.layer().geo().rect(u.id(path));
  View v = u.canvas().view();
  const double px = u.canvas().deviceScale() / v.zoom, w = u.canvas().rect().w / px, h = u.canvas().rect().h / px;
  v.zoom *= close / closeness(u, path), v.x = r.cx() - 0.5 * w / v.zoom, v.y = r.cy() - 0.5 * h / v.zoom;
  u.canvas().setView(v);
  u.rest();
}
// The wheel over the middle of the canvas, step after step, until `there`; then it rests.
template <class There>
void wheel(Songs& u, float by, There&& there) {
  for (int i = 0; i < 60 && !there(); ++i) {
    (void)u.d.wheel(middle(u), by, 0.0f, mod::kCtrl);
    u.d.advance(0.02);
  }
  REQUIRE(there());
}
}  // namespace

TEST_CASE("songs around (SS.7): zoomed into, a song opens where it lies, and the view stays as close as it is") {
  Songs u("into");
  u.outTo("Songs > 2026");
  lookAt(u, "2026/Moth");
  wheel(u, 1.0f, [&] { return closeness(u, "2026/Moth") >= 0.96; });
  if (closeness(u, "2026/Moth") < kInto) {
    u.rest();
    CHECK(u.tabs.asked.empty());  // all of it in view: it is only looked at
    CHECK(u.where() == "Songs > 2026 > Moth");
  }
  wheel(u, 1.0f, [&] { return closeness(u, "2026/Moth") >= kInto; });
  CHECK(u.tabs.asked.empty());  // not while the wheel turns
  const SpaceRect r = u.layer().geo().rect(u.id("2026/Moth"));
  const Vec2 a = u.dev(r.x0, r.y0), b = u.dev(r.x1, r.y1);
  u.rest();
  CHECK(u.tabs.asked == std::vector<std::string>{"open Moth"});
  CHECK(sameFolder(u.ctx.projectDir(), utf8(u.songs / "2026" / "Moth")));
  CHECK_FALSE(u.layer().out());
  REQUIRE(u.layer().closeness(u.id("2026/Night drive")) > 0.0);  // (the map as it lies round the new one)
  const SpaceRect master = u.layer().geo().song();
  const Vec2 c = u.dev(master.x0, master.y0), d = u.dev(master.x1, master.y1);
  CHECK(std::fabs(0.5f * (c.x + d.x) - 0.5f * (a.x + b.x)) < 1.0f);
  CHECK(std::fabs(0.5f * (c.y + d.y) - 0.5f * (a.y + b.y)) < 1.0f);
  CHECK((std::fabs(d.x - c.x - b.x + a.x) < 1.0f || std::fabs(d.y - c.y - b.y + a.y) < 1.0f));  // as large as its place lets it
  CHECK(u.space->arriving.expired());
  // The wheel goes on, in the song; no plugin of it is loaded meanwhile.
  const double z = u.canvas().view().zoom;
  (void)u.d.wheel(middle(u), 3.0f, 0.0f, mod::kCtrl);
  u.d.step();
  CHECK_FALSE(u.space->arriving.expired());
  u.rest();
  CHECK(u.space->arriving.expired());
  CHECK(u.canvas().view().zoom > z);
  CHECK(u.tabs.asked.size() == 1);
}

TEST_CASE("songs around (SS.7): the wheel over it, or back out of it, opens nothing; nor does a pan, a Live Set or one that did not open before") {
  Songs u("into_not");
  u.outTo("Songs > 2026");
  SUBCASE("past it, without a stop") {
    lookAt(u, "2026/Moth");
    wheel(u, 1.0f, [&] { return closeness(u, "2026/Moth") >= kInto; });
    wheel(u, -1.0f, [&] { return closeness(u, "2026/Moth") < 0.6; });
    u.rest();
  }
  SUBCASE("back out while it is read") {
    u.tabs.read = 0.5f;
    lookAt(u, "2026/Moth");
    wheel(u, 1.0f, [&] { return closeness(u, "2026/Moth") >= kInto; });
    u.pass(0.5);
    REQUIRE(u.tabs.to.has_value());
    (void)u.d.wheel(middle(u), 1.0f, 0.0f, mod::kCtrl);  // (further in: it stays on its way)
    u.pass(0.3);
    CHECK(u.tabs.given.empty());
    wheel(u, -1.0f, [&] { return closeness(u, "2026/Moth") < 1.0; });
    u.pass(0.3);
    CHECK(u.tabs.given == std::vector<std::string>{"Moth"});
    u.tabs.read = 1.0f;
    u.rest();
  }
  SUBCASE("moved to it, that close already") {
    lookAt(u, "2026/Moth", 1.3);
    u.canvas().panBy(4.0f, 0.0f);
    u.rest();
  }
  SUBCASE("a Live Set") {
    u.outTo("Songs");
    lookAt(u, "2025/Paper boats.als");
    wheel(u, 1.0f, [&] { return closeness(u, "2025/Paper boats.als") >= kInto; });
    u.rest();
  }
  SUBCASE("one that is broken") {
    u.tabs.why = "no good";
    u.clickAt(u.on("2026/Moth"));
    u.tabs.asked.clear();
    lookAt(u, "2026/Moth");
    wheel(u, 1.0f, [&] { return closeness(u, "2026/Moth") >= kInto; });
    u.rest();
  }
  CHECK(u.tabs.asked.empty());
  CHECK_FALSE(u.tabs.to.has_value());
  CHECK(sameFolder(u.ctx.projectDir(), utf8(u.songs / "2026" / "Night drive")));
  CHECK(u.layer().out());
}

TEST_CASE("songs around (SS.1): the cable that was under the pointer is not read any more out there") {
  Songs u("cable");
  u.header(u.keys);
  u.rest();
  const IRect cv = u.canvas().rect();
  Vec2 p{};
  for (int32_t y = cv.y + 6; y < cv.bottom() - 6 && p.x == 0.0f; y += 5)
    for (int32_t x = cv.x + 6; x < cv.right() - 6 && p.x == 0.0f; x += 5)
      if (const Vec2 q{static_cast<float>(x), static_cast<float>(y)}; u.canvas().hitTest(q).kind == circuit::CanvasHit::Kind::Wire) p = q;
  REQUIRE(p.x > 0.0f);
  u.d.move(p);
  u.d.step();
  REQUIRE(u.view().readout().edge != kNone);
  u.outTo("Songs > 2026");
  u.d.move({p.x + 3.0f, p.y});
  CHECK(u.view().readout().edge == kNone);
}

TEST_CASE("songs around (SS.4): the circuit opened on a track is no change to be asked about, though the track is folded in Classic") {
  Songs u("folded");
  u.view().setBandFolded(u.bass, true);
  REQUIRE(u.ctx.saveProject().ok());
  REQUIRE_FALSE(u.ctx.dirty());
  REQUIRE(u.d.press("Ctrl+W") == KeyResult::Action);
  u.d.step();
  REQUIRE_FALSE(u.view().shown());
  REQUIRE(u.ctx.openProjectCircuit(u.bass));
  u.rest();
  CHECK(u.where() == "Master > Bass");  // (nobody has asked for the folder yet)
  CHECK_FALSE(u.ctx.dirty());
}

TEST_CASE("islands: the circuit's key with no track selected opens it on the whole song") {
  Songs u("none");
  REQUIRE(u.d.press("Ctrl+W") == KeyResult::Action);
  u.d.step();
  REQUIRE_FALSE(u.view().shown());
  u.ctx.setSelectedTracks({});
  REQUIRE_FALSE(u.ctx.selectedTrack().valid());
  REQUIRE(u.d.press("Shift+C") == KeyResult::Action);
  u.rest();
  CHECK(u.view().shown());
  CHECK(u.where() == "Master");
}

TEST_CASE("songs around (SS.3): every way out, in each step of the way; the open song is as it was") {
  Flights u("out-of-it");
  u.tabs.read = 0.5f;
  int step = 0;
  SUBCASE("before the app has heard of it") {}
  SUBCASE("on the way") { step = 1; }
  SUBCASE("waiting for it") { step = 2; }
  const auto go = [&] {
    u.tabs.read = 0.5f;
    u.leaveFor("2026/Moth");
    if (step == 0) return;
    u.pass(step == 1 ? 0.25 : 2.0);
    REQUIRE(u.layer().waiting() == (step == 2));
    REQUIRE(u.layer().goingTo() == u.id("2026/Moth"));
  };
  const auto over = [&](const char* how, const std::string& where) {
    CAPTURE(how);
    CHECK(u.layer().goingTo() == SongMap::kNone);
    u.pass(0.02);
    CHECK_FALSE(u.tabs.to);
    u.wasRead();  // too late
    u.rest();
    CHECK(u.tabs.asked.empty());
    CHECK(u.stayed());
    if (!where.empty()) CHECK(u.where() == where);
    CHECK_FALSE(u.space->going);
  };
  go();
  CHECK(u.d.press("Q") != KeyResult::Unhandled);
  over("Q", step == 0 ? "Songs" : "Songs > 2026");
  u.back();
  go();
  CHECK(u.d.press("Escape") != KeyResult::Unhandled);
  over("Esc", step == 0 ? "Songs" : "Songs > 2026");
  u.back();
  go();
  CHECK(u.d.press("F") != KeyResult::Unhandled);
  over("F", kIn);
  u.back();
  go();
  (void)u.d.wheel(u.middle(), -1.0f, 0.0f, mod::kCtrl);
  over("the wheel", {});
  u.back();
  go();
  u.click(u.bar("step0"));
  over("the path bar", "Songs");
  u.back();
  go();
  u.header(u.bass);  // a track selected in the arrangement: the view goes to it
  over("a track", {});
  u.back();
  go();
  REQUIRE(u.d.press("Ctrl+W") == KeyResult::Action);  // the circuit closed
  over("closed", {});
  CHECK_FALSE(u.view().shown());
}

TEST_CASE("songs around (SS.3): another click: the newest song wins, in each step; a second one on the same changes nothing") {
  Flights u("newest");
  u.tabs.read = 0.5f;
  const Vec2 moth = u.on("2026/Moth");
  u.leaveFor("2026/Moth");
  SUBCASE("another, at once") {
    u.leaveFor("2026/Slow lift");
    CHECK(u.layer().goingTo() == u.id("2026/Slow lift"));
  }
  SUBCASE("another, on the way") {
    u.pass(0.03);
    REQUIRE(u.canvas().rect().contains(u.on("2026/Slow lift")));
    u.leaveFor("2026/Slow lift");
    CHECK(u.tabs.given == std::vector<std::string>{"Moth"});
  }
  SUBCASE("another, while the first is waited for (from the path bar's list)") {
    u.pass(2.0);
    REQUIRE(u.layer().waiting());
    u.click(u.bar("inside1"));
    u.pickFrom({"Slow lift"});
    CHECK(u.tabs.given == std::vector<std::string>{"Moth"});
  }
  SUBCASE("the same, at once, on the way and there") {
    u.d.doubleClick(moth);
    u.pass(0.2);
    u.leaveFor("2026/Moth");
    u.pass(2.0);
    u.leaveFor("2026/Moth");
    u.pass(0.1);
    CHECK(u.layer().waiting());
    CHECK(u.tabs.given.empty());
    u.wasRead();
    u.rest();
    CHECK(u.tabs.asked == std::vector<std::string>{"open Moth"});
    CHECK(u.where() == "Songs > 2026 > Moth");
    return;
  }
  u.pass(2.5);
  CHECK(u.layer().waiting());
  CHECK(u.stayed());
  u.wasRead();
  u.rest();
  CHECK(u.tabs.asked == std::vector<std::string>{"open Slow lift"});
  CHECK(u.where() == "Songs > 2026 > Slow lift");
  CHECK(u.frames(song()));
}

TEST_CASE("songs around (SS.3): one that does not open: the view goes back out, its island says why until it is asked for again") {
  Flights u("broken");
  const uint32_t moth = u.id("2026/Moth");
  u.tabs.read = 0.5f;
  u.leaveFor("2026/Moth");
  double when = 0.0;
  SUBCASE("known on the way") { when = 0.2; }
  SUBCASE("while it is waited for") { when = 2.0; }
  u.pass(when);
  u.tabs.why = "Could not open Moth: a comma too many";
  u.wasRead();
  u.rest();
  CHECK(u.where() == "Songs > 2026");
  CHECK(u.stayed());
  CHECK(u.tabs.asked.empty());
  CHECK(u.ctx.status() == u.tabs.why);
  REQUIRE(u.layer().whyNot(moth) != nullptr);
  CHECK(u.layer().whyNot(u.id("2026/Slow lift")) == nullptr);
  (void)u.d.move(u.on("2026/Moth"));
  CHECK(u.layer().info().body.find("a comma too many") != std::string::npos);
  u.tabs.why.clear();
  u.leaveFor("2026/Moth");
  CHECK(u.layer().whyNot(moth) == nullptr);
  u.rest();
  CHECK(u.tabs.asked == std::vector<std::string>{"open Moth"});
  CHECK(u.where() == "Songs > 2026 > Moth");
}

TEST_CASE("songs around (SS.3): the songs folder changes on the way: its island gone, nothing is waited for") {
  Flights u("gone");
  u.tabs.read = 0.5f;
  u.leaveFor("2026/Moth");
  u.pass(2.0);
  REQUIRE(u.layer().waiting());
  fs::rename(u.songs / "2026" / "Moth", u.songs.parent_path() / "Moth");
  u.space->look(true);
  u.rest();
  CHECK(u.layer().goingTo() == SongMap::kNone);
  CHECK(u.tabs.given == std::vector<std::string>{"Moth"});
  CHECK(u.where() == "Songs > 2026");
  CHECK(u.stayed());
}

// ---- SS.4: a song with changes ------------------------------------------------------------------------------------------

namespace {

struct Leaving : Flights {
  struct Dialogs final : FileDialogs {  // Save As answers when the test says so
    PathCallback done;
    void chooseProjectToOpen(PathCallback) override {}
    void chooseProjectToSave(std::string_view, PathCallback fn) override { done = std::move(fn); }
    SaveChoice askSaveChanges(std::string_view) override {
      FAIL("the system's box");
      return SaveChoice::Cancel;
    }
  } dialogs;
  doc::Snapshot was;
  std::string file;  // of the open song, as it is on the disk
  explicit Leaving(const std::string& tag) : Flights(tag) {
    ctx.setFileDialogs(&dialogs);
    change("First");
  }
  void change(const char* name) {
    run(doc::ops::createTrack(*ctx.doc(), ctx.store().ids(), doc::TrackKind::Midi, {}, name));
    was = ctx.doc(), steps = history(), file = onDisk();
  }
  std::string onDisk() const {
    std::ifstream in(songs / "2026" / "Night drive" / "project.pqd", std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
  }
  LeaveCard* card() const {
    LeaveCard* is = layer().card();
    CHECK((is != nullptr) == (dynamic_cast<LeaveCard*>(shell->overlay().top()) != nullptr));
    return is;
  }
  void askedFor(const std::string& path) {
    leaveFor(path);
    tabs.run();
    d.step();
    REQUIRE(card() != nullptr);
  }
  void answer(const char* button) { d.click(d.center(std::string("overlay/leave-card/buttons/") + button)); }
  void stays() {
    CHECK(card() == nullptr);
    CHECK(layer().goingTo() == SongMap::kNone);
    wasRead();
    rest();
    CHECK(tabs.asked.empty());
    CHECK(ctx.doc() == was);
    CHECK(history() == steps);
    CHECK_FALSE(tabs.to);
  }
};

}  // namespace

TEST_CASE("songs around (SS.4): a song with changes is asked about before the view leaves; the other one is read meanwhile") {
  Leaving u("ask-first");
  u.tabs.read = 0.5f;
  const View v = u.canvas().view();
  u.askedFor("2026/Moth");
  u.pass(3.0);
  CHECK(u.canvas().view() == v);
  CHECK(u.where() == "Songs > 2026");
  CHECK(u.tabs.flight().on);
  CHECK(u.layer().goingTo() == u.id("2026/Moth"));
  bool closes = false;
  SUBCASE("Save and Go") {
    u.answer("save");
    CHECK_FALSE(u.ctx.dirty());
    CHECK(u.onDisk() != u.file);
  }
  SUBCASE("Keep It Open") {
    u.answer("keep");
    CHECK(u.ctx.dirty());
    CHECK(u.onDisk() == u.file);
  }
  SUBCASE("Don't Save") {
    u.answer("discard");
    CHECK(u.ctx.dirty());  // nothing has become of it yet
    CHECK(u.ctx.doc() == u.was);
    CHECK(u.onDisk() == u.file);
    closes = true;
  }
  SUBCASE("Don't Save, and then it is changed once more on the way") {
    u.answer("discard");
    u.pass(0.2);
    u.change("Second");
  }
  CHECK(u.card() == nullptr);
  CHECK(u.view().animatingView());
  u.pass(2.0);
  CHECK(u.layer().waiting());
  u.wasRead();
  u.rest();
  CHECK(u.tabs.asked == std::vector<std::string>{"open Moth"});
  CHECK(u.tabs.discarded == std::vector<bool>{closes});
  CHECK(u.where() == "Songs > 2026 > Moth");
}

TEST_CASE("songs around (SS.4): staying: Esc, a save that fails, whatever else ends the way there") {
  Leaving u("stay");
  u.tabs.read = 0.5f;
  u.askedFor("2026/Moth");
  SUBCASE("Esc") {
    CHECK(u.d.press("Escape") == KeyResult::Widget);
    CHECK(u.where() == "Songs > 2026");
    CHECK(u.d.tree().focus() == &u.canvas());
  }
  SUBCASE("the save fails") {
    fs::rename(u.songs / "2026" / "Night drive", u.songs.parent_path() / "Night drive");
    Disk::write(u.songs / "2026" / "Night drive");  // a file where its folder is to be
    u.answer("save");
    CHECK(u.ctx.dirty());
    CHECK(u.ctx.status().find("ave") != std::string::npos);
  }
  SUBCASE("the other one cannot be read") {
    u.tabs.why = "Could not open Moth: a comma too many";
    u.wasRead();
    u.tabs.run();
    CHECK(u.layer().whyNot(u.id("2026/Moth")) != nullptr);
    CHECK(u.ctx.status() == u.tabs.why);
  }
  SUBCASE("the window is sent elsewhere") { std::exchange(u.tabs.to, std::nullopt)->stopped({}); }
  SUBCASE("the circuit is closed") { u.view().setShown(false); }
  u.d.step();
  u.stays();
}

TEST_CASE("songs around (SS.4): the double click on a song, and clicks on others while it asks, are no answer") {
  Leaving u("double");
  const Vec2 p = u.on("2026/Moth");
  u.d.click(p);
  u.tabs.run();
  u.d.step();
  REQUIRE(u.card() != nullptr);
  u.d.down(p, PointerButton::Left, mod::kNone, 2);
  u.d.up(p, PointerButton::Left, mod::kNone, 2);
  u.d.click(u.on("2026/Slow lift"));
  u.pass(0.5);
  CHECK(u.card() != nullptr);
  CHECK(u.layer().goingTo() == u.id("2026/Moth"));
  CHECK(u.d.press("Escape") == KeyResult::Widget);
  u.d.step();
  u.stays();
  u.askedFor("2026/Moth");  // (and it asks again)
}

TEST_CASE("songs around (SS.4): after Don't Save the other one does not open: the changes are all there") {
  Leaving u("fails");
  u.tabs.read = 0.5f;
  u.askedFor("2026/Moth");
  u.answer("discard");
  u.pass(2.0);
  REQUIRE(u.layer().waiting());
  u.tabs.why = "Could not open Moth: a comma too many";
  u.wasRead();
  u.rest();
  u.stays();
  CHECK(u.ctx.dirty());
  CHECK(u.tabs.discarded.empty());
  CHECK(u.where() == "Songs > 2026");
}

TEST_CASE("songs around (SS.4): a song without a place yet: Save As, and what is said there") {
  Leaving u("untitled");
  u.ctx.newProject();
  u.rest();
  u.change("First");
  u.outTo("Songs");  // (it lies in no folder of them)
  u.clickAt(u.on("2026/Moth"));
  REQUIRE(u.where() == "Songs > 2026");
  u.askedFor("2026/Moth");
  u.answer("save");
  REQUIRE(u.dialogs.done);
  u.pass(1.0);
  CHECK(u.card() == nullptr);
  CHECK(u.where() == "Songs > 2026");  // it waits for the answer
  CHECK(u.layer().goingTo() == u.id("2026/Moth"));
  SUBCASE("a place") {
    std::exchange(u.dialogs.done, nullptr)(utf8(u.songs / "2026" / "Tide"));
    CHECK_FALSE(u.ctx.dirty());
    CHECK(fs::exists(u.songs / "2026" / "Tide" / "project.pqd"));
    CHECK(u.view().animatingView());
    u.rest();
    CHECK(u.tabs.asked == std::vector<std::string>{"open Moth"});
    CHECK(u.where() == "Songs > 2026 > Moth");
  }
  SUBCASE("given up") {
    std::exchange(u.dialogs.done, nullptr)({});
    CHECK(u.ctx.dirty());
    u.stays();
  }
  SUBCASE("a place, but nobody is going there any more") {
    CHECK(u.d.press("Q") != KeyResult::Unhandled);
    std::exchange(u.dialogs.done, nullptr)(utf8(u.songs / "2026" / "Tide"));
    CHECK_FALSE(u.ctx.dirty());
    u.stays();
  }
}

TEST_CASE("songs around (SS.1): a circuit without them is as before") {
  Ui u;
  u.open();
  CHECK(u.view().songsAround() == nullptr);
  CHECK(u.where() == "Master");
  const View in = u.canvas().view();
  (void)u.d.press("Q");
  u.rest();
  CHECK(u.where() == "Master");
  CHECK(u.canvas().view() == in);
}
