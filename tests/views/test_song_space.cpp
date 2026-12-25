// SS.1: the songs around the open one in the circuit (project_patch/space_layer.h): out past Master and in again, another song opened from
// there, places by hand, the orders, all through the window's events, on a real folder in %TEMP%. The places themselves:
// tests/library/test_song_map.cpp; the geometry: test_space_geo.cpp.

#include "islands_ui.h"

#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

#include "../../src/views/src/project_patch/space_layer.h"
#include "pq/core/file_io.h"
#include "pq/views/project_tabs.h"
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

// The app's tabs, as far as a song is opened with them: in place, as in a window whose project nobody touched.
struct Tabs final : ProjectTabs {
  std::vector<std::string> asked;
  std::function<void(const std::string&)> open;  // (none: it does not come up)
  std::vector<Tab> tabs() const override { return {}; }
  size_t tabCount() const override { return 1; }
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

enum class How { Chosen, NotChosen, Worker };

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
          space = std::make_shared<SongSpace>(kept, how == How::NotChosen ? std::string() : utf8(songs), std::move(post));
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
  u.tabs.open = {};
  u.clickAt(u.on("2026/Slow lift"));
  CHECK(u.tabs.asked == std::vector<std::string>{"open Slow lift"});
  u.pumpUntil([&] { return !u.space->going; });
  u.rest();
  CHECK(u.where() == "Songs > 2026");
  CHECK(sameFolder(u.ctx.projectDir(), utf8(u.songs / "2026" / "Night drive")));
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
