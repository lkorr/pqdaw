// SS.1: the songs folder read as a tree (song_tree.h): what is a song, a Live Set, a folder; what is left out.

#include <doctest/doctest.h>

#include <algorithm>

#include "library_test_util.h"
#include "pq/library/song_tree.h"

using namespace pq::library;
using namespace pq::library::test;

namespace {

// "kind path-in-the-tree" of every node, sorted.
std::vector<std::string> lines(const SongTree& t) {
  std::vector<std::string> out;
  for (size_t i = 1; i < t.nodes.size(); ++i) {
    std::string s;
    for (uint32_t k = static_cast<uint32_t>(i); k != 0; k = t.nodes[k].parent) s = "/" + t.nodes[k].name + s;
    out.push_back((t.nodes[i].kind == SongKind::Folder ? "folder " : t.nodes[i].kind == SongKind::Song ? "song " : "set ") + s);
  }
  std::sort(out.begin(), out.end());
  return out;
}
const SongNode& named(const SongTree& t, const std::string& name) {
  const auto it = std::find_if(t.nodes.begin(), t.nodes.end(), [&](const SongNode& n) { return n.name == name; });
  REQUIRE(it != t.nodes.end());
  return *it;
}

}  // namespace

TEST_CASE("songs folder (SS.1): songs, Live Sets and folders, and what is none of them") {
  TempTree tmp("songs");
  const fs::path r = tmp.root();
  writeText(r / "2026" / "Glass harbour" / "project.pqd", "{}");
  writeText(r / "2026" / "Glass harbour" / "assets" / "deeper" / "project.pqd", "{}");  // a song is not looked into
  writeText(r / "2026" / "Night drive" / "PROJECT.PQD", "{}");
  writeText(r / "2026" / "drafts" / "Moth" / "project.pqd", "{}");
  writeText(r / "Old" / "Tin roof Project" / "Tin roof.als", "older");
  writeText(r / "Old" / "Tin roof Project" / "Ableton Project Info" / "AProject.ico", "x");
  writeText(r / "Old" / "Tin roof Project" / "Backup" / "Tin roof [2020].als", "x");
  writeText(r / "Old" / "loose.als", "x");
  writeText(r / "Mixdowns" / "a.wav", "x");           // no song in it
  writeText(r / "Samples" / "Song" / "project.pqd", "{}");  // the two that are never read
  writeText(r / ".hidden" / "Song" / "project.pqd", "{}");
  fs::create_directories(r / "2027");  // just made: an empty island

  std::atomic<uint32_t> songs{0};
  const SongTree t = scanSongs(tmp.rootUtf8(), {.songs = &songs});
  REQUIRE(t.found());
  CHECK(t.whole);
  CHECK(lines(t) == std::vector<std::string>{"folder /2026", "folder /2026/drafts", "folder /2027", "folder /Old", "set /Old/Tin roof", "set /Old/loose",
                                             "song /2026/Glass harbour", "song /2026/Night drive", "song /2026/drafts/Moth"});
  CHECK(songs.load() == 5);
  CHECK(t.nodes[0].name == utf8(r.filename()));
  CHECK(t.nodes[0].path == tmp.rootUtf8());
  CHECK(named(t, "Glass harbour").path == utf8(r / "2026" / "Glass harbour"));
  CHECK(named(t, "Glass harbour").bytes == 2);
  CHECK(named(t, "Tin roof").path == utf8(r / "Old" / "Tin roof Project" / "Tin roof.als"));

  // Each before what is in it, its children in one run up to `end`; a folder is as new as the newest in it.
  for (uint32_t i = 0; i < t.nodes.size(); ++i) {
    const SongNode& n = t.nodes[i];
    CHECK(n.end > i);
    int64_t newest = 0;
    for (uint32_t c = i + 1; c < n.end; c = t.nodes[c].end) {
      CHECK(t.nodes[c].parent == i);
      newest = std::max(newest, t.nodes[c].changed);
    }
    if (n.kind == SongKind::Folder) CHECK(n.changed == newest);
    else CHECK(n.changed > 0);
    CHECK(n.volume != 0);
    CHECK(std::any_of(n.fileId.begin(), n.fileId.end(), [](uint8_t b) { return b != 0; }));
  }
}

TEST_CASE("songs folder (SS.1): the newest set of a Live project stands for it") {
  TempTree tmp("live");
  const fs::path p = tmp.root() / "Slow lift Project";
  fs::create_directories(p / "Ableton Project Info");
  writeText(p / "v1.als", "1");
  writeText(p / "v2.als", "22");
  fs::last_write_time(p / "v1.als", fs::last_write_time(p / "v2.als") + std::chrono::hours(1));
  const SongTree t = scanSongs(tmp.rootUtf8());
  REQUIRE(t.nodes.size() == 2);
  CHECK(t.nodes[1].kind == SongKind::LiveSet);
  CHECK(t.nodes[1].name == "Slow lift");
  CHECK(t.nodes[1].path == utf8(p / "v1.als"));
  CHECK(t.nodes[1].bytes == 1);
}

TEST_CASE("songs folder (SS.1): a song keeps its id when it is renamed and when it is saved anew") {
  TempTree tmp("ids");
  writeText(tmp.root() / "A" / "project.pqd", "{}");
  const SongNode was = scanSongs(tmp.rootUtf8()).nodes.at(1);
  writeText(tmp.root() / "A" / "project.pqd.tmp", "{ }");
  fs::rename(tmp.root() / "A" / "project.pqd.tmp", tmp.root() / "A" / "project.pqd");
  fs::rename(tmp.root() / "A", tmp.root() / "B");
  const SongNode now = scanSongs(tmp.rootUtf8()).nodes.at(1);
  CHECK(now.name == "B");
  CHECK(now.bytes == 3);
  CHECK(now.fileId == was.fileId);
  CHECK(now.volume == was.volume);
}

TEST_CASE("songs folder (SS.1): not there, stopped, written with other slashes") {
  TempTree tmp("odd");
  CHECK_FALSE(scanSongs(tmp.rootUtf8() + "\\nowhere").found());
  CHECK_FALSE(scanSongs("").found());
  writeText(tmp.root() / "A" / "project.pqd", "{}");
  writeText(tmp.root() / "project.pqd", "{}");  // (the songs folder itself is never a song)
  std::string other = tmp.rootUtf8() + "/";
  std::replace(other.begin(), other.end(), '\\', '/');
  const SongTree t = scanSongs(other);
  CHECK(lines(t) == std::vector<std::string>{"song /A"});
  CHECK(t.nodes[1].path == utf8(tmp.root() / "A"));
  const std::atomic<bool> stop{true};
  CHECK_FALSE(scanSongs(tmp.rootUtf8(), {.cancel = &stop}).whole);
}
