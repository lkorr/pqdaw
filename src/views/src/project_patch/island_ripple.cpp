// PL.3: the field round an island and the light of the lines that run out of it (island_ripple.h).

#include "pq/views/project_patch/island_ripple.h"

#include <algorithm>
#include <cmath>

namespace pq::views::project_patch {

using graph::Point2;

namespace {

constexpr float kFar = 1e9f;
constexpr size_t kMostPoints = size_t{1} << 20;     // of the grid: wider triangles rather than more

}  // namespace

// The distances on a grid: each stretch of the line writes to the points near it, so the cost goes with the line's length, not with
// the island's area. The sign by how often a row crosses the line.
void RippleBuilder::build(std::span<const Point2> line, float reach, float cell, RippleField& out) {
  out.clear();
  if (line.size() < 4 || !(reach > 0.0f) || !(cell > 0.0f)) return;
  float x0 = kFar, y0 = kFar, x1 = -kFar, y1 = -kFar;
  for (const Point2 p : line) x0 = std::min(x0, p.x), y0 = std::min(y0, p.y), x1 = std::max(x1, p.x), y1 = std::max(y1, p.y);
  const float room = reach + 2.0f * cell;
  x0 -= room, y0 -= room, x1 += room, y1 += room;
  while (std::ceil((x1 - x0) / cell + 1.0f) * std::ceil((y1 - y0) / cell + 1.0f) > static_cast<float>(kMostPoints)) cell *= 1.5f;
  const size_t nx = static_cast<size_t>(std::ceil((x1 - x0) / cell)) + 1, ny = static_cast<size_t>(std::ceil((y1 - y0) / cell)) + 1;
  near_.assign(nx * ny, kFar);
  const float wide = reach + 1.5f * cell;  // (all four corners of a cell the reach goes through)
  const auto from = [&](float v, float at0) { return static_cast<size_t>(std::max(0.0f, std::floor((v - at0) / cell))); };
  for (size_t i = 0; i + 1 < line.size(); ++i) {
    const Point2 a = line[i], b = line[i + 1];
    const float dx = b.x - a.x, dy = b.y - a.y, len2 = dx * dx + dy * dy, inv = len2 > 0.0f ? 1.0f / len2 : 0.0f;
    const size_t c0 = from(std::min(a.x, b.x) - wide, x0), c1 = std::min(nx - 1, from(std::max(a.x, b.x) + wide, x0) + 1);
    const size_t r0 = from(std::min(a.y, b.y) - wide, y0), r1 = std::min(ny - 1, from(std::max(a.y, b.y) + wide, y0) + 1);
    for (size_t r = r0; r <= r1; ++r) {
      const float y = y0 + static_cast<float>(r) * cell - a.y;
      float* const row = near_.data() + r * nx;
      for (size_t c = c0; c <= c1; ++c) {
        const float x = x0 + static_cast<float>(c) * cell - a.x, t = std::clamp((x * dx + y * dy) * inv, 0.0f, 1.0f);
        const float ex = x - t * dx, ey = y - t * dy;
        row[c] = std::min(row[c], ex * ex + ey * ey);
      }
    }
  }
  for (size_t r = 0; r < ny; ++r) {
    const float y = y0 + static_cast<float>(r) * cell;
    cross_.clear();
    for (size_t i = 0; i + 1 < line.size(); ++i)
      if ((line[i].y <= y) != (line[i + 1].y <= y))
        cross_.push_back(line[i].x + (line[i + 1].x - line[i].x) * (y - line[i].y) / (line[i + 1].y - line[i].y));
    std::sort(cross_.begin(), cross_.end());
    size_t k = 0;
    float* const row = near_.data() + r * nx;
    for (size_t c = 0; c < nx; ++c) {
      const float x = x0 + static_cast<float>(c) * cell;
      while (k < cross_.size() && cross_[k] <= x) ++k;
      if (row[c] < kFar) row[c] = std::sqrt(row[c]) * ((k & 1) != 0 ? -1.0f : 1.0f);
    }
  }
  index_.assign(nx * ny, UINT32_MAX);
  at_.clear(), away_.clear(), triangles_.clear();
  const auto point = [&](size_t c, size_t r) {
    uint32_t& at = index_[r * nx + c];
    if (at == UINT32_MAX) {
      at = static_cast<uint32_t>(at_.size());
      at_.push_back({x0 + static_cast<float>(c) * cell, y0 + static_cast<float>(r) * cell});
      away_.push_back(near_[r * nx + c]);
    }
    return at;
  };
  const auto triangle = [&](uint32_t a, uint32_t b, uint32_t c) {
    triangles_.push_back({std::min({away_[a], away_[b], away_[c]}), {a, b, c}});
  };
  for (size_t r = 0; r + 1 < ny; ++r)
    for (size_t c = 0; c + 1 < nx; ++c) {
      const float a = near_[r * nx + c], b = near_[r * nx + c + 1], d = near_[(r + 1) * nx + c], e = near_[(r + 1) * nx + c + 1];
      const float most = std::max({a, b, d, e});
      if (most >= kFar || most <= 0.0f || std::min({a, b, d, e}) >= reach) continue;
      const uint32_t p = point(c, r), q = point(c + 1, r), s = point(c, r + 1), t = point(c + 1, r + 1);
      // Cut along the more even of the two diagonals: the lines cross the cell with the smaller step.
      if (std::fabs(a - e) <= std::fabs(b - d)) triangle(p, q, t), triangle(p, t, s);
      else triangle(p, q, s), triangle(q, t, s);
    }
  // The nearest first, and the points in the order they come in: a paint takes as many of both as its lines reach (within).
  std::sort(triangles_.begin(), triangles_.end(), [](const Triangle& a, const Triangle& b) { return a.from != b.from ? a.from < b.from : a.p < b.p; });
  index_.assign(at_.size(), UINT32_MAX);
  for (const Triangle& t : triangles_) {
    for (const uint32_t i : t.p) {
      if (index_[i] == UINT32_MAX) {
        index_[i] = static_cast<uint32_t>(out.at.size());
        out.at.push_back(at_[i]);
        out.away.push_back(away_[i]);
      }
      out.indices.push_back(index_[i]);
    }
    out.from.push_back(t.from);
    out.upTo.push_back(static_cast<uint32_t>(out.at.size()));
  }
  out.reach = reach;
}

RippleField::Part RippleField::within(float dist) const noexcept {
  const auto n = static_cast<uint32_t>(std::lower_bound(from.begin(), from.end(), dist) - from.begin());
  return n > 0 ? Part{upTo[n - 1], 3 * n} : Part{};
}

void rippleRow(std::span<uint8_t> rgba, std::span<const float> light, float spaces, float moved, float share) {
  const float wide = std::clamp(share, 0.01f, 0.5f), step = spaces / static_cast<float>(kRippleTexels);
  for (uint32_t i = 0; i < kRippleTexels; ++i) {
    const float t = (static_cast<float>(i) + 0.5f) / static_cast<float>(kRippleTexels);
    // The lines are where a whole number of spaces lies behind `moved`: a smooth hump each.
    const float at = (static_cast<float>(i) + 0.5f) * step - moved, off = std::fabs(at - std::round(at));
    const float hump = off < wide ? std::cos(1.5707963f * off / wide) : 0.0f;
    const bool end = i == 0 || i + 1 == kRippleTexels;
    rgba[4 * i] = rgba[4 * i + 1] = rgba[4 * i + 2] = 255;
    rgba[4 * i + 3] = end ? uint8_t{0} : static_cast<uint8_t>(255.0f * hump * hump * (1.0f - t) * std::clamp(light[i], 0.0f, 1.0f) + 0.5f);
  }
}

}  // namespace pq::views::project_patch
