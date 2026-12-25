// SS.1: where the songs lie (song_map.h): grown places, places by hand, orders, what is kept over renames and restarts. The trees are
// made up here: no files but songs.json.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <random>
#include <set>

#include "../support/song_disk.h"
#include "library_test_util.h"
#include "pq/library/song_map.h"

using namespace pq::library;
using namespace pq::library::test;
using namespace song_disk;

namespace {

using Boxes = std::vector<std::pair<uint32_t, SongBox>>;
Boxes places(const SongMap& m, uint32_t folder, bool mine = false) {
  Boxes out;
  for (const uint32_t c : m[folder].items) out.push_back({c, mine ? m[c].mine : m[c].now});
  std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  return out;
}
int overlaps(const SongMap& m, uint32_t folder, bool shownOnly = false) {
  int n = 0;
  const auto& in = m[folder].items;
  for (size_t a = 0; a < in.size(); ++a)
    for (size_t b = a + 1; b < in.size(); ++b)
      if (!shownOnly || (m[in[a]].shown && m[in[b]].shown)) n += apart(m[in[a]].now, m[in[b]].now, -0.1f) ? 0 : 1;
  return n;
}
// The names of what a folder shows as they are read: row by row from the top, left to right. A row: whatever overlaps in height with the first
// of it that is not read yet.
std::vector<std::string> read(const SongMap& m, uint32_t folder) {
  std::vector<uint32_t> left;
  for (const uint32_t c : m[folder].items)
    if (m[c].shown) left.push_back(c);
  std::sort(left.begin(), left.end(), [&](uint32_t a, uint32_t b) { return m[a].now.y - 0.5f * m[a].now.h < m[b].now.y - 0.5f * m[b].now.h; });
  std::vector<std::string> out;
  while (!left.empty()) {
    float bottom = m[left[0]].now.y + 0.5f * m[left[0]].now.h;
    size_t n = 0;
    while (n < left.size() && m[left[n]].now.y - 0.5f * m[left[n]].now.h < bottom) {
      bottom = std::max(bottom, m[left[n]].now.y + 0.5f * m[left[n]].now.h);
      ++n;
    }
    std::sort(left.begin(), left.begin() + static_cast<ptrdiff_t>(n), [&](uint32_t a, uint32_t b) { return m[a].now.x < m[b].now.x; });
    for (size_t k = 0; k < n; ++k) out.push_back(m[left[k]].name);
    left.erase(left.begin(), left.begin() + static_cast<ptrdiff_t>(n));
  }
  return out;
}

Disk year(int n) {
  Disk d;
  std::mt19937 g(5);
  for (int i = 0; i < n; ++i) d.song("2026/Song " + std::to_string(i), 1 + static_cast<double>(g() % 360), i, 3'000 + g() % 4'000'000);
  return d;
}

}  // namespace

TEST_CASE("song map (SS.1): places are grown: no overlaps, no table, the same whatever the order they were read in") {
  Disk d = year(185);
  d.song("Loose one");
  d.at("2027");  // empty
  SongMap m;
  CHECK(m.follow(d.tree()));
  const uint32_t f = id(m, "2026");
  CHECK(overlaps(m, f) == 0);
  CHECK(overlaps(m, m.root()) == 0);
  CHECK(m[f].songs == 185);
  CHECK(item(m, "2027").now.w > 0.0f);

  // Not a table: hardly two of them stand in one line or in one column. And together, not scattered: more island than water.
  std::set<int> xs, ys;
  double area = 0.0;
  for (const auto& [i, b] : places(m, f)) {
    xs.insert(static_cast<int>(std::lround(b.x * 4)));
    ys.insert(static_cast<int>(std::lround(b.y * 4)));
    area += double{b.w} * b.h;
  }
  CHECK(xs.size() > 165);
  CHECK(ys.size() > 150);
  const SongBox all = m.bounds(f);
  CHECK(area > 0.5 * all.w * all.h * 0.785);  // (of an ellipse)
  CHECK(all.w > 1.1f * all.h);

  std::mt19937 g(9);
  std::shuffle(d.at("2026").in.begin(), d.at("2026").in.end(), g);
  std::shuffle(d.root.in.begin(), d.root.in.end(), g);
  SongMap other;
  other.follow(d.tree());
  for (const uint32_t c : m[f].items) CHECK(other[other.find(m[c].key.path)].now == m[c].now);
  CHECK(other[other.find(m[f].key.path)].now == m[f].now);
}

TEST_CASE("song map (SS.1): what is there never moves for a new song; a scan without news changes nothing") {
  Disk d = year(40);
  SongMap m;
  m.follow(d.tree());
  const uint32_t f = id(m, "2026");
  const Boxes was = places(m, f);
  const SongBox folder = m[f].now;
  const uint32_t v = m.version();
  CHECK_FALSE(m.follow(d.tree()));
  CHECK(m.version() == v);
  for (int i = 0; i < 60; ++i) d.song("2026/New " + std::to_string(i), 2, 500 - i);  // (some look older)
  d.song("Another folder/x");
  CHECK(m.follow(d.tree()));
  CHECK(overlaps(m, f) == 0);
  CHECK(overlaps(m, m.root()) == 0);
  for (const auto& [i, b] : was) CHECK(m[i].now == b);
  CHECK(m[f].now == folder);  // it got a finer ground, not a larger box
  CHECK(m[f].songs == 100);
}

TEST_CASE("song map (SS.1): renamed, moved, gone and back: the place is the file's") {
  Disk d = year(12);
  d.song("2025/Old one");
  SongMap m;
  m.follow(d.tree());
  const uint32_t f = id(m, "2026"), a = id(m, "2026/Song 3"), b = id(m, "2026/Song 4");
  REQUIRE(m.move(a, 900.0f, 40.0f));

  SUBCASE("a song and its folder renamed") {
    const Boxes was = places(m, f);
    d.at("2026/Song 3").name = "Glass harbour";
    d.at("2026").name = "This year";
    CHECK(m.follow(d.tree()));
    CHECK(places(m, f) == was);
    CHECK(id(m, "This year/Glass harbour") == a);
  }
  SUBCASE("two that swapped names") {
    d.at("2026/Song 3").name = "x";
    d.at("2026/Song 4").name = "Song 3";
    d.at("2026/x").name = "Song 4";
    const SongBox pa = m[a].now, pb = m[b].now;
    m.follow(d.tree());
    CHECK(m[a].name == "Song 4");
    CHECK(m[a].now == pa);
    CHECK(m[b].now == pb);
    CHECK(id(m, "2026/Song 4") == a);
  }
  SUBCASE("a folder moved into another keeps its ground") {
    const Boxes was = places(m, f);
    Disk::Entry e = d.take("2026");
    d.at("All").in.push_back(e);
    m.follow(d.tree());
    CHECK(id(m, "All/2026") == f);
    CHECK(places(m, f) == was);
    CHECK(m[id(m, "All")].songs == 12);
  }
  SUBCASE("without file ids the path does it, and a file that was put in another's place takes it") {
    d.at("2026/Song 3").id = 0;
    m.follow(d.tree());
    CHECK(id(m, "2026/Song 3") == a);
    CHECK(m[a].now.x == 900.0f);
    d.at("2026/Song 3").id = 999;
    m.follow(d.tree());
    CHECK(m[a].now.x == 900.0f);
  }
  SUBCASE("gone for a while: back where it was, and off whoever took the spot") {
    const Disk::Entry e = d.take("2026/Song 3");
    CHECK(m.follow(d.tree()));
    CHECK_FALSE(m[a].here);
    CHECK(m[f].songs == 11);
    d.at("2026").in.push_back(e);
    m.follow(d.tree());
    CHECK(m[a].here);
    CHECK(m[a].now.x == 900.0f);
    (void)d.take("2026/Song 3");
    m.follow(d.tree());
    REQUIRE(m.move(b, 905.0f, 45.0f));
    d.at("2026").in.push_back(e);
    m.follow(d.tree());
    CHECK(overlaps(m, f) == 0);
  }
  SUBCASE("a folder that could not be read, a scan that was stopped: nothing is taken for gone") {
    Disk::Entry& e = d.at("2026");
    e.read = false;
    const auto in = std::move(e.in);
    e.in.clear();
    m.follow(d.tree());
    CHECK(m[a].here);
    CHECK(m[f].songs == 12);
    d.at("2026").read = true;
    SongTree part = d.tree();
    part.whole = false;
    m.follow(part);
    CHECK(m[a].here);
    m.follow(d.tree());
    CHECK_FALSE(m[a].here);
  }
}

TEST_CASE("song map (SS.1): by hand: any place; neighbours move only when it lies on them, and nothing ends up on anything") {
  Disk d = year(60);
  SongMap m;
  m.follow(d.tree());
  const uint32_t f = id(m, "2026"), a = id(m, "2026/Song 7");
  const Boxes was = places(m, f);
  const SongBox all = m.bounds(f);
  REQUIRE(m.tryMove(a, all.x + all.w, 3.0f).size() == 1);
  REQUIRE(m.move(a, all.x + all.w, 3.0f));  // free water
  for (const auto& [i, b] : was)
    if (i != a) CHECK(m[i].now == b);
  CHECK(m[a].now.x == all.x + all.w);
  CHECK(m[a].byHand);

  // Onto another, a little to its right: that one goes left, just off it.
  const uint32_t b = id(m, "2026/Song 0");
  const SongBox there = m[b].now;
  const std::vector<SongMap::Put> put = m.tryMove(a, there.x + 0.8f * 0.5f * (there.w + m[a].now.w), there.y);
  REQUIRE(put.size() >= 2);
  CHECK(put[0].item == a);
  const auto it = std::find_if(put.begin(), put.end(), [&](const auto& p) { return p.item == b; });
  REQUIRE(it != put.end());
  CHECK(it->to.x < there.x);
  CHECK(it->to.y == there.y);

  std::mt19937 g(3);
  std::uniform_real_distribution<float> x(-0.5f * all.w, 0.5f * all.w), y(-0.5f * all.h, 0.5f * all.h);
  for (int k = 0; k < 200; ++k) {
    const uint32_t c = m[f].items[g() % m[f].items.size()];
    const float px = x(g), py = y(g);
    const std::vector<SongMap::Put> said = m.tryMove(c, px, py);
    if (!m.move(c, px, py)) continue;
    CHECK(m[c].now.x == px);
    CHECK(m[c].now.y == py);
    for (const SongMap::Put& p : said) CHECK(m[p.item].now == p.to);  // what the drag showed
    REQUIRE(overlaps(m, f) == 0);
  }
}

TEST_CASE("song map (SS.1): undo and redo, one step an edit; what came meanwhile makes room") {
  Disk d = year(30);
  SongMap m;
  m.follow(d.tree());
  const uint32_t f = id(m, "2026"), a = id(m, "2026/Song 7");
  std::vector<Boxes> states{places(m, f)};
  const auto keep = [&] { states.push_back(places(m, f)); };
  REQUIRE(m.move(a, 0.0f, 0.0f));
  keep();
  REQUIRE(m.move(id(m, "2026/Song 9"), 30.0f, 10.0f));
  keep();
  REQUIRE(m.resetLayout(f));
  keep();
  CHECK_FALSE(m[a].byHand);
  CHECK(states[3] == states[0]);  // grown as it was the first time
  for (size_t k = states.size() - 1; k-- > 0;) {
    CHECK(m.undo() == f);
    CHECK(places(m, f) == states[k]);
  }
  CHECK_FALSE(m.undo().has_value());
  for (size_t k = 1; k < states.size(); ++k) {
    CHECK(m.redo() == f);
    CHECK(places(m, f) == states[k]);
  }
  CHECK_FALSE(m.redo().has_value());

  // Moved away; a new song takes a spot; undone: the new one goes, not the old one.
  REQUIRE(m.undo().has_value());
  REQUIRE(m.undo().has_value());
  REQUIRE(m.undo().has_value());
  REQUIRE(m.move(a, 3000.0f, 0.0f));
  CHECK_FALSE(m.canRedo());
  for (int i = 0; i < 25; ++i) d.song("2026/New " + std::to_string(i), 1, 600);
  m.follow(d.tree());
  m.undo();
  CHECK(overlaps(m, f) == 0);
  for (const auto& [i, b] : states[0]) CHECK(m[i].now == b);
}

TEST_CASE("song map (SS.1): By Name: upper and lower case alike, numbers as numbers, folders first; equal names keep one order") {
  Disk d;
  std::vector<std::string> want{"9 lives", "10 lives", "alpha", "Beta 2", "beta 10", "Beta 10b", "Gamma", "zeta"};
  std::vector<std::string> in = want;
  std::mt19937 g(4);
  std::shuffle(in.begin(), in.end(), g);
  for (const std::string& n : in) d.song(n, 3);
  want.insert(want.end() - 1, "gamma");  // a loose Live Set beside a song of its name, older
  d.song("gamma", 2, 0, 40'000, SongKind::LiveSet);
  d.song("Year 10/x");
  d.song("year 2/x");
  SongMap m;
  m.follow(d.tree());
  REQUIRE(m.arrange(m.root(), SongArrange::Name));
  std::vector<std::string> all{"year 2", "Year 10"};
  all.insert(all.end(), want.begin(), want.end());
  CHECK(read(m, m.root()) == all);
  CHECK(overlaps(m, m.root()) == 0);
  CHECK(m[m.root()].headings.empty());
  // Read in another order, the same places.
  std::reverse(d.root.in.begin(), d.root.in.end());
  SongMap other;
  other.follow(d.tree());
  other.arrange(other.root(), SongArrange::Name);
  CHECK(read(other, other.root()) == all);
  for (const uint32_t c : m[m.root()].items) CHECK(other[other.find(m[c].key.path)].now == m[c].now);
}

TEST_CASE("song map (SS.1): By Date: newest first, equal dates by name, months and years begin with their heading") {
  Disk d;
  SUBCASE("no headings for a handful") {
    d.song("b", 10);
    d.song("C", 10);
    d.song("a", 10);
    d.song("new", 20);
    d.song("old", 1);
    SongMap m;
    m.follow(d.tree());
    m.arrange(m.root(), SongArrange::Date);
    CHECK(read(m, m.root()) == std::vector<std::string>{"new", "a", "b", "C", "old"});
    CHECK(m[m.root()].headings.empty());
  }
  SUBCASE("months") {
    for (int i = 0; i < 90; ++i) d.song("Song " + std::to_string(i), i);  // January, February, March
    SongMap m;
    m.follow(d.tree());
    m.arrange(m.root(), SongArrange::Date);
    std::vector<std::string> want;
    for (int i = 90; i-- > 0;) want.push_back("Song " + std::to_string(i));
    CHECK(read(m, m.root()) == want);
    CHECK(overlaps(m, m.root()) == 0);
    const std::vector<SongHeading>& h = m[m.root()].headings;
    REQUIRE(h.size() == 3);
    CHECK(h[0].text == "March 2026");
    CHECK(h[1].text == "February 2026");
    CHECK(h[2].text == "January 2026");
    for (const SongHeading& t : h)  // in the water
      for (const uint32_t c : m[m.root()].items)
        CHECK(apart(m[c].now, {t.x + 40.0f, t.y, 80.0f, 0.8f * SongMap::kHeadingH}, 0.0f));
    // The first of February stands under its heading.
    const SongItem& feb = item(m, "Song 58");
    CHECK(feb.now.y > h[1].y);
    CHECK(std::fabs(feb.now.x - 0.5f * feb.now.w - h[1].x) < 1.0f);
  }
  SUBCASE("years when there are too few for months; a song that is changed goes to the front") {
    for (int i = 0; i < 24; ++i) d.song("Song " + std::to_string(i), -120.0 * i);
    SongMap m;
    m.follow(d.tree());
    m.arrange(m.root(), SongArrange::Date);
    REQUIRE(m[m.root()].headings.size() == 9);
    CHECK(m[m.root()].headings[0].text == "2026");
    CHECK(m[m.root()].headings[8].text == "2018");
    d.at("Song 20").changed = day(30);
    CHECK(m.follow(d.tree()));
    CHECK(read(m, m.root()).front() == "Song 20");
  }
}

TEST_CASE("song map (SS.1): an order leaves My Places as they are, a drag makes what is seen My Places, undo gives both back") {
  Disk d = year(50);
  d.song("2026/In a set", 4, 4, 90'000, SongKind::LiveSet);
  SongMap m;
  m.follow(d.tree());
  const uint32_t f = id(m, "2026"), a = id(m, "2026/Song 7");
  REQUIRE(m.move(a, 700.0f, -300.0f));
  const Boxes mine = places(m, f);

  for (const SongArrange how : {SongArrange::Name, SongArrange::Date, SongArrange::Shuffle, SongArrange::Name}) {
    REQUIRE(m.arrange(f, how, 77));
    CHECK(places(m, f) != mine);
    CHECK(places(m, f, true) == mine);
    CHECK(overlaps(m, f) == 0);
  }
  CHECK_FALSE(m.arrange(f, SongArrange::Name));
  SUBCASE("there and back") {
    m.arrange(f, SongArrange::Mine);
    CHECK(places(m, f) == mine);
    CHECK(m[a].byHand);
  }
  SUBCASE("a drag while sorted") {
    const Boxes sorted = places(m, f);
    const SongBox all = m.bounds(f);
    REQUIRE(m.move(a, all.x + all.w, 0.0f));
    CHECK(m[f].arrange == SongArrange::Mine);
    for (const auto& [i, b] : sorted)
      if (i != a) CHECK(m[i].now == b);  // nothing jumps
    REQUIRE(m.move(a, all.x + 2.0f * all.w, 0.0f));
    m.undo();
    m.undo();
    CHECK(m[f].arrange == SongArrange::Name);
    CHECK(places(m, f) == sorted);
    CHECK(places(m, f, true) == mine);
    m.arrange(f, SongArrange::Mine);
    CHECK(places(m, f) == mine);
  }
  SUBCASE("a drag while sorted without the Live Sets: those turn up beside, not under") {
    m.showLiveSets(false);
    REQUIRE(m.move(a, 0.0f, 0.0f));
    m.showLiveSets(true);
    CHECK(overlaps(m, f) == 0);
  }
}

TEST_CASE("song map (SS.1): Shuffle: another arrangement each time, and a new song moves nobody in it") {
  Disk d = year(40);
  SongMap m;
  m.follow(d.tree());
  const uint32_t f = id(m, "2026");
  REQUIRE(m.arrange(f, SongArrange::Shuffle, 1));
  const Boxes one = places(m, f);
  REQUIRE(m.arrange(f, SongArrange::Shuffle, 2));
  const Boxes two = places(m, f);
  CHECK(one != two);
  CHECK(overlaps(m, f) == 0);
  d.song("2026/New", 1, 900);
  m.follow(d.tree());
  for (const auto& [i, b] : two) CHECK(m[i].now == b);
  CHECK(overlaps(m, f) == 0);
  CHECK(item(m, "2026/New").mine.w > 0.0f);  // My Places has one for it too
  m.arrange(f, SongArrange::Mine);
  CHECK(overlaps(m, f) == 0);
}

TEST_CASE("song map (SS.1): Live Sets off: not drawn, not counted, a folder of nothing else goes; on again: where they were") {
  Disk d = year(6);
  for (int i = 0; i < 9; ++i) d.song("Live/Set " + std::to_string(i), 2, 2, 100'000, SongKind::LiveSet);
  d.song("2026/A set", 3, 3, 100'000, SongKind::LiveSet);
  d.at("Empty");
  SongMap m;
  m.follow(d.tree());
  const Boxes was = places(m, m.root());
  CHECK(m[m.root()].songs == 16);
  m.showLiveSets(false);
  CHECK(m[m.root()].songs == 6);
  CHECK_FALSE(item(m, "Live").shown);
  CHECK(item(m, "Empty").shown);
  CHECK(item(m, "2026").shown);
  m.arrange(id(m, "2026"), SongArrange::Name);
  CHECK(read(m, id(m, "2026")).size() == 6);
  m.showLiveSets(true);
  CHECK(read(m, id(m, "2026")).front() == "A set");
  CHECK(places(m, m.root()) == was);
}

TEST_CASE("song map (SS.1): songs.json keeps whether Live Sets are shown") {
  TempTree tmp("song_map_sets");
  SongMap m(tmp.root() / "songs.json");
  REQUIRE(m.load().ok());
  CHECK(m.liveSets() == SongMap::kShowLiveSets);
  m.follow(year(3).tree());
  m.showLiveSets(!SongMap::kShowLiveSets);
  REQUIRE(m.save().ok());
  SongMap again(m.file());
  REQUIRE(again.load().ok());
  CHECK(again.liveSets() == !SongMap::kShowLiveSets);
}

TEST_CASE("song map (SS.1): songs.json: everything is back before the folder is read") {
  TempTree tmp("song_map");
  const fs::path file = tmp.root() / "songs.json";
  Disk d = year(25);
  d.song("2025/a");
  d.song("2025/b");
  SongMap m(file);
  CHECK(m.load().ok());  // no file yet
  m.follow(d.tree());
  const uint32_t f = id(m, "2026");
  m.move(id(m, "2026/Song 3"), 500.0f, 100.0f);
  m.arrange(f, SongArrange::Shuffle, 5);
  m.arrange(m.root(), SongArrange::Name);
  m.arrange(id(m, "2025"), SongArrange::Date);
  const Disk::Entry gone = d.take("2026/Song 4");
  m.follow(d.tree());
  REQUIRE(m.save().ok());

  SongMap n(file);
  REQUIRE(n.load().ok());
  CHECK(n.root() == SongMap::kNone);
  REQUIRE(n.rootAt("c:/songs"));
  CHECK(n[n.root()].songs == 26);
  CHECK(n[n.root()].arrange == SongArrange::Name);
  const auto alike = [&] {
    for (const std::string folder : {"", "2025", "2026"}) {
      const SongItem &x = item(m, folder), &y = item(n, folder);
      CHECK(x.items.size() == y.items.size());
      for (const uint32_t c : x.items) {
        const SongItem& o = n[n.find(m[c].key.path)];
        CHECK(o.name == m[c].name);
        CHECK(o.now == m[c].now);
        CHECK(o.mine == m[c].mine);
        CHECK(o.byHand == m[c].byHand);
      }
    }
  };
  alike();
  CHECK_FALSE(n.follow(d.tree()));  // and the scan has no news
  d.at("2026").in.push_back(gone);
  m.follow(d.tree());
  n.follow(d.tree());
  alike();  // … the one that was gone at the time included

  SUBCASE("another songs folder and back") {
    const Boxes was = places(n, n.root());
    CHECK_FALSE(n.rootAt("C:\\Elsewhere"));
    REQUIRE(n.rootAt("C:\\Songs\\2026"));
    CHECK(n[n.root()].songs == 25);
    REQUIRE(n.rootAt("C:\\Songs"));
    CHECK(places(n, n.root()) == was);
  }
  SUBCASE("a file that is none") {
    writeText(file, "not json");
    SongMap bad(file);
    CHECK_FALSE(bad.load().ok());
    CHECK(bad.items().empty());
    CHECK_FALSE(bad.saveBlocked());  // moved aside
    writeText(file, R"({"items": [7, {"path": "C:\\Songs", "in": 5}, {"path": "C:\\Songs\\a", "in": 1, "kind": 99, "at": [1, "x"]}]})");
    CHECK(bad.load().ok());
    CHECK(bad.rootAt("C:\\Songs"));
    CHECK(bad[bad.root()].songs == 0);
    bad.follow(d.tree());
    CHECK(bad[bad.root()].songs == 27);
  }
}

TEST_CASE("song map (SS.1): times of 2,000 songs in one folder") {
  const Disk d = year(2000);
  const SongTree t = d.tree();
  SongMap m;
  auto t0 = std::chrono::steady_clock::now();
  m.follow(t);
  const double grow = msSince(t0);
  const uint32_t f = id(m, "2026");
  t0 = std::chrono::steady_clock::now();
  m.arrange(f, SongArrange::Name);
  const double name = msSince(t0);
  t0 = std::chrono::steady_clock::now();
  m.arrange(f, SongArrange::Date);
  const double date = msSince(t0);
  m.arrange(f, SongArrange::Mine);
  t0 = std::chrono::steady_clock::now();
  size_t moved = 0;
  for (int k = 0; k < 100; ++k) moved += m.tryMove(m[f].items[0], 5.0f * static_cast<float>(k), 0.0f).size();
  const double drag = msSince(t0) / 100.0;
  t0 = std::chrono::steady_clock::now();
  (void)m.follow(t);
  const double again = msSince(t0);
  t0 = std::chrono::steady_clock::now();
  const size_t bytes = m.serialize().size();
  MESSAGE("grown in " << grow << " ms, by name " << name << ", by date " << date << ", one step of a drag " << drag << " (" << moved / 100 << " moved), a scan without news "
                      << again << ", songs.json " << bytes / 1024 << " KB in " << msSince(t0));
  CHECK(overlaps(m, f) == 0);
}
