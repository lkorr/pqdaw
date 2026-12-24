#include "turn_land.h"

#include <immintrin.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace pq::views::visualizer {

namespace {
constexpr float kOn = 1e-4f;       // this near to the surface is on it
constexpr float kBefore = 0.03f;   // … and by this much it may lie under what is drawn before it and still be seen (its own slope)

// v[i] = the most of v[i … i + kSpan − 1], by doubling, eight at once (what is read is not written yet). Behind the n that are
// wanted `v` has kSpan + 7 more, the last eight of them of no effect on `most`.
template <size_t kSpan, class Most>
void slide(float* v, size_t n, Most most) noexcept {
  const auto pass = [&](size_t end, size_t by) noexcept {
    for (size_t i = 0; i < end; i += 8) _mm256_storeu_ps(v + i, most(_mm256_loadu_ps(v + i), _mm256_loadu_ps(v + i + by)));
  };
  size_t has = 1;
  for (; 2 * has <= kSpan; has *= 2) pass(n + kSpan - 2 * has, has);
  if (const size_t rest = kSpan - has; rest != 0) pass(n, rest);
}
}  // namespace

void Land::put(uint32_t slot, const float* heights) {
  constexpr size_t kSlots = ui::kTerrainSlots + 1;
  if (cloth_.empty()) cloth_.assign(kSlots * kRows, 0.0f), tops_.assign(kSlots * (kRows / kBlock), 0.0f);
  static_assert(kBlock == 8 && kRows % 8 == 0);
  float *top = tops_.data() + size_t{slot} * (kRows / kBlock), highest = 0.0f;
  for (uint32_t r = 0; r < kRows; r += kBlock) {
    const __m256 v = _mm256_loadu_ps(heights + r);
    __m128 h = _mm_max_ps(_mm256_castps256_ps128(v), _mm256_extractf128_ps(v, 1));
    h = _mm_max_ps(h, _mm_movehl_ps(h, h));
    *top = std::min(1.0f, _mm_cvtss_f32(_mm_max_ss(h, _mm_movehdup_ps(h))));
    highest = std::max(highest, *top++);
  }
  top_[slot] = highest;
  // The gaps filled: the highest within kGap rows, and of that the lowest within as many.
  constexpr size_t kSpan = 2 * kGap + 1;
  std::array<float, kRows + 2 * kGap + kSpan + 7> filled;
  std::fill(filled.begin(), filled.end(), 0.0f);
  std::copy_n(heights, kRows, filled.begin() + 2 * kGap);  // (as many again before it: those of the row before the first)
  slide<kSpan>(filled.data(), kRows + 2 * kGap, [](__m256 a, __m256 b) noexcept { return _mm256_max_ps(a, b); });
  // (now filled[i]: the highest around row i − kGap; over the ends of the axis there is nothing lower than what is there)
  std::fill_n(filled.begin(), kGap, 2.0f), std::fill(filled.begin() + kGap + kRows, filled.end(), 2.0f);
  slide<kSpan>(filled.data(), kRows, [](__m256 a, __m256 b) noexcept { return _mm256_min_ps(a, b); });
  // Down from every height, kFall a row to both sides: by doubling too, 1 / kFall = 50 rows are the furthest that anything reaches.
  constexpr size_t kReach = 64;
  static_assert(static_cast<float>(kReach) * kFall > 1.0f);
  alignas(32) std::array<float, kReach + kRows + kReach> padded;
  std::fill_n(padded.begin(), kReach, -2.0f), std::fill(padded.begin() + kReach + kRows, padded.end(), -2.0f);
  float* const v = padded.data() + kReach;
  std::copy_n(heights, kRows, v);
  for (size_t d = 1; d < kReach; d *= 2) {  // (from the last row on: what is read is not written yet)
    const __m256 fall = _mm256_set1_ps(kFall * static_cast<float>(d));
    for (size_t r = kRows; r != 0;) {
      r -= 8;
      _mm256_store_ps(v + r, _mm256_max_ps(_mm256_load_ps(v + r), _mm256_sub_ps(_mm256_loadu_ps(v + r - d), fall)));
    }
  }
  for (size_t d = 1; d < kReach; d *= 2) {
    const __m256 fall = _mm256_set1_ps(kFall * static_cast<float>(d));
    for (size_t r = 0; r < kRows; r += 8) _mm256_store_ps(v + r, _mm256_max_ps(_mm256_load_ps(v + r), _mm256_sub_ps(_mm256_loadu_ps(v + r + d), fall)));
  }
  float* const cloth = cloth_.data() + size_t{slot} * kRows;
  for (size_t r = 0; r < kRows; r += 8) _mm256_storeu_ps(cloth + r, _mm256_min_ps(_mm256_load_ps(v + r), _mm256_loadu_ps(filled.data() + r)));
}

void Land::lay(std::span<const ui::TerrainRow> rows, std::span<const ui::TerrainRowLook> looks, const turn::Lens& view, const turn::Across& across) {
  rows_.resize(std::min(rows.size(), looks.size()));
  for (size_t i = 0; i < rows_.size(); ++i)
    rows_[i] = {static_cast<uint32_t>(rows[i].slotA + 0.5f), static_cast<uint32_t>(rows[i].slotB + 0.5f), rows[i].mix, rows[i].T, looks[i].rise};
  if (!rows_.empty()) {
    float high = 0.0f;
    for (const Row& r : rows_) high = std::max(high, std::max(top_[r.a], top_[r.b]) * r.rise);
    highest_ = (2.0f * high - 1.0f) * turn::kHeight;
    size_t i = 0;
    for (uint32_t b = 0; b < kBins; ++b) {
      const float T = (2.0f * static_cast<float>(b) + 1.0f) / kBins - 1.0f;
      while (i + 1 < rows_.size() && std::fabs(rows_[i + 1].T - T) <= std::fabs(rows_[i].T - T)) ++i;
      rowIn_[b] = static_cast<uint16_t>(i);
    }
  }
  view_ = view;
  if (across.row0 != across_.row0 || across.row1 != across_.row1 || across.bend != across_.bend) rowsRead_ = false;
  across_ = across;
}

void Land::clear() {
  cloth_ = {}, tops_ = {};
  rows_ = {};
}

float Land::along(const Row& r, uint32_t row, float mix) const noexcept {
  const auto of = [&](uint32_t slot) {
    const float* h = cloth_.data() + size_t{slot} * kRows + row;
    return h[0] + (h[1] - h[0]) * mix;
  };
  float level = of(r.a);
  if (r.mix != 0.0f) level += (of(r.b) - level) * r.mix;
  return (2.0f * std::clamp(level, 0.0f, 1.0f) * r.rise - 1.0f) * turn::kHeight;
}

// The picture's row at F.
float Land::rowAt(float F) const {
  if (!rowsRead_) {  // (rowOf looks for each of them; here once along all rows)
    rowsRead_ = true;
    double row = across_.row0;
    const double step = (across_.row1 - across_.row0) / kRows;
    float f0 = -1.0f, f1 = across_.at(row + step);
    for (uint32_t i = 0; i <= kAcross; ++i) {
      const float f = 2.0f * static_cast<float>(i) / kAcross - 1.0f;
      while (f1 < f && row + step < across_.row1 - 1e-6) row += step, f0 = f1, f1 = across_.at(row + step);
      rowAt_[i] = static_cast<float>(row + step * static_cast<double>(std::clamp((f - f0) / std::max(f1 - f0, 1e-9f), 0.0f, 1.0f)));
    }
  }
  const float x = std::clamp(0.5f * (F + 1.0f), 0.0f, 1.0f) * kAcross;
  const auto i = std::min(static_cast<uint32_t>(x), kAcross - 1);
  return rowAt_[i] + (rowAt_[i + 1] - rowAt_[i]) * (x - static_cast<float>(i));
}

float Land::cloth(float F, float T) const {
  if (rows_.empty() || cloth_.empty()) return -turn::kHeight;
  const float row = std::clamp(rowAt(F) - 0.5f, 0.0f, static_cast<float>(kRows - 1));
  const auto r = std::min(static_cast<uint32_t>(row), kRows - 2);
  const float mix = row - static_cast<float>(r);
  const auto after = std::upper_bound(rows_.begin(), rows_.end(), T, [](float t, const Row& q) { return t < q.T; });
  if (after == rows_.begin()) return along(rows_.front(), r, mix);
  if (after == rows_.end()) return along(rows_.back(), r, mix);
  const Row &a = *(after - 1), &b = *after;
  const float h = along(a, r, mix);
  return h + (along(b, r, mix) - h) * (T - a.T) / (b.T - a.T);
}

// The lens' x w = R₀·p, y w = R₁·p, with p in the box' own lengths, z = R₂·p, and w = 1 − k (z − R₇ p₁), the depth without the height's part.
// The rows of R are a basis and R₁ = 0, so p₁ = R₄ y w + R₇ z, and with it w = (1 − k (1 − R₇²) z) / (1 − k R₇ R₄ y): p is linear in z.
Land::Sight Land::sightOf(ui::Vec2 px) const noexcept {
  const float x = (px.x - view_.cx) / view_.s, y = (view_.cy - px.y) / view_.s, k = view_.perspK, up = view_.R[7];
  Sight s;
  s.over = 1.0f - k * up * view_.R[4] * y;
  if (std::fabs(s.over) < 1e-4f) s.over = 1e-4f;
  const float w0 = 1.0f / s.over, w1 = -k * (1.0f - up * up) * w0;
  for (int i = 0; i < 3; ++i) {
    const float at = view_.R[i] * x + view_.R[3 + i] * y;
    s.A[i] = at * w0 / view_.len[i], s.B[i] = (at * w1 + view_.R[6 + i]) / view_.len[i];
  }
  s.z1 = 4.0f, s.z0 = -4.0f;  // (no corner of the box is as far away)
  return s;
}

bool Land::clip(Sight& s) const noexcept {
  if (rows_.empty()) return false;
  const float lo[3] = {-1.0f, -turn::kHeight, rows_.front().T}, hi[3] = {1.0f, turn::kHeight, rows_.back().T};
  for (int i = 0; i < 3; ++i) {
    if (std::fabs(s.B[i]) < 1e-6f) {
      if (s.A[i] < lo[i] || s.A[i] > hi[i]) return false;
      continue;
    }
    const float a = (lo[i] - s.A[i]) / s.B[i], b = (hi[i] - s.A[i]) / s.B[i];
    s.z1 = std::min(s.z1, std::max(a, b)), s.z0 = std::max(s.z0, std::min(a, b));
  }
  return s.z1 >= s.z0;
}

std::optional<Land::Place> Land::under(ui::Vec2 px) const {
  Sight s = sightOf(px);
  if (cloth_.empty() || !clip(s)) return std::nullopt;
  const auto placeAt = [&](float z) { return Place{s.A[0] + s.B[0] * z, s.A[1] + s.B[1] * z, s.A[2] + s.B[2] * z}; };
  const auto below = [&](const Place& p) { return p.H <= cloth(p.F, p.T) + kOn; };
  const float way = s.z1 - s.z0, box = std::max(rows_.back().T - rows_.front().T, 1e-3f);
  // A step passes at most one of the picture's rows and one of the slices.
  const auto n = static_cast<uint32_t>(std::clamp(std::ceil(way * std::max(std::fabs(s.B[0]) * 0.5f * kRows, std::fabs(s.B[2]) * static_cast<float>(rows_.size()) / box)), 8.0f, 1024.0f));
  float before = s.z1;
  for (uint32_t i = 0; i <= n; ++i) {
    const float z = s.z1 - way * static_cast<float>(i) / static_cast<float>(n);
    if (!below(placeAt(z))) {
      before = z;
      continue;
    }
    if (i == 0) return placeAt(z);
    float a = before, b = z;
    for (int k = 0; k < 12; ++k) {
      const float mid = 0.5f * (a + b);
      (below(placeAt(mid)) ? b : a) = mid;
    }
    return placeAt(b);
  }
  return std::nullopt;  // out at the back or a side, over the land
}

// The level plane through `from`. Seen flatter than kLeast it would run off to bars away within a few pixels: then it rises, away from
// the viewer, until it is seen like that. It still has a horizon, as the view is a perspective one: beyond it the sight lines meet the
// plane behind the viewer. Long before it the way has left the box: there the pointer stays.
Land::Place Land::led(ui::Vec2 px, const Place& from) const {
  if (rows_.empty()) return from;
  const Place p = past(px, from);
  return {std::clamp(p.F, -1.0f, 1.0f), p.H, std::clamp(p.T, rows_.front().T, rows_.back().T)};
}

Land::Place Land::past(ui::Vec2 px, const Place& from) const {
  const float *const to = view_.R + 6, flat = std::hypot(to[0], to[2]);  // towards the viewer
  const float lean = std::max(0.0f, 0.0174533f * kLeast - std::atan2(to[1], flat)), aside = lean > 0.0f ? std::sin(lean) / flat : 0.0f;
  const float up[3] = {aside * to[0] * view_.len[0], std::cos(lean) * view_.len[1], aside * to[2] * view_.len[2]};  // the plane's normal, for places in the box
  const auto steep = [&](const Sight& s) { return up[0] * s.B[0] + up[1] * s.B[1] + up[2] * s.B[2]; };
  const auto even = [&](const Sight& s) { return steep(s) * s.over; };  // (evenly over the screen; 0 at the horizon)
  const ui::Vec2 start = view_(from.F, from.H, from.T);
  const float first = even(sightOf(start)), least = kNear * first;
  Sight s = sightOf(px);
  if (const float d = even(s); d < least) {
    const float way = (first - least) / (first - d);
    s = sightOf({start.x + (px.x - start.x) * way, start.y + (px.y - start.y) * way});
  }
  const float z = (up[0] * (from.F - s.A[0]) + up[1] * (from.H - s.A[1]) + up[2] * (from.T - s.A[2])) / steep(s);
  return {s.A[0] + s.B[0] * z, s.A[1] + s.B[1] * z, s.A[2] + s.B[2] * z};
}

bool Land::seen(const Place& p) const {
  if (tops_.empty() || rows_.empty()) return true;
  Sight s = sightOf(view_(p.F, p.H, p.T));
  if (!clip(s)) return true;
  (void)rowAt(0.0f);  // (there is a table)
  constexpr uint32_t kBlocks = kRows / kBlock;
  // One block of rows or one bin of the time axis after another, towards the viewer; not the one it stands in.
  const float step = 1.0f / std::max({0.5f, std::fabs(s.B[0]) * 0.5f * kBlocks, std::fabs(s.B[2]) * 0.5f * kBins});
  for (float z = view_.depth(p.F, p.H, p.T) + 1.5f * step; z < s.z1; z += step) {
    const float h = s.A[1] + s.B[1] * z;
    if (h > highest_) break;  // over everything
    const auto f = static_cast<uint32_t>(std::clamp(0.5f * (s.A[0] + s.B[0] * z + 1.0f), 0.0f, 1.0f) * kAcross);
    const auto t = static_cast<uint32_t>(std::clamp(0.5f * (s.A[2] + s.B[2] * z + 1.0f), 0.0f, 0.9999f) * kBins);
    const Row& row = rows_[rowIn_[t]];
    const uint32_t block = std::min(static_cast<uint32_t>(rowAt_[f]) / kBlock, kBlocks - 1);
    if (h < (2.0f * tops_[size_t{row.a} * kBlocks + block] * row.rise - 1.0f) * turn::kHeight - kBefore) return false;
  }
  return true;
}

}  // namespace pq::views::visualizer
