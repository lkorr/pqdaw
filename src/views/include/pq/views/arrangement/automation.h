#pragma once

// Automation lanes in the arrangement (T3.15, SPEC §9.6; Live 12's breakpoint envelopes).
//
//   ┌──────────────────────────────────────────────────────┬────────────────────────────┐
//   │ track row: clips; in automation mode (A) the chosen  │ header: … [Volume ▾] (A)  ▸ │  ArrangementView rows
//   │ parameter's envelope drawn over them                 │                            │
//   ├──────────────────────────────────────────────────────┼────────────────────────────┤
//   │ lane: one parameter's envelope (breakpoints, curved  │ lane header: ● Volume ▾ + − │  lane[i] (AutomationLaneRow)
//   │ segments, jumps); a dashed line when not automated   │                            │
//   └──────────────────────────────────────────────────────┴────────────────────────────┘
//
// Which lanes a track shows, the parameter shown over its clips and automation mode itself are view state (not in
// the document, not undoable, Q15; a lane's height is the document's LaneView when the lane exists). The chooser
// offers the track's mixer parameters (volume, pan, activator, sends) and every main tuning's continuous parameters
// (reference, EDO equave, MOS generator / period / stretch); a tuning parameter has at most one lane in the project
// (the document's rule), so a tuning automated on another track is shown, and edited, where it lives. T4.18: then a
// section per device of the track's chain (racks included, in chain order): its params (a rack: its visible macros and
// the chain selector), a section per rack chain (volume, pan) and one for the wires into the track's devices (their
// amounts). A device lane is drawn like the others in the knob's own scale (exponential, dB, linear) and labelled
// "<device>: <param>"; it lives on the device's track and follows the device (the document's rule).
//
// Editing (each gesture is one pq::doc::ops edit = one undo step; on an existing lane the ChangeSet is
// Automation-only, never Structural):
//   click on the line           adds a breakpoint there (time snapped to the grid, value on the line); dragging on
//                               moves it
//   press on a breakpoint       selects it (Shift / Ctrl toggles it in a multi-selection); a drag moves the selected
//                               points (relative snap in time, value in the lane's display scale; points cannot pass
//                               their unselected neighbours); the value is read out next to the point while dragging
//   double-click a breakpoint   deletes it; Delete deletes the selected breakpoints
//   drag elsewhere in a lane    a time selection in that lane; it selects the breakpoints inside it
//   draw mode (B), drag         BR.AE: a freehand stroke replacing the envelope over the swept range, thinned to 0.5 %
//                               of the lane's height (moving back in time trims it); Shift: one flat step per grid
//                               cell; a click writes one cell. No breakpoint hit zones in draw mode (crosshair).
//   Alt+drag on a segment       bends it (the curve law of pq/core/automation_curve.h, Q39: up bulges it upwards)
//   right-click                 the envelope menu: Insert Shape ▸ (Ramp Up / Ramp Down / Sine / Triangle / Square /
//                               Saw over the time selection), Delete Breakpoints, Re-enable Automation, the lane's
//                               parameter, Show / Hide lanes, Automation Mode
// The first edit of a parameter that has no lane yet creates the lane in the same undo step (AddAutomationLane is
// Structural by the document's rule: the parameter becomes an audio-rate signal, T3.16).
//
// Automated state (Live): automated parameters show a red marker on their controls (mixer strips, lane headers); a
// hand-made change of an automated parameter overrides its automation (ViewContext::automationOverridden): the
// envelope turns grey and "Re-enable Automation" (the button above the track headers, the envelope menu) clears it.
// State only until T3.17 lowers it.
//
// Rendering: envelopes are feathered ribbons (pq/ui/lines.h smoothPolyline). The polyline has a vertex per
// breakpoint (straight segments need no more), curved segments are subdivided to ≤ kMaxChordPx device px, and runs of
// vertices inside one pixel column collapse to first / min / max / last, so a lane costs O(visible width) however
// many breakpoints it has. Every band paints only inside its rect and the paint clip; a drag frame damages the
// columns between the moved points' unmoved neighbours (old and new) in every band showing that parameter.
// With the renderer's TileAtlas (T3.x-fix-paint) an automated band's line is rasterised once per lane snapshot and
// zoom into tiles of 512 timeline px and drawn as one quad per chunk (automation_tiles.cpp); the ribbon is the
// fallback (no GPU, a band being dragged, while zooming, until onFrame has built a chunk).
//
// UI thread only. Nothing here is RT-safe except the pure evaluation helpers (EnvelopeCursor).

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "pq/core/automation_curve.h"
#include "pq/core/grid.h"
#include "pq/core/time.h"
#include "pq/document/edit_automation.h"
#include "pq/document/model.h"
#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/ui/tile_atlas.h"
#include "pq/ui/widget.h"

namespace pq::doc {
class DeviceLibrary;  // pq/document/devices.h
}

namespace pq::views {

class ArrangementView;
class ViewContext;
namespace arrangement {
class EditSurface;  // TX.lane-edit (src/arrangement/edit_surface.h)
}

namespace automation_metrics {
inline constexpr float kLaneHeight = 40.0f;      // default lane height (logical px)
inline constexpr float kMinLaneHeight = 20.0f;
inline constexpr float kMaxLaneHeight = 320.0f;
inline constexpr float kLanePad = 4.0f;          // logical px between a lane's edges and the envelope's range
inline constexpr float kPointRadius = 3.0f;      // breakpoint handle (logical px)
inline constexpr float kPointGrab = 6.0f;        // a press this close to a breakpoint grabs it
inline constexpr float kLineGrab = 4.0f;         // a press this close to the line adds a point there
inline constexpr float kLineWidth = 1.5f;        // envelope ribbon core (logical px)
inline constexpr float kMaxChordPx = 2.0f;       // curved segments: subdivision chord (device px)
inline constexpr float kCurveDragPx = 120.0f;    // Alt-drag: logical px of vertical travel for curve 0 → ±1
inline constexpr float kChooserHeight = 14.0f;   // header parameter chooser
inline constexpr float kHandleMinSpacing = 12.0f; // logical px per breakpoint (band average) below which only selected handles show
}  // namespace automation_metrics

// ---- parameters ------------------------------------------------------------------------------------------------

// How a parameter's values map onto a lane's height: norm 0 = bottom, 1 = top.
struct ParamDisplay {
  enum class Scale : uint8_t {
    Linear,    // lo … hi
    Fader,     // volume / sends: the mixer's fader position (volumeToFader), as Live draws volume envelopes
    Log,       // Hz: log2 between lo and hi
    Inverted,  // the activator: TrackMute 0 (on) at the top, 1 (off) at the bottom
    Db,        // T4.18: a device's dB param (a linear gain): linear in dB between the gains lo and hi (its knob)
  };
  Scale scale = Scale::Linear;
  double lo = 0.0, hi = 1.0;
};
// (GU.1: a device param's lane holds knob positions, 0 … 1, whatever its unit.)
ParamDisplay paramDisplay(const doc::Project& p, const doc::ParamRef& r) noexcept;
// Display position of a value (clamped to [0, 1]) and back (to a value inside the parameter's range).
double displayNorm(const ParamDisplay& d, double value) noexcept;
double displayValue(const ParamDisplay& d, double norm) noexcept;

// T4.18: `lib` (the device library; null: none) gives a device param its label, unit and curve: without it, its name.
// "Volume", "Pan", "Track Activator", "Send A", "31-EDO: Equave", "5L 2s: Generator" (tuning slot name first).
// T4.18: "Auto Filter: Frequency", "Audio Effect Rack: Macro 1", "Chain 1: Volume", "LFO > Frequency: Amount".
std::string paramName(const doc::Project& p, const doc::ParamRef& r, const doc::DeviceLibrary* lib = nullptr);
// Short form for the track header's chooser: "Volume", "Pan", "Activator", "Send A", "5L 2s Generator"; T4.18: the
// device param's label ("Frequency", "Macro 1", "Chain 1 Volume", "LFO Amount").
std::string paramShortName(const doc::Project& p, const doc::ParamRef& r, const doc::DeviceLibrary* lib = nullptr);
// The value as Live shows it: "-3.0 dB" / "-inf dB", "25L" / "C", "On" / "Off", "702.0 ¢", "440.0 Hz".
std::string formatParamValue(const doc::ParamRef& r, double v);
// T4.18: the same for any param, a device param as its knob shows it ("1.20 kHz", "-6.0 dB", "50 %").
std::string formatParamValue(const doc::Project& p, const doc::ParamRef& r, double v, const doc::DeviceLibrary* lib);
// The parameter's value without automation (the mixer setting, the tuning definition's number; T4.18: the device's
// set value or its patch's default, the macro, the chain's volume / pan, the wire's amount).
double currentParamValue(const doc::Project& p, const doc::ParamRef& r, const doc::DeviceLibrary* lib = nullptr) noexcept;
// Whether `r` names something that exists in `p` and can be automated (a removed return or tuning: false).
bool paramValid(const doc::Project& p, const doc::ParamRef& r) noexcept;
// Whether it belongs to a band the EQ brush made (modules_eq.h kBandStrokesSetting): three lanes a band, and dozens of bands.
bool drawnByBrush(const doc::Project& p, const doc::ParamRef& r) noexcept;
// T4.18: the range a lane's values are clamped to while editing: the display range for device params (the document
// leaves theirs open), else doc::paramRange.
doc::ParamRange editRange(const doc::Project& p, const doc::ParamRef& r) noexcept;

// One entry of a track's parameter chooser.
struct ParamChoice {
  doc::ParamRef param;
  std::string group;         // "Mixer", the tuning slot's name; BR22.H: the module's (else the device's), "Modulation"
  std::string label;         // "Volume", "Generator", …
  bool automated = false;    // a lane exists (anywhere in the project)
  bool elsewhere = false;    // a tuning parameter automated on another track (shown and edited there)
  doc::DeviceId head = {};   // BR22.H: the module (else the device) it belongs to: two of one name stay two groups
};
// Mixer parameters of `t` (volume, pan, activator unless the master, a send per return for tracks with sends),
// then each main tuning's continuous parameters; T4.18: then each device of t's chain (racks included, in chain
// order: a rack's visible macros and selector, then its chains' volume and pan, then the devices inside), and the
// amounts of the wires into t's devices. A macro-mapped param (it plays its macro) only while it has a lane.
std::vector<ParamChoice> paramChoices(const doc::Project& p, const doc::Track& t, const doc::DeviceLibrary* lib = nullptr);

// The lane automating `r` anywhere in the project and the track holding it (nullptr: not automated).
struct LaneLookup {
  doc::TrackId owner;
  const doc::AutomationLane* lane = nullptr;
};
LaneLookup findAutomationLane(const doc::Project& p, const doc::ParamRef& r) noexcept;

// ---- envelope evaluation (shared curve law, pq/core/automation_curve.h) -------------------------------------------

// Evaluates an envelope at non-decreasing ticks, walking its points once: amortised O(1) per call instead of
// pq::evalAutomation's binary search. at(t) equals evalAutomation(points, t, fallback). Allocation-free; RT-safe.
class EnvelopeCursor {
public:
  EnvelopeCursor(std::span<const doc::Breakpoint> pts, double fallback) noexcept : pts_(pts), fallback_(fallback) {}
  // `t` must not be less than the previous call's (else call reset()).
  double at(double t) noexcept {
    const size_t n = pts_.size();
    if (n == 0) return fallback_;
    while (i_ < n && static_cast<double>(pts_[i_].tick) <= t) ++i_;  // i_ = first point with tick > t
    if (i_ == 0) return pts_.front().value;
    const doc::Breakpoint& a = pts_[i_ - 1];
    if (static_cast<double>(a.tick) == t || i_ == n) return a.value;
    return pq::automationSegmentValue(a, pts_[i_], t);
  }
  void reset() noexcept { i_ = 0; }

private:
  std::span<const doc::Breakpoint> pts_;
  double fallback_ = 0.0;
  size_t i_ = 0;
};

// One vertex of an envelope's polyline, in ticks and parameter units (double: what painting maps to pixels).
struct EnvelopeVertex {
  double tick;
  double value;
};
// The envelope over [t0, t1] as a polyline: the value at t0, every breakpoint inside (both points of a jump: the
// value arriving, then the value from there), curved segments subdivided so no chord spans more than
// `maxChordTicks`, the value at t1. Every vertex lies exactly on the envelope (evalAutomation at its tick; the first
// vertex of a jump: the left limit). `out` is overwritten (its capacity reused).
void envelopeVertices(std::span<const doc::Breakpoint> pts, double fallback, double t0, double t1, double maxChordTicks,
                      std::vector<EnvelopeVertex>& out);

// TL.5: the pin glyph of a lane's header (arrangement lane header, band sub-lane badge): a pushpin, filled when the lane
// is pinned, outlined on the follow lane. `r`: device px; `unit`: device px per logical px.
void paintLanePin(ui::DrawList& dl, const ui::Rect& r, bool pinned, ui::Rgba col, float unit);

// ---- the arrangement's automation (owned by ArrangementView) -----------------------------------------------------

// An automation lane shown under a track (ArrangementView::laneRows()).
struct AutomationLaneRow {
  doc::TrackId track;          // the track it is shown under
  int32_t row = -1;            // that track's row index (ArrangementView::rows())
  uint32_t index = 0;          // its position among the track's shown lanes
  doc::ParamRef param;
  doc::TrackId owner;          // the track holding the lane (invalid: not automated yet)
  const doc::AutomationLane* lane = nullptr;
  int32_t y = 0;               // device px from the top of the track content (as ArrangementRow::y)
  int32_t h = 0;               // device px (the bottom pixel row is the separator)
};

// Where an envelope is drawn and edited: a lane, or a track row in automation mode (its chosen parameter).
struct AutomationBand {
  doc::TrackId track;          // the row's track (a lane's: the track it is shown under)
  doc::ParamRef param;
  doc::TrackId owner;          // the track holding the lane (invalid: not automated yet)
  const doc::AutomationLane* lane = nullptr;
  ui::IRect rect;              // device px, window coordinates (without the separator row)
  float top = 0.0f;            // device y of display value 1 (the envelope's range: top … bottom)
  float bottom = 0.0f;         // device y of display value 0
  bool overClips = false;      // a track row in automation mode (else a lane)
  bool pinned = false;         // a return / master row (pinned at the bottom)
  int32_t laneIndex = -1;      // laneRows() index (lanes)
  int32_t row = -1;            // TX.lane-edit: its row on its surface (whose time axis it is drawn on)
};

class ArrangementAutomation {
public:
  // FZ.3: the frozen track a device lane of band `b` belongs to (doc::laneHome; its device lanes are frozen content),
  // or invalid. Its band is drawn greyed and a press there only explains (ViewContext::refuseFrozen).
  doc::TrackId frozenLane(const AutomationBand& b) const;
  explicit ArrangementAutomation(ArrangementView& view);
  ~ArrangementAutomation();
  ArrangementAutomation(const ArrangementAutomation&) = delete;
  ArrangementAutomation& operator=(const ArrangementAutomation&) = delete;

  // ---- automation mode (A): every track row shows its chosen parameter's envelope over the clips ----------------
  bool mode() const noexcept { return mode_; }
  void setMode(bool on);

  // ---- lanes under a track (view state) ------------------------------------------------------------------------
  // TL.5 (Q239 option 1): a track's lanes are its PINNED lanes (in order) and below them its one FOLLOW lane, which shows
  // the parameter last asked for (a control pressed in the project patch view, a knob's "Show Automation", the tunings
  // panel): asking for another parameter re-points it instead of adding a lane. Pinning keeps a parameter as a lane of its
  // own; while the follow lane's parameter is pinned the two are one lane (the pinned one), so a parameter never shows
  // twice. Pinned = an automated lane's LaneView::visible (saved with the project: the first show after loading pins the
  // visible automated lanes); the follow lane's parameter is session view state like the shown flag (not undoable, Q15).
  bool lanesShown(doc::TrackId t) const noexcept;
  // Shows / hides the track's lanes. The first time: its automated parameters (LaneView::visible ones) pinned and the
  // follow lane on the chosen parameter. TL.2: a return's / the master's too (shown under its band lane in the project
  // patch view; the arrangement's pinned rows have no lanes).
  void showLanes(doc::TrackId t, bool on);
  // The parameters of the track's lanes, in order: the pinned ones, then the follow lane's (empty while hidden). Invalid
  // ones (a removed return) are dropped.
  std::vector<doc::ParamRef> shownLanes(doc::TrackId t) const;
  // The lane chooser: shows `p` in lane `index` (a parameter shown in another lane of the track swaps places; on the
  // follow lane: re-points it).
  void setLaneParam(doc::TrackId t, size_t index, const doc::ParamRef& p);
  // "+": a new pinned lane with the next parameter not shown yet (automated ones first). False when every one is shown.
  bool addLane(doc::TrackId t);
  // T4.18 ("Show Automation" on a knob) / TL.5: points t's follow lane at `p` (a pinned `p`: its pinned lane is revealed
  // and the follow lane keeps its parameter), shows t's lanes and makes `p` the parameter drawn over t's clips in
  // automation mode. TL.2: a return / master likewise (its lanes show in the project patch view only).
  void showParam(doc::TrackId t, const doc::ParamRef& p);
  // PB.7: the LAST TOUCHED parameter (a gesture in a plugin's own editor): `p` becomes t's chosen parameter (automation
  // mode draws it over t's clips) and, while t's lanes are shown, its follow lane's (a pinned `p` is shown already);
  // hidden lanes stay hidden and no lane is created — drawing on the follow lane or the row creates it.
  void touchParam(doc::TrackId t, const doc::ParamRef& p);
  // TL.5: whether `p` is pinned under `t`; the follow lane's parameter (nullopt: none yet); whether lane `p` under `t` is
  // the follow lane (shown and not pinned).
  bool pinned(doc::TrackId t, const doc::ParamRef& p) const noexcept;
  std::optional<doc::ParamRef> followParam(doc::TrackId t) const;
  bool isFollowLane(doc::TrackId t, const doc::ParamRef& p) const;
  // TL.5: pins `p` under `t` (a lane of its own above the follow lane; LaneView::visible on) / unpins it (its lane goes
  // unless the follow lane shows it; LaneView::visible off). setPinned does either.
  void pin(doc::TrackId t, const doc::ParamRef& p);
  void unpin(doc::TrackId t, const doc::ParamRef& p);
  void setPinned(doc::TrackId t, const doc::ParamRef& p, bool on) { on ? pin(t, p) : unpin(t, p); }
  // "−": hides lane `index` (a pinned one is unpinned; the follow lane hides until a parameter is asked for or the lanes
  // are shown again); the last one hides the lanes.
  void hideLane(doc::TrackId t, size_t index);
  // The same at the view's next frame: for the lane header's own "−" (hiding removes that header widget, which must
  // not happen inside its pointer handler).
  void hideLaneLater(doc::TrackId t, size_t index);
  // TL.5: the lane header's pin: pins / unpins `p` at the view's next frame (the lanes re-lay out).
  void togglePinLater(doc::TrackId t, const doc::ParamRef& p);
  void runPending();
  // The parameter drawn over the track's clips in automation mode (the header's chooser). Default: the track's
  // first automated parameter, else its volume.
  doc::ParamRef chosen(doc::TrackId t) const;
  void choose(doc::TrackId t, const doc::ParamRef& p);
  // Lane height (logical px) and its change (LaneView::height when the lane exists, else view state).
  float laneHeight(doc::TrackId t, const doc::ParamRef& p) const;
  void setLaneHeight(doc::TrackId t, const doc::ParamRef& p, float logicalPx);

  // ---- geometry ----------------------------------------------------------------------------------------------
  // The band showing `p` for track `t` (a lane, or with overClips the track row in automation mode), when shown.
  std::optional<AutomationBand> band(doc::TrackId t, const doc::ParamRef& p, bool overClips) const;
  // The band under a device point (lanes, then automation-mode rows).
  std::optional<AutomationBand> bandAt(ui::Vec2 p) const;
  float yOfValue(const AutomationBand& b, double value) const;
  // Device position of a breakpoint in a band (as drawn now: a drag's preview included).
  std::optional<ui::Vec2> pointPos(const AutomationBand& b, doc::BreakpointId id) const;

  // ---- selection (breakpoints of one lane, and a time selection in one band) ----------------------------------
  const std::vector<doc::BreakpointId>& selectedPoints() const noexcept { return selPoints_; }
  const doc::ParamRef& selectedParam() const noexcept { return selParam_; }
  doc::TrackId selectedTrack() const noexcept { return selTrack_; }
  bool hasSelection() const noexcept { return !selPoints_.empty() || selRange_.has_value(); }
  void select(doc::TrackId t, const doc::ParamRef& p, std::vector<doc::BreakpointId> points, std::optional<TickRange> range = {});
  void clearSelection();
  const std::optional<TickRange>& timeSelection() const noexcept { return selRange_; }

  // ---- edits (each = one undo step; false when there was nothing to do or it failed: the reason in the status line)
  bool deleteSelected();
  // T4.17: arrow keys on the selected breakpoints: Left / Right by `cells` grid cells (from the earliest one), Up /
  // Down by `steps` hundredths of the lane's display range (Shift: thousandths); one undo step each.
  bool nudgeSelected(int32_t cells, double steps);
  // Replaces the envelope over the time selection with a shape spanning the lane's display range (periodic shapes:
  // one cycle per 4/4 bar of the selection, at least one).
  bool insertShape(doc::ops::ShapeKind kind);
  // "Re-enable Automation" (ViewContext::reenableAutomation).
  void reenable();
  // Menus: the envelope menu for a band (right-click), the parameter chooser (a lane's header: laneIndex ≥ 0; the
  // track header: −1).
  ui::Menu* openMenu(ui::Vec2 at, const AutomationBand& b);
  ui::Menu* openChooser(ui::Widget& from, doc::TrackId t, int32_t laneIndex);
  // TX.lane-edit: the chooser's entries for `t`'s parameter drawn over its clips (a lane window's menu); a pick chooses it
  // and turns automation mode on.
  std::vector<ui::MenuItem> parameterItems(doc::TrackId t);

  // ---- other surfaces (TX.lane-edit) ------------------------------------------------------------------------------
  // Pointer input, cursor and hover work on the surface bound by the caller (arrangement::Surfaces::Bind); a gesture
  // keeps the surface it began on. In automation mode a surface's rows show their chosen envelopes over the clips;
  // TL.2: a surface's lanes (laneRows: a band lane's sub-lanes) show theirs always. paintSurface paints those meeting
  // `clip` (the caller binds nothing; the bands carry their rows).
  void paintSurface(ui::PaintContext& ctx, arrangement::EditSurface& s, const ui::IRect& clip);
  std::optional<AutomationBand> rowBandOn(const arrangement::EditSurface& s, int32_t row) const { return rowBand(s, row, false); }
  // TL.4: the envelope as drawn in lane `laneIndex` of surface `s`, sampled at device xs [x0, x1] in `n` steps (n ≥ 2;
  // out: device points; the flat current value where the parameter has no points). False: no such lane.
  bool envelopePoints(const arrangement::EditSurface& s, size_t laneIndex, float x0, float x1, std::span<ui::Vec2> out) const;
  const arrangement::EditSurface* dragSurface() const noexcept { return drag_.kind != DragKind::None ? drag_.surface : nullptr; }

  // ---- drag state (tests, the view) ----------------------------------------------------------------------------
  bool dragging() const noexcept;
  uint8_t dragScrolls() const noexcept;  // AU.6: ui::Widget::dragScrolls of the widget the drag runs on
  void cancelDrag();
  // Esc / capture or focus lost: cancelDrag, and a time-selection drag leaves no selection (not the partial band).
  void abortDrag();
  // The value readout shown next to a dragged breakpoint (empty when none).
  const std::string& readout() const noexcept { return readoutText_; }

  // ---- internal (the arrangement's widgets) -------------------------------------------------------------------
  // Pointer input from the lanes (and the pinned rows): true when the automation took it.
  bool pointer(const ui::PointerEvent& e);
  // T4.16b: the cursor for the pointer at `p` with `mods` held: a drag's own (points Move, curve ↕, time selection
  // Arrow), else what a press there would do as press() decides it (a breakpoint: Move; the line: Pointer, a click
  // adds a point; Alt over a segment: ↕ curve; elsewhere Arrow: a time selection); nullopt where the automation would
  // not take the press (the clips' title strips in automation mode, no band).
  std::optional<ui::Cursor> cursorAt(ui::Vec2 p, ui::Mods mods) const;
  // The breakpoint a press would grab drawn enlarged (Live); true when the automation would take a press at `p`.
  // A change damages the point's columns only.
  bool hoverAt(ui::Vec2 p, ui::Mods mods);
  void clearHover();
  // The highlighted breakpoint (invalid: none).
  doc::BreakpointId hoveredPoint() const noexcept { return hover_.point; }
  // Paints the bands meeting ctx.clip: lanes (main rows) or the pinned rows' automation-mode bands.
  void paintLanes(ui::PaintContext& ctx, const ui::IRect& canvas);
  void paintPinned(ui::PaintContext& ctx, const ui::IRect& canvas);
  // The parameters of the lanes shown under `t` (ArrangementView::rebuildRows lays them out).
  void lanesFor(const doc::Project& p, const doc::Track& t, std::vector<doc::ParamRef>& out) const;
  // Paints the lanes' background before the grid, then (paintLanes) their separators and envelopes.
  void paintLaneBackgrounds(ui::PaintContext& ctx, const ui::IRect& canvas);
  // Another document (New, Open): before its rows are built (they ask lanesFor).
  void documentReset();
  // The document changed, and the rows and the lane index are the new one's: drops a drag whose lane changed or went
  // away, and the selected points that are gone.
  void afterDocumentChange();
  // Damages every band showing the lanes in `lanes` (an Automation-only document change: only they repaint).
  void damageLanes(std::span<const doc::LaneId> lanes);
  // Repaints every band (override state changed, mode toggled).
  void damageAll();

  struct Stats {
    uint32_t bandsPainted = 0;
    uint32_t vertices = 0;       // polyline vertices of the last paint
    uint32_t handles = 0;        // breakpoint handles drawn in the last paint
    // T3.x-fix-paint envelope tiles: chunks drawn from a tile / drawn directly while their tile is missing (last
    // paint); tiles rasterised and allocations that found no room (totals).
    uint32_t envTilesDrawn = 0;
    uint32_t envTilesMissing = 0;
    uint64_t envTilesBuilt = 0;
    uint64_t envTileFailures = 0;
    uint64_t strokeFits = 0;     // AQ.21: times a drawn stroke was made into breakpoints (total)
  };
  const Stats& stats() const noexcept { return stats_; }

  // ---- envelope tiles (T3.x-fix-paint; automation_tiles.cpp) ------------------------------------------------------
  // Rasterises the missing envelope tiles of the bands visible in `viewport` (LaneCanvas::onFrame; within a texel
  // budget) and damages the chunks it built so they repaint from them. True when none is missing.
  bool buildEnvelopeTiles(ui::TileAtlas* tiles, const ui::IRect& canvas, const ui::IRect& viewport);
  // A paint drew a chunk directly because its tile was missing (read and cleared by the lanes canvas: it asks for a
  // frame so onFrame builds it).
  bool takeEnvelopeTilesWanted() noexcept {
    const bool w = envTilesWanted_;
    envTilesWanted_ = false;
    return w;
  }
  size_t envelopeTileCount() const noexcept { return envTiles_.size(); }

private:
  struct TrackState {
    bool shown = false;
    bool initialised = false;
    std::vector<doc::ParamRef> pinned;        // TL.5: the pinned lanes, top to bottom
    std::optional<doc::ParamRef> follow;      // TL.5: the follow lane's parameter
    bool followHidden = false;                // TL.5: its "−" (until a parameter is asked for or the lanes are re-shown)
    std::optional<doc::ParamRef> chosen;
    std::vector<std::pair<doc::ParamRef, float>> heights;  // logical px, lanes without a document lane
  };
  enum class DragKind : uint8_t { None, Points, Curve, Range, Draw };
  struct Drag {
    DragKind kind = DragKind::None;
    arrangement::EditSurface* surface = nullptr;  // TX.lane-edit: the surface the gesture began on
    AutomationBand band;
    ui::Vec2 press{};
    double pressTick = 0.0;                // AU.6: `press` in time: it stays there when the view scrolls or zooms
    bool moved = false;
    std::vector<doc::Breakpoint> orig;     // the lane's points at the press (+ a created point)
    std::vector<uint32_t> moving;          // raw ids being moved (sorted)
    bool created = false;                  // the pressed point is new (a click on the line)
    doc::Breakpoint pressed{};             // the grabbed point as it was at the press
    Ticks dt = 0;
    double dv = 0.0;                       // parameter units, applied to every moved point (clamped per point)
    Ticks minDt = 0, maxDt = 0;
    float curve0 = 0.0f, curve = 0.0f;     // Curve: the segment's curvature at the press / now
    double curveSign = 1.0;
    doc::BreakpointId segment{};           // Curve: the point starting the segment
    Ticks anchor = 0;                      // Range
    // BR.AE Draw: the pointer's samples (tick, value = the lane's display position 0…1), ticks never decreasing (moving
    // back trims them); steps: Shift, one flat step per grid cell.
    std::vector<doc::Breakpoint> stroke;
    bool steps = false;
    std::vector<doc::Breakpoint> preview;  // the lane's points as drawn now (sorted)
    bool previewValid = false;
    bool previewDue = false;               // Draw: the stroke went on: the next paint makes the preview (AQ.21)
    // The ticks damaged last frame (and the pads in device px beyond them); t0 > t1: whole bands. damaged: any.
    double damageT0 = 0.0, damageT1 = 0.0;
    int32_t damagePadL = 0, damagePadR = 0;
    bool damaged = false;
  };

  TrackState& state(doc::TrackId t);
  const TrackState* findState(doc::TrackId t) const noexcept;
  void initLanes(TrackState& s, doc::TrackId t);
  void relayout();
  // The band a press at `p` goes to (bandAt, minus the clips' title strips in automation mode).
  std::optional<AutomationBand> pressBand(ui::Vec2 p) const;
  // The breakpoint a press at `p` grabs in `b` (index into its lane's points; −1 none): the nearest within kPointGrab,
  // later points winning ties (drawn on top).
  int32_t pointAt(const AutomationBand& b, std::span<const doc::Breakpoint> pts, ui::Vec2 p) const;
  // Whether an Alt-press at tick `t` bends a segment (one starts at or before it and ends after it).
  static bool segmentAt(std::span<const doc::Breakpoint> pts, double t) noexcept;
  // Whether a press at `p` lands on the line (within kLineGrab of the envelope's value there).
  bool onLine(const AutomationBand& b, std::span<const doc::Breakpoint> pts, ui::Vec2 p) const;
  void setHover(doc::TrackId track, const doc::ParamRef& param, bool overClips, doc::BreakpointId point, Ticks tick);
  void press(const ui::PointerEvent& e, const AutomationBand& b);
  void dragTo(const ui::PointerEvent& e);
  void anchorDrag();  // AU.6: the band and the press where they are now (the view scrolled or zoomed since)
  void release();
  void updatePreview();
  // BR.AE: the drawn stroke as breakpoints in parameter units (thinned, or Shift's grid steps); empty: nothing to write.
  std::vector<doc::Breakpoint> strokePoints();
  bool strokeSteps() const;                // flat steps per grid cell (else freehand)
  TickRange strokeCell(Ticks t) const;     // the cell a step at `t` fills
  TickRange strokeRange() const;           // the ticks strokePoints covers (without making them)
  void drawTo(ui::Vec2 pos, bool steps);
  void damageDrag();
  // The columns of ticks [t0, t1] plus padL / padR device px of every band showing `p` on every active surface (each on
  // its row's axis); t0 > t1: the whole bands.
  void damageTicks(const doc::ParamRef& p, double t0, double t1, int32_t padL, int32_t padR);
  arrangement::EditSurface& geo() const noexcept;  // the drag's surface, else the bound one
  void damageSelection();
  bool commit(const doc::ops::EditResult& e, const AutomationBand& b, std::string_view what);
  // An edit on a band's lane: on an existing lane `make(project, laneId)`; a band without a lane gets one created
  // first (one Batch, one undo step).
  template <class Make>
  bool editLane(const AutomationBand& b, std::string_view what, Make&& make);
  std::span<const doc::Breakpoint> pointsOf(const AutomationBand& b) const noexcept;
  void setLaneVisible(doc::LaneId lane, bool visible);
  void paintBand(ui::PaintContext& ctx, const AutomationBand& b, const ui::IRect& clip);
  // The line of an automated band over `vis` without tiles: the feathered ribbon, or per-column spans when dense.
  void paintEnvelopeDirect(ui::PaintContext& ctx, const AutomationBand& b, std::span<const doc::Breakpoint> pts,
                           const ui::IRect& vis, bool dense, ui::Rgba lineCol, float lineW);
  // Envelope tiles: a band's line from its chunks' tiles (false: not eligible, draw directly); `offset` = the screen x
  // of timeline px 0 the tiles use (handles follow it).
  struct EnvTileKey {
    const doc::AutomationLane* lane = nullptr;
    int64_t chunk = 0;
    double k = 0.0;
    float lineW = 0.0f;
    int32_t h = 0;
    float top = 0.0f, bottom = 0.0f;  // band-local
    ParamDisplay disp;
    bool dense = false;
    bool operator==(const EnvTileKey& o) const noexcept;
    uint64_t hash() const noexcept;
  };
  struct EnvTile {
    enum class State : uint8_t { Ready, Failed };
    EnvTileKey key;
    doc::LanePtr hold;
    ui::TileAtlas::Tile tile;
    State state = State::Failed;
    uint64_t lastUsed = 0;
  };
  bool paintEnvelopeTiles(ui::PaintContext& ctx, const AutomationBand& b, std::span<const doc::Breakpoint> pts, const ui::IRect& vis,
                          bool dense, ui::Rgba lineCol, float lineW, double& offset);
  bool envTileEligible(const AutomationBand& b, std::span<const doc::Breakpoint> pts, const ui::TileAtlas* tiles) const noexcept;
  EnvTileKey envTileKey(const AutomationBand& b, int64_t chunk, bool dense, float lineW) const;
  double envTileOffset() const noexcept;
  bool bandDense(const AutomationBand& b, std::span<const doc::Breakpoint> pts) const noexcept;
  bool rasteriseEnvTile(ui::TileAtlas& tiles, std::span<const doc::Breakpoint> pts, const EnvTileKey& key, EnvTile& e);
  AutomationBand laneBand(size_t laneIndex) const;
  std::optional<AutomationBand> rowBand(int32_t row, bool pinned) const;
  AutomationBand laneBand(const arrangement::EditSurface& s, size_t laneIndex) const;
  std::optional<AutomationBand> rowBand(const arrangement::EditSurface& s, int32_t row, bool pinned) const;
  Grid grid() const noexcept;

  ArrangementView& view_;
  ViewContext& ctx_;
  bool mode_ = false;
  std::unordered_map<uint32_t, TrackState> tracks_;
  // Selection.
  doc::TrackId selTrack_;
  doc::ParamRef selParam_;
  std::vector<doc::BreakpointId> selPoints_;
  std::vector<uint32_t> selIds_;  // raw, sorted
  std::optional<TickRange> selRange_;
  bool selOverClips_ = false;
  Drag drag_;
  // T4.16b hover: the breakpoint a press would grab (band identity + id; tick for its damage).
  struct Hover {
    doc::TrackId track;
    doc::ParamRef param;
    bool overClips = false;
    doc::BreakpointId point{};
    Ticks tick = 0;
    bool valid() const noexcept { return point.valid(); }
  };
  Hover hover_;
  std::string readoutText_;
  std::optional<std::pair<doc::TrackId, size_t>> pendingHide_;
  std::optional<std::pair<doc::TrackId, doc::ParamRef>> pendingPin_;  // TL.5
  // Paint scratch (kept: painting does not allocate once warm).
  std::vector<EnvelopeVertex> verts_;
  std::vector<ui::Vec2> poly_;
  std::unordered_map<uint64_t, EnvTile> envTiles_;  // by EnvTileKey::hash (a colliding key overwrites)
  std::vector<AutomationBand> buildBands_;          // buildEnvelopeTiles scratch
  uint64_t envTileClock_ = 0;
  bool envTilesWanted_ = false;
  Stats stats_;
  uint64_t statsFrame_ = 0;  // PaintContext::frame the stats count (a frame may paint once per damage rect)
  const arrangement::EditSurface* painting_ = nullptr;  // TX.lane-edit: the surface being painted (null: the lanes)
};

}  // namespace pq::views
