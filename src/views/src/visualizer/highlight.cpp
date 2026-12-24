#include "highlight.h"

#include <immintrin.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace pq::views::visualizer {

using dsp::PrintStore;

namespace {

constexpr double kColumn = static_cast<double>(PrintStore::kColumnTicks);
constexpr float kLeastWidth = 0.01f;  // half of it: a ribbon is no thinner (a cell's pan is a byte)
constexpr int kMostRounds = 512;  // of a loop

// What of an outline lies on one side of x = `edge` (it goes along the edge from where it leaves to where it comes back).
void side(std::span<const HighlightPoint> in, double edge, bool before, std::vector<HighlightPoint>& out) {
  out.clear();
  for (size_t i = 0; i < in.size(); ++i) {
    const HighlightPoint &a = in[i], &b = in[i + 1 < in.size() ? i + 1 : 0];
    const bool is = before ? a.x <= edge : a.x >= edge, next = before ? b.x <= edge : b.x >= edge;
    if (is) out.push_back(a);
    if (is != next) out.push_back({edge, a.row + (edge - a.x) / (b.x - a.x) * (b.row - a.row)});
  }
}

}  // namespace

// ---- the shape -----------------------------------------------------------------------------------------------------------

void HighlightShape::clear() {
  points_.clear(), apart_.clear();
  box_ = false;
  start_ = end_ = 0.0;
  measure();
}

void HighlightShape::box(HighlightPoint a, HighlightPoint b) {
  box_ = true;
  start_ = end_ = 0.0;
  const double x0 = std::min(a.x, b.x), x1 = std::max(a.x, b.x), r0 = std::min(a.row, b.row), r1 = std::max(a.row, b.row);
  points_.assign({{x0, r0}, {x1, r0}, {x1, r1}, {x0, r1}}), apart_.clear();
  measure();
}

void HighlightShape::begin(HighlightPoint p) {
  box_ = false;
  start_ = end_ = 0.0;
  step_ = kStepPx;
  points_.assign(1, p), apart_.clear();
  measure();
}

void HighlightShape::set(std::span<const HighlightPoint> points, std::span<const size_t> ends) {
  box_ = false;
  start_ = end_ = 0.0;
  points_.assign(points.begin(), points.end()), apart_.assign(ends.begin(), ends.end());
  measure();
}

bool HighlightShape::extend(HighlightPoint p, double perX, double perRow) {
  // The last point goes with the pointer until it is a step away from the one before.
  const size_t n = points_.size();
  if (n >= 2 && std::hypot((points_[n - 1].x - points_[n - 2].x) * perX, (points_[n - 1].row - points_[n - 2].row) * perRow) < step_) points_[n - 1] = p;
  else points_.push_back(p);
  const bool full = points_.size() > kMaxPoints;
  if (full) {  // every second one, and twice as far apart from here on
    size_t to = 1;
    for (size_t i = 2; i + 1 < points_.size(); i += 2) points_[to++] = points_[i];
    points_[to++] = p;
    points_.resize(to);
    step_ *= 2.0;
  }
  measure();
  return !full;
}

void HighlightShape::moveBy(double dx, double drow) {
  for (HighlightPoint& p : points_) p.x += dx, p.row += drow;
  if (end_ > start_) start_ += dx, end_ += dx;
  measure();
}

void HighlightShape::goRound(double start, double end) {
  if (!(end > start) || !(bounds_.x0 < end)) return;
  start_ = start, end_ = end;
  measure();
}

void HighlightShape::unroll(HighlightPoint at) {
  const double length = end_ - start_;
  start_ = end_ = 0.0;
  measure();
  if (!(length > 0.0)) return;
  for (double x = at.x; x <= bounds_.x1; x += length)
    if (contains({x, at.row})) return moveBy(at.x - x, 0.0);
}

void HighlightShape::measure() {
  parts_.clear(), ends_.clear(), times_.clear();
  rounds_ = 0;
  if (points_.empty()) {
    bounds_ = {}, times_.push_back({});
    begins_ = finishes_ = 0.0;
    return;
  }
  bounds_ = {points_[0].x, points_[0].x, points_[0].row, points_[0].row};
  for (const HighlightPoint& p : points_) {
    bounds_.x0 = std::min(bounds_.x0, p.x), bounds_.x1 = std::max(bounds_.x1, p.x);
    bounds_.row0 = std::min(bounds_.row0, p.row), bounds_.row1 = std::max(bounds_.row1, p.row);
  }
  begins_ = bounds_.x0, finishes_ = bounds_.x1;
  // The stretches of time of all the outlines there are, those that touch each other as one.
  const auto together = [&] {
    outlines([&](std::span<const HighlightPoint> points) {
      if (points.empty()) return;
      const auto [a, b] = std::minmax_element(points.begin(), points.end(), [](const HighlightPoint& p, const HighlightPoint& q) { return p.x < q.x; });
      times_.push_back({a->x, b->x});
    });
    std::sort(times_.begin(), times_.end(), [](const Time& a, const Time& b) { return a.x0 < b.x0; });
    size_t n = 0;
    for (const Time& t : times_)
      if (n > 0 && t.x0 <= times_[n - 1].x1) times_[n - 1].x1 = std::max(times_[n - 1].x1, t.x1);
      else times_[n++] = t;
    times_.resize(n);
  };
  const double length = end_ - start_, over = bounds_.x1 - end_;
  if (!(length > 0.0) || !(over > 0.0)) return together();
  // The song as it was drawn, one round after the other: up to the end, then the loop as often as it was gone round.
  std::vector<HighlightPoint> after, round;
  const auto put = [&](const std::vector<HighlightPoint>& part, double back) {
    if (part.size() < 3) return;
    for (const HighlightPoint& p : part) parts_.push_back({p.x - back, p.row});
    ends_.push_back(parts_.size());
  };
  rounds_ = static_cast<int>(std::min(static_cast<double>(kMostRounds), std::ceil(over / length)));
  drawn([&](std::span<const HighlightPoint> points) {
    side(points, end_, true, round);
    put(round, 0.0);
    side(points, end_, false, after);
    for (int k = 1; k <= rounds_; ++k) {
      side(after, end_ + k * length, true, round);
      put(round, k * length);
      if (k == rounds_) break;
      round.swap(after);
      side(round, end_ + k * length, false, after);
    }
  });
  finishes_ = end_ + over - rounds_ * length;
  if (ends_.empty()) {  // (a line, or a point: nothing is in it yet)
    ends_.push_back(0);
    times_ = {Time{begins_, end_}, Time{start_, start_ + std::min(over, length)}};
  } else {
    together();
  }
  bounds_.x0 = times_.front().x0, bounds_.x1 = times_.front().x1;
  for (const Time& t : times_) bounds_.x0 = std::min(bounds_.x0, t.x0), bounds_.x1 = std::max(bounds_.x1, t.x1);
  // (As it was drawn: from where it begins on, then from the loop's beginning.)
  std::rotate(times_.begin(), std::find_if(times_.begin(), times_.end(), [&](const Time& t) { return t.x1 >= begins_; }), times_.end());
}

bool HighlightShape::contains(HighlightPoint p) const noexcept {
  if (empty() || p.x < bounds_.x0 || p.x > bounds_.x1 || p.row < bounds_.row0 || p.row > bounds_.row1) return false;
  int winding = 0;
  outlines([&](std::span<const HighlightPoint> points) {
    for (size_t i = 0; i < points.size(); ++i) {
      const HighlightPoint &a = points[i], &b = points[i + 1 < points.size() ? i + 1 : 0];
      if ((a.x <= p.x) == (b.x <= p.x)) continue;
      if (a.row + (p.x - a.x) / (b.x - a.x) * (b.row - a.row) > p.row) winding += b.x > a.x ? 1 : -1;
    }
  });
  return winding != 0;
}

double HighlightShape::area() const {
  std::vector<Stretch> strips;
  double sum = 0.0;
  for (const Time& t : times()) {
    cut(Cut::X, t.x0, (t.x1 - t.x0) / 256.0, t.x0, t.x1, strips);
    for (const Stretch& s : strips) sum += (s.b - s.a) * (s.hi - s.lo);
  }
  return sum;
}

// What is inside along the lines at(k), one for each strip of width `h` from k0 on, in [u0, u1]: put(k, lo, hi), ordered. at(k) is in its strip.
template <class At, class Put>
void HighlightShape::across(Cut along, double from, double h, double u0, double u1, At&& at, Put&& put) const {
  const bool x = along == Cut::X;
  const double k0 = std::floor((u0 - from) / h);
  const auto n = static_cast<int64_t>(std::ceil((u1 - from) / h) - k0);
  if (n <= 0 || n > (int64_t{1} << 20)) return;
  // Every edge with the lines it crosses, twice: counted, then put into their places.
  auto edges = [&](auto&& f) {
    outlines([&](std::span<const HighlightPoint> points) {
      for (size_t i = 0; i < points.size(); ++i) {
        const HighlightPoint &p = points[i], &q = points[i + 1 < points.size() ? i + 1 : 0];
        const double pu = x ? p.x : p.row, qu = x ? q.x : q.row, pv = x ? p.row : p.x, qv = x ? q.row : q.x;
        const double a = std::min(pu, qu), b = std::max(pu, qu);
        if (!(b > a) || b <= u0 || a > u1) continue;
        const auto first = std::clamp<int64_t>(static_cast<int64_t>(std::floor((a - from) / h) - k0), 0, n - 1);
        const auto last = std::clamp<int64_t>(static_cast<int64_t>(std::floor((b - from) / h) - k0), 0, n - 1);
        const double slope = (qv - pv) / (qu - pu);
        for (int64_t k = first; k <= last; ++k)
          if (const double m = at(k0 + static_cast<double>(k)); m >= a && m < b) f(static_cast<size_t>(k), pv + (m - pu) * slope, qu > pu ? 1 : -1);
      }
    });
  };
  first_.assign(static_cast<size_t>(n) + 2, 0);
  edges([&](size_t k, double, int32_t) { ++first_[k + 2]; });
  for (size_t k = 2; k < first_.size(); ++k) first_[k] += first_[k - 1];
  crossings_.resize(first_.back());
  edges([&](size_t k, double v, int32_t way) { crossings_[first_[k + 1]++] = {v, way}; });  // (first_[k]: now where strip k starts)
  for (int64_t k = 0; k < n; ++k) {
    const std::span<Crossing> c = std::span(crossings_).subspan(first_[static_cast<size_t>(k)], first_[static_cast<size_t>(k) + 1] - first_[static_cast<size_t>(k)]);
    for (size_t i = 1; i < c.size(); ++i)  // (two or four of them)
      for (size_t j = i; j > 0 && c[j].at < c[j - 1].at; --j) std::swap(c[j], c[j - 1]);
    int32_t winding = 0;
    double open = 0.0;
    for (const Crossing& i : c) {
      if (winding == 0) open = i.at;
      winding += i.way;
      if (winding == 0 && i.at > open) put(k0 + static_cast<double>(k), open, i.at);
    }
  }
}

void HighlightShape::cut(Cut along, double from, double h, double lo, double hi, std::vector<Stretch>& out) const {
  out.clear();
  if (empty() || !(h > 0.0)) return;
  const bool x = along == Cut::X;
  const double u0 = std::max(lo, x ? bounds_.x0 : bounds_.row0), u1 = std::min(hi, x ? bounds_.x1 : bounds_.row1);
  if (!(u1 > u0)) return;
  const auto start = [&](double k) { return std::max(u0, from + k * h); };
  const auto end = [&](double k) { return std::min(u1, from + (k + 1.0) * h); };
  across(along, from, h, u0, u1, [&](double k) { return 0.5 * (start(k) + end(k)); }, [&](double k, double a, double b) { out.push_back({static_cast<int64_t>(k), start(k), end(k), a, b}); });
}

void HighlightShape::lines(Cut along, double h, std::vector<Stretch>& out) const {
  out.clear();
  if (empty() || !(h > 0.0)) return;
  const bool x = along == Cut::X;
  across(along, -0.5 * h, h, x ? bounds_.x0 : bounds_.row0, x ? bounds_.x1 : bounds_.row1, [&](double k) { return k * h; }, [&](double k, double a, double b) { out.push_back({static_cast<int64_t>(k), k * h, k * h, a, b}); });
}

// ---- the spectrogram -----------------------------------------------------------------------------------------------------

namespace {

// The strips [first, first + n) in `s`, joined where each of them has as many stretches as the others: as high as they are on average.
template <class Put>
void joined(std::span<const HighlightShape::Stretch> s, int64_t first, int64_t n, const Put& put) {
  if (s.empty()) return;
  const auto strips = static_cast<size_t>(n);
  const size_t each = s.size() / strips;
  bool even = each > 0 && s.size() == each * strips;
  for (size_t i = 0; even && i < s.size(); ++i) even = s[i].strip == first + static_cast<int64_t>(i / each);
  if (even || n == 1) {
    const size_t rows = even ? each : s.size();
    for (size_t k = 0; k < rows; ++k) {
      double lo = 0.0, hi = 0.0;
      for (size_t i = k; i < s.size(); i += rows) lo += s[i].lo, hi += s[i].hi;
      const double count = static_cast<double>(s.size() / rows);
      put(s.front().a, s.back().b, lo / count, hi / count);
    }
    return;
  }
  const auto half = static_cast<size_t>(std::partition_point(s.begin(), s.end(), [&](const HighlightShape::Stretch& i) { return i.strip < first + n / 2; }) - s.begin());
  joined(s.first(half), first, n / 2, put);
  joined(s.subspan(half), first + n / 2, n / 2, put);
}

}  // namespace

void regions(const HighlightShape& shape, std::vector<PrintStore::Region>& out, std::vector<HighlightShape::Stretch>& scratch) {
  out.clear();
  if (shape.empty()) return;
  const HighlightShape::Bounds& b = shape.bounds();
  auto put = [&](double x0, double x1, double row0, double row1) {
    PrintStore::Region r;
    r.from = std::llround(x0), r.to = std::llround(x1);
    r.fLo = dsp::sourceRowHz(static_cast<float>(row0)), r.fHi = dsp::sourceRowHz(static_cast<float>(row1));
    if (r.to > r.from && r.fHi > r.fLo) out.push_back(r);
  };
  double time = 0.0, columns = 1.0;
  for (const HighlightShape::Time& t : shape.times()) time += t.x1 - t.x0;
  while (time / (columns * kColumn) > kStrips) columns *= 2.0;
  for (const HighlightShape::Time& t : shape.times()) {
    if (shape.isBox()) {
      put(t.x0, t.x1, b.row0, b.row1);
      continue;
    }
    const auto finer = std::min(static_cast<int64_t>(columns), kFiner);
    shape.cut(HighlightShape::Cut::X, 0.0, columns / static_cast<double>(finer) * kColumn, t.x0, t.x1, scratch);
    const std::span<const HighlightShape::Stretch> all = scratch;
    for (size_t i = 0, end = 0; i < all.size(); i = end) {
      const int64_t first = all[i].strip - ((all[i].strip % finer) + finer) % finer;
      while (end < all.size() && all[end].strip < first + finer) ++end;
      joined(all.subspan(i, end - i), first, finer, put);
    }
  }
}

// ---- the stereo image ----------------------------------------------------------------------------------------------------

void PanMask::set(const HighlightShape& shape) {
  used_ = 0;
  shape.cut(HighlightShape::Cut::Rows, -1.0, 2.0, 0.0, static_cast<double>(kRows), scratch_);
  int64_t point = -1;
  size_t layer = 0;
  for (const HighlightShape::Stretch& s : scratch_) {
    layer = s.strip == point ? layer + 1 : 0;
    point = s.strip;
    if (point < 0 || point >= static_cast<int64_t>(kPanPoints)) continue;
    if (layer == used_) {
      if (used_ == layers_.size()) layers_.emplace_back();
      layers_[used_++] = {};
    }
    Layer& l = layers_[layer];
    const auto i = static_cast<uint32_t>(point);
    const double rows = i == 0 || i == kPanPoints - 1 ? 1.0 : 2.0;  // (at the ends of the axis only one is on it)
    l.lo[i] = static_cast<float>(s.lo), l.hi[i] = static_cast<float>(s.hi);
    l.part[i] = static_cast<float>(std::min(1.0, (s.b - s.a) / rows));
    l.first = std::min(l.first, i & ~7u), l.last = std::max(l.last, (i | 7u) + 1);
  }
}

double PanMask::power(const PanSlice& s) const noexcept {
  if (!s.sounds) return 0.0;
  const __m256 one = _mm256_set1_ps(1.0f), zero = _mm256_setzero_ps(), least = _mm256_set1_ps(kLeastWidth);
  double total = 0.0;
  for (size_t k = 0; k < used_; ++k) {
    const Layer& l = layers_[k];
    __m256 sum = zero;
    for (uint32_t i = l.first; i < l.last; i += 8) {
      const __m256 pos = _mm256_load_ps(s.pos.data() + i), half = _mm256_max_ps(_mm256_load_ps(s.width.data() + i), least);
      const __m256 a = _mm256_max_ps(_mm256_sub_ps(pos, half), _mm256_sub_ps(zero, one)), b = _mm256_min_ps(_mm256_add_ps(pos, half), one);
      const __m256 in = _mm256_max_ps(zero, _mm256_sub_ps(_mm256_min_ps(b, _mm256_load_ps(l.hi.data() + i)), _mm256_max_ps(a, _mm256_load_ps(l.lo.data() + i))));
      const __m256 part = _mm256_mul_ps(_mm256_div_ps(in, _mm256_sub_ps(b, a)), _mm256_load_ps(l.part.data() + i));
      sum = _mm256_fmadd_ps(part, _mm256_load_ps(s.power.data() + i), sum);
    }
    alignas(32) float each[8];
    _mm256_store_ps(each, sum);
    for (const float v : each) total += static_cast<double>(v);
  }
  return total;
}

// ---- the shares ----------------------------------------------------------------------------------------------------------

void HighlightShares::finish() {
  power = 0.0;
  missing = rows.empty() ? 0.0f : 1.0f;
  gaveUp = 0.0f;
  for (const SourceShare& r : rows) {
    power += r.power;
    if (r.missing < missing || (r.missing == missing && r.gaveUp > gaveUp)) missing = r.missing, gaveUp = r.gaveUp;
  }
  for (SourceShare& r : rows) r.share = power > 0.0 ? static_cast<float>(r.power / power) : 0.0f;
  std::stable_sort(rows.begin(), rows.end(), [](const SourceShare& a, const SourceShare& b) { return a.power > b.power; });
}

void coverage(const PrintStore::View& view, uint32_t source, uint32_t revision, int64_t c0, int64_t c1, SourceShare& out, const StillRights* still) {
  c0 = std::max<int64_t>(c0, 0);
  out.missing = out.gaveUp = out.outdated = 0.0f;
  if (c1 <= c0) return;
  int64_t printed = 0, gone = 0, old = 0;
  view.blocks(source, c0, c1, 0, [&](const PrintStore::Block& b) {
    const int64_t from = std::max(c0, b.column), to = std::min(c1, b.column + PrintStore::kChunkColumns);
    for (int64_t c = from; c < to; ++c) {
      // (Its fine columns were dropped: the revisions of the coarse ones do not say what is missing.)
      const uint32_t r = b.level == 0 ? b.revisions[c - b.column].load(std::memory_order_relaxed) : view.revision(source, c);
      printed += r != 0 ? 1 : 0;
      gone += r == 0 && view.gaveUp(source, c) ? 1 : 0;
      old += r != 0 && outdatedPrint(r, revision, still, static_cast<double>(c * PrintStore::kColumnTicks), static_cast<double>((c + 1) * PrintStore::kColumnTicks)) ? 1 : 0;
    }
  });
  const auto all = static_cast<double>(c1 - c0);
  out.missing = static_cast<float>(static_cast<double>(c1 - c0 - printed) / all);
  out.gaveUp = static_cast<float>(static_cast<double>(gone) / all);
  out.outdated = static_cast<float>(static_cast<double>(old) / all);
}

void percents(std::span<const float> parts, std::span<int> out) {
  int left = 100;
  float sum = 0.0f;
  for (size_t i = 0; i < parts.size(); ++i) {
    out[i] = static_cast<int>(100.0f * parts[i]);
    left -= out[i];
    sum += parts[i];
  }
  if (!(sum > 0.0f)) return;
  // (A handful of rows: the largest remainder that has not had its one yet, again and again.)
  for (size_t round = 0; left > 0 && round < parts.size(); ++round, --left) {
    size_t best = parts.size();
    float most = -1.0f;
    for (size_t i = 0; i < parts.size(); ++i) {
      const float rest = 100.0f * parts[i] - static_cast<float>(out[i]);
      if (rest < 1.0f && rest > most && parts[i] >= 0.005f) most = rest, best = i;
    }
    if (best == parts.size()) break;
    ++out[best];
  }
}

// ---- the last second -----------------------------------------------------------------------------------------------------

void PlayedLately::push(double now, double tick, double ticksPerSecond, Loop loop, uint32_t stamp) noexcept {
  const double t = std::exchange(last_, now), from = std::exchange(tick_, tick);
  const uint32_t since = std::exchange(stamp_, stamp);
  if (t < 0.0 || !(now > t)) return;
  // What playing on for that long can have covered; anything else was a jump.
  const double most = 2.0 * (now - t) * ticksPerSecond + 0.05 * ticksPerSecond;
  if (tick > from && tick - from <= most) {
    add({t, now, from, tick, since});
  } else if (tick < from && loop.end > loop.start && from <= loop.end && tick >= loop.start && loop.end - from + tick - loop.start <= most) {
    const double all = loop.end - from + tick - loop.start, turn = all > 0.0 ? t + (now - t) * (loop.end - from) / all : t;
    if (turn > t) add({t, turn, from, loop.end, since});
    if (now > turn) add({turn, now, loop.start, tick, since});
  }
}

}  // namespace pq::views::visualizer
