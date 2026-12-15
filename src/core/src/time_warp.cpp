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

WarpRange WarpPool::addOneShot(std::span<const WarpNode> pts) {
  if (pts.size() < 2 || pts.front().src != pts.front().dst || pts.back().src != pts.back().dst) return {};
  for (std::size_t i = 1; i < pts.size(); ++i)
    if (pts[i].src <= pts[i - 1].src || pts[i].dst <= pts[i - 1].dst) return {};
  const Ticks origin = pts.front().src;
  std::vector<WarpNode> t;  // relative to the origin, collinear points dropped, long segments split
  t.reserve(pts.size());
  auto push = [&](WarpNode cur) {
    if (t.size() >= 2) {
      const WarpNode& a = t[t.size() - 2];
      const WarpNode& b = t.back();
      // Collinear (exact: both products fit while the joined segment stays below 2^31 ticks; a longer one is kept).
      if (cur.src - a.src <= kMaxWarpPeriod && cur.dst - a.dst <= kMaxWarpPeriod &&
          (b.dst - a.dst) * (cur.src - a.src) == (cur.dst - a.dst) * (b.src - a.src))
        t.pop_back();
    }
    t.push_back(cur);
  };
  push({0, 0});
  for (std::size_t i = 1; i < pts.size(); ++i) {
    const WarpNode a{pts[i - 1].src - origin, pts[i - 1].dst - origin}, b{pts[i].src - origin, pts[i].dst - origin};
    const Ticks dx = b.src - a.src, dy = b.dst - a.dst;
    Ticks parts = 1;
    if (dx != dy)  // (slope 1 divides nothing)
      while (parts < std::min(dx, dy) && static_cast<double>(dx / parts + 1) * static_cast<double>(dy / parts + 1) > 0x1p62)
        parts *= 2;
    parts = std::min(parts, std::min(dx, dy));
    for (Ticks j = 1; j < parts; ++j) {
      const WarpNode m{a.src + dx / parts * j, a.dst + dy / parts * j};
      if (m.src > t.back().src && m.dst > t.back().dst && m.src < b.src && m.dst < b.dst) push(m);
    }
    push(b);
  }
  if (t.size() < 3) return {};
  WarpSpan s;
  s.begin = origin;
  s.end = pts.back().src;
  s.period = s.end - s.begin;
  s.poolOff = static_cast<uint32_t>(x_.size());
  s.n = static_cast<uint32_t>(t.size());
  for (const WarpNode& n : t) {
    x_.push_back(n.src);
    y_.push_back(n.dst);
  }
  const WarpRange r{static_cast<uint32_t>(spans_.size()), 1};
  spans_.push_back(s);
  return r;
}

void addClipWarps(WarpPool& pool, const TimeWarp& r, std::span<const ClipWarpClip> clips, std::vector<WarpRange>& out) {
  out.assign(clips.size(), WarpRange{});
  if (r.identity()) return;
  auto soundEnd = [](const ClipWarpClip& c) {
    return c.cutEnd > c.start && c.cutEnd < c.start + c.length ? c.cutEnd : c.start + c.length;
  };
  // Clip i's crossfade with the clip before it (0: none), as the engine's image decides it.
  auto xfade = [&](std::size_t i) -> Ticks {
    if (i == 0 || i >= clips.size() || clips[i].crossfadeIn <= 0) return 0;
    return soundEnd(clips[i - 1]) == clips[i].start ? clips[i].crossfadeIn : 0;
  };
  std::vector<Ticks> a, markerAt, knots;
  std::vector<WarpNode> pts;
  for (std::size_t i = 0; i < clips.size(); ++i) {
    const ClipWarpClip& c = clips[i];
    if (c.length <= 0) continue;
    const Ticks end = c.start + c.length, snd = soundEnd(c);
    a.clear();
    a.push_back(c.start);
    a.push_back(end);
    a.push_back(snd);
    if (const Ticks x = xfade(i); x > 0) {
      a.push_back(c.start - x / 2);
      a.push_back(c.start + x - x / 2);
    }
    if (const Ticks x = xfade(i + 1); x > 0) {
      a.push_back(snd - x / 2);
      a.push_back(snd + x - x / 2);
    }
    // Marker occurrences: unfolded content u (clipContentAt's fold) in (contentStart, contentStart + length) plays at
    // offset u − contentStart (reverse: contentStart + length − u).
    const bool looped = contentLooped(c.loop);
    const Ticks span = looped ? c.loop.end - c.loop.start : 0;
    const Ticks u0 = c.contentStart, u1 = c.contentStart + c.length;
    std::size_t room = kMaxClipWarpAnchors;
    auto occurrence = [&](Ticks u) {
      if (u <= u0 || u >= u1 || room == 0) return;
      --room;
      a.push_back(c.start + (c.reverse ? u1 - u : u - u0));
      markerAt.push_back(a.back());
    };
    markerAt.clear();
    for (const Ticks m : c.markers) {
      if (!looped || m < c.loop.start) {
        occurrence(m);
      } else if (m < c.loop.end) {
        Ticks u = m;
        if (u <= u0) u += (u0 - u) / span * span;
        for (; u < u1 && room != 0; u += span) occurrence(u);
      }
    }
    // GL.3: the groove's division points inside the clip (r's knots: every point where its slope may change is a
    // division point of a layer or a section edge; a division point that is not a knot lies on r's line, so as an
    // anchor it changes nothing). One within 1/8 of its division of a marker occurrence gives way to the marker;
    // inside a crossfade window every one stays (both clips must agree there).
    if (c.grooveGrid) {
      const auto range = std::minmax_element(a.begin(), a.end());
      const Ticks from = *range.first, to = *range.second;
      std::sort(markerAt.begin(), markerAt.end());
      const Ticks xi = xfade(i), xo = xfade(i + 1);
      auto inWindow = [&](Ticks g) {
        return (xi > 0 && g > c.start - xi / 2 && g < c.start + xi - xi / 2) ||
               (xo > 0 && g > snd - xo / 2 && g < snd + xo - xo / 2);
      };
      // The knots in (from, to) and the first one at or after `to` (the last one's division), at most
      // kMaxClipWarpAnchors (64 divisions × 1024 bars; past that the clip's tail is one line to its end).
      knots.clear();
      WarpCursor kc;
      for (Ticks g = r.nextKnot(from, kc); g != kNoWarpKnot && knots.size() <= kMaxClipWarpAnchors; g = r.nextKnot(g, kc)) {
        knots.push_back(g);
        if (g >= to) break;
      }
      for (std::size_t k = 0; k < knots.size() && k < kMaxClipWarpAnchors; ++k) {
        const Ticks g = knots[k];
        if (g >= to) break;
        if (!inWindow(g) && !markerAt.empty()) {
          const Ticks div = std::min(k > 0 ? g - knots[k - 1] : kNoWarpKnot, k + 1 < knots.size() ? knots[k + 1] - g : kNoWarpKnot);
          const Ticks eps = div == kNoWarpKnot ? 0 : div / 8;
          const auto m = std::lower_bound(markerAt.begin(), markerAt.end(), g);
          if ((m != markerAt.end() && *m - g < eps) || (m != markerAt.begin() && g - *(m - 1) < eps)) continue;
        }
        a.push_back(g);
      }
    }
    std::sort(a.begin(), a.end());
    a.erase(std::unique(a.begin(), a.end()), a.end());
    WarpCursor cur;
    pts.clear();
    bool moved = false;
    for (const Ticks x : a) {
      Ticks y = r.fwd(x, cur);
      moved = moved || y != x;
      if (!pts.empty()) y = std::max(y, pts.back().dst + 1);
      pts.push_back({x, y});
    }
    if (!moved) continue;
    // Slope 1 for a quarter on both sides, then the joins with the identity.
    const WarpNode f = pts.front(), l = pts.back();
    const Ticks lo = std::min(f.src, f.dst) - kPpq - 1, hi = std::max(l.src, l.dst) + kPpq + 1;
    pts.insert(pts.begin(), {WarpNode{lo, lo}, WarpNode{f.src - kPpq, f.dst - kPpq}});
    pts.push_back({l.src + kPpq, l.dst + kPpq});
    pts.push_back({hi, hi});
    out[i] = pool.addOneShot(pts);
  }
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
