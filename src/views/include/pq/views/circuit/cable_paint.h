#pragma once

// The hanging cable's painter (TX.cables, TH.2's cable styles), shared by the circuit canvas (paintCables) and the
// shell's tethers (TT.1, pq/views/shell/tethers.h): the cross-sections (the lit tube, the orthogonal lead, the theme's
// styled ribbon / bundle), the strip that lays a cross-section along a device polyline, the plug on a cable's end and
// the rope's device polyline (Catmull-Rom through the simulated points). All in device px. UI thread only.

#include <cstdint>
#include <span>
#include <vector>

#include "pq/ui/draw_list.h"
#include "pq/ui/theme.h"

namespace pq::views::circuit {

// A strip along a device polyline: lane k at offset off[k] (device px, along each point's normal, then moved by
// `shift`) in colour col[k], each point's alpha scaled by fade[i] when given. Shared vertices: (lanes − 1) quads per
// segment, one draw command with the caller's other geometry.
void cableRibbon(ui::DrawList& dl, const ui::Vec2* p, const ui::Vec2* nrm, uint32_t n, const float* off, const ui::Rgba* col,
                 uint32_t lanes, const float* fade = nullptr, ui::Vec2 shift = {0.0f, 0.0f});

// The tube's cross-section (kTubeLanes lanes, from its upper edge down): lit from above.
inline constexpr uint32_t kTubeLanes = 7;
void tubeProfile(ui::Rgba col, float hw, float feather, float alpha, float* off, ui::Rgba* cols);
// CB.1: an orthogonal cable's cross-section (the same lanes, symmetric).
void leadProfile(ui::Rgba col, float hw, float feather, float alpha, float* off, ui::Rgba* cols);

// TH.2 (Theme::Style::cable): the styled cross-sections; up to kStyledLanesMax lanes, returns the count.
inline constexpr uint32_t kStyledLanesMax = 16;
using CableProfile = uint32_t (*)(ui::Rgba, float, float, float, float*, ui::Rgba*);
// Null: the plain tube / lead (Plain and Glow; Glow adds a standing halo, drawn by the caller).
CableProfile styledProfile(ui::Theme::CableStyle s) noexcept;

// A plug on a cable's end: a socket ring at the port and a sleeve with a coloured collar along the cable (`dir` from the
// port into the cable, unit). `k` (≤ 1) shortens the plug on a short cable, so its rope still shows between the two.
void cablePlug(ui::DrawList& dl, ui::Vec2 at, ui::Vec2 dir, float w, ui::Rgba col, float alpha, float k);

// The direction from a polyline's first point into it, about `reach` px along (unit; +x when degenerate).
ui::Vec2 cableEndDirection(const ui::Vec2* p, uint32_t n, float reach);

// A rope's device polyline: Catmull-Rom through its `n` device points, ≈ 12 px chords (≤ 3 per segment; the rope bends
// gently), appended to `out` (ends exact).
void cableSpline(const ui::Vec2* dev, uint32_t n, std::vector<ui::Vec2>& out);

// TT.1: one free hanging cable drawn as the canvas draws an unlit, unselected one — its soft drop shadow, the theme's
// cross-section (TH.2: tube, Glow's standing halo, ribbon or bundle) and its plugs. `p` is its device polyline
// (cableSpline), `nrm` scratch for its normals. `w` the tube's width, `us` the UI scale (device px per logical px).
struct HangingCableLook {
  ui::Rgba col{};
  float w = 4.5f, alpha = 1.0f, us = 1.0f;
  bool plugA = true, plugB = true;  // a plug on each end
};
void paintHangingCable(ui::DrawList& dl, const ui::Theme& th, std::span<const ui::Vec2> p, std::vector<ui::Vec2>& nrm,
                       const HangingCableLook& look);
// How far paintHangingCable may draw outside its polyline's bounds (device px).
inline float hangingCablePad(float w, float us) noexcept { return 4.5f * w + 6.0f * us; }

}  // namespace pq::views::circuit
