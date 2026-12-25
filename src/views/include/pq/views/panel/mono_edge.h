#pragma once

// SI.7 (docs/plans/SI.md "SI.7"): the MONO EDGE element, kind `monoedge` — the handle of a frequency drawn on a Stereo
// Image display: everything below it (edge "low") or above it (edge "high") is mono. The Stereo Imager's face has one of
// each over its pan curve; any panel may place one. Registered by elements.cpp.
//
//   bindings  slot 0 "value": the frequency's Control (Mono Low's or Mono High's value block; its curve reads in Hz).
//             slot 1: unbound (a ValueElement's second value: it has none).
//             slot 2 "image": the binding of the `stereoimage` element it lies over (the same rect), whose mapping of
//             frequency to y it takes (views::StereoImagePlot, as `pancurve` does). Unbound: the default mapping.
//             slot 3 "other end": the Control of the other handle (a drag stops there). Unbound: none.
//   style     edge  "low" | "high"
//   drawn     a flat tab (the pan curve's nodes are round), at rest in the middle of the plot's bottom / top edge; away
//             from it a line across the plot at the frequency, the plot from that edge to the line tinted, "MONO" and
//             the frequency beside the tab.
//   gestures  drag the tab up / down (Shift: fine); within a unit of its edge it is at the end of its travel: off.
//             Double-click: the default. The rest is every value control's (ValueElement: right-click, keys, lanes, the
//             spread tool, depth rings along the image's middle). Only the tab takes the mouse: the plot, tinted or not,
//             stays the pan curve's.
//   met       the low handle's tab hangs under its line and the high one's stands on it, so both can be taken where the
//             two lines meet. Where they lie on each other (met at an edge of the plot), the press is that one's which has
//             somewhere to go: the one further from its own edge.
//
// CPU: a repaint is at most two rounded rects for the tab, a rect, a line and one text. UI thread only.

#include "pq/ui/draw_list.h"

namespace pq::views::panel {

class Element;

// What a `monoedge` element shows (tests), element-local.
struct MonoEdgeShown {
  bool high = false;
  bool on = false;      // away from its edge: that part of the spectrum is mono
  double hz = 0.0;
  float y = 0.0f;       // its line
  ui::Rect tab;
  ui::Rect plot;        // the image's plot
};
// `e`'s state when it is a `monoedge` element; false: it is not one.
bool monoEdgeShown(const Element& e, MonoEdgeShown& out);

}  // namespace pq::views::panel
