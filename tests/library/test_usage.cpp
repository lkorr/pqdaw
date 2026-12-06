// SP.1: use counts (pq/library/usage.h): the store, usage.json, counts that follow a rename by file ID (and adopt the
// ID from a path + size hit), the most-used order, and the debounced saver. Every file lives in a %TEMP% tree: the
// user's %LOCALAPPDATA% is never touched.

#include <doctest/doctest.h>

#include <chrono>
#include <fstream>
#include <sstream>

#include "library_test_util.h"
#include "pq/library/indexer.h"
#include "pq/library/scan.h"
#include "pq/library/usage.h"

using namespace pq;
using namespace pq::library;
using namespace pq::library::test;
using namespace std::chrono_literals;

namespace {

uint32_t entryNamed(const Index& idx, std::string_view name) {
  for (uint32_t e = 0; e < idx.entryCount(); ++e)
    if (idx.name(e) == name) return e;
  return Index::kNone;
}

TagKey keyWithId(uint8_t id, std::string path, uint64_t size) {
  TagKey k;
  k.volume = 42;
  k.fileId[0] = id;
  k.path = std::move(path);
  k.size = size;
  return k;
}

std::string slurp(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

}  // namespace

TEST_CASE("library: use counts — note, lookups and the usage.json round trip") {
  TempTree tree("usagestore");
  const fs::path file = tree.root() / "lib" / "usage.json";
  UsageStore s(file);
  REQUIRE(s.load());  // missing file: empty
  CHECK(s.empty());

  const TagKey a = keyWithId(1, "C:\\x\\kick.wav", 10);
  const TagKey b = keyWithId(2, "C:\\x\\snare.wav", 20);
  const uint64_t v0 = s.version();
  s.note(a);
  s.note(a);
  s.note(b, 5);
  s.note(TagKey{});  // no identity, no path: ignored
  CHECK(s.version() > v0);
  CHECK(s.items().size() == 2);
  CHECK(s.count(a) == 2);
  CHECK(s.count(b) == 5);
  // By ID wins over the path; without an ID the path + size finds it; a different size does not.
  CHECK(s.count(keyWithId(1, "C:\\elsewhere.wav", 99)) == 2);
  TagKey byPath;
  byPath.path = "c:/X/KICK.WAV";
  byPath.size = 10;
  CHECK(s.count(byPath) == 2);
  byPath.size = 11;
  CHECK(s.count(byPath) == 0);
  // A note with the file's present path keeps the stored key current (the same item, by ID).
  s.note(keyWithId(1, "C:\\y\\Big Kick.wav", 10));
  CHECK(s.items().size() == 2);
  CHECK(s.count(a) == 3);
  byPath.path = "C:\\y\\big kick.wav";
  byPath.size = 10;
  CHECK(s.count(byPath) == 3);

  REQUIRE(s.save());
  UsageStore t(file);
  REQUIRE(t.load());
  REQUIRE(t.items().size() == 2);
  CHECK(t.count(a) == 3);
  CHECK(t.count(b) == 5);
  CHECK(t.count(byPath) == 3);
  CHECK(t.items()[0].key.volume == 42);

  // A broken file is an error, not a crash; it is moved aside, never overwritten.
  writeText(file, "{ not json");
  UsageStore broken(file);
  CHECK_FALSE(broken.load());
  CHECK(broken.empty());
  CHECK_FALSE(fs::exists(file));
  int aside = 0;
  for (const auto& e : fs::directory_iterator(file.parent_path()))
    aside += e.path().filename().string().rfind("usage.json.corrupt-", 0) == 0 ? 1 : 0;
  CHECK(aside == 1);
  // A file that exists but cannot be read: no save this session.
  REQUIRE(s.save());
  {
    HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(h != INVALID_HANDLE_VALUE);
    UsageStore locked(file);
    CHECK_FALSE(locked.load());
    CHECK(locked.saveBlocked());
    locked.note(a);
    CHECK_FALSE(locked.save());
    CloseHandle(h);
  }
  UsageStore again(file);
  REQUIRE(again.load());
  CHECK(again.count(a) == 3);  // intact
}

TEST_CASE("library: use counts follow a rename by file ID, through usage.json; most used first") {
  TempTree tree("usagerename");
  const fs::path lib = tree.root() / "lib";
  writeWav(lib / "Drums" / "kick.wav", 100);
  writeWav(lib / "Drums" / "snare.wav", 100);
  writeWav(lib / "Drums" / "hat.wav", 100);
  IndexerConfig cfg;
  cfg.places = {{utf8(lib), PlaceKind::Folder, "Lib"}};
  Indexer ix(cfg);
  ix.start();
  REQUIRE(ix.waitIdle(10s));

  const fs::path file = tree.root() / "data" / "usage.json";
  UsageStore store(file);
  {
    auto idx = ix.index();
    const uint32_t kick = entryNamed(*idx, "kick.wav"), snare = entryNamed(*idx, "snare.wav");
    REQUIRE(kick != Index::kNone);
    REQUIRE(snare != Index::kNone);
    store.note(tagKeyOf(*idx, kick));
    store.note(tagKeyOf(*idx, kick));
    store.note(tagKeyOf(*idx, snare));
    CHECK(store.countOf(*idx, kick) == 2);
    CHECK(store.countOf(*idx, snare) == 1);
    CHECK(store.countOf(*idx, entryNamed(*idx, "hat.wav")) == 0);
    bool changed = true;
    const auto used = store.resolve(*idx, &changed);
    CHECK_FALSE(changed);
    REQUIRE(used.size() == 2);
    CHECK(used[0] == UsageStore::Used{kick, 2});
    CHECK(used[1] == UsageStore::Used{snare, 1});
  }
  REQUIRE(store.save());

  // Rename and move into another folder.
  fs::create_directories(lib / "Keep");
  fs::rename(lib / "Drums" / "kick.wav", lib / "Keep" / "Big Kick.wav");
  const auto t0 = std::chrono::steady_clock::now();
  std::shared_ptr<const Index> idx;
  while (msSince(t0) < 5000) {
    idx = ix.index();
    if (entryNamed(*idx, "Big Kick.wav") != Index::kNone && entryNamed(*idx, "kick.wav") == Index::kNone) break;
    ix.waitForGeneration(ix.generation(), 50ms);
  }
  const uint32_t moved = entryNamed(*idx, "Big Kick.wav");
  REQUIRE(moved != Index::kNone);

  // A store loaded from the file (the next session) still counts the renamed file: by its ID.
  UsageStore next(file);
  REQUIRE(next.load());
  CHECK(next.countOf(*idx, moved) == 2);
  CHECK(next.count(tagKeyOf(*idx, moved)) == 2);
  // resolve() finds it at its new place and records the path; a second pass has nothing to change.
  bool changed = false;
  auto used = next.resolve(*idx, &changed);
  CHECK(changed);
  REQUIRE(used.size() == 2);
  CHECK(used[0] == UsageStore::Used{moved, 2});
  CHECK(used[1].count == 1);
  TagKey byPath;
  byPath.path = utf8(lib / "Keep" / "Big Kick.wav");
  byPath.size = idx->entries.size[moved];
  CHECK(next.count(byPath) == 2);
  used = next.resolve(*idx, &changed);
  CHECK_FALSE(changed);
  CHECK(used.size() == 2);
  // …and that survives a save + load.
  REQUIRE(next.save());
  UsageStore reloaded(file);
  REQUIRE(reloaded.load());
  CHECK(reloaded.count(byPath) == 2);
  ix.stop();
}

TEST_CASE("library: a use noted by path + size (a file outside the index then) takes the file's ID once it is listed") {
  TempTree tree("usagefallback");
  const fs::path lib = tree.root() / "lib";
  writeWav(lib / "pad.wav", 300);
  const std::vector<PlaceSpec> places = {{utf8(lib), PlaceKind::Folder, "Lib"}};
  ScanRequest req;
  req.places = places;
  DiskSource disk;
  ScanResult res = rebuild(nullptr, req, disk, {});
  const Index& idx = *res.index;
  const uint32_t pad = entryNamed(idx, "pad.wav");
  REQUIRE(pad != Index::kNone);

  UsageStore store;
  TagKey k;
  k.path = idx.path(pad);
  k.size = idx.entries.size[pad];
  store.note(k, 3);
  CHECK(store.countOf(idx, pad) == 3);  // the path fallback
  bool changed = false;
  const auto used = store.resolve(idx, &changed);
  REQUIRE(used.size() == 1);
  CHECK(used[0] == UsageStore::Used{pad, 3});
  REQUIRE(store.items().size() == 1);
  if (tagKeyOf(idx, pad).hasFileId()) {
    CHECK(changed);
    CHECK(store.items()[0].key.hasFileId());
    // A later use noted with the ID is the same item.
    store.note(tagKeyOf(idx, pad));
    CHECK(store.items().size() == 1);
    CHECK(store.countOf(idx, pad) == 4);
  }
  // A file of another size at that path is another file.
  TagKey other = k;
  other.size += 1;
  CHECK(store.count(other) == 0);
}

TEST_CASE("library: the usage saver writes off the caller's thread, a burst as one file; the destructor writes what is left") {
  TempTree tree("usagesaver");
  const fs::path file = tree.root() / "deep" / "usage.json";
  std::vector<UsageItem> items = {{keyWithId(1, "C:\\x\\kick.wav", 10), 1}};
  {
    UsageSaver saver(file, 200ms);
    for (uint32_t n = 1; n <= 5; ++n) {  // a burst: only the last snapshot is written
      items[0].count = n;
      saver.post(items);
    }
    CHECK(saver.writes() == 0);  // debounced: nothing yet
    saver.flush();
    CHECK(saver.writes() == 1);
    UsageStore s(file);
    REQUIRE(s.load());
    CHECK(s.count(items[0].key) == 5);
    CHECK(slurp(file) == UsageStore::serialize(items));
    // Left alone, the debounce writes it.
    items[0].count = 6;
    saver.post(items);
    const auto t0 = std::chrono::steady_clock::now();
    while (saver.writes() < 2 && msSince(t0) < 5000) std::this_thread::sleep_for(10ms);
    CHECK(saver.writes() == 2);
    CHECK(msSince(t0) >= 150);
    items[0].count = 7;
    saver.post(items);
  }  // the destructor does not lose the last post
  UsageStore s(file);
  REQUIRE(s.load());
  CHECK(s.count(items[0].key) == 7);
}
