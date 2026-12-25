#pragma once

// SI.2 (docs/plans/SI.md "Face"): the PAN CURVE element, kind `pancurve` — a pan curve p(f) drawn and edited ON a Stereo
// Image display (the Stereo Imager's face; any panel may place one). Registered by elements.cpp.
//
//   bindings  slot 0 "engine": a Data binding on an engine whose data is the pan curve record of pq/meta/imager.h
//             ({nodes: [{freq, pan}], boost}: `meta:imager_eq`).
//             slot 1 "image": the binding of the `stereoimage` element it lies over (the same rect). The element takes its
//             mapping — frequency ↔ y, position ↔ x, the X zoom, the plot's rect — from that element's face
//             (views::StereoImagePlot: the face's own paint uses the same object), so the curve sits on the picture's
//             axes whatever the display's options are. Unbound: the Stereo Image's default mapping.
//             slot 2 "scale" (BR.AA): a Control binding on the Scale (the imager's value block: its curve's value at the
//             position shown — in a ghost pass where modulation has it). Unbound: 100 %.
//             slots 3 "mono low" and 4 "mono high" (SI.7): Control bindings on the two frequencies. Unbound: off.
//   x         where a mono source LANDS on the image at pan p: the display shows (R² − L²) / (R² + L²) of the channel
//             powers, so with the imager's gains (dsp::imagerGains) a pan p is drawn at sin(p·π/2), and a point drawn at
//             image position x is the pan (2/π)·asin(x). (QUESTIONS Q?-SI.2-a.)
//   drawn     a dashed centre line; the curve p(f) through the nodes (dsp::imagerPan) with a handle per node; when Scale
//             is not 100 %, p(f) dimmed and a brighter line at p_eff(f) (dsp::imagerPanEff: what is heard); SI.7: the
//             same with Mono Low or Mono High on: the brighter line is where the source lands with what they leave of
//             its side (dsp::sideBandGain), so it runs into the centre line there, and the dimmed curve goes on with its
//             nodes; the pointer's frequency and pan (a node's own under the pointer).
//   gestures  drag on the empty plot  freehand: the stroke REPLACES the curve over the frequency span it covered. The
//                                     stroke is kept as a function of frequency (a row per quarter unit of y, the
//                                     latest x per row: going back over a frequency overwrites it), simplified by
//                                     Ramer–Douglas–Peucker in display space (1.5 device px; the tolerance grows until
//                                     the curve has at most dsp::kImagerMaxNodes nodes) and written as nodes at every
//                                     move — the DSP follows the drag — in ONE undo step
//             drag a node             its frequency (between its neighbours) and pan; Shift: fine (a tenth); Ctrl: its
//                                     frequency stays what it was at the press. One undo step
//             double-click a node     deletes it;  double-click the empty plot: a node there ON the curve
//             right-click             a menu: Delete node (on one), Reset curve, the presets (doc::imagerPresetName)
//             Every edit is doc::ops::setImagerCurve / setImagerPreset through PanelTarget::run (a data write: no
//             compile; the link re-designs the filters off the audio thread, latest wins).
//   presses   the element takes only presses on the image's PLOT (not on its SET / FREEZE chips, not while its settings
//             sheet covers it): those reach the display under it. A node's handle lying on a chip is the curve's.
//
// CPU: the polylines (≤ 2 × ~160 points) and the handles are rebuilt only when the data, the mapping, the size, the Scale or
// a mono frequency changes
// (PanCurveShown::builds); a paint draws them, one dashed line and one text run. UI thread only.

#include <cstdint>
#include <optional>
#include <vector>

#include "pq/dsp/imager.h"
#include "pq/ui/draw_list.h"

namespace pq::views::panel {

class Element;

// What a `pancurve` element shows now (tests; after a paint).
struct PanCurveShown {
  std::vector<dsp::ImagerNode> nodes;  // the data's
  double scale = 1.0;
  std::vector<ui::Vec2> line;     // p(f), element-local, low frequency first
  std::vector<ui::Vec2> eff;      // what is heard: p_eff(f), SI.7: with what is left of the side; empty while that is p(f)
  std::vector<ui::Vec2> handles;  // one per node
  // SL.5: on a lane page (PanelTarget::laneShown) the lane's record is shown and edited (doc::metaLaneData); `lane`
  // its index, `ownLane` whether it has its own record, `ghost` All's curve p(f) drawn faintly behind it (empty: on
  // All, or the lane follows All).
  std::optional<uint32_t> lane;
  bool ownLane = false;
  std::vector<ui::Vec2> ghost;
  ui::Rect plot;                  // the image's plot, element-local
  float centreX = 0.0f;           // the dashed centre line's x
  uint64_t builds = 0;            // polylines built so far (the cache)
  bool drawing = false;           // a freehand stroke runs
};
// `e`'s state when it is a `pancurve` element; false: it is not one.
bool panCurveShown(const Element& e, PanCurveShown& out);
// Where (hz, pan) lies on `e` (element-local); {0, 0} when it is not a `pancurve` element.
ui::Vec2 panCurvePoint(const Element& e, double hz, double pan);

}  // namespace pq::views::panel
