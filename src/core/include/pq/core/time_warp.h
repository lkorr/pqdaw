#pragma once

// Time warp (GR.1, docs/plans/GR.md "Model"): a monotone, piecewise-linear map of ticks onto ticks, repeating per
// cycle, identity outside its spans. The RT form of a groove (pq/document/groove.h): clip grooves are applied to
// content ticks by the lowering, groove regions to song ticks by the engine's cursor.
//
// Layout. A `WarpPool` (built off the audio thread) owns one flat struct-of-arrays node pool `x[]`, `y[]` and a span
// array. A CYCLE is one table of n ≥ 3 nodes in the pool, (0, 0) … (period, period), strictly increasing in both
// x and y (every segment has slope > 0). A SPAN `[begin, end)` repeats one cycle table over whole cycles starting at
// `begin` (begin, end on cycle boundaries, end − begin a positive multiple of the period), so the map is continuous
// and identity at both span edges. A `TimeWarp` is a view of a sorted, non-overlapping run of spans over one pool:
// the engine keeps ONE pool per SequenceImage and per track a `WarpRange` into it (spans of several warps may share
// one cycle table), and makes the views once the pool is complete (views point into the pool's vectors).
//
// Exact integer maps (no floats at RT, identical at every block size). On segment k of a cycle at cycle start c:
//   fwd(x) = c + y_k + floor((x − c − x_k) · (y_{k+1} − y_k) / (x_{k+1} − x_k))
//   inv(y) = the smallest x with fwd(x) ≥ y            (as TempoMap::firstTickAtOrAfterSample)
// so R(x) ≥ t ⟺ x ≥ inv(t), fwd(inv(y)) ≥ y, inv(fwd(x)) ≤ x (equal where the segment does not compress), and
// fwd(cycle node) = its y exactly. Products stay below period² ≤ 2^62 (kMaxWarpPeriod). Positions |x| ≤ 2^61.
//
// Cost. A lookup with a `WarpCursor` (one per user: a track's playback, a curve, a display pass) checks the hinted
// segment inline (two compares) and does one integer division per call (none on slope-1 segments); a miss walks
// up to four segments forward (playback moves forward), else re-seeks: binary search over spans, one division for
// the cycle, binary search over the cycle's nodes. Lookups without a cursor always seek. Nothing at RT allocates.
//
// Compile (off-thread, may allocate): `addCycle` applies the amount, d'_k = round(s_k + amount · (d_k − s_k)),
// then forces strictly increasing ticks (≥ 1 tick per segment) with both ends pinned, and drops collinear nodes
// (exact: dropping them changes no value). `addWarp` clips every piece to the whole cycles inside its range, so a
// cycle cut by the range (a loop start / end, a clip's content end, a range that is not whole periods) is identity.
//
// Composition for display: a clip groove G (content ticks) then a region warp R (song ticks) is
// R(G(x) + shift), shift = song tick − content tick of the pass; inverse G.inv(R.inv(y) − shift).

#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include "pq/core/time.h"

namespace pq {

inline constexpr Ticks kMaxWarpPeriod = Ticks{1} << 31;  // ≈ 9684 quarters; keeps every product below 2^62
inline constexpr Ticks kNoWarpKnot = std::numeric_limits<Ticks>::max();

// One node of a cycle before compiling: written position `src` plays at `dst` (0 < src < period). Mirrors
// doc::GrooveNode.
struct WarpNode {
  Ticks src = 0;
  Ticks dst = 0;
  friend bool operator==(const WarpNode&, const WarpNode&) = default;
};

// One span (see the top): cycles of `period` from `begin`, the table pool[poolOff, poolOff + n).
struct WarpSpan {
  Ticks begin = 0, end = 0, period = 0;
  uint32_t poolOff = 0, n = 0;
};

// A lookup hint. Never makes a result wrong for the warp it was last used with, only faster; reset() it (or use a
// fresh one) when the warp it serves is replaced. One cursor serves fwd, inv and nextKnot on that warp.
struct WarpCursor {
  uint32_t span = 0;   // in: the span holding the position; else the next span (the gap before it; count: after all)
  uint32_t seg = 0;    // segment of the cycle table (in only)
  Ticks base = 0;      // x (= y) of the current cycle's start (in only)
  bool in = false;
  void reset() noexcept { *this = {}; }  // RT-safe
};

// GR.4 / GR.5: the linear piece of the map at a y (see TimeWarp::segmentAtY), for callers that evaluate the map at
// fractional ticks (automation): for y' in [y0, yEnd) the real-valued map is x(y') = x0 + (y' − y0) · dx / dy, through
// exact points (fwd(x0) = y0, fwd(x0 + dx) = y0 + dy = yEnd). Outside every span: x0 = y0 = 0, dx = dy = 1 (identity)
// and yEnd = the next span's begin (kNoWarpKnot: none).
struct WarpSegment {
  Ticks x0 = 0, y0 = 0, dx = 1, dy = 1;
  Ticks yEnd = kNoWarpKnot;
  bool identity() const noexcept { return dx == dy && x0 == y0; }  // RT-safe
};

class TimeWarp {
public:
  TimeWarp() noexcept = default;  // identity

  bool identity() const noexcept { return count_ == 0; }  // RT-safe
  std::span<const WarpSpan> spans() const noexcept { return {spans_, count_}; }  // RT-safe

  Ticks fwd(Ticks x) const noexcept;                   // RT-safe
  Ticks inv(Ticks y) const noexcept;                   // RT-safe; smallest x with fwd(x) ≥ y
  Ticks fwd(Ticks x, WarpCursor& c) const noexcept;    // RT-safe
  Ticks inv(Ticks y, WarpCursor& c) const noexcept;    // RT-safe
  // The smallest x' > x where the map's slope may change (a cycle node or a span edge), kNoWarpKnot if none.
  // fwd(knot) is exact, so a caller splitting runs in the warped space uses fwd(nextKnot(x)).
  Ticks nextKnot(Ticks x, WarpCursor& c) const noexcept;  // RT-safe
  // GR.4 / GR.5: the linear piece holding y (y ≥ its y0, y < its yEnd; see WarpSegment). Shares the cursor with fwd / inv.
  WarpSegment segmentAtY(Ticks y, WarpCursor& c) const noexcept;  // RT-safe

private:
  friend class WarpPool;
  TimeWarp(const Ticks* x, const Ticks* y, const WarpSpan* spans, uint32_t count) noexcept
      : x_(x), y_(y), spans_(spans), count_(count) {}

  template <bool Inv>
  bool hit(Ticks p, const WarpCursor& c) const noexcept;  // RT-safe
  template <bool Inv>
  void locate(Ticks p, WarpCursor& c) const noexcept;  // RT-safe; walk or seek (time_warp.cpp, instantiated there)
  template <bool Inv>
  void seek(Ticks p, WarpCursor& c) const noexcept;  // RT-safe; binary search

  const Ticks* x_ = nullptr;
  const Ticks* y_ = nullptr;
  const WarpSpan* spans_ = nullptr;
  uint32_t count_ = 0;
};

using WarpCycleId = uint32_t;
inline constexpr WarpCycleId kIdentityCycle = 0xFFFFFFFFu;

// One part of a warp: `cycle` over the whole cycles of [begin, end), cycles anchored at `origin` (origin + k·period).
struct WarpPiece {
  WarpCycleId cycle = kIdentityCycle;
  Ticks begin = 0, end = 0, origin = 0;
};
// A warp's spans in its pool.
struct WarpRange {
  uint32_t off = 0, count = 0;
};

// Off-thread builder and owner of the node pool and the spans. Not RT-safe except view().
class WarpPool {
public:
  // One cycle table from a period and its interior nodes (normalised as normalizeWarpNodes does; amount applied,
  // rounded, monotone, ends pinned). kIdentityCycle when it is the identity (period < 2, no nodes, amount 0, …).
  WarpCycleId addCycle(Ticks period, std::span<const WarpNode> nodes, double amount = 1.0);
  // One warp from pieces of any cycles (a track's song region parts plus its own region, …): each piece clipped to
  // its whole cycles; identity pieces and empty clips add nothing. Pieces must not overlap once clipped (one that
  // does is dropped); any order.
  WarpRange addWarp(std::span<const WarpPiece> pieces);
  // The warp of a range; valid until the pool is changed or destroyed. RT-safe.
  TimeWarp view(WarpRange r) const noexcept {
    return r.count == 0 ? TimeWarp{} : TimeWarp{x_.data(), y_.data(), spans_.data() + r.off, r.count};
  }
  Ticks cyclePeriod(WarpCycleId id) const noexcept;  // 0 for kIdentityCycle
  // GR.4: spans added so far (a WarpRange is valid iff off + count ≤ spanCount()).
  uint32_t spanCount() const noexcept { return static_cast<uint32_t>(spans_.size()); }
  void clear() noexcept;

private:
  std::vector<Ticks> x_, y_;
  std::vector<WarpSpan> spans_;
  std::vector<WarpSpan> cycles_;  // per cycle id: period, poolOff, n (begin / end unused)
};

// Normalises interior nodes in place for a period (shared by the compile and doc::normalizeGroove): drops nodes with
// src outside (0, period) and repeated src (first kept, after a stable sort by src), clamps dst to [1, period − 1],
// then forces dst strictly increasing with room to both pinned ends. period < 2: clears.
void normalizeWarpNodes(Ticks period, std::vector<WarpNode>& nodes);

// Composition for display (see the top). RT-safe.
inline Ticks composeFwd(const TimeWarp& g, Ticks shift, const TimeWarp& r, Ticks x) noexcept {
  return r.fwd(g.fwd(x) + shift);
}
inline Ticks composeInv(const TimeWarp& g, Ticks shift, const TimeWarp& r, Ticks y) noexcept {
  return g.inv(r.inv(y) - shift);
}

// ---- inline hot path ----------------------------------------------------------------------------------------------

template <bool Inv>
inline bool TimeWarp::hit(Ticks p, const WarpCursor& c) const noexcept {  // RT-safe
  if (!c.in || c.span >= count_) return false;
  const WarpSpan& s = spans_[c.span];
  if (c.seg + 1 >= s.n) return false;
  const Ticks* k = (Inv ? y_ : x_) + s.poolOff + c.seg;
  const Ticks u = p - c.base;
  return u >= k[0] && u < k[1];
}

inline Ticks TimeWarp::fwd(Ticks x, WarpCursor& c) const noexcept {  // RT-safe
  if (count_ == 0) return x;
  if (!hit<false>(x, c)) {
    locate<false>(x, c);
    if (!c.in) return x;
  }
  const uint32_t i = spans_[c.span].poolOff + c.seg;
  const Ticks dx = x_[i + 1] - x_[i], dy = y_[i + 1] - y_[i];
  const Ticks u = x - c.base - x_[i];  // 0 ≤ u < dx
  return c.base + y_[i] + (dx == dy ? u : u * dy / dx);
}

inline Ticks TimeWarp::inv(Ticks y, WarpCursor& c) const noexcept {  // RT-safe
  if (count_ == 0) return y;
  if (!hit<true>(y, c)) {
    locate<true>(y, c);
    if (!c.in) return y;
  }
  const uint32_t i = spans_[c.span].poolOff + c.seg;
  const Ticks dx = x_[i + 1] - x_[i], dy = y_[i + 1] - y_[i];
  const Ticks m = y - c.base - y_[i];  // 0 ≤ m < dy
  return c.base + x_[i] + (dx == dy ? m : (m * dx + dy - 1) / dy);
}

}  // namespace pq
