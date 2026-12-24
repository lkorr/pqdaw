#pragma once

// VS.3: the small box beside the pointer that says what is under it, in both of the Visualizer's pictures: who (a swatch,
// a name, maybe a value) and where. UI thread.

#include <algorithm>
#include <cstdint>
#include <span>
#include <string>

#include "../common/paint.h"

namespace pq::views::visualizer {

struct PointerLine {
  std::string text;
  ui::Rgba swatch = 0;        // 0: none
  ui::Rgba ink = ui::rgba(255, 255, 255, 235);
  std::string value;          // to the right
  friend bool operator==(const PointerLine&, const PointerLine&) = default;
};

namespace pointer_box {
inline constexpr float kLine = 15.0f, kPad = 6.0f, kSwatch = 8.0f, kGap = 5.0f, kName = 160.0f, kValue = 12.0f;  // logical px
}

// Its place: beside and above the pointer, on the side with room, inside `in`; `clear`: that much further away to each side (what lies
// under the hand stays free).
inline ui::IRect pointerBox(ui::TextSystem& text, const ui::ThemeFonts& fonts, ui::UiScale scale, std::span<const PointerLine> lines, ui::Vec2 at, const ui::IRect& in,
                            ui::Vec2 clear = {}) {
  using namespace pointer_box;
  int32_t wide = 0;
  for (const PointerLine& l : lines) {
    int32_t w = text.measure(fonts.small, l.text);
    if (l.swatch != 0) w = std::min(w, scale.px(kName)) + scale.px(kSwatch) + scale.px(kGap);
    if (!l.value.empty()) w += scale.px(kValue) + text.measure(fonts.small, l.value);
    wide = std::max(wide, w);
  }
  const int32_t w = 2 * scale.px(kPad) + wide, h = scale.px(kLine) * static_cast<int32_t>(lines.size()) + scale.px(5.0f);
  const auto cx = static_cast<int32_t>(clear.x), cy = static_cast<int32_t>(clear.y);
  int32_t x = static_cast<int32_t>(at.x) + scale.px(12.0f) + cx, y = static_cast<int32_t>(at.y) - h - scale.px(5.0f) - cy;
  if (x + w > in.right()) x = static_cast<int32_t>(at.x) - scale.px(12.0f) - cx - w;
  if (y < in.y) y = static_cast<int32_t>(at.y) + scale.px(6.0f) + cy;
  return {std::max(x, in.x), std::clamp(y, in.y, std::max(in.y, in.bottom() - h)), w, h};
}

inline void paintPointerBox(ui::PaintContext& ctx, const ui::IRect& r, std::span<const PointerLine> lines) {
  using namespace pointer_box;
  if (ctx.res.uiFonts == nullptr || r.empty()) return;
  const ui::FontId font = ctx.res.uiFonts->small;
  const auto px = [&](float v) { return ctx.scale.px(v); };
  const int32_t line = px(kLine), pad = px(kPad), swatch = px(kSwatch);
  ctx.dl.addRoundedRectFilled(r.toRect(), static_cast<float>(px(3.0f)), ui::rgba(18, 20, 26, 225));
  int32_t y = r.y + px(2.5f);
  for (const PointerLine& l : lines) {
    const ui::IRect row{r.x, y, r.w, line};
    int32_t left = pad, right = pad - 1;
    if (l.swatch != 0) {
      ctx.dl.addRectFilled(ui::IRect{r.x + pad, y + (line - swatch) / 2, swatch, swatch}.toRect(), l.swatch);
      left += swatch + px(kGap);
    }
    if (!l.value.empty()) right += paint::text(ctx, font, row, l.value, l.ink, ui::TextAlign::Right, pad, right) + px(kGap);
    paint::text(ctx, font, row, l.text, l.ink, ui::TextAlign::Left, left, right);
    y += line;
  }
}

}  // namespace pq::views::visualizer
