#pragma once

// The drawing parts of the Tab menus (SP.1): the node menu of the circuit / patch views (pq/views/circuit/node_menu.h)
// and the arrangement's sample picker (pq/views/browser/sample_picker.h) are one look — the dark panel with its shadow
// and halo, the borderless search field (magnifier, lit underline), the highlighted row, the thin scroll thumb, and the
// open animation (a fade and a slight growth from the pointer's corner). Each menu lays out its own header, columns and
// rows; what they share is drawn here, so a change of the look moves both.
//
// UI thread; paint-time only (no state but OpenAnim's clock).

#include <algorithm>
#include <cmath>
#include <string_view>

#include "paint.h"
#include "pq/ui/controls.h"
#include "pq/ui/text.h"
#include "pq/ui/theme.h"
#include "pq/ui/widget.h"

namespace pq::views::menu_parts {

// A straight segment of width w (device px) as a quad.
inline void segment(ui::DrawList& dl, ui::Vec2 a, ui::Vec2 b, ui::Rgba col, float w) {
  const float dx = b.x - a.x, dy = b.y - a.y, len = std::sqrt(dx * dx + dy * dy);
  if (len <= 0.0f) return;
  const ui::Vec2 n{-dy / len * w * 0.5f, dx / len * w * 0.5f};
  const ui::Vec2 q[4] = {{a.x + n.x, a.y + n.y}, {b.x + n.x, b.y + n.y}, {b.x - n.x, b.y - n.y}, {a.x - n.x, a.y - n.y}};
  dl.addConvexPolyFilled(q, col);
}

// A soft light behind something (additive blobs): the face's glow.
inline void softGlow(ui::DrawList& dl, ui::Vec2 c, float r, ui::Rgba col) {
  dl.setBlend(ui::BlendMode::Additive);
  dl.addBlob(c, r, col);
  dl.setBlend(ui::BlendMode::Alpha);
}

struct PanelMetrics {
  float rad = 0;   // the panel's corner radius, device px
  float hair = 1;  // a hairline's width, device px
};

// The panel: its shadow, a faint halo in the face's glow, the near-black body, a hairline frame. Needs ctx.res.theme.
inline PanelMetrics panel(ui::PaintContext& ctx, const ui::IRect& r) {
  const auto& F = ctx.res.theme->face;
  PanelMetrics m;
  m.rad = ctx.scale.exact(10.0f);
  m.hair = std::max(1.0f, std::round(ctx.scale.factor));
  const ui::Rect rr0 = r.toRect();
  const float d = ctx.scale.exact(8.0f);
  ctx.dl.addRoundedRectFilled({rr0.x0 - d, rr0.y0 - d * 0.25f, rr0.x1 + d, rr0.y1 + d * 1.5f}, m.rad + d, ui::rgba(0, 0, 0, 40));
  ctx.dl.addRoundedRectFilled({rr0.x0 - d * 0.5f, rr0.y0, rr0.x1 + d * 0.5f, rr0.y1 + d}, m.rad + d * 0.5f, ui::rgba(0, 0, 0, 70));
  for (int k = 3; k >= 1; --k) {
    const float g = ctx.scale.exact(1.5f * static_cast<float>(k));
    ctx.dl.addRoundedRectFilled({rr0.x0 - g, rr0.y0 - g, rr0.x1 + g, rr0.y1 + g}, m.rad + g, ui::setAlpha(F.glow, 0.035f * static_cast<float>(4 - k)));
  }
  ctx.dl.addRoundedRectGradientV(rr0, m.rad, ui::lerp(F.body, F.hub, 0.35f), F.body);
  ctx.dl.addRoundedRectStroke(rr0, m.rad, ui::mulAlpha(F.frame, 0.75f), m.hair);
  return m;
}

// The search field in `field`: the magnifier in the accent, `placeholder` while empty, the text with its selection and
// caret, and the underline — a hairline across, lit (and glowing) under what is typed. Needs theme, fonts and text.
inline void searchField(ui::PaintContext& ctx, const ui::IRect& field, const ui::TextBuffer& buf, std::string_view placeholder) {
  const ui::Theme* th = ctx.res.theme;
  const ui::ThemeFonts* f = ctx.res.uiFonts;
  const auto& F = th->face;
  ui::TextSystem& ts = *ctx.res.text;
  const float us = ctx.scale.factor;
  const float hair = std::max(1.0f, std::round(us));
  const float cx = static_cast<float>(field.x) + ctx.scale.exact(6.0f), cy = static_cast<float>(field.y + field.h / 2) - ctx.scale.exact(1.0f);
  ctx.dl.addCircleStroke({cx, cy}, ctx.scale.exact(4.5f), F.signal, ctx.scale.exact(1.4f));
  segment(ctx.dl, {cx + ctx.scale.exact(3.3f), cy + ctx.scale.exact(3.3f)}, {cx + ctx.scale.exact(7.0f), cy + ctx.scale.exact(7.0f)}, F.signal,
          ctx.scale.exact(1.6f));
  const int32_t tx = field.x + ctx.scale.px(20);
  const ui::IRect textBox{tx, field.y, field.right() - tx, field.h};
  if (buf.text().empty()) paint::text(ctx, f->body, textBox, placeholder, ui::mulAlpha(F.ink, 0.8f), ui::TextAlign::Left);
  const ui::TextRun run = ts.shape(f->body, buf.text());
  const int32_t base = paint::capCentredBaseline(field.y, field.h, ts.metrics(f->body).pixelSize);
  const float y0 = static_cast<float>(field.y + ctx.scale.px(6)), y1 = static_cast<float>(field.bottom() - ctx.scale.px(6));
  if (buf.hasSelection()) {
    const float a = static_cast<float>(tx + run.caretX(buf.selBegin())), b = static_cast<float>(tx + run.caretX(buf.selEnd()));
    ctx.dl.addRectFilled({a, y0, b, y1}, ui::setAlpha(F.glow, 0.35f));
  }
  ui::TextSystem::drawRunClipped(ctx.dl, run, {static_cast<float>(tx), static_cast<float>(base)}, th->text.primary, paint::textClip(ctx, textBox));
  const float x = static_cast<float>(tx + run.caretX(buf.caret()));
  ctx.dl.addRectFilled({x, y0, x + std::max(1.0f, std::round(us)), y1}, F.signal);
  const float uy = static_cast<float>(field.bottom()) - hair;
  ctx.dl.addHLine(static_cast<float>(field.x), static_cast<float>(field.right()), uy, ui::mulAlpha(F.frame, 0.6f), hair);
  const float lit = std::max(ctx.scale.exact(24.0f), static_cast<float>(tx - field.x + run.advance) + ctx.scale.exact(6.0f));
  ctx.dl.addHLine(static_cast<float>(field.x), static_cast<float>(field.x) + lit, uy, F.signal, hair);
  ctx.dl.addRectFilled({static_cast<float>(field.x), uy - ctx.scale.exact(3.0f), static_cast<float>(field.x) + lit, uy}, ui::setAlpha(F.glow, 0.08f));
}

// The highlighted row's cell: a glowing fill, a hairline in the accent, a lit bar at its left.
inline void rowHighlight(ui::PaintContext& ctx, const ui::IRect& cell) {
  const auto& F = ctx.res.theme->face;
  const float hair = std::max(1.0f, std::round(ctx.scale.factor));
  ctx.dl.addRoundedRectFilled(cell.toRect(), ctx.scale.exact(6.0f), ui::setAlpha(F.glow, 0.16f));
  ctx.dl.addRoundedRectStroke(cell.toRect(), ctx.scale.exact(6.0f), ui::setAlpha(F.signal, 0.28f), hair);
  const float bx = static_cast<float>(cell.x) + ctx.scale.exact(1.0f);
  softGlow(ctx.dl, {bx, static_cast<float>(cell.y + cell.h / 2)}, ctx.scale.exact(12.0f), ui::setAlpha(F.glow, 0.45f));
  ctx.dl.addRoundedRectFilled({bx, static_cast<float>(cell.y) + ctx.scale.exact(5.0f), bx + ctx.scale.exact(2.0f),
                               static_cast<float>(cell.bottom()) - ctx.scale.exact(5.0f)},
                              ctx.scale.exact(1.0f), F.signal);
}

// A row's cell inside its row rect (what rowHighlight fills).
inline ui::IRect rowCell(const ui::PaintContext& ctx, const ui::IRect& row) {
  return {row.x + ctx.scale.px(6), row.y + ctx.scale.px(1), row.w - ctx.scale.px(14), row.h - ctx.scale.px(2)};
}

// A thin scroll thumb at the right edge of `list` when its content (`contentH` device px, scrolled by `scroll`) is
// longer than the pane.
inline void scrollThumb(ui::PaintContext& ctx, const ui::IRect& list, int32_t scroll, int32_t contentH) {
  if (contentH <= list.h || list.h <= 0) return;
  const auto& F = ctx.res.theme->face;
  const float t0 = static_cast<float>(scroll) / static_cast<float>(contentH), t1 = static_cast<float>(scroll + list.h) / static_cast<float>(contentH);
  const float x = static_cast<float>(list.right()) - ctx.scale.exact(4.0f);
  ctx.dl.addRoundedRectFilled({x, static_cast<float>(list.y) + t0 * static_cast<float>(list.h) + 2.0f, x + ctx.scale.exact(2.0f),
                               static_cast<float>(list.y) + t1 * static_cast<float>(list.h) - 2.0f},
                              ctx.scale.exact(1.0f), ui::mulAlpha(F.frame, 0.9f));
}

// TX.node-menu-fix1: a menu opens with a fade and a slight growth from the pointer's corner over kOpenSeconds (frames
// only then). The menu keeps the clock `at` (the animation's start; kOpenIdle: not yet, kOpenDone: done), calls
// openFrame from onFrame and openPaintBegin / openPaintEnd around its painting.
inline constexpr double kOpenSeconds = 0.12;
inline constexpr double kOpenIdle = -1.0, kOpenDone = -2.0;

inline float openProgress(double at, const ui::UiTree* tree) noexcept {
  if (at <= kOpenDone) return 1.0f;
  if (at < 0.0 || tree == nullptr) return 0.0f;
  return static_cast<float>(std::clamp((tree->now() - at) / kOpenSeconds, 0.0, 1.0));
}
// onFrame: repaints while it runs, then no frames.
inline void openFrame(ui::Widget& w, double& at, double now) {
  if (at < 0.0) at = now;
  w.markDirty();
  if (now - at < kOpenSeconds) w.requestFrame();
  else at = kOpenDone;
}
// The first paint starts the clock; returns where the menu's vertices begin.
inline uint32_t openPaintBegin(ui::Widget& w, ui::PaintContext& ctx, double at) {
  if (at == kOpenIdle && openProgress(at, w.tree()) < 1.0f) w.requestFrame();
  return ctx.dl.vtxCurrentIdx();
}
// What was drawn since `first` is faded in and grown from 96 % about the rect's top-left corner, eased out.
inline void openPaintEnd(const ui::Widget& w, ui::PaintContext& ctx, double at, uint32_t first) {
  const float t = openProgress(at, w.tree());
  if (t >= 1.0f) return;
  const float e = 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
  const ui::IRect r = w.rect();
  ctx.dl.fadeSince(first, e, {static_cast<float>(r.x), static_cast<float>(r.y)}, 0.96f + 0.04f * e);
}

}  // namespace pq::views::menu_parts
