// SS.1: the songs folder as geometry round the open song (project_patch/space_geo.h): one world, grounds fitted into each other,
// the view held on a ground while the song it is measured from changes its place.

#include <doctest/doctest.h>

#include <chrono>
#include <cmath>
#include <random>

#include "../../src/views/src/project_patch/space_geo.h"
#include "pq/views/project_patch/project_patch.h"
#include "../support/song_disk.h"

using namespace pq::views::project_patch;
using namespace song_disk;

namespace {

constexpr SpaceRect kMaster{-120.0, 40.0, 5080.0, 3240.0};

struct Space {
  Disk d;
  SongMap map;
  SpaceGeo geo;
  uint32_t open = SongMap::kNone;

  void year(const std::string& name, int n) {
    std::mt19937 g(5);
    for (int i = 0; i < n; ++i) d.song(name + "/Song " + std::to_string(i), 1 + static_cast<double>(g() % 300), i, 3'000 + g() % 2'000'000);
  }
  void read(const std::string& song = "2026/Song 7") {
    map.follow(d.tree());
    open = song.empty() ? SongMap::kNone : id(map, song);
    geo.make(map, open, kMaster);
    REQUIRE_FALSE(geo.empty());
  }
  uint32_t of(const std::string& path) const { return id(map, path); }
};

bool within(const SpaceRect& in, const SpaceRect& out) {
  const double e = 1e-6 * out.w();
  return in.x0 >= out.x0 - e && in.y0 >= out.y0 - e && in.x1 <= out.x1 + e && in.y1 <= out.y1 + e;
}

}  // namespace

TEST_CASE("song space (SS.1): one world: the open song's Master stays, all else lies round it, each in what it is in") {
  Space s;
  s.year("2026", 90);
  s.year("Older/2025", 12);
  s.d.at("2027");
  s.d.song("Loose one");
  s.read();
  CHECK(s.geo.rect(s.open) == kMaster);
  CHECK(s.geo.all() == s.geo.rect(s.map.root()));
  // The Master fills its place in the folder: as large as goes into it, in its middle.
  const SpaceRect place = s.geo.frame(s.of("2026")).of(s.map[s.open].now);
  CHECK(std::fabs(place.cx() - kMaster.cx()) < 1e-3);
  CHECK(std::fabs(place.cy() - kMaster.cy()) < 1e-3);
  CHECK(std::min(place.w() / kMaster.w(), place.h() / kMaster.h()) == doctest::Approx(1.0));

  size_t songs = 0;
  for (uint32_t i = 0; i < s.map.items().size(); ++i) {
    const SongItem& it = s.map[i];
    CAPTURE(it.name);
    REQUIRE_FALSE(s.geo.rect(i).empty());
    if (it.kind != SongKind::Folder) {
      ++songs;
      continue;
    }
    const IslandOutline& o = s.geo.shape(i)->outline;
    const SpaceFrame& f = s.geo.frame(i);
    for (const uint32_t c : it.items) {
      CHECK(within(s.geo.rect(c), s.geo.rect(i)));
      const SpaceRect r = s.geo.rect(c);
      for (const auto& [x, y] : {std::pair{r.x0, r.y0}, {r.x1, r.y0}, {r.x0, r.y1}, {r.x1, r.y1}})  // the line goes round it
        CHECK(o.contains({static_cast<float>((x - f.ox) / f.k), static_cast<float>((y - f.oy) / f.k)}));
      for (const uint32_t e : it.items) {
        const SpaceRect q = s.geo.rect(e);
        if (e != c) CHECK((q.x1 <= r.x0 || q.x0 >= r.x1 || q.y1 <= r.y0 || q.y0 >= r.y1));
      }
    }
  }
  CHECK(songs == 103);
}

TEST_CASE("song space (SS.1): what is under a point: the innermost island, water outside") {
  Space s;
  s.year("2026", 30);
  s.year("Older/2025", 4);
  s.read();
  const auto at = [&](uint32_t i) { return s.geo.at(s.map, s.geo.rect(i).cx(), s.geo.rect(i).cy()); };
  CHECK(at(s.open) == s.open);
  CHECK(at(s.of("2026/Song 3")) == s.of("2026/Song 3"));
  CHECK(at(s.of("Older/2025/Song 1")) == s.of("Older/2025/Song 1"));
  // On a folder's name there is only the folder.
  const uint32_t y = s.of("2026");
  const SpaceFrame& f = s.geo.frame(y);
  const SpaceGeo::Shape& shape = *s.geo.shape(y);
  CHECK(s.geo.at(s.map, f.ox + f.k * (shape.nameX + 5.0), f.oy + f.k * shape.nameY) == y);
  const SpaceRect all = s.geo.all();
  CHECK(s.geo.at(s.map, all.x0 - 1.0, all.cy()) == SpaceGeo::kNone);
  CHECK(s.geo.at(s.map, all.x0 + 1e-3 * all.w(), all.y0 + 1e-3 * all.h()) == SpaceGeo::kNone);  // a corner of the box, not of the island
}

TEST_CASE("song space (SS.2): a song with a picture has the picture's shape, in the middle of its place; nothing else moves") {
  Space s;
  s.year("2026", 9);
  s.year("2025", 4);
  s.read();
  const uint32_t wide = s.of("2026/Song 1"), high = s.of("2026/Song 2"), none = s.of("2026/Song 3"), year = s.of("2025");
  const SpaceRect was[] = {s.geo.rect(wide), s.geo.rect(high), s.geo.rect(none), s.geo.rect(year)};
  std::vector<float> aspects(s.map.items().size());
  aspects[wide] = 3.5f, aspects[high] = 0.8f, aspects[s.open] = 9.0f;
  aspects.resize(std::max(wide, std::max(high, s.open)) + 1);  // (beyond its end there are none)
  s.geo.make(s.map, s.open, kMaster, {}, SpaceGeo::kNone, aspects);
  const auto shape = [&](uint32_t i) { return s.geo.rect(i).w() / s.geo.rect(i).h(); };
  CHECK(shape(wide) == doctest::Approx(3.5));
  CHECK(shape(high) == doctest::Approx(0.8));
  CHECK(within(s.geo.rect(wide), was[0]));
  CHECK(within(s.geo.rect(high), was[1]));
  CHECK(s.geo.rect(wide).cx() == doctest::Approx(was[0].cx()));
  CHECK(s.geo.rect(high).cy() == doctest::Approx(was[1].cy()));
  CHECK(s.geo.rect(none) == was[2]);
  CHECK(s.geo.rect(year) == was[3]);
  CHECK(s.geo.rect(s.open) == kMaster);  // the open one is what it is
}

TEST_CASE("song space (SS.1): a song outside the songs folder lies beside it") {
  Space s;
  s.year("2026", 30);
  s.read("");
  CHECK(s.geo.open() == SpaceGeo::kNone);
  const SpaceRect root = s.geo.rect(s.map.root());
  CHECK(kMaster.x0 > root.x1);
  CHECK(s.geo.all().x1 >= kMaster.x1);
  CHECK(s.geo.at(s.map, kMaster.cx(), kMaster.cy()) == SpaceGeo::kNone);
}

TEST_CASE("song space (SS.1): held: a folder's ground stands still on the screen when the open song is put elsewhere on it") {
  Space s;
  s.year("2026", 40);
  s.year("2025", 9);
  s.read();
  const uint32_t f = s.of("2026"), other = s.of("2026/Song 9"), next = s.of("2025");
  const SpaceFrame was = s.geo.frame(f);
  double x = s.geo.rect(f).x0, y = s.geo.rect(f).y0, zoom = 1000.0 / s.geo.rect(f).w();
  const auto screen = [&](uint32_t i) {
    const SpaceRect r = s.geo.rect(i);
    return SpaceRect{(r.x0 - x) * zoom, (r.y0 - y) * zoom, (r.x1 - x) * zoom, (r.y1 - y) * zoom};
  };
  const SpaceRect o0 = screen(other), n0 = screen(next), s0 = screen(s.open);

  // While it is dragged: only itself (and whom it pushes) moves on the screen, though the world is its own.
  const SongBox to = s.map.bounds(f);
  const std::vector<SongMap::Put> put = s.map.tryMove(s.open, to.x + 0.5f * to.w + 300.0f, 0.0f);
  REQUIRE(put.size() == 1);
  s.geo.make(s.map, s.open, kMaster, put, f);
  held(was, s.geo.frame(f), x, y, zoom);
  CHECK(s.geo.rect(s.open) == kMaster);
  const auto near = [](const SpaceRect& a, const SpaceRect& b, double by) {
    return std::fabs(a.x0 - b.x0) < by && std::fabs(a.y0 - b.y0) < by && std::fabs(a.x1 - b.x1) < by && std::fabs(a.y1 - b.y1) < by;
  };
  CHECK(near(screen(other), o0, 0.01));
  CHECK(near(screen(next), n0, 0.01));  // the folder keeps its fit until the song is let go
  CHECK(screen(s.open).x0 > s0.x0 + 100.0);

  // Let go: the folder is larger now and has a finer ground in the same box; the one beside it stands where it stood in theirs.
  const SpaceFrame root = s.geo.frame(s.map.root());
  REQUIRE(s.map.move(s.open, put[0].to.x, put[0].to.y));
  s.geo.make(s.map, s.open, kMaster);
  CHECK(s.geo.shape(f)->all.w > to.w + 200.0f);
  const SpaceFrame now = s.geo.frame(s.map.root());
  held(root, now, x, y, zoom);
  CHECK(near(screen(next), n0, 0.01));
}

TEST_CASE("song space (SS.1): an outline is built again only when what is on its ground has changed") {
  Space s;
  s.year("2026", 185);
  s.year("2025", 20);
  s.read();
  const auto a = s.geo.shape(s.of("2026")), b = s.geo.shape(s.of("2025"));
  s.geo.make(s.map, s.open, kMaster);
  CHECK(s.geo.shape(s.of("2026")) == a);
  s.map.move(s.of("2025/Song 2"), 900.0f, 0.0f);
  s.geo.make(s.map, s.open, kMaster);
  CHECK(s.geo.shape(s.of("2026")) == a);
  CHECK(s.geo.shape(s.of("2025")) != b);
}

TEST_CASE("song space (SS.1): the songs' own outlines: closed, across their whole box, not all alike") {
  Space s;
  s.year("2026", 60);
  s.read();
  std::vector<const void*> kinds;
  for (const uint32_t c : s.map[s.of("2026")].items) {
    const SpaceGeo::SongShape& o = SpaceGeo::songShape(s.map[c].key);
    REQUIRE(o.line.size() > 12);
    CHECK(o.line.size() < 200);
    // Seen close: the same outline without corners (no turn of more than 12 degrees).
    const auto& fine = SpaceGeo::songShape(s.map[c].key, true).line;
    CHECK(fine.size() > o.line.size());
    float turn = 0.0f, apart = 0.0f;
    for (size_t i = 1; i + 1 < fine.size(); ++i) {
      const float ax = fine[i].x - fine[i - 1].x, ay = fine[i].y - fine[i - 1].y, bx = fine[i + 1].x - fine[i].x, by = fine[i + 1].y - fine[i].y;
      turn = std::max(turn, std::fabs(std::atan2(ax * by - ay * bx, ax * bx + ay * by)));
      float near = 1.0f;
      for (size_t k = 1; k < o.line.size(); ++k) {
        const float ex = o.line[k].x - o.line[k - 1].x, ey = o.line[k].y - o.line[k - 1].y, l = std::max(1e-9f, ex * ex + ey * ey);
        const float q = std::clamp(((fine[i].x - o.line[k - 1].x) * ex + (fine[i].y - o.line[k - 1].y) * ey) / l, 0.0f, 1.0f);
        near = std::min(near, std::hypot(fine[i].x - o.line[k - 1].x - q * ex, fine[i].y - o.line[k - 1].y - q * ey));
      }
      apart = std::max(apart, near);
    }
    CHECK(turn < 0.21f);
    CHECK(apart < 0.012f);
    CHECK(o.line.front().x == doctest::Approx(o.line.back().x));
    float x0 = 1, x1 = 0, y0 = 1, y1 = 0;
    for (const auto p : o.line) x0 = std::min(x0, p.x), x1 = std::max(x1, p.x), y0 = std::min(y0, p.y), y1 = std::max(y1, p.y);
    CHECK(x0 == doctest::Approx(0.0f).epsilon(0.02));
    CHECK(x1 == doctest::Approx(1.0f).epsilon(0.02));
    CHECK(y0 == doctest::Approx(0.0f).epsilon(0.02));
    CHECK(y1 == doctest::Approx(1.0f).epsilon(0.02));
    CHECK_FALSE(o.fill.indices.empty());
    if (std::find(kinds.begin(), kinds.end(), &o) == kinds.end()) kinds.push_back(&o);
  }
  CHECK(kinds.size() > 8);
}

TEST_CASE("song space (SS.1): a song's name fits into its island, between its words, cut when it is too long") {
  constexpr float kW = 100.0f, kH = 62.0f;
  const auto fits = [&](const std::string& name) {
    const SongLabel l = labelFor(name, kW, kH);
    CAPTURE(name);
    REQUIRE(l.count >= 1);
    CHECK(l.size >= 0.149f * kH);
    CHECK(l.size * (1.0f + SongLabel::kLine * static_cast<float>(l.count - 1)) <= 0.81f * kH);
    for (uint32_t i = 0; i < l.count; ++i) CHECK(l.size * nameEms(l.lines[i]) <= 0.87f * kW);
    return l;
  };
  const SongLabel two = fits("Night harbour");
  CHECK(two.count == 2);
  CHECK(two.lines[0] == "Night");
  CHECK(two.lines[1] == "harbour");
  CHECK_FALSE(two.cut);
  CHECK(fits("Lift").count == 1);
  CHECK(fits("2026-03-04_slow_idea_v2").count >= 2);
  const SongLabel longest = fits("A very long name of a song that nobody would ever read to its end on a map of songs, version 12");
  CHECK(longest.cut);
  CHECK(longest.count == 3);
  CHECK(longest.lines[2].ends_with("\xE2\x80\xA6"));
  CHECK(fits("Aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa").cut);
  CHECK(fits("\xC3\x9C" "berfl\xC3\xBC" "ssigkeitsgesellschaftsvorstandsvorsitzendenkonferenz\xC3\xBC\xC3\xBC\xC3\xBC").count == 3);
  CHECK(labelFor("", kW, kH).count == 0);
}

TEST_CASE("song space (SS.1): times of a drive of 1,000 songs") {
  Space s;
  for (int i = 0; i < 20; ++i) s.year("Year " + std::to_string(i), i == 0 ? 185 : 43);
  s.read("Year 0/Song 3");
  using Clock = std::chrono::steady_clock;
  const auto ms = [](Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); };
  SpaceGeo fresh;
  auto t = Clock::now();
  fresh.make(s.map, s.open, kMaster);
  const double first = ms(t);
  t = Clock::now();
  fresh.make(s.map, s.open, kMaster);
  const double again = ms(t);
  const uint32_t f = s.of("Year 0");
  t = Clock::now();
  for (int i = 0; i < 20; ++i) fresh.make(s.map, s.open, kMaster, s.map.tryMove(s.open, 40.0f * static_cast<float>(i), 0.0f), f);
  MESSAGE("all outlines " << first << " ms, again " << again << ", one step of a drag among 185 " << ms(t) / 20.0);
}
