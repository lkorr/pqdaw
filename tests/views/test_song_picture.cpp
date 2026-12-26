// SS.2: the picture of a song: its file (written, read, damaged), the store that keeps the ones in sight (song_pictures.h) with a maker that only
// writes down what it is asked, and the painter: real songs, a Live Set, plugins that are not there.
// What the map does with them: test_song_space.cpp "SS.2"; the helper process: tests/app/test_song_picture_maker.cpp.

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <random>
#include <thread>

#include "../support/song_disk.h"
#include "pq/core/file_io.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/store.h"
#include "pq/ui/test_driver.h"
#include "pq/ui/widget.h"
#include "pq/views/browser/demo_index.h"
#include "pq/views/fake_transport.h"
#include "pq/views/song_picture.h"
#include "pq/views/song_pictures.h"
#include "pq/views/view_context.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::views;
using namespace song_disk;
namespace fs = std::filesystem;

namespace {

ui::Image noise(uint32_t w, uint32_t h, uint32_t seed) {  // (smooth enough to be a small PNG)
  ui::Image img;
  img.width = w, img.height = h;
  img.rgba.resize(size_t{4} * w * h);
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      uint8_t* p = img.pixel(x, y);
      p[3] = static_cast<uint8_t>((x * 3 + seed) & 255u);
      p[0] = static_cast<uint8_t>(p[3] / 2), p[1] = static_cast<uint8_t>(p[3] / 3), p[2] = static_cast<uint8_t>((y + seed) % (p[3] + 1u));
    }
  return img;
}

SongPictureHead headFor(uint32_t w, uint32_t h, SongStamp of = {30'000, 7}, std::string look = "x|y||0") {
  SongPictureHead d;
  d.of = of, d.look = std::move(look), d.canvas = 2.0f;
  d.island = {4.0f, 3.0f, static_cast<float>(w) - 5.0f, static_cast<float>(h) - 2.0f};
  for (int i = 0; i < 40; ++i) d.outline.push_back({0.5f + 0.5f * std::cos(0.16f * static_cast<float>(i)), 0.5f + 0.5f * std::sin(0.16f * static_cast<float>(i))});
  return d;
}

std::vector<uint8_t> bytesOf(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}
void put(const fs::path& p, const std::vector<uint8_t>& b) { REQUIRE(writeFileAtomic(p, b.data(), b.size()).ok()); }

fs::path fresh(const char* tag) { return pathFromUtf8(views::test::tempDir(std::string("pictures_") + tag)); }

}  // namespace

// ---- the file --------------------------------------------------------------------------------------------------------

TEST_CASE("song picture (SS.2): written and read back: the head, every half, the smallest at the front of the file") {
  const fs::path file = fresh("file") / "deep" / "a.pqi";
  SongPictureHead h = headFor(320, 192);
  std::vector<ui::Image> sizes{noise(320, 192, 1), noise(160, 96, 9)};  // (a half of its own: it is not the large one made small)
  const ui::Image large = sizes[0], half = sizes[1];
  REQUIRE(writeSongPicture(file, h, sizes).ok());
  CHECK_FALSE(fs::exists(fs::path(file) += L".new"));
  const Result<SongPictureHead> r = readSongPictureHead(file);
  REQUIRE(r.ok());
  CHECK(r->of == h.of);
  CHECK(r->look == h.look);
  CHECK(r->canvas == 2.0f);
  CHECK(r->island.x0 == 4.0f);
  CHECK(r->island.y1 == 190.0f);
  CHECK(r->aspect() == doctest::Approx(311.0 / 187.0));
  REQUIRE(r->outline.size() == h.outline.size());
  for (size_t i = 0; i < h.outline.size(); ++i) {
    CHECK(std::fabs(r->outline[i].x - h.outline[i].x) < 1e-4f);
    CHECK(std::fabs(r->outline[i].y - h.outline[i].y) < 1e-4f);
  }
  REQUIRE(r->levels.size() == 4);  // 320, 160, 80, 40: the next would be below kSmallest
  for (size_t i = 0; i + 1 < r->levels.size(); ++i) {
    CHECK(r->levels[i + 1].w == r->levels[i].w / 2);
    CHECK(r->levels[i + 1].h == r->levels[i].h / 2);
    CHECK(r->levels[i + 1].at < r->levels[i].at);
  }
  ui::Image want = half;
  for (size_t i = 0; i < r->levels.size(); ++i) {
    CAPTURE(i);
    const Result<ui::Image> img = readSongPictureLevel(file, *r, i);
    REQUIRE(img.ok());
    if (i >= 2) want = halved(want);
    CHECK(img->rgba == (i == 0 ? large : i == 1 ? half : want).rgba);
  }
  CHECK_FALSE(readSongPictureLevel(file, *r, 4).ok());
  // Another one in its place, whose levels are elsewhere: what is read with the old head is an error or a picture of that size, never torn.
  SongPictureHead other = headFor(640, 128);
  REQUIRE(writeSongPicture(file, other, {noise(640, 128, 3)}).ok());
  for (size_t i = 0; i < r->levels.size(); ++i)
    if (const Result<ui::Image> img = readSongPictureLevel(file, *r, i); img.ok()) CHECK(img->width == r->levels[i].w);
}

TEST_CASE("song picture (SS.2): what cannot be one is not written; what is damaged, cut off or of another version is an error") {
  const fs::path dir = fresh("damage"), file = dir / "a.pqi";
  SongPictureHead h = headFor(128, 64);
  CHECK_FALSE(writeSongPicture(file, h, {}).ok());
  CHECK_FALSE(writeSongPicture(file, h, {noise(128, 64, 1), noise(63, 32, 1)}).ok());
  SongPictureHead none = h;
  none.island = {};
  CHECK_FALSE(writeSongPicture(file, none, {noise(128, 64, 1)}).ok());
  CHECK(fs::is_empty(dir));
  CHECK_FALSE(readSongPictureHead(file).ok());

  REQUIRE(writeSongPicture(file, h, {noise(128, 64, 1)}).ok());
  const std::vector<uint8_t> good = bytesOf(file);
  const auto reads = [&](const std::vector<uint8_t>& b) {  // how many of its levels
    put(file, b);
    const Result<SongPictureHead> r = readSongPictureHead(file);
    if (!r) return -1;
    CHECK(r->island.x1 <= static_cast<float>(r->levels[0].w));
    CHECK(r->aspect() > 0.0f);
    int n = 0;
    for (size_t i = 0; i < r->levels.size(); ++i)
      if (const Result<ui::Image> img = readSongPictureLevel(file, *r, i); img.ok()) {
        CHECK(img->width == r->levels[i].w);
        CHECK(img->rgba.size() == size_t{4} * img->width * img->height);
        ++n;
      }
    return n;
  };
  REQUIRE(reads(good) == 3);
  std::vector<uint8_t> b = good;
  b[4] = 9;  // the version
  CHECK(reads(b) == -1);
  for (size_t n = 0; n < good.size(); n += n < 200 ? 7 : 191) {
    CAPTURE(n);
    CHECK(reads({good.begin(), good.begin() + static_cast<std::ptrdiff_t>(n)}) == -1);
  }
  std::mt19937 rng(7);
  for (int i = 0; i < 400; ++i) {  // (any answer but a crash, and nothing of another size)
    b = good;
    for (uint32_t k = 0; k <= rng() % 3; ++k) b[rng() % (i % 2 == 0 ? 400 : b.size())] = static_cast<uint8_t>(rng());
    (void)reads(b);
  }
}

TEST_CASE("song picture (SS.2): how it is drawn, as text and back; halves of odd sizes") {
  SongLook l;
  l.theme = "amber-scope";
  l.parts.palette = "cream";
  l.parts.style[2] = 3;
  l.order = IslandOrder::Name;
  const SongLook back = SongLook::from(l.text());
  CHECK(back.theme == l.theme);
  CHECK(back.parts == l.parts);
  CHECK(back.order == l.order);
  CHECK(back.text() == l.text());
  CHECK(SongLook::from("").text() == SongLook{}.text());
  CHECK(SongLook::from("a|b|1,x,|77").order == SongLook{}.order);
  l.theme = "odd\tone\n";
  CHECK(l.text().find_first_of("\t\n") == std::string::npos);

  ui::Image img = noise(5, 3, 0);
  for (uint32_t y = 0; y < 3; ++y)
    for (uint32_t x = 0; x < 5; ++x)
      for (int c = 0; c < 4; ++c) img.pixel(x, y)[c] = static_cast<uint8_t>(10 * x + 50 * y);
  const ui::Image h = halved(img);
  REQUIRE(h.width == 3);
  REQUIRE(h.height == 2);
  CHECK(h.pixel(0, 0)[0] == 30);  // 0 10 50 60
  CHECK(h.pixel(2, 0)[1] == 65);  // 40 90: the last column is alone
  CHECK(h.pixel(1, 1)[2] == 125);  // 120 130: … as the last row
}

// ---- the store --------------------------------------------------------------------------------------------------------

namespace {

struct Asked final : SongPictures::Maker {
  std::vector<std::vector<std::string>> lists;  // names, as asked for
  std::vector<SongPictures::Wanted> last;
  std::string look;
  SongPictures::Canvas canvas;
  void make(std::vector<SongPictures::Wanted> songs, const SongLook& l, const SongPictures::Canvas& c) override {
    lists.emplace_back();
    for (const SongPictures::Wanted& w : songs) lists.back().push_back(w.song.substr(w.song.rfind('\\') + 1));
    last = std::move(songs), look = l.text(), canvas = c;
  }
};

using Names = std::vector<std::string>;

struct Store {
  Disk d;
  SongMap map;
  ui::TestDriver gpu{64, 64};
  fs::path dir;
  Asked maker;
  std::unique_ptr<SongPictures> pics;
  int changes = 0;
  SongLook look;
  SongPictures::Canvas canvas{1600, 800, 1.0f, 1.0f};

  explicit Store(const char* tag, int songs = 3) : dir(fresh(tag)) {
    for (int i = 0; i < songs; ++i) d.song("2026/s" + std::to_string(i), 1, i);
    map.follow(d.tree());
    gpu.setRoot<ui::Widget>("root");
    REQUIRE(gpu.enableGpu().ok());
    pics = std::make_unique<SongPictures>(dir, SongPictures::Poster{}, [this] { ++changes; });
    pics->setMaker(&maker);
  }
  ~Store() { pics.reset(); }
  std::string ends;  // of their paths
  uint32_t song(int i) const { return id(map, "2026/s" + std::to_string(i) + ends); }
  ui::TexturePool& pool() {
    REQUIRE(gpu.tree().resources() != nullptr);
    return *gpu.tree().resources()->images;
  }
  SongStamp stamp(int i) const { return {map[song(i)].key.size, map[song(i)].changed}; }
  void write(int i, uint32_t w = 512, uint32_t h = 256, float canvasOf = 2.0f) {
    SongPictureHead head = headFor(w, h, stamp(i), look.text());
    head.canvas = canvasOf;
    REQUIRE(writeSongPicture(pics->fileOf(map[song(i)]), head, {noise(w, h, static_cast<uint32_t>(i))}).ok());
  }
  void made(int i, bool ok) {  // the maker is done with it, as it was asked for last
    const auto w = std::find_if(maker.last.begin(), maker.last.end(), [&](const SongPictures::Wanted& x) { return x.item == song(i); });
    REQUIRE(w != maker.last.end());
    pics->made(*w, ok);
  }
  // One frame in which songs `from` … `to` − 1 are seen, `px` wide.
  void frame(int from, int to, float px) {
    std::vector<SongPictures::Seen> seen;
    for (int i = from; i < to; ++i) seen.push_back({song(i), px + static_cast<float>(i)});
    pics->look(map, seen, look, canvas);
    pics->take();
  }
  SongPictures::Shown shown(int i, float px) { return pics->shown(song(i), px, pool()); }
};

}  // namespace

TEST_CASE("song pictures (SS.2): only songs somebody looks at are drawn, the largest first, once; the file, when it is there, is shown") {
  Store s("asked", 5);
  CHECK(s.maker.lists.empty());
  s.frame(0, 3, 200.0f);
  CHECK(s.maker.lists.empty());  // (whether they have a file was not known yet)
  s.frame(0, 3, 200.0f);
  REQUIRE(s.maker.lists.size() == 1);
  CHECK(s.maker.lists[0] == Names{"s2", "s1", "s0"});
  CHECK(s.maker.canvas.w == 1600);
  for (int i = 0; i < 5; ++i) s.frame(0, 3, 180.0f + static_cast<float>(i));
  CHECK(s.maker.lists.size() == 1);  // the same ones, larger or smaller: nothing new
  CHECK(s.shown(2, 200.0f).head == nullptr);
  CHECK(s.pics->head(s.song(2)) == nullptr);

  const uint64_t v = s.pics->version();
  s.write(2);
  s.made(2, true);
  CHECK(s.changes >= 1);
  s.frame(0, 3, 200.0f);
  s.frame(0, 3, 200.0f);
  CHECK(s.pics->version() != v);
  REQUIRE(s.pics->head(s.song(2)) != nullptr);
  const SongPictures::Shown now = s.shown(2, 200.0f);
  REQUIRE(now.head != nullptr);
  CHECK(now.texture != 0);
  CHECK(now.much == 1.0f);
  // One more comes into sight: those still missing are asked for with it, not the one that is done.
  s.frame(0, 4, 200.0f);
  s.frame(0, 4, 200.0f);
  CHECK(s.maker.lists.back() == Names{"s3", "s1", "s0"});
}

TEST_CASE("song pictures (SS.2): from far out nothing is drawn for them, but what is there shows") {
  Store s("far", 2);
  s.write(1);
  for (int i = 0; i < 4; ++i) s.frame(0, 2, SongPictures::kWorth - 3.0f);
  CHECK(s.maker.lists.empty());
  CHECK(s.shown(1, 30.0f).texture != 0);
  s.canvas.unit = 2.0f;  // (a screen of two px a logical one)
  s.frame(0, 2, 1.5f * SongPictures::kWorth);
  CHECK(s.maker.lists.empty());
  s.frame(0, 2, 2.1f * SongPictures::kWorth);
  CHECK(s.maker.lists.size() == 1);
}

TEST_CASE("song pictures (SS.2): saved again, another theme, a window of quite another shape: drawn anew, the old one shown until then") {
  Store s("old", 2);
  s.write(0), s.write(1);
  s.frame(0, 2, 200.0f);
  s.frame(0, 2, 200.0f);
  CHECK(s.maker.lists.empty());
  REQUIRE(s.shown(0, 200.0f).texture != 0);

  s.d.song("2026/s0", 2, 0);  // saved
  s.map.follow(s.d.tree());
  s.frame(0, 2, 200.0f);
  REQUIRE(s.maker.lists.size() == 1);
  CHECK(s.maker.lists[0] == Names{"s0"});
  CHECK(s.shown(0, 200.0f).texture != 0);
  s.write(0);
  s.made(0, true);
  s.frame(0, 2, 200.0f), s.frame(0, 2, 200.0f);
  CHECK(s.maker.lists.size() == 1);
  CHECK(s.pics->head(s.song(0))->of == s.stamp(0));

  s.canvas = {1600, 730, 1.0f, 1.0f};  // 2.19 to one: near enough
  s.frame(0, 2, 200.0f);
  CHECK(s.maker.lists.size() == 1);
  s.canvas = {1600, 1200, 1.0f, 1.0f};
  s.frame(0, 2, 200.0f);
  REQUIRE(s.maker.lists.size() == 2);
  CHECK(s.maker.lists[1] == Names{"s1", "s0"});
  s.canvas = {1600, 800, 1.0f, 1.0f};
  s.made(0, false), s.made(1, false);

  s.look.theme = "paper";
  s.frame(0, 2, 200.0f);
  REQUIRE(s.maker.lists.size() == 3);
  CHECK(s.maker.look == s.look.text());
  CHECK(s.shown(1, 200.0f).texture != 0);
}

TEST_CASE("song pictures (AU1225 E3): another theme or shape while they are being drawn: all are asked for anew; the one in hand is still the old one") {
  Store s("meanwhile", 3);
  s.frame(0, 3, 200.0f), s.frame(0, 3, 200.0f);
  REQUIRE(s.maker.lists.size() == 1);
  const std::vector<SongPictures::Wanted> before = s.maker.last;
  REQUIRE(before[0].item == s.song(2));
  s.write(2);  // … in the look of before
  s.look.theme = "paper";
  s.frame(0, 3, 200.0f);
  REQUIRE(s.maker.lists.size() == 2);
  CHECK(s.maker.lists[1] == Names{"s2", "s1", "s0"});
  CHECK(s.maker.look == s.look.text());
  s.pics->made(before[0], true);
  for (int i = 0; i < 4; ++i) s.frame(0, 3, 200.0f);
  CHECK(s.shown(2, 200.0f).texture != 0);
  CHECK(s.maker.lists.size() == 2);  // (it is on the list already)
  s.pics->stop();
  s.frame(0, 3, 200.0f);
  REQUIRE(s.maker.lists.size() == 4);
  CHECK(s.maker.lists[2].empty());
  CHECK(s.maker.lists[3] == Names{"s2", "s1", "s0"});
  s.write(2);
  s.made(2, true);
  s.canvas = {1600, 1200, 1.0f, 1.0f};
  s.frame(0, 3, 200.0f), s.frame(0, 3, 200.0f);
  CHECK(s.maker.canvas.h == 1200);
  CHECK(s.maker.lists.back() == Names{"s2", "s1", "s0"});
}

TEST_CASE("song pictures (SS.2): a Live Set is another file each time Live saves it: its old picture until the new one is there, then that") {
  Store s("als", 0);
  s.ends = ".als";
  const auto save = [&](double day, uint32_t id) {
    s.d.song("2026/s0", day, 0, 30'000, SongKind::LiveSet).id = id;  // (its first follow: with it)
    s.map.follow(s.d.tree());
  };
  save(1, 500);
  s.write(0);
  const uint32_t item = s.song(0);
  REQUIRE(s.map[item].kind == SongKind::LiveSet);
  const fs::path first = s.pics->fileOf(s.map[item]);
  s.frame(0, 1, 200.0f), s.frame(0, 1, 200.0f);
  REQUIRE(s.shown(0, 200.0f).texture != 0);
  save(2, 501);
  REQUIRE(s.song(0) == item);
  const fs::path second = s.pics->fileOf(s.map[item]);
  REQUIRE(second != first);
  s.frame(0, 1, 200.0f);
  REQUIRE(s.maker.last.size() == 1);
  CHECK(s.maker.last[0].file == second);
  CHECK(s.shown(0, 200.0f).texture != 0);
  CHECK(s.shown(0, 500.0f).texture != 0);
  s.write(0, 384, 256);
  s.made(0, true);
  s.frame(0, 1, 200.0f), s.frame(0, 1, 200.0f);
  REQUIRE(s.pics->head(item) != nullptr);
  CHECK(s.pics->head(item)->levels[0].w == 384);
  CHECK(s.maker.lists.size() == 1);
}

TEST_CASE("song pictures (SS.2): one that cannot be drawn is not asked for again, until it is another file") {
  Store s("failed", 2);
  s.frame(0, 2, 200.0f), s.frame(0, 2, 200.0f);
  REQUIRE(s.maker.lists.size() == 1);
  s.made(0, false);
  s.write(1);
  s.made(1, true);
  for (int i = 0; i < 5; ++i) s.frame(0, 2, 200.0f);
  CHECK(s.maker.lists.size() == 1);
  s.d.song("2026/s0", 3, 0);
  s.map.follow(s.d.tree());
  s.frame(0, 2, 200.0f);
  REQUIRE(s.maker.lists.size() == 2);
  CHECK(s.maker.lists[1] == Names{"s0"});
  // It says it is done, but its file is damaged: no picture, and no end of asking.
  put(s.pics->fileOf(s.map[s.song(0)]), {1, 2, 3});
  s.made(0, true);
  for (int i = 0; i < 5; ++i) s.frame(0, 2, 200.0f);
  CHECK(s.maker.lists.size() == 2);
  CHECK(s.shown(0, 200.0f).head == nullptr);
}

TEST_CASE("song pictures (SS.2): back in the song, or out of sight: nothing more is drawn; what is large goes, the small ones stay") {
  Store s("rest", 4);
  s.write(0);
  s.frame(0, 4, 400.0f), s.frame(0, 4, 400.0f);
  REQUIRE(s.maker.lists.size() == 1);
  s.frame(0, 4, 400.0f);
  REQUIRE(s.shown(0, 400.0f).texture != 0);
  CHECK(s.pics->own() == 1);
  s.pics->rest();
  CHECK(s.pics->own() == 0);
  CHECK(s.pics->ownBytes() == 0);
  REQUIRE(s.maker.lists.size() == 2);
  CHECK(s.maker.lists[1].empty());
  s.pics->rest(), s.pics->stop();
  CHECK(s.maker.lists.size() == 2);
  CHECK(s.shown(0, 60.0f).texture != 0);
  s.frame(0, 4, 400.0f);
  CHECK(s.maker.lists.size() == 3);  // looked at again: asked for again
  CHECK(s.maker.lists[2] == Names{"s3", "s2", "s1"});
}

TEST_CASE("song pictures (SS.2): however many are in sight, their textures stay within bounds; the ones not seen for the longest go") {
  Store s("many", 60);
  for (int i = 0; i < 60; ++i) s.write(i, 1024, 512);
  const auto all = [&](int from, int to, float px) {
    int got = 0;
    for (int f = 0; f < 60; ++f) {
      s.frame(from, to, px);
      got = 0;
      for (int i = from; i < to; ++i) got += s.shown(i, px).texture != 0 ? 1 : 0;
      CHECK(s.pics->own() <= SongPictures::kOwn);
      CHECK(s.pics->ownBytes() <= SongPictures::kOwnBytes);
      REQUIRE(s.gpu.render().ok());
    }
    return got;
  };
  CHECK(all(0, 60, 1000.0f) == 60);  // (those without room for a large one: the small one)
  CHECK(s.pics->own() == SongPictures::kOwn);
  CHECK(all(50, 60, 1000.0f) == 10);
  for (int i = 50; i < 60; ++i) {  // all of these are sharp now
    const SongPictures::Shown p = s.shown(i, 1000.0f);
    CHECK(p.uv.x0 == 0.0f);
    CHECK(p.uv.x1 == 1.0f);
  }
  CHECK(all(0, 60, 90.0f) == 60);
  CHECK(s.maker.lists.empty());
}

TEST_CASE("song pictures (AU1225 B1): more large ones in sight than have room: nothing is read for them until one goes") {
  Store s("room", 60);
  for (int i = 0; i < 60; ++i) s.write(i);
  const auto frames = [&](int n, int from) {
    int without = 0;
    for (int f = 0; f < n; ++f) {
      s.frame(from, 60, 200.0f);
      without = 0;
      for (int i = from; i < 60; ++i) without += s.shown(i, 200.0f + static_cast<float>(i)).texture == 0 ? 1 : 0;
      REQUIRE(s.gpu.render().ok());
    }
    CHECK(without == 0);  // (those without a large one: the small one)
  };
  frames(60, 0);
  CHECK(s.pics->own() == SongPictures::kOwn);
  int read = s.changes;
  frames(20, 0);
  CHECK(s.changes == read);
  CHECK_FALSE(s.pics->coming());
  frames(20, 1);  // the first one is out of sight: another has its place
  CHECK(s.changes > read);
  CHECK(s.pics->own() == SongPictures::kOwn);
  read = s.changes;
  frames(20, 1);
  CHECK(s.changes == read);
}

TEST_CASE("song pictures (SS.2): more songs than small copies: those looked at have one") {
  constexpr int kCells = static_cast<int>(SongPictures::kPages) * 40;  // (40 a page)
  Store s("cells", kCells + 40);
  s.write(0, 128, 64);
  for (int i = 1; i < kCells + 40; ++i) fs::copy_file(s.pics->fileOf(s.map[s.song(0)]), s.pics->fileOf(s.map[s.song(i)]));
  const auto shownOf = [&](int from, int to) {
    int got = 0;
    for (int f = 0; f < 20; ++f) {
      s.frame(from, to, 60.0f);
      got = 0;
      for (int i = from; i < to; ++i) got += s.shown(i, 60.0f).texture != 0 ? 1 : 0;
      REQUIRE(s.gpu.render().ok());
    }
    s.frame(from, to, 60.0f);
    got = 0;
    for (int i = from; i < to; ++i) got += s.shown(i, 60.0f).texture != 0 ? 1 : 0;
    return got;
  };
  CHECK(shownOf(0, kCells) == kCells);
  CHECK(shownOf(100, kCells + 40) == kCells - 60);
  CHECK(shownOf(0, 60) == 60);
  CHECK(s.pics->own() == 0);
  // All of them at once: some have none, and that is that.
  CHECK(shownOf(0, kCells + 40) == kCells);
  CHECK_FALSE(s.pics->coming());
  const int read = s.changes;
  CHECK(shownOf(0, kCells + 40) == kCells);
  CHECK(s.changes == read);
  CHECK_FALSE(s.pics->coming());
  // Back in the song only the first pages stay.
  s.pics->rest();
  int left = 0;
  for (int i = 0; i < kCells + 40; ++i) left += s.shown(i, 60.0f).texture != 0 ? 1 : 0;
  CHECK(left == static_cast<int>(SongPictures::kPagesKept) * 40);
  CHECK(shownOf(0, kCells) == kCells);
}

TEST_CASE("song pictures (SS.2): no frame hands the GPU more than kFrameBytes, or one that is larger than that") {
  Store s("frame", 4);
  for (int i = 0; i < 4; ++i) s.write(i, 2048, 1024);  // 8 MB each
  uint64_t before = 0;
  int frames = 0;
  for (; frames < 40 && s.pics->own() < 4; ++frames) {
    s.frame(0, 4, 2000.0f);
    before = s.pool().bytesUpdated();
    for (int i = 0; i < 4; ++i) (void)s.shown(i, 2000.0f);
    CHECK(s.pool().bytesUpdated() - before <= SongPictures::kFrameBytes + (1u << 20));
  }
  CHECK(s.pics->own() == 4);
  CHECK(frames >= 4);
}

TEST_CASE("song pictures (SS.2): the pictures of songs that are gone are cleared away after a while, nothing else in there") {
  Store s("sweep", 2);
  s.write(0), s.write(1);
  const fs::path young = s.dir / "0123-young.pqi", old = s.dir / "0123-old.pqi", other = s.dir / "notes.txt";
  for (const fs::path& p : {young, old, other}) put(p, {1});
  const auto longAgo = fs::file_time_type::clock::now() - std::chrono::hours(24 * (SongPictures::kKeptDays + 1));
  fs::last_write_time(old, longAgo), fs::last_write_time(other, longAgo);
  fs::last_write_time(s.pics->fileOf(s.map[s.song(1)]), longAgo);
  s.frame(0, 2, 200.0f);
  CHECK_FALSE(fs::exists(old));
  CHECK(fs::exists(young));
  CHECK(fs::exists(other));
  CHECK(fs::exists(s.pics->fileOf(s.map[s.song(0)])));
  CHECK(fs::exists(s.pics->fileOf(s.map[s.song(1)])));
}

TEST_CASE("song pictures (SS.2): read on a thread of its own: shown once it is there, gone at any moment") {
  Store s("thread", 20);
  for (int i = 0; i < 20; ++i) s.write(i, 512, 256);
  std::mutex m;
  std::vector<std::function<void()>> posted;
  const auto post = [&](std::function<void()> f) {
    const std::lock_guard lock(m);
    posted.push_back(std::move(f));
  };
  const auto pump = [&] {
    std::vector<std::function<void()>> all;
    {
      const std::lock_guard lock(m);
      all.swap(posted);
    }
    for (auto& f : all) f();
  };
  s.pics = std::make_unique<SongPictures>(s.dir, post, [&] { ++s.changes; });
  std::vector<SongPictures::Seen> seen;
  for (int i = 0; i < 20; ++i) seen.push_back({s.song(i), 400.0f});
  int got = 0;
  for (int f = 0; f < 2000 && got < 20; ++f) {
    s.pics->look(s.map, seen, s.look, s.canvas);
    got = 0;
    for (int i = 0; i < 20; ++i) got += s.shown(i, 400.0f).uv.x1 == 1.0f ? 1 : 0;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    pump();
  }
  CHECK(got == 20);
  CHECK(s.changes > 0);
  // It goes with files still to be read, and with answers nobody took: neither is touched after that.
  for (int k = 0; k < 6; ++k) {
    s.pics = std::make_unique<SongPictures>(s.dir, post, [] { FAIL_CHECK("changed after its end"); });
    s.pics->look(s.map, seen, s.look, s.canvas);
    std::this_thread::sleep_for(std::chrono::milliseconds(k * 3));
    s.pics.reset();
    pump();
  }
}

// ---- the painter -----------------------------------------------------------------------------------------------------

namespace {

const doc::DeviceLibrary& devLib() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

struct Album {
  fs::path dir;
  explicit Album(const char* tag) : dir(fresh(tag)) {}
  std::string path(const char* name) const {
    const std::u8string s = (dir / name).u8string();
    return {s.begin(), s.end()};
  }
  // A song of `tracks` tracks; `plugin`: with a plugin in its node on the first.
  std::string song(const char* name, int tracks, bool plugin = false) {
    FakeTransport port;
    ViewContext ctx{port};
    ctx.setDeviceLibrary(&devLib());
    doc::DocumentStore& st = ctx.store();
    const auto run = [&](const doc::ops::EditResult& e) {
      REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
      REQUIRE(st.dispatch(e->command).ok());
      return *e;
    };
    for (int i = 0; i < tracks; ++i) {
      const doc::TrackId t = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Track " + std::to_string(i))).tracks.at(0);
      (void)run(doc::ops::addDevice(*st.current(), st.ids(), t, "module:eq", doc::DeviceKind::AudioEffect));
      if (!plugin || i != 0) continue;
      const std::vector<doc::PluginRef> all = demoPluginCatalog();
      const doc::DeviceId d = run(doc::ops::addPluginDevice(*st.current(), st.ids(), t, all.at(0), false, doc::kAppend)).devices.at(0);
      st.view().pluginEditors[d.value].mode = doc::PluginEditorMode::Node;
    }
    REQUIRE(ctx.saveProjectAs(path(name)).ok());
    return path(name);
  }
  std::map<std::string, std::pair<uintmax_t, fs::file_time_type>> files() const {
    std::map<std::string, std::pair<uintmax_t, fs::file_time_type>> all;
    for (const fs::directory_entry& e : fs::recursive_directory_iterator(dir)) all[e.path().string()] = {e.is_regular_file() ? e.file_size() : 0, e.last_write_time()};
    return all;
  }
};

std::unique_ptr<SongPainter> painter(const SongLook& look = {}) {
  ui::GpuOptions o;
  o.validation = true;
  auto p = SongPainter::create(&devLib(), look, {}, o);
  REQUIRE_MESSAGE(p.ok(), (p.ok() ? std::string() : p.error().message));
  return std::move(*p);
}

double covered(const ui::Image& img) {  // the mean of its alpha, 0 … 1
  double s = 0.0;
  for (size_t i = 3; i < img.rgba.size(); i += 4) s += img.rgba[i];
  return s / (255.0 * img.width * img.height);
}

}  // namespace

TEST_CASE("song painter (SS.2): a song's islands on nothing, every size drawn as it is; the song itself is only read") {
  Album a("painter");
  const std::string one = a.song("One", 1), six = a.song("Six", 6);
  const auto before = a.files();
  const std::unique_ptr<SongPainter> p = painter();
  for (const std::string& song : {one, six, one}) {
    CAPTURE(song);
    auto d = p->draw(song, 1200, 700);
    REQUIRE_MESSAGE(d.ok(), (d.ok() ? std::string() : d.error().message));
    REQUIRE(d->sizes.size() >= 3);
    const ui::Image& large = d->sizes[0];
    CHECK(large.width % SongPictureHead::kEven == 0);
    CHECK(large.height % SongPictureHead::kEven == 0);
    CHECK(large.width <= 1200 + SongPictureHead::kEven);
    CHECK(d->head.canvas == doctest::Approx(1200.0 / 700.0));
    CHECK(d->head.outline.size() > 20);
    const ui::Rect& is = d->head.island;
    CHECK(is.x1 - is.x0 > 300.0f);
    CHECK(is.x1 <= static_cast<float>(large.width));
    CHECK(is.y1 <= static_cast<float>(large.height));
    // Nothing but the islands: what is round them on the map shows there.
    const auto at = [&](float x, float y) { return large.pixel(std::min(static_cast<uint32_t>(x), large.width - 1), std::min(static_cast<uint32_t>(y), large.height - 1))[3]; };
    CHECK(at(0, 0) == 0);
    CHECK(at(static_cast<float>(large.width) - 1, 0) == 0);
    CHECK(at(0.5f * (is.x0 + is.x1), 0.5f * (is.y0 + is.y1)) > 0);
    size_t over = 0;
    for (size_t i = 0; i < large.rgba.size(); i += 4) over += std::max({large.rgba[i], large.rgba[i + 1], large.rgba[i + 2]}) > large.rgba[i + 3] + 1 ? 1 : 0;
    CHECK(over == 0);  // premultiplied
    // The small ones are as much of a picture as the large one: their lines did not fade.
    for (size_t i = 1; i < d->sizes.size(); ++i) {
      CAPTURE(i);
      CHECK(d->sizes[i].width == (d->sizes[i - 1].width + 1) / 2);
      CHECK(covered(d->sizes[i]) > 0.8 * covered(large));
    }
    REQUIRE(writeSongPicture(a.dir.parent_path() / "pq_views_pictures_painter_out.pqi", d->head, d->sizes).ok());
  }
  CHECK(a.files() == before);
  // Another shape of the window: another arrangement's shape.
  const auto wide = p->draw(six, 1600, 500), tall = p->draw(six, 700, 1000);
  REQUIRE(wide.ok());
  REQUIRE(tall.ok());
  CHECK(wide->head.aspect() > 1.3f * tall->head.aspect());
}

TEST_CASE("song painter (SS.2): what is no song is an error, and the next one is drawn") {
  Album a("painter_bad");
  const std::string good = a.song("Good", 1), bad = a.song("Bad", 1);
  std::ofstream(pathFromUtf8(bad) / "project.pqd", std::ios::binary | std::ios::trunc) << "{\"schemaVersion\": 1, \"tra";
  const std::unique_ptr<SongPainter> p = painter();
  CHECK_FALSE(p->draw(bad, 800, 500).ok());
  CHECK_FALSE(p->draw(a.path("Not there"), 800, 500).ok());
  CHECK_FALSE(p->draw(a.path("Not there.als"), 800, 500).ok());
  CHECK_FALSE(p->draw(good, 0, 500).ok());
  CHECK_FALSE(p->draw(good, 9000, 500).ok());
  CHECK(p->draw(good, 800, 500).ok());
}

TEST_CASE("song painter (SS.2): a Live Set is drawn as the song it would be; the set stays as it is") {
  Album a("painter_als");
  fs::copy_file(fs::path(std::string(PQ_TEST_DATA_DIR)) / "document" / "fixtures" / "als" / "small_set.xml", a.dir / "Boats.als");
  const auto before = a.files();
  const std::unique_ptr<SongPainter> p = painter();
  int asked = 0;
  p->setPlugins({.catalog = [&] { return ++asked, demoPluginCatalog(); }, .editor = {}});
  for (int i = 0; i < 2; ++i) {
    const auto d = p->draw(a.path("Boats.als"), 1200, 700);
    REQUIRE_MESSAGE(d.ok(), (d.ok() ? std::string() : d.error().message));
    CHECK(covered(d->sizes[0]) > 0.02);
  }
  CHECK(asked <= 1);
  CHECK(a.files() == before);
}

TEST_CASE("song painter (SS.2): a plugin is a plate as large as its editor was; one that is not there is its plain block") {
  Album a("painter_plugin");
  const std::string song = a.song("Plugged", 1, true);
  const std::unique_ptr<SongPainter> p = painter();
  const auto shape = [&](std::optional<ui::Vec2> size) {
    int asked = 0;
    p->setPlugins({.catalog = {}, .editor = [&, size](const doc::Track&, const doc::Device& d) {
                     ++asked;
                     CHECK(d.plugin != nullptr);
                     return size;
                   }});
    auto d = p->draw(song, 1200, 700);
    REQUIRE(d.ok());
    CHECK(asked > 0);
    // All of the song is in the picture: nothing is cut off at its right edge ("Out", as large at every zoom).
    size_t cut = 0;
    for (uint32_t y = 0; y < d->sizes[0].height && d->sizes[0].width > 1199; ++y) cut += d->sizes[0].pixel(1199, y)[3] != 0 ? 1 : 0;
    CHECK(cut == 0);
    return d->head.aspect();
  };
  const float none = shape(std::nullopt), wide = shape(ui::Vec2{1400.0f, 200.0f}), high = shape(ui::Vec2{200.0f, 1400.0f});
  CHECK(wide > 1.2f * none);
  CHECK(high < 0.9f * none);  // (its other modules still stand in a row)
}
