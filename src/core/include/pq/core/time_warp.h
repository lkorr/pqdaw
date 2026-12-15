#pragma once

// Time warp (GR.1, docs/plans/GR.md "Model"): a monotone, piecewise-linear map of ticks onto ticks, repeating per
// cycle, identity outside its spans. The RT form of a groove (pq/document/groove.h): a track's groove sections
// (GR.12) are applied to song ticks by the engine's cursor.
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

#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include "pq/core/clip_time.h"
#include "pq/core/time.h"

namespace pq {

inline constexpr Ticks kMaxWarpPeriod = Ticks{1} << 31;  // ≈ 9684 quarters; keeps every product below 2^62
inline constexpr Ticks kNoWarpKnot = std::numeric_limits<Ticks>::max();

// GL.1 (docs/plans/BR13.md "GL.1"): a track's groove has two layers, a bar layer (span 1 / 2 / 4 bars) and a beat
// layer (span one beat); played time = bar layer ∘ beat layer (a written tick goes through the beat layer, then the
// bar layer: pq/document/groove.h "Layers"). What a note source follows: both (the track's note warp, the default),
// the bar layer alone or the beat layer alone. Stored as a param value (the index), so the order is fixed.
enum class WarpFollow : uint8_t { Both, Bar, Beat };
inline constexpr int32_t kWarpFollowCount = 3;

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
  friend bool operator==(const WarpSpan&, const WarpSpan&) = default;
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
  // One warp from pieces of any cycles (a track's groove sections, …): each piece clipped to
  // its whole cycles; identity pieces and empty clips add nothing. Pieces must not overlap once clipped (one that
  // does is dropped); any order.
  WarpRange addWarp(std::span<const WarpPiece> pieces);
  // GR.13: one warp that is a single piecewise-linear map through `pts` (≥ 2, strictly increasing in src and dst, the
  // first and the last with src == dst: the map joins the identity there), not repeated: one span [pts.front().src,
  // pts.back().src) whose one "cycle" is the whole table (collinear points dropped; all collinear: the empty range =
  // identity). The period may exceed kMaxWarpPeriod; a segment whose dx · dy would pass 2^62 is split (points on its
  // line, rounded), so the lookups stay exact integer maps. Invalid input: the empty range.
  WarpRange addOneShot(std::span<const WarpNode> pts);
  // The warp of a range; valid until the pool is changed or destroyed. RT-safe.
  TimeWarp view(WarpRange r) const noexcept {
    return r.count == 0 ? TimeWarp{} : TimeWarp{x_.data(), y_.data(), spans_.data() + r.off, r.count};
  }
  Ticks cyclePeriod(WarpCycleId id) const noexcept;  // 0 for kIdentityCycle
  // GR.4: spans added so far (a WarpRange is valid iff off + count ≤ spanCount()).
  uint32_t spanCount() const noexcept { return static_cast<uint32_t>(spans_.size()); }
  void clear() noexcept;
  // GR.13: the same nodes, spans and cycles (ranges of one mean the same in the other).
  friend bool operator==(const WarpPool& a, const WarpPool& b) noexcept {
    return a.x_ == b.x_ && a.y_ == b.y_ && a.spans_ == b.spans_ && a.cycles_ == b.cycles_;
  }

private:
  std::vector<Ticks> x_, y_;
  std::vector<WarpSpan> spans_;
  std::vector<WarpSpan> cycles_;  // per cycle id: period, poolOff, n (begin / end unused)
};

// GR.13 (docs/plans/GR.md "GR.13"; pq/engine/audio_sequence.h "Clip warp"): what an audio clip's warp is made from.
// One per clip of a track, in the track's order (the lowered clips: doc::AudioClipDesc / engine::AudioClipDesc).
struct ClipWarpClip {
  Ticks start = 0, length = 1;
  Ticks contentStart = 0;          // warped modes (with `loop`, `reverse`: where a marker's content tick plays)
  ContentLoop loop;
  bool reverse = false;
  std::span<const Ticks> markers;  // the warp markers' content ticks (any order; none for Warp Off)
  Ticks crossfadeIn = 0;           // with the previous clip (counts only when that clip ends at `start`)
  Ticks cutEnd = 0;                // > 0: the clip stops sounding here
  bool grooveGrid = true;          // GL.3: r's division points inside the clip are anchors too (false: Warp Off)
};
// The clips' warps under their track's groove warp `r`, appended to `pool`, one range per clip in `out` (resized).
// Clip i's warp Rc is the straight-line interpolation of r through the clip's ANCHORS (arrangement ticks) — its
// start, its end (and its cut end), every occurrence of a warp marker inside it (each loop pass), the edges of its
// crossfade windows with both neighbours (the ends of what it sounds; both clips of a crossfade get all three ticks
// of it, so they agree over the window) and (GL.3, docs/plans/BR13.md "GL.3"; `grooveGrid`) the groove's DIVISION
// POINTS between its first and last anchor: r's knots (a groove's nodes sit only on its layers' divisions, so every
// point where r's slope changes is a bar-layer beat, a beat-layer sub-beat or a section edge; a division point that
// is not a knot lies on r's line and would change nothing). A marker keeps priority: a division point closer than
// 1/8 of its division (the shorter of r's pieces beside it) to a marker occurrence is dropped, except inside a
// crossfade window. An anchor a plays at r(a) (forced ≥ 1 tick after the anchor before it); between two anchors the
// rate is constant. Outside its first / last anchor Rc continues at slope 1 for a quarter note (what a clip reads
// just outside its range), then joins the identity. A clip whose anchors all sit where r(a) = a (outside every
// groove section, or an identity groove) gets the empty range (unwarped, bit-identical). Marker occurrences and
// division points per clip are each capped (kMaxClipWarpAnchors: 64 divisions × 1024 bars; past that the clip's
// tail is one line to its end; the ends always stay). `r` must not be a view of `pool` (the pool grows). Off-thread.
inline constexpr size_t kMaxClipWarpAnchors = size_t{1} << 16;
void addClipWarps(WarpPool& pool, const TimeWarp& r, std::span<const ClipWarpClip> clips, std::vector<WarpRange>& out);

// Normalises interior nodes in place for a period (shared by the compile and doc::normalizeGroove): drops nodes with
// src outside (0, period) and repeated src (first kept, after a stable sort by src), clamps dst to [1, period − 1],
// then forces dst strictly increasing with room to both pinned ends. period < 2: clears.
void normalizeWarpNodes(Ticks period, std::vector<WarpNode>& nodes);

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
