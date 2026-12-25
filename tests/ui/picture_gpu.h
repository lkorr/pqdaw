// A software stand-in for the renderer's picture jobs (LOD.1; the views' tests use it too): a triangle rasteriser for draw lists without textures, 2 x 2 box halvings, the
// page copies and a trilinear sampler, all as the GPU path does them (8 bits a channel, premultiplied). It carries out exactly the jobs
// PictureAtlas queued, so a wrong slot, a leaking gutter or a stale level shows as a wrong pixel.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "pq/ui/picture_atlas.h"

namespace pq::test {

struct Px4 {
  float v[4] = {};
};
struct Pic {
  int w = 0, h = 0;
  std::vector<Px4> p;
  Pic() = default;
  Pic(int W, int H) : w(W), h(H), p(static_cast<size_t>(W) * static_cast<size_t>(H)) {}
  Px4& at(int x, int y) { return p[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)]; }
  const Px4& at(int x, int y) const { return p[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)]; }
  Px4 clamped(int x, int y) const { return at(std::clamp(x, 0, w - 1), std::clamp(y, 0, h - 1)); }
};
inline Px4 mix(const Px4& a, const Px4& b, float t) {
  Px4 o;
  for (int i = 0; i < 4; ++i) o.v[i] = a.v[i] + (b.v[i] - a.v[i]) * t;
  return o;
}

// `dl` (white texels only) over `d`, premultiplied, moved by (ox, oy).
inline void raster(Pic& d, const ui::DrawList& dl) {
  const auto vtx = dl.vertices();
  const auto idx = dl.indices();
  for (const ui::DrawCmd& c : dl.commands())
    for (uint32_t t = 0; t + 2 < c.idxCount; t += 3) {
      const ui::Vertex *a = &vtx[idx[c.idxOffset + t]], *b = &vtx[idx[c.idxOffset + t + 1]], *e = &vtx[idx[c.idxOffset + t + 2]];
      float area = (b->pos.x - a->pos.x) * (e->pos.y - a->pos.y) - (b->pos.y - a->pos.y) * (e->pos.x - a->pos.x);
      if (area == 0.0f) continue;
      if (area < 0.0f) std::swap(b, e), area = -area;
      const int x0 = std::max({0, c.clip.x0, static_cast<int>(std::floor(std::min({a->pos.x, b->pos.x, e->pos.x}) - 0.5f))});
      const int y0 = std::max({0, c.clip.y0, static_cast<int>(std::floor(std::min({a->pos.y, b->pos.y, e->pos.y}) - 0.5f))});
      const int x1 = std::min({d.w, c.clip.x1, static_cast<int>(std::ceil(std::max({a->pos.x, b->pos.x, e->pos.x}) + 0.5f))});
      const int y1 = std::min({d.h, c.clip.y1, static_cast<int>(std::ceil(std::max({a->pos.y, b->pos.y, e->pos.y}) + 0.5f))});
      auto edge = [](const ui::Vertex* p, const ui::Vertex* q, float x, float y) { return (q->pos.x - p->pos.x) * (y - p->pos.y) - (q->pos.y - p->pos.y) * (x - p->pos.x); };
      auto owns = [](const ui::Vertex* p, const ui::Vertex* q) { return q->pos.y < p->pos.y || (q->pos.y == p->pos.y && q->pos.x > p->pos.x); };  // a shared edge once
      const bool oa = owns(b, e), ob = owns(e, a), oe = owns(a, b);
      for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
          const float px = static_cast<float>(x) + 0.5f, py = static_cast<float>(y) + 0.5f;
          const float wa = edge(b, e, px, py), wb = edge(e, a, px, py), we = edge(a, b, px, py);
          if (wa < 0 || wb < 0 || we < 0 || (wa == 0 && !oa) || (wb == 0 && !ob) || (we == 0 && !oe)) continue;
          float s[4];
          for (int k = 0; k < 4; ++k)
            s[k] = (static_cast<float>(a->col >> (8 * k) & 255) * wa + static_cast<float>(b->col >> (8 * k) & 255) * wb + static_cast<float>(e->col >> (8 * k) & 255) * we) / area;
          const float al = s[3] / 255.0f;
          Px4& q = d.at(x, y);
          for (int k = 0; k < 3; ++k) q.v[k] = std::floor(s[k] * al + q.v[k] * (1.0f - al) + 0.5f);
          q.v[3] = std::floor(s[3] + q.v[3] * (1.0f - al) + 0.5f);
        }
    }
}
inline Pic halve(const Pic& s) {
  Pic d(std::max(1, s.w / 2), std::max(1, s.h / 2));
  for (int y = 0; y < d.h; ++y)
    for (int x = 0; x < d.w; ++x)
      for (int k = 0; k < 4; ++k)
        d.at(x, y).v[k] = std::floor((s.clamped(2 * x, 2 * y).v[k] + s.clamped(2 * x + 1, 2 * y).v[k] + s.clamped(2 * x, 2 * y + 1).v[k] + s.clamped(2 * x + 1, 2 * y + 1).v[k]) / 4.0f + 0.5f);
  return d;
}
inline Px4 bilinear(const Pic& s, float u, float v) {
  const float x = u - 0.5f, y = v - 0.5f, fx = std::floor(x), fy = std::floor(y);
  const int i = static_cast<int>(fx), j = static_cast<int>(fy);
  return mix(mix(s.clamped(i, j), s.clamped(i + 1, j), x - fx), mix(s.clamped(i, j + 1), s.clamped(i + 1, j + 1), x - fx), y - fy);
}
// (u, v) in texels of level 0; `lod` clamped to the levels there are.
inline Px4 trilinear(const std::vector<Pic>& m, float u, float v, float lod) {
  lod = std::clamp(lod, 0.0f, static_cast<float>(m.size() - 1));
  const size_t a = static_cast<size_t>(lod), b = std::min(a + 1, m.size() - 1);
  const float ka = 1.0f / static_cast<float>(1u << a), kb = 1.0f / static_cast<float>(1u << b);
  return mix(bilinear(m[a], u * ka, v * ka), bilinear(m[b], u * kb, v * kb), lod - static_cast<float>(a));
}

struct PictureGpu {
  std::vector<std::vector<Pic>> pages;  // page → its levels
  uint64_t masterTexels = 0;

  void run(ui::PictureAtlas& a) {
    while (pages.size() < a.pageCount()) {
      std::vector<Pic> m;
      for (uint32_t k = 0; k < ui::kPictureLevels; ++k) {
        const int n = static_cast<int>(a.pageSize() >> k);
        m.emplace_back(n, n);
        for (Px4& q : m.back().p) q = {{200.0f, 0.0f, 200.0f, 255.0f}};  // garbage: whatever is not cleared shows
      }
      pages.push_back(std::move(m));
    }
    auto clear = [&](const ui::PictureAtlas::Slot& s) {
      for (uint32_t k = 0; k < ui::kPictureLevels; ++k) {
        const uint32_t g = ui::kPictureAlign;
        for (uint32_t y = (s.y - g) >> k; y < (s.y + s.h + g) >> k; ++y)
          for (uint32_t x = (s.x - g) >> k; x < (s.x + s.w + g) >> k; ++x) pages[s.page][k].at(static_cast<int>(x), static_cast<int>(y)) = {};
      }
    };
    for (const auto& s : a.stores()) clear(s.to);
    for (const auto& m : a.moves()) clear(m.to);
    if (!a.stores().empty()) {
      const int n = static_cast<int>(a.scratchSize());
      std::vector<Pic> scratch{Pic(n, n)};
      raster(scratch[0], a.masters());
      while (scratch.back().w > 1) scratch.push_back(halve(scratch.back()));
      for (const auto& s : a.stores()) {
        masterTexels += uint64_t(s.w) * s.h;
        for (uint32_t k = 0; k < ui::kPictureLevels; ++k) {
          const uint32_t l = s.level + k;
          for (uint32_t y = 0; y < s.h >> l; ++y)
            for (uint32_t x = 0; x < s.w >> l; ++x)
              pages[s.to.page][k].at(static_cast<int>((s.to.x >> k) + x), static_cast<int>((s.to.y >> k) + y)) = scratch[l].at(static_cast<int>((s.x >> l) + x), static_cast<int>((s.y >> l) + y));
        }
      }
    }
    for (const auto& m : a.moves()) {
      std::vector<Pic> lv;
      for (uint32_t k = 0; k < ui::kPictureLevels; ++k) {
        if (const uint32_t l = m.by + k; l < ui::kPictureLevels) {
          Pic q(static_cast<int>(m.from.w >> l), static_cast<int>(m.from.h >> l));
          for (int y = 0; y < q.h; ++y)
            for (int x = 0; x < q.w; ++x) q.at(x, y) = pages[m.from.page][l].at(static_cast<int>(m.from.x >> l) + x, static_cast<int>(m.from.y >> l) + y);
          lv.push_back(std::move(q));
        } else {
          Pic padded((lv.back().w + 1) / 2 * 2, (lv.back().h + 1) / 2 * 2);  // (an odd size: transparent beyond it, as the cleared slot is)
          for (int y = 0; y < lv.back().h; ++y)
            for (int x = 0; x < lv.back().w; ++x) padded.at(x, y) = lv.back().at(x, y);
          lv.push_back(halve(padded));
        }
        for (int y = 0; y < lv[k].h; ++y)
          for (int x = 0; x < lv[k].w; ++x) pages[m.to.page][k].at(static_cast<int>(m.to.x >> k) + x, static_cast<int>(m.to.y >> k) + y) = lv[k].at(x, y);
      }
    }
    a.clearJobs();
    a.beginFrame();
  }
};

}  // namespace pq::test
