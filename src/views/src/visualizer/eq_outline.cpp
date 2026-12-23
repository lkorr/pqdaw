#include "eq_outline.h"

#include <immintrin.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

#include "pq/core/aligned_buffer.h"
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

}  // namespace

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
