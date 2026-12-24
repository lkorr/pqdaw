#pragma once

// GL.4 (docs/plans/BR14.md "GL.4"): the rules every groove editor shares about the LAYER it edits — the arrangement's
// groove strip and rows, the circuit's groove block, the piano roll's Groove lane. Which layer a track edits is one
// value per track in the ViewContext (ViewContext::grooveLayer); every edit is doc::ops::setGrooveLayer. This header
// holds the rest, once:
//   Period         the period menu (the strip's header, the roll's lane header): Beat edits the beat layer; Bar,
//                  2 Bars, 4 Bars the bar layer over that span
//   layerDefault   an off layer as shown until its first edit: doc::grooveStart (GU3.1: a MOS at 1:1, so nothing moves).
//                  GL.6 (the layers nest: doc groove.h
//                  "Layers"): the bar layer cut in the signature's beats (its N: the meter as written); the beat
//                  layer over one beat of the section (doc::grooveBeatPeriod: the bar layer's N-th when that is on,
//                  else a beat of the signature) cut in as many cells of the editor's grid as it holds (gridDivisions:
//                  at least 2, at most doc::kMaxGrooveDivisions; no grid: 4)
// Private to pq_views. UI thread only.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "pq/core/grid.h"
#include "pq/core/time.h"
#include "pq/document/edit_core.h"
#include "pq/document/groove.h"

namespace pq::views {
class ViewContext;
}

namespace pq::views::groove {

enum class Period : uint8_t { Beat, Bar, TwoBars, FourBars };
inline constexpr int32_t kPeriodCount = 4;
inline constexpr const char* kPeriodNames[kPeriodCount] = {"Beat", "Bar", "2 Bars", "4 Bars"};

// The span of `p` in the signature `sig`.
Ticks periodTicks(Period p, TimeSignature sig) noexcept;
// The layer `p` edits.
constexpr doc::GrooveLayer layerOf(Period p) noexcept { return p == Period::Beat ? doc::GrooveLayer::Beat : doc::GrooveLayer::Bar; }
// The menu entry of a shown layer: Beat for the beat layer; for the bar layer the choice its period is (nullopt: none).
std::optional<Period> periodChoice(doc::GrooveLayer l, Ticks period, TimeSignature sig) noexcept;

// As many cells of `cell` ticks as `period` holds, in [2, kMaxGrooveDivisions] (cell ≤ 0: 4).
int64_t gridDivisions(Ticks period, Ticks cell) noexcept;
// The grid cell at `at` of an editor's grid (0: no grid).
Ticks gridCell(const Grid& g, Ticks at) noexcept;
// The grid of an editor without a time axis of its own (the circuit's groove block): the shared grid spec at a
// reference zoom (a beat kRefBeatPx logical px wide).
inline constexpr double kRefBeatPx = 96.0;
Grid referenceGrid(const GridSpec& spec, const TimeSigMap& sigs) noexcept;
// An off layer's default (see the top) in a section whose layers are `section` (null: none yet).
doc::Groove layerDefault(doc::GrooveLayer l, TimeSignature sig, Ticks cell, const doc::GrooveLayers* section = nullptr);

// ---- storing ----
// One plain edit (one undo step): `e` dispatched; false when it is refused or changes nothing (the reason, prefixed
// with `what`, in the status line).
bool storeEdit(ViewContext& ctx, const doc::ops::EditResult& e, std::string_view what);
// A groove gesture (a node drag, a header value drag, a ring drag): its base (what was shown at the begin), the latest
// proposal, the one not stored yet, and the store side — ONE undo step of replacing dispatches.
struct LayerGesture {
  doc::Groove base;
  std::optional<doc::Groove> shown;    // the latest proposal
  std::optional<doc::Groove> pending;  // a proposal not dispatched yet (the editors that flush once per frame)
  std::string label;
  bool open = false;  // the store gesture is open
  doc::Snapshot base_doc;  // the document it was opened on (null before): each step replaces the last, so it is made from this
  // `e` replacing the gesture's previous step (the first opens the store gesture). False: nothing stored — another
  // gesture holds the store (the end stores it as one plain step), or `e` is refused, or empty before the first step
  // (after it an empty `e` puts the document of the begin back: a drag that came back to where it started).
  bool dispatch(ViewContext& ctx, const doc::ops::EditResult& e);
  // The store gesture ended: commit (ONE undo step) or cancel (the document as at the begin). No-op when not open.
  void finish(ViewContext& ctx, bool commit);
};

}  // namespace pq::views::groove
