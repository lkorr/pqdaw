// TX.cables / TH.2 / TT.1: the hanging cable's painter (pq/views/circuit/cable_paint.h).

#include "pq/views/circuit/cable_paint.h"

#include <algorithm>
#include <cmath>

#include "pq/ui/color.h"
#include "pq/ui/lines.h"

namespace pq::views::circuit {

using ui::Rgba;
using ui::Vec2;

// A strip along a device polyline: lane k at offset off[k] (device px, along each point's normal, then moved by
// `shift`) in colour col[k], each point's alpha scaled by fade[i] when given. Shared vertices: (lanes − 1) quads per
// segment, one draw command with the canvas's other geometry.
void cableRibbon(ui::DrawList& dl, const Vec2* p, const Vec2* nrm, uint32_t n, const float* off, const Rgba* col, uint32_t lanes,
                 const float* fade, Vec2 shift) {
  if (n < 2 || lanes < 2) return;
  const ui::DrawList::PrimSpan sp = dl.primReserveSpan((n - 1) * (lanes - 1) * 6, n * lanes);
  const Vec2 uv = dl.whiteUv();
  ui::Vertex* v = sp.v;
  for (uint32_t i = 0; i < n; ++i) {
    const float bx = p[i].x + shift.x, by = p[i].y + shift.y;
    for (uint32_t k = 0; k < lanes; ++k, ++v) {
      v->pos = {bx + nrm[i].x * off[k], by + nrm[i].y * off[k]};
      v->uv = uv;
      v->col = fade != nullptr ? ui::smoothAlphaMul(col[k], fade[i]) : col[k];
    }
  }
  uint32_t* ix = sp.i;
  for (uint32_t i = 0; i + 1 < n; ++i)
    for (uint32_t k = 0; k + 1 < lanes; ++k) {
      const uint32_t a = sp.base + i * lanes + k, b = a + 1, c = a + lanes, d = c + 1;
      ix[0] = a, ix[1] = b, ix[2] = d, ix[3] = a, ix[4] = d, ix[5] = c;
      ix += 6;
    }
}

// The tube's cross-section (7 lanes, from its upper edge down): a feathered dark rim, a specular highlight above the
// middle, the body, a darker lower side, the feathered lower rim. Lit from above, as the shadow falls below.
void tubeProfile(Rgba col, float hw, float feather, float alpha, float* off, Rgba* cols) {
  const Rgba rim = ui::scaleRgb(col, 0.5f), low = ui::scaleRgb(col, 0.34f);
  const Rgba hi = ui::lerp(col, ui::rgba(255, 255, 255), 0.62f), light = ui::lerp(col, ui::rgba(255, 255, 255), 0.2f);
  const float o[kTubeLanes] = {hw + feather, hw, 0.6f * hw, 0.3f * hw, -0.3f * hw, -hw, -hw - feather};
  const Rgba c[kTubeLanes] = {ui::withAlpha(rim, 0), rim, hi, light, col, low, ui::withAlpha(low, 0)};
  for (uint32_t k = 0; k < kTubeLanes; ++k) {
    off[k] = o[k];
    cols[k] = ui::mulAlpha(c[k], alpha);
  }
}

// CB.1: an orthogonal cable's cross-section — the same 7 lanes, symmetric (a flat lead, lighter along its middle: it
// turns corners, so no side of it is "up").
void leadProfile(Rgba col, float hw, float feather, float alpha, float* off, Rgba* cols) {
  const Rgba rim = ui::scaleRgb(col, 0.55f), mid = ui::lerp(col, ui::rgba(255, 255, 255), 0.22f);
  const float o[kTubeLanes] = {hw + feather, hw, 0.45f * hw, 0.0f, -0.45f * hw, -hw, -hw - feather};
  const Rgba c[kTubeLanes] = {ui::withAlpha(rim, 0), rim, col, mid, col, rim, ui::withAlpha(rim, 0)};
  for (uint32_t k = 0; k < kTubeLanes; ++k) {
    off[k] = o[k];
    cols[k] = ui::mulAlpha(c[k], alpha);
  }
}

// TH.2 (Theme::Style::cable): the styled cross-sections, hard-edged bands across the cable (two lanes per band edge, a
// feathered rim outside). Ribbon: a flat striped ribbon (light edges, the colour, a dark core); Bundle: three parallel
// traces with the ground showing between them. Chosen once per paint (styledProfile), a plain function per style.
namespace {
struct CableBand {
  float width;  // fraction of the cable's width
  Rgba col;     // alpha 0: a gap (the ground shows)
};
uint32_t bandProfile(std::span<const CableBand> bands, float hw, float feather, float alpha, float* off, Rgba* cols) {
  uint32_t n = 0;
  float y = hw;
  const float edge = std::min(0.35f, 0.1f * hw);  // the soft step between bands (px)
  off[n] = y + feather;
  cols[n++] = ui::withAlpha(bands.front().col, 0);
  for (const CableBand& b : bands) {
    const float h = 2.0f * hw * b.width;
    const Rgba c = ui::mulAlpha(b.col, alpha);
    off[n] = y - (n == 1 ? 0.0f : edge);
    cols[n++] = c;
    off[n] = y - h;
    cols[n++] = c;
    y -= h;
  }
  off[n] = y - feather;
  cols[n++] = ui::withAlpha(bands.back().col, 0);
  return n;
}
uint32_t ribbonProfile(Rgba col, float hw, float feather, float alpha, float* off, Rgba* cols) {
  const Rgba light = ui::lerp(col, ui::rgba(255, 246, 228), 0.78f), dark = ui::scaleRgb(col, 0.32f);
  const CableBand b[] = {{0.16f, light}, {0.2f, col}, {0.28f, dark}, {0.2f, col}, {0.16f, light}};
  return bandProfile(b, hw, feather, alpha, off, cols);
}
uint32_t bundleProfile(Rgba col, float hw, float feather, float alpha, float* off, Rgba* cols) {
  const Rgba gap = ui::withAlpha(col, 0);
  const CableBand b[] = {{0.22f, col}, {0.17f, gap}, {0.22f, col}, {0.17f, gap}, {0.22f, col}};
  return bandProfile(b, hw, feather, alpha, off, cols);
}
}  // namespace
// Null: the plain tube / lead (an orthogonal cable's flat lead, a free one's lit tube), chosen per cable as before.
CableProfile styledProfile(ui::Theme::CableStyle s) noexcept {
  switch (s) {
    case ui::Theme::CableStyle::Ribbon: return ribbonProfile;
    case ui::Theme::CableStyle::Bundle: return bundleProfile;
    default: return nullptr;
  }
}

// A plug on a cable's end: a socket ring at the port and a sleeve with a coloured collar along the cable (device px; `dir`
// from the port into the cable, unit).
// `k` (≤ 1) shortens the plug on a short cable, so its rope still shows between the two.
void cablePlug(ui::DrawList& dl, Vec2 at, Vec2 dir, float w, Rgba col, float alpha, float k) {
  if (w < 3.0f) {
    dl.addCircleFilled(at, 0.8f * w, ui::mulAlpha(ui::scaleRgb(col, 0.7f), alpha));
    return;
  }
  Vec2 nrm{dir.y, -dir.x};
  if (nrm.y > 0.0f || (nrm.y == 0.0f && nrm.x < 0.0f)) nrm = {-nrm.x, -nrm.y};  // the upper side lit
  const Rgba metal = ui::rgba(22, 24, 28), ring = ui::rgba(150, 156, 168, 210);
  dl.addCircleFilled(at, 0.92f * w, ui::mulAlpha(metal, alpha));
  dl.addCircleStroke(at, 0.92f * w, ui::mulAlpha(ring, alpha), std::max(1.0f, 0.16f * w));
  const Vec2 nn[2] = {nrm, nrm};
  float off[kTubeLanes];
  Rgba cols[kTubeLanes];
  const float fe = std::min(1.0f, 0.25f * w);
  const float l1 = 1.95f * w * k, l2 = 2.4f * w * k;
  const Vec2 sleeve[2] = {{at.x + dir.x * 0.1f * w, at.y + dir.y * 0.1f * w}, {at.x + dir.x * l1, at.y + dir.y * l1}};
  tubeProfile(ui::lerp(ui::rgba(58, 62, 70), col, 0.22f), 0.72f * w, fe, alpha, off, cols);
  cableRibbon(dl, sleeve, nn, 2, off, cols, kTubeLanes);
  const Vec2 collar[2] = {sleeve[1], {at.x + dir.x * l2, at.y + dir.y * l2}};
  tubeProfile(col, 0.6f * w, fe, alpha, off, cols);
  cableRibbon(dl, collar, nn, 2, off, cols, kTubeLanes);
}

// The direction from a polyline's first point into it, about `reach` px along (unit; +x when degenerate).
Vec2 cableEndDirection(const Vec2* p, uint32_t n, float reach) {
  for (uint32_t k = 1; k < n; ++k) {
    const float dx = p[k].x - p[0].x, dy = p[k].y - p[0].y, d = std::sqrt(dx * dx + dy * dy);
    if (d >= reach || k + 1 == n) return d > 1e-4f ? Vec2{dx / d, dy / d} : Vec2{1.0f, 0.0f};
  }
  return {1.0f, 0.0f};
}

void cableSpline(const Vec2* dev, uint32_t n, std::vector<Vec2>& out) {
  if (n == 0) return;
  for (uint32_t k = 0; k + 1 < n; ++k) {
    const Vec2 p0 = dev[k > 0 ? k - 1 : 0], p1 = dev[k], p2 = dev[k + 1], p3 = dev[k + 2 < n ? k + 2 : n - 1];
    const float len = std::hypot(p2.x - p1.x, p2.y - p1.y);
    const uint32_t steps = std::clamp(static_cast<uint32_t>(std::ceil(len / 12.0f)), 1u, 3u);
    for (uint32_t t = 0; t < steps; ++t) out.push_back(ui::catmullRom(p0, p1, p2, p3, static_cast<float>(t) / static_cast<float>(steps)));
  }
  out.push_back(dev[n - 1]);
}

void paintHangingCable(ui::DrawList& dl, const ui::Theme& th, std::span<const Vec2> P, std::vector<Vec2>& nrm,
                       const HangingCableLook& look) {
  const auto n = static_cast<uint32_t>(P.size());
  if (n < 2) return;
  const Vec2* p = P.data();
  // Normals on the rope's upper side (as paintCables: flipped when it runs right to left).
  const float flip = p[n - 1].x < p[0].x ? -1.0f : 1.0f;
  nrm.resize(n);
  for (uint32_t k = 0; k < n; ++k) {
    const Vec2 a = p[k > 0 ? k - 1 : 0], b = p[k + 1 < n ? k + 1 : n - 1];
    const float tx = b.x - a.x, ty = b.y - a.y, l = std::sqrt(tx * tx + ty * ty);
    nrm[k] = l > 1e-6f ? Vec2{ty / l * flip, -tx / l * flip} : Vec2{0.0f, -1.0f};
  }
  const float w = look.w, hw = 0.5f * w, us = look.us, alpha = look.alpha;
  const float feather = std::min(1.0f, 0.35f * hw);
  const CableProfile styled = styledProfile(th.style.cable);
  const float standingGlow = th.style.cable == ui::Theme::CableStyle::Glow ? 0.5f : 0.0f;
  // 1. The soft drop shadow, below and right.
  if (w >= 3.0f) {
    const Vec2 shift{0.25f * w, 0.7f * w + us};
    const Rgba sh = ui::rgba(0, 0, 0, static_cast<uint32_t>(std::lround(100.0f * alpha)));
    const float o[3] = {1.7f * hw + us, 0.0f, -1.7f * hw - us};
    const Rgba c3[3] = {ui::withAlpha(sh, 0), sh, ui::withAlpha(sh, 0)};
    cableRibbon(dl, p, nrm.data(), n, o, c3, 3, nullptr, shift);
  }
  // 2. Glow's standing halo (additive).
  if (standingGlow > 0.0f) {
    const float g = standingGlow * alpha;
    dl.setBlend(ui::BlendMode::Additive);
    const float o[5] = {4.5f * hw + 2.0f * us, 1.6f * hw, 0.0f, -1.6f * hw, -4.5f * hw - 2.0f * us};
    const Rgba c5[5] = {ui::withAlpha(look.col, 0), ui::setAlpha(look.col, 0.3f * g), ui::setAlpha(look.col, 0.65f * g),
                        ui::setAlpha(look.col, 0.3f * g), ui::withAlpha(look.col, 0)};
    cableRibbon(dl, p, nrm.data(), n, o, c5, 5);
    dl.setBlend(ui::BlendMode::Alpha);
  }
  // 3. The tube (or the theme's styled cross-section), then the plugs.
  float off[kStyledLanesMax];
  Rgba cols[kStyledLanesMax];
  uint32_t lanes = kTubeLanes;
  if (styled != nullptr) lanes = styled(look.col, hw * 1.3f, feather, alpha, off, cols);
  else tubeProfile(look.col, hw, feather, alpha, off, cols);
  cableRibbon(dl, p, nrm.data(), n, off, cols, lanes);
  if (!look.plugA && !look.plugB) return;
  const float chord = std::hypot(p[n - 1].x - p[0].x, p[n - 1].y - p[0].y);
  const float plugK = std::clamp(chord / (7.0f * w), 0.3f, 1.0f), reach = 2.4f * w * plugK;
  if (look.plugA) cablePlug(dl, p[0], cableEndDirection(p, n, reach), w, look.col, alpha, plugK);
  if (look.plugB) {
    Vec2 back{-1.0f, 0.0f};
    for (uint32_t k = n - 1; k-- > 0;) {
      const float dx = p[k].x - p[n - 1].x, dy = p[k].y - p[n - 1].y, dd = std::sqrt(dx * dx + dy * dy);
      if (dd >= reach || k == 0) {
        if (dd > 1e-4f) back = {dx / dd, dy / dd};
        break;
      }
    }
    cablePlug(dl, p[n - 1], back, w, look.col, alpha, plugK);
  }
}

}  // namespace pq::views::circuit
