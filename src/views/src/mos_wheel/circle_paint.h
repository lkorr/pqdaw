#pragma once

// GL.2: the MOS circle's drawing helpers, shared by the tuning MosCircle (mos_circle.cpp) and the rhythm GrooveCircle
// (common/groove_circle.cpp) so both read as one family: the same text placement, step colours, mode buttons, step
// slices (wedge, edges, rim arc), spokes and dots, at the same stroke weights. Pure painting into a DrawList at a
// UiScale; private to pq_views. UI thread only.

#include <string_view>
#include <utility>
#include <vector>

#include "pq/ui/color.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/ui_scale.h"
#include "pq/ui/text.h"
#include "pq/ui/theme.h"
#include "pq/ui/widget.h"

namespace pq::views::circle_paint {

// lerpColor / complementaryColor (the explorer's index.html 3127–3135): per channel, rounded, opaque.
ui::Rgba lerpHex(ui::Rgba a, ui::Rgba b, double t) noexcept;
ui::Rgba complement(ui::Rgba c) noexcept;
// The circle's step colours for L : s = `ratio` (≥ 1) from a region's collapsed / equalized colours: L between them by
// softness (1 at L = s, 0 from L = 3s), s toward L's complement as the scale hardens.
std::pair<ui::Rgba, ui::Rgba> stepColours(ui::Rgba collapsed, ui::Rgba equalized, double ratio) noexcept;

// An antialiased line, and a dashed one (dash `on`, gap `off`; device px).
void segment(ui::DrawList& dl, ui::Vec2 a, ui::Vec2 b, ui::Rgba col, float thick);
void dashedLine(ui::DrawList& dl, ui::Vec2 p0, ui::Vec2 p1, float on, float off, ui::Rgba col, float thick);

// Text as the circle sets it: centred on (x, y) with capitals centred vertically (returns its rect), or from x.
struct Text {
  ui::DrawList& dl;
  ui::TextSystem* ts = nullptr;
  bool ok() const noexcept { return ts != nullptr; }
  ui::Rect centred(ui::FontId f, std::string_view s, float x, float y, ui::Rgba col) const;
  float left(ui::FontId f, std::string_view s, float x, float y, ui::Rgba col) const;  // its advance
  // Centred, truncated to `maxW` device px.
  void centredFit(ui::FontId f, std::string_view s, float x, float y, int32_t maxW, ui::Rgba col) const;
};

// A mode button (◀ / ▶ on the circle's button look).
void modeButton(ui::DrawList& dl, const ui::IRect& b, bool right, const ui::Theme::MosCircle& T, ui::UiScale s);

// A step slice between angles a1 < a2 (radians, 0 = 3 o'clock, clockwise on screen): the wedge filled faint, its two
// edges, the rim arc 5 px thick in `col`. `scratch` is reused (no allocation once grown).
void stepSlice(ui::DrawList& dl, ui::Vec2 C, float rad, double a1, double a2, ui::Rgba col, ui::UiScale s,
               std::vector<ui::Vec2>& scratch);
// A degree's dot (`r` device px) with the circle's edge, and its spoke from the centre.
void dot(ui::DrawList& dl, ui::Vec2 p, float r, ui::Rgba fill, const ui::Theme::MosCircle& T, ui::UiScale s);
void spoke(ui::DrawList& dl, ui::Vec2 C, ui::Vec2 p, ui::Rgba col, ui::UiScale s);
// The note-glow look of a lit degree (TU.2): additive halo along the spoke and round the dot, `glow` 0 … 1.
void glowSpoke(ui::DrawList& dl, ui::Vec2 C, ui::Vec2 p, ui::Rgba gc, float glow, ui::UiScale s);

}  // namespace pq::views::circle_paint
