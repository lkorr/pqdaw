#pragma once
// MD.1 (docs/plans/MD.md; model.h "Modulation wires"; pq/document/wire_depth.h): the DEPTH ARCS a knob shows while a
// cable into it is in the modulation focus (ViewContext::modulationFocus: the selected cable, or every cable out of a
// selected block) — every Depth cable into the knob as its own arc (a colour per source; the focused one on top), from
// the knob to knob + depth in travel (bipolar: both sides). The panel knobs draw them (circuit faces, opened panels, the
// Device view: panel/elements.cpp), dragging one sets its depth, Alt+click toggles its polarity; the cable menus add
// the depth items below. All of it UI-thread code.

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pq/document/model.h"
#include "pq/ui/overlay.h"
#include "pq/ui/theme.h"

namespace pq::views {

class ViewContext;

struct DepthArc {
  doc::WireId wire;
  float lo = 0.0f, hi = 0.0f;  // the arc's ends: knob positions in [0, 1]
  float end = 0.0f;            // the depth handle: knob + depth (clamped)
  double depth = 0.0;
  bool bipolar = false;
  bool focused = false;  // in the focus: drawn on top (outermost), with its handle
  ui::Rgba colour = 0;
  friend bool operator==(const DepthArc&, const DepthArc&) = default;
};

// The arcs of control (`device`, `param`) whose knob sits at `pos`: every Depth cable into it, in wire id order with
// the focused ones last, when at least one of them is in `focus` (sorted); else none. Cleared first.
void depthArcs(const doc::Project& p, std::span<const doc::WireId> focus, doc::DeviceId device, std::string_view param,
               double pos, std::vector<DepthArc>& out);
// One arc's ends for a knob at `pos` (unipolar: pos … pos + depth; bipolar: pos ± |depth|; clamped to [0, 1]).
void depthArcSpan(double pos, double depth, bool bipolar, float& lo, float& hi, float& end) noexcept;
// A source's arc colour: stable per source (device or note source), from a small signal palette.
ui::Rgba depthColour(const doc::Wire& w) noexcept;
// The modulation focus a selection gives: the Depth cables among `wires`, and every Depth cable leaving one of
// `devices` or a block inside it (a group's: an LFO's cable leaves from the block that feeds its Out).
std::vector<doc::WireId> modulationFocusOf(const doc::Project& p, std::span<const doc::WireId> wires,
                                           std::span<const doc::DeviceId> devices);
// The cable menu's depth items for cable `id` (a separator first): Unipolar, Bipolar, Raw (checked as they are),
// Invert, Reset Depth — each one undo step through `ctx`'s store. None for a cable that cannot be a Depth cable
// (doc::knobTarget false: into an input, a main port, a mixer).
void appendDepthItems(std::vector<ui::MenuItem>& items, ViewContext& ctx, doc::WireId id);
// "LFO: depth +25 % bipolar" (the hover help and the status line).
std::string depthText(const doc::Project& p, const doc::Wire& w);
// The name of a cable's source as the arcs' help names it (a block inside a group: the group's name).
std::string depthSourceName(const doc::Project& p, const doc::Wire& w);

}  // namespace pq::views
