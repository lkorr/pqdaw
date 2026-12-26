// SS.1: views::SongSpace by itself (song_space.h): when the songs folder is read, on the worker and without one, what is kept, who hears of it.

#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "pq/core/file_io.h"
#include "pq/views/song_space.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::views;
namespace fs = std::filesystem;
using library::SongArrange;
using library::SongMap;
using State = SongSpace::State;

namespace {

std::string utf8(const fs::path& p) {
  const std::u8string s = p.u8string();
  return {s.begin(), s.end()};
}

struct Drive {
  fs::path base, songs, kept;
  explicit Drive(const std::string& tag) : base(pathFromUtf8(pq::views::test::tempDir("song_space_" + tag))) {
    songs = base / "Songs", kept = base / "kept" / "songs.json";
    fs::create_directories(kept.parent_path());
    for (const char* s : {"2026/Moth", "2026/Night drive", "2025/Tin roof"}) add(s);
  }
  void add(const std::string& song) const {
    fs::create_directories(songs / song);
    REQUIRE(writeFileAtomic(songs / song / "project.pqd", "{}", 2).ok());
  }
};

struct Queue {  // the app's events, taken by the thread that calls pump()
  std::mutex mutex;
  std::vector<std::function<void()>> posted;
  SongSpace::Poster poster() {
    return [this](std::function<void()> fn) {
      const std::lock_guard lock(mutex);
      posted.push_back(std::move(fn));
    };
  }
  size_t pump() {
    std::vector<std::function<void()>> all;
    {
      const std::lock_guard lock(mutex);
      all.swap(posted);
    }
    for (const std::function<void()>& f : all) f();
    return all.size();
  }
  void until(const std::function<bool()>& done) {
    for (int i = 0; i < 500 && !done(); ++i)
      if (pump() == 0) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(done());
  }
};

struct Heard final : SongSpace::Listener {
  SongSpace& space;
  std::vector<State> states;
  int opened = 0;
  explicit Heard(SongSpace& s) : space(s) { space.addListener(this); }
  ~Heard() { space.removeListener(this); }
  void songSpaceChanged() override { states.push_back(space.state()); }
  void songOpened() override { ++opened; }
};

uint32_t at(const SongSpace& s, const fs::path& p) {
  const uint32_t i = s.map().find(utf8(p));
  REQUIRE(i != SongMap::kNone);
  return i;
}

}  // namespace

TEST_CASE("song space (SS.1): nothing is read until someone looks; then at once, and not again for a while") {
  const Drive d("look");
  SongSpace s(d.kept, utf8(d.songs));
  const Heard h(s);
  CHECK(s.state() == State::Unread);
  s.remember();
  CHECK(s.scans() == 0);
  CHECK(s.map().root() == SongMap::kNone);
  s.look();
  CHECK(s.scans() == 1);
  CHECK(h.states == std::vector<State>{State::Reading, State::Ready});
  CHECK(s.map()[s.map().root()].songs == 3);
  CHECK(fs::exists(d.kept));
  s.look();
  CHECK(s.scans() == 1);
  s.look(true);
  CHECK(s.scans() == 2);
}

TEST_CASE("song space (SS.1): on the worker: heard on the caller's thread, the last places are written, also at the very end") {
  const Drive d("worker");
  Queue q;
  float x = 0.0f;
  {
    SongSpace s(d.kept, utf8(d.songs), q.poster());
    const Heard h(s);
    s.look();
    CHECK(s.state() == State::Reading);
    CHECK(s.map().root() == SongMap::kNone);  // (it comes with the event)
    q.until([&] { return s.state() == State::Ready; });
    CHECK(h.states == std::vector<State>{State::Reading, State::Ready});
    const uint32_t moth = at(s, d.songs / "2026" / "Moth");
    for (int i = 1; i <= 50; ++i) REQUIRE(s.move(moth, 200.0f + static_cast<float>(i), 40.0f));
    x = s.map()[moth].mine.x;
  }  // (it ends with writes waiting)
  CHECK(x == doctest::Approx(250.0f));
  SongSpace again(d.kept, utf8(d.songs));
  again.remember();  // before anything was read: what is known of it is shown
  CHECK(again.scans() == 0);
  CHECK(again.map()[again.map().root()].songs == 3);
  CHECK(again.map()[at(again, d.songs / "2026" / "Moth")].mine.x == x);
  CHECK(q.pump() == 0);
}

TEST_CASE("song space (SS.1): another folder while the first is read: only that one's result counts; ended in the middle of it") {
  const Drive a("first"), b("second");
  b.add("2027/Paper boats");
  Queue q;
  SongSpace s({}, utf8(a.songs), q.poster());  // (without a file nothing is kept)
  std::vector<std::string> set;
  s.onFolder = [&](const std::string& f) { set.push_back(f); };
  s.look();
  s.setFolder(utf8(b.songs));
  CHECK(set == std::vector<std::string>{utf8(b.songs)});
  q.until([&] { return s.state() == State::Ready; });
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  (void)q.pump();
  CHECK(s.map()[s.map().root()].songs == 4);
  CHECK(s.map()[s.map().root()].key.path == utf8(b.songs));
  s.setFolder(utf8(b.songs));  // the same: read again
  CHECK(set.size() == 1);
  CHECK(s.state() == State::Reading);
}

TEST_CASE("song space (SS.1): a drive that is not there: Missing, every place kept; there again: as it was") {
  const Drive d("missing");
  SongSpace s(d.kept, utf8(d.songs));
  s.look();
  const uint32_t moth = at(s, d.songs / "2026" / "Moth");
  REQUIRE(s.move(moth, 300.0f, -80.0f));
  const library::SongBox put = s.map()[moth].mine;
  fs::rename(d.songs, d.base / "elsewhere");
  s.look(true);
  CHECK(s.state() == State::Missing);
  CHECK(s.map().root() != SongMap::kNone);
  CHECK(s.map()[moth].here);  // (still drawn where it was)
  CHECK(s.map()[moth].mine == put);
  fs::rename(d.base / "elsewhere", d.songs);
  s.look(true);
  CHECK(s.state() == State::Ready);
  CHECK(s.map()[moth].mine == put);
}

TEST_CASE("song space (SS.1): edits are heard once, one that changes nothing is not; the song asked for is taken once") {
  const Drive d("edits");
  SongSpace s(d.kept, utf8(d.songs));
  s.look();
  Heard h(s);
  const uint32_t year = at(s, d.songs / "2026");
  CHECK(s.arrange(year, SongArrange::Name));
  CHECK_FALSE(s.arrange(year, SongArrange::Name));
  CHECK(s.arrange(year, SongArrange::Shuffle));
  CHECK(s.arrange(year, SongArrange::Shuffle));  // (another one)
  CHECK(h.states.size() == 3);
  CHECK(s.undo() == std::optional<uint32_t>(year));
  CHECK(s.redo() == std::optional<uint32_t>(year));
  CHECK_FALSE(s.redo().has_value());
  CHECK(h.states.size() == 5);
  s.showLiveSets(s.map().liveSets());
  CHECK(h.states.size() == 5);
  s.going = SongSpace::Going{utf8(d.songs / "2026" / "Moth"), false};
  s.opened();
  CHECK(h.opened == 1);
  CHECK_FALSE(s.going.has_value());
  CHECK_FALSE(s.afterwards([] {}));  // (nothing to wait for without the app)
}

TEST_CASE("song space (AU1225 B7): the folder is read again as often as before when that is quick, and rests twenty times as long as it took") {
  CHECK(SongSpace::again(0.0) == SongSpace::kLookAgain);
  CHECK(SongSpace::again(0.1) == SongSpace::kLookAgain);
  CHECK(SongSpace::again(1.0) == doctest::Approx(20.0));
}
