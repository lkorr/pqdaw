#include "eq_outline.h"

#include <immintrin.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <utility>

#include "pq/core/aligned_buffer.h"
#include "pq/dsp/print_store.h"
#include "pq/dsp/source_analyzer.h"

namespace pq::views::visualizer {

namespace {

constexpr uint32_t kRows = dsp::SourceColumn::kRows;
constexpr float kHalf = 0.5f;
constexpr float kLoose = 0.25f;  // rows: points this near to the line between their neighbours are left out

struct Stretch {
  float lo = 0.0f, hi = 0.0f;  // rows
  uint32_t top = 0;            // where it is strongest
};

// How it begins or ends: in a point, straight across, or not at all (it goes on as another shape).
enum class End : uint8_t { Tip, Wall, Open };
struct Shape {
  OutlinePath lo, hi;
  Stretch last;
  End start = End::Wall;
  OutlinePoint tip;
};

float crossing(const float* v, uint32_t r) noexcept {  // between the middles of the rows r − 1 and r
  return static_cast<float>(r) - 0.5f + (kHalf - v[r - 1]) / (v[r] - v[r - 1]);
}

void stretches(const float* v, std::vector<Stretch>& out) {
  out.clear();
  const __m256 half = _mm256_set1_ps(kHalf);
  bool in = false;
  for (uint32_t r = 0; r < kRows; r += 8) {
    const auto above = static_cast<uint32_t>(_mm256_movemask_ps(_mm256_cmp_ps(_mm256_load_ps(v + r), half, _CMP_GT_OQ)));
    if (above == (in ? 0xFFu : 0u)) continue;
    for (uint32_t k = 0; k < 8; ++k) {
      if (((above >> k & 1u) != 0) == in) continue;
      in = !in;
      const float at = r + k == 0 ? 0.0f : crossing(v, r + k);
      if (in) out.push_back({at, static_cast<float>(kRows), r + k});
      else out.back().hi = at;
    }
  }
  for (Stretch& s : out)
    for (uint32_t r = s.top; r < kRows && static_cast<float>(r) + 0.5f <= s.hi; ++r)
      if (v[r] > v[s.top]) s.top = r;
}

// Without the points that lie on the line between those around them.
void straighten(OutlinePath& p) {
  if (p.size() < 3) return;
  size_t n = 1;
  double least = -1e300, most = 1e300;
  for (size_t i = 1; i + 1 < p.size(); ++i) {
    const OutlinePoint &a = p[n - 1], b = p[i], next = p[i + 1];
    const double t = b.tick - a.tick, u = next.tick - a.tick;
    if (!(t > 0.0) || !(u > t)) {
      p[n++] = b, least = -1e300, most = 1e300;
      continue;
    }
    least = std::max(least, (b.row - kLoose - a.row) / t), most = std::min(most, (b.row + kLoose - a.row) / t);
    if (const double way = (next.row - a.row) / u; way >= least && way <= most) continue;
    p[n++] = b, least = -1e300, most = 1e300;
  }
  p[n++] = p.back();
  p.resize(n);
}

void finish(Shape& s, End end, const OutlinePoint& tip, std::vector<OutlinePath>& out) {
  straighten(s.lo), straighten(s.hi);
  if (s.start == End::Open && end == End::Open) {
    out.push_back(std::move(s.hi)), out.push_back(std::move(s.lo));
    return;
  }
  OutlinePath p;
  if (end == End::Open) {  // from there back over its start
    p.assign(s.hi.rbegin(), s.hi.rend());
    if (s.start == End::Tip) p.push_back(s.tip);
    p.insert(p.end(), s.lo.begin(), s.lo.end());
  } else {
    if (s.start == End::Tip) p.push_back(s.tip);
    p.insert(p.end(), s.hi.begin(), s.hi.end());
    if (end == End::Tip) p.push_back(tip);
    p.insert(p.end(), s.lo.rbegin(), s.lo.rend());
    if (s.start != End::Open) p.push_back(p.front());  // all the way round
  }
  out.push_back(std::move(p));
}

// A stretch of a line through one cell of the grid of looks and rows, from one of its edges to another.
constexpr uint32_t kNoPiece = ~0u;
struct Piece {
  uint32_t edge[2];
  OutlinePoint at[2];
  uint32_t on[2] = {kNoPiece, kNoPiece};  // the piece of the next cell that ends on the same edge
};

// Without the points that lie nearer than kLoose to the line between those that are left (along the song: columns of a print).
void thinOut(OutlinePath& p) {
  if (p.size() < 3) return;
  thread_local std::vector<std::pair<size_t, size_t>> todo;  // lint-static-ok: UI thread scratch
  thread_local std::vector<uint8_t> keep;                    // lint-static-ok: UI thread scratch
  keep.assign(p.size(), 0);
  keep.front() = keep.back() = 1;
  const auto x = [&](size_t i) { return p[i].tick / static_cast<double>(dsp::PrintStore::kColumnTicks); };
  todo.assign(1, {0, p.size() - 1});
  while (!todo.empty()) {
    const auto [a, b] = todo.back();
    todo.pop_back();
    const double dx = x(b) - x(a), dy = p[b].row - p[a].row, len = std::hypot(dx, dy);
    double most = kLoose;
    size_t at = a;
    for (size_t i = a + 1; i < b; ++i) {
      const double ox = x(i) - x(a), oy = p[i].row - p[a].row, off = len > 1e-9 ? std::fabs(ox * dy - oy * dx) / len : std::hypot(ox, oy);
      if (off > most) most = off, at = i;
    }
    if (at == a) continue;
    keep[at] = 1;
    todo.push_back({a, at}), todo.push_back({at, b});
  }
  size_t n = 0;
  for (size_t i = 0; i < p.size(); ++i)
    if (keep[i] != 0) p[n++] = p[i];
  p.resize(n);
}

void traceLevel(std::span<const double> ticks, const float* heights, float sign, float level, std::vector<Contour>& out) {
  using Bits = std::array<uint64_t, kRows / 64>;
  const auto over = [&](size_t look) {
    Bits b{};
    const __m256 s = _mm256_set1_ps(sign), l = _mm256_set1_ps(level);
    for (uint32_t r = 0; r < kRows; r += 8)
      b[r / 64] |= static_cast<uint64_t>(_mm256_movemask_ps(_mm256_cmp_ps(_mm256_mul_ps(s, _mm256_load_ps(heights + look * kRows + r)), l, _CMP_GT_OQ))) << (r % 64);
    return b;
  };
  const auto next = [](const Bits& b, size_t w) { return b[w] >> 1 | (w + 1 < b.size() ? b[w + 1] << 63 : b[w] & 1ull << 63); };  // (of the row above each)
  std::vector<Piece> pieces;
  // An edge has a cell on either side, so two pieces at most end on it: the first waits here for the other. Those of the two looks of a cell and
  // those between them; what waits at the look that is left behind is never asked for again.
  std::array<std::vector<uint32_t>, 3> waits;
  for (std::vector<uint32_t>& v : waits) v.assign(kRows, kNoPiece);
  const auto link = [&](std::vector<uint32_t>& wait, uint32_t row, int end) {
    const auto me = static_cast<uint32_t>(pieces.size() - 1);
    const uint32_t other = std::exchange(wait[row], me);
    if (other == kNoPiece) return;
    Piece &p = pieces[me], &q = pieces[other];
    const int its = q.edge[0] == p.edge[end] ? 0 : q.edge[1] == p.edge[end] ? 1 : -1;
    if (its >= 0) p.on[end] = other, q.on[its] = me;  // (else it was left there some looks ago)
  };
  Bits a = over(0);
  for (size_t i = 0; i + 1 < ticks.size(); ++i) {
    const Bits b = over(i + 1);
    const float *v0 = heights + i * kRows, *v1 = v0 + kRows;
    const auto part = [&](float from, float to) { return std::clamp((sign * level - from) / (to - from), 0.0f, 1.0f); };
    // The edges of the cell of the rows r, r + 1: 0 along row r, 1 at the second look, 2 along row r + 1, 3 at the first one.
    const auto edge = [&](int e, uint32_t r, uint32_t& id, OutlinePoint& p) {
      if ((e & 1) == 0) {
        const uint32_t row = e == 0 ? r : r + 1;
        id = 2 * (static_cast<uint32_t>(i) * kRows + row) + 1;
        p = {ticks[i] + (ticks[i + 1] - ticks[i]) * static_cast<double>(part(v0[row], v1[row])), static_cast<float>(row) + 0.5f};
      } else {
        const float* v = e == 1 ? v1 : v0;
        id = 2 * (static_cast<uint32_t>(e == 1 ? i + 1 : i) * kRows + r);
        p = {ticks[e == 1 ? i + 1 : i], static_cast<float>(r) + 0.5f + part(v[r], v[r + 1])};
      }
    };
    const auto piece = [&](uint32_t r, int from, int to) {
      Piece q;
      edge(from, r, q.edge[0], q.at[0]), edge(to, r, q.edge[1], q.at[1]);
      pieces.push_back(q);
      for (int e = 0; e < 2; ++e) {
        const int side = e == 0 ? from : to;
        if ((side & 1) == 0) link(waits[2], side == 0 ? r : r + 1, e);
        else link(waits[(i + (side == 1 ? 1 : 0)) % 2], r, e);
      }
    };
    for (size_t w = 0; w < a.size(); ++w) {
      const uint64_t an = next(a, w), bn = next(b, w);
      uint64_t some = (a[w] ^ b[w]) | (a[w] ^ an) | (b[w] ^ bn) | (an ^ bn);
      if (w + 1 == a.size()) some &= ~(1ull << 63);
      for (; some != 0; some &= some - 1) {
        const int k = std::countr_zero(some);
        const uint32_t r = static_cast<uint32_t>(w) * 64 + static_cast<uint32_t>(k);
        const auto bit = [&](uint64_t x) { return static_cast<int>(x >> k & 1); };
        switch (bit(a[w]) | bit(b[w]) << 1 | bit(bn) << 2 | bit(an) << 3) {
          case 1: case 14: piece(r, 3, 0); break;
          case 2: case 13: piece(r, 0, 1); break;
          case 3: case 12: piece(r, 3, 1); break;
          case 4: case 11: piece(r, 1, 2); break;
          case 6: case 9: piece(r, 0, 2); break;
          case 7: case 8: piece(r, 2, 3); break;
          case 5: piece(r, 3, 0), piece(r, 1, 2); break;
          case 10: piece(r, 0, 1), piece(r, 2, 3); break;
          default: break;
        }
      }
    }
    a = b;
  }
  // Two pieces that end on the same edge are one line there.
  std::vector<bool> used(pieces.size(), false);
  const auto walk = [&](uint32_t i, int from) {
    Contour c;
    c.level = sign * level;
    c.path.push_back(pieces[i].at[from]);
    for (uint32_t n = i; n != kNoPiece && !used[n];) {
      used[n] = true;
      c.path.push_back(pieces[n].at[1 - from]);
      const uint32_t to = pieces[n].edge[1 - from];
      n = pieces[n].on[1 - from];
      if (n != kNoPiece) from = pieces[n].edge[0] == to ? 0 : 1;
    }
    thinOut(c.path);
    out.push_back(std::move(c));
  };
  for (uint32_t i = 0; i < pieces.size(); ++i)
    for (int e = 0; e < 2; ++e)
      if (!used[i] && pieces[i].on[e] == kNoPiece) walk(i, e);
  for (uint32_t i = 0; i < pieces.size(); ++i)
    if (!used[i]) walk(i, 0);
}

}  // namespace

void traceHeights(std::span<const double> ticks, const std::function<void(double, float*)>& read, const std::function<void(float, std::vector<float>&)>& levels,
                  std::vector<Contour>& out) {
  out.clear();
  if (ticks.size() < 2) return;
  AlignedBuffer<float> heights(ticks.size() * kRows);
  float high = 0.0f, low = 0.0f;
  for (size_t i = 0; i < ticks.size(); ++i) {
    float* h = heights.data() + i * kRows;
    read(ticks[i], h);
    const auto [least, most] = std::minmax_element(h, h + kRows);
    low = std::min(low, *least), high = std::max(high, *most);
  }
  std::vector<float> at;
  for (const float sign : {1.0f, -1.0f}) {
    at.clear();
    if (const float most = sign > 0.0f ? high : -low; most > 0.0f) levels(most, at);
    for (const float level : at) traceLevel(ticks, heights.data(), sign, level, out);
  }
}

void traceOutline(std::span<const double> ticks, const std::function<void(double, float*)>& read, std::vector<OutlinePath>& out) {
  out.clear();
  AlignedBuffer<float> rows(2 * size_t{kRows});
  float *now = rows.data(), *before = now + kRows;
  std::vector<Stretch> at;
  std::vector<Shape> open, next;
  double was = 0.0;
  // Between two looks, the first with too little at row `r` and the second with enough, or the other way round.
  const auto tipOf = [](uint32_t r, double t0, const float* v0, double t1, const float* v1) {
    const float a = v0[r], b = v1[r];
    const double s = a == b ? 0.5 : std::clamp(static_cast<double>((kHalf - a) / (b - a)), 0.0, 1.0);
    return OutlinePoint{t0 + (t1 - t0) * s, static_cast<float>(r) + 0.5f};
  };
  const auto meet = [](const Stretch& a, const Stretch& b) { return a.lo < b.hi && b.lo < a.hi; };
  for (size_t i = 0; i < ticks.size(); ++i) {
    const double t = ticks[i];
    read(t, now);
    stretches(now, at);
    next.clear();
    std::vector<bool> goes(open.size(), false);
    for (const Stretch& s : at) {
      size_t met = 0, which = 0, of = 0;
      for (size_t k = 0; k < open.size(); ++k)
        if (meet(open[k].last, s)) ++met, which = k;
      if (met == 1) of = static_cast<size_t>(std::count_if(at.begin(), at.end(), [&](const Stretch& o) { return meet(open[which].last, o); }));
      if (of == 1) {
        goes[which] = true;
        next.push_back(std::move(open[which]));
        next.back().last = s;
      } else {
        Shape n;
        n.last = s;
        n.start = met != 0 ? End::Open : i == 0 ? End::Wall : End::Tip;
        if (n.start == End::Tip) n.tip = tipOf(s.top, was, before, t, now);
        if (met > 1) {  // several became one: its sides go on from their outer ones
          float lo = 1e9f, hi = -1e9f;
          for (const Shape& o : open)
            if (meet(o.last, s)) lo = std::min(lo, o.last.lo), hi = std::max(hi, o.last.hi);
          n.lo.push_back({was, lo}), n.hi.push_back({was, hi});
        }
        next.push_back(std::move(n));
      }
      next.back().lo.push_back({t, s.lo}), next.back().hi.push_back({t, s.hi});
    }
    for (size_t k = 0; k < open.size(); ++k) {
      if (goes[k]) continue;
      Shape& s = open[k];
      size_t on = 0;
      float lo = 1e9f, hi = -1e9f;
      for (const Stretch& o : at)
        if (meet(s.last, o)) ++on, lo = std::min(lo, o.lo), hi = std::max(hi, o.hi);
      if (on > 1) s.lo.push_back({t, lo}), s.hi.push_back({t, hi});  // one becomes several: up to their outer sides
      finish(s, on != 0 ? End::Open : End::Tip, tipOf(s.last.top, was, before, t, now), out);
    }
    std::swap(open, next);
    std::swap(now, before);
    was = t;
  }
  for (Shape& s : open) finish(s, End::Wall, {}, out);
}

void crossings(const float* rows, std::vector<float>& out) {
  std::vector<Stretch> at;
  stretches(rows, at);
  out.clear();
  for (const Stretch& s : at) {
    if (s.lo > 0.0f) out.push_back(s.lo);
    if (s.hi < static_cast<float>(kRows)) out.push_back(s.hi);
  }
}

void clipPath(std::span<const OutlinePoint> path, double tick0, double tick1, OutlinePath& scratch, const std::function<void(std::span<const OutlinePoint>)>& part) {
  scratch.clear();
  const auto end = [&] {
    if (scratch.size() >= 2) part(scratch);
    scratch.clear();
  };
  for (size_t i = 0; i + 1 < path.size(); ++i) {
    const OutlinePoint &a = path[i], &b = path[i + 1];
    if (std::max(a.tick, b.tick) < tick0 || std::min(a.tick, b.tick) > tick1) {
      end();
      continue;
    }
    const auto within = [&](const OutlinePoint& p) {
      const double t = std::clamp(p.tick, tick0, tick1);
      return OutlinePoint{t, t == p.tick ? p.row : a.row + (b.row - a.row) * static_cast<float>((t - a.tick) / (b.tick - a.tick))};
    };
    const OutlinePoint from = within(a), to = within(b);
    if (scratch.empty()) scratch.push_back(from);
    scratch.push_back(to);
    if (to.tick != b.tick) end();  // it leaves
  }
  end();
}

}  // namespace pq::views::visualizer
