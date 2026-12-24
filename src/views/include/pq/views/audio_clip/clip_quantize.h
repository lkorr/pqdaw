#pragma once

// QZ.1: quantizing audio clips (doc::ops::quantizeAudioClips), as Live has it: the sample display's right-click menu and keys.
//
//   Quantize            Ctrl+U: every line of the grid gets the transient nearest to it, by the settings below. One undo step.
//   Quantize Settings…  Ctrl+Shift+U: a popover over the waveform: the lines (the grid as it is shown, or 1/4 … 1/32, 1/8T,
//                       1/16T) and the Amount (how far a hit goes, %). It is quantized while the popover is open and every
//                       change starts again from the clip as it was; Space plays it. Apply / Enter: one undo step, and the
//                       settings are Quantize's from then on (ViewPrefs, kept between starts); Cancel, Esc or a press
//                       outside: the clip and the settings as they were.
//
// CPU: nothing until it is asked for; then O(transients of the clips) per change of a control.
//
// UI thread only.

#include <optional>
#include <vector>

#include "pq/core/grid.h"
#include "pq/document/edit_core.h"
#include "pq/ui/radial_menu.h"
#include "pq/views/view_context.h"

namespace pq::views {

struct ClipQuantize {
  std::vector<doc::ClipRef> clips;
  std::optional<TickRange> part;  // song ticks: only the hits in it (none: the whole clips)
  double pxPerTick = 0.0;         // the display's zoom (logical px): an adaptive grid's cells
};

// False: nothing moved (the status line says why, but where all of it is on its lines already).
bool quantizeClips(ViewContext& ctx, const ClipQuantize& what);
// `around`: what the popover keeps clear of (device px), centred on `atX`. Null: nothing to quantize (the status line).
ui::RadialMenu* openQuantizeSettings(ViewContext& ctx, ui::Widget& from, const ui::IRect& around, float atX, ClipQuantize what);

}  // namespace pq::views
