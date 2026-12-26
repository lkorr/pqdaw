// SS.2: the helper process that draws the songs' pictures, as it is started, asked and given up (pq/app/song_picture_maker.h), with a stand-in for it
// (song_picture_stub.cpp); the sizes of the plugins' editors from run to run (pq/app/editor_sizes.h).

#include <doctest/doctest.h>

#include <windows.h>

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "pq/app/editor_sizes.h"
#include "pq/app/plugin_scanner.h"
#include "pq/app/song_picture_maker.h"

using namespace pq;
using namespace pq::app;
namespace fs = std::filesystem;
using views::SongPictures;

namespace {

fs::path freshDir(const char* tag) {
  std::random_device rd;
  const fs::path d = fs::temp_directory_path() / (std::string(tag) + std::to_string(rd()));
  fs::create_directories(d);
  return d;
}

struct Maker {
  struct Answer {
    uint32_t item = 0;
    bool ok = false;
    std::string why;
  };
  fs::path dir = freshDir("pq_song_pictures_");
  std::mutex m;
  std::condition_variable came;
  std::vector<Answer> answers;
  std::unique_ptr<SongPictureMaker> maker;
  explicit Maker(std::string exe = PQ_SONG_PICTURE_STUB, double patience = 0.5, double idle = 20.0) { run(std::move(exe), patience, idle); }
  void run(std::string exe = PQ_SONG_PICTURE_STUB, double patience = 0.5, double idle = 20.0) {  // the app's next one, with the same pictures
    maker.reset();
    answers.clear();
    maker = std::make_unique<SongPictureMaker>(std::move(exe), [this](const SongPictures::Wanted& w, bool ok, const std::string& why) {
      const std::lock_guard lock(m);
      answers.push_back({w.item, ok, why});
      came.notify_all();
    }, patience, idle);
  }
  SongPictures::Wanted song(uint32_t item, const std::string& name) const { return {item, "C:\\Songs\\\xC3\x9C" "ber\\" + name, dir / (std::to_string(item) + ".pqi"), {}}; }
  void make(std::vector<SongPictures::Wanted> songs, const char* theme = "", float scale = 1.0f) {
    views::SongLook look;
    look.theme = theme;
    maker->make(std::move(songs), look, {1200, 700, scale, 1.0f});
  }
  std::vector<Answer> until(size_t n) {
    std::unique_lock lock(m);
    REQUIRE(came.wait_for(lock, std::chrono::seconds(30), [&] { return answers.size() >= n; }));
    return answers;
  }
  std::vector<std::string> said(uint32_t item) const {  // process, look, scale, size, song
    std::ifstream in(dir / (std::to_string(item) + ".pqi"), std::ios::binary);
    std::vector<std::string> v;
    for (std::string l; std::getline(in, l);) v.push_back(l);
    REQUIRE(v.size() == 5);
    return v;
  }
};

bool alive(const std::string& pid) {
  const HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(std::stoul(pid)));
  if (h == nullptr) return false;
  const bool is = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
  CloseHandle(h);
  return is;
}

}  // namespace

TEST_CASE("song picture maker (SS.2): one helper for song after song, asked with all it needs; it ends with the maker") {
  std::string pid;
  {
    Maker m;
    m.make({m.song(4, "Moth"), m.song(9, "no"), m.song(2, "Slow lift")}, "amber-scope", 1.5f);
    const auto all = m.until(3);
    CHECK(all[0].item == 4);
    CHECK(all[0].ok);
    CHECK(all[1].item == 9);
    CHECK_FALSE(all[1].ok);
    CHECK(all[1].why.find("could not be read") != std::string::npos);
    CHECK(all[2].ok);
    CHECK(m.maker->started() == 1);
    const std::vector<std::string> a = m.said(4), b = m.said(2);
    CHECK(a[0] == b[0]);
    CHECK(views::SongLook::from(a[1]).theme == "amber-scope");
    CHECK(a[2] == "1.5000");
    CHECK(a[3] == "1200\t700\t");
    CHECK(a[4] == "C:\\Songs\\\xC3\x9C" "ber\\Moth");
    pid = a[0];
    CHECK(alive(pid));
    // Another look: another helper.
    m.make({m.song(5, "Moth")}, "paper", 1.5f);
    m.until(4);
    CHECK(m.maker->started() == 2);
    CHECK_FALSE(alive(pid));
    pid = m.said(5)[0];
  }
  CHECK_FALSE(alive(pid));
}

TEST_CASE("song picture maker (SS.2): a song that ends the helper, or that takes too long, has no picture; the next ones have") {
  Maker m;
  m.make({m.song(1, "dies"), m.song(2, "Moth"), m.song(3, "hangs"), m.song(4, "Moth")});
  const auto all = m.until(4);
  CHECK_FALSE(all[0].ok);
  CHECK(all[1].ok);
  CHECK_FALSE(all[2].ok);
  CHECK(all[2].why.find("too long") != std::string::npos);
  CHECK(all[3].ok);
  CHECK(m.maker->started() == 3);
}

TEST_CASE("song picture maker (SS.2): one that never works is given up, and every song is answered") {
  std::string exe = PQ_SONG_PICTURE_STUB;
  SUBCASE("each song ends it") {}
  SUBCASE("it is not there") { exe = "C:\\nowhere\\at all.exe"; }
  Maker m(exe);
  std::vector<SongPictures::Wanted> songs;
  for (uint32_t i = 0; i < 12; ++i) songs.push_back(m.song(i, "dies"));
  m.make(songs);
  const auto all = m.until(12);
  for (const Maker::Answer& a : all) CHECK_FALSE(a.ok);
  CHECK(m.maker->started() == static_cast<uint32_t>(SongPictureMaker::kGiveUp));
}

TEST_CASE("song picture maker (AU1225 B9): songs that broke the helper do not come first in the next run too; saved, or after a week, they are tried again") {
  Maker m;
  std::vector<SongPictures::Wanted> songs;
  for (uint32_t i = 0; i < static_cast<uint32_t>(SongPictureMaker::kGiveUp); ++i) songs.push_back(m.song(i, i == 1 ? "hangs" : "dies"));
  songs.push_back(m.song(20, "Moth"));
  m.make(songs);
  CHECK_FALSE(m.until(songs.size()).back().ok);  // (given up for this run)
  m.run();
  m.make(songs);
  auto all = m.until(songs.size());
  CHECK(all.back().ok);
  for (size_t i = 0; i + 1 < all.size(); ++i) {
    CHECK_FALSE(all[i].ok);
    CHECK(all[i].why.find("not long ago") != std::string::npos);
  }
  CHECK(m.maker->started() == 1);
  songs[0].of.changed = 7;
  fs::last_write_time(m.dir / "2.no", fs::file_time_type::clock::now() - std::chrono::hours(24 * (SongPictureMaker::kAgainDays + 1)));
  m.run();
  m.make({songs[0], songs[2], songs[3]});
  all = m.until(3);
  CHECK(all[0].why.find("not long ago") == std::string::npos);
  CHECK(all[1].why.find("not long ago") == std::string::npos);
  CHECK(all[2].why.find("not long ago") != std::string::npos);
  CHECK(m.maker->started() == 2);
}

TEST_CASE("song picture maker (AU1225 B8): a song whose file is only in a cloud is not read, and no helper started for it") {
  Maker m;
  const fs::path song = m.dir / "Songs" / "Moth", file = song / "project.pqd";
  fs::create_directories(song);
  std::ofstream(file) << "{}";
  SongPictures::Wanted w = m.song(1, "Moth");
  w.song = song.string();
  REQUIRE(SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_OFFLINE) != 0);
  m.make({w});
  CHECK_FALSE(m.until(1)[0].ok);
  CHECK(m.maker->started() == 0);
  CHECK_FALSE(fs::exists(w.file));
  REQUIRE(SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_NORMAL) != 0);
  m.make({w});
  CHECK(m.until(2)[1].ok);
}

TEST_CASE("song picture maker (SS.2): asked for others, or for none: what is not begun yet is left; the helper goes when nobody wants it") {
  Maker m(PQ_SONG_PICTURE_STUB, 5.0, 0.3);
  m.make({m.song(1, "slow"), m.song(2, "Moth"), m.song(3, "Moth")});
  std::this_thread::sleep_for(std::chrono::milliseconds(120));
  m.make({m.song(4, "slow"), m.song(5, "Moth")});
  auto all = m.until(1);
  CHECK(all[0].item == 1);
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  m.make({});
  all = m.until(2);
  CHECK(all[1].item == 4);
  const std::string pid = m.said(4)[0];
  for (int i = 0; i < 100 && alive(pid); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
  CHECK_FALSE(alive(pid));
  CHECK(m.until(2).size() == 2);  // 2, 3 and 5: nobody wanted them any more
  m.make({m.song(6, "Moth")});
  CHECK(m.until(3)[2].ok);
  CHECK(m.maker->started() == 2);
}

TEST_CASE("song picture maker (SS.2): the song in hand is not drawn twice when others are wanted as well; saved meanwhile or in another look it is") {
  Maker m;
  const SongPictures::Wanted first = m.song(1, "slow");
  m.make({first, m.song(2, "Moth")});
  std::this_thread::sleep_for(std::chrono::milliseconds(120));
  m.make({m.song(3, "Moth"), first, m.song(2, "Moth")});
  auto all = m.until(3);
  CHECK(all[0].item == 1);
  CHECK(all[1].item == 3);
  CHECK(all[2].item == 2);
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  CHECK(m.until(3).size() == 3);
  m.make({first});
  std::this_thread::sleep_for(std::chrono::milliseconds(120));
  SongPictures::Wanted saved = first;
  saved.of.changed = 7;
  m.make({saved});
  all = m.until(5);
  CHECK(all[4].item == 1);
  m.make({first});
  std::this_thread::sleep_for(std::chrono::milliseconds(120));
  m.make({first}, "paper");
  all = m.until(7);
  CHECK(all[6].item == 1);
}

TEST_CASE("song picture maker (SS.2): it ends in the middle of a song, at once") {
  const auto start = std::chrono::steady_clock::now();
  {
    Maker m(PQ_SONG_PICTURE_STUB, 60.0);
    m.make({m.song(1, "hangs"), m.song(2, "Moth")});
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
  }
  CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(5));
}

// ---- the plugins' editors ---------------------------------------------------------------------------------------------

TEST_CASE("editor sizes (SS.2): known in the next run; written when one is new; what is not sane or damaged counts for nothing") {
  const fs::path file = freshDir("pq_editor_sizes_") / "library" / "editor-sizes.json";
  {
    EditorSizes s(file);
    CHECK_FALSE(s.of("vst3:A").has_value());
    s.opened("vst3:A", {720.0f, 410.5f});
    s.opened("clap:b", {300.0f, 200.0f});
    s.opened("", {300.0f, 200.0f});
    s.opened("vst3:C", {0.0f, 200.0f});
    s.opened("vst3:D", {std::numeric_limits<float>::quiet_NaN(), 200.0f});
  }
  EditorSizes s(file);
  REQUIRE(s.of("vst3:A").has_value());
  CHECK(s.of("vst3:A")->x == 720.0f);
  CHECK(s.of("vst3:A")->y == 410.5f);
  CHECK(s.of("clap:b").has_value());
  CHECK_FALSE(s.of("vst3:C").has_value());
  CHECK_FALSE(s.of("vst3:D").has_value());
  const auto at = fs::last_write_time(file);
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  s.opened("vst3:A", {720.4f, 410.0f});  // (the same, but for a rounding)
  CHECK(fs::last_write_time(file) == at);
  s.opened("vst3:A", {900.0f, 500.0f});
  CHECK(fs::last_write_time(file) != at);
  CHECK(EditorSizes(file).of("vst3:A")->x == 900.0f);
  std::ofstream(file, std::ios::binary | std::ios::trunc) << "{\"vst3:A\": [1, \"x\"], \"b\": 7, \"vst3:E\": [100, 50], ";
  CHECK_FALSE(EditorSizes(file).of("vst3:E").has_value());
  std::ofstream(file, std::ios::binary | std::ios::trunc) << "{\"vst3:A\": [1, \"x\"], \"b\": 7, \"vst3:E\": [100, 50]}";
  CHECK(EditorSizes(file).of("vst3:E").has_value());
  CHECK_FALSE(EditorSizes(file).of("vst3:A").has_value());
  EditorSizes none{fs::path()};
  none.opened("vst3:A", {100.0f, 100.0f});
  CHECK(none.of("vst3:A").has_value());
}
