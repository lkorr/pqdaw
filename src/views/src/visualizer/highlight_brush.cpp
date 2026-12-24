#include "highlight_brush.h"

#include <immintrin.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace pq::views::visualizer {

namespace {

constexpr float kOutside = -1.0e9f;

// How far p is from the line a – b, squared.
template <class P>
double away2(const P& p, const P& a, const P& b) noexcept {
  const double dx = b.x - a.x, dy = b.y - a.y, len = dx * dx + dy * dy;
  const double t = len > 0.0 ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / len, 0.0, 1.0) : 0.0;
  const double ex = p.x - a.x - t * dx, ey = p.y - a.y - t * dy;
  return ex * ex + ey * ey;
}

// From which of a cell's edges the outline goes to which: 0 below, 1 right, 2 above, 3 left. By its nodes that are inside: 1 below left, 2
// below right, 4 above right, 8 above left. Two of them face to face are two cases: apart, or (+ 16) joined.
struct Way {
  int8_t from = -1, to = -1;
};
constexpr Way kWays[32][2] = {
    {}, {{0, 3}}, {{1, 0}}, {{1, 3}}, {{2, 1}}, {{0, 3}, {2, 1}}, {{2, 0}}, {{2, 3}}, {{3, 2}}, {{0, 2}}, {{1, 0}, {3, 2}}, {{1, 2}}, {{3, 1}}, {{0, 1}}, {{3, 0}}, {},
    {}, {}, {}, {}, {}, {{0, 1}, {2, 3}}, {}, {}, {}, {}, {{3, 0}, {1, 2}}, {}, {}, {}, {}, {}};

}  // namespace

void BrushOutline::begin(double cell, double perX, double perRow) {
  cell_ = cell, perX_ = perX, perRow_ = perRow;
  w_ = h_ = 0;
  f_.clear();
  changed_.reset();
  all_ = true;
}

// Every second node is left. (What they know is in px: it stays right.) They reach as far as before or a node further: nothing painted may
// come to lie at the grid's edge, where an outline would stay open.
void BrushOutline::coarser() {
  if (w_ > 0) {
    const int64_t i0 = i0_ >> 1, j0 = j0_ >> 1;
    const auto w = static_cast<int32_t>(((i0_ + w_) >> 1) - i0 + 1), h = static_cast<int32_t>(((j0_ + h_) >> 1) - j0 + 1);
    spare_.assign(static_cast<size_t>(w) * static_cast<size_t>(h), kOutside);
    for (int32_t j = 0; j < h; ++j) {
      const int64_t y = (j0 + j) * 2 - j0_;
      if (y < 0 || y >= h_) continue;
      for (int32_t i = 0; i < w; ++i)
        if (const int64_t x = (i0 + i) * 2 - i0_; x >= 0 && x < w_) spare_[static_cast<size_t>(j) * static_cast<size_t>(w) + static_cast<size_t>(i)] = f_[static_cast<size_t>(y * w_ + x)];
    }
    f_.swap(spare_);
    i0_ = i0, j0_ = j0, w_ = w, h_ = h;
  }
  cell_ *= 2.0;
  all_ = true;
}

// Nodes over all of that, and one more at every side.
void BrushOutline::room(double x0, double y0, double x1, double y1) {
  for (;; coarser()) {
    int64_t a = static_cast<int64_t>(std::floor(x0 / cell_)) - 1, b = static_cast<int64_t>(std::floor(y0 / cell_)) - 1;
    int64_t c = static_cast<int64_t>(std::ceil(x1 / cell_)) + 2, d = static_cast<int64_t>(std::ceil(y1 / cell_)) + 2;  // (not in it)
    if (w_ > 0 && a >= i0_ && b >= j0_ && c <= i0_ + w_ && d <= j0_ + h_) return;
    if (w_ > 0) {
      // (More than is asked for where it grew: the hand goes on there.)
      const int64_t more = 32;
      a = a < i0_ ? a - more : i0_, b = b < j0_ ? b - more : j0_;
      c = c > i0_ + w_ ? c + more + w_ / 4 : i0_ + w_, d = d > j0_ + h_ ? d + more : j0_ + h_;
    }
    const double nodes = static_cast<double>(c - a) * static_cast<double>(d - b);
    if (!(nodes <= static_cast<double>(kMost))) continue;
    const auto w = static_cast<int32_t>(c - a), h = static_cast<int32_t>(d - b);
    spare_.assign(static_cast<size_t>(w) * static_cast<size_t>(h), kOutside);
    for (int32_t j = 0; j < h_; ++j)
      std::copy_n(f_.begin() + static_cast<std::ptrdiff_t>(j) * w_, w_, spare_.begin() + static_cast<std::ptrdiff_t>(j0_ - b + j) * w + static_cast<std::ptrdiff_t>(i0_ - a));
    f_.swap(spare_);
    i0_ = a, j0_ = b, w_ = w, h_ = h;
    return;
  }
}

void BrushOutline::touched(double x0, double y0, double x1, double y1) {
  if (!changed_) changed_ = Box{x0, y0, x1, y1};
  else changed_ = Box{std::min(changed_->x0, x0), std::min(changed_->y0, y0), std::max(changed_->x1, x1), std::max(changed_->y1, y1)};
}

std::optional<BrushOutline::Box> BrushOutline::changed() {
  std::optional<Box> out;
  if (!std::exchange(all_, false) && changed_) {
    const double block = static_cast<double>(kBlock) * cell_;
    out = Box{std::floor(changed_->x0 / block) * block, std::floor(changed_->y0 / block) * block, std::ceil(changed_->x1 / block) * block, std::ceil(changed_->y1 / block) * block};
  }
  changed_.reset();
  return out;
}

void BrushOutline::add(HighlightPoint a, HighlightPoint b, double radius, const Limits& limits) {
  const Px p{a.x * perX_, a.row * perRow_}, q{b.x * perX_, b.row * perRow_};
  // (Every node next to one that is inside has to know how far outside it is.)
  const auto reach = [&] { return radius + cell_; };
  room(std::min(p.x, q.x) - reach(), std::min(p.y, q.y) - reach(), std::max(p.x, q.x) + reach(), std::max(p.y, q.y) + reach());
  const double r = std::max(radius, 0.75 * cell_);  // (cells that got so wide lose nothing that is thinner)
  const auto i0 = static_cast<int32_t>(static_cast<int64_t>(std::floor((std::min(p.x, q.x) - r) / cell_)) - i0_), i1 = static_cast<int32_t>(static_cast<int64_t>(std::ceil((std::max(p.x, q.x) + r) / cell_)) - i0_);
  const auto j0 = static_cast<int32_t>(static_cast<int64_t>(std::floor((std::min(p.y, q.y) - r) / cell_)) - j0_), j1 = static_cast<int32_t>(static_cast<int64_t>(std::ceil((std::max(p.y, q.y) + r) / cell_)) - j0_);
  // (From p on: small numbers.)
  const auto dx = static_cast<float>(q.x - p.x), dy = static_cast<float>(q.y - p.y), c = static_cast<float>(cell_), rad = static_cast<float>(r);
  const float len = dx * dx + dy * dy, per = len > 0.0f ? 1.0f / len : 0.0f;
  const auto left = static_cast<float>(static_cast<double>(i0_) * cell_ - p.x), low = static_cast<float>(static_cast<double>(j0_) * cell_ - p.y);
  const auto x0 = static_cast<float>(limits.x0 - p.x), x1 = static_cast<float>(limits.x1 - p.x), y0 = static_cast<float>(limits.y0 - p.y), y1 = static_cast<float>(limits.y1 - p.y);
  for (int32_t j = std::max(0, j0); j <= std::min(h_ - 1, j1); ++j) {
    float* const row = f_.data() + static_cast<std::ptrdiff_t>(j) * w_;
    const float y = low + static_cast<float>(j) * c, within = std::min(y - y0, y1 - y);
    for (int32_t i = std::max(0, i0); i <= std::min(w_ - 1, i1); ++i) {
      const float x = left + static_cast<float>(i) * c;
      const float t = std::min(1.0f, std::max(0.0f, (x * dx + y * dy) * per)), ex = x - t * dx, ey = y - t * dy;
      const float in = std::min(std::min(rad - std::sqrt(ex * ex + ey * ey), within), std::min(x - x0, x1 - x));
      row[i] = std::max(row[i], in);
    }
  }
  touched(std::min(p.x, q.x) - reach(), std::min(p.y, q.y) - reach(), std::max(p.x, q.x) + reach(), std::max(p.y, q.y) + reach());
}

void BrushOutline::add(const HighlightShape& shape) {
  if (shape.empty()) return;
  const HighlightShape::Bounds& b = shape.bounds();
  room(b.x0 * perX_ - cell_, b.row0 * perRow_ - cell_, b.x1 * perX_ + cell_, b.row1 * perRow_ + cell_);
  // How far each node is from its nearest edge, if that is one cell at most …
  spare_.assign(f_.size(), std::numeric_limits<float>::max());
  shape.outlines([&](std::span<const HighlightPoint> points) {
    for (size_t k = 0; k < points.size(); ++k) {
      const HighlightPoint &from = points[k], &to = points[k + 1 < points.size() ? k + 1 : 0];
      const Px p{from.x * perX_, from.row * perRow_}, q{to.x * perX_, to.row * perRow_};
      const auto i0 = static_cast<int64_t>(std::floor(std::min(p.x, q.x) / cell_)) - 1, i1 = static_cast<int64_t>(std::ceil(std::max(p.x, q.x) / cell_)) + 1;
      const auto j0 = static_cast<int64_t>(std::floor(std::min(p.y, q.y) / cell_)) - 1, j1 = static_cast<int64_t>(std::ceil(std::max(p.y, q.y) / cell_)) + 1;
      for (int64_t j = std::max(j0, j0_); j <= std::min(j1, j0_ + h_ - 1); ++j)
        for (int64_t i = std::max(i0, i0_); i <= std::min(i1, i0_ + w_ - 1); ++i) {
          float& least = spare_[static_cast<size_t>((j - j0_) * w_ + (i - i0_))];
          least = std::min(least, static_cast<float>(away2(Px{static_cast<double>(i) * cell_, static_cast<double>(j) * cell_}, p, q)));
        }
    }
  });
  // … and on which side of it.
  const float most = 2.0f * static_cast<float>(cell_);
  for (float& d : spare_) d = -std::min(most, std::sqrt(d));
  shape.lines(HighlightShape::Cut::Rows, cell_ / perRow_, lines_);
  for (const HighlightShape::Stretch& s : lines_) {
    const int64_t j = s.strip - j0_;
    if (j < 0 || j >= h_) continue;
    const auto a = std::max<int64_t>(0, static_cast<int64_t>(std::ceil(s.lo * perX_ / cell_)) - i0_), z = std::min<int64_t>(w_ - 1, static_cast<int64_t>(std::floor(s.hi * perX_ / cell_)) - i0_);
    for (int64_t i = a; i <= z; ++i) spare_[static_cast<size_t>(j * w_ + i)] = std::max(1e-6f, -spare_[static_cast<size_t>(j * w_ + i)]);
  }
  for (size_t n = 0; n < f_.size(); ++n) f_[n] = std::max(f_[n], spare_[n]);
  touched(b.x0 * perX_ - cell_, b.row0 * perRow_ - cell_, b.x1 * perX_ + cell_, b.row1 * perRow_ + cell_);
}

BrushOutline::Px BrushOutline::placeOf(int32_t edge) const noexcept {
  const int32_t n = edge >> 1, i = n % w_, j = n / w_;
  const bool up = (edge & 1) != 0;
  const auto k = static_cast<size_t>(n);
  // (No two places are further apart in what they know than they are: what a node outside does not know is no less than that.)
  float a = f_[k], b = f_[up ? k + static_cast<size_t>(w_) : k + 1];
  const auto c = static_cast<float>(cell_);
  if (a > 0.0f) b = std::max(b, a - c);
  else a = std::max(a, b - c);
  const double t = a == b ? 0.5 : std::clamp(static_cast<double>(a) / (static_cast<double>(a) - static_cast<double>(b)), 0.0, 1.0);
  return {(static_cast<double>(i0_ + i) + (up ? 0.0 : t)) * cell_, (static_cast<double>(j0_ + j) + (up ? t : 0.0)) * cell_};
}

// Of the outline's points between two that stay, those that do too.
void BrushOutline::keep(size_t from, size_t to) {
  const size_t n = way_.size();
  size_t most = 0;
  double apart = kLeast * kLeast;
  for (size_t i = from + 1; i < to; ++i)
    if (const double d = away2(way_[i % n], way_[from % n], way_[to % n]); d > apart) apart = d, most = i;
  if (most == 0) return;
  kept_[most % n] = 1;
  keep(from, most), keep(most, to);
}

void BrushOutline::trace() {
  points_.clear(), ends_.clear();
  if (w_ < 2 || h_ < 2) return;
  const auto w = static_cast<size_t>(w_), h = static_cast<size_t>(h_);
  if (next_.size() < 2 * w * h) next_.assign(2 * w * h, -1);
  // Where one node of a cell is inside and another one is not.
  const size_t words = (w + 31) / 32;
  in_.assign(words * h, 0);
  const __m256 zero = _mm256_setzero_ps();
  for (size_t j = 0; j < h; ++j) {
    const float* const row = f_.data() + j * w;
    uint32_t* const bits = in_.data() + j * words;
    size_t i = 0;
    for (; i + 8 <= w; i += 8) bits[i / 32] |= static_cast<uint32_t>(_mm256_movemask_ps(_mm256_cmp_ps(_mm256_loadu_ps(row + i), zero, _CMP_GT_OQ))) << (i % 32);
    for (; i < w; ++i) bits[i / 32] |= static_cast<uint32_t>(row[i] > 0.0f) << (i % 32);
  }
  const auto inside = [&](size_t i, size_t j) { return (in_[j * words + i / 32] >> (i % 32)) & 1u; };
  starts_.clear();
  for (size_t j = 0; j + 1 < h; ++j)
    for (size_t k = 0; k < words; ++k) {
      const uint32_t a = in_[j * words + k], b = in_[(j + 1) * words + k];
      const uint32_t a1 = (a >> 1) | (k + 1 < words ? in_[j * words + k + 1] << 31 : 0u), b1 = (b >> 1) | (k + 1 < words ? in_[(j + 1) * words + k + 1] << 31 : 0u);
      for (uint32_t mixed = (a | b | a1 | b1) & ~(a & b & a1 & b1); mixed != 0; mixed &= mixed - 1) {
        const size_t i = 32 * k + static_cast<size_t>(_tzcnt_u32(mixed));
        if (i + 1 >= w) break;
        uint32_t code = inside(i, j) | inside(i + 1, j) << 1 | inside(i + 1, j + 1) << 2 | inside(i, j + 1) << 3;
        const size_t n = j * w + i;
        if ((code == 5 || code == 10) && std::max(f_[n], -static_cast<float>(cell_)) + std::max(f_[n + 1], -static_cast<float>(cell_)) + std::max(f_[n + w], -static_cast<float>(cell_)) + std::max(f_[n + w + 1], -static_cast<float>(cell_)) > 0.0f) code += 16;
        const auto at = static_cast<int32_t>(2 * n);
        const int32_t edges[4] = {at, at + 3, at + static_cast<int32_t>(2 * w), at + 1};
        for (const Way& g : kWays[code])
          if (g.from >= 0) next_[static_cast<size_t>(edges[g.from])] = edges[g.to], starts_.push_back(edges[g.from]);
      }
    }
  for (const int32_t start : starts_) {
    if (next_[static_cast<size_t>(start)] < 0) continue;
    way_.clear(), on_.clear();
    for (int32_t e = start; next_[static_cast<size_t>(e)] >= 0;) {
      const int32_t n = e >> 1;
      const int64_t line = (e & 1) != 0 ? i0_ + n % w_ : j0_ + n / w_;
      if (((line % kBlock) + kBlock) % kBlock == 0) on_.push_back(way_.size());
      way_.push_back(placeOf(e));
      e = std::exchange(next_[static_cast<size_t>(e)], -1);
    }
    const size_t n = way_.size();
    double area = 0.0;
    for (size_t i = 0; i < n; ++i) {
      const Px &a = way_[i], &b = way_[i + 1 < n ? i + 1 : 0];
      area += (a.x - way_[0].x) * (b.y - way_[0].y) - (b.x - way_[0].x) * (a.y - way_[0].y);
    }
    if (!(std::fabs(area) > cell_ * cell_)) continue;  // (a crack between two strokes, a speck)
    if (on_.size() < 2) {  // it lies within one block: from its leftmost point to the one that is farthest from there
      size_t a = 0, z = 0;
      for (size_t i = 1; i < n; ++i)
        if (way_[i].x < way_[a].x || (way_[i].x == way_[a].x && way_[i].y < way_[a].y)) a = i;
      const auto apart = [&](size_t i) { return std::hypot(way_[i].x - way_[a].x, way_[i].y - way_[a].y); };
      for (size_t i = 0; i < n; ++i)
        if (apart(i) > apart(z)) z = i;
      on_ = {std::min(a, z), std::max(a, z)};
      if (a == z) continue;
    }
    kept_.assign(n, 0);
    for (size_t i = 0; i < on_.size(); ++i) {
      kept_[on_[i]] = 1;
      keep(on_[i], i + 1 < on_.size() ? on_[i + 1] : on_[0] + n);
    }
    for (size_t i = 0; i < n; ++i)
      if (kept_[i] != 0) points_.push_back({way_[i].x / perX_, way_[i].y / perRow_});
    ends_.push_back(points_.size());
  }
}

void BrushOutline::outlines(HighlightShape& out) {
  trace();
  out.set(points_, ends_);
}

}  // namespace pq::views::visualizer
