#include "pq/core/time_warp.h"

#include <algorithm>
#include <cmath>

namespace pq {

namespace {

constexpr Ticks floorDiv(Ticks a, Ticks b) noexcept {  // b > 0
  const Ticks q = a / b;
  return (a % b != 0 && a < 0) ? q - 1 : q;
}
constexpr Ticks ceilDiv(Ticks a, Ticks b) noexcept { return -floorDiv(-a, b); }  // b > 0

// dst strictly increasing, ≥ 1 tick after the pinned start (0) and before the pinned end (period). Needs at most
// period − 1 nodes (guaranteed by distinct src in (0, period)).
void enforceMonotone(Ticks period, std::vector<WarpNode>& nodes) {
  Ticks prev = 0;
  for (WarpNode& n : nodes) prev = n.dst = std::max(n.dst, prev + 1);
  Ticks next = period;
  for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) next = it->dst = std::min(it->dst, next - 1);
}

}  // namespace

// ---- RT lookups ---------------------------------------------------------------------------------------------------

template <bool Inv>
void TimeWarp::locate(Ticks p, WarpCursor& c) const noexcept {  // RT-safe
  // Playback moves forward: walk a few segments from the hint before searching.
  for (int step = 0; step < 6; ++step) {
    if (c.in) {
      if (c.span >= count_) break;
      const WarpSpan& s = spans_[c.span];
      if (c.seg + 1 >= s.n || c.base < s.begin || c.base >= s.end) break;
      const Ticks* k = (Inv ? y_ : x_) + s.poolOff;
      const Ticks u = p - c.base;
      if (u < k[c.seg]) break;       // behind the hint
      if (u < k[c.seg + 1]) return;  // here
      if (c.seg + 2 < s.n) {
        ++c.seg;
      } else {
        c.seg = 0;
        c.base += s.period;
        if (c.base >= s.end) {
          c.in = false;
          ++c.span;
        }
      }
    } else {
      if (c.span > count_ || (c.span > 0 && p < spans_[c.span - 1].end)) break;  // behind
      if (c.span == count_ || p < spans_[c.span].begin) return;                  // in the gap
      c.in = true;
      c.base = spans_[c.span].begin;
      c.seg = 0;
    }
  }
  seek<Inv>(p, c);
}

template <bool Inv>
void TimeWarp::seek(Ticks p, WarpCursor& c) const noexcept {  // RT-safe
  uint32_t lo = 0, hi = count_;  // the first span with end > p
  while (lo < hi) {
    const uint32_t mid = (lo + hi) / 2;
    if (spans_[mid].end <= p) lo = mid + 1;
    else hi = mid;
  }
  c.span = lo;
  c.seg = 0;
  if (lo == count_ || p < spans_[lo].begin) {
    c.in = false;
    return;
  }
  const WarpSpan& s = spans_[lo];
  c.in = true;
  c.base = s.begin + (p - s.begin) / s.period * s.period;
  const Ticks u = p - c.base;  // [0, period)
  const Ticks* k = (Inv ? y_ : x_) + s.poolOff;
  uint32_t a = 1, b = s.n - 1;  // the first node index in [1, n − 1) with key > u
  while (a < b) {
    const uint32_t mid = (a + b) / 2;
    if (k[mid] <= u) a = mid + 1;
    else b = mid;
  }
  c.seg = a - 1;
}

template void TimeWarp::locate<false>(Ticks, WarpCursor&) const noexcept;
template void TimeWarp::locate<true>(Ticks, WarpCursor&) const noexcept;

Ticks TimeWarp::fwd(Ticks x) const noexcept {  // RT-safe
  if (count_ == 0) return x;
  WarpCursor c;
  seek<false>(x, c);
  return fwd(x, c);
}

Ticks TimeWarp::inv(Ticks y) const noexcept {  // RT-safe
  if (count_ == 0) return y;
  WarpCursor c;
  seek<true>(y, c);
  return inv(y, c);
}

Ticks TimeWarp::nextKnot(Ticks x, WarpCursor& c) const noexcept {  // RT-safe
  if (count_ == 0) return kNoWarpKnot;
  if (!hit<false>(x, c)) locate<false>(x, c);
  if (c.in) return c.base + x_[spans_[c.span].poolOff + c.seg + 1];
  return c.span < count_ ? spans_[c.span].begin : kNoWarpKnot;
}

WarpSegment TimeWarp::segmentAtY(Ticks y, WarpCursor& c) const noexcept {  // RT-safe
  WarpSegment g;
  if (count_ == 0) return g;
  if (!hit<true>(y, c)) locate<true>(y, c);
  if (!c.in) {
    g.yEnd = c.span < count_ ? spans_[c.span].begin : kNoWarpKnot;
    return g;
  }
  const uint32_t i = spans_[c.span].poolOff + c.seg;
  g.x0 = c.base + x_[i];
  g.y0 = c.base + y_[i];
  g.dx = x_[i + 1] - x_[i];
  g.dy = y_[i + 1] - y_[i];
  g.yEnd = c.base + y_[i + 1];
  return g;
}

// ---- Compile (off-thread) -----------------------------------------------------------------------------------------

void normalizeWarpNodes(Ticks period, std::vector<WarpNode>& nodes) {
  if (period < 2) {
    nodes.clear();
    return;
  }
  std::stable_sort(nodes.begin(), nodes.end(), [](const WarpNode& a, const WarpNode& b) { return a.src < b.src; });
  std::erase_if(nodes, [&](const WarpNode& n) { return n.src <= 0 || n.src >= period; });
  nodes.erase(std::unique(nodes.begin(), nodes.end(), [](const WarpNode& a, const WarpNode& b) { return a.src == b.src; }),
              nodes.end());
  for (WarpNode& n : nodes) n.dst = std::clamp<Ticks>(n.dst, 1, period - 1);
  enforceMonotone(period, nodes);
}

WarpCycleId WarpPool::addCycle(Ticks period, std::span<const WarpNode> nodes, double amount) {
  if (period < 2 || period > kMaxWarpPeriod || !(amount > 0.0)) return kIdentityCycle;
  amount = std::min(amount, 1.0);
  std::vector<WarpNode> v(nodes.begin(), nodes.end());
  normalizeWarpNodes(period, v);
  for (WarpNode& n : v)
    n.dst = static_cast<Ticks>(std::llround(static_cast<double>(n.src) + amount * static_cast<double>(n.dst - n.src)));
  enforceMonotone(period, v);

  // The table with both ends, collinear nodes dropped (exact: a node on the line through its neighbours changes no
  // floor value, since its y offset from the previous kept node is an integer on that line).
  std::vector<WarpNode> t;
  t.reserve(v.size() + 2);
  t.push_back({0, 0});
  for (std::size_t j = 0; j <= v.size(); ++j) {
    const WarpNode cur = j < v.size() ? v[j] : WarpNode{period, period};
    if (t.size() >= 2) {
      const WarpNode& a = t[t.size() - 2];
      const WarpNode& b = t.back();
      if ((b.dst - a.dst) * (cur.src - a.src) == (cur.dst - a.dst) * (b.src - a.src)) t.pop_back();
    }
    t.push_back(cur);
  }
  if (t.size() < 3) return kIdentityCycle;

  WarpSpan cyc;
  cyc.period = period;
  cyc.poolOff = static_cast<uint32_t>(x_.size());
  cyc.n = static_cast<uint32_t>(t.size());
  for (const WarpNode& n : t) {
    x_.push_back(n.src);
    y_.push_back(n.dst);
  }
  cycles_.push_back(cyc);
  return static_cast<WarpCycleId>(cycles_.size() - 1);
}

WarpRange WarpPool::addWarp(std::span<const WarpPiece> pieces) {
  std::vector<WarpSpan> out;
  out.reserve(pieces.size());
  for (const WarpPiece& pc : pieces) {
    if (pc.cycle >= cycles_.size()) continue;
    WarpSpan s = cycles_[pc.cycle];
    s.begin = pc.origin + ceilDiv(pc.begin - pc.origin, s.period) * s.period;
    s.end = pc.origin + floorDiv(pc.end - pc.origin, s.period) * s.period;
    if (s.begin < s.end) out.push_back(s);
  }
  std::stable_sort(out.begin(), out.end(), [](const WarpSpan& a, const WarpSpan& b) { return a.begin < b.begin; });
  WarpRange r{static_cast<uint32_t>(spans_.size()), 0};
  Ticks prevEnd = std::numeric_limits<Ticks>::min();
  for (const WarpSpan& s : out) {
    if (s.begin < prevEnd) continue;  // overlaps the previous span: dropped
    spans_.push_back(s);
    prevEnd = s.end;
    ++r.count;
  }
  return r;
}

Ticks WarpPool::cyclePeriod(WarpCycleId id) const noexcept {
  return id < cycles_.size() ? cycles_[id].period : 0;
}

void WarpPool::clear() noexcept {
  x_.clear();
  y_.clear();
  spans_.clear();
  cycles_.clear();
}

}  // namespace pq
