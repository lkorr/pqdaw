// IS.1: the islands' outlines (pq/views/project_patch/island_outline.h).
//
// 1. connect()  members, cables and the children's parts; what no cable connects is bridged by a minimum spanning tree.
// 2. trace()    the outer boundary of the rects' union on the grid of their own coordinates (bit rows): exact, no
//               intersections computed. The rects are grown by half the gap first and the boundary moved back in by it,
//               which crosses narrower gaps straight. One loop of horizontal and vertical edges.
// 3. round()    the corners' radii where a child's round corner is the island's corner (their lines run parallel then).
// 4. roll()     per line: a ball of radius distance + smoothing rolls round the loop, from corner or edge to the next one
//               it touches. The loop's order only ever goes forward, so this ends whatever the input. The line follows
//               `distance` from what the ball touches and turns about its centre where it touches two: straight runs and
//               arcs, the skeleton.
// 5. soften()   the skeleton averaged along its own length: each point the mean of what lies within `ease` before and after
//               it, the nearer the more (a tent). The bends flow into the straight runs, the curvature has no steps.
// In doubles relative to the island's own corner: a moved island has the same line, moved.

#include "pq/views/project_patch/island_outline.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <limits>
#include <utility>

namespace pq::views::project_patch {

using graph::Point2;

namespace {

constexpr double kSame = 1.0e-3;     // coordinates closer than this are one
constexpr double kThin = 3.0;        // half a cable's thickness, at least
constexpr double kMinSide = 1.0e-2;  // a member at least this large
constexpr double kFar = 1.0e9;       // coordinates are held within this
constexpr double kEps = 1.0e-6;
constexpr double kBend = 2.2;        // `ease` at most this many times the tightest radius of the skeleton
constexpr double kLevel = 0.12;      // a run of the line that rises by less than this over its length can carry a name
constexpr double kTie = 1.0e-8;      // of two things the ball touches at once the first along the loop is taken, the other at the next step

// Directions along the loop, clockwise on screen (y down): 0 right (a top edge), 1 down, 2 left, 3 up. The outward normal
// of an edge is the direction before its own.
constexpr double kDx[4] = {1.0, 0.0, -1.0, 0.0};
constexpr double kDy[4] = {0.0, 1.0, 0.0, -1.0};

struct V2 {
  double x, y;
};
constexpr V2 operator+(V2 a, V2 b) noexcept { return {a.x + b.x, a.y + b.y}; }
constexpr V2 operator-(V2 a, V2 b) noexcept { return {a.x - b.x, a.y - b.y}; }
constexpr V2 operator*(V2 a, double k) noexcept { return {a.x * k, a.y * k}; }
constexpr double dot(V2 a, V2 b) noexcept { return a.x * b.x + a.y * b.y; }
constexpr double cross(V2 a, V2 b) noexcept { return a.x * b.y - a.y * b.x; }  // > 0: b clockwise of a
constexpr V2 turned(V2 a) noexcept { return {-a.y, a.x}; }                      // a quarter clockwise
// Rises with the clockwise turn from a to b, 0 … 1 over the first quarter (behind a: 0).
constexpr double angle(V2 a, V2 b) noexcept {
  const double s = cross(a, b), k = dot(a, b);
  return s <= 0.0 ? 0.0 : k >= 0.0 ? s / (s + k) : 1.0 - k / (s - k);
}
constexpr V2 along(int d) noexcept { return {kDx[d], kDy[d]}; }
constexpr V2 normal(int d) noexcept { return along((d + 3) & 3); }

struct Box {
  double x0, y0, x1, y1;
  std::array<double, 4> round;  // by corner: top left, top right, bottom right, bottom left
  uint32_t unit;                // the member / cable / child it is of
};

// A coordinate of a box, for the grid.
struct Coord {
  double v;
  uint32_t slot;  // box · 2 + (1: its far side)
};

struct Edge {
  double cx, cy, rho;    // the corner it starts at: centre and radius of its rounding
  double line;           // the edge's line along its outward normal
  double lo, hi;         // its ends along its direction, without the rounded corners
  double x, y;           // the corner itself
  int8_t dir;
  bool convex;           // the corner turns outward (the ball can roll round it)
  bool present;          // something of the edge is left between its corners
};

// The rect the ball is tested against before a stretch of the loop (kBlock edges with the corners they start at) is.
constexpr size_t kBlock = 8;
struct Bounds {
  double x0 = kFar * 4, y0 = kFar * 4, x1 = -kFar * 4, y1 = -kFar * 4;
  void add(double x, double y) noexcept { x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x), y1 = std::max(y1, y); }
  bool meets(const Bounds& b) const noexcept { return x0 <= b.x1 && b.x0 <= x1 && y0 <= b.y1 && b.y0 <= y1; }
};

struct Chain {
  uint32_t first;  // its top vertex in the line
  int32_t step;    // +1: runs down along the line (the right side of the fill), -1: a left side
  uint32_t at;     // the cursor: the vertex at or above the sweep
  float y0, y1;
  float x;  // at the middle of the stretch being filled (sort key)
};

bool finite(const IslandRect& r) noexcept {
  return std::isfinite(r.x0) && std::isfinite(r.y0) && std::isfinite(r.x1) && std::isfinite(r.y1);
}
IslandRect ends(const IslandCable& c) noexcept { return {c.a.x, c.a.y, c.b.x, c.b.y}; }
// x^(-1/4) to 1 %: how long a chord may be needs no more, and this is all a point costs besides its place.
double perFourthRoot(double x) noexcept {
  const double y = std::bit_cast<double>(int64_t{0x4feb0a3d70a3d800} - (std::bit_cast<int64_t>(x) >> 2));
  return y * (1.25 - 0.25 * x * y * y * y * y);
}
// How far the mean over ±w of a curve bent no tighter than radius r can lie from it: a circle's distance (w ≤ πr).
double leaves(double w, double r) noexcept {
  const double q = 0.5 * w / std::max(r, 1.0e-12), k = q > 1.0e-4 ? std::sin(q) / q : 1.0;
  return r * (1.0 - k * k);
}
double held(float v, double lo, double hi, double otherwise) noexcept {
  return std::isfinite(v) ? std::clamp(static_cast<double>(v), lo, hi) : otherwise;
}

}  // namespace

struct IslandBuilder::Scratch {
  std::vector<Box> boxes;
  std::vector<uint32_t> parent;         // union-find over units
  struct Span {
    double end, lo, hi;                 // of a box: where it ends along one axis; from where to where it goes across it
    uint32_t unit;
  };
  std::vector<Span> spans;              // the boxes in order along that axis, and where each begins
  std::vector<Coord> sorted;            // (scratch of sortCoords)
  std::vector<uint32_t> counts;
  std::vector<double> begins;
  std::vector<Coord> cx, cy;
  std::vector<uint32_t> ix, iy;         // the grid index of each slot
  std::vector<double> xs, ys;
  std::vector<uint64_t> grid;
  std::vector<Edge> loop;               // the last one repeats the first
  std::vector<Bounds> blocks;           // of the loop
  std::vector<double> near;             // Prim: distance of each box from the tree, and from which box
  std::vector<uint32_t> from, rest, fresh;  // the boxes not in it yet; those that join it now
  std::vector<uint32_t> vert;
  struct Pair {
    uint32_t l, r;                      // two sides of the loop
    size_t part;                        // the box between them
  };
  std::vector<Pair> open;
  std::vector<double> cuts;
  std::vector<Chain> chains;
  std::vector<uint32_t> active;
  std::vector<float> levels;
  std::vector<V2> bone, way;            // the skeleton of the line being made; the directions of its chords (soften())
  std::vector<double> run;              // how far along it each vertex lies
  double tight = 0.0;                   // the least radius of the loop's outward corners
  V2 origin{};
  uint32_t lost = 0;

  uint32_t find(uint32_t u) noexcept {
    while (parent[u] != u) u = parent[u] = parent[parent[u]];
    return u;
  }
  void add(double x0, double y0, double x1, double y1, uint32_t unit);
  void cable(V2 a, V2 b, double thick, double bend, uint32_t unit);
  void curve(V2 a, V2 b, double handle, double step, uint32_t unit);
  void sortSides(double g);
  void sortCoords(std::vector<Coord>& c);
  void connect(double thick, double bend);
  bool trace(double g, double ball);
  void round();
  void keepParts(double distance, IslandOutline& out);
  void roll(double distance, double smoothing, double ease, double tolerance);
  void soften(double w, double tolerance, std::vector<Point2>& out);
};

namespace {

// Writes the skeleton's vertices; one on the last is dropped.
class Pen {
public:
  // `ease` > 0: the arcs are only to be averaged: vertices as far apart as that hides, whatever the tolerance (the line keeps
  // its shape at every zoom). Every other one lies a little outside the arc, so that the turns at the vertices are 1 : 2 : 1,
  // Simpson's weights with the arc's ends: their mean is the arc's to the fourth order, and one chord more or less, as
  // something is dragged, does not show.
  Pen(std::vector<V2>& out, double tolerance, double ease) noexcept : out_(out), tol_(tolerance), ease_(ease) {}
  void point(V2 p) {
    if (!out_.empty() && std::fabs(p.x - out_.back().x) < kSame && std::fabs(p.y - out_.back().y) < kSame) return;
    out_.push_back(p);
  }
  // The points between the ends of the arc round `c` from direction `a` to `b` (under half a turn), its first end too when
  // `first`. The turn is shared out evenly.
  void arc(V2 c, double radius, V2 a, V2 b, bool first) {
    if (first) point(c + a * radius);
    if (radius < 10.0 * kSame) return;
    const double turn = turnOf(cross(a, b), dot(a, b));
    const double most = ease_ > 0.0 ? std::min(0.6, std::max(0.4 * ease_ / radius, std::sqrt(0.8 / radius))) : std::min(0.55, std::sqrt(8.0 * tol_ / radius));
    size_t n = static_cast<size_t>(std::fabs(turn) / most) + 1;
    if (ease_ > 0.0) n += n & 1;
    if (n < 2) return;
    // sin / cos of a step (≤ 0.6 rad) from their series, to 1e-9.
    const double t = turn / static_cast<double>(n), t2 = t * t;
    const double sn = t * (1.0 - t2 * (1.0 / 6.0) * (1.0 - t2 * (1.0 / 20.0) * (1.0 - t2 * (1.0 / 42.0) * (1.0 - t2 * (1.0 / 72.0)))));
    const double cs = 1.0 - t2 * 0.5 * (1.0 - t2 * (1.0 / 12.0) * (1.0 - t2 * (1.0 / 30.0) * (1.0 - t2 * (1.0 / 56.0))));
    const double odd = ease_ > 0.0 ? 1.0 + t2 * (1.0 / 6.0 + t2 * (19.0 / 648.0)) : 1.0;  // cos t + sin t · tan(2t / 3)
    V2 u = a * radius;
    for (size_t i = 1; i < n; ++i) {
      u = {u.x * cs - u.y * sn, u.x * sn + u.y * cs};
      out_.push_back((i & 1) != 0 ? c + u * odd : c + u);
    }
  }

private:
  // atan2(s, k) to 1e-5: it only shares the turn out into steps, the arc's end is given.
  static double turnOf(double s, double k) noexcept {
    const double as = std::fabs(s), ak = std::fabs(k);
    const double x = std::min(as, ak) / std::max({as, ak, 1.0e-300}), x2 = x * x;
    double a = x * (0.9998660 + x2 * (-0.3302995 + x2 * (0.1801410 + x2 * (-0.0851330 + x2 * 0.0208351))));
    if (as > ak) a = 1.5707963267948966 - a;
    if (k < 0.0) a = 3.1415926535897931 - a;
    return s < 0.0 ? -a : a;
  }

  std::vector<V2>& out_;
  double tol_, ease_;
};

}  // namespace

void IslandBuilder::Scratch::add(double x0, double y0, double x1, double y1, uint32_t unit) {
  boxes.push_back({x0, y0, x1, y1, {}, unit});
}

// A cable from a to b: one box, or three with its two bends rounded by up to `bend` on the outside. `thick` (half of it)
// counts where the cable runs straight across; the more it steps the thinner, to kThin (gradually: its ends get dragged).
void IslandBuilder::Scratch::cable(V2 a, V2 b, double thick, double bend, uint32_t unit) {
  const double dx = std::fabs(b.x - a.x), dy = std::fabs(b.y - a.y);
  // Half the thickness of its upright part, of its level ones.
  const double hx = std::max(kThin, std::min(thick - dx, 0.5 * dy)), hy = std::max(kThin, std::min(thick - dy, 0.5 * dx));
  auto box = [&](V2 p, V2 q, double x, double y) {
    add(std::min(p.x, q.x) - x, std::min(p.y, q.y) - y, std::max(p.x, q.x) + x, std::max(p.y, q.y) + y, unit);
  };
  if (dy <= 2.0 * kSame) return box(a, b, kThin, hy);
  if (dx <= 2.0 * kSame) return box(a, b, hx, kThin);
  const double m = 0.5 * (a.x + b.x), r = std::min({bend, 0.5 * dx, 0.5 * dy}), end = b.x > a.x ? hx - kThin : kThin - hx;
  const bool right = b.x > a.x, down = b.y > a.y;
  // The outer corners of the bends (top left, top right, bottom right, bottom left): away from where the cable comes and goes.
  const size_t first = right ? (down ? 1 : 2) : (down ? 0 : 3), second = right ? (down ? 3 : 0) : (down ? 2 : 1);
  box(a, {m + end, a.y}, kThin, hy);  // (as far as the upright part is wide)
  boxes.back().round[first] = r;
  box({m, a.y}, {m, b.y}, hx, hy);
  boxes.back().round[first] = boxes.back().round[second] = r;
  box({m - end, b.y}, b, kThin, hy);
  boxes.back().round[second] = r;
}

// A cable drawn as one cubic that leaves and arrives level: boxes that cover it piece by piece, each about `step` in its
// lesser extent.
void IslandBuilder::Scratch::curve(V2 a, V2 b, double handle, double step, uint32_t unit) {
  const V2 p[4] = {a, {a.x + handle, a.y}, {b.x - handle, b.y}, b};
  const double wide = std::max({p[0].x, p[1].x, p[2].x, p[3].x}) - std::min({p[0].x, p[1].x, p[2].x, p[3].x});
  const auto n = static_cast<uint32_t>(std::clamp(std::ceil(1.5 * std::min(wide, std::fabs(b.y - a.y)) / step), 1.0, 16.0));
  auto at = [&](double u, double v, double w) noexcept {  // the cubic's blossom: the control points of a piece
    auto mix = [](V2 s, V2 t, double k) noexcept { return s * (1.0 - k) + t * k; };
    const V2 q0 = mix(p[0], p[1], u), q1 = mix(p[1], p[2], u), q2 = mix(p[2], p[3], u);
    return mix(mix(q0, q1, v), mix(q1, q2, v), w);
  };
  for (uint32_t i = 0; i < n; ++i) {
    const double s = static_cast<double>(i) / n, t = static_cast<double>(i + 1) / n;
    Bounds all;
    for (const V2 c : {at(s, s, s), at(s, s, t), at(s, t, t), at(t, t, t)}) all.add(c.x, c.y);
    add(all.x0 - kThin, all.y0 - kThin, all.x1 + kThin, all.y1 + kThin, unit);
  }
}

// The boxes' sides, grown by g, in order.
void IslandBuilder::Scratch::sortSides(double g) {
  const auto n = static_cast<uint32_t>(boxes.size());
  cx.resize(2 * static_cast<size_t>(n));
  cy.resize(2 * static_cast<size_t>(n));
  for (uint32_t i = 0; i < n; ++i) {
    const Box& b = boxes[i];
    cx[2 * i] = {b.x0 - g, 2 * i}, cx[2 * i + 1] = {b.x1 + g, 2 * i + 1};
    cy[2 * i] = {b.y0 - g, 2 * i}, cy[2 * i + 1] = {b.y1 + g, 2 * i + 1};
  }
  sortCoords(cx);
  sortCoords(cy);
}

// By value, then by slot. A large island's have too many surprises for compares (40 us for a master's 860 sides): two passes
// of 11 bits over where each lies in the range, which leaves next to nothing for the insertions after them.
void IslandBuilder::Scratch::sortCoords(std::vector<Coord>& c) {
  auto before = [](const Coord& a, const Coord& b) noexcept { return a.v != b.v ? a.v < b.v : a.slot < b.slot; };
  double lo = c.empty() ? 0.0 : c[0].v, hi = lo;
  for (const Coord& e : c) lo = std::min(lo, e.v), hi = std::max(hi, e.v);
  if (c.size() < 100 || !(hi - lo > 1.0 && hi - lo < 1.0e7)) return std::sort(c.begin(), c.end(), before);
  constexpr uint32_t kBits = 11, kSlots = 1u << kBits, kMask = kSlots - 1;
  const double scale = (kSlots * static_cast<double>(kSlots) - 1.0) / (hi - lo);
  auto key = [&](const Coord& e) noexcept { return static_cast<uint32_t>((e.v - lo) * scale); };
  counts.assign(2 * size_t{kSlots}, 0);
  sorted.resize(c.size());
  uint32_t* const low = counts.data();
  uint32_t* const high = low + kSlots;
  for (const Coord& e : c) {
    const uint32_t k = key(e);
    ++low[k & kMask], ++high[k >> kBits];
  }
  for (uint32_t i = 0, a = 0, b = 0; i < kSlots; ++i) a += std::exchange(low[i], a), b += std::exchange(high[i], b);
  for (const Coord& e : c) sorted[low[key(e) & kMask]++] = e;
  for (const Coord& e : sorted) c[high[key(e) >> kBits]++] = e;
  for (size_t i = 1; i < c.size(); ++i) {
    const Coord e = c[i];
    size_t j = i;
    for (; j > 0 && before(e, c[j - 1]); --j) c[j] = c[j - 1];
    c[j] = e;
  }
}

// Whether the boxes hang together (sharing part of an edge or overlapping; a shared corner point is not enough), and cables
// for what does not: Prim over the boxes, nearest first, one per gap.
void IslandBuilder::Scratch::connect(double thick, double bend) {
  const auto n = static_cast<uint32_t>(boxes.size());
  uint32_t groups = static_cast<uint32_t>(parent.size());
  // Along the axis on which the boxes overlap less (rows of tracks: down).
  double wide = 0.0, high = 0.0;
  for (const Box& b : boxes) wide += b.x1 - b.x0, high += b.y1 - b.y0;
  const bool rows = high * (cx.back().v - cx.front().v) < wide * (cy.back().v - cy.front().v);
  spans.clear();
  begins.clear();
  for (const Coord& c : rows ? cy : cx) {
    if ((c.slot & 1) != 0) continue;
    const Box& b = boxes[c.slot >> 1];
    begins.push_back(rows ? b.y0 : b.x0);
    spans.push_back(rows ? Span{b.y1, b.x0, b.x1, b.unit} : Span{b.x1, b.y0, b.y1, b.unit});
  }
  for (uint32_t i = 0; i < n && groups > 1; ++i) {
    const Span a = spans[i];
    const auto end = static_cast<uint32_t>(std::upper_bound(begins.begin() + i + 1, begins.end(), a.end) - begins.begin());
    for (uint32_t j = i + 1; j < end; ++j) {
      const Span& b = spans[j];
      if (((b.lo <= a.hi) & (b.hi >= a.lo) & (b.unit != a.unit)) == 0) continue;
      if (std::min(a.end, b.end) - begins[j] + std::min(a.hi, b.hi) - std::max(a.lo, b.lo) <= 0.0) continue;  // a corner point only
      const uint32_t u = find(a.unit), v = find(b.unit);
      if (u != v) parent[std::max(u, v)] = std::min(u, v), --groups;
    }
  }
  if (groups < 2) return;
  near.assign(n, std::numeric_limits<double>::infinity());
  from.assign(n, 0);
  rest.clear();
  for (uint32_t i = 0; i < n; ++i) rest.push_back(i);
  uint32_t next = 0;  // a box of the group that joins the tree
  for (;;) {
    const uint32_t joined = find(boxes[next].unit);
    fresh.clear();
    std::erase_if(rest, [&](uint32_t i) {
      if (find(boxes[i].unit) != joined) return false;
      fresh.push_back(i);
      return true;
    });
    for (const uint32_t i : fresh) {
      const Box& a = boxes[i];
      for (const uint32_t j : rest) {
        const Box& b = boxes[j];
        const double gx = std::max(0.0, std::max(a.x0, b.x0) - std::min(a.x1, b.x1));
        const double gy = std::max(0.0, std::max(a.y0, b.y0) - std::min(a.y1, b.y1));
        const double d = gx * gx + gy * gy;
        if (d < near[j]) near[j] = d, from[j] = i;
      }
    }
    if (--groups == 0) break;
    uint32_t best = rest.front();
    for (const uint32_t j : rest)
      if (near[j] < near[best]) best = j;
    next = best;
    const Box a = boxes[from[best]], b = boxes[best];  // (copies: boxes are appended)
    const double x0 = std::max(a.x0, b.x0), x1 = std::min(a.x1, b.x1), y0 = std::max(a.y0, b.y0), y1 = std::min(a.y1, b.y1);
    const uint32_t unit = b.unit;
    if (y1 > y0) {  // side by side: across the gap, half way down what they share
      cable({x1, 0.5 * (y0 + y1)}, {x0, 0.5 * (y0 + y1)}, std::min(thick, 0.5 * (y1 - y0)), bend, unit);
    } else if (x1 > x0) {
      cable({0.5 * (x0 + x1), y1}, {0.5 * (x0 + x1), y0}, std::min(thick, 0.5 * (x1 - x0)), bend, unit);
    } else {  // apart both ways: from corner to corner
      const Box& l = a.x1 <= b.x0 ? a : b;
      const Box& r = a.x1 <= b.x0 ? b : a;
      const bool down = l.y1 <= r.y0;
      cable({l.x1, down ? l.y1 - kThin : l.y0 + kThin}, {r.x0, down ? r.y0 + kThin : r.y1 - kThin}, kThin, bend, unit);
    }
  }
}

// The outer boundary of the boxes' union, gaps narrower than 2g closed, as `loop`. `ball`: the main line's ball.
bool IslandBuilder::Scratch::trace(double g, double ball) {
  const auto n = static_cast<uint32_t>(boxes.size());
  auto axis = [n](const std::vector<Coord>& c, std::vector<uint32_t>& index, std::vector<double>& values) {
    index.resize(2 * static_cast<size_t>(n));
    values.clear();
    for (const Coord& k : c) {
      if (values.empty() || k.v - values.back() > kSame) values.push_back(k.v);
      index[k.slot] = static_cast<uint32_t>(values.size() - 1);
    }
  };
  axis(cx, ix, xs);
  axis(cy, iy, ys);
  const auto w = static_cast<int32_t>(xs.size()) - 1, h = static_cast<int32_t>(ys.size()) - 1;
  if (w < 1 || h < 1) return false;
  const size_t words = (static_cast<size_t>(w) + 63) / 64;
  grid.assign(words * static_cast<size_t>(h), 0);
  for (uint32_t i = 0; i < n; ++i) {
    const uint32_t a = ix[2 * i], b = ix[2 * i + 1];  // cells [a, b)
    if (a == b) continue;
    const size_t wa = a / 64, wb = (b - 1) / 64;
    const uint64_t ma = ~uint64_t{0} << (a & 63), mb = ~uint64_t{0} >> (63 - ((b - 1) & 63));
    for (uint32_t y = iy[2 * i]; y < iy[2 * i + 1]; ++y) {
      uint64_t* row = grid.data() + words * y;
      if (wa == wb) {
        row[wa] |= ma & mb;
      } else {
        row[wa] |= ma;
        for (size_t k = wa + 1; k < wb; ++k) row[k] = ~uint64_t{0};
        row[wb] |= mb;
      }
    }
  }
  auto cell = [&](int32_t x, int32_t y) noexcept {
    return x >= 0 && y >= 0 && x < w && y < h && ((grid[words * static_cast<size_t>(y) + static_cast<size_t>(x) / 64] >> (x & 63)) & 1) != 0;
  };
  // Along the cells' edges with the filled ones on the right, from the top row's first: outward corners turn right. Two
  // cells that meet at a corner only count as joined (the pocket between them stays out).
  int32_t x0 = -1;
  for (size_t k = 0; k < words && x0 < 0; ++k)
    if (grid[k] != 0) x0 = static_cast<int32_t>(k * 64) + std::countr_zero(grid[k]);
  if (x0 < 0) return false;
  loop.clear();
  int32_t x = x0, y = 0;
  int d = 0;
  auto corner = [&](int dir, bool convex) {
    Edge e{};
    e.dir = static_cast<int8_t>(dir), e.convex = convex;
    // The edge's line, moved back in by g.
    e.line = (dir & 1) != 0 ? xs[static_cast<size_t>(x)] - g * normal(dir).x : ys[static_cast<size_t>(y)] - g * normal(dir).y;
    loop.push_back(e);
  };
  corner(0, true);
  for (;;) {
    x += static_cast<int32_t>(kDx[d]), y += static_cast<int32_t>(kDy[d]);
    // The cells ahead, left (outside) and right (inside) of the way.
    const bool left = d == 0 ? cell(x, y - 1) : d == 1 ? cell(x, y) : d == 2 ? cell(x - 1, y) : cell(x - 1, y - 1);
    const bool right = d == 0 ? cell(x, y) : d == 1 ? cell(x - 1, y) : d == 2 ? cell(x - 1, y - 1) : cell(x, y - 1);
    if (left) d = (d + 3) & 3;
    else if (!right) d = (d + 1) & 3;
    else continue;
    if (x == x0 && y == 0 && d == 0) break;
    corner(d, !left);
  }
  const size_t m = loop.size();
  auto length = [&](size_t k) noexcept {  // of edge k: between the lines of its neighbours
    const Edge &a = loop[(k + m - 1) % m], &b = loop[(k + 1) % m];
    const V2 dir = along(loop[k].dir);
    return (dir.x + dir.y) * (b.line - a.line);
  };
  // A gap up to twice as wide: its floor comes up, so the line sinks in as a block is dragged away and does not drop.
  // (Nothing else can lie in there: everything is at least 2g from everything.)
  for (size_t k = 0; k < m && g > 0.0; ++k) {
    if (loop[k].convex || loop[(k + 1) % m].convex) continue;
    const double t = (length(k) - 2.0 * g) / (2.0 * g);
    if (t >= 1.0) continue;
    const double deep = std::min(length((k + m - 1) % m), length((k + 1) % m)), keep = std::max(2.0 * kSame, ball * t / (1.0 - t));
    const V2 out = normal(loop[k].dir);
    if (deep > keep) loop[k].line += (out.x + out.y) * (deep - keep);
  }
  for (size_t k = 0; k < m; ++k) {
    Edge& e = loop[k];
    const Edge& before = loop[(k + m - 1) % m];
    e.x = (e.dir & 1) != 0 ? e.line : before.line;
    e.y = (e.dir & 1) != 0 ? before.line : e.line;
  }
  return true;
}

// Each corner's radius: that of the box whose corner it is, less where the corner of another would be cut: the largest
// circle in the corner that still has a point (dx, dy) from it inside has the radius dx + dy + √(2 dx dy).
void IslandBuilder::Scratch::round() {
  const size_t m = loop.size();
  bool any = false;
  for (const Box& b : boxes)
    for (const double r : b.round) any = any || (r > 0.0 && r < IslandOutline::kInside);
  for (size_t k = 0; any && k < m; ++k) {
    Edge& e = loop[k];
    if (!e.convex) continue;
    const auto c = static_cast<size_t>(e.dir);  // the corner before a top edge is a top left one, and so on
    const double sx = c == 1 || c == 2 ? 1.0 : -1.0, sy = c >= 2 ? 1.0 : -1.0;
    double r = IslandOutline::kInside, wide = kFar, high = kFar;  // (the smallest sides of the boxes with this very corner)
    auto keep = [&](double dx, double dy, double round) noexcept {
      if (dx < -kSame || dy < -kSame || dx + dy >= r) return;
      const double px = std::max(0.0, dx), py = std::max(0.0, dy);
      r = std::min(r, round + px + py + (px > 0.0 && py > 0.0 ? std::sqrt(2.0 * px * py) : 0.0));
    };
    for (const Box& b : boxes) {
      const double dx = sx * (e.x - (sx > 0.0 ? b.x1 : b.x0)), dy = sy * (e.y - (sy > 0.0 ? b.y1 : b.y0));
      if (dx < -kSame || dy < -kSame || dx + dy >= r) continue;
      if (std::fabs(dx) < kSame && std::fabs(dy) < kSame) wide = std::min(wide, b.x1 - b.x0), high = std::min(high, b.y1 - b.y0);
      keep(dx, dy, b.round[c]);
    }
    if (r > 0.5 * IslandOutline::kInside) r = 0.0;
    // The bend of a cable is rounder than the cable is thick: the arc passes inside its inner corner. That is a pipe, as
    // long as nothing else of the boundary lies in what is cut away (the pocket between two cables): then less round.
    for (size_t j = 0; j < m && 2.0 * r > std::min(wide, high) + kSame; ++j) {
      const Edge& f = loop[j];
      const size_t by = (j + m - k) % m;
      if (by <= 2 || by + 2 >= m) continue;  // its own sides and the ledges beside them, which go on under it (below)
      const double dx = sx * (e.x - f.x), dy = sy * (e.y - f.y);
      if (!f.convex && std::fabs(dx - wide) < kSame && std::fabs(dy - high) < kSame) continue;  // the inner corner
      keep(dx, dy, 0.0);
    }
    e.rho = r;
  }
  for (size_t k = 0; k < m; ++k) {
    Edge &e = loop[k], &f = loop[(k + 1) % m];
    const V2 d = along(e.dir);
    const double len = dot(V2{f.x - e.x, f.y - e.y}, d);
    if (e.convex && f.convex && e.rho + f.rho > len) {
      const double s = len > 0.0 ? len / (e.rho + f.rho) : 0.0;
      e.rho *= s, f.rho *= s;
    }
  }
  for (size_t k = 0; k < m; ++k) {
    Edge& e = loop[k];
    const Edge &a = loop[(k + m - 1) % m], &f = loop[(k + 1) % m], &f2 = loop[(k + 2) % m];
    const V2 d = along(e.dir), n = normal(e.dir), p{e.x, e.y}, q{f.x, f.y};
    // An inner corner beside an outer one whose rounding reaches past it: the edge goes on under that corner.
    const double la = std::fabs(e.x - a.x) + std::fabs(e.y - a.y), lb = std::fabs(f2.x - f.x) + std::fabs(f2.y - f.y);
    e.lo = dot(p, d) + (e.convex ? e.rho : (a.convex && a.rho > la ? -a.rho : 0.0));
    e.hi = dot(q, d) - (f.convex ? f.rho : (f2.convex && f2.rho > lb ? -f2.rho : 0.0));
    e.present = e.hi - e.lo >= -kEps;
    const V2 c = p + along(e.dir) * e.rho - n * e.rho;
    e.cx = c.x, e.cy = c.y;
    e.line = dot(p, n);
  }
  tight = IslandOutline::kInside;
  for (const Edge& e : loop)
    if (e.convex) tight = std::min(tight, e.rho);
  loop.push_back(loop.front());
  blocks.assign((loop.size() + kBlock - 1) / kBlock, {});
  for (size_t k = 0; k < loop.size(); ++k) {
    const Edge& e = loop[k];
    Bounds& b = blocks[k / kBlock];
    const V2 d = along(e.dir), p = normal(e.dir) * e.line;
    b.add(p.x + d.x * e.lo, p.y + d.y * e.lo);
    b.add(p.x + d.x * e.hi, p.y + d.y * e.hi);
    b.add(e.cx - e.rho, e.cy - e.rho);
    b.add(e.cx + e.rho, e.cy + e.rho);
  }
}

// The loop as boxes, one for each pair of neighbouring sides while both last, grown by `distance`.
void IslandBuilder::Scratch::keepParts(double distance, IslandOutline& out) {
  const size_t m = loop.size() - 1;
  cuts.clear();
  for (size_t k = 0; k < m; ++k)
    if ((loop[k].dir & 1) == 0) cuts.push_back(loop[k].y);
  std::sort(cuts.begin(), cuts.end());
  cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
  vert.clear();
  for (size_t k = 0; k < m; ++k)
    if ((loop[k].dir & 1) != 0) vert.push_back(static_cast<uint32_t>(k));
  std::sort(vert.begin(), vert.end(), [&](uint32_t a, uint32_t b) { return loop[a].x != loop[b].x ? loop[a].x < loop[b].x : a < b; });
  // A side's corner at height y, when the side ends there and turns outward.
  auto corner = [&](uint32_t k, bool top) noexcept {
    const Edge& e = loop[(loop[k].dir == 3) == top ? k + 1 : k];
    return e.convex ? static_cast<float>(e.rho + distance) : IslandOutline::kInside;
  };
  auto top = [&](uint32_t k) noexcept { return std::min(loop[k].y, loop[k + 1].y); };
  auto bottom = [&](uint32_t k) noexcept { return std::max(loop[k].y, loop[k + 1].y); };
  // From height to height, the sides from left to right; `open`: the pairs of the stretch above with their boxes.
  open.clear();
  for (size_t i = 0; i + 1 < cuts.size(); ++i) {
    const double a = cuts[i], b = cuts[i + 1];
    uint32_t l = ~0u;
    size_t old = 0;
    const size_t above = open.size();
    for (const uint32_t k : vert) {
      if (top(k) > a || bottom(k) < b) continue;
      if (l == ~0u) {
        l = k;
        continue;
      }
      const auto y1 = static_cast<float>(origin.y + b + distance);
      const float br = bottom(k) == b ? corner(k, false) : IslandOutline::kInside, bl = bottom(l) == b ? corner(l, false) : IslandOutline::kInside;
      while (old < above && loop[open[old].l].x < loop[l].x) ++old;
      if (old < above && open[old].l == l && open[old].r == k) {
        IslandOutline::Part& p = out.parts[open[old].part];
        p.y1 = y1, p.round[2] = br, p.round[3] = bl;
        open.push_back(open[old]);
      } else {
        open.push_back({l, k, out.parts.size()});
        out.parts.push_back({static_cast<float>(origin.x + loop[l].x - distance), static_cast<float>(origin.y + a - distance),
                             static_cast<float>(origin.x + loop[k].x + distance), y1,
                             {top(l) == a ? corner(l, true) : IslandOutline::kInside, top(k) == a ? corner(k, true) : IslandOutline::kInside, br, bl}});
      }
      l = ~0u;
    }
    open.erase(open.begin(), open.begin() + static_cast<ptrdiff_t>(above));
  }
}

// The skeleton at `distance` as `bone`: closed, its last vertex on the first.
void IslandBuilder::Scratch::roll(double distance, double smoothing, double ease, double tolerance) {
  const double ball = distance + smoothing;
  const size_t last = loop.size() - 1;
  bone.clear();
  Pen pen(bone, tolerance, ease);
  const Edge& first = loop.front();
  const double middle = 0.5 * (first.lo + first.hi);
  const V2 start{middle, first.y - distance};
  pen.point(start);
  size_t i = 0;          // what the ball touches: edge i, or the corner before it
  bool onEdge = true;
  double s = first.lo;   // where along the edge
  V2 u = normal(0);      // or in which direction from the corner's centre
  // Whether a ball at `away` from a corner's centre touches its quarter (the rest of its circle lies inside the island, or
  // is another corner's).
  auto rounds = [](const Edge& f, V2 away, double far) noexcept {
    const V2 a = normal((f.dir + 3) & 3), b = normal(f.dir);
    return cross(a, away) >= -1.0e-6 * far && cross(away, b) >= -1.0e-6 * far;
  };
  // Calls `test` for the edges and corners after `i` that the ball can meet with its centre going from p to q (or anywhere
  // in the rect between them).
  auto ahead = [&](V2 p, V2 q, auto&& test) {
    Bounds way;
    way.add(p.x, p.y), way.add(q.x, q.y);
    way.x0 -= ball + kSame, way.y0 -= ball + kSame, way.x1 += ball + kSame, way.y1 += ball + kSame;
    for (size_t b = (i + 1) / kBlock; b < blocks.size(); ++b) {
      if (!blocks[b].meets(way)) continue;
      const size_t end = std::min(last + 1, (b + 1) * kBlock);
      for (size_t j = std::max(i + 1, b * kBlock); j < end; ++j) test(j, loop[j]);
    }
  };
  while (i < last || !onEdge) {
    const Edge& e = loop[i];
    size_t to = i;
    bool toEdge = false, tangent = false;
    if (onEdge) {
      const V2 d = along(e.dir), n = normal(e.dir);
      const double height = e.line + ball;  // of the ball's centre, along the normal
      const Edge& after = loop[i + 1];
      double best = std::numeric_limits<double>::infinity();
      if (after.convex) best = std::max(s, e.hi), to = i + 1, tangent = true;
      const int wall = (e.dir + 3) & 3;
      ahead(d * s + n * height, d * std::max(s, e.hi) + n * height, [&](size_t j, const Edge& f) {
        // Only a corner that faces the ball, from the side it is on.
        const int rel = (f.dir - e.dir) & 3;
        if (f.convex && (rel == 0 || rel == 3) && j != i + 1) {
          const V2 c{f.cx, f.cy};
          const double q = ball + f.rho, h = height - dot(c, n), over = q * q - h * h;
          if (over > 1.0e-8 * q * q && (rel == 0 ? h : -h) > -kSame) {
            const double at = dot(c, d) - std::sqrt(over);
            if (at >= s - kEps && at < best - kTie && rounds(f, d * at + n * height - c, q)) best = at, to = j, toEdge = false, tangent = false;
          }
        }
        if (f.dir == wall && f.present && height >= f.lo - kEps && height <= f.hi + kEps) {
          const double at = -f.line - ball;
          if (at >= s - kEps && at < best - kTie) best = at, to = j, toEdge = true, tangent = false;
        }
      });
      if (to == i) {  // nothing ahead
        ++lost, to = i + 1, toEdge = true, tangent = true;
        best = std::max(s, e.hi);
      }
      best = std::max(best, s);
      const V2 foot = d * s + n * (e.line + distance), end = d * best + n * (e.line + distance);
      if (i > 0) pen.point(foot);
      pen.point(end);
      const V2 centre = d * best + n * height;
      const Edge& f = loop[to];
      const V2 v = toEdge ? normal(f.dir) : (centre - V2{f.cx, f.cy}) * (1.0 / (ball + f.rho));
      if (!tangent) pen.arc(centre, smoothing, n * -1.0, v * -1.0, false);
      if (toEdge) s = tangent ? f.lo : std::clamp(dot(centre, along(f.dir)), f.lo, std::max(f.lo, f.hi));
      else u = tangent ? n : v;
    } else {
      const V2 c{e.cx, e.cy}, end = normal(e.dir);
      const double q = ball + e.rho, perQ = 1.0 / q;
      const V2 begin = normal((e.dir + 3) & 3);  // the normal the corner starts with; `end` is the one it ends with
      double best = std::numeric_limits<double>::infinity();
      V2 v = end;
      if (e.present) best = angle(u, end), toEdge = true, tangent = true;
      auto offer = [&](V2 w, size_t j, bool edge) noexcept {  // rolling clockwise from u, before the corner is passed
        const double turn = cross(u, w);
        if (turn < -kEps || cross(w, end) < -kEps || (turn < kEps && dot(u, w) < 0.0)) return;
        const double a = angle(u, w);
        if (a < best - kTie) best = a, v = w, to = j, toEdge = edge, tangent = false;
      };
      const int ledge = (e.dir + 3) & 3, wall = (e.dir + 2) & 3;  // an edge like the one before this corner; one across its way
      ahead(c, c + (begin + end) * q, [&](size_t j, const Edge& f) {
        if (f.convex) {
          // The centre gets from c + begin · q to c + end · q; seen from the other corner it has to come into its quarter.
          const V2 way = V2{f.cx, f.cy} - c;
          const double p = ball + f.rho, l2 = dot(way, way), up = dot(way, begin), on = dot(way, end);
          const int rel = (f.dir - e.dir) & 3;
          const bool faces = rel == 0 ? up <= q + kSame && on <= q + kSame
                             : rel == 1 ? up >= -kSame && on <= q + kSame
                             : rel == 2 ? up >= -kSame && on >= -kSame
                                        : up <= q + kSame && on >= -kSame;
          // (Not one whose circle lies within this one's or touches it from inside: round() leaves such, just covered.)
          const double inner = std::fabs(p - q) + kSame;
          if (faces && l2 < (p + q) * (p + q) && l2 > inner * inner) {
            const double per = 1.0 / std::sqrt(l2), k = (l2 + q * q - p * p) * (0.5 * per * perQ);
            if (k > -1.0 && k < 1.0) {
              const V2 w = way * (k * per) - turned(way) * (std::sqrt(1.0 - k * k) * per);
              if (rounds(f, w * q - way, p)) offer(w, j, false);
            }
          }
        }
        if ((f.dir == ledge || f.dir == wall) && f.present) {
          const V2 n = normal(f.dir), d = along(f.dir);
          const double k = (f.line + ball - dot(c, n)) * perQ;
          if (k > -1.0 && k < 1.0 - 1.0e-12) {
            const double t = std::sqrt(1.0 - k * k), at = dot(c, d) + q * t;
            if (at >= f.lo - kEps && at <= f.hi + kEps) offer(n * k + d * t, j, true);
          }
        }
      });
      if (std::isinf(best)) {  // nothing ahead, and no edge to roll onto
        ++lost;
        to = i + 1, toEdge = true, tangent = true;
        while (to < last && !loop[to].present) ++to;
      }
      pen.arc(c, distance + e.rho, u, v, true);
      const Edge& f = loop[to];
      if (tangent) {
        s = f.lo;
      } else {
        pen.point(c + v * (distance + e.rho));
        const V2 centre = c + v * q;
        const V2 w = toEdge ? normal(f.dir) : (centre - V2{f.cx, f.cy}) * (1.0 / (ball + f.rho));
        pen.arc(centre, smoothing, v * -1.0, w * -1.0, false);
        if (toEdge) s = std::clamp(dot(centre, along(f.dir)), f.lo, std::max(f.lo, f.hi));
        else u = w;
      }
    }
    i = to, onEdge = toEdge;
  }
  pen.point({loop[last].lo, start.y});
  pen.point(start);
  if (bone.size() > 1) bone.back() = start;
}

// The line x(s) is the mean of the skeleton b over [s - w, s + w], weighted (w - |t|) / w². Differentiated: x'' is
// (b(s + w) - 2 b(s) + b(s - w)) / w², and its slope the same of the skeleton's directions, which only change where one of
// the three passes a vertex. So between those places x is a cubic: one step each, and no vertex is summed over twice. A point
// is written when the chord from the last one would come to lie further than the tolerance from the curve (at most
// |x''| h² / 8). Where all three run on one chord the line is that chord, exactly.
void IslandBuilder::Scratch::soften(double w, double tolerance, std::vector<Point2>& out) {
  const size_t n = bone.size() - 1;  // chords
  // Once round from place n on, with as much of the loop again before and after as w reaches.
  if (run.size() < 3 * n + 2) run.resize(3 * n + 2), way.resize(3 * n + 2);  // (kept as long as the longest line's)
  run[n] = 0.0;
  for (size_t k = 0; k < n; ++k) {
    const V2 d = bone[k + 1] - bone[k];
    const double l = std::max(std::sqrt(dot(d, d)), 1.0e-12);
    way[n + k] = d * (1.0 / l), run[n + k + 1] = run[n + k] + l;
  }
  const double length = run[2 * n], per = 1.0 / (w * w);
  size_t behind = n, mid = n, ahead = n;  // the chords s - w, s and s + w are on
  do {
    --behind;
    run[behind] = run[behind + n] - length, way[behind] = way[behind + n];
  } while (run[behind] > -w && behind > 0);
  for (size_t k = 2 * n; k <= 3 * n; ++k) {
    run[k] = run[k - n] + length, way[k] = way[k - n];
    if (run[k] > length + w) break;
  }
  while (run[ahead + 1] <= w) ++ahead;
  // At s = 0, over the vertices in reach: x = b + Σ turn · (w - |t|)³ / 6w², and its derivatives.
  V2 x = bone[0], x1 = way[n], x2{};
  for (size_t k = behind + 1; k <= ahead; ++k) {
    const V2 turn = way[k] - way[k - 1];
    const double q = w - std::fabs(run[k]), by = k > n ? 0.5 : -0.5;
    x = x + turn * (q * q * q * per / 6.0), x1 = x1 + turn * (q * q * per * by), x2 = x2 + turn * (q * per);
  }
  auto put = [&](double px, double py) { out.push_back({static_cast<float>(origin.x + px), static_cast<float>(origin.y + py)}); };
  put(x.x, x.y);
  // (Spelled out in x and y, squares instead of roots where they do: a hot loop, several steps per vertex.)
  double px = x.x, py = x.y, ax = x1.x, ay = x1.y, bx = x2.x, by = x2.y;
  double s = 0.0, last = 0.0;       // here; the last point written
  double most = bx * bx + by * by;  // the greatest |x''|² since
  const double flat2 = 64.0 * tolerance * tolerance, longest = std::sqrt(8.0 * tolerance);
  const double* const at = run.data();
  const V2* const dir = way.data();
  while (s < length) {
    const V2 fore = dir[ahead], here = dir[mid], back = dir[behind];
    const double cx3 = (fore.x - 2.0 * here.x + back.x) * per, cy3 = (fore.y - 2.0 * here.y + back.y) * per;
    const double next = std::min(std::min(at[ahead + 1] - w, at[mid + 1]), std::min(at[behind + 1] + w, length));
    while (s < next) {
      double h = next - s;
      double ex = bx + cx3 * h, ey = by + cy3 * h;
      const double top = std::max(most, ex * ex + ey * ey), chord = (next - last) * (next - last);
      const bool far = top * chord * chord > flat2;
      if (far) {  // too far for one chord: a point on the way, or here when even this much was only just enough
        h = std::clamp(last + longest * perFourthRoot(top) - s, 0.0, h);
        ex = bx + cx3 * h, ey = by + cy3 * h;
      }
      // The cubic's next piece from its derivatives here and there (x'' is a straight line between: e is where it gets to).
      const double half = 0.5 * h, sixth = h * h * (1.0 / 6.0);
      px += ax * h + (2.0 * bx + ex) * sixth, py += ay * h + (2.0 * by + ey) * sixth;
      ax += (bx + ex) * half, ay += (by + ey) * half;
      bx = ex, by = ey;
      if (!far) {
        most = top, s = next;
        break;
      }
      s += h;
      put(px, py);
      last = s, most = bx * bx + by * by;
    }
    ahead += at[ahead + 1] - w <= s ? 1 : 0;
    mid += at[mid + 1] <= s ? 1 : 0;
    behind += at[behind + 1] + w <= s ? 1 : 0;
    if (ahead == behind) {  // on one chord: no rounding is carried on
      const V2 d = dir[mid], c = bone[mid < 2 * n ? mid - n : mid - 2 * n];
      const double t = s - at[mid];
      px = c.x + d.x * t, py = c.y + d.y * t, ax = d.x, ay = d.y, bx = by = 0.0;
    }
  }
  put(x.x, x.y);
}

IslandBuilder::IslandBuilder() : s_(std::make_unique<Scratch>()) {}
IslandBuilder::~IslandBuilder() = default;
IslandBuilder::IslandBuilder(IslandBuilder&&) noexcept = default;
IslandBuilder& IslandBuilder::operator=(IslandBuilder&&) noexcept = default;
uint32_t IslandBuilder::lostSteps() const noexcept { return s_->lost; }

void IslandBuilder::build(std::span<const IslandRect> members, std::span<const IslandCable> cables,
                          std::span<const IslandOutline* const> children, const IslandParams& params, IslandOutline& out) {
  Scratch& s = *s_;
  out.clear();
  double reach = 0.0, slack = 0.0;
  for (const IslandOutline* c : children)
    if (c != nullptr && !c->empty()) reach = std::max(reach, static_cast<double>(c->reach)), slack = std::max(slack, static_cast<double>(c->slack));
  const double pad = std::min(reach, held(params.level, 0.0, 1.0e5, 0.0));
  // The island's own corner first: everything is relative to it.
  s.origin = {kFar, kFar};
  auto corner = [&](double x, double y) noexcept {
    s.origin = {std::min(s.origin.x, std::max(-kFar, x)), std::min(s.origin.y, std::max(-kFar, y))};
  };
  for (const IslandRect& r : members)
    if (finite(r)) corner(std::min(r.x0, r.x1), std::min(r.y0, r.y1));
  for (const IslandCable& c : cables)
    if (finite(ends(c))) corner(std::min(c.a.x, c.b.x), std::min(c.a.y, c.b.y));
  double smoothing = held(params.smoothing, 0.01, 1.0e5, 40.0);
  for (const IslandOutline* c : children) {
    if (c == nullptr || c->empty()) continue;
    smoothing = std::max(smoothing, static_cast<double>(c->smoothing));
    for (const IslandOutline::Part& p : c->parts) corner(p.x0, p.y0);
  }
  s.boxes.clear();
  s.parent.clear();
  auto unit = [&] {
    s.parent.push_back(static_cast<uint32_t>(s.parent.size()));
    return s.parent.back();
  };
  auto local = [&](double x, double y) noexcept { return V2{std::clamp(x, -kFar, kFar) - s.origin.x, std::clamp(y, -kFar, kFar) - s.origin.y}; };
  // (An inner line may lie `slack` outside its skeleton, which is what the parts are of: room for that at least.)
  const double asked = held(params.distance, 0.0, 1.0e5, 28.0), distance = std::max(2.0 * slack, asked), tolerance = held(params.tolerance, 1.0e-3, 1.0e3, 0.15);
  const double thick = held(params.cable, 0.0, 1.0e4, 0.0), bend = distance + smoothing + 2.0 * kThin;
  for (const IslandRect& r : members) {
    if (!finite(r)) continue;
    V2 p = local(std::min(r.x0, r.x1), std::min(r.y0, r.y1)), q = local(std::max(r.x0, r.x1), std::max(r.y0, r.y1));
    if (q.x - p.x < kMinSide) p.x -= 0.5 * kMinSide, q.x += 0.5 * kMinSide;
    if (q.y - p.y < kMinSide) p.y -= 0.5 * kMinSide, q.y += 0.5 * kMinSide;
    s.add(p.x - pad, p.y - pad, q.x + pad, q.y + pad, unit());
    s.boxes.back().round.fill(pad + held(r.round, 0.0, 0.5 * std::min(q.x - p.x, q.y - p.y), 0.0));
  }
  for (const IslandCable& c : cables)
    if (finite(ends(c))) {
      const V2 a = local(c.a.x, c.a.y), b = local(c.b.x, c.b.y);
      const double handle = held(c.handle, 0.0, 1.0e6, 0.0);
      if (handle > 0.0) s.curve(a, b, handle, std::max(24.0, distance), unit());
      else s.cable(a, b, thick, bend, unit());
    }
  for (const IslandOutline* c : children) {
    if (c == nullptr || c->empty()) continue;
    const uint32_t u = unit();
    for (const IslandOutline::Part& p : c->parts) {
      s.add(p.x0 - s.origin.x, p.y0 - s.origin.y, p.x1 - s.origin.x, p.y1 - s.origin.y, u);
      for (size_t k = 0; k < 4; ++k) s.boxes.back().round[k] = p.round[k];
    }
  }
  if (s.boxes.empty()) return;

  const double ball = distance + smoothing;
  const double g = 0.5 * held(params.gap, 0.0, 1.0e6, 0.0);
  s.sortSides(g);
  const size_t joined = s.boxes.size();
  s.connect(thick, bend);
  if (s.boxes.size() != joined) s.sortSides(g);
  if (!s.trace(g, ball)) return;
  s.round();

  // How far the bends are eased: `ease`, less where they are too tight for it or two lines could meet. The mean moves a line
  // outward only at inner corners (radius `smoothing`), inward only at outer ones; of the room between two skeletons the
  // inner line gets up to half for its inner corners, the outer line what is left for its outer ones.
  const double wanted = held(params.ease, 0.0, 1.0e5, 0.0);
  std::array<double, IslandOutline::kMaxLines + 1> at{distance};
  uint32_t count = 1;
  for (const float o : params.outer)
    if (const double d = held(o, 0.0, 1.0e5, 0.0) + distance - asked; o > 0.0f && d > at[count - 1]) at[count++] = d;
  double below = 0.6 * (distance - slack);  // the room inside the line being made (the rest stays between it and the members)
  for (uint32_t i = 0; i < count; ++i) {
    const double tight = at[i] + s.tight, above = i + 1 < count ? at[i + 1] - at[i] : IslandOutline::kInside;
    double w = std::min(wanted, kBend * std::min(smoothing, tight));
    if (leaves(w, smoothing) > 0.5 * above) w = std::sqrt(6.0 * smoothing * above);  // (leaves(w, r) ≤ w² / 12r)
    if (leaves(w, tight) > below) w = std::sqrt(12.0 * tight * std::max(0.0, below));
    if (w < 0.1) w = 0.0;
    s.roll(at[i], smoothing, w, tolerance);
    if (w > 0.0) {
      s.soften(w, tolerance, out.points);
    } else {
      for (const V2 p : s.bone) out.points.push_back({static_cast<float>(s.origin.x + p.x), static_cast<float>(s.origin.y + p.y)});
    }
    out.starts[++out.lines] = static_cast<uint32_t>(out.points.size());
    const double outward = leaves(w, smoothing);
    if (i == 0) out.slack = static_cast<float>(outward);
    below = 0.9 * (above - outward);
  }
  auto box = [&](uint32_t i) noexcept {
    const std::span<const Point2> l = out.line(i);
    IslandRect r{l[0].x, l[0].y, l[0].x, l[0].y};
    for (const Point2 p : l) r = {std::min(r.x0, p.x), std::min(r.y0, p.y), std::max(r.x1, p.x), std::max(r.y1, p.y)};
    return r;
  };
  out.bounds = box(0), out.outerBounds = out.lines > 1 ? box(out.lines - 1) : out.bounds;
  out.findRuns();
  out.smoothing = static_cast<float>(smoothing);
  out.reach = static_cast<float>(distance + std::max(reach, pad));
  s.keepParts(distance, out);
}

// Sides that run down or up between two turns; between the heights where one starts or ends, neighbouring sides pair up
// (left, right) and the stretch is a strip of quads with a corner at every vertex of either side.
void IslandBuilder::fill(std::span<const Point2> line, IslandMesh& out) {
  Scratch& s = *s_;
  if (line.size() < 4) return;
  const auto n = static_cast<uint32_t>(line.size() - 1);  // (the last point repeats the first)
  s.chains.clear();
  s.levels.clear();
  auto way = [&](uint32_t k) noexcept {
    const float a = line[k].y, b = line[k + 1].y;
    return a < b ? 1 : a > b ? -1 : 0;
  };
  for (uint32_t k = 0; k < n;) {  // (a side the line starts in the middle of is two, one above the other)
    const int w = way(k);
    if (w == 0) {
      ++k;
      continue;
    }
    uint32_t e = k + 1;
    while (e < n && way(e) == w) ++e;
    Chain c{};
    c.first = w > 0 ? k : e, c.step = w, c.at = c.first, c.y0 = line[c.first].y, c.y1 = line[w > 0 ? e : k].y;
    s.chains.push_back(c);
    s.levels.push_back(c.y0);
    s.levels.push_back(c.y1);
    k = e;
  }
  std::sort(s.levels.begin(), s.levels.end());
  s.levels.erase(std::unique(s.levels.begin(), s.levels.end()), s.levels.end());
  std::sort(s.chains.begin(), s.chains.end(), [](const Chain& a, const Chain& b) { return a.y0 != b.y0 ? a.y0 < b.y0 : a.first < b.first; });
  auto next = [](const Chain& c) noexcept { return static_cast<uint32_t>(static_cast<int64_t>(c.at) + c.step); };
  auto at = [&](const Chain& c, float y) noexcept {  // the side's x at height y, from its cursor on
    const Point2 a = line[c.at], b = line[next(c)];
    if (y <= a.y) return a.x;
    if (y >= b.y) return b.x;
    return a.x + (b.x - a.x) * ((y - a.y) / (b.y - a.y));
  };
  auto quad = [&](uint32_t base) {
    const uint32_t q[6] = {base, base + 1, base + 3, base, base + 3, base + 2};
    out.indices.insert(out.indices.end(), q, q + 6);
  };
  s.active.clear();
  size_t started = 0;
  for (size_t i = 0; i + 1 < s.levels.size(); ++i) {
    const float a = s.levels[i], b = s.levels[i + 1], mid = a + 0.5f * (b - a);
    std::erase_if(s.active, [&](uint32_t k) { return s.chains[k].y1 <= a; });
    while (started < s.chains.size() && s.chains[started].y0 <= a) s.active.push_back(static_cast<uint32_t>(started++));
    for (const uint32_t k : s.active) {
      Chain& c = s.chains[k];
      Chain probe = c;
      while (line[next(probe)].y < mid) probe.at = next(probe);
      c.x = at(probe, mid);
      while (line[next(c)].y <= a) c.at = next(c);
    }
    std::sort(s.active.begin(), s.active.end(), [&](uint32_t p, uint32_t q) { return s.chains[p].x != s.chains[q].x ? s.chains[p].x < s.chains[q].x : p < q; });
    for (size_t k = 0; k + 1 < s.active.size(); k += 2) {
      Chain &l = s.chains[s.active[k]], &r = s.chains[s.active[k + 1]];
      auto base = static_cast<uint32_t>(out.points.size());
      out.points.push_back({at(l, a), a});
      out.points.push_back({at(r, a), a});
      for (float y = a; y < b; base += 2) {
        const Point2 pl = line[next(l)], pr = line[next(r)];
        y = std::min({pl.y, pr.y, b});
        // Two vertices a hair apart in height (both sides' corners alike) share a step.
        const float hair = y + 1.0e-3f;
        const bool stepL = pl.y <= hair && pl.y < b, stepR = pr.y <= hair && pr.y < b;
        out.points.push_back(stepL ? pl : Point2{at(l, y), y});
        out.points.push_back(stepR ? pr : Point2{at(r, y), y});
        quad(base);
        if (stepL) l.at = next(l);
        if (stepR) r.at = next(r);
      }
    }
  }
}

bool IslandOutline::contains(Point2 p) const noexcept {
  if (empty() || !(p.x >= bounds.x0 && p.x <= bounds.x1 && p.y >= bounds.y0 && p.y <= bounds.y1)) return false;
  const std::span<const Point2> l = line();
  bool in = false;
  for (size_t i = 0; i + 1 < l.size(); ++i) {
    const Point2 a = l[i], b = l[i + 1];
    if ((a.y > p.y) != (b.y > p.y) && p.x < a.x + (b.x - a.x) * ((p.y - a.y) / (b.y - a.y))) in = !in;
  }
  return in;
}

// The stretches of the main line that rise or fall by less than kLevel.
void IslandOutline::findRuns() {
  const std::span<const Point2> l = line();
  const auto n = static_cast<uint32_t>(l.size() - 1);
  auto kind = [&](uint32_t k) noexcept {  // of chord k: along the top (to the right), along the bottom, neither
    const float dx = l[k + 1].x - l[k].x, dy = std::fabs(l[k + 1].y - l[k].y);
    return dy > static_cast<float>(kLevel) * std::fabs(dx) ? 0 : dx > 0.0f ? 1 : dx < 0.0f ? 2 : 0;
  };
  auto add = [&](uint32_t from, uint32_t to, int as) {
    const float a = l[from].x, b = l[to].x;
    if (as != 0 && std::fabs(b - a) >= 1.0f) flats.push_back({std::min(a, b), std::max(a, b), 0.0f, as == 1, from, to});
  };
  for (uint32_t k = 0; k < n;) {
    const uint32_t from = k;
    const int as = kind(k);
    while (k < n && kind(k) == as) ++k;
    add(from, k, as);
  }
  if (flats.size() > 1 && flats.front().from == 0 && flats.back().to == n && flats.front().top == flats.back().top) {  // the line starts inside a run
    flats.front().x0 = std::min(flats.front().x0, flats.back().x0), flats.front().x1 = std::max(flats.front().x1, flats.back().x1);
    flats.front().from = flats.back().from;
    flats.pop_back();
  }
  for (Flat& f : flats) f.y = level(f, f.x0, f.x1);
}

// Half way between the line's highest and lowest over [x0, x1] of a run.
float IslandOutline::level(const Flat& f, float x0, float x1) const noexcept {
  const std::span<const Point2> l = line();
  const auto n = static_cast<uint32_t>(l.size() - 1);
  float lo = std::numeric_limits<float>::infinity(), hi = -lo;
  for (uint32_t k = f.from; k != f.to; k = k + 1 == n && f.to != n ? 0 : k + 1) {
    Point2 a = l[k], b = l[k + 1];
    if (a.x > b.x) std::swap(a, b);
    if (b.x < x0 || a.x > x1) continue;
    auto at = [&](float x) noexcept { return b.x > a.x ? a.y + (b.y - a.y) * std::clamp((x - a.x) / (b.x - a.x), 0.0f, 1.0f) : a.y; };
    for (const float y : {at(x0), at(x1)}) lo = std::min(lo, y), hi = std::max(hi, y);
  }
  return lo <= hi ? 0.5f * (lo + hi) : f.y;
}

IslandOutline::Flat IslandOutline::labelRun(float width, float height, std::span<const IslandRect> taken) const noexcept {
  Flat best{};
  int rank = -1;
  for (const Flat& run : flats) {
    // Its free stretches, left to right: from the end of one name in the way to the start of the next.
    for (float x = run.x0; x < run.x1;) {
      Flat f = run;
      f.x0 = x, f.y = level(run, x, std::min(run.x1, x + width));
      const float y = f.y;
      for (const IslandRect& t : taken)
        if (t.y0 < y + 0.5f * height && t.y1 > y - 0.5f * height && t.x1 > x) f.x1 = std::min(f.x1, std::max(x, t.x0));
      const float w = f.x1 - f.x0;
      const int r = w < width ? 0 : f.top ? 2 : 1;
      const bool better = r != rank ? r > rank
                          : r == 0  ? w > best.x1 - best.x0
                          : f.y != best.y ? (f.top ? f.y < best.y : f.y > best.y)
                                          : f.x0 < best.x0;
      if (better) best = f, rank = r;
      if (f.x1 >= run.x1) break;
      float end = f.x1;  // past every name that begins there
      for (const IslandRect& t : taken)
        if (t.y0 < y + 0.5f * height && t.y1 > y - 0.5f * height && t.x0 <= f.x1 && t.x1 > end) end = t.x1;
      if (!(end > x)) break;
      x = end;
    }
  }
  return best;
}

void IslandOutline::translate(float dx, float dy) noexcept {
  for (Point2& p : points) p.x += dx, p.y += dy;
  for (Flat& f : flats) f.x0 += dx, f.x1 += dx, f.y += dy;
  for (Part& p : parts) p.x0 += dx, p.x1 += dx, p.y0 += dy, p.y1 += dy;
  for (IslandRect* r : {&bounds, &outerBounds}) r->x0 += dx, r->x1 += dx, r->y0 += dy, r->y1 += dy;
}

void IslandOutline::clear() noexcept {
  points.clear();
  flats.clear();
  parts.clear();
  starts = {};
  lines = 0;
  bounds = outerBounds = {};
  smoothing = reach = slack = 0.0f;
}

}  // namespace pq::views::project_patch
