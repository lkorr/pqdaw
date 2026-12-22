#pragma once

// Orthogonal cables (CB.1, user 2026-12-08: "not-modulating wires will just be normal run-of-the-mill Max/MSP-like
// cables with right angles, no physics, and a clean easy intuitive way to shuffle and order the cabling around"): the
// path of a SIGNAL cable (audio, notes, lanes: every cable that does not end on a parameter's control; modulation
// cables keep the hanging rope of cables.h). A pure function of the cable's two ends — where they are, which way the
// port faces, the two blocks' boxes — and of its offsets: no physics, no state, nothing per frame.
//
//   ends      the cable leaves its source along `da` and arrives at its target travelling along `db` (axis directions:
//             a jack on a block's right side leaves Right, an input on its left is entered travelling Right; a port on a
//             block's top / bottom edge or an orbiting port at another angle gives the other directions).
//   shape     in the frame where it leaves to the right:
//               Straight  both ends on one line, target ahead                          a — b
//               Z         target ahead (BR22.C: by any ≥ ½ a least stub): H, V at the midpoint, H   1 free segment  (Mid)
//               S         target behind (a feedback cable): out, V, back along a RAIL  3 free segments (First, Rail, Last)
//                         past the two blocks (below or above them, whichever is the shorter way round, or through
//                         the gap between them when they leave one), V, in
//               U         the target faces the source's way (entered travelling back): out past both, V, in   (Mid)
//               L         the target is entered at a right angle and lies ahead: one corner            none
//               N         … and does not: out, V, across (a stub before the target), in             (First, Last)
//             No routing round other blocks (confirmed: simple path + manual tidying).
//   offsets   each free segment sits at its automatic place + the cable's offset for that slot (OrthoRoute: what the
//             user dragged, stored with the wire; + the lane the bundle pass gave it), along the world axis it is free
//             on (a vertical segment: x). Clamped so the first / last stub keeps kOrthoMinStub. The offsets are relative
//             to the automatic place, so they survive moving the blocks; one per slot, so a cable that turns from a Z
//             into an S and back keeps both.
//   lanes     orthoLanes(): segments of different cables that would lie on (nearly) the same line over a common stretch
//             are spread kOrthoLane apart — a minimum-separation pass over each group of conflicting segments, the
//             group's mean place kept (a segment being dragged is `pinned`: it stays under the pointer and the others
//             make room), ordered by where they want to be and, at the same place, so that they do not cross
//             needlessly (OrthoPath::Free::key). Segments already a lane apart are left alone: a bundle the user
//             arranged stays as stored.
//   scale     every length here is × `scale` (the smaller of the two blocks' scales, ≤ 1: cables between the small
//             blocks of a Math module's circuit area are routed at their size); the stored offsets too.
// World units (the canvas's). Pure functions; orthoPath allocates nothing, orthoLanes uses the caller's scratch.

#include <cstdint>
#include <span>
#include <vector>

#include "pq/graph/types.h"

namespace pq::views::circuit {

inline constexpr float kOrthoStub = 14.0f;       // an S / U / N path's automatic stub out of / into a port
inline constexpr float kOrthoMinStub = 8.0f;     // the least a first / last stub may be (clamps)
inline constexpr float kOrthoClearance = 14.0f;  // a rail's distance past the blocks
inline constexpr float kOrthoLane = 5.5f;        // between parallel segments of a bundle (centre to centre; CB.2: the thinner tube's)
inline constexpr float kOrthoLaneWide = 9.5f;    // … for a lane cable's ribbon
// MX.18: the least OrthoEnds::scale the lengths are worked out at (a guard against 0 only: a cable nested N areas deep
// has the product of N area scales, and its offsets are in its own interior's units at any depth).
inline constexpr float kOrthoMinScale = 1e-30f;
inline constexpr float kOrthoCorner = 5.0f;      // corner radius (≤ half of either segment at the corner)
inline constexpr uint32_t kOrthoMaxPoints = 6;

enum class OrthoDir : uint8_t { Right, Down, Left, Up };
enum class OrthoShape : uint8_t { Straight, Z, S, U, L, N };
// The free segments' slots (which offset moves them).
enum OrthoSlot : uint8_t { kOrthoMid, kOrthoFirst, kOrthoRail, kOrthoLast, kOrthoSlots, kOrthoNone = 0xFF };

// A cable's offsets by slot (world units ÷ scale, along the world axis the segment is free on).
struct OrthoRoute {
  float off[kOrthoSlots] = {0.0f, 0.0f, 0.0f, 0.0f};
  bool automatic() const noexcept { return off[0] == 0.0f && off[1] == 0.0f && off[2] == 0.0f && off[3] == 0.0f; }
  bool operator==(const OrthoRoute&) const = default;
};

struct OrthoBox {
  float x0 = 0.0f, y0 = 0.0f, x1 = -1.0f, y1 = -1.0f;
  bool valid() const noexcept { return x1 >= x0 && y1 >= y0; }
};

struct OrthoEnds {
  graph::Point2 a, b;
  OrthoDir da = OrthoDir::Right, db = OrthoDir::Right;
  OrthoBox boxA, boxB;  // the blocks at its ends (a rail passes them); invalid: none (the end itself)
  float scale = 1.0f;
  bool wide = false;    // a lane cable's ribbon (kOrthoLaneWide)
};

struct OrthoPath {
  graph::Point2 p[kOrthoMaxPoints];
  uint8_t n = 0;
  OrthoShape shape = OrthoShape::Straight;
  struct Free {
    uint8_t seg = kOrthoNone;  // p[seg] → p[seg + 1]; kOrthoNone: the shape has no such segment
    bool vertical = false;     // the segment is vertical (free along world x), else horizontal (free along y)
    float pos = 0.0f;          // its coordinate on the free axis now
    float base = 0.0f;         // … with no offset at all (the automatic place)
    float lo = 0.0f, hi = 0.0f;  // the clamp
    float key = 0.0f;          // the order among segments wanting the same place (ascending along the free axis)
  };
  Free free[kOrthoSlots];
  // The slot of segment k (kOrthoNone: a stub, not free).
  uint8_t slotOf(uint32_t k) const noexcept {
    for (uint8_t s = 0; s < kOrthoSlots; ++s)
      if (free[s].seg == k) return s;
    return kOrthoNone;
  }
};

// The path. `offsets`: the cable's own + its lanes (world units ÷ scale).
OrthoPath orthoPath(const OrthoEnds& e, const OrthoRoute& offsets) noexcept;

// The unit vector of a direction (y down).
graph::Point2 orthoVector(OrthoDir d) noexcept;
// The axis direction nearest (dx, dy) (ties: horizontal).
OrthoDir orthoDirOf(float dx, float dy) noexcept;

// The bundle pass: lanes[i] for cable i so that conflicting free segments sit a lane apart (see "lanes" above).
// `manual[i]`: its own offsets. `pinned` (a cable index, UINT32_MAX: none) and `pinnedSlot`: the segment being dragged
// keeps its place exactly. lanes is resized to ends.size(). O(n log n + conflicts).
struct OrthoLaneScratch {
  struct Item {
    uint32_t cable = 0;
    uint8_t slot = 0;
    float want = 0.0f, raw = 0.0f, lo = 0.0f, hi = 0.0f, key = 0.0f, pitch = 0.0f;
    uint32_t group = 0;
    float at = 0.0f;
  };
  std::vector<Item> items[2];
  std::vector<Item> pinnedGroup;  // the members of the pinned segment's group, itself included (`cable`: index into ends)
  std::vector<uint32_t> parent;
  std::vector<uint32_t> order;
};
void orthoLanes(std::span<const OrthoEnds> ends, std::span<const OrthoRoute> manual, std::vector<OrthoRoute>& lanes,
                OrthoLaneScratch& scratch, uint32_t pinned = UINT32_MAX, uint8_t pinnedSlot = kOrthoNone);

// The path's corners rounded: appends to `out` the polyline through p with each corner an arc of radius
// min(radius, half of either segment there) in `steps` chords (≥ 1; 1: a chamfer), and to `normals` (when given) each
// point's unit left normal (exact: a straight's, an arc's radial), a corner too tight to round (radius < minRadius)
// kept sharp with a mitre normal (length √2).
template <class V>
void orthoRounded(const V* p, uint32_t n, float radius, uint32_t steps, float minRadius, std::vector<V>& out, std::vector<V>* normals);

// Distance from w to the path's segments; `seg` receives the nearest segment.
float orthoDistance(const OrthoPath& path, graph::Point2 w, uint32_t* seg = nullptr) noexcept;

// CB.2 (user 2026-12-09: "the arrows always happen directly in the center which looks weird since that's the inflection
// point; there should probably be two arrows in the 1/3 and 2/3 point as well as the halfway point"): where a path's
// flow arrows sit. Any units (the canvas passes device px): `corner` the corners' radius (at each corner ≤ half of
// either segment, as orthoRounded), `arrowLen` an arrow's length, `endMargin` what the plugs cover at the two ends.
//   - an arrow sits only on a STRAIGHT stretch, and not hugging a bend: on a segment between its corners' arcs,
//     kOrthoArrowClear arrow lengths clear of them where the segment has that room (else in the middle of what room
//     it has, at least half an arrow clear; no room for that: none on that segment), and `endMargin` + an arrow clear
//     of the path's ends;
//   - a path of at least kOrthoArrowsThree arrow lengths carries three, at 1/3, 1/2 and 2/3 of its length (measured
//     along the corners); one that lands on a corner's arc slides to the nearest straight place (on its own segment
//     or just past the corner; equally near: away from the path's middle), or — its segment having no straight stretch
//     (a short jog) — to the middle of the longer neighbouring segment that has one; an arrow that had to slide goes when it would come nearer than kOrthoArrowGap arrow lengths to another, or
//     onto a segment that already carries one (that stretch already says which way);
//   - a shorter path (≥ kOrthoArrowOne arrow lengths) carries one, in the middle of its longest straight stretch;
//     shorter still: none.
inline constexpr float kOrthoArrowsThree = 30.0f, kOrthoArrowOne = 7.0f, kOrthoArrowGap = 3.0f, kOrthoArrowClear = 2.0f;
struct OrthoMark {
  graph::Point2 at;
  uint8_t seg = 0;  // p[seg] → p[seg + 1]
  OrthoDir dir = OrthoDir::Right;
};
struct OrthoArrows {
  OrthoMark a[3];  // in path order
  uint8_t n = 0;
};
OrthoArrows orthoArrows(const graph::Point2* p, uint32_t n, float corner, float arrowLen, float endMargin) noexcept;
// The place at `frac` of the path's length for a mark `half` long to each side, slid off the corners by the rule
// above (`slid` receives whether it left its place). False: the path has no straight stretch that long there.
bool orthoStraightAt(const graph::Point2* p, uint32_t n, float frac, float corner, float half, float endMargin, OrthoMark& out,
                     bool* slid = nullptr) noexcept;

// ---- implementation of the template --------------------------------------------------------------------------------
namespace ortho_detail {
float invLen(float dx, float dy) noexcept;
void arcStep(float c, float s, float& x, float& y) noexcept;
}  // namespace ortho_detail

template <class V>
void orthoRounded(const V* p, uint32_t n, float radius, uint32_t steps, float minRadius, std::vector<V>& out, std::vector<V>* normals) {
  if (n == 0) return;
  auto dirOf = [&](uint32_t k, float& dx, float& dy, float& len) {
    dx = p[k + 1].x - p[k].x, dy = p[k + 1].y - p[k].y;
    const float il = ortho_detail::invLen(dx, dy);
    len = il > 0.0f ? 1.0f / il : 0.0f;
    dx *= il, dy *= il;
  };
  auto push = [&](float x, float y, float nx, float ny) {
    V v{};
    v.x = x, v.y = y;
    out.push_back(v);
    if (normals != nullptr) {
      V m{};
      m.x = nx, m.y = ny;
      normals->push_back(m);
    }
  };
  if (n == 1) {
    push(p[0].x, p[0].y, 0.0f, -1.0f);
    return;
  }
  float pdx, pdy, plen;
  dirOf(0, pdx, pdy, plen);
  push(p[0].x, p[0].y, pdy, -pdx);
  for (uint32_t k = 1; k + 1 < n; ++k) {
    float ndx, ndy, nlen;
    dirOf(k, ndx, ndy, nlen);
    if (nlen <= 0.0f) continue;  // (a zero-length segment: no corner of its own)
    if (plen <= 0.0f) {
      pdx = ndx, pdy = ndy, plen = nlen;
      continue;
    }
    const float cross = pdx * ndy - pdy * ndx, dot = pdx * ndx + pdy * ndy;
    if (cross > -1e-4f && cross < 1e-4f && dot > 0.0f) {  // straight on
      pdx = ndx, pdy = ndy, plen = nlen;
      continue;
    }
    const float r = radius < 0.5f * plen ? (radius < 0.5f * nlen ? radius : 0.5f * nlen) : (0.5f * plen < 0.5f * nlen ? 0.5f * plen : 0.5f * nlen);
    if (r < minRadius || steps == 0 || dot < -0.5f) {  // sharp: a mitre
      push(p[k].x, p[k].y, pdy + ndy, -pdx - ndx);
    } else {
      // A right-angle arc from p[k] − r·prev to p[k] + r·next about the centre on the inside of the turn.
      const float sgn = cross > 0.0f ? 1.0f : -1.0f;  // (y down: cross > 0 turns clockwise on screen)
      const float sx = p[k].x - pdx * r, sy = p[k].y - pdy * r;
      const float cx = sx + (-pdy * sgn) * r, cy = sy + (pdx * sgn) * r;
      float vx = sx - cx, vy = sy - cy;  // the radius vector, turned by 90° / steps per step
      // cos / sin of 90° / steps for steps 1 … 8.
      static constexpr float kC[9] = {1.0f, 0.0f, 0.70710678f, 0.8660254f, 0.92387953f, 0.95105652f, 0.96592583f, 0.97492791f, 0.98078528f};
      static constexpr float kS[9] = {0.0f, 1.0f, 0.70710678f, 0.5f, 0.38268343f, 0.30901699f, 0.25881905f, 0.22252093f, 0.19509032f};
      const uint32_t st = steps > 8 ? 8 : steps;
      const float c = kC[st], s = kS[st] * sgn;
      for (uint32_t j = 0; j <= st; ++j) {
        // The left normal of the direction of travel: radial, outward on a clockwise turn (sgn > 0), inward otherwise.
        const float il = ortho_detail::invLen(vx, vy);
        push(cx + vx, cy + vy, vx * il * sgn, vy * il * sgn);
        if (j < st) ortho_detail::arcStep(c, s, vx, vy);
      }
    }
    pdx = ndx, pdy = ndy, plen = nlen;
  }
  push(p[n - 1].x, p[n - 1].y, pdy, -pdx);
}

}  // namespace pq::views::circuit
