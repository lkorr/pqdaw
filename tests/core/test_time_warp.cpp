// GR.1: the time warp — exact integer fwd / inv against a brute-force reference, cursor = seek, compile (amount,
// monotone fix, pinned ends, collinear drop), clipping to whole cycles, composition, large ticks, RtScope.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <random>
#include <vector>

#include "pq/core/alloc_trap.h"
#include "pq/core/time.h"
#include "pq/core/time_warp.h"

using namespace pq;

namespace {

Ticks floorDivT(Ticks a, Ticks b) {
  const Ticks q = a / b;
  return (a % b != 0 && a < 0) ? q - 1 : q;
}

// Reference: the map from a table (ends included) over [begin, end), written directly from the definition.
struct RefSpan {
  Ticks begin, end, period;
  std::vector<WarpNode> table;  // (0,0) … (period, period)
};
Ticks refFwd(const std::vector<RefSpan>& spans, Ticks x) {
  for (const RefSpan& s : spans) {
    if (x < s.begin || x >= s.end) continue;
    const Ticks c = floorDivT(x - s.begin, s.period);
    const Ticks base = s.begin + c * s.period, u = x - base;
    for (std::size_t k = 0; k + 1 < s.table.size(); ++k) {
      const WarpNode a = s.table[k], b = s.table[k + 1];
      if (u >= a.src && u < b.src) return base + a.dst + floorDivT((u - a.src) * (b.dst - a.dst), b.src - a.src);
    }
  }
  return x;
}

// The table addCycle should build: amount, rounding, monotone fix (collinear nodes do not change values).
std::vector<WarpNode> refTable(Ticks period, std::vector<WarpNode> nodes, double amount) {
  normalizeWarpNodes(period, nodes);
  for (WarpNode& n : nodes) n.dst = std::llround(double(n.src) + amount * double(n.dst - n.src));
  Ticks prev = 0;
  for (WarpNode& n : nodes) prev = n.dst = std::max(n.dst, prev + 1);
  Ticks next = period;
  for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) next = it->dst = std::min(it->dst, next - 1);
  std::vector<WarpNode> t{{0, 0}};
  t.insert(t.end(), nodes.begin(), nodes.end());
  t.push_back({period, period});
  return t;
}

struct Built {
  WarpPool pool;
  WarpRange range;
  std::vector<RefSpan> ref;
  TimeWarp warp() const { return pool.view(range); }
};

}  // namespace

TEST_CASE("time warp: identity cases") {
  WarpPool pool;
  const std::vector<WarpNode> swing{{kPpq / 2, kPpq * 2 / 3}};
  CHECK(pool.addCycle(kPpq, swing, 0.0) == kIdentityCycle);          // amount 0
  CHECK(pool.addCycle(kPpq, swing, -1.0) == kIdentityCycle);
  CHECK(pool.addCycle(kPpq, swing, std::nan("")) == kIdentityCycle);
  CHECK(pool.addCycle(kPpq, {}, 1.0) == kIdentityCycle);             // no nodes
  CHECK(pool.addCycle(1, swing, 1.0) == kIdentityCycle);             // period < 2
  CHECK(pool.addCycle(kMaxWarpPeriod + 1, swing, 1.0) == kIdentityCycle);
  const std::vector<WarpNode> straight{{100, 100}, {300, 300}, {700, 700}};
  CHECK(pool.addCycle(1000, straight, 1.0) == kIdentityCycle);       // all collinear
  const TimeWarp none;
  WarpCursor c;
  for (Ticks t : {Ticks{-5}, Ticks{0}, Ticks{12345}}) {
    CHECK(none.fwd(t) == t);
    CHECK(none.inv(t, c) == t);
    CHECK(none.nextKnot(t, c) == kNoWarpKnot);
  }
  // A whole range with an identity piece adds nothing.
  const WarpRange r = pool.addWarp(std::vector<WarpPiece>{{kIdentityCycle, 0, 10 * kPpq, 0}});
  CHECK(r.count == 0);
  CHECK(pool.view(r).identity());
}

TEST_CASE("time warp: swing grid ticks round-trip and amount rounding") {
  WarpPool pool;
  const Ticks P = kPpq;  // one beat, 8th swing to the triplet
  const std::vector<WarpNode> nodes{{P / 2, 2 * P / 3}};
  const WarpCycleId full = pool.addCycle(P, nodes, 1.0);
  const WarpCycleId half = pool.addCycle(P, nodes, 0.5);
  REQUIRE(full != kIdentityCycle);
  CHECK(pool.cyclePeriod(full) == P);
  // (Both added before either is viewed: a view points into the pool, which may move when it grows. AQ.22)
  const WarpRange rf = pool.addWarp(std::vector<WarpPiece>{{full, 0, 8 * P, 0}});
  const WarpRange rh = pool.addWarp(std::vector<WarpPiece>{{half, 0, 8 * P, 0}});
  const TimeWarp wf = pool.view(rf), wh = pool.view(rh);
  for (Ticks k = 0; k < 8; ++k) {
    const Ticks b = k * P;
    CHECK(wf.fwd(b) == b);
    CHECK(wf.fwd(b + P / 2) == b + 2 * P / 3);
    CHECK(wf.inv(b + 2 * P / 3) == b + P / 2);
    CHECK(wh.fwd(b + P / 2) == b + std::llround(P / 2 + 0.5 * (2 * P / 3 - P / 2)));
  }
  // 16 divisions with every odd one swung: each grid tick k·P/16 lands where its node says and inverts exactly.
  const Ticks Q = 4 * kPpq;
  std::vector<WarpNode> grid;
  for (Ticks k = 1; k < 16; ++k) grid.push_back({k * Q / 16, k * Q / 16 + ((k & 1) ? Q / 48 : 0)});
  const TimeWarp wg = pool.view(pool.addWarp(std::vector<WarpPiece>{{pool.addCycle(Q, grid), -2 * Q, 3 * Q, -2 * Q}}));
  for (Ticks c = -2; c < 3; ++c)
    for (const WarpNode& n : grid) {
      CHECK(wg.fwd(c * Q + n.src) == c * Q + n.dst);
      CHECK(wg.inv(c * Q + n.dst) == c * Q + n.src);
    }
}

TEST_CASE("time warp: randomised properties against the reference") {
  std::mt19937_64 rng(0x6a0f1);
  for (int trial = 0; trial < 400; ++trial) {
    Built b;
    const int cycles = 1 + int(rng() % 3);
    std::vector<WarpCycleId> ids;
    std::vector<std::vector<WarpNode>> tables;
    std::vector<Ticks> periods;
    for (int i = 0; i < cycles; ++i) {
      const Ticks P = 2 + Ticks(rng() % 60);
      std::vector<WarpNode> nodes;
      const int nn = int(rng() % 8);
      for (int j = 0; j < nn; ++j)  // unsorted, out of range, duplicate src: the compile normalises
        nodes.push_back({Ticks(rng() % (P + 4)) - 2, Ticks(rng() % (P + 4)) - 2});
      const double amount = (rng() % 4 == 0) ? 1.0 : double(rng() % 1001) / 1000.0;
      const WarpCycleId id = b.pool.addCycle(P, nodes, amount);
      ids.push_back(id);
      periods.push_back(P);
      tables.push_back(id == kIdentityCycle ? std::vector<WarpNode>{} : refTable(P, nodes, amount));
    }
    // Pieces in random order, disjoint ranges with random origins (clipped to whole cycles).
    std::vector<WarpPiece> pieces;
    Ticks at = -40 + Ticks(rng() % 20);
    for (int p = 0; p < 3; ++p) {
      const int ci = int(rng() % cycles);
      const Ticks len = Ticks(rng() % 200);
      const Ticks origin = at - 50 + Ticks(rng() % 100);
      pieces.push_back({ids[ci], at, at + len, origin});
      if (ids[ci] != kIdentityCycle) {
        const Ticks P = periods[ci];
        const Ticks s = origin + -floorDivT(-(at - origin), P) * P, e = origin + floorDivT(at + len - origin, P) * P;
        if (s < e) b.ref.push_back({s, e, P, tables[ci]});
      }
      at += len + Ticks(rng() % 30);
    }
    std::shuffle(pieces.begin(), pieces.end(), rng);
    b.range = b.pool.addWarp(pieces);
    CHECK(b.range.count == b.ref.size());
    const TimeWarp w = b.warp();

    const Ticks lo = -120, hi = at + 60;
    std::vector<Ticks> f;
    WarpCursor seq;
    for (Ticks x = lo; x <= hi; ++x) {
      const Ticks y = w.fwd(x);
      REQUIRE(y == refFwd(b.ref, x));
      REQUIRE(w.fwd(x, seq) == y);  // forward playback with one cursor
      f.push_back(y);
    }
    for (std::size_t i = 1; i < f.size(); ++i) REQUIRE(f[i] >= f[i - 1]);  // monotone
    // Span edges: identity there, so the map is continuous with the identity outside.
    for (const RefSpan& s : b.ref) {
      CHECK(w.fwd(s.begin) == s.begin);
      CHECK(w.fwd(s.end) == s.end);
      for (Ticks c = s.begin; c < s.end; c += s.period) CHECK(w.fwd(c) == c);
    }
    // inv against brute force (smallest x with fwd(x) ≥ y), and the round trips.
    WarpCursor ic;
    for (Ticks y = lo + 10; y <= hi - 10; ++y) {
      Ticks bx = lo;
      while (f[std::size_t(bx - lo)] < y) ++bx;
      const Ticks x = w.inv(y);
      REQUIRE(x == bx);
      REQUIRE(w.inv(y, ic) == x);
      REQUIRE(w.fwd(x) >= y);
    }
    for (Ticks x = lo + 1; x <= hi; ++x) {
      const Ticks y = f[std::size_t(x - lo)];
      const Ticks back = w.inv(y);
      REQUIRE(back <= x);
      // Equality exactly where x is not merged with x − 1 (in particular on every expanding segment).
      REQUIRE((back == x) == (f[std::size_t(x - 1 - lo)] < y));
    }
    // Random access with one shared cursor (seeks backwards, jumps, fwd / inv interleaved).
    WarpCursor rc;
    for (int q = 0; q < 300; ++q) {
      const Ticks x = lo + Ticks(rng() % uint64_t(hi - lo + 1));
      if (rng() & 1) REQUIRE(w.fwd(x, rc) == f[std::size_t(x - lo)]);
      else if (x > lo + 10 && x < hi - 10) REQUIRE(w.inv(x, rc) == w.inv(x));
    }
    // Knots: every slope change is a knot, walked in order from before the first span.
    WarpCursor kc;
    Ticks k = lo, prevKnot = lo;
    int knots = 0;
    while ((k = w.nextKnot(k, kc)) != kNoWarpKnot) {
      REQUIRE(k > prevKnot);
      for (Ticks x = prevKnot + 1; x + 1 < k && x + 1 <= hi; ++x) {
        // Inside one knot interval the map is one line: second differences of floor values stay within 1.
        const Ticks d0 = f[std::size_t(x - lo)] - f[std::size_t(x - 1 - lo)];
        const Ticks d1 = f[std::size_t(x + 1 - lo)] - f[std::size_t(x - lo)];
        REQUIRE(std::abs(d1 - d0) <= 1);
      }
      prevKnot = k;
      ++knots;
      REQUIRE(knots < 100000);
    }
    if (!b.ref.empty()) CHECK(prevKnot == b.ref.back().end);
  }
}

TEST_CASE("time warp: compile — monotone fix, pinned ends, clamping") {
  std::vector<WarpNode> n{{50, 10}, {10, 90}, {30, 0}, {30, 5}, {0, 7}, {100, 4}, {70, 200}};
  normalizeWarpNodes(100, n);
  // Sorted by src (stable: the first of the two at 30 kept), 0 and 100 dropped, dst clamped and strictly increasing
  // with room to the pinned end.
  REQUIRE(n.size() == 4);
  CHECK(n[0] == WarpNode{10, 90});
  CHECK(n[1] == WarpNode{30, 91});
  CHECK(n[2] == WarpNode{50, 92});
  CHECK(n[3] == WarpNode{70, 99});
  // Crowded at the end: the backward pass makes room (dst ≤ period − remaining).
  std::vector<WarpNode> m{{1, 99}, {2, 99}, {3, 99}};
  normalizeWarpNodes(4, m);
  CHECK(m == std::vector<WarpNode>{{1, 1}, {2, 2}, {3, 3}});
  std::vector<WarpNode> e{{5, 5}};
  normalizeWarpNodes(1, e);
  CHECK(e.empty());
}

TEST_CASE("time warp: extreme compression and expansion") {
  WarpPool pool;
  const Ticks P = 1000;
  // [0, 999) → [0, 1): a slope of 1/999, then [999, 1000) → [1, 1000).
  const WarpCycleId c = pool.addCycle(P, std::vector<WarpNode>{{999, 0}});  // dst 0 → clamped to 1
  const TimeWarp w = pool.view(pool.addWarp(std::vector<WarpPiece>{{c, 0, 3 * P, 0}}));
  CHECK(w.fwd(0) == 0);
  CHECK(w.fwd(1) == 0);  // a 1-tick note maps to length 0
  CHECK(w.fwd(998) == 0);
  CHECK(w.fwd(999) == 1);
  CHECK(w.fwd(1000) == 1000);
  CHECK(w.inv(0) == 0);
  CHECK(w.inv(1) == 999);
  for (Ticks y = 2; y <= 1000; ++y) CHECK(w.inv(y) == 1000);  // fwd(999) = 1, fwd(1000) = 1000: nothing between
  for (Ticks x = 0; x < 3 * P; ++x) CHECK(w.inv(w.fwd(x)) <= x);
  // A node at src 1 jumping to 999.
  const WarpCycleId d = pool.addCycle(P, std::vector<WarpNode>{{1, 999}});
  const TimeWarp v = pool.view(pool.addWarp(std::vector<WarpPiece>{{d, 0, P, 0}}));
  CHECK(v.fwd(1) == 999);
  CHECK(v.fwd(500) == 999);
  CHECK(v.inv(500) == 1);
  CHECK(v.inv(999) == 1);
  CHECK(v.inv(1000) == 1000);
}

TEST_CASE("time warp: clipping to whole cycles (loop 3.5 periods, offset origins, overlaps)") {
  WarpPool pool;
  const Ticks P = kPpq;
  const WarpCycleId c = pool.addCycle(P, std::vector<WarpNode>{{P / 2, 2 * P / 3}});
  // Loop 3.5 periods from content 0: the cut 4th cycle is identity.
  const TimeWarp w = pool.view(pool.addWarp(std::vector<WarpPiece>{{c, 0, 7 * P / 2, 0}}));
  REQUIRE(w.spans().size() == 1);
  CHECK(w.spans()[0].begin == 0);
  CHECK(w.spans()[0].end == 3 * P);
  CHECK(w.fwd(2 * P + P / 2) == 2 * P + 2 * P / 3);
  CHECK(w.fwd(3 * P + P / 4) == 3 * P + P / 4);
  // Loop start 0.5 periods: the first, cut cycle is identity too.
  const TimeWarp ls = pool.view(pool.addWarp(std::vector<WarpPiece>{{c, P / 2, 7 * P / 2, 0}}));
  CHECK(ls.spans()[0].begin == P);
  CHECK(ls.fwd(P / 2 + 10) == P / 2 + 10);
  // A range shorter than a cycle: nothing.
  CHECK(pool.addWarp(std::vector<WarpPiece>{{c, 10, P + 5, 0}}).count == 0);
  // Origin anchored before the range: cycles at origin + k·P.
  const TimeWarp o = pool.view(pool.addWarp(std::vector<WarpPiece>{{c, 0, 5 * P, -P / 4}}));
  CHECK(o.spans()[0].begin == 3 * P / 4);
  CHECK(o.spans()[0].end == 4 * P + 3 * P / 4);
  // Overlapping pieces: the later-starting one is dropped; two warps share the cycle table.
  const WarpRange r = pool.addWarp(std::vector<WarpPiece>{{c, 2 * P, 4 * P, 0}, {c, 0, 3 * P, 0}, {c, 5 * P, 6 * P, 0}});
  CHECK(r.count == 2);
  const TimeWarp ov = pool.view(r);
  CHECK(ov.spans()[0].begin == 0);
  CHECK(ov.spans()[1].begin == 5 * P);
  CHECK(ov.spans()[0].poolOff == ov.spans()[1].poolOff);
}

TEST_CASE("time warp: large ticks and the largest period stay exact") {
  WarpPool pool;
  const Ticks bar = 4 * kPpq;
  const Ticks P = 16 * bar;  // a 16-bar cycle
  const std::vector<WarpNode> nodes{{P / 3, P / 5}, {P / 2, 7 * P / 8}, {P - 1, P - 2}};
  const WarpCycleId c = pool.addCycle(P, nodes);
  const Ticks start = (Ticks{1} << 52) - 2000 * bar;  // near the document limit, hundreds of bars of warp
  const TimeWarp w = pool.view(pool.addWarp(std::vector<WarpPiece>{{c, start, start + 1600 * bar, start}}));
  REQUIRE(w.spans().size() == 1);
  std::mt19937_64 rng(7);
  WarpCursor cur;
  Ticks prevX = start - 10, prevY = w.fwd(prevX);
  for (int i = 0; i < 20000; ++i) {
    const Ticks x = prevX + Ticks(rng() % (bar / 2));
    const Ticks y = w.fwd(x, cur);
    REQUIRE(y == w.fwd(x));
    REQUIRE(y >= prevY);
    REQUIRE(w.inv(y) <= x);
    REQUIRE(w.fwd(w.inv(y)) >= y);
    // Against long double, relative to the cycle start (exact enough there).
    if (x >= start && x < start + 1600 * bar) {
      const Ticks base = start + (x - start) / P * P, u = x - base;
      const WarpNode tab[] = {{0, 0}, nodes[0], nodes[1], nodes[2], {P, P}};
      for (int k = 0; k < 4; ++k)
        if (u >= tab[k].src && u < tab[k + 1].src) {
          const long double e = (long double)tab[k].dst + (long double)(u - tab[k].src) * (tab[k + 1].dst - tab[k].dst) /
                                                          (long double)(tab[k + 1].src - tab[k].src);
          REQUIRE(std::fabs((long double)(y - base) - e) < 1.0L);
        }
    }
    prevX = x;
    prevY = y;
  }
  // The largest period: products near 2^62 do not overflow.
  const Ticks M = kMaxWarpPeriod;
  const WarpCycleId m = pool.addCycle(M, std::vector<WarpNode>{{M / 2, 3 * M / 4}});
  const TimeWarp wm = pool.view(pool.addWarp(std::vector<WarpPiece>{{m, 0, 3 * M, 0}}));
  CHECK(wm.fwd(M / 2 - 1) == 3 * M / 4 - 2);  // (M/2 − 1) · (3M/4) / (M/2): a product of 3·2^59
  CHECK(wm.fwd(M - 1) == M - 1);
  CHECK(wm.fwd(2 * M + M / 2 - 1) == 2 * M + 3 * M / 4 - 2);
  CHECK(wm.inv(3 * M / 4 - 1) == M / 2);      // ceil((3M/4 − 1) · (M/2) / (3M/4))
  CHECK(wm.inv(2 * M + 3 * M / 4 - 2) == 2 * M + M / 2 - 1);
  CHECK(wm.fwd(wm.inv(M - 1)) >= M - 1);
}

TEST_CASE("time warp: segmentAtY is the linear piece through exact knots (GR.5), spanCount") {
  WarpPool pool;
  const Ticks P = kPpq;
  const std::vector<WarpNode> nodes{{P / 4, P / 3}, {P / 2, 2 * P / 3}};
  const WarpCycleId cy = pool.addCycle(P, nodes);
  const WarpRange r = pool.addWarp(std::vector<WarpPiece>{{cy, 2 * P, 6 * P, 0}, {cy, 10 * P, 12 * P, 0}});
  CHECK(pool.spanCount() == 2);
  CHECK(r.off + r.count == pool.spanCount());
  const TimeWarp w = pool.view(r);
  WarpCursor c, k;
  for (Ticks y = 0; y < 14 * P; y += 1009) {
    const WarpSegment g = w.segmentAtY(y, c);
    if (g.identity()) {  // a gap: the identity, up to the next span
      CHECK(w.fwd(y) == y);
      CHECK(g.yEnd > y);
      CHECK((g.yEnd == kNoWarpKnot || g.yEnd == 2 * P || g.yEnd == 10 * P));
      continue;
    }
    CHECK(g.y0 <= y);
    CHECK(y < g.yEnd);
    CHECK(g.yEnd == g.y0 + g.dy);
    CHECK(w.fwd(g.x0) == g.y0);                    // exact knots
    CHECK(w.fwd(g.x0 + g.dx) == g.yEnd);
    CHECK(w.nextKnot(g.x0, k) == g.x0 + g.dx);     // no knot inside
    // The real map through the knots brackets the integer inverse.
    const double x = static_cast<double>(g.x0) + static_cast<double>(y - g.y0) * g.dx / static_cast<double>(g.dy);
    CHECK(static_cast<double>(w.inv(y)) >= x - 1e-9);
    CHECK(static_cast<double>(w.inv(y)) < x + 1.0);
  }
  CHECK(TimeWarp{}.segmentAtY(5, c).identity());
}

TEST_CASE("rt: fwd, inv, cursor and knots allocate nothing") {
  REQUIRE(alloc_trap::installed());
  WarpPool pool;
  std::vector<WarpNode> nodes;
  for (Ticks k = 1; k < 16; ++k) nodes.push_back({k * kPpq / 4, k * kPpq / 4 + ((k & 1) ? kPpq / 24 : -kPpq / 48)});
  const WarpCycleId c = pool.addCycle(4 * kPpq, nodes);
  const TimeWarp w = pool.view(pool.addWarp(std::vector<WarpPiece>{{c, 0, 64 * kPpq, 0}, {c, 80 * kPpq, 96 * kPpq, 0}}));
  Ticks acc = 0;
  CHECK(alloc_trap::countRtViolations([&] {
          WarpCursor a, b, k;
          for (Ticks t = -kPpq; t < 100 * kPpq; t += 997) {
            acc += w.fwd(t, a) + w.inv(t, b) + w.fwd(t) + w.inv(t);
            acc += w.nextKnot(t, k) == kNoWarpKnot ? 0 : 1;
            acc += w.segmentAtY(t, k).dx;
          }
          a.reset();
          acc += w.fwd(50 * kPpq, a);
        }) == 0);
  CHECK(acc != 0);
}

// ---- GR.13: one-shot warps and the audio clip warps --------------------------------------------------------------

TEST_CASE("time warp (GR.13): addOneShot is the straight lines through its points, exact at them, identity outside") {
  WarpPool pool;
  const std::vector<WarpNode> pts{{100, 100}, {200, 150}, {300, 350}, {400, 380}, {500, 500}};
  const WarpRange r = pool.addOneShot(pts);
  REQUIRE(r.count == 1);
  const TimeWarp w = pool.view(r);
  WarpCursor c, k;
  for (const WarpNode& n : pts) {
    CHECK(w.fwd(n.src) == n.dst);
    CHECK(w.fwd(n.src, c) == n.dst);
    CHECK(w.inv(n.dst) == n.src);
  }
  CHECK(w.fwd(50) == 50);
  CHECK(w.fwd(700) == 700);
  CHECK(w.fwd(250) == 250);  // halfway from (200, 150) to (300, 350)
  Ticks prev = w.fwd(0);
  for (Ticks x = 1; x < 600; ++x) {
    const Ticks y = w.fwd(x, c);
    CHECK(y >= prev);
    CHECK(w.fwd(w.inv(y)) >= y);
    CHECK(w.inv(y) <= x);
    prev = y;
  }
  CHECK(w.nextKnot(100, k) == 200);
  CHECK(w.nextKnot(250, k) == 300);
  CHECK(w.nextKnot(450, k) == 500);
  // Collinear points are dropped; a straight line is the identity; bad input is the identity.
  CHECK(pool.addOneShot(std::vector<WarpNode>{{0, 0}, {10, 10}, {20, 20}}).count == 0);
  CHECK(pool.addOneShot(std::vector<WarpNode>{{0, 0}, {10, 5}, {20, 20}, {5, 30}}).count == 0);
  CHECK(pool.addOneShot(std::vector<WarpNode>{{0, 1}, {10, 5}, {20, 20}}).count == 0);
  const TimeWarp w2 = pool.view(pool.addOneShot(std::vector<WarpNode>{{0, 0}, {10, 4}, {20, 8}, {30, 30}}));
  CHECK(w2.nextKnot(0, k) == 20);  // (10, 4) lies on the line to (20, 8)
  // Segments longer than 2^31 ticks (an hour-long clip stretched between its ends): exact at the points, monotone.
  const Ticks big = kMaxWarpPeriod * 5;
  const TimeWarp w3 = pool.view(pool.addOneShot(std::vector<WarpNode>{{0, 0}, {big, big + kPpq}, {big * 2 + kPpq * 2, big * 2 + kPpq * 2}}));
  REQUIRE(!w3.identity());
  CHECK(w3.fwd(big) == big + kPpq);
  CHECK(w3.inv(big + kPpq) == big);
  Ticks last = -1;
  for (Ticks x = 0; x <= big * 2 + kPpq * 2; x += big / 997) {
    const Ticks y = w3.fwd(x);
    CHECK(y > last);
    CHECK(std::abs(static_cast<double>(y) - static_cast<double>(x)) <= static_cast<double>(kPpq) + 2.0);
    CHECK(w3.inv(y) <= x);
    CHECK(w3.fwd(w3.inv(y)) >= y);
    last = y;
  }
}

namespace {
// Rc's knots inside (from, to), walked with nextKnot.
std::vector<Ticks> knotsIn(const TimeWarp& w, Ticks from, Ticks to) {
  std::vector<Ticks> out;
  WarpCursor c;
  for (Ticks x = w.nextKnot(from, c); x != kNoWarpKnot && x < to; x = w.nextKnot(x, c)) out.push_back(x);
  return out;
}
}  // namespace

// GL.3: with grooveGrid off (Warp Off's anchors, plus markers here) a clip's warp is GR.13's: its own points only.
TEST_CASE("time warp (GR.13): without the groove grid a clip's warp goes through its own anchors only (start, end, "
          "markers per loop pass, crossfade edges): each plays at R(anchor), no knot at a groove node") {
  WarpPool groove;
  const Ticks P = kPpq;
  const WarpCycleId cy = groove.addCycle(P, std::vector<WarpNode>{{P / 2, P * 2 / 3}});  // 8th swing
  const TimeWarp R = groove.view(groove.addWarp(std::vector<WarpPiece>{{cy, 0, 64 * P, 0}}));
  WarpPool pool;
  std::vector<WarpRange> out;

  // No markers, both ends on beats: unwarped. Ends off the beat: one straight line between R(start) and R(end).
  const std::vector<Ticks> none;
  std::vector<ClipWarpClip> clips{{4 * P, 4 * P, 0, {}, false, none, 0, 0, false}, {8 * P + P / 2, 2 * P + P / 4, 0, {}, false, none, 0, 0, false}};
  addClipWarps(pool, R, clips, out);
  REQUIRE(out.size() == 2);
  CHECK(out[0].count == 0);
  REQUIRE(out[1].count == 1);
  {
    const TimeWarp w = pool.view(out[1]);
    const Ticks a = 8 * P + P / 2, b = 10 * P + P * 3 / 4;
    CHECK(w.fwd(a) == R.fwd(a));
    CHECK(w.fwd(b) == R.fwd(b));
    CHECK(knotsIn(w, a, b).empty());  // nothing at the beats and swung eighths between
    const Ticks mid = (a + b) / 2;
    CHECK(std::abs(w.fwd(mid) - (R.fwd(a) + R.fwd(b)) / 2) <= 1);
    CHECK(w.fwd(9 * P) != R.fwd(9 * P));  // (R(9 P) = 9 P: the beat is not an anchor, the line passes it by)
    // Slope 1 just outside the clip (what it reads there), the identity far away.
    CHECK(w.fwd(a - 1000) == R.fwd(a) - 1000);
    CHECK(w.fwd(b + 1000) == R.fwd(b) + 1000);
    CHECK(w.fwd(a - 3 * P) == a - 3 * P);
    CHECK(w.fwd(b + 3 * P) == b + 3 * P);
  }

  // Markers: content ticks → arrangement ticks through contentStart; outside the clip: none. Forward and reversed.
  const std::vector<Ticks> marks{P / 2, P * 5 / 4, 3 * P + P / 2, 9 * P};
  for (const bool reverse : {false, true}) {
    CAPTURE(reverse);
    clips = {{2 * P, 4 * P, P / 4, {}, reverse, marks, 0, 0, false}};  // plays content [P/4, 4.25 P)
    addClipWarps(pool, R, clips, out);
    REQUIRE(out[0].count == 1);
    const TimeWarp w = pool.view(out[0]);
    std::vector<Ticks> want;
    for (const Ticks m : {P / 2, P * 5 / 4, 3 * P + P / 2}) want.push_back(2 * P + (reverse ? 4 * P - (m - P / 4) : m - P / 4));
    std::sort(want.begin(), want.end());
    CHECK(knotsIn(w, 2 * P, 6 * P) == want);
    for (const Ticks a : want) CHECK(w.fwd(a) == R.fwd(a));
    CHECK(w.fwd(2 * P) == 2 * P);
    CHECK(w.fwd(6 * P) == 6 * P);
  }

  // A looped clip: the marker in the loop is an anchor in every pass; one before the loop only in the first.
  const std::vector<Ticks> loopMarks{P / 4, P + P / 2};
  clips = {{0, 8 * P, 0, {true, P, 3 * P}, false, loopMarks, 0, 0, false}};  // content 0 … 3 P, then [P, 3 P) again and again
  addClipWarps(pool, R, clips, out);
  REQUIRE(out[0].count == 1);
  {
    // (The swing moves every pass's marker by the same amount: the anchors between the first and the last pass lie on
    // one line and leave no knot; each still plays at R of its tick.)
    const TimeWarp w = pool.view(out[0]);
    CHECK(knotsIn(w, 0, 8 * P) == std::vector<Ticks>{P / 4, P + P / 2, 7 * P + P / 2});
    for (const Ticks a : {P / 4, P + P / 2, 3 * P + P / 2, 5 * P + P / 2, 7 * P + P / 2}) CHECK(w.fwd(a) == R.fwd(a));
    CHECK(w.fwd(2 * P) != R.fwd(2 * P));  // (a beat between two anchors: not one)
  }

  // A crossfade: both clips get the window's three ticks, so they agree over it; a cut end is an anchor.
  const Ticks b = 4 * P + P / 2, X = P / 4;
  clips = {{0, b, 0, {}, false, none, 0, 0, false}, {b, 4 * P, 0, {}, false, none, X, 0, false}};
  addClipWarps(pool, R, clips, out);
  REQUIRE(out[0].count == 1);
  REQUIRE(out[1].count == 1);
  const TimeWarp l = pool.view(out[0]), r = pool.view(out[1]);
  for (Ticks t = b - X / 2; t <= b + X - X / 2; t += 97) CHECK(l.fwd(t) == r.fwd(t));
  for (const Ticks t : {b - X / 2, b, b + X - X / 2}) CHECK(l.fwd(t) == R.fwd(t));
  CHECK(knotsIn(l, 1, b) == std::vector<Ticks>{b - X / 2});
  clips = {{0, 6 * P, 0, {}, false, none, 0, 2 * P + P / 2, false}};
  addClipWarps(pool, R, clips, out);
  REQUIRE(out[0].count == 1);
  CHECK(pool.view(out[0]).fwd(2 * P + P / 2) == R.fwd(2 * P + P / 2));

  // No groove: nothing is added.
  const uint32_t spans = pool.spanCount();
  addClipWarps(pool, TimeWarp{}, clips, out);
  CHECK(out[0].count == 0);
  CHECK(pool.spanCount() == spans);
}

TEST_CASE("time warp (GR.13): a clip warp stays strictly increasing where the groove squeezes anchors onto one tick; rt") {
  REQUIRE(alloc_trap::installed());
  WarpPool groove;
  // The first half of each cycle squeezed into 3 ticks.
  const WarpCycleId cy = groove.addCycle(1000, std::vector<WarpNode>{{500, 3}});
  const TimeWarp R = groove.view(groove.addWarp(std::vector<WarpPiece>{{cy, 0, 10000, 0}}));
  std::vector<Ticks> marks;
  for (Ticks m = 1; m < 2000; m += 7) marks.push_back(m);
  WarpPool pool;
  std::vector<WarpRange> out;
  const std::vector<ClipWarpClip> clips{{10, 1500, 10, {}, false, marks, 0, 0}};
  addClipWarps(pool, R, clips, out);
  REQUIRE(out[0].count == 1);
  const TimeWarp w = pool.view(out[0]);
  Ticks acc = 0;
  bool monotone = true;
  CHECK(alloc_trap::countRtViolations([&] {
          WarpCursor a, b, k;
          Ticks prev = w.fwd(-500000, a);
          for (Ticks x = -3000; x < 6000; ++x) {
            const Ticks y = w.fwd(x, a);
            monotone = monotone && y >= prev && w.inv(y, b) <= x;
            prev = y;
            acc += w.segmentAtY(y, k).dx + (w.nextKnot(x, k) == kNoWarpKnot ? 0 : 1);
          }
        }) == 0);
  CHECK(monotone);
  CHECK(acc != 0);
  Ticks prevKnotY = w.fwd(10);
  for (const Ticks x : knotsIn(w, 10, 1510)) {  // every anchor a tick or more after the one before
    CHECK(w.fwd(x) > prevKnotY);
    prevKnotY = w.fwd(x);
  }
}

TEST_CASE("time warp (GL.3): the groove's division points inside a clip are anchors (each plays at R); markers keep "
          "priority; outside the sections nothing; crossfades agree; the per-clip bound") {
  WarpPool groove;
  const Ticks P = kPpq;
  // 16th swing in each beat: P/4 → P/3, 3P/4 → 5P/6 (the beat's 8th, P/2, stays: a knot, the slope changes there).
  const WarpCycleId cy = groove.addCycle(P, std::vector<WarpNode>{{P / 4, P / 3}, {P / 2, P / 2}, {P * 3 / 4, P * 5 / 6}});
  const TimeWarp R = groove.view(groove.addWarp(std::vector<WarpPiece>{{cy, 0, 64 * P, 0}}));
  WarpPool pool;
  std::vector<WarpRange> out;
  const std::vector<Ticks> none;

  // A clip with no markers, edges on beats (GR.13 left it unwarped): Rc == R everywhere inside it, so every 16th
  // plays at its R; knots exactly at the 16ths; slope 1 outside, then the identity.
  std::vector<ClipWarpClip> clips{{4 * P, 4 * P, 0, {}, false, none, 0, 0}};
  addClipWarps(pool, R, clips, out);
  REQUIRE(out[0].count == 1);
  {
    const TimeWarp w = pool.view(out[0]);
    for (Ticks x = 4 * P; x <= 8 * P; x += 97) CHECK(w.fwd(x) == R.fwd(x));
    std::vector<Ticks> want;
    for (Ticks k = 1; k < 16; ++k) want.push_back(4 * P + k * P / 4);
    CHECK(knotsIn(w, 4 * P, 8 * P) == want);
    CHECK(w.fwd(4 * P - 3 * P) == P);
  }

  // Markers keep priority: one P/64 after a 16th (inside 1/8 of the division, P/32) replaces that 16th; one P/8 from
  // its neighbours leaves them; each plays at R of its tick.
  const Ticks near = 5 * P + P / 4 + P / 64, far = 6 * P + P / 8;
  const std::vector<Ticks> marks{near - 4 * P, far - 4 * P};
  clips = {{4 * P, 4 * P, 0, {}, false, marks, 0, 0}};
  addClipWarps(pool, R, clips, out);
  REQUIRE(out[0].count == 1);
  {
    const TimeWarp w = pool.view(out[0]);
    const std::vector<Ticks> k = knotsIn(w, 4 * P, 8 * P);
    CHECK(std::find(k.begin(), k.end(), 5 * P + P / 4) == k.end());
    CHECK(std::find(k.begin(), k.end(), near) != k.end());
    // (`far` lies on R's line between its 16ths, so it is no knot: R plays it the same either way.)
    for (const Ticks x : {6 * P, 6 * P + P / 4}) CHECK(std::find(k.begin(), k.end(), x) != k.end());
    for (const Ticks x : {near, far, 6 * P, 6 * P + P / 4}) CHECK(w.fwd(x) == R.fwd(x));
  }

  // Outside the sections: unwarped. Across the section's end: R inside, the identity after it.
  clips = {{70 * P, 4 * P, 0, {}, false, none, 0, 0}, {62 * P, 4 * P, 0, {}, false, none, 0, 0}};
  addClipWarps(pool, R, clips, out);
  CHECK(out[0].count == 0);
  REQUIRE(out[1].count == 1);
  for (Ticks x = 62 * P; x <= 66 * P; x += 101) CHECK(pool.view(out[1]).fwd(x) == R.fwd(x));

  // Warp Off (no grid): the ends only.
  clips = {{4 * P, 4 * P, 0, {}, false, none, 0, 0, false}};
  addClipWarps(pool, R, clips, out);
  CHECK(out[0].count == 0);

  // A crossfade window over three 16ths, a marker of the left clip P/64 after the first: that 16th stays (inside a
  // window both clips keep the division points), so the clips agree over the window but the piece holding the marker.
  const Ticks b = 4 * P + P / 2, X = P;
  const std::vector<Ticks> inWin{4 * P + P / 4 + P / 64};
  clips = {{0, b, 0, {}, false, inWin, 0, 0}, {b, 4 * P, 0, {}, false, none, X, 0}};
  addClipWarps(pool, R, clips, out);
  REQUIRE(out[0].count == 1);
  REQUIRE(out[1].count == 1);
  {
    const TimeWarp l = pool.view(out[0]), r = pool.view(out[1]);
    const std::vector<Ticks> lk = knotsIn(l, 0, 6 * P);
    CHECK(std::find(lk.begin(), lk.end(), 4 * P + P / 4) != lk.end());
    for (Ticks t = 4 * P; t <= 4 * P + P / 4; t += 97) CHECK(l.fwd(t) == r.fwd(t));
    for (Ticks t = b; t <= 5 * P; t += 97) CHECK(l.fwd(t) == r.fwd(t));
    for (Ticks t = 4 * P; t <= 5 * P; t += P / 4) CHECK(r.fwd(t) == R.fwd(t));
  }

  // The bound: 64 divisions a bar (swung), a 64-bar clip = 4095 + division points, built off-thread in well under a
  // frame; a 2048-bar clip is capped at kMaxClipWarpAnchors division points and still ends at R(end).
  WarpPool fine;
  std::vector<WarpNode> nodes;
  const Ticks bar = 4 * P;
  for (Ticks k = 1; k < 64; ++k) nodes.push_back({k * bar / 64, k * bar / 64 + (k % 2 == 1 ? bar / 256 : 0)});
  const WarpCycleId fc = fine.addCycle(bar, nodes);
  const TimeWarp F = fine.view(fine.addWarp(std::vector<WarpPiece>{{fc, 0, 4096 * bar, 0}}));
  const auto t0 = std::chrono::steady_clock::now();
  clips = {{0, 64 * bar, 0, {}, false, none, 0, 0}};
  addClipWarps(pool, F, clips, out);
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  MESSAGE("64 divisions × 64 bars: " << knotsIn(pool.view(out[0]), 0, 64 * bar).size() << " knots, built in " << ms << " ms");
  CHECK(knotsIn(pool.view(out[0]), 0, 64 * bar).size() == 64 * 64 - 1);
  clips = {{0, 2048 * bar, 0, {}, false, none, 0, 0}};
  addClipWarps(pool, F, clips, out);
  const std::vector<Ticks> capped = knotsIn(pool.view(out[0]), 0, 2048 * bar);
  CHECK(capped.size() <= kMaxClipWarpAnchors);
  CHECK(capped.size() >= kMaxClipWarpAnchors / 2);  // (the straight beats between swung ones are collinear-dropped)
  CHECK(pool.view(out[0]).fwd(2048 * bar) == 2048 * bar);
}
