#include "pq/ui/text_outline.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace pq::ui {

namespace {

struct Edge {
  Vec2 a, b;  // a.y < b.y
  int wind;
  float at(float y) const noexcept { return y <= a.y ? a.x : y >= b.y ? b.x : a.x + (b.x - a.x) * ((y - a.y) / (b.y - a.y)); }
};
// Ink between two edges from height `y` on.
struct Open {
  uint32_t left, right;
  float y;
};

}  // namespace

void TextOutline::add(std::span<const Vec2> contour, std::span<const uint32_t> ends) {
  thread_local std::vector<Edge> edges;
  thread_local std::vector<float> levels;
  thread_local std::vector<Open> open, next;
  thread_local std::vector<std::pair<float, uint32_t>> cut;
  edges.clear(), levels.clear(), open.clear();
  const auto firstPoint = static_cast<uint32_t>(points.size());
  Letter l;
  l.x0 = l.y0 = 1e30f, l.x1 = l.y1 = -1e30f;
  float area = 0.0f;
  for (uint32_t c = 0, from = 0; c < ends.size(); from = ends[c++])
    for (uint32_t i = from; i < ends[c]; ++i) {
      const Vec2 p = contour[i], q = contour[i + 1 < ends[c] ? i + 1 : from];
      l.x0 = std::min(l.x0, p.x), l.y0 = std::min(l.y0, p.y), l.x1 = std::max(l.x1, p.x), l.y1 = std::max(l.y1, p.y);
      area += p.x * q.y - q.x * p.y;
      levels.push_back(p.y);
      if (p.y < q.y) edges.push_back({p, q, 1});
      else if (q.y < p.y) edges.push_back({q, p, -1});
    }
  if (edges.empty()) return;
  // The ink, band by band between the heights of the points: from an edge where the winding leaves zero to the one where it is
  // back. A piece goes on while the same two edges bound it.
  std::sort(levels.begin(), levels.end());
  levels.erase(std::unique(levels.begin(), levels.end()), levels.end());
  auto close = [&](const Open& o, float y) {
    const Edge &a = edges[o.left], &b = edges[o.right];
    const auto base = static_cast<uint32_t>(points.size()) - firstPoint;
    points.insert(points.end(), {{a.at(o.y), o.y}, {b.at(o.y), o.y}, {b.at(y), y}, {a.at(y), y}});
    indices.insert(indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
  };
  for (size_t k = 0; k + 1 < levels.size(); ++k) {
    const float y0 = levels[k], y1 = levels[k + 1], mid = 0.5f * (y0 + y1);
    cut.clear();
    for (uint32_t e = 0; e < edges.size(); ++e)
      if (edges[e].a.y <= y0 && edges[e].b.y >= y1) cut.push_back({edges[e].at(mid), e});
    std::sort(cut.begin(), cut.end());
    next.clear();
    int wind = 0;
    uint32_t left = 0;
    for (const auto& [x, e] : cut) {
      const int was = std::exchange(wind, wind + edges[e].wind);
      if (was == 0) left = e;
      else if (wind == 0) next.push_back({left, e, y0});
    }
    for (const Open& o : open) {
      const auto same = std::find_if(next.begin(), next.end(), [&](const Open& n) { return n.left == o.left && n.right == o.right; });
      if (same != next.end()) same->y = o.y;
      else close(o, y0);
    }
    open.swap(next);
  }
  for (const Open& o : open) close(o, levels.back());
  // The rim: out of the ink is the same side of every contour (holes wind the other way round).
  const float out = area > 0.0f ? 1.0f : -1.0f;
  for (uint32_t c = 0, from = 0; c < ends.size(); from = ends[c++]) {
    const uint32_t n = ends[c] - from;
    for (uint32_t i = 0; i < n; ++i) {
      const Vec2 p = contour[from + (i + n - 1) % n], q = contour[from + i], r = contour[from + (i + 1) % n];
      auto normal = [&](Vec2 a, Vec2 b) {
        const float dx = b.x - a.x, dy = b.y - a.y, len = std::hypot(dx, dy);
        return len > 0.0f ? Vec2{out * dy / len, -out * dx / len} : Vec2{0.0f, 0.0f};
      };
      const Vec2 a = normal(p, q), b = normal(q, r);
      const float k = 1.0f / std::max(0.5f, 1.0f + a.x * b.x + a.y * b.y);  // (a corner's: no further than twice as far)
      rim.push_back({q, {(a.x + b.x) * k, (a.y + b.y) * k}});
    }
    ringEnds.push_back(static_cast<uint32_t>(rim.size()));
  }
  l.points = static_cast<uint32_t>(points.size()), l.indices = static_cast<uint32_t>(indices.size());
  l.rim = static_cast<uint32_t>(rim.size()), l.rings = static_cast<uint32_t>(ringEnds.size());
  letters.push_back(l);
}

void drawOutline(DrawList& dl, const TextOutline& text, Vec2 o, float size, Rgba col) {
  if (alphaOf(col) == 0) return;
  constexpr float kSoft = 0.7f;  // px: half there on the edge itself, gone that far outside
  const Rgba half = mulAlpha(col, 0.5f), none = withAlpha(col, 0);
  const Vec2 uv = dl.whiteUv();
  const ClipRect k = dl.clip();
  TextOutline::Letter from;
  for (const TextOutline::Letter& l : text.letters) {
    const TextOutline::Letter f = std::exchange(from, l);
    if (o.x + size * l.x1 + 1.0f < static_cast<float>(k.x0) || o.x + size * l.x0 - 1.0f > static_cast<float>(k.x1) ||
        o.y + size * l.y1 + 1.0f < static_cast<float>(k.y0) || o.y + size * l.y0 - 1.0f > static_cast<float>(k.y1))
      continue;
    const uint32_t nv = l.points - f.points, ni = l.indices - f.indices, nr = l.rim - f.rim;
    const DrawList::PrimSpan p = dl.primReserveSpan(ni + 6 * nr, nv + 2 * nr);
    for (uint32_t i = 0; i < nv; ++i) p.v[i] = {{o.x + size * text.points[f.points + i].x, o.y + size * text.points[f.points + i].y}, uv, col};
    for (uint32_t i = 0; i < ni; ++i) p.i[i] = p.base + text.indices[f.indices + i];
    uint32_t* ix = p.i + ni;
    for (uint32_t i = 0; i < nr; ++i) {
      const TextOutline::Rim& r = text.rim[f.rim + i];
      const Vec2 at{o.x + size * r.p.x, o.y + size * r.p.y};
      p.v[nv + 2 * i] = {at, uv, half};
      p.v[nv + 2 * i + 1] = {{at.x + kSoft * r.out.x, at.y + kSoft * r.out.y}, uv, none};
    }
    for (uint32_t c = f.rings, a = f.rim; c < l.rings; a = text.ringEnds[c++])
      for (uint32_t i = a; i < text.ringEnds[c]; ++i) {
        const uint32_t v = p.base + nv + 2 * (i - f.rim), w = p.base + nv + 2 * ((i + 1 < text.ringEnds[c] ? i + 1 : a) - f.rim);
        *ix++ = v, *ix++ = v + 1, *ix++ = w + 1;
        *ix++ = v, *ix++ = w + 1, *ix++ = w;
      }
  }
}

}  // namespace pq::ui
