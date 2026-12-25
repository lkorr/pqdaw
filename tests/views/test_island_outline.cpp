// IS.1: the outlines of the circuit view's islands (pq/views/project_patch/island_outline.h). The rules a line keeps
// whatever the layout: an island lies inside the one around it with a gap; one closed line, also round members far apart;
// no holes; no line crosses itself; the same input gives the same line, and moved input the same line moved. Checked on the
// polylines themselves, over hand-made cases and a few thousand random nested layouts. The first cases look at the skeleton
// alone (ease 0: exact distances), the later ones at the line as it is drawn.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <initializer_list>
#include <span>
#include <string>
#include <vector>

#include "pq/views/project_patch/island_outline.h"

using namespace pq::views::project_patch;
using pq::graph::Point2;

namespace {

using Line = std::span<const Point2>;

double pointToSegment(Point2 p, Point2 a, Point2 b) {
  const double dx = double(b.x) - a.x, dy = double(b.y) - a.y, l2 = dx * dx + dy * dy;
  const double t = l2 > 0.0 ? std::clamp(((double(p.x) - a.x) * dx + (double(p.y) - a.y) * dy) / l2, 0.0, 1.0) : 0.0;
  return std::hypot(p.x - (a.x + t * dx), p.y - (a.y + t * dy));
}
double distanceToLine(Point2 p, Line l) {
  double best = 1e30;
  for (size_t i = 0; i + 1 < l.size(); ++i) best = std::min(best, pointToSegment(p, l[i], l[i + 1]));
  return best;
}
bool inside(Point2 p, Line l) {
  bool in = false;
  for (size_t i = 0; i + 1 < l.size(); ++i)
    if ((l[i].y > p.y) != (l[i + 1].y > p.y) &&
        p.x < l[i].x + (double(l[i + 1].x) - l[i].x) * ((double(p.y) - l[i].y) / (double(l[i + 1].y) - l[i].y)))
      in = !in;
  return in;
}
// The least distance between two closed lines, one inside the other (vertices of each against the other's chords).
double gap(Line a, Line b) {
  double best = 1e30;
  for (const Point2 p : a) best = std::min(best, distanceToLine(p, b));
  for (const Point2 p : b) best = std::min(best, distanceToLine(p, a));
  return best;
}
double area(Line l) {
  double sum = 0.0;
  for (size_t i = 0; i + 1 < l.size(); ++i) {
    const double ax = double(l[i].x) - l[0].x, ay = double(l[i].y) - l[0].y, bx = double(l[i + 1].x) - l[0].x, by = double(l[i + 1].y) - l[0].y;
    sum += ax * by - ay * bx;
  }
  return 0.5 * sum;  // > 0: clockwise with y down
}
int side(Point2 a, Point2 b, Point2 c) {
  const double v = (double(b.x) - a.x) * (double(c.y) - a.y) - (double(b.y) - a.y) * (double(c.x) - a.x);
  return v > 1e-3 ? 1 : v < -1e-3 ? -1 : 0;
}
// Pairs of chords that cross, not counting neighbours.
int crossings(Line l) {
  int found = 0;
  const size_t n = l.size() - 1;
  for (size_t i = 0; i < n; ++i)
    for (size_t j = i + 2; j < n; ++j) {
      if (i == 0 && j == n - 1) continue;
      if (std::max(l[i].x, l[i + 1].x) < std::min(l[j].x, l[j + 1].x) || std::max(l[j].x, l[j + 1].x) < std::min(l[i].x, l[i + 1].x)) continue;
      if (side(l[i], l[i + 1], l[j]) * side(l[i], l[i + 1], l[j + 1]) < 0 && side(l[j], l[j + 1], l[i]) * side(l[j], l[j + 1], l[i + 1]) < 0) ++found;
    }
  return found;
}
// The sharpest turn of a line, in degrees: arcs in chords turn by at most the step the tolerance gives.
double sharpest(Line l) {
  double worst = 0.0;
  const size_t n = l.size() - 1;
  for (size_t i = 0; i < n; ++i) {
    const Point2 a = l[i == 0 ? n - 1 : i - 1], b = l[i], c = l[i + 1];
    const double ux = double(b.x) - a.x, uy = double(b.y) - a.y, vx = double(c.x) - b.x, vy = double(c.y) - b.y;
    if (std::hypot(ux, uy) < 0.05 || std::hypot(vx, vy) < 0.05) continue;  // (float positions: no direction)
    worst = std::max(worst, std::fabs(std::atan2(ux * vy - uy * vx, ux * vx + uy * vy)) * 57.29578);
  }
  return worst;
}

// What every outline has to be, whatever it is of.
void checkLines(const IslandOutline& o) {
  REQUIRE_FALSE(o.empty());
  for (uint32_t i = 0; i < o.lines; ++i) {
    const Line l = o.line(i);
    REQUIRE(l.size() >= 5);
    bool finite = true;
    for (const Point2 p : l) finite = finite && std::isfinite(p.x) && std::isfinite(p.y);
    CHECK(finite);
    CHECK(l.front() == l.back());
    CHECK(area(l) > 0.0);  // one loop, clockwise: not a hole's
    CHECK(crossings(l) == 0);
    if (i > 0) CHECK(inside(o.line(i - 1)[0], l));
  }
}
// Rule (a), for a member: all of it inside, `distance` from the line (its corners: the points half way round them).
void checkHolds(const IslandOutline& o, const IslandRect& r, double distance, double slack) {
  const Line l = o.line();
  const float in = std::min(r.round, 0.5f * std::min(r.x1 - r.x0, r.y1 - r.y0)) * (1.0f - 0.70710678f);
  for (const Point2 c : {Point2{r.x0 + in, r.y0 + in}, Point2{r.x1 - in, r.y0 + in}, Point2{r.x1 - in, r.y1 - in}, Point2{r.x0 + in, r.y1 - in}}) {
    CHECK(inside(c, l));
    CHECK(distanceToLine(c, l) >= distance - slack);
  }
}

struct Random {
  uint64_t s;
  double next() {
    s ^= s << 13, s ^= s >> 7, s ^= s << 17;
    return static_cast<double>(s >> 11) * 0x1.0p-53;
  }
  float in(double a, double b) { return static_cast<float>(a + (b - a) * next()); }
  int below(int n) { return static_cast<int>(next() * n); }
};

// The skeleton: straight runs and arcs.
IslandParams params(float distance, float o1 = 0.0f, float o2 = 0.0f) {
  IslandParams p;
  p.distance = distance;
  p.outer = {o1, o2, 0.0f};
  p.ease = 0.0f, p.cable = 0.0f;
  return p;
}
// The line as it is drawn, at one of the pictures' levels (k 16: an instrument, 30: a track, 42: a group track).
IslandParams soft(float distance, float k, float o1 = 0.0f, float o2 = 0.0f) {
  IslandParams p = params(distance, o1, o2);
  p.smoothing = 2.2f * k, p.ease = 2.3f * k, p.cable = 44.0f;
  return p;
}
// The least and greatest curvature over a line's points, and the most it changes from one to the next over a length of 1.
struct Bends {
  double least = 0.0, most = 0.0, change = 0.0;
};
Bends bends(Line l) {
  Bends b;
  double before = 0.0, at = 0.0;
  bool any = false;
  const size_t n = l.size() - 1;
  for (size_t i = 0; i <= n; ++i) {
    const Point2 p = l[(i + n - 1) % n], q = l[i % n], r = l[(i + 1) % n];
    const double ux = double(q.x) - p.x, uy = double(q.y) - p.y, vx = double(r.x) - q.x, vy = double(r.y) - q.y;
    const double lu = std::hypot(ux, uy), lv = std::hypot(vx, vy), c = 2.0 * std::atan2(ux * vy - uy * vx, ux * vx + uy * vy) / (lu + lv);
    b.least = std::min(b.least, c), b.most = std::max(b.most, c);
    if (any) b.change = std::max(b.change, std::fabs(c - before) / at);
    before = c, at = 0.5 * (lu + 2.0 * lv + std::hypot(double(l[(i + 2) % n].x) - r.x, double(l[(i + 2) % n].y) - r.y)) * 0.5, any = true;
  }
  return b;
}
Point2 onCurve(const IslandCable& c, double t) {
  const double u = 1.0 - t, a = u * u * u, b = 3.0 * u * u * t, d = 3.0 * u * t * t, e = t * t * t;
  return {static_cast<float>(a * c.a.x + b * (double(c.a.x) + c.handle) + d * (double(c.b.x) - c.handle) + e * c.b.x),
          static_cast<float>((a + b) * c.a.y + (d + e) * c.b.y)};
}

}  // namespace

TEST_CASE("island outline: one module is a rect with round corners, straight on its sides") {
  IslandBuilder b;
  IslandOutline o;
  const IslandRect m{100.0f, 200.0f, 300.0f, 260.0f};
  b.build({&m, 1}, {}, {}, params(28.0f, 40.0f, 60.0f), o);
  checkLines(o);
  REQUIRE(o.lines == 3);
  CHECK(o.bounds.x0 == 72.0f);
  CHECK(o.bounds.y1 == 288.0f);
  CHECK(o.outerBounds.x1 == 360.0f);
  // Every point is 28 from the rect; the area is that of the shape, less what the chords cut.
  for (const Point2 p : o.line()) {
    const double dx = std::max({m.x0 - p.x, 0.0f, p.x - m.x1}), dy = std::max({m.y0 - p.y, 0.0f, p.y - m.y1});
    CHECK(std::hypot(dx, dy) == doctest::Approx(28.0).epsilon(1e-5));
  }
  const double exact = 200.0 * 60.0 + 2.0 * 28.0 * 260.0 + 3.14159265 * 28.0 * 28.0;
  CHECK(area(o.line()) < exact);
  CHECK(area(o.line()) > exact - 0.15 * 180.0);
  REQUIRE(o.flats.size() == 2);
  const IslandOutline::Flat f = o.labelRun(100.0f);  // (a little further than the straight part: as far as it is all but level)
  CHECK(f.top);
  CHECK(f.x0 == doctest::Approx(98.0).epsilon(0.05));
  CHECK(f.x1 == doctest::Approx(302.0).epsilon(0.02));
  CHECK(f.y == doctest::Approx(172.0).epsilon(0.002));
  CHECK(o.contains({80.0f, 230.0f}));
  CHECK_FALSE(o.contains({73.0f, 173.0f}));  // the corner is round
  CHECK_FALSE(o.contains({400.0f, 230.0f}));
}

TEST_CASE("island outline: a row of equal modules is one straight run; a step is a smooth S") {
  IslandBuilder b;
  IslandOutline o;
  const std::vector<IslandRect> row{{0, 0, 180, 160}, {230, 0, 410, 160}, {460, 0, 600, 160}};
  const std::vector<IslandCable> cables{{{180, 60}, {230, 60}}, {{410, 60}, {460, 60}}};
  b.build(row, cables, {}, params(28.0f), o);
  checkLines(o);
  REQUIRE(o.flats.size() == 2);
  CHECK(o.flats[0].x1 - o.flats[0].x0 >= 600.0f);
  CHECK(sharpest(o.line()) < 20.0);
  // The last one 40 lower: the line goes down in one S, ends level.
  std::vector<IslandRect> step = row;
  step[2].y0 = 40.0f;
  b.build(step, cables, {}, params(28.0f), o);
  checkLines(o);
  CHECK(sharpest(o.line()) < 20.0);
  REQUIRE(o.flats.size() == 3);
  CHECK(o.flats[0].y == doctest::Approx(-28.0).epsilon(0.02));
  CHECK(o.flats[1].y == doctest::Approx(12.0).epsilon(0.05));
  float lastY = -28.0f;
  for (const Point2 p : o.line())
    if (p.x > 410.0f && p.x < 600.0f && p.y < 50.0f) {
      CHECK(p.y >= lastY - 1e-3f);
      lastY = std::max(lastY, p.y);
    }
  // A member far off to the side changes nothing here (the field of the mock-up bent every line a little).
  std::vector<IslandRect> far = row;
  far.push_back({5000, 0, 5100, 160});
  const std::vector<IslandCable> cables2{cables[0], cables[1], {{600, 60}, {5000, 60}}};
  b.build(far, cables2, {}, params(28.0f), o);
  checkLines(o);
  CHECK(o.flats[0].y == doctest::Approx(-28.0).epsilon(0.02));
  CHECK(o.flats[0].x0 == doctest::Approx(0.0).epsilon(4.0));
  CHECK(o.flats[0].x1 == doctest::Approx(600.0).epsilon(0.02));
}

TEST_CASE("island outline: an island lies inside the one around it with its distance between them, corners in parallel") {
  IslandBuilder b;
  IslandOutline inner, outer, top;
  const std::vector<IslandRect> synth{{0, 0, 190, 240}, {252, 45, 432, 227}, {6, 335, 184, 485}, {252, 335, 432, 500}};
  const std::vector<IslandCable> cables{{{190, 109}, {252, 109}}, {{90, 240}, {90, 335}}, {{300, 227}, {300, 335}}};
  b.build(synth, cables, {}, params(28.0f, 42.0f), inner);
  const IslandOutline* const in[] = {&inner};
  const IslandRect chan{700, 60, 880, 160};
  const IslandCable cable{{432, 109}, {700, 109}};
  IslandParams grown = params(36.0f, 56.0f, 80.0f);
  grown.level = 48.0f;
  b.build({&chan, 1}, {&cable, 1}, in, grown, outer);
  const IslandOutline* const out[] = {&outer};
  b.build({}, {}, out, params(20.0f), top);
  for (const IslandOutline* o : {&inner, &outer, &top}) checkLines(*o);
  for (const Point2 p : inner.line()) CHECK(inside(p, outer.line()));
  for (const Point2 p : outer.line()) CHECK(inside(p, top.line()));
  CHECK(gap(inner.line(), outer.line()) == doctest::Approx(36.0).epsilon(0.01));
  CHECK(gap(outer.line(), top.line()) == doctest::Approx(20.0).epsilon(0.01));
  checkHolds(outer, chan, 36.0 + 28.0, 0.41 * 28.0 + 0.16);  // (grown by the inner one's 28, round)
  // Round the outer left corner the three run in parallel: a square corner outside a round one would leave 0.41 × 28 more.
  const Point2 diag{-1000.0f, -1000.0f};
  auto corner = [&](const IslandOutline& o) {
    double best = 1e30;
    for (const Point2 p : o.line()) best = std::min(best, std::hypot(double(p.x) - diag.x, double(p.y) - diag.y));
    return best;
  };
  CHECK(corner(inner) - corner(outer) == doctest::Approx(36.0).epsilon(0.02));
  CHECK(corner(outer) - corner(top) == doctest::Approx(20.0).epsilon(0.02));
}

TEST_CASE("island outline: a module beside an island whose modules are as high gives one straight run") {
  IslandBuilder b;
  IslandOutline echo, dub;
  const std::vector<IslandRect> two{{300, 0, 448, 160}, {484, 0, 632, 160}};
  const IslandRect drive{80, 0, 208, 160};
  const IslandCable between{{448, 59}, {484, 59}}, cable{{208, 59}, {300, 59}};
  IslandParams level = params(28.0f);
  level.level = 48.0f;
  b.build(two, {&between, 1}, {}, params(16.0f), echo);
  CHECK(echo.reach == 16.0f);
  const IslandOutline* const in[] = {&echo};
  b.build({&drive, 1}, {&cable, 1}, in, level, dub);
  checkLines(dub);
  CHECK(dub.reach == 44.0f);
  REQUIRE(dub.flats.size() == 2);
  CHECK(dub.flats[0].y == doctest::Approx(-44.0).epsilon(0.01));
  CHECK(dub.flats[0].x0 <= 80.0f);
  CHECK(dub.flats[0].x1 >= 632.0f);
  b.build({&drive, 1}, {&cable, 1}, in, params(28.0f), dub);  // without it: a step of 16 down to the module
  checkLines(dub);
  CHECK(dub.flats.size() > 2);
  CHECK(dub.contains({144.0f, -27.0f}));
  CHECK_FALSE(dub.contains({120.0f, -29.0f}));
}

TEST_CASE("island outline: members far apart are one island, bridged by the shortest links; holes are filled") {
  IslandBuilder b;
  IslandOutline o;
  const std::vector<IslandRect> far{{0, 0, 100, 60}, {900, 700, 1000, 760}, {0, 700, 100, 760}, {1500, 20, 1600, 90}};
  b.build(far, {}, {}, params(20.0f, 30.0f), o);
  checkLines(o);
  for (const IslandRect& r : far) checkHolds(o, r, 20.0, 0.16);
  CHECK(o.contains({50.0f, 400.0f}));    // the first and the third share a column
  CHECK(o.contains({500.0f, 730.0f}));   // the third and the second share a row
  CHECK_FALSE(o.contains({500.0f, 380.0f}));
  // Two that touch at one corner point only.
  const std::vector<IslandRect> kiss{{0, 0, 100, 100}, {100, 100, 200, 200}};
  b.build(kiss, {}, {}, params(0.0f), o);
  checkLines(o);
  // A ring of modules: its middle belongs to the island.
  const std::vector<IslandRect> ring{{0, 0, 1000, 60}, {940, 0, 1000, 800}, {0, 740, 1000, 800}, {0, 0, 60, 800}};
  b.build(ring, {}, {}, params(20.0f), o);
  checkLines(o);
  CHECK(o.contains({500.0f, 400.0f}));
}

TEST_CASE("island outline: empty, one, touching, stacked, thin, swapped, huge and broken input") {
  IslandBuilder b;
  IslandOutline o;
  b.build({}, {}, {}, params(28.0f), o);
  CHECK(o.empty());
  CHECK(o.line().empty());
  CHECK_FALSE(o.contains({0.0f, 0.0f}));
  const IslandOutline* const none[] = {nullptr, &o};
  IslandOutline p;
  b.build({}, {}, none, params(28.0f), p);
  CHECK(p.empty());
  const float inf = std::numeric_limits<float>::infinity(), nan = std::numeric_limits<float>::quiet_NaN();
  const std::vector<IslandRect> broken{{nan, 0, 1, 1}, {0, 0, inf, 10}};
  b.build(broken, {}, {}, params(28.0f), p);
  CHECK(p.empty());
  const std::vector<std::vector<IslandRect>> cases{
      {{5, 5, 5, 5}},                                                    // a point
      {{0, 0, 100, 50}, {100, 0, 200, 50}, {100, 50, 200, 90}},          // touching
      {{0, 0, 100, 50}, {0, 0, 100, 50}, {0, 0, 100, 50}},               // three in one place
      {{0, 0, 100, 50}, {30, 20, 60, 300}, {-40, 100, 90, 130}},         // across each other
      {{100, 50, 0, 0}},                                                 // swapped
      {{-1e6f, -1e6f, 1e6f, 1e6f}, {1e6f, 0, 1e6f + 500, 40}},           // huge
      {{1e6f, 1e6f, 1e6f + 180, 1e6f + 200}, {1e6f + 240, 1e6f + 30, 1e6f + 420, 1e6f + 200}},  // far out
      {{0, 0, 100, 50}, {1e6f, 1e6f, 1e6f + 100, 1e6f + 50}},            // far apart
      {{0, 0, 100, 50}, {nan, 0, 20, 20}},                               // one of them broken
      {{0, 0, 100, 50}, {0, 0, 100.0004f, 50.0004f}, {100.0002f, 0, 180, 50.0002f}},  // all but aligned
      {{0, 0, 1, 400}, {40, 0, 41, 400}, {80, 0, 81, 400}},              // a comb
      {{-1e30f, 0, 1e30f, 10}}};
  for (const auto& c : cases)
    for (const float distance : {0.0f, 28.0f, 400.0f})
      for (const float ease : {0.0f, 42.0f, 1.0e4f}) {
        IslandParams q = params(distance, distance + 12.0f, distance + 30.0f);
        q.ease = ease;
        b.build(c, {}, {}, q, o);
        if (c[0].x0 > -1e29f) checkLines(o);
        CHECK(o.lines == 3);
      }
  // Parameters that make no sense are held to ones that do.
  IslandParams wild = params(nan, -5.0f, inf);
  wild.smoothing = -1.0f, wild.gap = inf, wild.tolerance = 0.0f, wild.cable = nan, wild.level = -3.0f, wild.ease = inf;
  b.build(cases[3], {}, {}, wild, o);
  checkLines(o);
  CHECK(b.lostSteps() == 0);
}

TEST_CASE("island outline: moved members give the same line moved; the same input the same line") {
  IslandBuilder b, fresh;
  IslandOutline o, again, moved;
  std::vector<IslandRect> m{{0, 0, 190, 240}, {252, 45, 432, 227}, {492, 63, 588, 155}, {6, 335, 184, 485, 40}, {252, 335, 432, 500}};
  for (const IslandParams& p : {params(28.0f, 42.0f), soft(28.0f, 22.0f, 42.0f)}) {
    for (const auto& [dx, dy] : {std::pair{1024.0f, -512.0f}, std::pair{-37.25f, 1200.5f}, std::pair{0.3f, 77.7f}}) {
      b.build(m, {}, {}, p, o);
      fresh.build(m, {}, {}, p, again);
      CHECK(o.points == again.points);
      std::vector<IslandRect> n = m;
      for (IslandRect& r : n) r.x0 += dx, r.x1 += dx, r.y0 += dy, r.y1 += dy;
      b.build(n, {}, {}, p, moved);
      again = o;
      again.translate(dx, dy);
      // (A soft line's points: 0.3 is not exact, a point more or less where two were as good.)
      if (p.ease == 0.0f || dx != 0.3f) REQUIRE(moved.points.size() == o.points.size());
      double worst = 0.0;
      if (moved.points.size() == o.points.size())
        for (size_t i = 0; i < o.points.size(); ++i)
          worst = std::max({worst, std::fabs(double(moved.points[i].x) - again.points[i].x), std::fabs(double(moved.points[i].y) - again.points[i].y)});
      CHECK(worst <= (p.ease > 0.0f ? 3.0e-3 : 3.0e-4));  // a float's step at 1200 is 1.2e-4
    }
  }
}

namespace {
struct Way {
  float dx, dy;
  int steps;
};
void drag(std::initializer_list<Way> ways) {
  // It is pulled away from its neighbour, then moved down past it, in steps of 1: nowhere does a line, nor the one of the island
  // around, move by more than a few units.
  IslandBuilder b;
  for (const bool eased : {false, true}) {
    double worst = 0.0, tiny = 0.0;
    for (const Way& way : ways) {
      double& most = way.dx > 0.0f && way.dx < 1.0f ? tiny : worst;
      IslandOutline before, now, outerBefore, outerNow;
      for (int g = 0; g <= way.steps; ++g) {
        const float x = 200.0f + way.dx * static_cast<float>(g) + (way.dx == 0.0f ? 80.0f : 0.0f), y = way.dy * static_cast<float>(g);
        const std::vector<IslandRect> m{{0, 0, 200, 150}, {x, y, x + 180, y + 150}};
        const IslandCable cable{{200, 75}, {x, y + 75}};
        const IslandOutline* const in[] = {&now};
        IslandParams inside1 = eased ? soft(28.0f, 20.0f) : params(28.0f), around = eased ? soft(44.0f, 30.0f) : params(44.0f);
        if (&most == &tiny) inside1.tolerance = around.tolerance = 0.01f;  // (the curves, not their chords)
        b.build(m, {&cable, 1}, {}, inside1, now);
        b.build({}, {}, in, around, outerNow);
        if (g > 0) {
          for (const Point2 p : now.line()) most = std::max(most, distanceToLine(p, before.line()));
          for (const Point2 p : outerNow.line()) most = std::max(most, distanceToLine(p, outerBefore.line()));
        }
        std::swap(before, now);
        std::swap(outerBefore, outerNow);
      }
    }
    CHECK(worst < 4.0);
    CHECK(tiny < 0.3);
    MESSAGE((eased ? std::string("soft") : std::string("skeleton")), ": largest move of a line for 1 unit of drag ", worst, ", for 0.05: ", tiny);
  }
}
}  // namespace

TEST_CASE("island outline: a block dragged changes the lines step by step, without a jump") { drag({{1, 0, 200}, {0, 1, 260}, {1, 1, 200}}); }
TEST_CASE("island outline: dragged by a twentieth of a unit a block moves the lines by less than a pixel" * doctest::test_suite("slow")) {
  drag({{0.05f, 0.05f, 3000}});
}

TEST_CASE("island outline: the fill covers the line's inside once") {
  IslandBuilder b;
  IslandOutline inner, o;
  IslandMesh mesh;
  const std::vector<IslandRect> m{{0, 0, 190, 240}, {252, 45, 432, 227}, {6, 335, 184, 485}, {700, 335, 880, 500}, {252, 600, 300, 700}};
  b.build(m, {}, {}, params(28.0f, 42.0f), inner);
  const IslandOutline* const in[] = {&inner};
  const IslandRect far{1200, -300, 1300, -100};
  b.build({&far, 1}, {}, in, soft(36.0f, 26.0f, 56.0f), o);
  for (const IslandOutline* each : {&inner, &o})
    for (uint32_t k = 0; k < each->lines; ++k) {
      mesh.clear();
      b.fill(each->line(k), mesh);
      double sum = 0.0;
      bool same = true;
      for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const Point2 p = mesh.points[mesh.indices[i]], q = mesh.points[mesh.indices[i + 1]], r = mesh.points[mesh.indices[i + 2]];
        const double t = 0.5 * ((double(q.x) - p.x) * (double(r.y) - p.y) - (double(q.y) - p.y) * (double(r.x) - p.x));
        same = same && t >= -1e-2;  // all wound alike: with the right sum, none overlap
        sum += t;
      }
      CHECK(same);
      CHECK(sum == doctest::Approx(area(each->line(k))).epsilon(1e-5));
      CHECK(mesh.points.size() < 2 * each->line(k).size() + 40);
    }
}

TEST_CASE("island outline: the name goes on the highest straight run it fits on") {
  IslandBuilder b;
  IslandOutline o;
  const std::vector<IslandRect> m{{0, 100, 600, 200}, {200, 0, 260, 150}, {560, 100, 700, 400}};
  b.build(m, {}, {}, params(20.0f), o);
  CHECK(o.labelRun(50.0f).y == doctest::Approx(-20.0).epsilon(0.02));
  const IslandOutline::Flat wide = o.labelRun(200.0f);
  CHECK(wide.top);
  CHECK(wide.y == doctest::Approx(80.0).epsilon(0.01));
  CHECK(wide.x1 - wide.x0 >= 200.0f);
  const IslandOutline::Flat most = o.labelRun(5000.0f);  // nowhere: the longest
  for (const IslandOutline::Flat& f : o.flats) CHECK(most.x1 - most.x0 >= f.x1 - f.x0);
  // Another name lies over the start of that run: the next free place on it.
  const std::vector<IslandRect> taken{{wide.x0 - 10.0f, 70.0f, wide.x0 + 80.0f, 95.0f}};
  const IslandOutline::Flat beside = o.labelRun(250.0f, 24.0f, taken);
  CHECK(beside.y == doctest::Approx(80.0).epsilon(0.01));
  CHECK(beside.x0 >= wide.x0 + 80.0f);
  const std::vector<IslandRect> all{{-1e6f, -1e6f, 1e6f, 1e6f}};
  const IslandOutline::Flat nowhere = o.labelRun(120.0f, 24.0f, all);
  CHECK(nowhere.x1 - nowhere.x0 == 0.0f);
}

TEST_CASE("island outline: a cable that steps down is a pipe of one width with round bends") {
  IslandBuilder b;
  IslandOutline o;
  const IslandCable c{{0, 0}, {600, 400}};
  b.build({}, {&c, 1}, {}, params(20.0f), o);
  checkLines(o);
  CHECK(o.contains({300.0f, 200.0f}));
  // The bend at (300, 0): 20 + 3 either side of its middle all the way round.
  const Point2 centre{300.0f - 63.0f, 63.0f};
  for (int i = 0; i <= 8; ++i) {
    const double t = 1.5707963 * i / 8.0, dx = std::sin(t), dy = -std::cos(t);
    auto at = [&](double r) { return Point2{static_cast<float>(centre.x + r * dx), static_cast<float>(centre.y + r * dy)}; };
    CHECK(o.contains(at(63.0 + 22.6)));
    CHECK(o.contains(at(63.0 - 22.6)));
    CHECK_FALSE(o.contains(at(63.0 + 23.4)));
    CHECK_FALSE(o.contains(at(63.0 - 23.4)));
  }
  // Any direction.
  for (const Point2 e : {Point2{600, -400}, Point2{-600, 400}, Point2{-600, -400}, Point2{10, 300}, Point2{300, 9}}) {
    const IslandCable d{{0, 0}, e};
    b.build({}, {&d, 1}, {}, params(20.0f, 40.0f), o);
    checkLines(o);
    CHECK(o.contains({0.5f * e.x, 0.5f * e.y}));
    CHECK(sharpest(o.line()) < 25.0);
  }
  CHECK(b.lostSteps() == 0);
}

TEST_CASE("island outline: cables that pass a module, or each other, at their bends") {
  // Found by a search over 400 000 random layouts: a bend rounder than its cable is thick opened the pocket behind it.
  struct Case {
    float distance, smoothing, gap;
    std::vector<IslandRect> members;
    std::vector<IslandCable> cables;
  };
  const std::vector<Case> cases{
      {39, 70, 0, {{2750, 2900, 2980, 3040}}, {{{3240, 2375}, {2770, 3060}}}},
      {38, 45, 0, {{1347.76404f, 2181.83008f, 1507.16309f, 2414.27197f}}, {{{1905.34802f, 2141.67139f}, {1160.81702f, 2423.46094f}}}},
      {42.1894226f, 27.1297131f, 0, {{1290.68896f, 1163.16699f, 1499.63794f, 1173.12402f}},
       {{{1312.85803f, 1331.61353f}, {1781.90405f, 1074.21851f}}, {{1830.77307f, 1074.21851f}, {1284.94104f, 1628.54993f}},
        {{1524.35608f, 1628.54993f}, {972.39502f, 1626.13403f}}, {{976.39502f, 1626.13403f}, {1290.68896f, 1168.14551f}}}},
      {31.7661304f, 47.4133682f, 0, {{920, 590, 1160, 594}}, {{{1160, 592}, {940, 360}}}},
      {12, 81, 0, {{472.14801f, 733.413025f, 588.51001f, 830.593018f}},
       {{{588.51001f, 782.003052f}, {317.984009f, 1135.4845f}}, {{694.778015f, 778.981995f}, {245.229004f, 1030.88855f}}}},
      {20.4f, 21.4f, 192.3f, {{3090, 2600, 3290, 2650}}, {{{2580, 2595}, {2990, 3040}}, {{2520, 2600}, {3080, 3055}}}}};
  IslandBuilder b;
  IslandOutline o;
  for (const Case& c : cases) {
    IslandParams p = params(c.distance, c.distance + 14.0f, c.distance + 30.0f);
    p.smoothing = c.smoothing, p.gap = c.gap;
    b.build(c.members, c.cables, {}, p, o);
    checkLines(o);
    for (const IslandRect& m : c.members) checkHolds(o, m, c.distance, 0.17);
  }
  CHECK(b.lostSteps() == 0);
}

TEST_CASE("island outline: the drawn line has no place where a straight run becomes an arc") {
  IslandBuilder b;
  IslandOutline hard, o;
  const std::vector<IslandRect> m{{0, 0, 190, 240}, {252, 45, 432, 227}, {492, 63, 588, 155}, {252, 335, 432, 500}};
  IslandParams p = params(28.0f), q = soft(28.0f, 22.0f, 42.0f);
  p.tolerance = q.tolerance = 0.002f;
  b.build(m, {}, {}, p, hard);
  b.build(m, {}, {}, q, o);
  checkLines(o);
  const Bends arcs = bends(hard.line());
  CHECK(arcs.most == doctest::Approx(1.0 / 28.0).epsilon(0.02));
  CHECK(arcs.change > 0.015);  // from 0 to 1/28 within a chord
  // The curvature goes from an outer bend's to an inner one's over the length `ease`, 51; no bend is tighter than an arc was.
  for (uint32_t k = 0; k < o.lines; ++k) {
    const Bends eased = bends(o.line(k));
    CHECK(eased.change < 1.4 * (1.0 / 28.0 + 1.0 / 48.4) / 51.0);
    CHECK(eased.most < 1.0 / 28.0);
    CHECK(eased.least > -1.0 / 28.0);
  }
}

TEST_CASE("island outline: a step between two heights is one long swell, with no ripple before or after") {
  IslandBuilder b;
  IslandOutline hard, o;
  const std::vector<IslandRect> m{{0, 0, 400, 200}, {460, 40, 860, 200}};
  const IslandCable cable{{400, 100}, {460, 100}};
  b.build(m, {&cable, 1}, {}, params(44.0f), hard);
  b.build(m, {&cable, 1}, {}, soft(44.0f, 30.0f), o);
  checkLines(o);
  auto width = [](const IslandOutline& l) {  // between the places where the line has left either height by 1
    float from = 1e9f, to = -1e9f;
    for (const Point2 p : l.line())
      if (p.x > 150.0f && p.x < 750.0f && p.y < 60.0f && p.y > -43.0f && p.y < -5.0f) from = std::min(from, p.x), to = std::max(to, p.x);
    return to - from;
  };
  CHECK(width(o) > 1.25f * width(hard));
  float last = -44.0f;
  for (const Point2 p : o.line()) {
    if (p.x < 201.0f || p.x > 760.0f || p.y > 60.0f) continue;
    CHECK(p.y >= last - 1.0e-3f);
    CHECK(p.y >= -44.001f);
    CHECK(p.y <= -3.999f);
    last = p.y;
  }
  // A member further along the line than `ease`: the same line here, to a chord's tolerance.
  std::vector<IslandRect> far = m;
  far.push_back({3000, -900, 3400, 900});
  const std::vector<IslandCable> cables{cable, {{860, 100}, {3000, 100}}};
  IslandOutline other;
  b.build(far, cables, {}, soft(44.0f, 30.0f), other);
  double worst = 0.0;
  for (const Point2 p : other.line())
    if (p.x < 700.0f) worst = std::max(worst, distanceToLine(p, o.line()));
  CHECK(worst < 0.31);
}

TEST_CASE("island outline: the zoom changes how closely the points follow the line, not the line") {
  IslandBuilder b;
  const std::vector<IslandRect> synth{{0, 0, 190, 240}, {252, 45, 432, 227}, {6, 335, 184, 485}, {252, 335, 432, 500}};
  const IslandRect chan{700, 60, 880, 160};
  const IslandCable cable{{432, 109}, {700, 109}};
  auto at = [&](float tolerance, IslandOutline& inner, IslandOutline& outer) {
    IslandParams p = soft(28.0f, 22.0f, 42.0f), q = soft(42.0f, 34.0f, 62.0f, 84.0f);
    p.tolerance = q.tolerance = tolerance;
    b.build(synth, {}, {}, p, inner);
    const IslandOutline* const in[] = {&inner};
    b.build({&chan, 1}, {&cable, 1}, in, q, outer);
    checkLines(inner);
    checkLines(outer);
    for (const Point2 e : inner.line()) CHECK(outer.contains(e));
  };
  IslandOutline fineIn, fineOut, in, out;
  at(0.003f, fineIn, fineOut);
  size_t points = fineOut.points.size();
  for (const float tolerance : {0.04f, 0.15f, 0.6f, 3.0f}) {
    CAPTURE(tolerance);
    at(tolerance, in, out);
    REQUIRE(out.lines == 3);
    for (uint32_t i = 0; i < out.lines; ++i) {
      CHECK(gap(out.line(i), fineOut.line(i)) <= tolerance);
      double worst = 0.0;
      for (const Point2 p : out.line(i)) worst = std::max(worst, distanceToLine(p, fineOut.line(i)));   // its points lie on the line …
      for (const Point2 p : fineOut.line(i)) worst = std::max(worst, distanceToLine(p, out.line(i)));   // … its chords near it
      CHECK(worst <= 1.02 * tolerance + 0.004);
    }
    CHECK(2 * out.points.size() < 2 * points);
    points = out.points.size();
  }
}

TEST_CASE("island outline: an inner island and the fainter lines keep their distances however soft the lines are") {
  IslandBuilder b;
  IslandOutline inner, outer;
  const std::vector<IslandRect> synth{{0, 0, 190, 240}, {252, 45, 432, 227}, {6, 335, 184, 485}, {252, 335, 432, 500}};
  const IslandRect chan{700, 60, 880, 160};
  const IslandCable cable{{432, 109}, {700, 109}};
  for (const float k : {10.0f, 22.0f, 34.0f, 80.0f, 400.0f}) {
    CAPTURE(k);
    b.build(synth, {}, {}, soft(28.0f, k, 42.0f), inner);
    const IslandOutline* const in[] = {&inner};
    b.build({&chan, 1}, {&cable, 1}, in, soft(42.0f, k, 62.0f, 84.0f), outer);
    checkLines(inner);
    checkLines(outer);
    for (const Point2 p : inner.line()) CHECK(inside(p, outer.line()));
    CHECK(gap(inner.line(), outer.line()) > 0.4 * 42.0);
    CHECK(gap(inner.line(0), inner.line(1)) > 0.5 * 14.0);
    CHECK(gap(outer.line(0), outer.line(1)) > 0.5 * 20.0);
    CHECK(gap(outer.line(1), outer.line(2)) > 0.5 * 22.0);
    for (const IslandRect& r : synth) checkHolds(inner, r, 0.4 * 28.0, 0.0);
    checkHolds(outer, chan, 0.4 * 42.0, 0.0);
  }
}

TEST_CASE("island outline: a cable drawn as one wide curve lies inside, wherever it goes") {
  // The case the pictures showed: from a group far up to the sum, past a corner. Given as a stepped cable the line cut it.
  IslandBuilder b;
  IslandOutline o;
  for (const Point2 to : {Point2{900, 330}, Point2{900, -700}, Point2{300, 1800}, Point2{1600, 60}, Point2{1600, 0}, Point2{-500, 600}, Point2{60, -900}, Point2{0, 500}}) {
    const IslandRect a{-180, -60, 0, 60}, e{to.x, to.y - 40, to.x + 120, to.y + 40};
    const IslandCable c{{0, 0}, to, std::max(80.0f, 0.55f * std::fabs(to.x))};
    CAPTURE(to.x);
    CAPTURE(to.y);
    for (const float distance : {24.0f, 44.0f, 74.0f}) {
      const std::vector<IslandRect> m{a, e};
      b.build(m, {&c, 1}, {}, soft(distance, 0.9f * distance, distance + 18.0f), o);
      checkLines(o);
      double least = 1e30, most = 0.0;
      for (int i = 0; i <= 100; ++i) {
        const Point2 p = onCurve(c, i / 100.0);
        CHECK(inside(p, o.line()));
        const double d = distanceToLine(p, o.line());
        least = std::min(least, d), most = std::max(most, d);
      }
      CHECK(least > 0.6 * distance);
    }
  }
  CHECK(b.lostSteps() == 0);
}

TEST_CASE("island outline: between modules far apart the island stays as high as `cable` says, and thins as the cable steps") {
  IslandBuilder b;
  IslandOutline o;
  const std::vector<IslandRect> m{{0, -100, 200, 100}, {900, -100, 1100, 100}};
  const IslandCable level{{200, 0}, {900, 0}};
  b.build(m, {&level, 1}, {}, soft(28.0f, 20.0f), o);
  checkLines(o);
  CHECK(o.contains({550.0f, 71.0f}));
  CHECK_FALSE(o.contains({550.0f, 73.0f}));
  // Its end moved down, 1 at a time: the line follows by a few units at most.
  IslandOutline before;
  double worst = 0.0;
  for (int i = 0; i <= 120; ++i) {
    const auto y = static_cast<float>(i);
    const std::vector<IslandRect> n{m[0], {900, y - 100, 1100, y + 100}};
    const IslandCable c{{200, 0}, {900, y}};
    b.build(n, {&c, 1}, {}, soft(28.0f, 20.0f), o);
    if (i > 0)
      for (const Point2 p : o.line()) worst = std::max(worst, distanceToLine(p, before.line()));
    std::swap(before, o);
  }
  CHECK(worst < 4.0);
  MESSAGE("largest move of the line for 1 unit of drag: ", worst);
}

namespace {
void randomLayouts(int rounds) {
  IslandBuilder b;
  IslandMesh mesh;
  int built = 0;
  for (const bool eased : {false, true}) {  // the skeleton, its distances exact; the drawn line, nearer at the corners
    CAPTURE(eased);
    Random rnd{0x9E3779B97F4A7C15ull};
    for (int round = 0; round < rounds; ++round) {
      CAPTURE(round);
      // On a coarse grid every other time: aligned edges, touching and stacked rects.
      const float grid = round % 2 == 0 ? 20.0f : 0.0f;
      auto snap = [&](float v) { return grid > 0.0f ? std::round(v / grid) * grid : v; };
      const double spread = round % 3 == 0 ? 300.0 : round % 3 == 1 ? 900.0 : 3000.0;
      std::vector<IslandRect> all;
      std::vector<IslandOutline> kids(static_cast<size_t>(rnd.below(4)));
      auto rects = [&](int n, double cx, double cy, double s) {
        std::vector<IslandRect> r;
        for (int i = 0; i < n; ++i) {
          const float x = snap(rnd.in(cx, cx + s)), y = snap(rnd.in(cy, cy + s)), w = std::max(4.0f, snap(rnd.in(10, 260))), h = std::max(4.0f, snap(rnd.in(10, 240)));
          r.push_back({x, y, x + w, y + h, rnd.below(4) == 0 ? rnd.in(0, 60) : 0.0f});
        }
        return r;
      };
      auto some = [&](float least) {
        IslandParams p = params(least + rnd.in(0, 40));
        p.outer = {p.distance + 14.0f, p.distance + 30.0f, 0.0f};
        p.smoothing = rnd.in(2, 110), p.gap = rnd.below(4) == 0 ? 0.0f : rnd.in(0, 200), p.level = rnd.below(2) == 0 ? 0.0f : rnd.in(0, 40);
        p.cable = rnd.in(0, 50);
        if (eased) p.ease = rnd.below(5) == 0 ? rnd.in(0, 400) : p.smoothing * rnd.in(0.6, 1.5);
        return p;
      };
      std::vector<const IslandOutline*> inside1;
      for (IslandOutline& k : kids) {
        const std::vector<IslandRect> r = rects(1 + rnd.below(5), rnd.in(0, spread), rnd.in(0, spread), 0.4 * spread);
        const IslandParams p = some(6.0f);
        b.build(r, {}, {}, p, k);
        checkLines(k);
        for (const IslandRect& m : r) checkHolds(k, m, (eased ? 0.39 : 1.0) * p.distance, 0.17);
        inside1.push_back(&k);
        ++built;
      }
      const std::vector<IslandRect> r = rects(kids.empty() ? 1 + rnd.below(8) : rnd.below(6), 0, 0, spread);
      std::vector<IslandCable> cables;
      for (size_t i = 0; i + 1 < r.size(); ++i)
        if (rnd.below(2) == 0) {
          const Point2 a{r[i].x1, 0.5f * (r[i].y0 + r[i].y1)}, e{r[i + 1].x0, 0.5f * (r[i + 1].y0 + r[i + 1].y1)};
          cables.push_back({a, e, rnd.below(2) == 0 ? 0.0f : std::max(80.0f, 0.55f * std::fabs(e.x - a.x))});
        }
      const IslandParams p = some(4.0f);
      IslandOutline o;
      b.build(r, cables, inside1, p, o);
      checkLines(o);
      ++built;
      for (const IslandRect& m : r) checkHolds(o, m, (eased ? 0.39 : 1.0) * p.distance, 0.17);
      for (const IslandCable& c : cables)
        for (int i = 0; c.handle > 0.0f && i <= 20; ++i) CHECK(inside(onCurve(c, i / 20.0), o.line()));
      for (const IslandOutline& k : kids) {
        bool in = true;
        for (const Point2 q : k.line()) in = in && inside(q, o.line());
        CHECK(in);
        CHECK(gap(k.line(), o.line()) >= (eased ? 0.35 : 1.0) * p.distance - 0.32);  // both lines' chords
      }
      for (uint32_t i = 1; i < o.lines; ++i) {
        bool in = true;
        for (const Point2 q : o.line(i - 1)) in = in && inside(q, o.line(i));
        CHECK(in);
      }
      CHECK(gap(o.line(0), o.line(1)) >= (eased ? 0.25 * 14.0 : 14.0 - 0.17));
      mesh.clear();
      b.fill(o.line(), mesh);
      double sum = 0.0;
      for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const Point2 a = mesh.points[mesh.indices[i]], q = mesh.points[mesh.indices[i + 1]], c = mesh.points[mesh.indices[i + 2]];
        sum += 0.5 * ((double(q.x) - a.x) * (double(c.y) - a.y) - (double(q.y) - a.y) * (double(c.x) - a.x));
      }
      CHECK(sum == doctest::Approx(area(o.line())).epsilon(1e-4));
    }
  }
  CHECK(b.lostSteps() == 0);
  MESSAGE(built, " outlines");
}
}  // namespace

TEST_CASE("island outline: every rule on random nested layouts") { randomLayouts(40); }
TEST_CASE("island outline: every rule on many random nested layouts" * doctest::test_suite("slow")) { randomLayouts(1500); }
