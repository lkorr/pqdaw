#pragma once

// Damage tracking for redraw-on-change and partial redraw (SPEC §11: render only on change or animation; idle
// UI ≈ 0% CPU/GPU; T0.7-fix1: redraw only the damaged pixels).
//
// Anything that changes what is on screen reports the area it touched; the frame loop draws only when
// something is damaged or an animation is running, and otherwise blocks in the OS event wait. Reported rects
// are rounded outwards to whole pixels and kept as a small set of *disjoint* rects: exactly tiling rects merge into
// their bounding box, and so do overlapping ones unless the box would paint more than kCutWaste px that neither
// covers (SW.P6: the runs of a diagonal cable's glow, two crossing strips) — then the newer is cut into its parts
// outside the older. Past kMaxRects the pair whose merge adds the least area is merged. The frame then clears and
// redraws only those rects of the persistent colour target (pq/ui/renderer.h FrameDesc), each pixel exactly once, so
// the result equals a full redraw. (SW.P6 measured: merging near but disjoint rects, or cutting every overlap, cost
// more UI time — more of the faces between them painted, more paint passes — than the pixels they saved.)

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>

#include "pq/ui/draw_list.h"

namespace pq::ui {

class Damage {
public:
  static constexpr uint32_t kMaxRects = 16;
  // Overlapping rects merge while their bounding box adds at most this many px that neither covers.
  static constexpr int64_t kCutWaste = 128 * 128;

  // Rounded outwards to whole pixels (floor of the low edges, ceil of the high edges).
  void add(const Rect& r) noexcept {
    if (!(r.x1 > r.x0) || !(r.y1 > r.y0)) return;
    addPixels(ClipRect{static_cast<int32_t>(std::floor(r.x0)), static_cast<int32_t>(std::floor(r.y0)),
                 static_cast<int32_t>(std::ceil(r.x1)), static_cast<int32_t>(std::ceil(r.y1))});
  }
  // Whole-pixel rect, as is.
  void addPixels(ClipRect r) noexcept {
    if (r.x1 <= r.x0 || r.y1 <= r.y0) return;
    any_ = true;
    if (full_) return;
    // SW.P6: pieces of r still to place (r, or what is left of it beside a rect it overlaps but does not merge with).
    ClipRect pending[kMaxPending];
    uint32_t np = 0;
    pending[np++] = r;
    // A merge can grow a piece over a rect it was cut from, and cutting it again could loop (merges and cuts trading
    // area): a bounded number of cuts, then overlaps merge (each merge shrinks the set, so it ends).
    uint32_t cuts = kMaxCuts;
    while (np != 0) {
      ClipRect q = pending[--np];
      bool placed = false;
      for (uint32_t i = 0; i < count_;) {
        const ClipRect& e = rects_[i];
        if (contains(e, q)) {  // already damaged
          placed = true;
          break;
        }
        if (contains(q, e)) {  // q covers it: q takes its place
          rects_[i] = rects_[--count_];
          continue;
        }
        const bool overlap = overlaps(e, q);
        if (mergeable(e, q, overlap) && !reachesOthers(unite(e, q), q, i)) {
          // A tiling, or an overlap whose box adds little: one rect (one paint pass). The grown q may now reach
          // others: scan again.
          q = unite(e, q);
          rects_[i] = rects_[--count_];
          i = 0;
          continue;
        }
        if (overlap && cuts != 0 && np + 4 <= kMaxPending) {
          --cuts;
          // The box would paint much more than both (two crossing strips, two runs of a diagonal cable): keep e,
          // place the up to 4 parts of q outside it instead (disjoint again: each pixel is painted once).
          if (q.y0 < e.y0) pending[np++] = {q.x0, q.y0, q.x1, e.y0};
          if (q.y1 > e.y1) pending[np++] = {q.x0, e.y1, q.x1, q.y1};
          const int32_t y0 = std::max(q.y0, e.y0), y1 = std::min(q.y1, e.y1);
          if (q.x0 < e.x0) pending[np++] = {q.x0, y0, e.x0, y1};
          if (q.x1 > e.x1) pending[np++] = {e.x1, y0, q.x1, y1};
          placed = true;
          break;
        }
        if (overlap) {  // (no cuts left or no room for the parts: merge)
          q = unite(e, q);
          rects_[i] = rects_[--count_];
          i = 0;
          continue;
        }
        ++i;
      }
      if (!placed) insert(q);
    }
  }
  // Whole-target damage (resize, expose, theme change).
  // PL.1: a frame with nothing painted again: what is drawn over the finished picture changed (UiTree::lightsChanged).
  void request() noexcept { any_ = true; }
  void addAll() noexcept {
    any_ = true;
    full_ = true;
    count_ = 0;
  }
  // Continuous whole-target animation (test pattern blobs): every frame is fully damaged until switched off.
  // Animations that touch a known area (a playhead, a meter) report their rects with add() instead.
  void setAnimating(bool on) noexcept { animating_ = on; }
  bool animating() const noexcept { return animating_; }

  bool needsFrame() const noexcept { return any_ || animating_; }
  bool full() const noexcept { return full_ || animating_; }
  // The disjoint damage rects in whole pixels (not clamped to any target; meaningless when full()).
  std::span<const ClipRect> rects() const noexcept { return {rects_, count_}; }
  // Pixels covered by rects().
  int64_t area() const noexcept {
    int64_t a = 0;
    for (uint32_t i = 0; i < count_; ++i) a += area(rects_[i]);
    return a;
  }
  // Bounding box of rects() (meaningless when full()).
  Rect bounds() const noexcept {
    if (count_ == 0) return {};
    ClipRect b = rects_[0];
    for (uint32_t i = 1; i < count_; ++i) b = unite(b, rects_[i]);
    return {static_cast<float>(b.x0), static_cast<float>(b.y0), static_cast<float>(b.x1), static_cast<float>(b.y1)};
  }

  // Call after a frame was drawn.
  void clear() noexcept {
    any_ = false;
    full_ = false;
    count_ = 0;
  }

  static int64_t area(const ClipRect& r) noexcept { return int64_t(r.x1 - r.x0) * int64_t(r.y1 - r.y0); }
  static ClipRect unite(const ClipRect& a, const ClipRect& b) noexcept {
    return {std::min(a.x0, b.x0), std::min(a.y0, b.y0), std::max(a.x1, b.x1), std::max(a.y1, b.y1)};
  }
  static bool overlaps(const ClipRect& a, const ClipRect& b) noexcept {
    return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1;
  }
  static bool contains(const ClipRect& outer, const ClipRect& in) noexcept {
    return outer.x0 <= in.x0 && outer.y0 <= in.y0 && outer.x1 >= in.x1 && outer.y1 >= in.y1;
  }

private:
  static constexpr uint32_t kMaxPending = 4 * kMaxRects + 4;
  static constexpr uint32_t kMaxCuts = 2 * kMaxRects;
  // Disjoint: exactly tiling (their union is a rect). Overlapping: the box adds at most kCutWaste px.
  static bool mergeable(const ClipRect& a, const ClipRect& b, bool overlap) noexcept {
    int64_t covered = area(a) + area(b);
    if (overlap) {
      const ClipRect o{std::max(a.x0, b.x0), std::max(a.y0, b.y0), std::min(a.x1, b.x1), std::min(a.y1, b.y1)};
      covered -= area(o);
    }
    const int64_t waste = area(unite(a, b)) - covered;
    return overlap ? waste <= kCutWaste : waste == 0;
  }
  // A merge whose box would newly overlap another rect is not made (that rect could cut it again: merges and cuts
  // trading the same pixels).
  bool reachesOthers(const ClipRect& u, const ClipRect& q, uint32_t except) const noexcept {
    for (uint32_t j = 0; j < count_; ++j)
      if (j != except && overlaps(u, rects_[j]) && !overlaps(q, rects_[j])) return true;
    return false;
  }
  // q is disjoint from every rect: appended; past kMaxRects folded into the rect whose bounding box with it grows the
  // damaged area least, absorbing every rect that then overlaps (count shrinks each fold: it ends).
  void insert(ClipRect q) noexcept {
    while (count_ == kMaxRects) {
      uint32_t best = 0;
      int64_t bestGrowth = INT64_MAX;
      for (uint32_t i = 0; i < count_; ++i) {
        const int64_t g = area(unite(rects_[i], q)) - area(rects_[i]) - area(q);
        if (g < bestGrowth) {
          bestGrowth = g;
          best = i;
        }
      }
      q = unite(rects_[best], q);
      rects_[best] = rects_[--count_];
      for (uint32_t i = 0; i < count_;) {
        if (overlaps(rects_[i], q) || area(unite(rects_[i], q)) == area(rects_[i]) + area(q)) {
          q = unite(rects_[i], q);
          rects_[i] = rects_[--count_];
          i = 0;
          continue;
        }
        ++i;
      }
    }
    rects_[count_++] = q;
  }

  ClipRect rects_[kMaxRects] = {};
  uint32_t count_ = 0;
  bool any_ = false;
  bool full_ = false;
  bool animating_ = false;
};

}  // namespace pq::ui
