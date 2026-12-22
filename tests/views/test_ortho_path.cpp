// CB.1 (docs/plans/CB.md; pq/views/circuit/ortho.h): the orthogonal path of a signal cable as a pure function — the
// shapes (Z ahead, S behind with its rail past the blocks, U / L / N for the other port directions), the clamps that
// keep the stubs, offsets relative to the automatic place (moving the blocks keeps them), every direction a symmetry
// of the same routine, the bundle pass (lanes: spacing, order without needless crossings, a pinned segment, stability
// of an arranged bundle), the rounded polyline with its normals, and CableSim holding orthogonal cables without ever
// stepping them.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <vector>

#include "pq/views/circuit/cables.h"
#include "pq/views/circuit/ortho.h"

using namespace pq;
using namespace pq::views::circuit;
using graph::Point2;

namespace {

bool orthogonal(const OrthoPath& p) {
  for (uint32_t i = 0; i + 1 < p.n; ++i)
    if (p.p[i].x != p.p[i + 1].x && p.p[i].y != p.p[i + 1].y) return false;
  return true;
}

OrthoEnds ends(Point2 a, Point2 b) {
  OrthoEnds e;
  e.a = a, e.b = b;
  return e;
}

OrthoRoute route(float mid, float first = 0.0f, float rail = 0.0f, float last = 0.0f) {
  OrthoRoute r;
  r.off[kOrthoMid] = mid, r.off[kOrthoFirst] = first, r.off[kOrthoRail] = rail, r.off[kOrthoLast] = last;
  return r;
}

struct P2 {
  float x = 0.0f, y = 0.0f;
};

}  // namespace

TEST_CASE("ortho: a target ahead is H–V–H with the vertical at the midpoint; on one line it is straight") {
  const OrthoPath z = orthoPath(ends({100, 50}, {300, 120}), {});
  CHECK(z.shape == OrthoShape::Z);
  REQUIRE(z.n == 4);
  CHECK(orthogonal(z));
  CHECK(z.p[0] == Point2{100, 50});
  CHECK(z.p[1] == Point2{200, 50});   // leaves horizontally
  CHECK(z.p[2] == Point2{200, 120});
  CHECK(z.p[3] == Point2{300, 120});  // arrives horizontally
  const OrthoPath::Free& mid = z.free[kOrthoMid];
  CHECK(mid.seg == 1);
  CHECK(mid.vertical);
  CHECK(mid.pos == doctest::Approx(200.0f));
  CHECK(mid.base == doctest::Approx(200.0f));
  CHECK(z.slotOf(0) == kOrthoNone);  // the stubs are not free
  CHECK(z.slotOf(1) == kOrthoMid);
  CHECK(z.slotOf(2) == kOrthoNone);
  CHECK(z.free[kOrthoRail].seg == kOrthoNone);

  const OrthoPath s = orthoPath(ends({100, 50}, {300, 50}), {});
  CHECK(s.shape == OrthoShape::Straight);
  CHECK(s.n == 2);
  for (const OrthoPath::Free& f : s.free) CHECK(f.seg == kOrthoNone);
}

TEST_CASE("ortho: the offset moves the vertical from the midpoint, clamped so both stubs keep their minimum") {
  const OrthoEnds e = ends({100, 50}, {300, 120});
  CHECK(orthoPath(e, route(30)).p[1].x == doctest::Approx(230.0f));
  CHECK(orthoPath(e, route(-30)).p[1].x == doctest::Approx(170.0f));
  const OrthoPath hi = orthoPath(e, route(500));
  CHECK(hi.p[1].x == doctest::Approx(300.0f - kOrthoMinStub));
  CHECK(hi.free[kOrthoMid].hi == doctest::Approx(300.0f - kOrthoMinStub));
  const OrthoPath lo = orthoPath(e, route(-500));
  CHECK(lo.p[1].x == doctest::Approx(100.0f + kOrthoMinStub));
  CHECK(lo.free[kOrthoMid].base == doctest::Approx(200.0f));  // the automatic place is what it was
  CHECK(orthogonal(hi));
  CHECK(orthogonal(lo));
}

TEST_CASE("ortho: the offset is relative — moving either block keeps it") {
  const OrthoRoute r = route(24);
  for (const Point2 d : {Point2{0, 0}, Point2{140, -60}, Point2{-33, 210}}) {
    const OrthoPath p = orthoPath(ends({100 + d.x, 50 + d.y}, {420 + d.x, 180 + d.y}), r);
    CHECK(p.p[1].x - p.free[kOrthoMid].base == doctest::Approx(24.0f));
    CHECK(p.p[1].x == doctest::Approx(260.0f + d.x + 24.0f));
  }
  // The target alone moves: the midpoint moves half as far, the offset from it stays.
  const OrthoPath q = orthoPath(ends({100, 50}, {520, 180}), r);
  CHECK(q.p[1].x == doctest::Approx(310.0f + 24.0f));
}

TEST_CASE("ortho: a target behind is a 5-segment feedback path — out, down, back along a rail past both blocks, up, in") {
  OrthoEnds e = ends({400, 100}, {100, 100});
  e.boxA = {300, 60, 400, 140};
  e.boxB = {100, 70, 200, 130};
  const OrthoPath p = orthoPath(e, {});
  CHECK(p.shape == OrthoShape::S);
  REQUIRE(p.n == 6);
  CHECK(orthogonal(p));
  CHECK(p.p[1] == Point2{400 + kOrthoStub, 100});                    // out to the right
  CHECK(p.p[2] == Point2{400 + kOrthoStub, 140 + kOrthoClearance});  // below the lower of the two blocks
  CHECK(p.p[3] == Point2{100 - kOrthoStub, 140 + kOrthoClearance});
  CHECK(p.p[4] == Point2{100 - kOrthoStub, 100});
  CHECK(p.p[5] == Point2{100, 100});                                  // into the input from its left
  CHECK(p.free[kOrthoFirst].seg == 1);
  CHECK(p.free[kOrthoFirst].vertical);
  CHECK(p.free[kOrthoRail].seg == 2);
  CHECK_FALSE(p.free[kOrthoRail].vertical);
  CHECK(p.free[kOrthoLast].seg == 3);
  CHECK(p.free[kOrthoMid].seg == kOrthoNone);

  // The ends near the blocks' tops: the shorter way round is above.
  OrthoEnds up = e;
  up.a.y = up.b.y = 72;
  const OrthoPath q = orthoPath(up, {});
  CHECK(q.p[2].y == doctest::Approx(60.0f - kOrthoClearance));

  // Offsets: the rail up / down, the two verticals left / right; the stubs keep their minimum.
  const OrthoPath r = orthoPath(e, route(0, 10, -40, -6));
  CHECK(r.p[1].x == doctest::Approx(400 + kOrthoStub + 10));
  CHECK(r.p[2].y == doctest::Approx(140 + kOrthoClearance - 40));
  CHECK(r.p[4].x == doctest::Approx(100 - kOrthoStub - 6));
  const OrthoPath c = orthoPath(e, route(0, -500, 0, 500));
  CHECK(c.p[1].x == doctest::Approx(400 + kOrthoMinStub));
  CHECK(c.p[4].x == doctest::Approx(100 - kOrthoMinStub));
  CHECK(orthogonal(c));

  // A loop round one block (its output into its own input) passes under it.
  OrthoEnds loop = ends({200, 100}, {100, 100});
  loop.boxA = loop.boxB = {100, 80, 200, 120};
  const OrthoPath l = orthoPath(loop, {});
  CHECK(l.shape == OrthoShape::S);
  CHECK(l.p[2].y == doctest::Approx(120.0f + kOrthoClearance));

  // Two blocks one above the other with room between: the rail runs through the gap.
  OrthoEnds gap = ends({400, 40}, {380, 300});
  gap.boxA = {300, 0, 400, 80};
  gap.boxB = {380, 260, 480, 340};
  CHECK(orthoPath(gap, {}).p[2].y == doctest::Approx(170.0f));
}

TEST_CASE("ortho: a Z turns into an S when the target is no longer ahead — each keeps its own offset") {
  const OrthoRoute r = route(12, 5, 9, -4);
  const OrthoPath z = orthoPath(ends({100, 0}, {100 + 2 * kOrthoMinStub, 60}), r);
  CHECK(z.shape == OrthoShape::Z);  // exactly two minimum stubs: the vertical has one place
  CHECK(z.p[1].x == doctest::Approx(100 + kOrthoMinStub));
  // BR22.C: nearer than two stubs but ahead, a Z still, its stubs sharing the room (it was an S: blocks almost touching had
  // the feedback path's loop round them); an S once there is no room for a jog at all.
  const OrthoPath near = orthoPath(ends({100, 0}, {100 + 2 * kOrthoMinStub - 1, 60}), r);
  CHECK(near.shape == OrthoShape::Z);
  CHECK(near.p[1].x == doctest::Approx(100 + kOrthoMinStub - 0.5f));
  CHECK(orthoPath(ends({100, 0}, {100 + 0.5f * kOrthoMinStub, 60}), r).shape == OrthoShape::Z);
  const OrthoPath s = orthoPath(ends({100, 0}, {100 + 0.5f * kOrthoMinStub - 1, 60}), r);
  CHECK(s.shape == OrthoShape::S);
  CHECK(s.p[1].x == doctest::Approx(100 + kOrthoStub + 5));
  // BR22.H: the target's block is ahead (12 units apart, a push's gap) though the ports, 8 out of their blocks, pass each
  // other: across in the gap (it was looped round the blocks); a block that is not ahead has the feedback path still.
  OrthoEnds tight = ends({100, 0}, {96, 60});
  tight.boxA = {0, -50, 92, 50};
  tight.boxB = {104, 10, 200, 110};
  const OrthoPath t = orthoPath(tight, {});
  CHECK(t.shape == OrthoShape::Z);
  CHECK(t.p[1].x == doctest::Approx(98));
  tight.b.y = 0;
  CHECK(orthoPath(tight, {}).shape == OrthoShape::Straight);
  tight.boxB = {60, 60, 200, 110};
  CHECK(orthoPath(tight, {}).shape == OrthoShape::S);
}

TEST_CASE("ortho: the other port directions are the same routine turned — a lane's tap going up, an input entered from below") {
  // Out of a lane's top edge (Up) into an input on a block's left (entered travelling Right), the block up and right:
  // one corner.
  OrthoEnds tap = ends({100, 400}, {300, 200});
  tap.da = OrthoDir::Up;
  const OrthoPath l = orthoPath(tap, {});
  CHECK(l.shape == OrthoShape::L);
  REQUIRE(l.n == 3);
  CHECK(l.p[1] == Point2{100, 200});
  CHECK(orthogonal(l));
  // … the block to the left: up, across before the input, down / up to it, in.
  tap.b = {40, 200};
  const OrthoPath n = orthoPath(tap, {});
  CHECK(n.shape == OrthoShape::N);
  REQUIRE(n.n == 5);
  CHECK(orthogonal(n));
  CHECK(n.p[1].x == doctest::Approx(100.0f));               // leaves upward
  CHECK(n.p[3].y == doctest::Approx(200.0f));               // arrives horizontally …
  CHECK(n.p[3].x == doctest::Approx(40.0f - kOrthoStub));   // … from the left
  CHECK_FALSE(n.free[kOrthoFirst].vertical);                // the first free segment is horizontal here (free along y)
  CHECK(n.free[kOrthoLast].vertical);
  // Out of a lane's left end (Left) up into a block's bottom (Up).
  OrthoEnds lane = ends({200, 300}, {120, 180});
  lane.da = OrthoDir::Left, lane.db = OrthoDir::Up;
  const OrthoPath t = orthoPath(lane, {});
  CHECK(t.shape == OrthoShape::L);
  CHECK(t.p[1] == Point2{120, 300});
  // An output on a block's right into an input on a block's RIGHT side (entered travelling Left): out past both, back.
  OrthoEnds u = ends({100, 50}, {300, 120});
  u.db = OrthoDir::Left;
  const OrthoPath up = orthoPath(u, {});
  CHECK(up.shape == OrthoShape::U);
  CHECK(up.p[1] == Point2{300 + kOrthoStub, 50});
  CHECK(up.p[2] == Point2{300 + kOrthoStub, 120});
  CHECK(up.free[kOrthoMid].lo == doctest::Approx(300 + kOrthoMinStub));
  // Mirrored left / right, the mirrored path; the offset stays along world x.
  OrthoEnds m = ends({-100, 50}, {-300, 120});
  m.da = m.db = OrthoDir::Left;
  const OrthoPath mz = orthoPath(m, route(30));
  CHECK(mz.shape == OrthoShape::Z);
  CHECK(mz.p[1].x == doctest::Approx(-200.0f + 30.0f));
  CHECK(mz.free[kOrthoMid].lo == doctest::Approx(-300.0f + kOrthoMinStub));
  CHECK(mz.free[kOrthoMid].hi == doctest::Approx(-100.0f - kOrthoMinStub));
  // Every pair of directions gives an orthogonal path with exact ends that leaves and arrives along its directions.
  for (int da = 0; da < 4; ++da)
    for (int db = 0; db < 4; ++db)
      for (const Point2 b : {Point2{180, 90}, Point2{-140, 60}, Point2{30, -200}, Point2{-90, -70}, Point2{0, 0.0f}}) {
        OrthoEnds e = ends({10, 20}, {10 + b.x, 20 + b.y});
        e.da = static_cast<OrthoDir>(da), e.db = static_cast<OrthoDir>(db);
        const OrthoPath p = orthoPath(e, route(3, -2, 5, 1));
        REQUIRE(p.n >= 2);
        CHECK(orthogonal(p));
        CHECK(p.p[0] == e.a);
        CHECK(p.p[p.n - 1] == e.b);
        if (p.shape == OrthoShape::Straight) continue;
        const Point2 va = orthoVector(e.da), vb = orthoVector(e.db);
        const Point2 d0{p.p[1].x - p.p[0].x, p.p[1].y - p.p[0].y}, d1{p.p[p.n - 1].x - p.p[p.n - 2].x, p.p[p.n - 1].y - p.p[p.n - 2].y};
        CHECK(d0.x * va.x + d0.y * va.y > 0.0f);
        CHECK(d1.x * vb.x + d1.y * vb.y > 0.0f);
      }
}

TEST_CASE("ortho: lengths follow the blocks' scale (a circuit area's small blocks)") {
  OrthoEnds e = ends({40, 10}, {10, 10});
  e.scale = 0.25f;
  const OrthoPath p = orthoPath(e, route(0, 4));
  CHECK(p.shape == OrthoShape::S);
  CHECK(p.p[1].x == doctest::Approx(40 + 0.25f * (kOrthoStub + 4)));
  CHECK(p.p[2].y == doctest::Approx(10 + 0.25f * kOrthoClearance));
}

TEST_CASE("ortho lanes: cables sharing a channel get parallel lanes a lane apart, ordered so they do not cross") {
  // Three outputs in a column into three inputs in a column, all going down: the same midpoint.
  std::vector<OrthoEnds> e = {ends({100, 0}, {300, 100}), ends({100, 40}, {300, 140}), ends({100, 80}, {300, 180})};
  std::vector<OrthoRoute> manual(3), lanes;
  OrthoLaneScratch sc;
  orthoLanes(e, manual, lanes, sc);
  REQUIRE(lanes.size() == 3);
  float x[3];
  for (int i = 0; i < 3; ++i) x[i] = orthoPath(e[static_cast<size_t>(i)], lanes[static_cast<size_t>(i)]).p[1].x;
  // Evenly spaced about the midpoint; going down, the one from further down turns first (leftmost).
  CHECK(x[2] == doctest::Approx(200.0f - kOrthoLane));
  CHECK(x[1] == doctest::Approx(200.0f));
  CHECK(x[0] == doctest::Approx(200.0f + kOrthoLane));
  // No two of the three paths cross: a vertical never meets another cable's horizontal strictly inside both.
  auto crossings = [&](const std::vector<OrthoRoute>& r) {
    int n = 0;
    for (size_t i = 0; i < e.size(); ++i)
      for (size_t j = 0; j < e.size(); ++j) {
        if (i == j) continue;
        const OrthoPath a = orthoPath(e[i], r[i]), b = orthoPath(e[j], r[j]);
        const float vx = a.p[1].x, v0 = std::min(a.p[1].y, a.p[2].y), v1 = std::max(a.p[1].y, a.p[2].y);
        for (uint32_t s = 0; s + 1 < b.n; s += 2) {  // b's horizontals
          const float hy = b.p[s].y, h0 = std::min(b.p[s].x, b.p[s + 1].x), h1 = std::max(b.p[s].x, b.p[s + 1].x);
          if (vx > h0 && vx < h1 && hy > v0 && hy < v1) ++n;
        }
      }
    return n;
  };
  CHECK(crossings(lanes) == 0);
  std::vector<OrthoRoute> reversed = lanes;
  std::swap(reversed[0], reversed[2]);
  CHECK(crossings(reversed) > 0);  // (the order matters: the other one crosses)

  // Going up, the mirrored order.
  std::vector<OrthoEnds> upE = {ends({100, 100}, {300, 0}), ends({100, 140}, {300, 40}), ends({100, 180}, {300, 80})};
  orthoLanes(upE, manual, lanes, sc);
  CHECK(orthoPath(upE[0], lanes[0]).p[1].x < orthoPath(upE[1], lanes[1]).p[1].x);
  CHECK(orthoPath(upE[1], lanes[1]).p[1].x < orthoPath(upE[2], lanes[2]).p[1].x);

  // One output fanning out to two inputs, one input fed by two outputs: lanes too, never on top of each other.
  std::vector<OrthoEnds> fan = {ends({100, 0}, {300, 60}), ends({100, 0}, {300, 140})};
  orthoLanes(fan, manual, lanes, sc);
  CHECK(std::fabs(orthoPath(fan[0], lanes[0]).p[1].x - orthoPath(fan[1], lanes[1]).p[1].x) == doctest::Approx(kOrthoLane));
  CHECK(orthoPath(fan[1], lanes[1]).p[1].x < orthoPath(fan[0], lanes[0]).p[1].x);  // the far target's turns first

  // Verticals at the same x that share no stretch are left alone.
  std::vector<OrthoEnds> apart = {ends({100, 0}, {300, 60}), ends({100, 200}, {300, 260})};
  orthoLanes(apart, manual, lanes, sc);
  CHECK(lanes[0].automatic());
  CHECK(lanes[1].automatic());

  // A lane ribbon takes a wider lane.
  std::vector<OrthoEnds> wide = {ends({100, 0}, {300, 100}), ends({100, 40}, {300, 140})};
  wide[0].wide = wide[1].wide = true;
  orthoLanes(wide, manual, lanes, sc);
  CHECK(std::fabs(orthoPath(wide[0], lanes[0]).p[1].x - orthoPath(wide[1], lanes[1]).p[1].x) == doctest::Approx(kOrthoLaneWide));

  // Feedback cables under one block: their rails are lanes too, the wider loop outside.
  std::vector<OrthoEnds> rails = {ends({400, 100}, {100, 100}), ends({400, 110}, {100, 110})};
  for (OrthoEnds& r : rails) r.boxA = {300, 60, 400, 140}, r.boxB = {100, 60, 200, 140};
  orthoLanes(rails, manual, lanes, sc);
  const OrthoPath r0 = orthoPath(rails[0], lanes[0]), r1 = orthoPath(rails[1], lanes[1]);
  CHECK(std::fabs(r0.p[2].y - r1.p[2].y) == doctest::Approx(kOrthoLane));
  CHECK(std::fabs(r0.p[1].x - r1.p[1].x) == doctest::Approx(kOrthoLane));
  CHECK(std::fabs(r0.p[4].x - r1.p[4].x) == doctest::Approx(kOrthoLane));
}

TEST_CASE("ortho lanes: a pinned (dragged) segment keeps its place and its neighbours make room; an arranged bundle is stable") {
  std::vector<OrthoEnds> e = {ends({100, 0}, {300, 100}), ends({100, 40}, {300, 140}), ends({100, 80}, {300, 180})};
  std::vector<OrthoRoute> manual(3), lanes;
  OrthoLaneScratch sc;
  auto xs = [&] {
    std::vector<float> x;
    for (size_t i = 0; i < 3; ++i) {
      OrthoRoute r = manual[i];
      for (uint8_t s = 0; s < kOrthoSlots; ++s) r.off[s] += lanes[i].off[s];
      x.push_back(orthoPath(e[i], r).p[1].x);
    }
    return x;
  };
  // Cable 0 (the rightmost lane) dragged to x = 203: it stays exactly there; cable 1 (wanting 200) and cable 2 (200)
  // sit a lane apart on its left.
  manual[0] = route(3);
  orthoLanes(e, manual, lanes, sc, 0, kOrthoMid);
  std::vector<float> x = xs();
  CHECK(x[0] == doctest::Approx(203.0f));
  CHECK(x[1] == doctest::Approx(203.0f - kOrthoLane));
  CHECK(x[2] == doctest::Approx(203.0f - 2 * kOrthoLane));
  CHECK(sc.pinnedGroup.size() == 3);
  // Dragged across both to x = 196: re-ordered — it is the leftmost now, the others shift right of it.
  manual[0] = route(-4);
  orthoLanes(e, manual, lanes, sc, 0, kOrthoMid);
  x = xs();
  CHECK(x[0] == doctest::Approx(196.0f));
  CHECK(x[2] == doctest::Approx(196.0f + kOrthoLane));
  CHECK(x[1] == doctest::Approx(196.0f + 2 * kOrthoLane));
  // Stored as drawn (every member its own offset), the pass leaves the bundle alone: nothing moves, no lanes.
  for (size_t i = 0; i < 3; ++i) manual[i] = route(x[i] - 200.0f);
  orthoLanes(e, manual, lanes, sc);
  for (size_t i = 0; i < 3; ++i) CHECK(lanes[i].automatic());
  const std::vector<float> after = xs();
  for (size_t i = 0; i < 3; ++i) CHECK(after[i] == doctest::Approx(x[i]));
  // … and still when the whole group of blocks moves (the offsets are relative).
  for (OrthoEnds& q : e) q.a.x += 77, q.b.x += 77, q.a.y -= 30, q.b.y -= 30;
  orthoLanes(e, manual, lanes, sc);
  for (size_t i = 0; i < 3; ++i) CHECK(lanes[i].automatic());
  const std::vector<float> moved = xs();
  for (size_t i = 0; i < 3; ++i) CHECK(moved[i] == doctest::Approx(x[i] + 77.0f));
  // Far from the others, a dragged segment is on its own.
  manual = {route(60), {}, {}};
  orthoLanes(e, manual, lanes, sc, 0, kOrthoMid);
  x = xs();
  CHECK(x[0] == doctest::Approx(277.0f + 60.0f));
  CHECK(std::fabs(x[1] - x[2]) == doctest::Approx(kOrthoLane));
  CHECK(0.5f * (x[1] + x[2]) == doctest::Approx(277.0f));
}

TEST_CASE("ortho: the rounded polyline — arcs of the corner radius with exact normals, a mitre where there is no room") {
  const P2 p[4] = {{0, 0}, {40, 0}, {40, 30}, {80, 30}};
  std::vector<P2> out, nrm;
  orthoRounded(p, 4, 5.0f, 4, 1.0f, out, &nrm);
  REQUIRE(out.size() == nrm.size());
  REQUIRE(out.size() == 2 + 2 * 5);  // the ends + two corners of 4 chords each
  CHECK(out.front().x == 0.0f);
  CHECK(out.back().x == 80.0f);
  // Every arc point is on its corner's circle; every normal is a unit vector at a right angle to the path there.
  for (size_t i = 1; i <= 5; ++i) CHECK(std::hypot(out[i].x - 35.0f, out[i].y - 5.0f) == doctest::Approx(5.0f));
  for (size_t i = 6; i <= 10; ++i) CHECK(std::hypot(out[i].x - 45.0f, out[i].y - 25.0f) == doctest::Approx(5.0f));
  for (const P2& n : nrm) CHECK(std::hypot(n.x, n.y) == doctest::Approx(1.0f));
  CHECK(nrm.front().y == doctest::Approx(-1.0f));  // going right: the left normal is up
  CHECK(nrm[5].x == doctest::Approx(1.0f));        // going down: to the right
  CHECK(nrm.back().y == doctest::Approx(-1.0f));
  // The normals turn steadily through a corner (no flip: the ribbon's sides stay on their sides).
  for (size_t i = 0; i + 1 < nrm.size(); ++i) CHECK(nrm[i].x * nrm[i + 1].x + nrm[i].y * nrm[i + 1].y > 0.7f);
  // A jog shorter than twice the radius: the radius shrinks to half of it (the two arcs meet, never overlap).
  const P2 q[4] = {{0, 0}, {40, 0}, {40, 4}, {80, 4}};
  out.clear(), nrm.clear();
  orthoRounded(q, 4, 5.0f, 4, 1.0f, out, &nrm);
  for (size_t i = 0; i + 1 < out.size(); ++i) CHECK(out[i + 1].x >= out[i].x - 1e-4f);
  CHECK(out[5].y == doctest::Approx(2.0f));
  // No room at all (below the minimum radius): sharp corners with mitre normals.
  const P2 t[4] = {{0, 0}, {40, 0}, {40, 1}, {80, 1}};
  out.clear(), nrm.clear();
  orthoRounded(t, 4, 5.0f, 4, 1.0f, out, &nrm);
  REQUIRE(out.size() == 4);
  CHECK(std::hypot(nrm[1].x, nrm[1].y) == doctest::Approx(std::sqrt(2.0f)));
  // A zero-length middle segment (a Z between two ports on nearly one line) makes no corner.
  const P2 z[4] = {{0, 0}, {40, 0}, {40, 0}, {80, 0}};
  out.clear(), nrm.clear();
  orthoRounded(z, 4, 5.0f, 4, 1.0f, out, &nrm);
  CHECK(out.size() == 2);
}

TEST_CASE("ortho: CableSim holds an orthogonal cable as its path — placed only when something changes, never awake, never stepped") {
  CableSim sim;
  CableSim::Spec rope{1, {0, 0}, {200, 0}};
  CableSim::Spec lead{2, {0, 100}, {200, 180}};
  lead.ortho = true;
  const CableSim::Spec specs[2] = {rope, lead};
  sim.sync(specs);
  REQUIRE(sim.size() == 2);
  CHECK_FALSE(sim.ortho(0));
  REQUIRE(sim.ortho(1));
  CHECK(sim.orthoPlaces() == 1);
  REQUIRE(sim.points(1).size() == 4);
  CHECK(sim.points(1)[1] == Point2{100, 100});
  CHECK(sim.points(1)[2] == Point2{100, 180});
  CHECK(sim.bounds(1).x0 == 0.0f);
  CHECK(sim.bounds(1).y1 == 180.0f);
  CHECK_FALSE(sim.awake());
  // The same ends and offsets again: nothing is computed.
  const uint64_t v0 = sim.version();
  CHECK_FALSE(sim.setOrtho(1, sim.orthoEnds(1), sim.orthoRoute(1)));
  sim.setEnds(1, {0, 100}, {200, 180});
  CHECK(sim.orthoPlaces() == 1);
  CHECK(sim.version() == v0);
  // Time passing steps nothing (the rope is asleep too; the orthogonal cable can never wake).
  for (int i = 0; i < 240; ++i) CHECK_FALSE(sim.advance(1.0 / 120.0));
  CHECK(sim.steps() == 0);
  CHECK(sim.orthoPlaces() == 1);
  // An end moves: the rope swings, the orthogonal cable is on its new path at once and stays asleep.
  sim.setEnds(0, {0, 0}, {200, 60});
  sim.setEnds(1, {0, 100}, {260, 180});
  CHECK(sim.awake(0));
  CHECK_FALSE(sim.awake(1));
  CHECK(sim.orthoPlaces() == 2);
  CHECK(sim.points(1)[1] == Point2{130, 100});
  CHECK(sim.previousBounds(1).x1 == 200.0f);  // (what the canvas damages)
  CHECK(sim.bounds(1).x1 == 260.0f);
  const uint64_t places = sim.orthoPlaces();
  for (int i = 0; i < 600 && sim.awake(); ++i) (void)sim.advance(1.0 / 120.0);
  CHECK_FALSE(sim.awake());
  CHECK(sim.steps() > 0);                 // the rope's
  CHECK(sim.orthoPlaces() == places);     // none of them the orthogonal cable's
  // An offset: placed once.
  OrthoRoute r;
  r.off[kOrthoMid] = -20.0f;
  CHECK(sim.setOrtho(1, sim.orthoEnds(1), r));
  CHECK(sim.points(1)[1].x == doctest::Approx(110.0f));
  CHECK(sim.orthoPlaces() == places + 1);
  // A kept connection across a sync is placed for its new ends at once; its old box is the previous one.
  CableSim::Spec again = lead;
  again.b = {300, 40};
  sim.sync({&again, 1});
  CHECK(sim.ortho(0));
  CHECK(sim.points(0)[1] == Point2{150, 100});
  CHECK(sim.previousBounds(0).y1 == 180.0f);
  CHECK_FALSE(sim.awake());
}

// ---- CB.2: flow arrows (user 2026-12-09: "there should probably be two arrows in the 1/3 and 2/3 point as well as the
// halfway point") ---------------------------------------------------------------------------------------------------

namespace {
// Every arrow of `ar` lies on a segment of p, its direction that segment's, at least `clear` from each of the path's
// corners (the corner's arc + half an arrow).
void checkOnStraights(const Point2* p, uint32_t n, const OrthoArrows& ar, float clear) {
  for (uint8_t i = 0; i < ar.n; ++i) {
    const OrthoMark& m = ar.a[i];
    REQUIRE(m.seg + 1u < n);
    const Point2 a = p[m.seg], b = p[m.seg + 1];
    CHECK(m.at.x >= std::min(a.x, b.x));
    CHECK(m.at.x <= std::max(a.x, b.x));
    CHECK(m.at.y >= std::min(a.y, b.y));
    CHECK(m.at.y <= std::max(a.y, b.y));
    CHECK(m.dir == orthoDirOf(b.x - a.x, b.y - a.y));
    for (uint32_t k = 1; k + 1 < n; ++k) CHECK(std::fabs(m.at.x - p[k].x) + std::fabs(m.at.y - p[k].y) >= clear - 1e-3f);
    if (i > 0) CHECK(m.seg >= ar.a[i - 1].seg);  // in path order
  }
}
}  // namespace

TEST_CASE("ortho arrows: a long path carries three — at 1/3, 1/2 and 2/3 of its length, pointing along it") {
  const float len = 8.0f, corner = 5.0f, margin = 10.0f;
  {
    const Point2 p[2] = {{0, 0}, {600, 0}};
    const OrthoArrows ar = orthoArrows(p, 2, corner, len, margin);
    REQUIRE(ar.n == 3);
    CHECK(ar.a[0].at.x == doctest::Approx(200.0f));
    CHECK(ar.a[1].at.x == doctest::Approx(300.0f));
    CHECK(ar.a[2].at.x == doctest::Approx(400.0f));
    for (int i = 0; i < 3; ++i) {
      CHECK(ar.a[i].at.y == 0.0f);
      CHECK(ar.a[i].dir == OrthoDir::Right);
    }
  }
  {
    // A Z whose legs differ: 1/3 on the first leg, 1/2 and 2/3 where they fall (the vertical, the last leg).
    const Point2 p[4] = {{0, 0}, {240, 0}, {240, 120}, {600, 120}};  // 240 + 120 + 360 = 720
    const OrthoArrows ar = orthoArrows(p, 4, corner, len, margin);
    REQUIRE(ar.n == 3);
    CHECK(ar.a[0].seg == 0);
    CHECK(ar.a[0].at.x == doctest::Approx(240.0f - corner - kOrthoArrowClear * len));  // 1/3 = 240: the corner itself → well off its arc
    CHECK(ar.a[1].seg == 1);
    CHECK(ar.a[1].at.y == doctest::Approx(120.0f - corner - kOrthoArrowClear * len));  // 1/2 = 360: the second corner → back onto the vertical
    CHECK(ar.a[1].dir == OrthoDir::Down);
    CHECK(ar.a[2].seg == 2);
    CHECK(ar.a[2].at.x == doctest::Approx(240.0f + 120.0f));               // 2/3 = 480: 120 along the last leg
    checkOnStraights(p, 4, ar, corner + 0.5f * len);
  }
  {
    // Leftwards and upwards: the directions follow the path.
    const Point2 p[3] = {{0, 0}, {-300, 0}, {-300, -500}};
    const OrthoArrows ar = orthoArrows(p, 3, corner, len, margin);
    REQUIRE(ar.n == 3);
    CHECK(ar.a[0].dir == OrthoDir::Left);
    CHECK(ar.a[1].dir == OrthoDir::Up);
    CHECK(ar.a[2].dir == OrthoDir::Up);
    checkOnStraights(p, 3, ar, corner + 0.5f * len);
    // An L whose halfway point is its one corner: the middle arrow would slide onto a leg that carries a third — two.
    const Point2 l[3] = {{0, 0}, {-400, 0}, {-400, -400}};
    const OrthoArrows al = orthoArrows(l, 3, corner, len, margin);
    REQUIRE(al.n == 2);
    CHECK(al.a[0].dir == OrthoDir::Left);
    CHECK(al.a[1].dir == OrthoDir::Up);
    checkOnStraights(l, 3, al, corner + 0.5f * len);
  }
}

TEST_CASE("ortho arrows: never on a corner — one that lands on an arc slides to the nearest straight place, symmetric paths stay symmetric") {
  const float len = 8.0f, corner = 5.0f, margin = 10.0f;
  // A symmetric Z: 1/3 and 2/3 land exactly on the two corners.
  const Point2 z[4] = {{0, 0}, {300, 0}, {300, 300}, {600, 300}};
  const OrthoArrows ar = orthoArrows(z, 4, corner, len, margin);
  REQUIRE(ar.n == 3);
  const float off = corner + kOrthoArrowClear * len;  // not hugging the bend: two arrow lengths off its arc
  CHECK(ar.a[0].seg == 0);
  CHECK(ar.a[0].at.x == doctest::Approx(300.0f - off));  // before the first corner
  CHECK(ar.a[1].seg == 1);
  CHECK(ar.a[1].at.y == doctest::Approx(150.0f));        // the middle of the vertical
  CHECK(ar.a[2].seg == 2);
  CHECK(ar.a[2].at.x == doctest::Approx(300.0f + off));  // after the second corner
  checkOnStraights(z, 4, ar, off);

  // A sweep of shapes (Z, feedback S, U) and sizes: every arrow on a straight stretch, clear of every corner.
  for (float w = 60.0f; w <= 700.0f; w += 37.0f)
    for (float h = 12.0f; h <= 400.0f; h += 29.0f) {
      const Point2 zz[4] = {{0, 0}, {0.4f * w, 0}, {0.4f * w, h}, {w, h}};
      checkOnStraights(zz, 4, orthoArrows(zz, 4, corner, len, margin), std::min({corner + 0.5f * len, 0.5f * h + 0.5f * len}));
      const Point2 ss[6] = {{0, 0}, {14, 0}, {14, h}, {-w, h}, {-w, 20}, {-w + 14, 20}};
      const OrthoArrows as = orthoArrows(ss, 6, corner, len, 2.0f);
      checkOnStraights(ss, 6, as, std::min({corner, 0.5f * h, 0.5f * std::fabs(h - 20.0f)}) + 0.5f * len);
      for (uint8_t i = 0; i < as.n; ++i) {  // none on the short stubs' arcs: on a stretch with room for it
        const Point2 a = ss[as.a[i].seg], b = ss[as.a[i].seg + 1];
        CHECK(std::fabs(b.x - a.x) + std::fabs(b.y - a.y) >= len);
      }
    }
}

TEST_CASE("ortho arrows: a short jog carries none itself (the middle arrow goes); a short cable carries one, a tiny one none") {
  const float len = 8.0f, corner = 5.0f, margin = 10.0f;
  {
    // H 143, V 14, H 143: the halfway point is the jog — its two arcs leave no straight stretch an arrow long; it
    // would slide onto a leg that already carries one: two arrows, symmetric.
    const Point2 p[4] = {{0, 0}, {143, 0}, {143, 14}, {286, 14}};
    const OrthoArrows ar = orthoArrows(p, 4, corner, len, margin);
    REQUIRE(ar.n == 2);
    CHECK(ar.a[0].seg == 0);
    CHECK(ar.a[0].at.x == doctest::Approx(100.0f));
    CHECK(ar.a[1].seg == 2);
    CHECK(ar.a[1].at.x == doctest::Approx(186.0f));
    // A jog with room between its arcs (20: 5 + 10 + 5) carries the middle arrow.
    const Point2 q[4] = {{0, 0}, {140, 0}, {140, 20}, {280, 20}};
    const OrthoArrows aq = orthoArrows(q, 4, corner, len, margin);
    REQUIRE(aq.n == 3);
    CHECK(aq.a[1].seg == 1);
    CHECK(aq.a[1].at.y == doctest::Approx(10.0f));
  }
  {
    // Shorter than kOrthoArrowsThree arrow lengths: one, in the middle of its longest straight stretch.
    const float total = (kOrthoArrowsThree - 1.0f) * len;
    const Point2 s[2] = {{0, 0}, {total, 0}};
    const OrthoArrows one = orthoArrows(s, 2, corner, len, margin);
    REQUIRE(one.n == 1);
    CHECK(one.a[0].at.x == doctest::Approx(0.5f * total));
    const Point2 z[4] = {{0, 0}, {30, 0}, {30, 90}, {70, 90}};  // 160 long: the vertical is the longest
    const OrthoArrows oz = orthoArrows(z, 4, corner, len, margin);
    REQUIRE(oz.n == 1);
    CHECK(oz.a[0].seg == 1);
    CHECK(oz.a[0].at.y == doctest::Approx(45.0f));
    CHECK(oz.a[0].dir == OrthoDir::Down);
    // At the threshold: three.
    const Point2 t[2] = {{0, 0}, {kOrthoArrowsThree * len, 0}};
    CHECK(orthoArrows(t, 2, corner, len, margin).n == 3);
  }
  {
    // Under kOrthoArrowOne arrow lengths: none; nor on a path whose every stretch is under an arrow long.
    const Point2 s[2] = {{0, 0}, {(kOrthoArrowOne - 0.5f) * len, 0}};
    CHECK(orthoArrows(s, 2, corner, len, margin).n == 0);
    const Point2 st[6] = {{0, 0}, {12, 0}, {12, 12}, {24, 12}, {24, 24}, {96, 24}};
    const OrthoArrows a = orthoArrows(st, 6, corner, len, 30.0f);  // (the plugs take 30 of the last leg's 72)
    CHECK(a.n <= 1);
    if (a.n == 1) CHECK(a.a[0].seg == 4);
  }
  // orthoStraightAt: a wider mark (a lane badge) by the same rule.
  {
    const Point2 p[4] = {{0, 0}, {40, 0}, {40, 200}, {300, 200}};
    OrthoMark m;
    bool slid = false;
    REQUIRE(orthoStraightAt(p, 4, 0.08f, corner, 10.0f, 4.0f, m, &slid));  // 40 of 500: the first corner
    CHECK(slid);
    CHECK(((m.seg == 0 && m.at.x <= 40.0f - corner - 10.0f) || (m.seg == 1 && m.at.y >= corner + 10.0f)));
    REQUIRE(orthoStraightAt(p, 4, 0.3f, corner, 10.0f, 4.0f, m, &slid));  // 150: on the vertical
    CHECK_FALSE(slid);
    CHECK(m.seg == 1);
    CHECK(m.at.y == doctest::Approx(110.0f));
  }
}
