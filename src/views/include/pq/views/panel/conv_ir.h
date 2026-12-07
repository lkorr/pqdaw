#pragma once

// CV.2 (docs/plans/CV.md "Face"; pq/document/modules.h "the Convolution Reverb"): the Convolution Reverb face's IR
// elements, both bound (slot 0, a Data binding) to the group's Convolver engine:
//
//   convir      the IR DISPLAY — the source IR's decay envelope (its peak per bin in dB, −72 … 0, over the source's
//               whole length: pq/dsp/conv_irs.h ConvIrSummary), the parts Start / Length trim away dimmed, the kept
//               part drawn AS IT PLAYS: mirrored when Reverse is on (with a ◀ at its top), faded by Decay (in prepared
//               time: Stretch scales it), and the prepared IR's measured RT60 ("RT60 2.59 s") in its top-right corner.
//               The prep values are the Convolver's data knobs as the panel target shows them (PanelTarget::position
//               of a Setting binding on each field: a knob being dragged moves the display before its one commit).
//               The summary comes from PanelTarget::convolverIr (the link's, made where it prepares the IR; never the
//               audio thread's engine); while the data's IR key (meta::convolverIrKey) is not the summary's and a source
//               exists, the element ticks (one locked map lookup a frame) until the new one arrives, then stops.
//   convirmenu  the IR's NAME and MENU — the sample's display name, or the built-in's (modules.h convolutionIrName);
//               a click opens the presets (Room, Hall, Plate, Chamber, Spring: ops::setConvolutionPreset, one undo
//               step; the IR playing ticked) and "Sample…" (SP.1's sample picker: the chosen file becomes the IR,
//               ops::setConvolutionIr, one undo step).
//
// CPU: the display's two polylines (dimmed, kept) are built only when the summary, a prep value or the element's size
// changes (ConvIrShown::builds counts them); a paint draws them (≤ 2 × 258 points) and one text run. Idle, nothing
// runs; the poll above stops once the IR is in. UI thread only.

#include <cstdint>
#include <vector>

#include "pq/ui/draw_list.h"

namespace pq::views::panel {

class Element;

// What a `convir` element shows now (tests).
struct ConvIrShown {
  bool summary = false;              // an IR summary is drawn (none: "No IR yet")
  double seconds = 0.0;              // the source's length
  double start = 0.0, end = 0.0;     // the kept part (source seconds)
  bool reverse = false;
  bool pastEnd = false;              // BR.X: Start is at or past the source's end: nothing kept, the wet signal silent
  double rt60 = 0.0;                 // the readout (0: "—")
  std::vector<ui::Vec2> kept;        // the kept part's envelope, element-local, left to right
  uint64_t builds = 0;               // polylines built so far (the cache)
  bool waiting = false;              // polling for the summary of the data's IR
  uint64_t key = 0, summaryKey = 0;  // the data's IR key, the summary's
};
// `e`'s state when it is a `convir` element (after a paint); false: it is not one.
bool convIrShown(const Element& e, ConvIrShown& out);

}  // namespace pq::views::panel
