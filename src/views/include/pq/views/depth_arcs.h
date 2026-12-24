#pragma once
// MD.1 (docs/plans/MD.md; model.h "Modulation wires"; pq/document/wire_depth.h): the DEPTH ARCS a knob shows while a
// cable into it is in the modulation focus (ViewContext::modulationFocus: the selected cable, or every cable out of a
// selected block) — every Depth cable into the knob as its own arc (a colour per source; the focused one on top), from
// the knob to knob + depth in travel (bipolar: both sides). The panel knobs draw them (circuit faces, opened panels, the
// Device view: panel/elements.cpp), dragging one sets its depth, Alt+click toggles its polarity; the cable menus add
// the depth items below. All of it UI-thread code.
//
// MD.2: ONE drawer and ONE gesture for every modulatable control (DepthTrack, paintDepthArcs, depthArcAt,
// DepthArcDrag): a rotary control (a panel knob, the VCA's dial, the Phase Accumulator's arcs, a native face's knob)
// says where its arcs go round it, a linear one (a slider, an XY pad's axes, an envelope's breakpoint, a face's
// slider) the line its value travels along — its arcs are then highlighted BANDS beside that line. The depth drag
// follows the control's own drag law (its travel on screen, never less than its floor), Shift: fine; Alt+click on an
// arc / band flips its polarity. The gestures reach the document through DepthGestures (a panel's PanelTarget, a
// native face's MetaTarget; both forward to one DepthEditor).
//
// MD.3: the ranges are ALWAYS shown (as Serum / Vital show theirs): every control a Depth cable reaches draws each
// cable's range as a thin ring / band, whatever is selected — brighter (wider, with the depth handle) while that cable
// or its source is in the modulation focus, and all of them while the pointer is over the control or its ring. The ring
// can be dragged at any time (the knob body still turns the base); the focused cable, else the last one touched
// (ViewContext::lastDepthWire), is drawn outermost, on top.

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pq/document/model.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/overlay.h"
#include "pq/ui/theme.h"

namespace pq::views {

class ViewContext;
struct FacePointer;  // pq/views/meta/meta_face.h

struct DepthArc {
  doc::WireId wire;
  float lo = 0.0f, hi = 0.0f;  // the arc's ends: knob positions in [0, 1]
  float end = 0.0f;            // the depth handle: knob + depth (clamped)
  double depth = 0.0;
  bool bipolar = false;
  bool raw = false;      // BR22.C: a Raw cable (no depth yet): its track and a hollow handle at the knob; a drag gives it one
  bool focused = false;  // in the focus: drawn bright, on top (outermost), with its handle
  bool overLo = false, overHi = false;  // MD.5: the range runs past that end of the travel (drawn: a tick across it)
  // BR.X: depth in units (MX.5): the knob travel one unit spans at the knob's value (the mean of both sides); 0: the
  // depth is knob travel. The drag scales by it (the arc's end follows the pointer).
  float unitTravel = 0.0f;
  ui::Rgba colour = 0;
  friend bool operator==(const DepthArc&, const DepthArc&) = default;
};

// MD.4 (perf): the Depth cables of a snapshot's wire list by the device they drive — built lazily the first time a
// snapshot's list is asked about (one sort of the Depth wires, keyed on the list's identity: Project::wires is shared
// between snapshots until a wire changes), so a control's arcs cost a binary search, not a scan of every wire (a panel
// asks for every control at each repaint key, paint, hover and hit). ViewContext::depthWires holds the one the views
// share. UI thread.
class DepthWireIndex {
public:
  struct Entry {
    uint32_t device;  // the driven device's id
    uint32_t wire;    // its index in wiresOf(p)
    uint32_t source;  // MD.5: what its colour is keyed on — its source block, or the module that block is a part of
  };
  // The Depth cables into `device` in snapshot `p` (wire order); empty: none.
  std::span<const Entry> into(const doc::Project& p, doc::DeviceId device);

private:
  std::shared_ptr<const doc::WireList> of_;
  bool built_ = false;
  std::vector<Entry> byDevice_;  // sorted by (device, wire)
};

// BR22.C: a Raw cable into a knob is among them too (DepthArc::raw): every modulation cable has its control.
// The arcs of control (`device`, `param`) whose knob sits at `pos`: every Depth cable into it (MD.3: whether or not
// any is in `focus`, sorted), in wire id order, then `last` (the cable last touched), then the focused ones (outermost).
// Cleared first. MD.4: through `index` (a few compares when the device has no Depth cable).
// MX.5: `curve` (optional) is the control's; on a number curve (doc::depthInUnits) the arcs reach pos ± depth UNITS.
// BR.X: such an arc spans at least kDepthMinUnitArc of the travel (where the curve is coarse — a VCA dial far out on its
// log part — one unit is a sliver: it stays visible and grabbable; its depth is what it is).
inline constexpr double kDepthMinUnitArc = 0.04;
void depthArcs(const doc::Project& p, DepthWireIndex& index, std::span<const doc::WireId> focus, doc::DeviceId device,
               std::string_view param, double pos, std::vector<DepthArc>& out, doc::WireId last = {},
               const dsp::Curve* curve = nullptr);
// What a control's depth gestures go through (PanelTarget and MetaTarget derive from it). A drag on an arc:
// beginDepth, any number of setDepth (the cable's depth in [−1, 1], a param write each), endDepth (one undo step) or
// cancelDepth (nothing changes). togglePolarity: Alt+click on an arc (one step). depthHelp: the arc's hover help
// ("LFO: depth +25 % bipolar"); "" none. Defaults: nothing (a read-only or ghost target).
class DepthGestures {
public:
  virtual ~DepthGestures() = default;
  virtual void beginDepth(doc::WireId /*wire*/) {}
  virtual void setDepth(doc::WireId /*wire*/, double /*depth*/) {}
  virtual void endDepth() {}
  virtual void cancelDepth() {}
  virtual void togglePolarity(doc::WireId /*wire*/) {}
  virtual void resetDepth(doc::WireId /*wire*/) {}  // MD.5: a double-click on an arc: its default depth (one step)
  virtual std::string depthHelp(doc::WireId /*wire*/) const { return {}; }
};

// The document's side of those gestures (one store gesture per drag; the status line names the cable's new depth):
// what the document panel target and the native faces' DocTarget forward to.
class DepthEditor {
public:
  explicit DepthEditor(ViewContext& ctx) : ctx_(ctx) {}
  void begin();
  void set(doc::WireId wire, double depth);
  void end();
  void cancel();
  void togglePolarity(doc::WireId wire);
  void reset(doc::WireId wire);  // MD.5: the default depth (kDefaultWireAmount), one step
  std::string help(doc::WireId wire) const;

private:
  ViewContext& ctx_;
  bool gesture_ = false;
};

// MD.2: where a control's depth arcs go, in the control's own local units.
// MD.4: between stacked arcs (DepthTrack::step at scale 1), and how far the depth handle reaches past its arc.
inline constexpr float kDepthStep = 2.75f, kDepthHandle = 2.5f;

struct DepthTrack {
  enum class Kind : uint8_t { Rotary, Linear };
  Kind kind = Kind::Rotary;
  // Rotary: arc i at radius r0 + step · i round c; position t at angle a0 + sweep · t (radians; sweep may be negative).
  ui::Vec2 c{0.0f, 0.0f};
  float r0 = 0.0f, a0 = 0.0f, sweep = 0.0f;
  // Linear: position t at p0 + (p1 − p0) · t; band i at off0 + step · i along `side` (a unit vector across the line).
  ui::Vec2 p0{0.0f, 0.0f}, p1{0.0f, 0.0f}, side{0.0f, 1.0f};
  float off0 = 0.0f;
  float step = 2.75f;   // between stacked arcs
  float scale = 1.0f;   // stroke widths and hit margins × this (a control drawn scaled: the VCA's dial)
  float shownLo = 0.0f, shownHi = 1.0f;  // linear: the part of the travel drawn (a band kept inside a face's well)
  // BR22.E: the part of the control's travel the track shows (a zoomed arc): knob positions viewLo … viewHi over the whole
  // track; what lies outside sits at its end (an overflow tick across it). The depth drag slows down with it, so the
  // handle keeps following the pointer, and its steps get finer.
  float viewLo = 0.0f, viewHi = 1.0f;
  // The depth drag: the whole travel (depth 1) is max(dragUnits · pxPerUnit, dragPx · uiScale) device px along
  // dragDir (a unit vector in local axes; up for a rotary control) — the control's own drag law.
  ui::Vec2 dragDir{0.0f, -1.0f};
  float dragUnits = 0.0f, dragPx = 0.0f;

  static DepthTrack rotary(ui::Vec2 c, float r0, float a0, float sweep, float dragPx, float scale = 1.0f) noexcept;
  // dragDir along p1 − p0, the whole travel its length on screen (never less than dragPx · uiScale).
  static DepthTrack linear(ui::Vec2 p0, ui::Vec2 p1, ui::Vec2 side, float off0, float dragPx = 0.0f, float scale = 1.0f) noexcept;
  // Linear: shows only the part of the travel inside `r` (axis-aligned lines).
  DepthTrack& clipTo(const ui::Rect& r) noexcept;
  ui::Vec2 at(float t, size_t i) const noexcept;  // linear: position t on band i
  // MD.4: moved by `d` (element-local → panel-local); pushed `by` units outward (the next control sharing its place).
  DepthTrack& translate(ui::Vec2 d) noexcept;
  DepthTrack& outward(float by) noexcept;
  // MD.4: what `count` arcs drawn on it cover (their strokes and handles; what a repaint of them damages).
  ui::Rect bounds(size_t count) const noexcept;
};

// MD.4: the GENERIC place of a control's ranges, from the control's rect alone — what a group panel draws for a control
// whose element does not draw its own (Element::depthTrackFor's default): a ring round a squarish control (sides within
// 1.6 : 1: a toggle's switch, a handle, a glyph; a knob's 270° sweep and its 200 px drag), a band under a wide one (a
// number box, a menu, tabs, a ruler) and right of a tall one (bottom → top), its length the whole travel (never less than
// 150 px of drag).
DepthTrack genericDepthTrack(const ui::Rect& r) noexcept;
// MD.4: a STEPPED control's arcs (steps ≥ 2 discrete positions: a menu, tabs, a toggle, a stepped number): their ends
// and handles moved onto the steps the modulation can reach (the range it actually switches over).
void snapDepthArcs(std::span<DepthArc> arcs, int32_t steps) noexcept;

// Paints `arcs` (depthArcs' order: the focused ones last, outermost) on `t`: each its travel faint, its range from
// lo to hi — thin and quiet, the focused ones bright with a handle at knob + depth (ringed in `body`). `hot` (MD.3: the
// pointer over the control or its rings, or a depth drag on it): every arc bright, the outermost with its handle.
// MD.5: an idle arc is thinner and dimmer than a lit one and still has a SMALL handle at knob + depth (what a press
// grabs); a range that runs past an end of the travel has a tick across that end (the depth keeps changing there while
// the arc cannot grow); `live` — what the modulation swept since the last poll, where the control's host measures it
// (the Device view: ui::ModulationRing liveLo … liveHi) — is a brighter segment on the outermost arc.
struct DepthLive {
  float lo = 0.0f, hi = -1.0f;  // knob positions; hi < lo: none
};
void paintDepthArcs(ui::FacePainter& p, const DepthTrack& t, std::span<const DepthArc> arcs, ui::Rgba body, bool hot = false,
                    DepthLive live = {});
// The arc of `count` drawn on `t` under local point `l` (the nearest across the track; the focused, outermost one
// unless another is clearly nearer); nullopt: none. MD.4: the band reaches 2 units (× scale) inside the first arc and
// past the outermost one — never a whole empty ring slot further (it took presses meant for a label or a neighbour) —
// and outward at least kDepthGrabPx device px when `pxPerUnit` (device px per local unit) is given (a small zoom).
inline constexpr float kDepthGrabPx = 4.0f;
std::optional<size_t> depthArcAt(const DepthTrack& t, ui::Vec2 l, size_t count, float pxPerUnit = 0.0f) noexcept;
// "Modulation: LFO: depth +25 % bipolar; …. Drag the ring to set the depth (Shift: fine), Alt+click it: unipolar /
// bipolar; the knob sets the base. " — the hover help a control with arcs puts before its own (the focused one first).
std::string depthArcsHelp(std::span<const DepthArc> arcs, const DepthGestures& g);

// The gestures on an arc, the same on every control:
//   drag           sets its depth along the control's own drag law; Shift: fine (a tenth). BR.X: depth in units — the
//                  law × the travel one unit spans there (DepthArc::unitTravel, at least kDepthMinUnitTravel), so the arc
//                  follows the pointer (the depth stays within ±1 unit: MX.5, the document's clamp). MD.5: pressing or releasing
//                  Shift mid-drag carries on from where the depth is (it jumped: the whole delta was rescaled). A press
//                  released where it began, or a drag back to the depth it started at, leaves no undo step.
//   double-click   MD.5: its default depth (DepthGestures::resetDepth, one step)
//   Alt+click      flips its polarity — MD.5: on the RELEASE, and only when the pointer has not moved (kDepthClickPx): an
//                  Alt+drag that begins on an arc flips nothing (Alt+drag pans a canvas; on an arc it does nothing).
inline constexpr float kDepthClickPx = 3.0f;  // device px × the UI scale
inline constexpr float kDepthMinUnitTravel = 0.25f;  // BR.X: a depth-in-units drag's slowest (±1 unit over a quarter)
// MD.5: the pointer over an arc (a hand: grab it) — not the control's own drag cursor.
inline constexpr ui::Cursor kDepthCursor = ui::Cursor::Pointer;
class DepthArcDrag {
public:
  bool active() const noexcept { return wire_.valid(); }  // a depth drag, or an Alt+press waiting for its release
  doc::WireId wire() const noexcept { return wire_; }
  // A Down on arc `a` of track `t` (above). Always taken.
  void press(const FacePointer& e, const DepthTrack& t, const DepthArc& a, DepthGestures& g);
  // A Move / Up of the running gesture (true: taken; false: none runs).
  bool pointer(const FacePointer& e, DepthGestures& g);
  void cancel(DepthGestures& g);

private:
  doc::WireId wire_;
  bool flip_ = false, moved_ = false, fine_ = false;
  double origin_ = 0.0, start_ = 0.0, last_ = 0.0;  // the depth at the press, at the drag's anchor, as last set
  ui::Vec2 startDev_{0.0f, 0.0f}, pressDev_{0.0f, 0.0f}, dir_{0.0f, -1.0f};
  float px_ = 200.0f, slop_ = 3.0f;
  double steps_ = 1000.0;  // the depth's steps per 1 (finer on a zoomed track)
};

// One arc's ends for a knob at `pos` (unipolar: pos … pos + depth; bipolar: pos ± |depth|; clamped to [0, 1]).
void depthArcSpan(double pos, double depth, bool bipolar, float& lo, float& hi, float& end) noexcept;
// MD.5: the same into `a` (lo, hi, end from its depth and polarity), with overLo / overHi: whether the unclamped range
// passes that end.
void depthArcSpan(double pos, DepthArc& a) noexcept;
// The arc palette (no amber: the knobs' own value arcs are amber). A source's colour is palette[key % size], key its
// source (DepthWireIndex::Entry::source: a block inside a module is keyed by the module, so a module's cables share a
// colour whichever of its blocks they leave from); MD.5: depthArcs moves an arc to the next free colour when another
// source on the same control already has that one (no two sources on one control alike while the palette lasts).
inline constexpr size_t kDepthColours = 6;
ui::Rgba depthPaletteColour(size_t index) noexcept;
// The modulation focus a selection gives: the Depth cables among `wires`, and every Depth cable leaving one of
// `devices` or a block inside it (a group's: an LFO's cable leaves from the block that feeds its Out).
std::vector<doc::WireId> modulationFocusOf(const doc::Project& p, std::span<const doc::WireId> wires,
                                           std::span<const doc::DeviceId> devices);
// The cable menu's depth items for cable `id` (a separator first): Unipolar, Bipolar, Raw (checked as they are),
// Invert, Reset Depth — each one undo step through `ctx`'s store. None for a cable that cannot be a Depth cable
// (doc::knobTarget false: into an input, a main port, a mixer).
void appendDepthItems(std::vector<ui::MenuItem>& items, ViewContext& ctx, doc::WireId id, bool separator = true);
// MD.5: the same items for every Depth cable into control (`device`, `param`), a submenu per cable ("Modulation: LFO"),
// then a separator — what a control's own right-click menu starts with (the patch view's node menu over a control or
// its ring, the Device view's control menu): the ring had no menu of its own. Nothing when no Depth cable drives it.
void appendControlDepthItems(std::vector<ui::MenuItem>& items, ViewContext& ctx, doc::DeviceId device, std::string_view param);
// "LFO → Cutoff: depth +25 % bipolar" (the hover help and the status line; MD.5: the control it drives is named, and a
// depth below 10 % has one decimal — a Shift-fine step shows). BR.AL: then what the cable spans in the control's own
// units, where the document knows its curve (a meta module's param, a value block): "(120 ms … 2.10 s)" — the value at
// the source's two ends (a pitch source: "over C−2 … C8", ±5 octaves around middle C).
std::string depthText(const doc::Project& p, const doc::Wire& w);
// A value in a curve's units as text ("250 ms", "1.20 kHz", "−6.0 dB", "35 %"; a plain number without a unit).
std::string formatCurveUnits(const dsp::Curve& c, double v);
// The other way: typed text in the curve's units. A bare number has the unit the control shows at its value `now` (ms or s,
// Hz or kHz), unless that is outside the curve's range and the other one is inside ("440" on "5.00 kHz": Hz); else a unit
// that fits the curve ("1.5k", "20 ms", "50 %") or the control's own `unit`.
// nullopt: no number, or something else behind it.
std::optional<double> parseCurveUnits(const dsp::Curve& c, std::string_view text, double now, std::string_view unit = {});
// The name of the control a cable drives: a value block's name, else "<device> <param>".
std::string depthTargetName(const doc::Project& p, const doc::Wire& w);
// The name of a cable's source as the arcs' help names it (a block inside a group: the group's name).
std::string depthSourceName(const doc::Project& p, const doc::Wire& w);

}  // namespace pq::views
