// GR.1: the document groove — generators (divide, swing, resample, reset), validation, the doc → RT compile.

#include <doctest/doctest.h>

#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

#include "pq/core/time.h"
#include "pq/core/time_warp.h"
#include "pq/document/groove.h"

using namespace pq;
using namespace pq::doc;

namespace {

bool strictlyInside(const Groove& g) {
  Ticks ps = 0, pd = 0;
  for (const GrooveNode& n : g.nodes) {
    if (n.src <= ps || n.dst <= pd) return false;
    ps = n.src;
    pd = n.dst;
  }
  return g.nodes.empty() || (ps < g.period && pd < g.period);
}

}  // namespace

TEST_CASE("groove: divide") {
  const Ticks P = kPpq;
  const Groove g = grooveDivide(P, 4);
  CHECK(g.period == P);
  CHECK(g.amount == 1.0f);
  CHECK(g.nodes == std::vector<GrooveNode>{{P / 4, P / 4}, {P / 2, P / 2}, {3 * P / 4, 3 * P / 4}});
  CHECK(grooveDivide(P, 1).nodes.empty());
  CHECK(grooveDivide(P, 0).nodes.empty());
  CHECK(grooveDivide(7, 3).nodes == std::vector<GrooveNode>{{2, 2}, {5, 5}});  // rounded to the nearest tick
  CHECK(grooveDivide(4, 100).nodes.size() == 3);                              // n clamped to the period
  CHECK(grooveDivide(0, 4) == Groove{});
  // Every straight / tuplet division of a bar up to 11 is exact.
  for (int64_t n = 1; n <= 11; ++n) {
    const Groove d = grooveDivide(4 * kPpq, n);
    for (std::size_t k = 0; k < d.nodes.size(); ++k) CHECK(d.nodes[k].src * n == int64_t(k + 1) * 4 * kPpq);
  }
}

TEST_CASE("groove: swing values") {
  const Ticks P = kPpq;
  // Straight 8ths, s = 1/3: the off-beat on the triplet.
  CHECK(grooveSwing(grooveDivide(P, 2), 1.0 / 3.0).nodes == std::vector<GrooveNode>{{P / 2, 2 * P / 3}});
  CHECK(grooveSwing(grooveDivide(P, 2), 0.5).nodes == std::vector<GrooveNode>{{P / 2, 3 * P / 4}});
  CHECK(grooveSwing(grooveDivide(P, 2), 0.0) == grooveDivide(P, 2));
  // 16ths in a beat: the 1st and 3rd interior nodes (the off-16ths) move, the 8th stays.
  const Groove s4 = grooveSwing(grooveDivide(P, 4), 1.0 / 3.0);
  CHECK(s4.nodes == std::vector<GrooveNode>{{P / 4, P / 3}, {P / 2, P / 2}, {3 * P / 4, 5 * P / 6}});
  // Negative swing pushes toward the previous node; −1 lands on it and the monotone fix keeps one tick.
  CHECK(grooveSwing(grooveDivide(P, 2), -0.5).nodes == std::vector<GrooveNode>{{P / 2, P / 4}});
  CHECK(grooveSwing(grooveDivide(P, 2), -1.0).nodes == std::vector<GrooveNode>{{P / 2, 1}});
  CHECK(grooveSwing(grooveDivide(P, 2), 7.0) == grooveSwing(grooveDivide(P, 2), 1.0));  // clamped
  CHECK(grooveSwing(grooveDivide(P, 2), 1.0).nodes == std::vector<GrooveNode>{{P / 2, P - 1}});
  // Proportional between the neighbours' dst: a moved even node carries the off-beats with it.
  Groove moved = grooveDivide(P, 4);
  moved.nodes[1].dst = P / 2 + 6000;
  const Groove sm = grooveSwing(moved, 0.0);
  CHECK(sm.nodes[0].dst == (P / 2 + 6000) / 2);
  CHECK(sm.nodes[2].dst == P / 2 + 6000 + (P / 2 - 6000) / 2);
  CHECK(grooveSwing(grooveDivide(P, 2), std::nan("")) == grooveDivide(P, 2));
}

TEST_CASE("groove: resample keeps the shape, reset") {
  const Ticks P = kPpq;
  const Groove g = grooveSwing(grooveDivide(P, 4), 1.0 / 3.0);
  const Groove g8 = grooveResample(g, 8);
  REQUIRE(g8.nodes.size() == 7);
  CHECK(g8.nodes[0] == GrooveNode{P / 8, P / 6});             // on [0, P/4) → [0, P/3]: slope 4/3
  CHECK(g8.nodes[1] == GrooveNode{P / 4, P / 3});             // on both grids: kept exactly
  CHECK(g8.nodes[3] == GrooveNode{P / 2, P / 2});
  CHECK(g8.nodes[6] == GrooveNode{7 * P / 8, 5 * P / 6 + P / 12});  // [3P/4, P) → [5P/6, P): slope 2/3
  CHECK(grooveResample(g8, 4) == g);  // back: the same groove
  Groove ga = g;
  ga.amount = 0.25f;
  CHECK(grooveResample(ga, 8).amount == 0.25f);
  // Non-nested grid: the old map rounded to the nearest tick.
  const Groove g3 = grooveResample(g, 3);
  REQUIRE(g3.nodes.size() == 2);
  CHECK(g3.nodes[0] == GrooveNode{P / 3, P / 3 + (P / 3 - P / 4) * 2 / 3});
  CHECK(g3.nodes[1] == GrooveNode{2 * P / 3, P / 2 + (2 * P / 3 - P / 2) * 4 / 3});
  CHECK(grooveResample(g, 1).nodes.empty());
  const Groove r = grooveReset(g);
  CHECK(r.nodes == grooveDivide(P, 4).nodes);
  CHECK(r.period == P);
}

TEST_CASE("groove: validation") {
  Groove g;
  g.period = 100;
  g.amount = 3.0f;
  g.nodes = {{50, 10}, {10, 90}, {0, 3}, {100, 5}, {70, 200}};
  const Groove n = normalizeGroove(g);
  CHECK(n.amount == 1.0f);
  CHECK(n.nodes == std::vector<GrooveNode>{{10, 90}, {50, 91}, {70, 99}});
  CHECK(grooveIsNormal(n));
  CHECK_FALSE(grooveIsNormal(g));
  g.amount = std::nanf("");
  CHECK(normalizeGroove(g).amount == 1.0f);
  g.amount = -1.0f;
  CHECK(normalizeGroove(g).amount == 0.0f);
  g.period = -5;
  CHECK(normalizeGroove(g).period == 0);
  CHECK(normalizeGroove(g).nodes.empty());
  g.period = kMaxGroovePeriod * 4;
  CHECK(normalizeGroove(g).period == kMaxGroovePeriod);
  CHECK(grooveIsNormal(Groove{}));

  std::mt19937_64 rng(11);
  for (int t = 0; t < 2000; ++t) {
    Groove r;
    r.period = Ticks(rng() % 300) - 20;
    r.amount = float(int(rng() % 300) - 100) / 100.0f;
    const int nn = int(rng() % 12);
    for (int i = 0; i < nn; ++i) r.nodes.push_back({Ticks(rng() % 340) - 20, Ticks(rng() % 340) - 20});
    const Groove v = normalizeGroove(r);
    REQUIRE(grooveIsNormal(v));
    REQUIRE(strictlyInside(v));
    REQUIRE(v.amount >= 0.0f);
    REQUIRE(v.amount <= 1.0f);
    REQUIRE(grooveIsNormal(grooveSwing(v, double(int(rng() % 200) - 100) / 100.0)));
    REQUIRE(grooveIsNormal(grooveResample(v, int64_t(rng() % 40))));
  }
}

TEST_CASE("groove: compile through the core") {
  WarpPool pool;
  CHECK(addGrooveCycle(pool, Groove{}) == kIdentityCycle);
  CHECK(addGrooveCycle(pool, grooveDivide(kPpq, 4)) == kIdentityCycle);  // straight: identity
  Groove off = grooveSwing(grooveDivide(kPpq, 2), 0.5);
  off.amount = 0.0f;
  CHECK(addGrooveCycle(pool, off) == kIdentityCycle);

  // 16ths in a bar, swung: every grid tick k·period/16 plays at its node's dst and inverts exactly, cycle after cycle.
  const Ticks bar = 4 * kPpq;
  const Groove g = grooveSwing(grooveDivide(bar, 16), 0.25);
  const WarpCycleId c = addGrooveCycle(pool, g);
  REQUIRE(c != kIdentityCycle);
  const TimeWarp w = pool.view(pool.addWarp(std::vector<WarpPiece>{{c, 0, 8 * bar, 0}}));
  WarpCursor cur;
  for (Ticks k = 0; k < 8; ++k)
    for (const GrooveNode& n : g.nodes) {
      CHECK(w.fwd(k * bar + n.src, cur) == k * bar + n.dst);
      CHECK(w.inv(k * bar + n.dst) == k * bar + n.src);
    }
  // Half amount: d' = round(s + (d − s) / 2).
  Groove h = g;
  h.amount = 0.5f;
  const TimeWarp wh = pool.view(pool.addWarp(std::vector<WarpPiece>{{addGrooveCycle(pool, h), 0, bar, 0}}));
  for (const GrooveNode& n : g.nodes) CHECK(wh.fwd(n.src) == std::llround(double(n.src) + 0.5 * double(n.dst - n.src)));
}
