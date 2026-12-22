#include "pq/views/circuit/ortho.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace pq::views::circuit {

using graph::Point2;

namespace ortho_detail {
float invLen(float dx, float dy) noexcept {
  const float l = std::sqrt(dx * dx + dy * dy);
  return l > 1e-6f ? 1.0f / l : 0.0f;
}
void arcStep(float c, float s, float& x, float& y) noexcept {
  const float nx = c * x - s * y, ny = s * x + c * y;
  x = nx, y = ny;
}
}  // namespace ortho_detail

Point2 orthoVector(OrthoDir d) noexcept {
  switch (d) {
    case OrthoDir::Right: return {1.0f, 0.0f};
    case OrthoDir::Down: return {0.0f, 1.0f};
    case OrthoDir::Left: return {-1.0f, 0.0f};
    case OrthoDir::Up: return {0.0f, -1.0f};
  }
  return {1.0f, 0.0f};
}

OrthoDir orthoDirOf(float dx, float dy) noexcept {
  if (std::fabs(dx) >= std::fabs(dy)) return dx >= 0.0f ? OrthoDir::Right : OrthoDir::Left;
  return dy >= 0.0f ? OrthoDir::Down : OrthoDir::Up;
}

namespace {

// The frame in which the cable leaves to the right: canonical (x', y') = (sx · u, sy · v), (u, v) = (x, y) or, swapped,
// (y, x).
struct Frame {
  bool swap = false;
  float sx = 1.0f, sy = 1.0f;
  Point2 to(Point2 w) const noexcept { return swap ? Point2{sx * w.y, sy * w.x} : Point2{sx * w.x, sy * w.y}; }
  Point2 from(Point2 c) const noexcept { return swap ? Point2{sy * c.y, sx * c.x} : Point2{sx * c.x, sy * c.y}; }
};

struct CanonFree {
  uint8_t seg = kOrthoNone;
  bool xFree = true;  // a vertical segment in the frame (free along x')
  float pos = 0.0f, base = 0.0f, lo = 0.0f, hi = 0.0f, key = 0.0f;
};

constexpr float kBig = 1.0e9f;

}  // namespace

OrthoPath orthoPath(const OrthoEnds& e, const OrthoRoute& offsets) noexcept {
  OrthoPath out;
  const float k = std::max(e.scale, kOrthoMinScale);
  const float stub = kOrthoStub * k, minStub = kOrthoMinStub * k, clear = kOrthoClearance * k;
  Frame f;
  switch (e.da) {
    case OrthoDir::Right: break;
    case OrthoDir::Left: f.sx = -1.0f; break;
    case OrthoDir::Down: f.swap = true; break;
    case OrthoDir::Up: f.swap = true, f.sx = -1.0f; break;
  }
  Point2 db = f.to(orthoVector(e.db));
  if (db.y < -0.5f) f.sy = -1.0f, db.y = 1.0f;
  const Point2 a = f.to(e.a), b = f.to(e.b);
  auto boxOf = [&](const OrthoBox& w, Point2 at, float& y0, float& y1) {
    if (!w.valid()) {
      y0 = y1 = at.y;
      return;
    }
    const Point2 p = f.to({w.x0, w.y0}), q = f.to({w.x1, w.y1});
    y0 = std::min(p.y, q.y), y1 = std::max(p.y, q.y);
  };
  // The cable's offset for a slot in the frame (world offsets are along world axes: the frame's sign for that axis).
  auto off = [&](OrthoSlot s, bool xFree) { return offsets.off[s] * k * (xFree ? f.sx : f.sy); };
  Point2 c[kOrthoMaxPoints];
  uint32_t n = 0;
  CanonFree fr[kOrthoSlots];
  auto setFree = [&](OrthoSlot s, uint8_t seg, bool xFree, float base, float lo, float hi, float key) {
    CanonFree& x = fr[s];
    x.seg = seg, x.xFree = xFree, x.base = base, x.lo = lo, x.hi = hi, x.key = key;
    x.pos = std::clamp(base + off(s, xFree), lo, hi);
    return x.pos;
  };
  if (db.x > 0.5f) {  // entered the way it left
    // BR22.C: a target ahead, however near, is a jog (its stubs then share what there is): two blocks almost touching had
    // the feedback path looped round them for a few units of room.
    // BR22.H: so is a target whose BLOCK is ahead though the two ports, which stick out of their blocks, meet or pass
    // each other in a gap narrower than both (pushed apart by a drop, blocks end up that near): across in the gap.
    bool gap = false;
    if (e.boxA.valid() && e.boxB.valid()) {
      const Point2 p = f.to({e.boxA.x0, e.boxA.y0}), q = f.to({e.boxA.x1, e.boxA.y1}), r = f.to({e.boxB.x0, e.boxB.y0}),
                   s = f.to({e.boxB.x1, e.boxB.y1});
      gap = std::min(r.x, s.x) >= std::max(p.x, q.x);
    }
    if (const float ahead = b.x - a.x; ahead >= 0.5f * minStub || gap) {
      const float st = std::clamp(0.5f * ahead, 0.0f, minStub);
      if (std::fabs(b.y - a.y) < 1e-3f) {
        out.shape = OrthoShape::Straight;
        c[0] = a, c[1] = b, n = 2;
      } else {
        out.shape = OrthoShape::Z;
        // Bundles of Zs do not cross when, going down, the one from further down turns first (and mirrored going up).
        const float key = b.y > a.y ? -(a.y + b.y) : (a.y + b.y);
        const float xm = setFree(kOrthoMid, 1, true, 0.5f * (a.x + b.x), std::min(a.x + st, 0.5f * (a.x + b.x)),
                                 std::max(b.x - st, 0.5f * (a.x + b.x)), key);
        c[0] = a, c[1] = {xm, a.y}, c[2] = {xm, b.y}, c[3] = b, n = 4;
      }
    } else {
      out.shape = OrthoShape::S;
      float a0, a1, b0, b1;
      boxOf(e.boxA, a, a0, a1);
      boxOf(e.boxB, b, b0, b1);
      float rail;
      if (a1 + 2.0f * clear <= b0) rail = 0.5f * (a1 + b0);       // through the gap between the blocks
      else if (b1 + 2.0f * clear <= a0) rail = 0.5f * (b1 + a0);
      else {
        const float below = std::max(a1, b1) + clear, above = std::min(a0, b0) - clear;
        const float costBelow = std::fabs(below - a.y) + std::fabs(below - b.y), costAbove = std::fabs(above - a.y) + std::fabs(above - b.y);
        rail = costAbove < costBelow - 1e-3f ? above : below;
      }
      const float x1 = setFree(kOrthoFirst, 1, true, a.x + stub, a.x + minStub, kBig, 0.0f);
      const float x2 = setFree(kOrthoLast, 3, true, b.x - stub, -kBig, b.x - minStub, 0.0f);
      const float yr = setFree(kOrthoRail, 2, false, rail, -kBig, kBig, 0.0f);
      // Nested turns: the longer one further out.
      fr[kOrthoFirst].key = std::fabs(yr - a.y);
      fr[kOrthoLast].key = -std::fabs(yr - b.y);
      fr[kOrthoRail].key = (yr >= a.y ? 1.0f : -1.0f) * std::fabs(x1 - x2);
      c[0] = a, c[1] = {x1, a.y}, c[2] = {x1, yr}, c[3] = {x2, yr}, c[4] = {x2, b.y}, c[5] = b, n = 6;
    }
  } else if (db.x < -0.5f) {  // entered travelling back: out past both, round
    out.shape = OrthoShape::U;
    const float far = std::max(a.x, b.x);
    const float xu = setFree(kOrthoMid, 1, true, far + stub, far + minStub, kBig, std::fabs(b.y - a.y));
    c[0] = a, c[1] = {xu, a.y}, c[2] = {xu, b.y}, c[3] = b, n = 4;
  } else {  // entered at a right angle (travelling +y' in the frame)
    if (b.x - a.x >= minStub && b.y - a.y >= minStub) {
      out.shape = OrthoShape::L;
      c[0] = a, c[1] = {b.x, a.y}, c[2] = b, n = 3;
    } else {
      out.shape = OrthoShape::N;
      const float base1 = b.x - a.x >= 2.0f * minStub ? 0.5f * (a.x + b.x) : a.x + stub;
      const float x1 = setFree(kOrthoFirst, 1, true, base1, a.x + minStub, kBig, 0.0f);
      const float y2 = setFree(kOrthoLast, 2, false, b.y - stub, -kBig, b.y - minStub, 0.0f);
      c[0] = a, c[1] = {x1, a.y}, c[2] = {x1, y2}, c[3] = {b.x, y2}, c[4] = b, n = 5;
    }
  }
  out.n = static_cast<uint8_t>(n);
  for (uint32_t i = 0; i < n; ++i) out.p[i] = f.from(c[i]);
  out.p[0] = e.a, out.p[n - 1] = e.b;  // exact
  for (uint8_t s = 0; s < kOrthoSlots; ++s) {
    const CanonFree& x = fr[s];
    OrthoPath::Free& w = out.free[s];
    if (x.seg == kOrthoNone) continue;
    w.seg = x.seg;
    // A segment free along x' is free along world x unless the frame swaps the axes.
    w.vertical = x.xFree != f.swap;
    const float sg = x.xFree ? f.sx : f.sy;
    w.pos = sg * x.pos, w.base = sg * x.base, w.key = sg * x.key;
    w.lo = sg > 0.0f ? x.lo : -x.hi;
    w.hi = sg > 0.0f ? x.hi : -x.lo;
  }
  return out;
}

float orthoDistance(const OrthoPath& path, Point2 w, uint32_t* seg) noexcept {
  float best = std::numeric_limits<float>::max();
  for (uint32_t j = 0; j + 1 < path.n; ++j) {
    const float ex = path.p[j + 1].x - path.p[j].x, ey = path.p[j + 1].y - path.p[j].y;
    const float len2 = ex * ex + ey * ey;
    const float t = len2 > 0.0f ? std::clamp(((w.x - path.p[j].x) * ex + (w.y - path.p[j].y) * ey) / len2, 0.0f, 1.0f) : 0.0f;
    const float d = std::hypot(w.x - (path.p[j].x + ex * t), w.y - (path.p[j].y + ey * t));
    if (d < best) {
      best = d;
      if (seg != nullptr) *seg = j;
    }
  }
  return best;
}

void orthoLanes(std::span<const OrthoEnds> ends, std::span<const OrthoRoute> manual, std::vector<OrthoRoute>& lanes,
                OrthoLaneScratch& sc, uint32_t pinned, uint8_t pinnedSlot) {
  using Item = OrthoLaneScratch::Item;
  lanes.assign(ends.size(), OrthoRoute{});
  sc.items[0].clear();
  sc.items[1].clear();
  sc.pinnedGroup.clear();
  for (uint32_t i = 0; i < ends.size(); ++i) {
    const OrthoPath path = orthoPath(ends[i], i < manual.size() ? manual[i] : OrthoRoute{});
    const float pitch = (ends[i].wide ? kOrthoLaneWide : kOrthoLane) * std::max(ends[i].scale, kOrthoMinScale);
    for (uint8_t s = 0; s < kOrthoSlots; ++s) {
      const OrthoPath::Free& fr = path.free[s];
      if (fr.seg == kOrthoNone) continue;
      const Point2 p = path.p[fr.seg], q = path.p[fr.seg + 1];
      Item it;
      it.cable = i, it.slot = s, it.want = fr.pos, it.key = fr.key, it.pitch = pitch;
      it.raw = fr.base + (i < manual.size() ? manual[i].off[s] : 0.0f) * std::max(ends[i].scale, kOrthoMinScale);
      it.lo = fr.vertical ? std::min(p.y, q.y) : std::min(p.x, q.x);
      it.hi = fr.vertical ? std::max(p.y, q.y) : std::max(p.x, q.x);
      sc.items[fr.vertical ? 0 : 1].push_back(it);
    }
  }
  for (std::vector<Item>& items : sc.items) {
    const auto n = static_cast<uint32_t>(items.size());
    if (n < 2) continue;
    // Ascending by where they want to be; at the same place by their key (then the cable: deterministic).
    std::sort(items.begin(), items.end(), [](const Item& x, const Item& y) {
      if (x.want != y.want) return x.want < y.want;
      if (x.key != y.key) return x.key < y.key;
      return x.cable != y.cable ? x.cable < y.cable : x.slot < y.slot;
    });
    // Groups of conflicting segments: nearer than a lane and sharing a stretch (union-find over the sorted window).
    sc.parent.resize(n);
    std::iota(sc.parent.begin(), sc.parent.end(), 0u);
    auto find = [&](uint32_t x) {
      while (sc.parent[x] != x) x = sc.parent[x] = sc.parent[sc.parent[x]];
      return x;
    };
    bool any = false;
    for (uint32_t i = 0; i < n; ++i)
      for (uint32_t j = i + 1; j < n; ++j) {
        const float gap = 0.5f * (items[i].pitch + items[j].pitch);
        if (items[j].want - items[i].want >= gap - 0.01f) {
          if (items[j].want - items[i].want >= std::max(kOrthoLane, kOrthoLaneWide)) break;  // (sorted: none further on)
          continue;
        }
        if (items[i].cable == items[j].cable) continue;  // (a cable's own segments never push each other)
        // A common stretch (more than a touch at an end).
        const float margin = 0.25f * gap;
        if (std::min(items[i].hi, items[j].hi) - std::max(items[i].lo, items[j].lo) <= margin) continue;
        const uint32_t ri = find(i), rj = find(j);
        if (ri != rj) sc.parent[rj] = ri, any = true;
      }
    if (!any) continue;
    for (uint32_t i = 0; i < n; ++i) items[i].group = find(i);
    // Each group in order: minimum separation with the group's places pooled (their mean kept; a pinned segment kept
    // exactly). Members of a group are consecutive after a stable sort by group.
    sc.order.resize(n);
    std::iota(sc.order.begin(), sc.order.end(), 0u);
    std::stable_sort(sc.order.begin(), sc.order.end(), [&](uint32_t x, uint32_t y) { return items[x].group < items[y].group; });
    for (uint32_t g0 = 0; g0 < n;) {
      uint32_t g1 = g0 + 1;
      while (g1 < n && items[sc.order[g1]].group == items[sc.order[g0]].group) ++g1;
      if (g1 - g0 >= 2) {
        // Blocks of pooled neighbours: [first, last], the offset of each member from the block's start is the sum of
        // the gaps before it; the block's start = mean(want − offset) — or what puts its pinned member in place.
        struct Block {
          uint32_t first, last;
          double sum;       // Σ (want − offset)
          float width;      // the offset of its last member
          bool pin;
          float pinStart;   // the start that puts the pinned member in place
          float start() const { return pin ? pinStart : static_cast<float>(sum / static_cast<double>(last - first + 1)); }
        };
        std::vector<Block> blocks;  // (off the paint path: a scene build, a drag move)
        blocks.reserve(g1 - g0);
        for (uint32_t k = g0; k < g1; ++k) {
          const Item& it = items[sc.order[k]];
          Block b{k, k, static_cast<double>(it.want), 0.0f, it.cable == pinned && it.slot == pinnedSlot, it.want};
          while (!blocks.empty()) {
            Block& p = blocks.back();
            const float gap = 0.5f * (items[sc.order[p.last]].pitch + items[sc.order[b.first]].pitch);
            if (p.start() + p.width + gap <= b.start() + 0.01f) break;
            // Merge b into p: b's members sit p.width + gap further on.
            const float shift = p.width + gap;
            const auto count = static_cast<double>(b.last - b.first + 1);
            if (b.pin && !p.pin) p.pin = true, p.pinStart = b.pinStart - shift;
            p.sum += b.sum - static_cast<double>(shift) * count;
            p.width = shift + b.width;
            p.last = b.last;
            b = p;
            blocks.pop_back();
          }
          blocks.push_back(b);
        }
        for (uint32_t k = g0; k < g1; ++k)
          if (items[sc.order[k]].cable == pinned && items[sc.order[k]].slot == pinnedSlot) {
            for (uint32_t q = g0; q < g1; ++q) sc.pinnedGroup.push_back(items[sc.order[q]]);
            break;
          }
        for (const Block& b : blocks) {
          float at = b.start();
          for (uint32_t k = b.first; k <= b.last; ++k) {
            Item& it = items[sc.order[k]];
            it.at = at;
            if (k < b.last) at += 0.5f * (it.pitch + items[sc.order[k + 1]].pitch);
            const float scale = std::max(ends[it.cable].scale, kOrthoMinScale);
            lanes[it.cable].off[it.slot] = (it.at - it.raw) / scale;  // (from its unclamped place: orthoPath adds it there)
          }
        }
      }
      g0 = g1;
    }
  }
}

// ---- CB.2: flow arrows ----
namespace {
struct Stretch {
  float start = 0.0f, len = 0.0f;  // the segment's arc position and length (along the corners)
  float lo = 0.0f, hi = -1.0f;     // its straight stretch for the mark (hi < lo: none)
  float room = -1.0f;              // … how much of it is straight for the mark at all (the longest: by this)
  bool ok() const noexcept { return hi >= lo; }
};
// The path's segments' straight stretches for a mark `half` long to each side, kept `clear` (≥ half) from the corners'
// arcs where a segment has the room — else the middle of the room it has with `half`; returns the path's length.
float stretchesOf(const graph::Point2* p, uint32_t n, float corner, float half, float clear, float endMargin, Stretch* st) noexcept {
  float total = 0.0f;
  const uint32_t m = n - 1;
  for (uint32_t k = 0; k < m; ++k) {
    st[k].start = total;
    st[k].len = std::fabs(p[k + 1].x - p[k].x) + std::fabs(p[k + 1].y - p[k].y);  // (axis-aligned)
    total += st[k].len;
  }
  auto radius = [&](uint32_t a, uint32_t b, float keep) {  // what the corner between segments a and b takes of each
    const bool straightOn = (p[a].x == p[a + 1].x) == (p[b].x == p[b + 1].x) && st[a].len > 0.0f && st[b].len > 0.0f;
    return straightOn ? 0.0f : std::min({corner, 0.5f * st[a].len, 0.5f * st[b].len}) + keep;
  };
  for (uint32_t k = 0; k < m; ++k) {
    // The room it has at all (half clear), then — where that is roomy enough — the stretch kept `clear` of the arcs;
    // else the middle of the room.
    const float lo = k == 0 ? endMargin + half : radius(k - 1, k, half);
    const float hi = st[k].len - (k + 1 == m ? endMargin + half : radius(k, k + 1, half));
    st[k].room = st[k].len > 0.0f ? hi - lo : -1.0f;
    const float more = std::max(clear, half) - half;
    if (hi - lo >= 2.0f * more) st[k].lo = lo + more, st[k].hi = hi - more;
    else st[k].lo = st[k].hi = 0.5f * (lo + hi);
    if (st[k].room < 0.0f) st[k].room = -1.0f, st[k].hi = st[k].lo - 1.0f;
  }
  return total;
}
OrthoMark markOn(const graph::Point2* p, uint32_t k, const Stretch& s, float t) noexcept {
  OrthoMark m;
  const float f = s.len > 0.0f ? t / s.len : 0.0f;
  m.at = {p[k].x + (p[k + 1].x - p[k].x) * f, p[k].y + (p[k + 1].y - p[k].y) * f};
  m.seg = static_cast<uint8_t>(k);
  m.dir = orthoDirOf(p[k + 1].x - p[k].x, p[k + 1].y - p[k].y);
  return m;
}
bool straightAt(const graph::Point2* p, uint32_t n, const Stretch* st, float total, float frac, OrthoMark& out, bool* slid) noexcept {
  const uint32_t m = n - 1;
  const float d = std::clamp(frac, 0.0f, 1.0f) * total;
  uint32_t k = 0;
  while (k + 1 < m && d > st[k].start + st[k].len) ++k;
  const float t = d - st[k].start;
  if (slid != nullptr) *slid = !(st[k].ok() && t >= st[k].lo && t <= st[k].hi);
  if (st[k].ok()) {
    // On a corner's arc: the nearest straight place — on its own segment, or just past the corner on the next one
    // (equally near: the one further from the path's middle, so the two thirds of a symmetric path stay symmetric).
    const float own = std::clamp(t, st[k].lo, st[k].hi);
    const float ownArc = st[k].start + own;
    uint32_t j = k;
    float at = own;
    if (t < st[k].lo && k > 0 && st[k - 1].ok()) j = k - 1, at = st[k - 1].hi;
    else if (t > st[k].hi && k + 1 < m && st[k + 1].ok()) j = k + 1, at = st[k + 1].lo;
    if (j != k) {
      const float otherArc = st[j].start + at;
      const float d0 = std::fabs(ownArc - d), d1 = std::fabs(otherArc - d);
      const bool other = d1 < d0 - 1e-3f || (d1 <= d0 + 1e-3f && std::fabs(otherArc - 0.5f * total) > std::fabs(ownArc - 0.5f * total));
      if (!other) j = k, at = own;
    }
    out = markOn(p, j, st[j], at);
    return true;
  }
  // Its segment has no straight stretch: the middle of the longer neighbour that has one (ties: the nearer corner's).
  const bool before = k > 0 && st[k - 1].ok(), after = k + 1 < m && st[k + 1].ok();
  if (!before && !after) return false;
  const float lb = before ? st[k - 1].room : -1.0f, la = after ? st[k + 1].room : -1.0f;
  const uint32_t j = lb > la || (lb == la && t < 0.5f * st[k].len) ? k - 1 : k + 1;
  out = markOn(p, j, st[j], 0.5f * (st[j].lo + st[j].hi));
  return true;
}
}  // namespace

bool orthoStraightAt(const graph::Point2* p, uint32_t n, float frac, float corner, float half, float endMargin, OrthoMark& out,
                     bool* slid) noexcept {
  if (n < 2 || n > kOrthoMaxPoints) return false;
  Stretch st[kOrthoMaxPoints];
  const float total = stretchesOf(p, n, corner, half, half, endMargin, st);
  return straightAt(p, n, st, total, frac, out, slid);
}

OrthoArrows orthoArrows(const graph::Point2* p, uint32_t n, float corner, float arrowLen, float endMargin) noexcept {
  OrthoArrows out;
  if (n < 2 || n > kOrthoMaxPoints || arrowLen <= 0.0f) return out;
  Stretch st[kOrthoMaxPoints];
  const float total = stretchesOf(p, n, corner, 0.5f * arrowLen, kOrthoArrowClear * arrowLen, endMargin, st);
  if (total < kOrthoArrowOne * arrowLen) return out;
  auto arcOf = [&](const OrthoMark& m) {
    return st[m.seg].start + std::fabs(m.at.x - p[m.seg].x) + std::fabs(m.at.y - p[m.seg].y);
  };
  if (total >= kOrthoArrowsThree * arrowLen) {
    OrthoMark got[3];
    bool have[3] = {false, false, false}, slid[3] = {false, false, false}, keep[3] = {false, false, false};
    const float fr[3] = {1.0f / 3.0f, 0.5f, 2.0f / 3.0f};
    for (int i = 0; i < 3; ++i) {
      have[i] = straightAt(p, n, st, total, fr[i], got[i], &slid[i]);
      keep[i] = have[i] && !slid[i];  // those in their place stay
    }
    // Then those that slid (the thirds before the middle), each only clear of what is kept so far.
    for (const int i : {0, 2, 1}) {
      if (!have[i] || !slid[i]) continue;
      bool clear = true;
      for (int j = 0; j < 3; ++j)
        if (keep[j] && (got[j].seg == got[i].seg || std::fabs(arcOf(got[j]) - arcOf(got[i])) < kOrthoArrowGap * arrowLen)) clear = false;
      keep[i] = clear;
    }
    for (int i = 0; i < 3; ++i)
      if (keep[i]) out.a[out.n++] = got[i];
    if (out.n > 0) return out;
  }
  // One: the middle of the longest straight stretch.
  int best = -1;
  for (uint32_t k = 0; k + 1 < n; ++k)
    if (st[k].ok() && (best < 0 || st[k].room > st[best].room)) best = static_cast<int>(k);
  if (best >= 0) out.a[out.n++] = markOn(p, static_cast<uint32_t>(best), st[best], 0.5f * (st[best].lo + st[best].hi));
  return out;
}

}  // namespace pq::views::circuit
