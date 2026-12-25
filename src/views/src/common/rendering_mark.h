#pragma once

// SX.4: the mark of a waveform whose render is on its way: a dashed line in the warp tag's amber along the bottom of its body
// (subtle; gone with the swap). ZW.8: the arrangement's clips and the sample view have the same one.

#include <algorithm>
#include <cmath>

#include "pq/ui/draw_list.h"
#include "pq/ui/ui_scale.h"

namespace pq::views {

// From x0 to x1, its bottom at `bottom`; the dashes count from `origin` (a scrolled clip's stay on it).
inline void paintRenderingMark(ui::DrawList& o, const ui::UiScale& scale, float origin, float x0, float x1, float bottom) {
  const float h = std::max(1.0f, std::round(1.5f * scale.factor));
  const float dash = static_cast<float>(scale.px(6.0f)), gap = static_cast<float>(scale.px(4.0f));
  const ui::Rgba col = ui::rgba(255, 184, 72, 170);
  for (float x = origin + std::floor((x0 - origin) / (dash + gap)) * (dash + gap); x < x1; x += dash + gap) {
    const float a = std::max(x, x0), b = std::min(x + dash, x1);
    if (b > a) o.addRectFilled({a, bottom - h, b, bottom}, col);
  }
}

}  // namespace pq::views
