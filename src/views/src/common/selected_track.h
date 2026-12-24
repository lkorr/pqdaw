#pragma once

// BR25.B: how a track that is itself selected looks, in one place for its header, its strip in the mixer and its lane: a light tint
// of the theme's focus colour over all of it, and (LK.1, instead of a frame) a narrow bar at the header's left edge. The bar is for
// the rows the tint cannot show on: low ones, where the title covers the header and clips the lane.
// (A track of which clips or a time are selected has neither: Ctrl+D, Delete and so on are about those then.)

#include <algorithm>

#include "pq/ui/color.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/theme.h"
#include "pq/ui/ui_scale.h"
#include "pq/ui/widget.h"

namespace pq::views::selected_track {

// The header's or the strip's ground.
inline ui::Rgba body(const ui::Theme& th, ui::Rgba ground) { return ui::lerp(ground, th.accent.focus, 0.14f); }

// The bar, over everything in the header `r`; the dark line beside it keeps it apart from a title of nearly its colour.
inline void bar(ui::DrawList& dl, const ui::Theme& th, const ui::IRect& r, const ui::UiScale& s) {
  const int32_t w = std::max(1, s.px(3.0f));
  dl.addRectFilled(ui::IRect{r.x, r.y, w, r.h}.toRect(), th.accent.focus);
  dl.addRectFilled(ui::IRect{r.x + w, r.y, std::max(1, s.px(1.0f)), r.h}.toRect(), th.arrangement.separator);
}

// Its lane: over the ground and the grid, under the clips.
inline void lane(ui::DrawList& dl, const ui::Theme& th, const ui::Rect& r) { dl.addRectFilled(r, ui::withAlpha(th.accent.focus, 36)); }

}  // namespace pq::views::selected_track
