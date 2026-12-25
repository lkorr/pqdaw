// IS.4: where the islands of the circuit view lie (island_arrange.h): columns in track order with the Σ right of them and the
// sends under its row, homes that a push is never written into, the user's places, and over random songs: nothing overlaps,
// every cable's way is free, one more island moves only what it touches, what is undone is exactly as it was.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <random>
#include <vector>

#include "pq/views/project_patch/island_arrange.h"

using namespace pq::views::project_patch;

namespace {

using K = IslandKind;

struct Box {
  float x0, y0, x1, y1;
};
bool overlap(const Box& a, const Box& b, float by = 0.01f) {
  return a.x0 + by < b.x1 && b.x0 + by < a.x1 && a.y0 + by < b.y1 && b.y0 + by < a.y1;
}
bool inside(const Box& a, const Box& b, float pad) {  // a, with `pad` round it, in b
  return a.x0 - pad > b.x0 - 0.02f && a.y0 - pad > b.y0 - 0.02f && a.x1 + pad < b.x1 + 0.02f && a.y1 + pad < b.y1 + 0.02f;
}

struct Song {
  std::vector<IslandBox> boxes;
  IslandArrangeParams params;
  IslandArrangement out;
  uint32_t nextId = 1;

  uint32_t add(K kind, uint32_t parent, float w = 1000.0f, float h = 144.0f) {
    IslandBox b;
    b.id = nextId++;
    b.kind = kind, b.parent = parent;
    size(b, w, h);
    b.label = kind == K::Track ? 0.0f : 60.0f;
    boxes.push_back(b);
    return static_cast<uint32_t>(boxes.size()) - 1;
  }
  static void size(IslandBox& b, float w, float h) { b.w = w, b.h = h, b.inY = b.outY = 0.5f * h, b.outX = w; }
  // A track before boxes[at].
  void insert(uint32_t at, uint32_t parent, float w, float h) {
    add(K::Track, parent, w, h);
    std::rotate(boxes.begin() + at, boxes.end() - 1, boxes.end());
    for (IslandBox& b : boxes)
      if (b.id != nextId - 1 && b.parent != kNoIsland && b.parent >= at) ++b.parent;
  }
  void erase(uint32_t at) {
    boxes.erase(boxes.begin() + at);
    for (IslandBox& b : boxes)
      if (b.parent != kNoIsland && b.parent > at) --b.parent;
  }
  const std::vector<IslandPlace>& arrange() {
    arrangeIslands(boxes, params, out);
    REQUIRE(out.places.size() == boxes.size());
    return out.places;
  }
  const std::vector<IslandPlace>& arrangeAndKeep() {  // as the view does
    arrange();
    for (const NewIslandHome& h : out.homes) (h.row ? boxes[h.box].row : boxes[h.box].home) = h.home;
    return out.places;
  }
  void drag(uint32_t i, float x, float y) { boxes[i].home = {x, y, boxes[boxes[i].parent].id, HomeBy::User}; }

  Box box(uint32_t i) const {  // in its parent's units
    const IslandPlace& p = out.places[i];
    return {p.x + p.x0, p.y + p.y0, p.x + p.x1, p.y + p.y1};
  }
  Box own(uint32_t i) const { return {out.places[i].x0, out.places[i].y0, out.places[i].x1, out.places[i].y1}; }
  Box row(uint32_t i) const {
    const IslandPlace& p = out.places[i];
    return {p.rowX, p.rowY, p.rowX + boxes[i].w, p.rowY + boxes[i].h};
  }
  std::vector<uint32_t> children(uint32_t p) const {
    std::vector<uint32_t> v;
    for (uint32_t i = 0; i < boxes.size(); ++i)
      if (boxes[i].parent == p) v.push_back(i);
    return v;
  }
  float gap(uint32_t p) const { return boxes[p].kind == K::Master ? params.topGap : params.gap; }
};

bool same(const IslandPlace& a, const IslandPlace& b) {
  return a.x == b.x && a.y == b.y && a.x0 == b.x0 && a.y0 == b.y0 && a.x1 == b.x1 && a.y1 == b.y1 && a.rowX == b.rowX && a.rowY == b.rowY && a.sumX == b.sumX &&
         a.sumY == b.sumY && a.outX == b.outX && a.outY == b.outY && a.busX == b.busX && a.cableX == b.cableX && a.cableY == b.cableY && a.way == b.way;
}
bool same(const std::vector<IslandPlace>& a, const std::vector<IslandPlace>& b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const IslandPlace& x, const IslandPlace& y) { return same(x, y); });
}

// Everything that holds for any song: counts what does not.
struct Faults {
  int overlaps = 0, outside = 0, blocked = 0, backwards = 0, order = 0, sends = 0, floating = 0, loose = 0, crossed = 0;
  int all() const { return overlaps + outside + blocked + backwards + order + sends + floating + loose + crossed; }
};

// Whether cable `a` crosses bus `b` on the way into the same Σ: each as the straight pieces of its way (a curve as it is drawn),
// without the last part, where they all come together.
std::vector<std::pair<float, float>> wayOf(const IslandPlace& at, const IslandPlace& q) {
  const float oy = q.y + q.outY, x = q.cableX;
  if (q.way == CableWay::Trunk) return {{x, oy}, {x, at.sumY}, {at.sumX, at.sumY}};
  if (q.way == CableWay::Bus) return {{x, oy}, {x, q.cableY}, {at.busX, q.cableY}, {at.busX, at.sumY}, {at.sumX, at.sumY}};
  std::vector<std::pair<float, float>> out;
  const float h = std::max(80.0f, 0.55f * (at.sumX - x));
  for (int k = 0; k <= 40; ++k) {
    const float t = static_cast<float>(k) / 40.0f, n = 1.0f - t, c1 = 3.0f * n * n * t, c2 = 3.0f * n * t * t;
    out.push_back({n * n * n * x + c1 * (x + h) + c2 * (at.sumX - h) + t * t * t * at.sumX, (n * n * n + c1) * oy + (c2 + t * t * t) * at.sumY});
  }
  return out;
}
bool cross(const IslandPlace& at, const IslandPlace& a, const IslandPlace& b) {
  const auto u = wayOf(at, a), v = wayOf(at, b);
  const float off = std::min(std::fabs(a.y + a.outY - at.sumY), std::fabs(b.cableY - at.sumY));
  for (size_t i = 0; i + 1 < u.size(); ++i)
    for (size_t k = 0; k + 1 < v.size(); ++k) {
      const auto side = [](auto p, auto q, auto r) { return (q.first - p.first) * (r.second - p.second) - (q.second - p.second) * (r.first - p.first); };
      const float s0 = side(u[i], u[i + 1], v[k]), s1 = side(u[i], u[i + 1], v[k + 1]), s2 = side(v[k], v[k + 1], u[i]), s3 = side(v[k], v[k + 1], u[i + 1]);
      if (s0 * s1 < 0.0f && s2 * s3 < 0.0f && std::fabs(u[i].second + (u[i + 1].second - u[i].second) * s2 / (s2 - s3) - at.sumY) > 0.4f * off + 13.0f) return true;
    }
  return false;
}

Faults check(const Song& s) {
  Faults f;
  for (uint32_t p = 0; p < s.boxes.size(); ++p) {
    const std::vector<uint32_t> kids = s.children(p);
    const IslandPlace& at = s.out.places[p];
    f.outside += !inside(s.row(p), s.own(p), s.params.pad);
    if (kids.empty()) continue;
    const float gap = s.gap(p), gutter = s.params.gutter;
    bool users = s.boxes[p].row.by == HomeBy::User;
    for (const uint32_t i : kids) users |= s.boxes[i].home.by == HomeBy::User;
    auto free = [&](Box r) {
      if (r.x0 > r.x1) std::swap(r.x0, r.x1);
      if (r.y0 > r.y1) std::swap(r.y0, r.y1);
      return std::none_of(kids.begin(), kids.end(), [&](uint32_t k) { return overlap(r, s.box(k), 0.02f); });
    };
    if (!users)  // a cable of its own way crosses no bus of the others
      for (const uint32_t i : kids)
        if (const CableWay w = s.out.places[i].way; w == CableWay::Curve || w == CableWay::Trunk)
          for (const uint32_t k : kids) f.crossed += s.out.places[k].way == CableWay::Bus && cross(at, s.out.places[i], s.out.places[k]);
    const uint32_t* last = nullptr;
    for (const uint32_t& i : kids) {
      const Box b = s.box(i);
      const IslandPlace& q = s.out.places[i];
      const IslandHome& home = s.boxes[i].home;
      const bool send = s.boxes[i].kind == K::Return;
      f.outside += !inside(b, s.own(p), s.params.pad);
      f.overlaps += overlap(b, s.row(p));
      for (const uint32_t k : kids) f.overlaps += k > i && overlap(b, s.box(k));
      // Its cable: along the way that is told, through no island.
      const float ox = q.x + q.outX, oy = q.y + q.outY;
      if (q.way != CableWay::Loose) f.blocked += !free({b.x1, oy, q.cableX, oy + 0.1f});
      switch (q.way) {
        case CableWay::Curve: f.blocked += !free({q.cableX, oy, at.sumX, at.sumY}); break;
        case CableWay::Trunk: f.blocked += !free({q.cableX, oy, q.cableX + 0.1f, at.sumY}) || !free({q.cableX, at.sumY, at.sumX, at.sumY + 0.1f}); break;
        case CableWay::Bus:
          f.blocked += !free({q.cableX, oy, q.cableX + 0.1f, q.cableY}) || !free({q.cableX, q.cableY, at.busX, q.cableY + 0.1f}) ||
                       !free({at.busX, q.cableY, at.busX + 0.1f, at.sumY}) || !free({at.busX, at.sumY, at.sumX, at.sumY + 0.1f});
          f.outside += q.cableY < at.y0 + s.params.pad - 0.02f || q.cableY > at.y1 - s.params.pad + 0.02f;
          break;
        default: f.loose += !users && gap > 0.0f;  // (no gap: no room for a bus)
      }
      if (home.by != HomeBy::Arranger) continue;
      f.backwards += ox > q.cableX || (!users && q.cableX > at.sumX);
      f.sends += send && s.boxes[p].row.by != HomeBy::User && (b.y0 < at.rowY + s.boxes[p].h + gap - 0.02f || (!users && b.x1 > at.sumX));
      // In track order: down a column, then the next one right of it; band under band.
      if (!send) {
        if (last != nullptr) {
          const Box a = s.box(*last);
          const bool under = b.y0 >= a.y1 + gap - 0.02f;
          if (s.boxes[*last].home.band != home.band || s.boxes[*last].home.x == home.x) f.order += !under;
          else f.order += b.x0 < a.x0 + 1.0f || !(b.x0 > a.x1 || under);
        }
        last = &i;
      }
      // Off its home only as far as something pushes it: it rests against that.
      if (users) continue;
      float left = b.x0;
      for (const uint32_t k : kids)
        if (s.out.places[k].x == q.x && (s.boxes[k].kind == K::Return) == send) left = std::min(left, s.box(k).x0);
      bool restsY = q.y == home.y || (send && std::fabs(b.y0 - (at.rowY + s.boxes[p].h + gap)) < 0.05f), restsX = q.x == home.x;
      for (const uint32_t k : kids) {
        restsY |= std::fabs(b.y0 - s.box(k).y1 - gap) < 0.05f;
        restsX |= std::fabs(left - s.box(k).x1 - gutter) < 0.05f;
      }
      f.floating += !restsX || !restsY || q.x < home.x || q.y < home.y;
    }
  }
  return f;
}

void expectSound(const Song& s) {
  const Faults f = check(s);
  CAPTURE(f.overlaps);
  CAPTURE(f.outside);
  CAPTURE(f.blocked);
  CAPTURE(f.crossed);
  CAPTURE(f.backwards);
  CAPTURE(f.order);
  CAPTURE(f.sends);
  CAPTURE(f.floating);
  CAPTURE(f.loose);
  CHECK(f.all() == 0);
}

// The song of picture I1.
struct I1 : Song {
  uint32_t master, drums, kick, snare, hats, bass, synths, keys, pad, a, b;
  I1() {
    master = add(K::Master, kNoIsland, 800);
    drums = add(K::Group, master, 600), kick = add(K::Track, drums), snare = add(K::Track, drums), hats = add(K::Track, drums, 800);
    bass = add(K::Track, master, 1400, 240);
    synths = add(K::Group, master, 600), keys = add(K::Track, synths, 1700, 240), pad = add(K::Track, synths, 1500, 240);
    a = add(K::Return, master, 560), b = add(K::Return, master, 560);
  }
};

struct Random {
  std::mt19937 r;
  explicit Random(uint32_t seed) : r(seed) {}
  int upTo(int n) { return static_cast<int>(r() % static_cast<uint32_t>(n + 1)); }
  float in(float a, float b) { return a + (b - a) * static_cast<float>(r() % 10007) / 10006.0f; }

  void grow(Song& s, uint32_t parent, int depth, int& left) {
    const int n = 1 + upTo(depth == 0 ? 20 : 7);
    for (int k = 0; k < n && left > 0; ++k) {
      --left;
      const bool group = depth < 7 && upTo(4) == 0;
      const uint32_t i = s.add(group ? K::Group : K::Track, parent, in(200, 1200) * (upTo(5) == 0 ? 3.0f : 1.0f) * (upTo(40) == 0 ? 15.0f : 1.0f), in(100, 300) * (upTo(6) == 0 ? 3.0f : 1.0f));
      s.boxes[i].inY = in(0, s.boxes[i].h), s.boxes[i].outY = in(0, s.boxes[i].h);
      if (group) grow(s, i, depth + 1, left);
    }
  }
  Song song() {
    Song s;
    s.params.aspect = in(0.6f, 2.5f);
    if (upTo(5) == 0) s.params.gap = s.params.topGap = 0.0f;
    const uint32_t master = s.add(K::Master, kNoIsland, in(300, 2000), in(100, 600));
    int left = 5 + upTo(120);
    grow(s, master, 0, left);
    for (int k = upTo(5); k > 0; --k) s.add(K::Return, master, in(300, 1200), in(100, 300));
    return s;
  }
};

}  // namespace

TEST_CASE("islands: the song of the picture: groups in track order over each other, the sum level with an output, the sends under its row") {
  I1 s;
  s.arrangeAndKeep();
  expectSound(s);
  const auto& p = s.out.places;
  CHECK(p[s.drums].x == p[s.bass].x);
  CHECK(p[s.bass].x == p[s.synths].x);
  CHECK(s.box(s.drums).y1 + s.params.topGap <= s.box(s.bass).y0);
  CHECK(s.box(s.bass).y1 + s.params.topGap <= s.box(s.synths).y0);
  CHECK(p[s.drums].sumY == p[s.snare].y + p[s.snare].outY);  // straight on
  CHECK(p[s.master].sumY == p[s.bass].y + p[s.bass].outY);
  CHECK(s.box(s.synths).x1 < s.box(s.a).x0);
  CHECK(s.box(s.a).x1 < p[s.master].sumX);
  CHECK(s.box(s.b).y1 <= s.box(s.synths).y1 + 1.0f);  // they end level with the tracks
  CHECK(std::fabs(p[s.master].x0) < 1.0f);
  CHECK(std::fabs(p[s.master].y0) < 1.0f);
}

TEST_CASE("islands: a home for every child and every row, once; kept, they give the same picture and no new ones") {
  I1 s;
  s.arrangeAndKeep();
  CHECK(s.out.homes.size() == 10 + 3);
  const auto was = s.out.places;
  s.arrange();
  CHECK(s.out.homes.empty());
  CHECK(same(was, s.out.places));
}

TEST_CASE("islands: nothing, a master alone, one track, no master, numbers that are none") {
  Song s;
  CHECK(s.arrangeAndKeep().empty());
  CHECK(s.out.homes.empty());
  const uint32_t master = s.add(K::Master, kNoIsland, 500);
  s.arrangeAndKeep();
  CHECK(s.out.homes.empty());
  CHECK(s.out.places[master].x1 == 500 + 2 * s.params.pad);
  const uint32_t t = s.add(K::Track, master);
  s.arrangeAndKeep();
  expectSound(s);
  CHECK(s.out.places[t].y + s.out.places[t].outY == s.out.places[master].sumY);

  Song none;
  none.add(K::Track, kNoIsland), none.add(K::Track, kNoIsland);
  none.arrangeAndKeep();
  CHECK_FALSE(overlap(none.box(0), none.box(1)));

  const float nan = std::numeric_limits<float>::quiet_NaN();
  Song odd;
  odd.params.aspect = nan, odd.params.pad = -5.0f;
  const uint32_t m = odd.add(K::Master, kNoIsland, nan, -3.0f);
  odd.add(K::Track, 77, nan, nan);  // (a parent that is not there: the master)
  odd.add(K::Group, 2);             // (its own parent: likewise)
  odd.add(K::Track, m, std::numeric_limits<float>::infinity(), 100.0f);
  odd.boxes[1].home = {nan, 0.0f, odd.boxes[m].id, HomeBy::User};
  odd.boxes[2].home = {1.0e30f, -1.0e30f, odd.boxes[m].id, HomeBy::User};
  for (const IslandPlace& p : odd.arrangeAndKeep()) {
    CHECK(std::isfinite(p.x + p.y + p.x1 + p.y1 + p.cableX + p.cableY));
  }
}

TEST_CASE("islands: the master last in the list is the same song") {
  I1 s;
  const auto want = s.arrange();
  Song t;
  t.boxes.assign(s.boxes.begin() + 1, s.boxes.end());
  t.boxes.push_back(s.boxes[0]);
  for (IslandBox& b : t.boxes)
    if (b.parent != kNoIsland) b.parent = b.parent == 0 ? 10 : b.parent - 1;
  t.arrange();
  for (uint32_t i = 0; i < 10; ++i) CHECK(same(want[i + 1], t.out.places[i]));
  CHECK(same(want[0], t.out.places[10]));
}

TEST_CASE("islands: one column while it fits the window, else several of about the same height, read down and then right") {
  auto columnsOf = [](int tracks, float aspect) {
    Song s;
    s.params.aspect = aspect;
    const uint32_t m = s.add(K::Master, kNoIsland, 800);
    for (int i = 0; i < tracks; ++i) s.add(K::Track, m);
    s.arrangeAndKeep();
    expectSound(s);
    std::vector<float> xs;
    for (uint32_t i = 1; i < s.boxes.size(); ++i)
      if (xs.empty() || s.out.places[i].x != xs.back()) xs.push_back(s.out.places[i].x);
    CHECK(std::is_sorted(xs.begin(), xs.end()));
    if (tracks >= 20) {
      const float shape = (s.own(m).x1 - s.own(m).x0) / (s.own(m).y1 - s.own(m).y0);
      CHECK(shape > aspect * 0.55f);
      CHECK(shape < aspect * 1.8f);
    }
    return xs.size();
  };
  CHECK(columnsOf(3, 1.6f) == 1);
  CHECK(columnsOf(46, 1.6f) >= 3);
  CHECK(columnsOf(46, 1.6f) <= 6);
  CHECK(columnsOf(46, 0.3f) < columnsOf(46, 1.6f));
  CHECK(columnsOf(134, 1.6f) > columnsOf(46, 1.6f));
}

TEST_CASE("islands: a track far wider than the others lies across the columns; the others use the width it takes anyway") {
  Song s, without;
  const uint32_t m = s.add(K::Master, kNoIsland, 800);
  without.add(K::Master, kNoIsland, 800);
  for (int i = 0; i < 45; ++i) s.add(K::Track, m, i == 20 ? 20000.0f : 1000.0f), without.add(K::Track, 0);
  s.arrangeAndKeep(), without.arrangeAndKeep();
  expectSound(s);
  CHECK(s.boxes[20].home.band < s.boxes[21].home.band);
  CHECK(s.boxes[21].home.band < s.boxes[22].home.band);
  // (IS.4: they were held to 1.3 times their own width without it; the user wants the window filled: more columns cost no width
  // under a wide one, and the song gets lower.)
  float right = 0, high = 0;
  for (uint32_t i = 1; i < s.boxes.size(); ++i) {
    if (i != 21) right = std::max(right, s.box(i).x1);
    high += s.box(i).y1 - s.box(i).y0;
  }
  CHECK(right <= s.box(21).x1);
  CHECK(s.own(m).y1 - s.own(m).y0 < 0.4f * high);
  // It shrinks to an ordinary one, the user drags it away, it is deleted: nothing else moves.
  const auto was = s.out.places;
  auto othersStay = [&](bool gone) {
    for (uint32_t i = 1; i < was.size(); ++i)
      if (i != 21) CHECK((s.out.places[gone && i > 21 ? i - 1 : i].x == was[i].x && s.out.places[gone && i > 21 ? i - 1 : i].y == was[i].y));
  };
  Song::size(s.boxes[21], 1000, 144);
  s.arrange();
  othersStay(false);
  s.drag(21, 0, -5000);
  s.arrange();
  othersStay(false);
  s.erase(21);
  s.arrange();
  othersStay(true);
  // Tracks added after it, at the end, make columns of their own under it.
  Song end;
  end.add(K::Master, kNoIsland, 800);
  for (int i = 0; i < 24; ++i) end.add(K::Track, 0, i == 5 ? 20000.0f : 1000.0f), end.arrangeAndKeep();
  expectSound(end);
  CHECK(end.out.places[24].x > end.out.places[6].x);
  CHECK(end.box(24).x1 < end.box(6).x1);
}

TEST_CASE("islands: of several wide ones only those lie across the columns that show the song larger that way") {
  // A big song's islands on the master (w, h in hundreds of units): three groups are wider than most, one much more so. With a
  // band for each of those three the right half beside the first two stayed empty.
  constexpr std::array<std::array<float, 2>, 46> kIslands{{
      {100, 76}, {32, 6}, {51, 10}, {242, 111}, {195, 79}, {26, 6}, {25, 17}, {29, 4}, {9, 4}, {56, 14}, {164, 84}, {180, 53}, {129, 48}, {22, 4},
      {80, 30}, {21, 5}, {15, 5}, {15, 5}, {195, 100}, {7, 4}, {27, 5}, {37, 5}, {57, 18}, {7, 4}, {63, 25}, {7, 4}, {7, 4}, {12, 4}, {15, 5}, {259,
      44}, {7, 4}, {10, 4}, {10, 4}, {10, 4}, {10, 4}, {10, 4}, {7, 4}, {13, 4}, {12, 4}, {10, 4}, {96, 17}, {19, 4}, {13, 4}, {10, 4}, {10, 4}, {10,
      4}}};
  Song s;
  s.params.topGap = 180.0f, s.params.gutter = 300.0f;
  const uint32_t master = s.add(K::Master, kNoIsland, 1900.0f, 700.0f);
  for (const auto& [w, h] : kIslands) s.add(K::Track, master, 100.0f * w - 2.0f * s.params.pad, 100.0f * h - 2.0f * s.params.pad);
  s.arrangeAndKeep();
  expectSound(s);
  const Box all = s.own(master);
  const float seen = std::max((all.x1 - all.x0) / s.params.aspect, all.y1 - all.y0);
  CHECK(seen < 42000.0f);  // (45500 with a band for each of them)
}

TEST_CASE("islands: eight groups in each other") {
  Song s;
  uint32_t at = s.add(K::Master, kNoIsland, 600);
  for (int i = 0; i < 8; ++i) at = s.add(K::Group, at, 600), s.add(K::Track, s.boxes[at].parent);
  s.add(K::Track, at);
  s.arrangeAndKeep();
  expectSound(s);
}

TEST_CASE("islands: a track added in a column goes under the one before it, those under it make room, its removal takes that back") {
  Song s;
  const uint32_t m = s.add(K::Master, kNoIsland, 800);
  for (int i = 0; i < 30; ++i) s.add(K::Track, m);
  const auto was = s.arrangeAndKeep();
  REQUIRE(was[30].x > was[1].x);
  s.insert(4, m, 900, 144);
  s.arrangeAndKeep();
  expectSound(s);
  CHECK(s.out.homes.size() == 1);
  CHECK(s.out.places[4].x == was[3].x);
  int moved = 0;
  for (uint32_t i = 1; i <= 30; ++i) {
    const IslandPlace &now = s.out.places[i < 4 ? i : i + 1], &then = was[i];
    CHECK(now.x == then.x);
    if (i < 4 || then.x != was[3].x) CHECK(now.y == then.y);
    else CHECK(now.y == doctest::Approx(then.y + 144 + 2 * s.params.pad + s.params.topGap).epsilon(0.001));
    moved += now.y != then.y;
  }
  CHECK(moved > 0);
  CHECK(moved < 15);
  s.erase(4);
  CHECK(same(was, s.arrange()));
  // A hole is filled before anything is moved.
  s.erase(4);
  const auto hole = s.arrange();
  s.insert(4, m, 700, 144);
  s.arrangeAndKeep();
  for (uint32_t i = 1; i <= 30; ++i)
    if (i != 4) CHECK(s.out.places[i].y == was[i].y);
}

TEST_CASE("islands: opened and closed: what is under it goes down, the columns right of it go right, and all of it comes back; no home changes") {
  Song s;
  const uint32_t m = s.add(K::Master, kNoIsland, 800);
  for (int i = 0; i < 30; ++i) s.add(K::Track, m);
  s.add(K::Return, m);
  const auto was = s.arrangeAndKeep();
  Song::size(s.boxes[2], 3000, 700);
  const auto open = s.arrange();
  expectSound(s);
  CHECK(s.out.homes.empty());
  CHECK((open[1].x == was[1].x && open[1].y == was[1].y));
  // (IS.7b: its origin is on its row, which goes down as it reaches further over it: its box begins where it began)
  CHECK((open[2].x + open[2].x0 == was[2].x + was[2].x0 && open[2].y + open[2].y0 == was[2].y + was[2].y0));
  CHECK(open[3].y > was[3].y);
  CHECK(open[30].x > was[30].x);
  CHECK(open[30].y == was[30].y);
  Song::size(s.boxes[2], 1000, 144);
  CHECK(same(was, s.arrange()));
  Song::size(s.boxes[2], 3000, 700);
  CHECK(same(open, s.arrange()));
}

TEST_CASE("islands: a track added while the one above is open: closed again, no hole is left between the others") {
  Song s;
  s.params.aspect = 0.5f;  // (a high window: they stay in one column)
  const uint32_t m = s.add(K::Master, kNoIsland, 800);
  for (int i = 0; i < 4; ++i) s.add(K::Track, m);
  s.arrangeAndKeep();
  Song::size(s.boxes[1], 1000, 900);
  s.arrange();
  s.insert(5, m, 1000, 144);
  s.arrangeAndKeep();
  expectSound(s);
  Song::size(s.boxes[1], 1000, 144);
  s.arrange();
  CHECK(s.box(5).y0 == doctest::Approx(s.box(4).y1 + s.params.topGap).epsilon(0.001));
}

TEST_CASE("islands: a row whose chain grows stays with its sum where it was") {
  I1 s;
  const auto was = s.arrangeAndKeep();
  s.boxes[s.master].h = 900, s.boxes[s.master].inY = 200, s.boxes[s.master].w = 2000;
  s.arrange();
  CHECK(s.out.places[s.master].sumY == was[s.master].sumY);
  CHECK(s.out.places[s.master].sumX >= was[s.master].sumX);
  expectSound(s);
}

TEST_CASE("islands: a place of the user's wins: the others go round it, the island around it stretches, and back") {
  I1 s;
  const auto was = s.arrangeAndKeep();
  const IslandHome home = s.boxes[s.bass].home;
  // Out to the left and up: the master's box grows, nothing else moves.
  s.drag(s.bass, -3000, -500);
  s.arrange();
  expectSound(s);
  CHECK((s.out.places[s.bass].x == -3000 && s.out.places[s.bass].y == -500));
  for (const uint32_t i : {s.drums, s.synths, s.a, s.b}) CHECK((s.out.places[i].x == was[i].x && s.out.places[i].y == was[i].y));
  CHECK(s.out.places[s.master].x0 < was[s.master].x0);
  // Onto the synths: they give way, the bass does not.
  s.drag(s.bass, was[s.synths].x + 100, was[s.synths].y + 50);
  s.arrange();
  expectSound(s);
  CHECK((s.out.places[s.bass].x == was[s.synths].x + 100 && s.out.places[s.bass].y == was[s.synths].y + 50));
  CHECK(s.out.places[s.synths].y > was[s.synths].y);
  // Onto the master's row: the row goes right.
  s.drag(s.bass, was[s.master].rowX + 50, was[s.master].rowY);
  s.arrange();
  expectSound(s);
  CHECK(s.out.places[s.master].rowX >= s.box(s.bass).x1);
  // Undone.
  s.boxes[s.bass].home = home;
  CHECK(same(was, s.arrange()));
  // The row itself.
  s.boxes[s.master].row = {was[s.master].sumX + 700, was[s.master].sumY - 900, s.boxes[s.master].id, HomeBy::User};
  s.arrange();
  expectSound(s);
  CHECK(s.out.places[s.master].sumX == was[s.master].sumX + 700);
  CHECK(s.out.places[s.master].sumY == was[s.master].sumY - 900);
}

TEST_CASE("islands (IS.7b): what the user has put left of a track's row has room there; left of a group's own row it goes to the nearest free height") {
  Song s;
  const uint32_t master = s.add(K::Master, kNoIsland, 200.0f), g = s.add(K::Group, master, 300.0f);
  const uint32_t a = s.add(K::Track, g), b = s.add(K::Track, g), c = s.add(K::Track, master);
  s.arrangeAndKeep();
  const Box own = s.own(b);
  const float x = s.out.places[b].x;
  s.boxes[b].over = 260.0f, s.boxes[b].w += 260.0f;
  s.arrange();
  expectSound(s);
  CHECK(s.out.places[b].x == x);  // its row stands; its island reaches further out
  CHECK(s.own(b).x0 == own.x0 - 260.0f);
  CHECK(s.own(b).x1 == own.x1);
  s.boxes[b].over = 0.0f, s.boxes[b].w -= 260.0f;
  s.arrange();
  // Over the tracks of the group, as it is dropped; in the water left of all of them; two on each other.
  const std::vector<IslandPlace> was = s.out.places;
  const Box row = s.row(g);
  const auto rect = [&](float x, float y) {  // 60 × 40, its corner there in the group
    const float ix = row.x0, iy = row.y0 + s.boxes[g].inY;
    return IslandLoose{g, x - ix, y - iy, x + 60.0f - ix, y + 40.0f - iy};
  };
  const Box on = s.box(a), all = s.own(g);
  const std::array<IslandLoose, 4> put{rect(on.x0 + 100.0f, on.y0 + 60.0f), rect(on.x0 + 130.0f, on.y0 + 70.0f), rect(all.x0 - 300.0f, on.y0 + 20.0f), rect(on.x0 + 100.0f, s.box(b).y1 - 10.0f)};
  arrangeIslands(s.boxes, s.params, s.out, put);
  REQUIRE(s.out.loose.size() == put.size());
  std::vector<Box> at;
  for (size_t i = 0; i < put.size(); ++i) {
    const float ix = s.row(g).x0, iy = s.row(g).y0 + s.boxes[g].inY + s.out.loose[i];
    at.push_back({ix + put[i].x0, iy + put[i].y0, ix + put[i].x1, iy + put[i].y1});
    CHECK(inside(at.back(), s.own(g), 0.0f));
    for (const uint32_t t : {a, b}) CHECK_FALSE(overlap(at.back(), s.box(t)));
    for (size_t k = 0; k < i; ++k) CHECK_FALSE(overlap(at.back(), at[k]));
  }
  CHECK(s.out.loose[2] == 0.0f);  // (nothing in its way)
  CHECK(s.out.loose[0] < 0.0f);   // (nearer to the upper edge of the track)
  CHECK(s.out.loose[3] > 0.0f);
  expectSound(s);
  CHECK(s.out.places[a].y == was[a].y);  // the tracks stand
  CHECK(s.out.places[c].x == was[c].x);
}

TEST_CASE("islands: a track moved in the list follows it alone; one moved into a group gets a home there") {
  Song s;
  const uint32_t m = s.add(K::Master, kNoIsland, 800);
  for (int i = 0; i < 30; ++i) s.add(K::Track, m);
  const uint32_t g = s.add(K::Group, m, 600);
  s.add(K::Track, g);
  const auto was = s.arrangeAndKeep();
  const uint32_t id = s.boxes[3].id;
  std::rotate(s.boxes.begin() + 3, s.boxes.begin() + 4, s.boxes.begin() + 9);  // the third to the eighth place
  s.arrangeAndKeep();
  expectSound(s);
  REQUIRE(s.boxes[8].id == id);
  CHECK(s.out.homes.size() == 1);
  CHECK(s.out.homes[0].box == 8);
  CHECK((s.out.places[3].y == was[4].y && s.out.places[7].y == was[8].y));  // (the hole stays)
  // Into the group.
  const IslandBox t = s.boxes[8];
  s.boxes.erase(s.boxes.begin() + 8);
  s.boxes[31].parent = 30;
  s.boxes.push_back(t);
  s.boxes.back().parent = 30;
  s.arrangeAndKeep();
  expectSound(s);
  REQUIRE(s.out.homes.size() == 1);
  CHECK(s.out.homes[0].home.parent == s.boxes[30].id);
}

TEST_CASE("islands: a song made track by track gets its columns too, and no track ever moves for the next one") {
  Song s;
  const uint32_t m = s.add(K::Master, kNoIsland, 800);
  std::vector<IslandPlace> was;
  for (int i = 0; i < 60; ++i) {
    s.add(K::Track, m);
    s.arrangeAndKeep();
    for (uint32_t k = 1; k + 1 < s.boxes.size(); ++k) CHECK((s.out.places[k].x == was[k].x && s.out.places[k].y == was[k].y));
    was = s.out.places;
  }
  expectSound(s);
  const float shape = (s.own(m).x1 - s.own(m).x0) / (s.own(m).y1 - s.own(m).y0);
  CHECK(shape > 0.8f);
  CHECK(shape < 3.2f);
}

TEST_CASE("islands: random songs: nothing overlaps, all of it inside, cables free, one insertion moves only what it touches") {
  for (uint32_t seed = 1; seed <= 300; ++seed) {
    CAPTURE(seed);
    Random r(seed);
    Song s = r.song();
    const auto was = s.arrangeAndKeep();
    expectSound(s);
    CHECK(same(was, s.arrange()));
    CHECK(s.out.homes.empty());

    // One more track, anywhere.
    uint32_t parent = static_cast<uint32_t>(r.upTo(static_cast<int>(s.boxes.size()) - 1));
    while (s.boxes[parent].kind == K::Track || s.boxes[parent].kind == K::Return) parent = s.boxes[parent].parent;
    const std::vector<uint32_t> kids = s.children(parent);
    const uint32_t at = kids.empty() ? parent + 1 : kids[static_cast<size_t>(r.upTo(static_cast<int>(kids.size()) - 1))];
    const auto before = s.boxes;
    s.insert(at, parent, r.in(200, 1500), r.in(100, 300));
    s.arrangeAndKeep();
    expectSound(s);  // (each island at its home, or resting against what pushes it)
    std::vector<bool> around(s.boxes.size(), false);
    for (uint32_t p = parent; p != kNoIsland; p = s.boxes[p].parent) around[p] = true;
    for (const NewIslandHome& h : s.out.homes) CHECK((h.box == at || (kids.empty() && h.box == parent && h.row)));
    for (uint32_t i = 0; i < s.boxes.size(); ++i)
      if (i != at && s.boxes[i].parent != kNoIsland && !around[s.boxes[i].parent]) CHECK(same(s.out.places[i], was[i < at ? i : i - 1]));
    s.boxes = before;
    CHECK(same(was, s.arrange()));

    // One opened, another closed; back.
    const auto a = static_cast<size_t>(r.upTo(static_cast<int>(s.boxes.size()) - 1)), b = static_cast<size_t>(r.upTo(static_cast<int>(s.boxes.size()) - 1));
    s.boxes[a].w *= 2.5f, s.boxes[a].h += 500.0f, s.boxes[b].w *= 0.5f;
    s.boxes[a].outX = s.boxes[a].w, s.boxes[b].outX = s.boxes[b].w;
    s.arrange();
    CHECK(s.out.homes.empty());
    expectSound(s);
    s.boxes = before;
    CHECK(same(was, s.arrange()));
  }
}

TEST_CASE("islands: random songs with places of the user's: still nothing overlaps, and those stay unless they overlap each other") {
  for (uint32_t seed = 1; seed <= 200; ++seed) {
    CAPTURE(seed);
    Random r(seed + 5000);
    Song s = r.song();
    const auto was = s.arrangeAndKeep();
    const auto before = s.boxes;
    for (int k = 1 + r.upTo(4); k > 0; --k) {
      const auto i = static_cast<uint32_t>(1 + r.upTo(static_cast<int>(s.boxes.size()) - 2));
      s.drag(i, was[i].x + r.in(-3000, 3000), was[i].y + r.in(-2000, 2000));
    }
    s.arrange();
    CHECK(s.out.homes.empty());
    expectSound(s);
    for (uint32_t i = 1; i < s.boxes.size(); ++i) {
      if (s.boxes[i].home.by != HomeBy::User) continue;
      bool alone = true;
      for (const uint32_t k : s.children(s.boxes[i].parent)) alone &= k == i || s.boxes[k].home.by != HomeBy::User;
      if (alone) CHECK((s.out.places[i].x == s.boxes[i].home.x && s.out.places[i].y == s.boxes[i].home.y));
    }
    s.boxes = before;
    CHECK(same(was, s.arrange()));
  }
}

TEST_CASE("islands: random edits one after the other, each home kept: always sound, and only what is new or moved in the list gets a home") {
  for (uint32_t seed = 1; seed <= 100; ++seed) {
    CAPTURE(seed);
    Random r(seed + 9000);
    Song s = r.song();
    s.arrangeAndKeep();
    for (int step = 0; step < 15; ++step) {
      CAPTURE(step);
      const auto i = static_cast<uint32_t>(1 + r.upTo(static_cast<int>(s.boxes.size()) - 2));
      const uint32_t parent = s.boxes[i].parent;
      const bool leaf = s.boxes[i].kind == K::Track;
      uint32_t made = 0;  // the id that may get a new home
      switch (r.upTo(3)) {
        case 0:
          s.insert(i, parent, r.in(200, 2500), r.in(100, 600));
          made = s.boxes[i].id;
          break;
        case 1:
          if (leaf && s.boxes.size() > 4) s.erase(i);
          break;
        case 2:
          Song::size(s.boxes[i], r.in(200, 3500), r.in(100, 900));
          break;
        default: {  // to another place among its siblings
          const std::vector<uint32_t> kids = s.children(parent);
          const uint32_t to = kids[static_cast<size_t>(r.upTo(static_cast<int>(kids.size()) - 1))];
          if (!leaf || to == i) break;
          made = s.boxes[i].id;
          IslandBox b = s.boxes[i];
          s.erase(i);
          const uint32_t at = to > i ? to - 1 : to, up = b.parent > i && b.parent != kNoIsland ? b.parent - 1 : b.parent;
          s.insert(at, up, b.w, b.h);
          b.parent = s.boxes[at].parent;
          s.boxes[at] = b;
        }
      }
      s.arrangeAndKeep();
      expectSound(s);
      // (moved by one place, either of the two may be the one that is taken to have moved; a group's first child brings its row's home)
      int homes = 0;
      for (const NewIslandHome& h : s.out.homes) homes += !h.row;
      CHECK(homes <= (made != 0 ? 1 : 0));
    }
  }
}
