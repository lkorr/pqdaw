#include "stereo_ribbon.h"

#include <array>

namespace pq::views::stereo {

namespace {

constexpr float kSeen = 1.5f / 255.0f;  // a level under it draws nothing
constexpr uint32_t kAcross = 7;         // vertices across a ribbon
constexpr float kGlowAlpha = 0.30f;     // of the halo at the ribbon's edge
constexpr float kEdgeAlpha = 0.35f;     // of the line at a wide one's edge, over its body
constexpr float kBodyShine = 0.35f;     // of the ridge's

// `part` (0 … 1) of the way to white.
Rgba lighter(Rgba c, float part) noexcept {
  const auto k = static_cast<uint32_t>(256.0f * part + 0.5f);
  auto up = [k](uint32_t v) { return v + (((255 - v) * k) >> 8); };
  return ui::rgba(up(ui::redOf(c)), up(ui::greenOf(c)), up(ui::blueOf(c)), ui::alphaOf(c));
}

}  // namespace

// What is drawn of a row that the ribbon only passes through, from a sound on one side to the one above it on another: nothing
// sounds in between. As much as it is thick of what it sweeps.
float RibbonStack::passing(const Row* below, const Row& at, const Row* above) noexcept {
  if (below == nullptr || above == nullptr || below->level == 0.0f || above->level == 0.0f) return 1.0f;
  const float from = at.x - below->x, on = above->x - at.x;
  if (from * on <= 0.0f) return 1.0f;
  const float thick = 2.0f * at.half;
  return thick / std::max(thick, std::min(std::fabs(from), std::fabs(on)));
}

void RibbonStack::draw(ui::DrawList& dl, const StereoImagePlot& plot, std::span<const Ribbon> ribbons, uint32_t n, float unit) {
  quads_ = 0;
  ribbons = ribbons.first(std::min<size_t>(ribbons.size(), kMax));
  const float height = plot.plot.y1 - plot.plot.y0, halfW = plot.halfW();
  if (ribbons.empty() || n < 2 || !(height > 1.0f) || !(halfW > 1.0f)) return;
  const auto count = static_cast<uint32_t>(ribbons.size());
  // No more rows than device px.
  const uint32_t stride = std::max(1u, static_cast<uint32_t>(std::ceil(0.9f * static_cast<float>(n - 1) / height)));
  const uint32_t m = (n - 1) / stride + 1;
  if (m < 2) return;
  rows_.resize(size_t{count} * m);

  // Where every row is, and which of them are needed: a segment is drawn where either end is seen.
  uint32_t vertices = 0, segments = 0;
  for (uint32_t r = 0; r < count; ++r) {
    const Ribbon& in = ribbons[r];
    Row* const out = rows_.data() + size_t{r} * m;
    for (uint32_t j = 0; j < m; ++j) {
      const uint32_t i = j * stride;
      const float level = in.level[i] * in.opacity;
      out[j] = {plot.xOf(in.pos[i]), halfPx(plot, in.half[i], in.level[i], unit), level > kSeen ? level : 0.0f, 0};
    }
    bool before = false;
    for (uint32_t j = 0; j < m; ++j) {
      const bool seen = out[j].level > 0.0f, after = j + 1 < m && out[j + 1].level > 0.0f;
      if (seen || after || before) out[j].vertex = vertices, vertices += kAcross;
      if (seen || after) segments += j + 1 < m ? 1 : 0;
      before = seen;
    }
  }
  if (segments == 0) return;
  quads_ = segments * (kAcross - 1);
  dl.pushClip(plot.plot);
  const ui::DrawList::PrimSpan s = dl.primReserveSpan(6 * quads_, vertices);
  const Vec2 uv = dl.whiteUv();

  ui::Vertex* v = s.v;
  const float down = height * static_cast<float>(stride) / static_cast<float>(n - 1);
  for (uint32_t r = 0; r < count; ++r) {
    const Ribbon& in = ribbons[r];
    const Row* const row = rows_.data() + size_t{r} * m;
    for (uint32_t j = 0; j < m; ++j) {
      const Row& a = row[j];
      if (a.level == 0.0f && !(j + 1 < m && row[j + 1].level > 0.0f) && !(j > 0 && row[j - 1].level > 0.0f)) continue;
      const float y = plot.plot.y1 - down * static_cast<float>(j);
      // The wider, the thinner spread; most of it at the position.
      const float share = a.half / halfW, wide = share / (share + 0.15f);
      const float seen = a.level * passing(j > 0 ? &row[j - 1] : nullptr, a, j + 1 < m ? &row[j + 1] : nullptr);
      const float edge = seen * (0.95f - 0.80f * wide), mid = seen * (0.97f - 0.42f * wide);
      const float glow = std::min(kGlowAlpha * a.level * seen, edge), reach = kGlow * unit * (0.35f + 0.65f * a.level);
      auto alpha = [](Rgba c, float k) { return ui::withAlpha(c, static_cast<uint32_t>(255.0f * k + 0.5f)); };
      const Rgba c = in.colour[j * stride];
      const float light = in.shine * a.level * a.level * a.level * a.level * (1.0f - wide);  // (a wide one has opacity to gain, and would turn grey)
      const Rgba none = ui::withAlpha(c, 0), halo = alpha(c, glow), body = alpha(lighter(c, kBodyShine * light), edge), ridge = alpha(lighter(in.ridge[j * stride], light), mid);
      // From half of the image on (over a tenth of it, so that no row stands out) the halo's vertices make the edge line.
      const float lined = std::clamp(10.0f * (share - 0.5f), 0.0f, 1.0f);
      const Rgba side = lined > 0.0f ? alpha(c, glow + (edge + kEdgeAlpha * seen * (1.0f - edge) - glow) * lined) : halo;
      // How far it reaches sideways so that it is 1 px across the edge, however flat that runs.
      const Row& below = j > 0 && row[j - 1].level > 0.0f ? row[j - 1] : a;
      const Row& above = j + 1 < m && row[j + 1].level > 0.0f ? row[j + 1] : a;
      auto thick = [&](float s) {
        const float dy = down * static_cast<float>(std::max<ptrdiff_t>(1, &above - &below)), slope = (above.x + s * above.half - below.x - s * below.half) / dy;
        return std::min(std::sqrt(1.0f + slope * slope), 0.25f * a.half);
      };
      auto place = [&](float s, ui::Vertex& o, ui::Vertex& l, ui::Vertex& b) {
        const float w = lined > 0.0f ? thick(s) : 1.0f, edgeX = a.x + s * a.half;
        o = {{edgeX + s * (reach + (0.5f * w - reach) * lined), y}, uv, none};
        l = {{edgeX + s * (0.5f - 0.5f * (1.0f + w) * lined), y}, uv, side};
        b = {{edgeX - s * (0.5f + (1.5f * w - 0.5f) * lined), y}, uv, body};
      };
      place(-1.0f, v[0], v[1], v[2]);
      v[3] = {{a.x, y}, uv, ridge};
      place(1.0f, v[6], v[5], v[4]);
      v += kAcross;
    }
  }

  // Row by row the widest first. The order changes little from one row to the next: an insertion sort of what it was.
  std::array<uint32_t, kMax> order;
  std::array<float, kMax> width;
  for (uint32_t r = 0; r < count; ++r) order[r] = r;
  uint32_t* ix = s.i;
  for (uint32_t j = 0; j + 1 < m; ++j) {
    for (uint32_t r = 0; r < count; ++r) {
      const Row* const a = rows_.data() + size_t{r} * m + j;
      width[r] = a[0].level > 0.0f || a[1].level > 0.0f ? a[0].half + a[1].half : 0.0f;
    }
    for (uint32_t k = 1; k < count; ++k) {
      const uint32_t r = order[k];
      uint32_t at = k;
      for (; at > 0 && width[order[at - 1]] < width[r]; --at) order[at] = order[at - 1];
      order[at] = r;
    }
    for (uint32_t k = 0; k < count && width[order[k]] > 0.0f; ++k) {
      const Row* const a = rows_.data() + size_t{order[k]} * m + j;
      uint32_t lo = s.base + a[0].vertex, hi = s.base + a[1].vertex;
      for (uint32_t q = 0; q + 1 < kAcross; ++q, ++lo, ++hi, ix += 6) {
        ix[0] = lo, ix[1] = hi, ix[2] = hi + 1;
        ix[3] = lo, ix[4] = hi + 1, ix[5] = lo + 1;
      }
    }
  }
  dl.popClip();
}

}  // namespace pq::views::stereo
