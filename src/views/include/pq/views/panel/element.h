#pragma once

// GU.3 (docs/plans/GU.md "Panels and the panel window"): the ELEMENTS a group's panel is built from (the document's
// pq/document/panel.h PanelElement) and the ELEMENT REGISTRY. An element is vector code in its own world units (its
// rect's size; pq/ui/face_painter.h), drawn by the panel's face (group_panel_face.h) at every zoom:
//
//   static layers  ≤ 2 value-independent layers in white (the host tints them): a knob's track, a slider's groove,
//                  frames and ticks. They depend only on the kind, the style fields and the size (staticKey), so every
//                  element with the same kind + style + size shares ONE coverage tile per layer and scale (the face's
//                  tile cache: rasterised once per zoom, drawn as one quad).
//   live layer     the value (arc, handle, readout), hover and drag highlights: geometry every frame.
//   interaction    pointer events in element-local world units (FacePointer: drags measured in device px, so a control
//                  travels the same per pointer pixel at every zoom; Shift: fine; double-click: reset), keys and text
//                  while it holds the face's key focus (a number being typed into), its cursor and info text.
//   ghost          (bug-mod-ghost) while live modulation moves a value the element shows, the face paints a translucent
//                  GHOST of the element at the modulated value over it (Element::paintGhost below): no code in an
//                  element — its value is what it reads from the target, and the ghost pass's target reads the
//                  modulated values; a response it evaluates through the target is the modulated response.
//   binding        through a PanelTarget (below): what the bound control / setting is (label, curve, choices) and where it
//                  is (its knob position), and the edits — a control dragged in one store gesture (one undo step, param
//                  writes, no compile), a setting committed once at the end of its gesture (one recompile), a curve
//                  edited inside a gesture (SetParamCurve: no compile within its class).
//
// Registry: registerElement(kind, factory, schema) — the generic kinds register themselves (elements.cpp); GU.7's rich
// elements add one factory each. The schema lists a kind's style fields (name, type, default, choices) for GU.5's
// inspector and GU.8's style schemas; an element reads its fields from the document element with those defaults.
//
// UI thread only.

#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pq/document/edit_core.h"
#include "pq/document/panel.h"
#include "pq/dsp/curve.h"
#include "pq/ui/controls.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/input.h"
#include "pq/ui/theme.h"
#include "pq/views/depth_arcs.h"
#include "pq/views/meta/meta_face.h"

namespace pq {
struct NoteStageStatus;  // pq/core/note_stage_status.h (AP.6)
namespace dsp {
struct ConvIrSummary;  // pq/dsp/conv_irs.h (CV.2)
}
}

namespace pq::views {
class GroupResponses;  // pq/views/panel/group_responses.h (EQ.4)
struct TextDraft;      // pq/views/view_context.h (BR22.L)
}

namespace pq::views::panel {

// What a binding is, resolved against the document (and the device library) by the target.
struct BoundInfo {
  bool valid = false;     // resolves now (the block exists, the param / setting is the patch's)
  bool setting = false;   // a structural value: committed once per gesture
  bool editable = true;
  std::string label;      // the param's @label / the setting's label
  dsp::Curve curve;       // knob position → value (a setting: linear over its range with its step)
  std::vector<std::string> choices;  // a choice (value = index); empty: none
  // VP.13a (review L10): per choice, why it cannot be picked ("" or missing: it can); a menu shows it disabled with it.
  std::vector<std::string> unavailable;
  bool isSwitch = false;  // a bool param / a 0 … 1 step-1 setting
  int32_t steps = 0;      // discrete positions (≥ 2), 0: continuous
  bool curveSwitched = false;  // GU.13: a control switched off its declared curve (Knob Curve): the knob shows its glyph
  // SW.U2: what the control does, in a line (doc::controlHelp of its module and name; static text), for the info view;
  // "": none known (the element's own "help" style field may still give one).
  std::string_view help;
  // Changes whenever the target resolved the binding again (its block changed): what an element caches from it (its
  // label, a readout's text) is keyed on it.
  uint64_t generation = 0;
};

// What elements read and edit. A gesture is begin, any number of setPosition / setCurve, then end (one undo step) or
// cancel (nothing changes). A setting's positions inside a gesture are a preview (position() returns it); end() commits
// it as one command.
class PanelTarget : public DepthGestures {
public:
  virtual ~PanelTarget() = default;
  // (The reference stays valid for the target's life; its content follows the document.)
  virtual const BoundInfo& info(const doc::Binding& b) const = 0;
  // The knob position in [0, 1] now (a setting: its value's share of its range; a preview while its gesture runs).
  virtual double position(const doc::Binding& b) const = 0;
  // The value at `position` in the binding's units as text ("1.00 kHz", "Quietest", "On").
  virtual std::string format(const doc::Binding& b, double position) const = 0;
  // MX.21: a VALUE as the DSP has it (after the curve's output conversion; not clamped to the knob's range: a cable's
  // live value) as the binding's text would show it. Default: two decimals.
  virtual std::string formatValue(const doc::Binding& b, double value) const;
  // Typed text → a knob position (nearest the current one on a curve that turns back); nullopt: not a value.
  virtual std::optional<double> parse(const doc::Binding& b, std::string_view text) const = 0;
  virtual void begin(const doc::Binding& b, const char* label) = 0;
  virtual void setPosition(const doc::Binding& b, double position) = 0;
  virtual void setCurve(const doc::Binding& b, const dsp::Curve& c) = 0;
  virtual void end() = 0;
  virtual void cancel() = 0;
  // One step of its own: a click on a toggle / menu / tab, a typed value.
  virtual void setOnce(const doc::Binding& b, double position, const char* label) = 0;
  virtual void reset(const doc::Binding& b) = 0;  // back to the default (one step)
  // Changes whenever anything a binding resolves to may have (a new document): cached resolutions are redone.
  virtual uint64_t revision() const = 0;
  virtual void notice(std::string_view /*message*/) {}
  // BR22.L: the text typed for `device` that does not parse yet (ViewContext::textDraft), kept while the focus is away.
  virtual const TextDraft* textDraft(doc::DeviceId /*device*/) const { return nullptr; }
  virtual void setTextDraft(doc::DeviceId /*device*/, TextDraft /*draft*/);
  // The elements were rebuilt (their bindings are new objects): what a target caches per binding goes.
  virtual void bindingsChanged() {}
  // The host widget (menus open from it) — null: no menus (tests without a tree).
  virtual ui::Widget* menuHost() const noexcept { return nullptr; }
  // GU.5: whether a wire drives the bound control (a modulation cable reaches it): the element shows a MODULATION RING.
  // Cheap per call (the target indexes the project's wires once per wire list).
  virtual bool driven(const doc::Binding& /*b*/) const { return false; }
  // MX.5: whether the bound control is a jack's NORMAL that a cable replaces (a value block whose output goes only to
  // normals, every one of them overridden: doc::normalOverridden) — the Math module's typed A / B while In A / In B is
  // cabled. Its element reads as overridden (dimmed).
  virtual bool replaced(const doc::Binding& /*b*/) const { return false; }
  // GU.5: a mod source dragged onto a control — the real cable from output `from` (a Signal binding) into control `to`
  // (a Control binding): one undo step. False (and a notice saying why) when it cannot be made.
  virtual bool connect(const doc::Binding& /*from*/, const doc::Binding& /*to*/) { return false; }
  // MX.19: the Reset button — the running state of the block a Data binding names (and everything inside it) back to a
  // fresh compile's (TransportPort::resetDeviceState): no document change, no undo step. False: nothing runs it.
  virtual bool resetState(const doc::Binding& /*b*/) { return false; }
  // DR.1: a drum pad clicked — one note of `key` (NoteEvent::key) at `velocity` (1 … 127) on the track of block
  // `device` (TransportPort::auditionKey), released with the press (releaseAuditions) or after durationMs. Fire and
  // forget; false: nothing plays it here.
  virtual bool auditionKey(doc::DeviceId /*device*/, int32_t /*key*/, float /*velocity*/, float /*durationMs*/) { return false; }
  virtual void releaseAuditions() {}
  // GU.5b: the voices of a signal (a Signal binding: what each sounding voice's tap read; the phase orbit's dots), null
  // when nothing taps it (GU.7 makes the lowering tap a placed display's signal; until then only hosts that have a
  // reader, e.g. tests, show voices).
  virtual VoiceTapReader* voices(const doc::Binding& /*b*/) { return nullptr; }
  // GU.6: the panel of the group a Panel binding names (an embedded child panel), null: none (or no document).
  virtual doc::PanelPtr childPanel(const doc::Binding& /*b*/) const { return nullptr; }
  // GU.7: the NATIVE ENGINE FACE a rich element shows a section of (engine_elements.cpp): for a Data binding the face of
  // the engine block it names (its params, settings and data edited through the document, its voices and analysis
  // from the app), for a Signal binding a face of meta type `typeId` (an analyser) reading the lowering's tap of that
  // signal, its display state its own (not saved). Shared by every element of the target bound alike, so a face's state
  // is one (a keyframe selected on the table display is the one the harmonic editor edits). `host` wakes the face's
  // host when an analysis feed gets sound. Null: none (no document, a test target, an unknown block or type).
  virtual std::shared_ptr<MetaFace> engineFace(const doc::Binding& /*b*/, std::string_view /*typeId*/, FaceHost* /*host*/) {
    return nullptr;
  }
  // GU.7: the analysis feed a meter reads: a Signal binding's tap (the lowering's), or a Data binding's analyser
  // engine's own tap. Null: none yet.
  virtual devices::SpectrumFeed* signalFeed(const doc::Binding& /*b*/) { return nullptr; }
  // MX.3: the feed of a TRACE element's one tap (pq/document/panel.h "Trace taps": a scope bound to several signals,
  // requested as doc::traceTapPath(e) under slot 0's device; channels beat, s0, s1, s2). Null: none yet / not one.
  virtual devices::SpectrumFeed* traceFeed(const doc::PanelElement& /*e*/) { return nullptr; }
  // ---- GU.13: what a host shows on the controls (the Device view: pq/views/device_chain/device_chain.h) ----
  // The LIVE MODULATION RING of a control (the range its wires sweep, what they swept since the last poll, where the
  // modulation puts it), drawn by a knob instead of the static driven() ring; null: none set. setModulation returns
  // whether it changed (the host repaints).
  virtual const ui::ModulationRing* modulation(const doc::Binding& /*b*/) const { return nullptr; }
  virtual bool setModulation(const doc::Binding& /*b*/, const ui::ModulationRing& /*ring*/) { return false; }
  // A position SHOWN instead of the stored one (an automated control follows its envelope at the playhead while the
  // transport plays); nullopt: the stored one again. Returns whether it changed.
  virtual bool showPosition(const doc::Binding& /*b*/, std::optional<double> /*position*/) { return false; }
  // ---- bug-mod-ghost: the MODULATION GHOST (pq/views/live_modulation.h) ----
  // Where live modulation has control `b` NOW, as a knob position in [0, 1] (per voice: the newest voice's); nullopt:
  // no ghost (not modulated, idle, at its knob). Default: the host's live ring's `current` (setModulation).
  virtual std::optional<double> ghostPosition(const doc::Binding& b) const;
  // Reads the modulation (shared: at most one read per UI frame for every target) and returns a serial that moves
  // whenever a ghost of this target's controls may have moved (AQ.6: not at another panel's). The host calls it at its
  // frame ticks (GroupPanelFace::pollGhosts).
  virtual uint64_t modulationSerial() { return 0; }
  // Whether ghosts may show or move now (the host keeps ticking while one of its controls is modulated).
  virtual bool modulationLive() const { return false; }
  // CP.13a (Element::tellShown): control `b` is on screen; what note device `device` plays now is.
  virtual void liveControl(const doc::Binding& /*b*/) {}
  virtual void liveStage(doc::DeviceId /*device*/) {}
  // True only for the target a GHOST PASS paints with (ElementEnv::ghost): its position() is each control's ghost
  // position (the stored one where none), it edits nothing, and its responses() evaluates the driven controls at their
  // ghost positions (the silhouette of a response display).
  virtual bool ghostPass() const noexcept { return false; }
  // DT.1: the project's tempo where the playhead is (while playing; else at the start marker), in BPM — what a tempo
  // slider's note markings are placed by. Cheap (one tempo-map lookup). 120 without a document.
  virtual double tempoBpm() const { return 120.0; }
  virtual bool transportPlaying() const { return false; }  // DT.1: whether the transport plays (cheap)
  // DR.4: the song tick the views look at: the playhead while playing, else the start marker (ViewContext::liveClipAt).
  virtual Ticks songTick() const { return 0; }
  // DT.4: the engine's sample rate (a tempo slider shows short times in samples); 48 kHz without one.
  virtual double sampleRate() const { return 48000.0; }
  // BR.AA: the period (cents) of the tuning the panel's track plays in — what Shift+Up / Down steps a pitch control by
  // (an EDO's equave, a MOS's period, a scale's last degree); 1200 without a document.
  virtual double equaveCents() const { return 1200.0; }
  // ---- EQ.3: a STRUCTURAL EDIT an element asks for (the EQ's band ops: doc::ops::addBand, setEqMode …) ----
  // `build` makes it from the document as it is now and the store's id source; the target dispatches it through its
  // host's history (one undo step). False — with a notice saying why — when the builder refuses (its message: "A chain
  // holds at most 128 bands"), the store refuses, or there is no document; an empty edit is true and records nothing.
  using EditBuilder = std::function<doc::ops::EditResult(const doc::Project&, doc::IdSource&)>;
  virtual bool run(const EditBuilder& /*build*/) { return false; }
  // ---- DY.2: what an element reads of the whole project (the `cablesource` element: the tracks, the wires) ----
  // The document now (null: none; valid until the next edit — read it, don't keep it) and the device library that
  // resolves its blocks' ports (null: none).
  virtual const doc::Project* project() const { return nullptr; }
  virtual const doc::DeviceLibrary* deviceLibrary() const { return nullptr; }
  // ---- EQ.4: the response displays (response_elements.cpp) ----
  // Groups' analytic responses (prepared once per structural revision, their controls re-read per change), null: none
  // (no document: the displays draw their grid and "no curve").
  virtual GroupResponses* responses() { return nullptr; }
  // The SELECTED GROUP of the panel (a band picked on a response display: its strip column lights up, Delete removes
  // it) and the displays' VIEW STATE (zoom, toggles) by element id and key: kept by the target, so they survive the
  // panel's rebuilds (a band added rebuilds the elements); not saved, not undoable.
  doc::DeviceId selectedGroup() const noexcept { return selected_; }
  void selectGroup(doc::DeviceId g) noexcept { selected_ = g; }
  double viewValue(uint32_t element, std::string_view key, double def) const;
  void setViewValue(uint32_t element, std::string_view key, double v);
  // ---- SM.9: fold sections (pq/document/panel.h foldLayout) ----
  // Whether fold element `id` is open as the user left it (nullopt: never toggled: its default), and the toggle. VIEW
  // state: the document's target keeps it in the store's ViewState (saved, not undoable; every host of the group's
  // panel shows the same); this default keeps it in the target (a fixed panel, an embedded child's, tests).
  virtual std::optional<bool> foldOpen(uint32_t id) const;
  virtual void setFoldOpen(uint32_t id, bool open);
  // ---- AP.6: what a note device's stage plays now (the arpeggiator's step lanes and pattern view) ----
  // The status the stage of note device `device` writes (pq/core/note_stage_status.h); null: none (no engine, the
  // device in no published chain yet). The document's target asks the ViewContext's source.
  virtual std::shared_ptr<const NoteStageStatus> noteStatus(doc::DeviceId /*device*/) const { return nullptr; }
  // ---- CV.2: the Convolution Reverb's IR (the `convir` display, the `convirmenu` menu) ----
  // What the link made of Convolver engine `engine`'s IR (ViewContext::convolverIr: the source's envelope, the prepared
  // IR's RT60); null: none (no source, or not prepared yet). convolverIrSource: a source exists (an IR not prepared yet
  // will arrive: the display polls for it).
  virtual std::shared_ptr<const dsp::ConvIrSummary> convolverIr(doc::DeviceId /*engine*/) const { return nullptr; }
  virtual bool convolverIrSource() const { return false; }
  // ---- PS.1: the preset of a module (the strip's `presetmenu`) ----
  // What its title shows (views::presetSlotText); "": none here.
  virtual std::string presetText(doc::DeviceId /*device*/) const { return {}; }
  // Opens its preset list at device point `at` of the menu host (views::openPresetMenu). False: no list, or nowhere to open it.
  virtual bool openPresets(doc::DeviceId /*device*/, ui::Vec2 /*at*/) { return false; }
  // SP.1's sample picker beside device point `at` (of the menu host); the chosen sample's file becomes a sample of the
  // project and the edit `build` makes with it is dispatched, one undo step named `label` (views::withSampleFile; no
  // clip placed). False: no host to open it in.
  using SampleEditBuilder = std::function<doc::ops::EditResult(const doc::Project&, doc::SampleId)>;
  virtual bool pickSample(ui::Vec2 /*at*/, std::string /*label*/, SampleEditBuilder /*build*/) { return false; }
  // ---- AP.7: the roll preview switch (ViewContext::notePreview: ONE view setting, also on the roll's clip box) ----
  // nullopt: none here (no context: a fixed panel, tests without one).
  virtual std::optional<bool> notePreview() const { return std::nullopt; }
  virtual void setNotePreview(bool /*on*/) {}
  // ---- FD.10: lane tabs (ViewContext::laneTab; pq/document/lanes.h "Lane tabs") ----
  // The lane this panel's controls show and edit (its group's module, or a module holding it, has that lane's dot
  // selected); nullopt: All (the master page). The document's target reads and edits the lane's position then (its
  // offset from All); the response displays draw that lane's channel.
  virtual std::optional<uint32_t> laneShown() const { return std::nullopt; }
  // SL.2: the CHANNEL of the module's cable that carries the lane shown (its first: a stereo lane's left —
  // doc::LaneShape::of; both channels of a lane play the same control values); nullopt as laneShown. Mono lanes: the
  // lane itself. What a display that draws one channel of the group's response draws on a lane's page.
  virtual std::optional<uint32_t> laneChannelShown() const { return laneShown(); }
  // SL.5: the lane count N of the lane cable block `device`'s module is on (0: none) — what a face that shows a native
  // engine's lane data resolves it over (doc::metaLaneData: a data knob's spread).
  virtual uint32_t laneCount(doc::DeviceId /*device*/) const { return 0; }
  // FD.11 / FD.12: the LANE TICKS a knob draws on its arc — the knob positions of control `b`'s lanes (lanes.h "Lane
  // tabs": clamp01(All + spread + offset)), at most `cap` of them into `out`; their count. With a spread: every lane, on
  // the master page and on a lane page (that lane `shown`); without one: on the master page the lanes whose offset
  // moves them off All, on a lane page none. A lane that is off (the module's lane mask) is `off` (a hollow tick). 0:
  // none (no lanes, a ghost pass).
  struct LaneTick {
    float position = 0.0f;
    bool off = false, shown = false;
  };
  virtual uint32_t laneTicks(const doc::Binding& /*b*/, LaneTick* /*out*/, uint32_t /*cap*/) const { return 0; }
  // FD.12 (ViewContext::laneSpreadTool; docs/plans/FD.md "FD.12"): control `b`'s SPREAD on its face — All's knob
  // position and the range's ends as knob positions (All + lo, All + hi; not clamped; SL.4: lo > hi when reversed) — and whether a lane page shows
  // (the band is faint there); nullopt: none (no spread, no lanes, a ghost pass).
  struct SpreadBand {
    double all = 0.0, lo = 0.0, hi = 0.0;
    bool lanePage = false;
  };
  virtual std::optional<SpreadBand> spreadBand(const doc::Binding& /*b*/) const { return std::nullopt; }
  // Whether the SPREAD TOOL is on for `b`'s module: a drag on the knob sets its range (setSpread) instead of its value.
  virtual bool spreadTool(const doc::Binding& /*b*/) const { return false; }
  // Inside a gesture (begin … end: one undo step): the spread's ends `lo` / `hi` (offsets from All; a new spread gets
  // the tool's shape and seed). Outside one: one step of its own.
  virtual void setSpread(const doc::Binding& /*b*/, double /*lo*/, double /*hi*/) {}
  // ---- MD.1: DEPTH ARCS (pq/views/depth_arcs.h; docs/plans/MD.md) ----
  // The depth arcs control `b` shows now (a cable of the modulation focus reaches it), the focused ones last; empty:
  // none. Valid until the next call. Default: none.
  virtual std::span<const DepthArc> depthArcs(const doc::Binding& /*b*/) const { return {}; }
  // ---- VS.11: an EQ's own display opens the Visualizer on it (pq/views/visualizer.h openVisualizer) ----
  // Whether there is a Visualizer to open (else the button is not offered), and opening it with EQ `eq` in hand.
  virtual bool hasVisualizer() const { return false; }
  virtual void openVisualizer(doc::DeviceId /*eq*/) {}
  // The position `b` was given by showPosition; nullopt: it has its own.
  virtual std::optional<double> shownPosition(const doc::Binding& /*b*/) const { return std::nullopt; }
  // The gestures on an arc: DepthGestures (beginDepth … endDepth, togglePolarity, depthHelp).

private:
  doc::DeviceId selected_;
  std::vector<std::pair<std::string, double>> view_;
  std::vector<std::pair<uint32_t, bool>> folds_;  // SM.9: the default's
};

// What an element paints with.
struct ElementEnv {
  const ui::Theme* theme = nullptr;
  PanelTarget* target = nullptr;
  bool hovered = false;
  bool focused = false;  // holds the face's key focus
  float uiScale = 1.0f;  // DT.3: device px per logical px (the painter's scale / uiScale: logical px per panel unit)
  // bug-mod-ghost: this is the element's ghost pass (target->ghostPass(); the painter is translucent and draws no text,
  // hovered / focused are false). An element may leave out what is not its value (a knob's body, a display's grid).
  bool ghost = false;
};

// One style field of a kind (registry schema).
struct StyleSpec {
  enum class Type : uint8_t { Number, Choice, Token, Text };
  std::string_view name;
  Type type = Type::Number;
  double number = 0.0;          // Number default
  std::string_view text;        // Choice / Token / Text default
  std::span<const std::string_view> choices;  // Choice
  double min = 0.0, max = 0.0;  // Number (min == max: unbounded)
};
struct ElementSchema {
  std::string_view kind, label;
  std::span<const StyleSpec> style;
  std::span<const std::string_view> slots;  // binding slots ("value"; an XY pad: "x", "y")
  float defaultW = 48.0f, defaultH = 48.0f;
};

// The theme colour a token names ("value", "signal", "track", "handle", "ink", "frame", "tick", "hover", "glow",
// "body", "accent" = value; MB.2: "band1" … "band5", the Multiband Split's band colours Low … High); unknown: `fallback`.
ui::Rgba themeToken(const ui::Theme& th, std::string_view token, ui::Rgba fallback) noexcept;

class Element {
public:
  explicit Element(doc::PanelElement desc);
  virtual ~Element() = default;
  Element(const Element&) = delete;
  Element& operator=(const Element&) = delete;

  const doc::PanelElement& desc() const noexcept { return desc_; }
  uint32_t id() const noexcept { return desc_.id; }
  ui::Rect rect() const noexcept { return {desc_.x, desc_.y, desc_.x + desc_.w, desc_.y + desc_.h}; }
  // SM.9: where the panel's fold layout shows it (its top and height; the document's element keeps its own). DS.1:
  // `w` ≥ 0: its shown width too (a growing embed).
  void setPlacement(float y, float h, float w = -1.0f) noexcept;
  ui::Vec2 size() const noexcept { return {desc_.w, desc_.h}; }
  const doc::Binding* binding(size_t slot = 0) const noexcept { return desc_.binding(slot); }

  // ---- painting (element-local world units: (0, 0) … size()) ----
  virtual uint32_t staticLayerCount() const noexcept { return 0; }
  virtual ui::Rgba staticLayerColour(const ui::Theme& /*th*/, uint32_t /*layer*/) const noexcept { return 0; }
  virtual void paintStatic(ui::FacePainter& /*p*/, uint32_t /*layer*/) const {}
  // Kind + style + size: the static layers' shared tile key (computed once).
  uint64_t staticKey() const noexcept { return staticKey_; }
  // CP.1: the tile key of static layer `layer`: staticKey() unless the layer shows instance data (an engine's face:
  // its type and its own per-layer key mixed in). A volatile layer (that face mid-drag, re-baking every step) is drawn
  // directly, no tile built per step.
  virtual uint64_t staticLayerKey(uint32_t /*layer*/) const { return staticKey_; }
  virtual bool staticLayerVolatile(uint32_t /*layer*/) const noexcept { return false; }
  virtual void paintLive(ui::FacePainter& p, const ElementEnv& env) = 0;
  // ---- bug-mod-ghost: the MODULATION GHOST ----
  // Whether the element has a ghost now: a control it shows (visitControls) has a ghost position, or (the face checks
  // it too) a response it drew read a modulated driven control (GroupResponses::sawGhost). The face then paints
  // paintGhost over the element's live layer with a ghost target (PanelTarget::ghostPass) and a ghost painter
  // (FacePainter::setGhost: kGhostOpacity, no text). Default paintGhost: paintLive — a new element kind gets its ghost
  // with no code. One whose live layer draws more than its value (a display's plate, grid and labels; an embedded
  // panel or an engine face, which ghost their own controls) overrides it to draw only what shows the value.
  virtual bool ghosted(const PanelTarget& t) const;
  virtual void paintGhost(ui::FacePainter& p, const ElementEnv& env) { paintLive(p, env); }
  static constexpr float kGhostOpacity = 0.42f;
  // GU.13: a key of what the live layer shows from the target (its bindings' positions, resolutions, rings): a document
  // change repaints only the elements whose key changed (the old device panel's rule: a value change damages only its
  // control). kAnyChange: it cannot tell (an engine's face, an embedded panel, a display): repainted on every change.
  static constexpr uint64_t kAnyChange = ~0ull;
  virtual uint64_t liveKey(const PanelTarget& t) const;
  // AQ.6: asked of an element whose key is kAnyChange when only LIVE MODULATION moved something (a ghost, a live range: up
  // to 60 times a second while a modulated panel sounds): the rects (element-local) of its live layer that show it now,
  // or did when they were last painted (a ghost that went), appended. False (default): not known, the whole element (a
  // display whose response may follow a modulated control). What an element draws from its own signals or voices it
  // reports itself (pollVoices, update), never here.
  virtual bool modulatedRects(std::vector<ui::Rect>& /*out*/) { return false; }

  // ---- interaction ----
  // Where a press is the element's (default: its whole rect). DT.3: an element whose rect holds more than its control
  // (labels, readouts, markings) hits only the control, so a press on the rest moves the block (GroupPanelFace kFrame).
  virtual bool hit(ui::Vec2 local) const noexcept;
  // DT.3: > 0: the element WIDENS with its panel (GroupPanelFace::stretchX / stretchTo: a drag of the block's edge), at
  // least this wide; 0 (default): its width is fixed.
  virtual float stretchMinWidth() const noexcept { return 0.0f; }
  virtual bool interactive() const noexcept { return false; }
  virtual bool onPointer(const FacePointer& /*e*/, PanelTarget& /*t*/) { return false; }
  // MD.1: whether an Alt+press at `local` is this element's (a knob's depth arc: Alt+click toggles the polarity) — a
  // host that pans on Alt+drag (the circuit) passes such a press on instead.
  virtual bool altPress(ui::Vec2 /*local*/, const PanelTarget& /*t*/, float /*pxPerUnit*/ = 0.0f) const { return false; }
  virtual bool dragging() const noexcept { return false; }
  virtual bool holdsMoves() const noexcept { return false; }  // Face::holdsMoves
  virtual void cancelDrag(PanelTarget& /*t*/) {}
  virtual bool onKey(const ui::KeyEvent& /*e*/, PanelTarget& /*t*/) { return false; }
  virtual bool onText(const ui::TextEvent& /*e*/, PanelTarget& /*t*/) { return false; }
  virtual bool wantsText() const noexcept { return false; }
  virtual void focusLost(PanelTarget& /*t*/) {}
  // MX.24: take the keys with its text selected, as a press that opens it for typing would (a new module's first field:
  // typing replaces it). False: it has no text to type.
  virtual bool focusText(PanelTarget& /*t*/) { return false; }
  // SW.U4: KEYBOARD FOCUS (GroupPanelFace::focusControl: Tab / Shift+Tab). enterFocus: Tab reached it (`backwards`: from
  // after it); true: it takes the focus (an embedded panel: its first / last control does; false when it has none).
  // keyFocus: it holds the keyboard focus now (a value control then takes every device-panel key: Enter or a digit
  // types a value, Delete resets). drawsOwnFocus: the ring is drawn inside it (an embedded panel's control), not round it.
  virtual bool enterFocus(bool /*backwards*/, PanelTarget& /*t*/) { return true; }
  virtual void keyFocus(PanelTarget& /*t*/) {}
  virtual bool drawsOwnFocus() const noexcept { return false; }
  // MX.24: its hit area reaches past a round panel's plate (the round Math face's equation label over the circle): a
  // pointer there is still its own.
  virtual bool pastPlate() const noexcept { return false; }
  virtual ui::Cursor cursor() const noexcept { return interactive() ? ui::Cursor::Pointer : ui::Cursor::Inherit; }
  virtual void describe(const PanelTarget& t, std::string& title, std::string& body) const;
  // Its value as a visibility source (a tabs / menu element: the index; a toggle: 0 / 1; AP.8b: a number: its value in
  // its units); nullopt: it is none.
  virtual std::optional<double> selection(const PanelTarget& /*t*/) const { return std::nullopt; }
  // An unbound selection's own state (tabs: kept by the face across rebuilds of the panel).
  virtual void setLocalSelection(double /*v*/) {}
  // Where a wire into the bound param ends (element-local), nullopt: nowhere particular.
  virtual std::optional<ControlAnchor> anchor() const { return std::nullopt; }
  // GU.5: a mod source's handle (element-local) while it is bound to an output: a drag from it onto a control of the
  // panel makes the cable (GroupPanelFace draws the cable on the pointer meanwhile). nullopt: not a cable source.
  virtual std::optional<ui::Vec2> cableHandle() const { return std::nullopt; }
  // GU.5b: the element's own outline (element-local) when it can be a panel's plate: the BOTTOM element of a panel
  // that has one (a circle shape, the dial) makes the panel that shape — no rectangular plate, the block's orbiting
  // ports go round it (GroupPanelFace::shape). nullopt: none.
  virtual std::optional<FaceShape> outline() const noexcept { return std::nullopt; }
  // GU.5b: a FLOATING POPUP the element has open (element-local; it may reach outside the panel: Face::popupRect),
  // drawn over everything by the host and hit-tested as part of the element (its onPointer gets those points too).
  // The element closes it itself (its own control, Esc, focusLost).
  virtual std::optional<ui::Rect> popupRect() const noexcept { return std::nullopt; }
  virtual void paintPopup(ui::FacePainter& /*p*/, const ElementEnv& /*env*/) {}
  virtual void setPopupOverFace(bool /*on*/) {}  // the host has no room around the panel (Face::setPopupOverFace)
  // GU.5b: voices (Face::pollVoices / animating): read the bound signal's reader once per displayed frame (true: what
  // the element shows changed); whether the element still moves.
  virtual bool pollVoices(PanelTarget& /*t*/) { return false; }
  virtual bool animating() const noexcept { return false; }
  // DT.1: Face::frameTick / ticking for one element (a tempo slider: the playhead's tempo compared; ticking while the
  // transport plays).
  virtual bool frameTick(PanelTarget& /*t*/) { return false; }
  virtual bool ticking() const noexcept { return false; }
  // BR.U: Face::update / nextWake for one element (an engine section passes its face's on: a Spectrum easing or a
  // Spectrogram scrolling at the display's rate).
  virtual bool update(double /*now*/) { return false; }
  virtual double nextWake() const noexcept { return std::numeric_limits<double>::infinity(); }
  virtual VoiceTapReader* voiceReader(PanelTarget& /*t*/) const { return nullptr; }
  // SM.10: the panel is on screen or not (Face::setShown, passed on): an element showing an engine face passes it on.
  virtual void setShown(bool /*shown*/) {}
  // AQ.9: the element is on screen, said before a poll (Face::setShownPart: the panel knows its folds and conditions). One
  // that reads a feed passes it to its PaintProbe.
  virtual void stillShown() {}
  // CP.13a (Face::tellShown): `part` of the element (element-local) is on screen: it tells the target what of the playback it
  // shows there beyond its taps. Default: the controls it shows (visitControls). One that reads a note device's status
  // adds the device (PanelTarget::liveStage).
  virtual void tellShown(PanelTarget& t, const ui::Rect& part) const;
  // GU.5b: the face-local rects (element-local) its live layer changes while voices sound (default: its rect).
  virtual void liveRects(std::vector<ui::Rect>& out) const { out.push_back({0.0f, 0.0f, desc_.w, desc_.h}); }
  // PX.4: what the live layer shows when it is shared with other elements (an engine section: its face, polled by each
  // section but answering true only to the first poll of a frame): the panel damages every element with the same
  // source when one moves. Null: its own.
  virtual const void* liveSource() const noexcept { return nullptr; }
  // GU.6: elements that hold a panel of their own (an embedded child panel, kind doc::kEmbedKind):
  //   bind          called by the face once the element is made (and when the face gets a host): its target (lives as
  //                 long as the face) and host (its tree's tile atlas).
  //   needsPrepare  / prepare: static tiles of what it holds, at the face's scale (the face asks every element).
  //   controlAt     the Control binding under `local` (default: its own binding): a wire dropped there, P.
  //   anchorFor     where control `want` sits in it (element-local; default: its own anchor when it is bound to `want`).
  virtual void bind(PanelTarget& /*t*/, FaceHost* /*host*/) {}
  // PU.1: called by the face once every element of the panel is made (and again after each rebuild): `all` is the
  // panel's elements in paint order, alive until the next call. An element that reads its PEERS keeps what it needs (a
  // fold's "lit" field: the elements whose values light its header).
  virtual void linkPeers(std::span<const std::unique_ptr<Element>> /*all*/) {}
  virtual bool needsPrepare(float /*pxPerUnit*/) const noexcept { return false; }
  virtual bool prepare(float /*pxPerUnit*/) { return false; }
  virtual const doc::Binding* controlAt(ui::Vec2 /*local*/) const { return binding(); }
  // DR.1 (Face::sampleTargetAt / setSampleHover): the Sampler group that takes a file dropped at `local` (invalid:
  // none), and the hover of a dragged file (nullopt: gone; true: repaint).
  virtual doc::DeviceId sampleTargetAt(ui::Vec2 /*local*/, const PanelTarget& /*t*/) const { return {}; }
  virtual bool setSampleHover(std::optional<ui::Vec2> /*local*/, const PanelTarget& /*t*/) { return false; }
  virtual std::optional<ControlAnchor> anchorFor(const doc::Binding& want, bool shownOnly) const;
  // GU.13: every CONTROL the element shows (a Control binding) with its rect (element-local): its own binding, an engine
  // section's face controls, an embedded panel's controls (shown ones only). The Device view's drop targets, automation
  // LEDs and modulation rings visit them.
  using ControlVisitor = std::function<void(const doc::Binding& b, const ui::Rect& r)>;
  virtual void visitControls(const ControlVisitor& fn) const;
  // MD.4: the RANGE RINGS of every control (pq/views/depth_arcs.h; docs/plans/MD.md "MD.4"). The group panel draws,
  // hits and drags the Depth cables' ranges of every control visitControls names (GroupPanelFace: one mechanism for
  // every element kind, none of its own code needed) where this says, element-local; nullopt: nowhere — the element
  // draws that control's ranges itself (a knob, a slider, an XY pad, the dial, an arc, an engine face's own controls, an
  // embedded panel's). Default: genericDepthTrack(r) (a ring round a squarish control, a band beside a long one). A kind
  // whose control's travel lies along a line on its face says that line (the tempo slider's groove, an EQ node's
  // frequency axis).
  virtual std::optional<DepthTrack> depthTrackFor(const doc::Binding& /*b*/, const ui::Rect& r) const { return genericDepthTrack(r); }
  // GU.13: the run of wheel notches the element was turned by ended (one undo step).
  virtual void endWheel(PanelTarget& /*t*/) {}

protected:
  // Style fields with the schema's defaults.
  double num(std::string_view name, double def) const noexcept { return desc_.number(name, def); }
  std::string_view txt(std::string_view name, std::string_view def) const noexcept { return desc_.text(name, def); }
  ui::Rgba colour(const ui::Theme& th, std::string_view field, std::string_view def, ui::Rgba fallback) const noexcept {
    return themeToken(th, txt(field, def), fallback);
  }
  // The label shown: the "label" field ("-": none), else the binding's label (cached by the binding's generation).
  const std::string& labelText(const PanelTarget& t, size_t slot = 0) const;
  // The text of the binding's value at `position` (cached by position and generation: a repaint that changes nothing
  // formats nothing).
  const std::string& readoutText(const PanelTarget& t, double position, size_t slot = 0) const;
  // liveKey's hash over the Control / Setting bindings `bs` (kAnyChange at a binding of another kind): an element whose
  // further slots are not values (MX.21: a number's trace-tap signals) keys its value slots with it.
  uint64_t bindingsKey(const PanelTarget& t, std::span<const doc::Binding> bs) const;
  doc::PanelElement desc_;

private:
  void rekey() noexcept;
  uint64_t staticKey_ = 0;
  mutable std::string label_, readout_;
  mutable uint64_t labelGen_ = ~0ull, readoutGen_ = ~0ull;
  mutable double readoutPos_ = -1.0;
};

using ElementFactory = std::unique_ptr<Element> (*)(const doc::PanelElement& desc);
// Registers kind `schema.kind` (false: taken). The generic kinds are registered by registerGenericElements(), which
// makeElement / elementSchema call once.
bool registerElement(const ElementSchema& schema, ElementFactory factory);
// An element of `desc.kind`; an unknown kind becomes a placeholder (a dashed frame with the kind's name), so a panel
// from a newer build still opens.
std::unique_ptr<Element> makeElement(const doc::PanelElement& desc);
const ElementSchema* elementSchema(std::string_view kind);
std::vector<std::string_view> elementKinds();  // registered kinds, registration order

// ---- a small library of drawing helpers shared by elements (element-local units) ----
// A rounded rect's outline (the painter fills rounded rects only).
void outlineRect(ui::FacePainter& p, const ui::Rect& r, float radius, float thickness, ui::Rgba col);
// TH.3: the dark window of an LED readout (Theme::Style::readout Led).
void ledWindow(ui::FacePainter& p, const ui::Theme& th, const ui::Rect& r);
// SM.9: an ellipse of radii rx × ry about c, filled / its outline (kEllipseSegments sides: smooth at any zoom a panel
// is drawn at; the painter has circles only).
inline constexpr uint32_t kEllipseSegments = 96;
void ellipseDisc(ui::FacePainter& p, ui::Vec2 c, float rx, float ry, ui::Rgba col);
void ellipseRing(ui::FacePainter& p, ui::Vec2 c, float rx, float ry, float thickness, ui::Rgba col);

}  // namespace pq::views::panel
