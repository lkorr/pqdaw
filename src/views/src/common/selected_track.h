#pragma once

// BR25.B: how a track that is itself selected looks, in one place for its header, its strip in the mixer and its lane: a frame in
// the theme's focus colour (seen beside any track colour, on every theme) and a light tint of the same, over the whole lane.
// (A track of which clips or a time are selected is not framed: Ctrl+D, Delete and so on are about those then.)

#include "pq/ui/color.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/theme.h"
#include "pq/ui/ui_scale.h"
#include "pq/ui/widget.h"

namespace pq::views::selected_track {

// The header's or the strip's ground.
inline ui::Rgba body(const ui::Theme& th, ui::Rgba ground) { return ui::lerp(ground, th.accent.focus, 0.14f); }

// Its frame, over everything in it.
inline void frame(ui::DrawList& dl, const ui::Theme& th, const ui::IRect& r, const ui::UiScale& s) {
  dl.addRectStroke(r.toRect(), th.accent.focus, static_cast<float>(s.px(2.0f)));
}

// Its lane: over the ground and the grid, under the clips.
inline void lane(ui::DrawList& dl, const ui::Theme& th, const ui::Rect& r) { dl.addRectFilled(r, ui::withAlpha(th.accent.focus, 36)); }

}  // namespace pq::views::selected_track
