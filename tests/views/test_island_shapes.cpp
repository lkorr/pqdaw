// IS.16: where the islands of the circuit view lie (project_patch/island_shapes.h): each island's own row on its side and inside it, the
// others in order round it, the cables in the gutters between them; homes, that what is there stays when something is added, a row
// moved, a place taken by the user; shuffles; that nothing is arranged twice. Over songs like the user's and random ones.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <random>
#include <string>
#include <vector>

#include "../../src/views/src/project_patch/island_shapes.h"

using namespace pq::views::project_patch;
using pq::doc::RowSide;
using P = pq::graph::Point2;

namespace {

using K = IslandKind;

struct R {
  float x0, y0, x1, y1;
};
bool hit(const R& a, const R& b, float by = 0.5f) { return a.x0 + by < b.x1 && b.x0 + by < a.x1 && a.y0 + by < b.y1 && b.y0 + by < a.y1; }
R add(const R& a, const R& b) { return {std::min(a.x0, b.x0), std::min(a.y0, b.y0), std::max(a.x1, b.x1), std::max(a.y1, b.y1)}; }

struct Song {
  std::vector<ShapeBox> boxes;
  std::vector<ShapeSend> sends;
  ShapeParams params;
  ShapeArrangement out;
  uint32_t ids = 1;

  Song() { params.aspect = 1.6f, params.pad = 52.0f, params.gap = 28.0f, params.topGap = 90.0f, params.gutter = 150.0f; }
  // `in`: the index of the group it is in.
  uint32_t add(K kind, float w, float h, uint32_t in = kNoIsland) {
    ShapeBox b;
    b.box.id = ids++, b.box.kind = kind, b.box.parent = in;
    b.box.w = w, b.box.h = h, b.box.inY = b.box.outY = 0.45f * h, b.box.outX = w - 30.0f;
    if (kind == K::Group || kind == K::Master) b.nameW = 160.0f, b.nameH = 40.0f, b.nameGap = 34.0f, b.rim = 34.0f, b.reach = 60.0f;
    b.order = static_cast<uint32_t>(boxes.size());
    boxes.push_back(b);
    return b.order;
  }
  uint32_t root() const {
    for (uint32_t i = 0; i < boxes.size(); ++i)
      if (boxes[i].box.kind == K::Master) return i;
    return kNoIsland;
  }
  uint32_t around(uint32_t i) const { return i == root() ? kNoIsland : boxes[i].box.parent < i ? boxes[i].box.parent : root(); }
  bool holds(uint32_t i) const { return boxes[i].box.kind == K::Group || boxes[i].box.kind == K::Master; }
  const std::vector<ShapePlace>& arrange() {
    arrangeShapes(boxes, params, out, sends);
    return out.places;
  }
  void keep() {
    for (const NewIslandHome& h : out.homes) (h.row ? boxes[h.box].box.row : boxes[h.box].box.home) = h.home;
  }
  void forget() {  // as a shuffle does: the homes go, what the user has put stays
    for (ShapeBox& b : boxes)
      for (IslandHome* h : {&b.box.home, &b.box.row})
        if (h->by != HomeBy::User) *h = {};
  }
  P origin(uint32_t i) const {
    P o{0.0f, 0.0f};
    for (const uint32_t top = root(); i != kNoIsland && i != top; i = around(i)) o.x += out.places[i].x, o.y += out.places[i].y;
    return o;
  }
  R box(uint32_t i) const {  // from the song's origin, as the next ones
    const ShapePlace& q = out.places[i];
    const P o = origin(i);
    return {o.x + q.x0, o.y + q.y0, o.x + q.x1, o.y + q.y1};
  }
  R row(uint32_t i) const {
    const ShapePlace& q = out.places[i];
    const P o = origin(i);
    return {o.x + q.rowX, o.y + q.rowY, o.x + q.rowX + boxes[i].box.w, o.y + q.rowY + boxes[i].box.h};
  }
  R name(uint32_t i) const {
    const ShapePlace& q = out.places[i];
    const P o = origin(i);
    return {o.x + q.nameX, o.y + q.nameY - 0.4f * boxes[i].nameH, o.x + q.nameX + boxes[i].nameW, o.y + q.nameY + 0.4f * boxes[i].nameH};
  }
  std::vector<uint32_t> in(uint32_t holder) const {
    std::vector<uint32_t> v;
    for (uint32_t i = 0; i < boxes.size(); ++i)
      if (around(i) == holder) v.push_back(i);
    return v;
  }
  R block(uint32_t holder) const {  // round the islands in it
    R r{1e30f, 1e30f, -1e30f, -1e30f};
    for (const uint32_t i : in(holder)) r = ::add(r, box(i));
    return r;
  }
};

// What is wrong with an arrangement, "" if nothing. `cables`: with the ways of the cables too, but for those counted in ShapeArrangement::lost.
std::string wrong(const Song& s, bool cables = true) {
  const ShapeArrangement& a = s.out;
  const auto who = [&](uint32_t i) { return " " + std::to_string(i) + " (id " + std::to_string(s.boxes[i].box.id) + ")"; };
  uint32_t without = 0;
  for (uint32_t u = 0; u < s.boxes.size(); ++u) {
    const std::vector<uint32_t> kids = s.in(u);
    if (kids.empty()) continue;
    const R row = s.row(u), name = s.name(u), all = s.box(u);
    for (size_t x = 0; x < kids.size(); ++x) {
      const R b = s.box(kids[x]);
      if (hit(b, row)) return "on the row:" + who(kids[x]) + who(u);
      if (s.boxes[u].nameH > 0.0f && hit(b, name)) return "on the name:" + who(kids[x]) + who(u);
      for (size_t y = x + 1; y < kids.size(); ++y)
        if (hit(b, s.box(kids[y]))) return "on each other:" + who(kids[x]) + who(kids[y]);
      if (b.x0 < all.x0 - 0.5f || b.y0 < all.y0 - 0.5f || b.x1 > all.x1 + 0.5f || b.y1 > all.y1 + 0.5f) return "outside:" + who(kids[x]) + who(u);
    }
    if (row.x0 < all.x0 || row.y0 < all.y0 || row.x1 > all.x1 || row.y1 > all.y1) return "its row outside:" + who(u);
    if (!cables) continue;
    struct Part {
      P a, b;
      uint32_t of;
    };
    std::vector<Part> parts;
    const P o = s.origin(u);
    for (const uint32_t i : kids) {
      const ShapePlace& q = a.places[i];
      if (q.cableEnd < q.cable + 2) return "no cable:" + who(i);
      const P end = a.points[q.cableEnd - 1];
      const float ring = 0.5f * s.params.sum;  // (it ends on the Σ's ring, on the side it comes from)
      if (std::hypot(end.x - a.places[u].sumX - ring, end.y - a.places[u].sumY) > ring + 1.0f) return "its cable does not end at the sum:" + who(i);
      bool through = false;
      for (uint32_t k = q.cable; k + 1 < q.cableEnd; ++k) {
        const P p{o.x + a.points[k].x, o.y + a.points[k].y}, r{o.x + a.points[k + 1].x, o.y + a.points[k + 1].y};
        const R line{std::min(p.x, r.x), std::min(p.y, r.y), std::max(p.x, r.x), std::max(p.y, r.y)};
        parts.push_back({p, r, i});
        for (const uint32_t j : kids) through = through || (j != i && hit(line, s.box(j), 0.0f));
        const R chain{row.x0 + s.params.sum + 1.0f, row.y0, row.x1, row.y1};
        through = through || hit(line, chain, 0.0f) || (s.boxes[u].nameH > 0.0f && hit(line, name, 0.0f)) || (s.boxes[i].nameH > 0.0f && hit(line, s.name(i), 0.0f));
      }
      without += through ? 1 : 0;
    }
    if (u == s.root() && s.boxes[u].nameH > 0.0f)  // its own, to the Out
      for (uint32_t k = a.places[u].cable; k + 1 < a.places[u].cableEnd; ++k)
        if (const P p = a.points[k], r = a.points[k + 1]; hit({std::min(p.x, r.x), std::min(p.y, r.y), std::max(p.x, r.x), std::max(p.y, r.y)}, name, 0.0f)) return "its cable through its name:" + who(u);
    for (const Part& h : parts)
      for (const Part& v : parts) {
        if (h.of == v.of || std::fabs(h.a.y - h.b.y) > 0.01f || std::fabs(v.a.x - v.b.x) > 0.01f) continue;
        const float x = v.a.x, y = h.a.y, e = 0.5f;
        if (x > std::min(h.a.x, h.b.x) + e && x < std::max(h.a.x, h.b.x) - e && y > std::min(v.a.y, v.b.y) + e && y < std::max(v.a.y, v.b.y) - e) return "two cables cross:" + who(h.of) + who(v.of);
      }
  }
  if (without > a.lost) return std::to_string(without) + " cables through something, " + std::to_string(a.lost) + " without a way";
  return "";
}

bool same(const ShapeArrangement& a, const ShapeArrangement& b) {
  const auto line = [](const std::vector<P>& p, uint32_t p0, uint32_t p1, const std::vector<P>& q, uint32_t q0, uint32_t q1) {
    return std::equal(p.begin() + p0, p.begin() + p1, q.begin() + q0, q.begin() + q1, [](P x, P y) { return x.x == y.x && x.y == y.y; });
  };
  if (a.places.size() != b.places.size() || a.sends.size() != b.sends.size()) return false;
  for (size_t i = 0; i < a.places.size(); ++i) {
    const ShapePlace &x = a.places[i], &y = b.places[i];
    if (x.x != y.x || x.y != y.y || x.x0 != y.x0 || x.y0 != y.y0 || x.x1 != y.x1 || x.y1 != y.y1 || x.sumX != y.sumX || x.sumY != y.sumY || x.nameX != y.nameX || x.nameY != y.nameY) return false;
    if (!line(a.points, x.cable, x.cableEnd, b.points, y.cable, y.cableEnd)) return false;
  }
  for (size_t i = 0; i < a.sends.size(); ++i)
    if (!line(a.sendPoints, a.sends[i].first, a.sends[i].second, b.sendPoints, b.sends[i].first, b.sends[i].second)) return false;
  return true;
}

// Of the islands in `holder`: how many are elsewhere in it than in `was`, and how far the one that went farthest.
struct Moved {
  uint32_t of = 0, moved = 0;
  float most = 0.0f;
};
Moved moved(const Song& s, uint32_t holder, const ShapeArrangement& was) {
  Moved m;
  for (const uint32_t i : s.in(holder)) {
    const float by = std::hypot(s.out.places[i].x - was.places[i].x, s.out.places[i].y - was.places[i].y);
    ++m.of, m.moved += by > 1.0f ? 1 : 0, m.most = std::max(m.most, by);
  }
  return m;
}

// Drums (4), bass, two groups of synths, one of them in the other, vocals, three returns.
Song usual() {
  Song s;
  s.add(K::Master, 1100.0f, 380.0f);
  const uint32_t drums = s.add(K::Group, 900.0f, 300.0f);
  for (const float w : {520.0f, 460.0f, 1400.0f, 480.0f}) s.add(K::Track, w, 215.0f, drums);
  s.add(K::Track, 1900.0f, 420.0f);
  const uint32_t synths = s.add(K::Group, 760.0f, 300.0f);
  s.add(K::Track, 2300.0f, 700.0f, synths);
  const uint32_t pads = s.add(K::Group, 640.0f, 260.0f, synths);
  for (const float w : {900.0f, 1200.0f, 700.0f}) s.add(K::Track, w, 300.0f, pads);
  s.add(K::Track, 1500.0f, 260.0f, synths);
  for (const float w : {2600.0f, 800.0f, 640.0f}) s.add(K::Track, w, 330.0f);
  for (int i = 0; i < 3; ++i) {
    const uint32_t send = s.add(K::Return, 700.0f, 220.0f);
    s.boxes[send].box.inY = 60.0f;
    for (uint32_t t = 2 + static_cast<uint32_t>(i); t < send; t += 4)
      if (s.boxes[t].box.kind == K::Track) s.sends.push_back({t, send, 30.0f + 14.0f * static_cast<float>(i)});
  }
  return s;
}

Song random(std::mt19937& rng) {
  Song s;
  const auto f = [&](float a, float b) { return a + (b - a) * static_cast<float>(rng() % 10000) / 10000.0f; };
  s.params.aspect = rng() % 4 == 0 ? 0.6f : 1.89f;
  s.add(K::Master, f(150.0f, 1500.0f), f(120.0f, 420.0f));
  std::vector<uint32_t> groups;
  for (uint32_t t = 1 + rng() % (rng() % 5 == 0 ? 80 : 24); t-- > 0;) {
    if (rng() % 4 == 0) groups.push_back(s.add(K::Group, f(150.0f, 1500.0f), f(120.0f, 420.0f), !groups.empty() && rng() % 2 == 0 ? groups.back() : kNoIsland));
    s.add(K::Track, f(200.0f, 700.0f) * (rng() % 6 == 0 ? 6.0f : 1.0f), f(90.0f, 260.0f) * (rng() % 8 == 0 ? 4.0f : 1.0f), !groups.empty() && rng() % 3 != 0 ? groups.back() : kNoIsland);
  }
  for (uint32_t r = rng() % 4; r-- > 0;) {
    const uint32_t send = s.add(K::Return, f(300.0f, 900.0f), f(120.0f, 300.0f));
    for (uint32_t i = 1; i < send; ++i)
      if (s.boxes[i].box.kind != K::Return && rng() % 5 == 0) s.sends.push_back({i, send, 30.0f + 14.0f * static_cast<float>(r)});
  }
  return s;
}

constexpr RowSide kSides[] = {RowSide::Right, RowSide::Bottom, RowSide::Middle, RowSide::Top};
constexpr const char* kSideNames[] = {"right", "bottom", "middle", "top"};
void side(Song& s, RowSide to) {
  for (ShapeBox& b : s.boxes) b.side = to;
}

}  // namespace

TEST_CASE("island shapes (IS.16): on the right the row stands inside the outline: nothing juts out, and nothing is right of it") {
  Song s = usual();
  s.arrange();
  CHECK(wrong(s) == "");
  CHECK(s.out.lost == 0);
  for (uint32_t u = 0; u < s.boxes.size(); ++u) {
    const std::vector<uint32_t> kids = s.in(u);
    if (kids.empty()) continue;
    INFO("island ", u);
    const R row = s.row(u), block = s.block(u);
    for (const uint32_t i : kids) CHECK_FALSE((s.box(i).x0 > row.x1 && s.box(i).y0 < row.y1 && s.box(i).y1 > row.y0));
    // No neck: with a few others there, most of it is within their right edge and between the highest and the lowest of them.
    if (kids.size() < 4) continue;
    CHECK(row.x1 - block.x1 < 0.5f * (row.x1 - row.x0));
    CHECK(std::max(block.y0 - row.y0, row.y1 - block.y1) < 0.5f * (row.y1 - row.y0));
  }
  // Its cable to the Out leaves on the right.
  const ShapePlace& m = s.out.places[s.root()];
  REQUIRE(m.cableEnd >= m.cable + 2);
  CHECK(s.out.points[m.cableEnd - 1].x > m.rowX + s.boxes[s.root()].box.w - 1.0f);
}

TEST_CASE("island shapes (IS.16): at the bottom, at the top and in the middle") {
  for (size_t k = 1; k < 4; ++k) {
    INFO(kSideNames[k]);
    Song s = usual();
    side(s, kSides[k]);
    s.arrange();
    CHECK(wrong(s) == "");
    CHECK(s.out.lost == 0);
    const uint32_t root = s.root();
    const R row = s.row(root), block = s.block(root);
    uint32_t over = 0, under = 0;
    for (const uint32_t i : s.in(root)) over += s.box(i).y1 <= row.y0 + 1.0f ? 1 : 0, under += s.box(i).y0 >= row.y1 - 1.0f ? 1 : 0;
    const float y = 0.5f * (row.y0 + row.y1);
    if (kSides[k] == RowSide::Bottom) CHECK((under == 0 && over > 0 && y > block.y1 - 0.25f * (block.y1 - block.y0)));
    if (kSides[k] == RowSide::Top) CHECK((over == 0 && under > 0 && y < block.y0 + 0.25f * (block.y1 - block.y0)));
    if (kSides[k] == RowSide::Middle) CHECK((over > 0 && under > 0));
  }
}

TEST_CASE("island shapes (IS.16): a name longer than its row: the cable that leaves over it goes past the name") {
  for (const RowSide k : {RowSide::Top, RowSide::Right, RowSide::Middle, RowSide::Bottom}) {
    INFO(static_cast<int>(k));
    Song s = usual();
    for (ShapeBox& b : s.boxes)
      if (b.nameH > 0.0f) b.nameW = b.box.w + 500.0f;
    side(s, k);
    s.arrange();
    CHECK(wrong(s) == "");
    CHECK(s.out.lost == 0);
  }
}

TEST_CASE("island shapes (IS.16): the islands lie in their order: each right of those before it, or under them") {
  Song s;
  s.add(K::Master, 900.0f, 300.0f);
  for (const float w : {500.0f, 900.0f, 400.0f, 1600.0f, 700.0f, 640.0f, 500.0f, 1200.0f, 380.0f}) s.add(K::Track, w, 220.0f);
  const auto inOrder = [&] {
    std::vector<uint32_t> v = s.in(s.root());
    std::sort(v.begin(), v.end(), [&](uint32_t a, uint32_t b) { return s.boxes[a].order < s.boxes[b].order; });
    for (size_t i = 0; i < v.size(); ++i)
      for (size_t k = i + 1; k < v.size(); ++k)
        if (const R a = s.box(v[i]), b = s.box(v[k]); a.x1 > b.x0 + 1.0f && a.y1 > b.y0 + 1.0f) return false;
    return true;
  };
  s.arrange();
  CHECK(inOrder());
  const ShapeArrangement was = s.out;
  for (uint32_t i = 1; i < s.boxes.size(); ++i) s.boxes[i].order = static_cast<uint32_t>(s.boxes.size()) - i;  // the other way round
  s.arrange();
  CHECK(inOrder());
  CHECK_FALSE(same(s.out, was));
  CHECK(wrong(s) == "");
}

TEST_CASE("island shapes (IS.16): a shuffle is another arrangement, about as tight, the row on its side; the same number gives the same") {
  for (size_t k = 0; k < 4; ++k) {
    INFO(kSideNames[k]);
    Song s = usual();
    side(s, kSides[k]);
    s.arrange();
    const ShapeArrangement first = s.out;
    const auto area = [&] {
      const R r = s.box(s.root());
      return (r.x1 - r.x0) * (r.y1 - r.y0);
    };
    const float least = area();
    std::vector<ShapeArrangement> seen{first};
    for (uint32_t n = 1; n <= 4; ++n) {
      s.params.shuffle = n;
      s.arrange();
      CHECK(wrong(s) == "");
      CHECK(area() < 1.6f * least);
      if (std::none_of(seen.begin(), seen.end(), [&](const ShapeArrangement& a) { return same(a, s.out); })) seen.push_back(s.out);
    }
    CHECK(seen.size() >= 4);
    s.params.shuffle = 0;
    s.arrange();
    CHECK(same(s.out, first));
  }
}

TEST_CASE("island shapes (IS.16): a home for every island and every row, once; kept, they give the same picture and no new ones") {
  for (size_t k = 0; k < 4; ++k) {
    INFO(kSideNames[k]);
    Song s = usual();
    side(s, kSides[k]);
    s.arrange();
    const ShapeArrangement was = s.out;
    uint32_t homes = 0, rows = 0;
    for (const NewIslandHome& h : was.homes) ++(h.row ? rows : homes);
    CHECK(homes == s.boxes.size() - 1);
    CHECK(rows == 4);  // the master, three groups
    s.keep();
    s.arrange();
    CHECK(same(s.out, was));
    CHECK(s.out.homes.empty());
  }
}

TEST_CASE("island shapes (IS.16): a track more goes beside the one before it; most of the others stand still") {
  Song s = usual();
  s.arrange();
  s.keep();
  s.arrange();
  const ShapeArrangement was = s.out;
  const uint32_t at = s.add(K::Track, 600.0f, 220.0f);  // the last in the span, in the order after the bass
  for (ShapeBox& b : s.boxes) b.order += b.order > 6 && &b != &s.boxes[at] ? 1 : 0;
  s.boxes[at].order = 7;
  s.arrange();
  CHECK(wrong(s) == "");
  uint32_t homes = 0;
  for (const NewIslandHome& h : s.out.homes) homes += h.box == at || h.row ? 0 : 1;
  CHECK(homes == 0);
  uint32_t others = 0, went = 0;
  for (uint32_t i = 1; i < at; ++i) ++others, went += std::hypot(s.out.places[i].x - was.places[i].x, s.out.places[i].y - was.places[i].y) > 1.0f ? 1 : 0;
  CHECK(went * 2 < others);
}

TEST_CASE("island shapes (IS.16): the row moved to another side while all has its place: it goes there, what lies there makes room, the rest stands") {
  Song s = usual();
  s.arrange();
  s.keep();
  s.arrange();
  const ShapeArrangement was = s.out;
  const uint32_t root = s.root();
  for (size_t k = 1; k < 4; ++k) {
    INFO(kSideNames[k]);
    Song m = s;
    m.boxes[root].side = kSides[k];
    m.arrange();
    CHECK(wrong(m) == "");
    const Moved out = moved(m, root, was);
    CHECK(out.moved * 2 <= out.of);
    const R row = m.row(root), block = m.block(root);
    if (kSides[k] == RowSide::Bottom) CHECK(0.5f * (row.y0 + row.y1) > 0.5f * (block.y0 + block.y1));
    if (kSides[k] == RowSide::Top) CHECK(0.5f * (row.y0 + row.y1) < 0.5f * (block.y0 + block.y1));
    m.keep();
    const ShapeArrangement there = m.out;
    m.arrange();
    CHECK(same(m.out, there));
    m.boxes[root].side = RowSide::Right;  // and back: the others are where they were
    m.arrange();
    CHECK(moved(m, root, was).moved == 0);
  }
}

TEST_CASE("island shapes (IS.16): a row the user has put somewhere stands there; what it lies on makes room, by as little as it takes") {
  Song s = usual();
  s.arrange();
  s.keep();
  s.arrange();
  const ShapeArrangement was = s.out;
  const uint32_t root = s.root();
  const R block = s.block(root);
  for (const auto& [fx, fy] : {std::pair{0.2f, 0.95f}, std::pair{0.5f, 0.5f}, std::pair{0.7f, 0.02f}, std::pair{0.0f, 0.5f}}) {
    INFO(fx, " ", fy);
    Song m = s;
    IslandHome& at = m.boxes[root].box.row;
    at = {std::round(block.x0 + fx * (block.x1 - block.x0)), std::round(block.y0 + fy * (block.y1 - block.y0)), m.boxes[root].box.id, HomeBy::User, pq::doc::rowBand(m.boxes[root].side)};
    m.arrange();
    CHECK(wrong(m, false) == "");
    CHECK(m.out.places[root].sumX == at.x);
    CHECK(m.out.places[root].sumY == at.y);
    CHECK(moved(m, root, was).moved < moved(m, root, was).of);
    for (const uint32_t i : m.in(root))  // (no group changes inside for it)
      if (m.holds(i)) CHECK(moved(m, i, was).moved == 0);
  }
}

TEST_CASE("island shapes (IS.16): what the user has put somewhere is there after every shuffle, and nothing lies on it") {
  Song s = usual();
  s.arrange();
  const R block = s.block(s.root());
  const uint32_t root = s.root(), bass = 6;
  REQUIRE(s.around(bass) == root);
  s.boxes[bass].box.home = {std::round(block.x0 + 0.6f * (block.x1 - block.x0)), std::round(block.y0 + 0.4f * (block.y1 - block.y0)), s.boxes[root].box.id, HomeBy::User, 0};
  const IslandHome at = s.boxes[bass].box.home;
  for (uint32_t n = 0; n < 5; ++n) {
    s.params.shuffle = n;
    s.forget();
    s.arrange();
    INFO("shuffle ", n);
    CHECK(s.out.places[bass].x == at.x);
    CHECK(s.out.places[bass].y == at.y);
    CHECK(wrong(s, false) == "");
  }
}

TEST_CASE("island shapes (IS.16): a cable goes a short way to a line of the others rather than round all of them, whichever is nearer to the sum") {
  // The row over a wide track, three small ones under it: they are nearer to the sum than the wide one's output on the right, but not the
  // way there. Left round it, by itself, is less than right round it by itself; joining the wide one's cable is less than either.
  Song s;
  const uint32_t root = s.add(K::Master, 1100.0f, 200.0f), wide = s.add(K::Track, 3000.0f, 1000.0f);
  for (int i = 0; i < 3; ++i) s.add(K::Track, 500.0f, 200.0f);
  const auto put = [&](uint32_t i, float x, float y) { s.boxes[i].box.home = {x, y, s.boxes[root].box.id, HomeBy::User, 0}; };
  put(wide, 0.0f, 0.0f);
  for (uint32_t i = 2; i < 5; ++i) put(i, 900.0f + 750.0f * static_cast<float>(i - 2), 900.0f);
  s.boxes[root].side = RowSide::Top;
  s.boxes[root].box.row = {1200.0f, -800.0f, s.boxes[root].box.id, HomeBy::User, pq::doc::rowBand(RowSide::Top)};
  s.arrange();
  CHECK(wrong(s) == "");
  CHECK(s.out.lost == 0);
  const float left = s.out.places[wide].x + s.out.places[wide].x0, right = s.out.places[wide].x + s.out.places[wide].x1;
  for (uint32_t i = 2; i < 5; ++i) {
    INFO("track ", i);
    bool past = false;
    for (uint32_t k = s.out.places[i].cable; k < s.out.places[i].cableEnd; ++k) {
      CHECK(s.out.points[k].x > left);
      past = past || s.out.points[k].x > right;
    }
    CHECK(past);  // by the wide one's way
  }
}

TEST_CASE("island shapes (IS.16): nothing, a master alone, one track, no master, numbers that are none") {
  Song s;
  s.arrange();
  CHECK(s.out.places.empty());
  s.add(K::Master, 600.0f, 200.0f);
  s.arrange();
  REQUIRE(s.out.places.size() == 1);
  CHECK(s.out.places[0].x1 > s.out.places[0].x0);
  for (const RowSide to : kSides) {
    Song one = s;
    one.add(K::Track, 700.0f, 200.0f);
    side(one, to);
    one.arrange();
    CHECK(wrong(one) == "");
    CHECK(one.out.lost == 0);
  }
  Song none;
  none.add(K::Track, 700.0f, 200.0f);
  none.arrange();
  CHECK(none.out.places.size() == 1);
  Song odd = usual();
  constexpr float kNan = std::numeric_limits<float>::quiet_NaN();
  odd.boxes[3].box.w = kNan, odd.boxes[5].box.h = -5.0f, odd.boxes[7].box.home = {kNan, 1e30f, 1, HomeBy::User, 0};
  odd.arrange();
  for (const ShapePlace& q : odd.out.places) CHECK((std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.x0) && std::isfinite(q.y1)));
}

TEST_CASE("island shapes (IS.16): the arranger arranges only what is another") {
  Song s = usual();
  IslandArranger a;
  const ShapeArrangement first = a.shapes(s.boxes, s.params, s.sends, {});
  CHECK(a.runs() == 1);
  CHECK(same(a.shapes(s.boxes, s.params, s.sends, {}), first));
  s.out = first;
  s.keep();  // what it said is kept, and comes back with the next question
  CHECK(same(a.shapes(s.boxes, s.params, s.sends, {}), first));
  CHECK(a.runs() == 1);
  s.boxes[4].box.w += 40.0f;
  (void)a.shapes(s.boxes, s.params, s.sends, {});
  CHECK(a.runs() == 2);
  s.boxes[s.root()].side = RowSide::Bottom;
  (void)a.shapes(s.boxes, s.params, s.sends, {});
  CHECK(a.runs() == 3);
  s.params.shuffle = 1;
  (void)a.shapes(s.boxes, s.params, s.sends, {});
  CHECK(a.runs() == 4);
}

TEST_CASE("island shapes (IS.16): random songs, every side, shuffled, kept, added to, rows and islands put somewhere: always sound" * doctest::test_suite("slow")) {
  uint32_t cables = 0, lost = 0;
  const auto count = [&](const Song& s) {
    for (const ShapePlace& q : s.out.places) cables += q.cableEnd > q.cable ? 1 : 0;
    lost += s.out.lost;
  };
  for (uint32_t n = 0; n < 40; ++n) {
    std::mt19937 rng(1000 + n);
    const Song base = random(rng);
    const uint32_t root = base.root();
    for (size_t k = 0; k < 4; ++k)
      for (const uint32_t shuffle : {0u, 3u}) {
        INFO("song ", n, ", ", kSideNames[k], ", shuffle ", shuffle);
        Song s = base;
        side(s, kSides[k]);
        s.params.shuffle = shuffle;
        s.arrange();
        REQUIRE(wrong(s) == "");
        count(s);
        const ShapeArrangement was = s.out;
        s.keep();
        s.arrange();
        REQUIRE(same(s.out, was));
        // The row somewhere, then an island somewhere, each while all the rest has its place.
        const R block = s.block(root);
        const auto anywhere = [&](HomeBy by, int32_t band = 0) {
          const float fx = static_cast<float>(rng() % 1000) / 1000.0f, fy = static_cast<float>(rng() % 1000) / 1000.0f;
          return IslandHome{std::round(block.x0 + fx * (block.x1 - block.x0)), std::round(block.y0 + fy * (block.y1 - block.y0)), s.boxes[root].box.id, by, band};
        };
        Song m = s;
        m.boxes[root].box.row = anywhere(HomeBy::User, pq::doc::rowBand(kSides[k]));
        m.arrange();
        REQUIRE(wrong(m, false) == "");
        CHECK(m.out.places[root].sumX == m.boxes[root].box.row.x);
        CHECK(m.out.places[root].sumY == m.boxes[root].box.row.y);
        const std::vector<uint32_t> kids = s.in(root);
        m = s;
        const uint32_t i = kids[rng() % kids.size()];
        m.boxes[i].box.home = anywhere(HomeBy::User);
        m.arrange();
        REQUIRE(wrong(m, false) == "");
        CHECK(m.out.places[i].x == m.boxes[i].box.home.x);
        CHECK(m.out.places[i].y == m.boxes[i].box.home.y);
      }
  }
  MESSAGE(cables, " cables, ", lost, " without a free way");
  CHECK(lost * 500 <= cables);
}

// ---- what is changed bit by bit, and back -------------------------------------------------------------------------------------

TEST_CASE("island shapes (IS.16): opened and closed: the others make room, and all of it comes back; no home changes") {
  Song s = usual();
  s.arrange();
  s.keep();
  s.arrange();
  const ShapeArrangement was = s.out;
  for (const uint32_t i : {2u, 6u, 8u, 0u, 7u}) {  // a drum, the bass, a synth, the master's own row, a group's
    INFO("box ", i);
    const ShapeBox closed = s.boxes[i];
    IslandBox& b = s.boxes[i].box;
    b.w += 1400.0f, b.h += 500.0f, b.outX = b.w - 30.0f;
    s.arrange();
    CHECK(wrong(s) == "");
    CHECK(s.out.homes.empty());
    CHECK_FALSE(same(s.out, was));
    s.boxes[i] = closed;
    s.arrange();
    CHECK(same(s.out, was));
  }
}

TEST_CASE("island shapes (IS.16): a track moved in the list gets a new home, alone; one moved into a group gets one there") {
  Song s;
  s.add(K::Master, 900.0f, 300.0f);
  for (int i = 0; i < 14; ++i) s.add(K::Track, 500.0f + 60.0f * static_cast<float>(i % 5), 220.0f);
  const uint32_t g = s.add(K::Group, 600.0f, 260.0f), t = s.add(K::Track, 700.0f, 220.0f, g);
  s.arrange();
  s.keep();
  const auto made = [&] {
    std::vector<uint32_t> v;
    for (const NewIslandHome& h : s.out.homes)
      if (!h.row) v.push_back(h.box);
    return v;
  };
  for (ShapeBox& b : s.boxes)  // the third to the ninth place
    if (b.order == 3) b.order = 9;
    else if (b.order > 3 && b.order <= 9) --b.order;
  s.arrange();
  CHECK(wrong(s) == "");
  CHECK(made() == std::vector<uint32_t>{3});
  s.keep();
  const uint32_t into = s.add(K::Track, 640.0f, 220.0f, g);  // … as the same track, elsewhere in the span
  s.boxes[into].box.id = s.boxes[5].box.id, s.boxes[into].box.home = s.boxes[5].box.home;
  s.boxes[5].box.id = s.ids++, s.boxes[5].box.w = 200.0f;
  s.arrange();
  CHECK(wrong(s) == "");
  CHECK(made() == std::vector<uint32_t>{into});
  for (const NewIslandHome& h : s.out.homes)
    if (h.box == into) CHECK(h.home.parent == s.boxes[g].box.id);
  CHECK(s.around(t) == g);
}

TEST_CASE("island shapes (IS.16): the master last in the list is the same song") {
  Song s = usual(), l;
  l.params = s.params;
  for (uint32_t i = 1; i < s.boxes.size(); ++i) {
    ShapeBox b = s.boxes[i];
    b.box.parent = b.box.parent == kNoIsland || b.box.parent == 0 ? kNoIsland : b.box.parent - 1;
    l.boxes.push_back(b);
  }
  l.boxes.push_back(s.boxes[0]);
  for (const ShapeSend& e : s.sends) l.sends.push_back({e.from - 1, e.to - 1, e.fromY});
  s.arrange();
  l.arrange();
  CHECK(wrong(l) == "");
  for (uint32_t i = 1; i < s.boxes.size(); ++i) CHECK((s.out.places[i].x == l.out.places[i - 1].x && s.out.places[i].y == l.out.places[i - 1].y));
}

TEST_CASE("island shapes (IS.16): eight groups in each other") {
  for (const RowSide to : kSides) {
    Song s;
    s.add(K::Master, 600.0f, 300.0f);
    uint32_t in = kNoIsland;
    for (int i = 0; i < 8; ++i) {
      s.add(K::Track, 700.0f, 220.0f, in);
      in = s.add(K::Group, 600.0f, 260.0f, in);
    }
    s.add(K::Track, 700.0f, 220.0f, in);
    side(s, to);
    s.arrange();
    CHECK(wrong(s) == "");
    CHECK(s.out.lost == 0);
  }
}

TEST_CASE("island shapes (IS.7b, IS.16): what the user has put left of a track's row has room there; left of a group's own row it goes to a free height") {
  Song s;
  s.add(K::Master, 500.0f, 200.0f);
  const uint32_t g = s.add(K::Group, 500.0f, 200.0f), a = s.add(K::Track, 1000.0f, 144.0f, g), b = s.add(K::Track, 1000.0f, 144.0f, g);
  s.add(K::Track, 1000.0f, 144.0f);
  s.arrange();
  s.keep();
  s.arrange();
  const ShapeArrangement was = s.out;
  s.boxes[b].box.over = 260.0f, s.boxes[b].box.w += 260.0f, s.boxes[b].box.outX += 260.0f;
  s.arrange();
  CHECK(wrong(s) == "");
  CHECK(s.out.places[b].x0 == was.places[b].x0 - 260.0f);  // its row stands in it; it reaches further out
  CHECK(s.out.places[b].x1 == was.places[b].x1);
  CHECK(s.out.homes.empty());
  s.boxes[b].box.over = 0.0f, s.boxes[b].box.w -= 260.0f, s.boxes[b].box.outX -= 260.0f;
  s.arrange();
  REQUIRE(same(s.out, was));
  // 60 × 40 each, among the tracks of the group: two on one of them (on each other too), one left of all, one on the edge of the other.
  const auto put = [&](float x, float y) {  // from the group's Σ
    const ShapePlace& q = s.out.places[g];
    const P o = s.origin(g);
    return IslandLoose{g, x - o.x - q.sumX, y - o.y - q.sumY, x + 60.0f - o.x - q.sumX, y + 40.0f - o.y - q.sumY};
  };
  const R on = s.box(a), all = s.box(g);
  const std::vector<IslandLoose> loose{put(on.x0 + 100.0f, on.y0 + 60.0f), put(on.x0 + 130.0f, on.y0 + 70.0f), put(all.x0 - 300.0f, on.y0 + 20.0f), put(on.x0 + 100.0f, s.box(b).y1 - 10.0f)};
  arrangeShapes(s.boxes, s.params, s.out, s.sends, loose);
  REQUIRE(s.out.loose.size() == loose.size());
  CHECK(wrong(s, false) == "");
  std::vector<R> at;
  for (size_t i = 0; i < loose.size(); ++i) {
    INFO("block ", i);
    const ShapePlace& q = s.out.places[g];
    const P o = s.origin(g);
    const float y = o.y + q.sumY + s.out.loose[i], x = o.x + q.sumX;
    at.push_back({x + loose[i].x0, y + loose[i].y0, x + loose[i].x1, y + loose[i].y1});
    const R in = s.box(g);
    CHECK((at[i].x0 >= in.x0 && at[i].y0 >= in.y0 && at[i].x1 <= in.x1 && at[i].y1 <= in.y1));
    for (const uint32_t t : {a, b}) CHECK_FALSE(hit(at[i], s.box(t)));
    for (size_t k = 0; k < i; ++k) CHECK_FALSE(hit(at[i], at[k]));
  }
  CHECK(s.out.loose[2] == 0.0f);  // (nothing in its way)
}

TEST_CASE("island shapes (IS.16): random edits one after the other, each home kept: always sound; only what is new or moved in the list gets a home" * doctest::test_suite("slow")) {
  for (uint32_t n = 0; n < 30; ++n) {
    std::mt19937 rng(9000 + n);
    Song s = random(rng);
    side(s, kSides[n % 4]);
    s.arrange();
    s.keep();
    for (int step = 0; step < 12; ++step) {
      INFO("song ", n, ", step ", step);
      const auto i = static_cast<uint32_t>(1 + rng() % (s.boxes.size() - 1));
      uint32_t made = kNoIsland;
      switch (rng() % 3) {
        case 0:  // a track more, anywhere in the order
          if (s.boxes[i].box.kind == K::Return) break;
          made = s.add(K::Track, 200.0f + static_cast<float>(rng() % 2300), 100.0f + static_cast<float>(rng() % 500), s.boxes[i].box.parent);
          for (ShapeBox& b : s.boxes) b.order += b.order >= s.boxes[i].order && &b != &s.boxes[made] && &b != &s.boxes[i] ? 1 : 0;
          s.boxes[made].order = s.boxes[i].order, ++s.boxes[i].order;
          break;
        case 1: {  // another size
          IslandBox& b = s.boxes[i].box;
          b.w = 200.0f + static_cast<float>(rng() % 3300), b.h = 100.0f + static_cast<float>(rng() % 800);
          b.inY = b.outY = 0.45f * b.h, b.outX = b.w - 30.0f;
          break;
        }
        default: {  // to the end of the order
          if (s.boxes[i].box.kind == K::Return) break;
          made = i;
          uint32_t last = 0;
          for (const ShapeBox& b : s.boxes) last = std::max(last, b.order);
          s.boxes[i].order = last + 1;
        }
      }
      s.arrange();
      REQUIRE(wrong(s) == "");
      // (Moved by one place, either of the two may be the one that is taken to have moved.)
      uint32_t homes = 0;
      for (const NewIslandHome& h : s.out.homes) homes += h.row ? 0 : 1;
      CHECK(homes <= (made != kNoIsland ? 1u : 0u));
      s.keep();
      const ShapeArrangement was = s.out;
      s.arrange();
      REQUIRE(same(s.out, was));
    }
  }
}
