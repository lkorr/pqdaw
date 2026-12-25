#pragma once

// Meta-module faces (TMM.4, docs/plans/MM.md "UI", SPEC §15 2026-11-01 "meta modules"): every meta::Type with a face
// has a MetaFace class here, registered by type id. A face is vector code in its own world units (pq/ui/face_painter.h)
// so it draws — and stays interactive — at every zoom of the circuit canvas; the canvas hosts it on the node of a
// meta call (CircuitScene::faces: the block IS the face) and routes pointer events to it in face-local world units.
//
//   static layers   ≤ 3 value-independent layers, one colour each (body, tracks, frame): rasterised once per zoom
//                   into coverage tiles shared by every face of the type, drawn as one quad each
//   live layer      values, hover, the voice dots: geometry each frame (cheap: a few arcs and sprites)
//   jacks           the host's pins on the face edges, drawn by the face (paintJacks: one look for every face)
//   interaction     hitTest → a control (a part ≥ 0), the frame (kFrame: select / move; the block menu's Open Group
//                   opens the expansion) or nothing; drags are relative and measured in device px with a floor, so a control
//                   travels the same distance per pointer pixel at zoom 0.05 as at 3 (Shift: fine); a double-click on a
//                   control resets it; the wheel goes to a face only where it uses it (phase_acc: never)
//   binding         a MetaTarget (the document, or a read-only default state) and an optional VoiceTapReader
//
// VoiceTapReader is the narrow views-side interface the faces consume (TMM.4 builds against it before TMM.2's
// pq/core/voice_tap.h exists): per voice slot the newest sampled phase plus the block's sampled phases since the last
// read; `live()` says whether anything may still be written (the host polls on the readout grid, OP.2, only while a visible face's
// reader is live: idle costs nothing). TMM.2's reader adapts to it.
//
// UI thread only.

#include <algorithm>
#include <array>
#include <functional>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pq/document/model.h"
#include "pq/meta/type.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/input.h"
#include "pq/ui/theme.h"
#include "pq/ui/widget.h"
#include "pq/views/depth_arcs.h"

namespace pq::views::devices {
class SpectrumFeed;  // pq/views/devices/analysis.h (TX.spectrum)
}

namespace pq::dsp {
class FrameTable;
}

namespace pq::media {
class WaveformOverview;  // pq/media/waveform.h (SM.10)
struct SampleWindow;     // (WF.1)
}

namespace pq::views {

// TX.spectrogram: one pitch of the tuning the instance's track plays in (a scale degree), what an analysis face draws as
// a guide line.
struct PitchGuide {
  float hz = 0.0f;
  int32_t degree = 0;   // 0 … size − 1
  int32_t equave = 0;   // degree 0 of equave 0 is the tuning's reference pitch
};

// What a face reads and edits: one instance's params (in meta::Type::params order).
class TonePort;
class Library;  // pq/views/browser/library.h (WT.7)

class MetaTarget : public DepthGestures {
public:
  virtual ~MetaTarget() = default;
  virtual double value(size_t param) const = 0;
  virtual bool editable() const noexcept { return true; }
  // A drag: begin, any number of set, then end (one undo step) or cancel (nothing changes).
  virtual void begin(const char* label) = 0;
  virtual void set(size_t param, double value) = 0;
  virtual void end() = 0;
  virtual void cancel() = 0;
  // Back to the type's default (one undo step).
  virtual void reset(size_t param) = 0;
  // TMM.7: settings and data. A setting change is one undo step (structural: it may recompile its unit). data() is the
  // instance's state data (never null for a type with data: the type's default otherwise; the same pointer while the
  // data is unchanged, so a face can cache by it); setData inside begin / end joins that gesture (one undo step for a
  // drag), outside one is its own step. Data never recompiles (the document's MetaData class).
  virtual double setting(size_t i) const;
  virtual void setSetting(size_t /*i*/, double /*value*/) {}
  virtual meta::DataPtr data() const;
  virtual void setData(meta::DataPtr /*data*/) {}
  // A message for the status line (a refused gesture says why).
  virtual void notice(std::string_view /*message*/) {}
  // The type this target edits (null: unknown; the defaults above then read nothing).
  virtual const meta::Type* targetType() const noexcept { return nullptr; }
  // TX.spectrogram: the degrees of the tuning the instance's track plays in, between loHz and hiHz, ascending (none:
  // no track known, the default); guidesKey() changes whenever they may have (the face asks again).
  virtual void pitchGuides(float /*loHz*/, float /*hiHz*/, std::vector<PitchGuide>& out) const { out.clear(); }
  virtual uint64_t guidesKey() const { return 0; }
  // SM.11: the name of a guide's degree in that tuning, as the piano roll's keys print it with its equave ("C4" on a
  // 12-compatible octave EDO, "7 3", "4 1" on a MOS / scale); "" when no tuning is known (the default).
  virtual std::string pitchName(const PitchGuide& /*g*/) const { return {}; }
  // SM.12: a Sampler's slicing (doc::ops::sliceSampler: `by` a doc::ops::SliceBy, `amount` its sensitivity 0 … 1, beats
  // or count; Transient reads the sample's analysis) and Slice to Notes (doc::ops::sliceToNotes at the start marker).
  // Inside begin / end they join the gesture (one undo step); false (with a notice): not done. Default: nothing.
  virtual bool sliceSample(int /*by*/, double /*amount*/) { return false; }
  virtual bool sliceToNotes() { return false; }
  // WT.7: the User Library a face saves to and lists from (the Wavetable's selector: Library::userWavetables /
  // saveWavetable; null: none — the selector then lists the factory tables only and Save says why).
  virtual Library* userLibrary() const { return nullptr; }
  // VZ.3: where a display's tone preview plays (null: nowhere — the play surface does nothing; pq/views/tone_port.h).
  virtual TonePort* tonePort() const { return nullptr; }
  // SM.10: the overview of project sample `sample` (a SampleId value) a face draws (pq/views/waveforms.h; null: none,
  // or not built yet: the first ask requests it), and a counter that moves whenever an overview arrived or grew.
  virtual const media::WaveformOverview* sampleOverview(uint32_t /*sample*/) const { return nullptr; }
  virtual uint64_t overviewRevision() const { return 0; }
  // SW.U4: project sample `sample` is set but its file is not found (ViewContext::missingSamples): the face says so.
  virtual bool sampleMissing(uint32_t /*sample*/) const { return false; }
  // WF.1: frames [frame0, frame1) of that sample (clamped to the file) for a waveform drawn below the overview's
  // resolution (ui::waveformLevelFor < 0). Null: none, or not read yet — the ask requests the read and
  // overviewRevision moves when it arrives (the face draws the overview stretched meanwhile).
  virtual const media::SampleWindow* sampleWindow(uint32_t /*sample*/, int64_t /*frame0*/, int64_t /*frame1*/) const { return nullptr; }
  // GU.1: param i's own curve (doc::Device::curves of a chain meta device; null: the declared one, meta::paramCurve).
  // The face's controls travel along it (faceTravelToValue / faceValueToTravel).
  virtual const dsp::Curve* curve(size_t /*param*/) const { return nullptr; }
  // T4.18 / TL.6: a knob POSITION (GU.1: what an automation lane holds) shown instead of the stored one: an automated
  // param follows its envelope at the playhead (pq/views/arrangement/automation_follow.h); value() then reads it
  // through the param's curve. nullopt: the stored one again. Returns whether it changed. Default: not supported.
  virtual bool showPosition(size_t /*param*/, std::optional<double> /*position*/) { return false; }
  // ---- bug-mod-ghost: the MODULATION GHOST (pq/views/live_modulation.h; panel::PanelTarget has the same four) ----
  // Where live modulation has param i NOW, as a knob position in [0, 1] (faceValueToTravel's); nullopt: no ghost.
  virtual std::optional<double> ghostPosition(size_t /*param*/) const { return std::nullopt; }
  // Whether a wire drives param i (a ghost may appear on it).
  virtual bool modulated(size_t /*param*/) const { return false; }
  // Reads the modulation (shared, at most once per UI frame) and returns a serial that moves whenever a ghost may have.
  virtual uint64_t modulationSerial() { return 0; }
  // Whether ghosts may show or move now.
  virtual bool modulationLive() const { return false; }
  // CP.13a: param i's control is on screen (Face::tellShown).
  virtual void liveParam(size_t /*param*/) {}
  // ---- MD.2: DEPTH ARCS (pq/views/depth_arcs.h) on the face's own controls ----
  // The depth arcs param i's control shows now (a cable of the modulation focus reaches it), the focused ones last;
  // valid until the next call. Default: none. Their gestures: DepthGestures.
  virtual std::span<const DepthArc> depthArcs(size_t /*param*/) const { return {}; }
};

// GU.1: a face control's position t in [0, 1] ↔ param i's value on the target's curve (the declared one:
// meta::travelToValue / valueToTravel exactly), and whether the curve is switched off the declared one.
double faceTravelToValue(const MetaTarget& target, const meta::Type& type, size_t param, double t) noexcept;
double faceValueToTravel(const MetaTarget& target, const meta::Type& type, size_t param, double v) noexcept;

// The type's defaults, read-only (a standalone file in the viewer, an instance the host cannot address).
class DefaultTarget final : public MetaTarget {
public:
  explicit DefaultTarget(const meta::Type& t) : type_(&t) {}
  const meta::Type* targetType() const noexcept override { return type_; }
  double value(size_t param) const override { return param < type_->params.size() ? type_->params[param].def : 0.0; }
  bool editable() const noexcept override { return false; }
  void begin(const char*) override {}
  void set(size_t, double) override {}
  void end() override {}
  void cancel() override {}
  void reset(size_t) override {}

private:
  const meta::Type* type_;
};

// One sounding voice as a face shows it.
struct FaceVoice {
  static constexpr uint32_t kMaxSamples = 96;  // ≈ 12 blocks of 8 sampled phases: one displayed frame's reads
  uint32_t slot = 0;     // the voice slot (stable while the voice sounds)
  float phase = 0.0f;    // the newest sampled value (a phase writer stores it in 0..1; voice_tap: the signal as is)
  float position = 0.0f; // TMM.7: the position the writer reported with it (a wavetable's frame position, 0..1)
  float increment = 0.0f; // TMM.16: the read's increment the writer reported (cycles per sample: its mip level)
  // TMM.17: the samples per second the increment is per (the engine rate of the tap; 0: unknown). A phase signal's
  // frequency is then |increment wrapped to ±0.5| · rate (the Phase accumulator's colour and orbit radius).
  float rate = 0.0f;
  uint32_t sampleCount = 0;
  std::array<float, kMaxSamples> samples{};  // the values sampled since the last read, oldest first
};

// TMM.16: the table the audio side plays for an instance that reads one (the Wavetable), so its face draws what is
// heard: the table published to the instance's slot now (null: none known, e.g. no engine), its slot's publish count
// (changes with every table, preview or full) and the params the instance's live path applies on top of it (per
// meta::Type::params, from the last lowering).
struct HeardTable {
  std::shared_ptr<const dsp::FrameTable> table;
  uint64_t generation = 0;
  std::vector<uint8_t> modulated;
};

// SM.13: one live grain of a granulator (pq/core/grain_tap.h GrainTapGrain): where it reads (0 … 1 of the sample), its
// window's amplitude now (0 … 1), its pan (−1 … 1) and its voice group / lane (stable while it sounds).
struct FaceGrain {
  float position = 0.0f;
  float amplitude = 0.0f;
  float pan = 0.0f;
  uint32_t voice = 0;
};

class VoiceTapReader {
public:
  virtual ~VoiceTapReader() = default;
  // SM.13: the instance's live grains as of the last read() (at most out.size()); returns the count. Records of the
  // grain tap count as news like voice records (serial(), live()). None by default.
  virtual uint32_t grains(std::span<FaceGrain> /*out*/) const { return 0; }
  // TMM.16: the instance's published table (see HeardTable); none by default.
  virtual HeardTable heardTable() const { return {}; }
  // The voices sounding now (at most out.size()), newest record per voice slot; returns the count.
  virtual uint32_t read(std::span<FaceVoice> out) = 0;
  // Changes whenever new records arrived.
  virtual uint64_t serial() const noexcept = 0;
  // Whether records may still arrive (a voice sounds, the transport plays): the host keeps polling while true.
  virtual bool live() const noexcept = 0;
  // SM.10 (docs/plans/SM.md "Face", CPU): a face showing this reader says whether it is on screen now (`face`: its
  // identity; a face that never says is not counted). While at least one face said so and every such face is hidden, the
  // reader lets go of its tap (no reader registered there: the audio side costs one relaxed load per block) and reads
  // nothing; shown again, it resolves the tap anew. forget: that face is gone. Default: always reads.
  virtual void shown(const void* /*face*/, bool /*on*/) {}
  virtual void forget(const void* /*face*/) {}
};

// A pin of the host on the face's edge (face-local world units).
struct FaceJack {
  ui::Vec2 at{0.0f, 0.0f};
  bool input = true;
  bool connected = false;
  bool visible = true;
  std::string_view name;  // the port (a connected param pin drives that control: drawn as driven)
};

// What a face paints with.
struct FaceEnv {
  const ui::Theme* theme = nullptr;
  float uiScale = 1.0f;
  bool selected = false;
  bool hovered = false;        // the node is the canvas's hovered item
  std::span<const FaceJack> jacks;
  // bug-mod-ghost: this paint is the face's GHOST pass (Face::paintGhosts: its target reads the modulated values, the
  // painter is translucent and draws no text). A face may leave out what is not a value (its voice dots).
  bool ghost = false;
  // AQ.13: this paint is one section of the face on a panel (EngineSection), clipped to it. A face with parts outside its
  // own world (the Sampler's expanded editor) draws them only then: a host that shows the whole face has other things there.
  bool section = false;
  // SW.P6: the host's paint serial (ui::PaintContext::frame: one value for every damage rect of one frame; 0: unknown).
  uint64_t frame = 0;
  // The host shows very many faces (CircuitCanvas::sparse): one drawn as a tile leaves out what is costly to work out and
  // moves its colour little (a filter's analytic curve: an inference of its whole track).
  bool sparse = false;
};

struct FacePointer {
  enum class Kind : uint8_t { Down, Move, Up, Wheel, Leave } kind = Kind::Move;
  ui::Vec2 local{0.0f, 0.0f};   // face-local world units
  ui::Vec2 device{0.0f, 0.0f};  // device px (drags measure in these)
  float pxPerUnit = 1.0f;       // device px per world unit
  float uiScale = 1.0f;
  ui::Mods mods = ui::mod::kNone;
  uint8_t clicks = 1;
  ui::Vec2 wheel{0.0f, 0.0f};
  // TMM.9: Down / Up: the button (a face gets right presses only where it uses them: onPointer returns false
  // otherwise and the host opens its menu). Move without a drag: the hover (a face may track it; true = repaint).
  ui::PointerButton button = ui::PointerButton::Left;
  // GU.13: the host lets a panel's value controls take the DEVICE-PANEL GESTURES — the wheel turns a knob (a run of notches
  // is one undo step: Face::endWheel), a press gives it the keys (type a value, Delete: default, Up / Down: a step). The
  // Device view's and the panel window's PanelHost set it; the circuit canvas does not (its wheel pans and zooms).
  bool valueGestures = false;
  // BR.ui: the host's visible area (device px) a floating panel (popupRect) may use: a face opens one on the side with
  // room. Unbounded unless the host says (the circuit canvas: its rect; a PanelHost: its rect).
  ui::Rect room{-1e30f, -1e30f, 1e30f, 1e30f};
};

// TX.mod-all: where a modulation wire into a param ends on a face — the control that shows the param (the user: "the
// cables actually touch on / go directly to the location of the knob or slider they are modulating"): `at` is the
// control's centre (a knob's), or a slider's handle where it is now, in face-local world units; `radius` how far
// around it the control's body reaches (a knob's rim: the wire stops there and leaves the knob's value visible; 0: it
// ends on the point).
struct ControlAnchor {
  ui::Vec2 at{0.0f, 0.0f};
  float radius = 0.0f;
  // TMM.13-fix2 (MM review H6): half the width of the control's column with its labels (a panel knob's name above and
  // value below): a wire runs down beside it, this far left of `at` plus a gap, and enters the control from its clear
  // side. 0: the control has no labels (the radius).
  float clear = 0.0f;
};

// TX.panel-faces: what a host canvas sees of anything drawn as a block's face in world units — a meta module's vector
// face (MetaFace below) or a stock device's panel (pq/views/devices/panel_face.h: the Device view's panel, its widgets
// laid out at the canvas's zoom). One hosting path (circuit::CircuitCanvas): culling, static-layer tiles, jacks, the
// live layer, pointer routing in face-local world units, keys and text for the face the last press went to, cursor,
// info text, wire drops onto a control (paramAt) and the face's own clock (update / nextWake).
class Face;

// TX.orbit-ports (pq/views/circuit/orbit.h): a face's outline as it draws it, face-local units — a circle (`round`:
// centre, radius), SM.9 an ellipse (`round` with ry > 0: radii radius × ry), or its whole rect with corners of
// `radius`. The host's orbiting main ports sit just outside it; a round face is pressed only inside it.
struct FaceShape {
  bool round = false;
  ui::Vec2 centre{0.0f, 0.0f};
  float radius = 10.0f;
  float ry = 0.0f;  // SM.9: round: the vertical radius (0: `radius`, a circle)
  float radiusY() const noexcept { return ry > 0.0f ? ry : radius; }
  // A round shape: whether `p` lies inside it, grown by `margin` (face-local units).
  bool contains(ui::Vec2 p, float margin = 0.0f) const noexcept {
    const float a = radius + margin, b = radiusY() + margin;
    if (!(a > 0.0f) || !(b > 0.0f)) return false;
    const float u = (p.x - centre.x) / a, v = (p.y - centre.y) / b;
    return u * u + v * v <= 1.0f;
  }
};

// TX.panel-faces: what a face with its own clock or popups needs from its host (the canvas).
class FaceHost {
public:
  virtual ~FaceHost() = default;
  // The widget the face is drawn in (its tree's overlay layer, clipboard and resources).
  virtual ui::Widget* hostWidget() noexcept = 0;
  // The face changed outside the host's own calls (a value from the document, a timer it set): the host calls
  // update() soon and repaints it. Must not re-enter the face.
  virtual void faceNeedsUpdate(Face& f) noexcept = 0;
  // AQ.9: a display the face shows has something to read again (its analysis heard sound after silence), or wants its
  // clock: the host polls the face's voices from the next readout tick and calls update() at the next frame, and
  // repaints only what they say moved. Off the screen: nothing (the face hears setShown(false)). Must not re-enter it.
  virtual void wakePoll() noexcept {}
};

class Face {
public:
  static constexpr int32_t kNone = -1;   // outside the face
  static constexpr int32_t kFrame = -2;  // the face but no control: the block (select, move)

  Face() = default;
  virtual ~Face() = default;
  Face(const Face&) = delete;
  Face& operator=(const Face&) = delete;

  // The meta type of a meta module's face (null: another kind of face, e.g. a device panel).
  virtual const meta::Type* metaType() const noexcept { return nullptr; }

  // ---- geometry ----
  virtual ui::Vec2 worldSize() const noexcept = 0;
  // TMM.13-fix2 (MM review "UI and aesthetic" 3): where the host's caption (a circuit's binding name, "acc1") sits,
  // face-local, its text left-aligned at x: above the top-left corner by default; a face with an empty corner (the Phase
  // accumulator's circle) puts it there, so the name reads as the face's, not the node's above it.
  virtual ui::Vec2 captionAt() const noexcept { return {2.0f, -6.0f}; }
  // TMM.13-fix2 (MM review "UI and aesthetic" 8): whether the face draws its own body plate over its whole rect. A
  // Device-view panel draws one behind a face that does not (the Phase accumulator's circle), as the others have.
  virtual bool ownsPlate() const noexcept { return true; }
  // TX.orbit-ports: the outline the host's orbiting ports go round (default: the rect, corners of 10).
  virtual FaceShape shape() const noexcept { return {}; }
  // Where input i of n sits on the left edge / output j of n on the right edge (face-local y), when the host lays
  // its pins out by the face (a nested call's symbol). Default: 24 + 16·i.
  virtual float inputY(size_t i, size_t n) const noexcept;
  virtual float outputY(size_t j, size_t n) const noexcept;

  // ---- painting ----
  virtual uint32_t staticLayerCount() const noexcept { return 0; }
  // TX.panel-faces: whether the static layers are drawn at `pxPerUnit` device px per world unit (a device panel draws
  // them only far out, where its layers stand in for its widgets; the live layer then draws the rest). Default: always.
  virtual bool staticAt(float /*pxPerUnit*/) const noexcept { return true; }
  virtual ui::Rgba staticLayerColour(const ui::Theme& /*theme*/, uint32_t /*layer*/) const noexcept { return 0; }
  // In white (the host tints the tile); value-independent.
  virtual void paintStatic(ui::FacePainter& /*p*/, uint32_t /*layer*/) const {}
  // TMM.7: a per-instance key of static layer `layer` (0: value-independent for the whole type, the tile shared by
  // every face of the type). A face whose static content depends on its instance's data (the Wavetable's stacked
  // frames) returns a hash of that content: the host keys the layer's tile by (type, layer, key), and draws the layer
  // directly while the face is dragging (a knob that re-bakes it changes the key every step).
  virtual uint64_t staticKey(uint32_t /*layer*/) const { return 0; }
  virtual void paintLive(ui::FacePainter& p, const FaceEnv& env) = 0;
  // The host's pins, as sockets on the face's edge (every meta face shares the look). The host calls it before
  // paintLive.
  virtual void paintJacks(ui::FacePainter& p, const FaceEnv& env) const;
  // TMM.13-fix2 (MM review L23): how far in from its edge a socket's centre sits (face units; 5 by default, a short lead
  // in); a face whose plot reaches its edges (the analysers) puts its sockets on the edge itself (0), not on the plot.
  virtual float jackInset() const noexcept { return 5.0f; }
  // TX.orbit-ports: a FLOATING PANEL the face has open (the VCA's range and curve): its face-local rect, which may reach
  // outside worldSize (nullopt: none open). The host draws it over everything (after the cables, the lanes, the lifted
  // pass: paintPopup), hit-tests it as part of the face (hitTest / onPointer get its points in face-local units), and
  // repaints when it opens or closes; nothing in the layout moves. It follows the face (its zoom, scale and drag). A
  // face closes it itself (its own control, Esc while it holds the keys, focusLost: a press anywhere else).
  virtual std::optional<ui::Rect> popupRect() const noexcept { return std::nullopt; }
  virtual void paintPopup(ui::FacePainter& /*p*/, const FaceEnv& /*env*/) {}
  // The host has no room around the face (a Device-view panel clips to its body): the floating panel opens over the
  // face itself, inside worldSize.
  virtual void setPopupOverFace(bool /*on*/) {}
  // The face-local rects that change while voices sound (the host damages only these, at the readout rate).
  virtual void liveRects(std::vector<ui::Rect>& out) const = 0;
  // AQ.6: the same for a host that shows sections of the face (a panel's engine elements) and clips the rects to the one
  // it shows: also what moves in the sections outside the face's own frame (the Sampler's editor), and the caret of an
  // open type-in.
  virtual void sectionLiveRects(std::vector<ui::Rect>& out) const { liveRects(out); }
  // PX.4: the face-local rects the polls since the last call moved (frameTick, pollVoices, update: a group panel's
  // elements that answered true, each its own live rects), appended, and forgets them. False: not known (the host
  // damages liveRects). A host that damages after a poll asks this first, so nothing piles up.
  virtual bool movedRects(std::vector<ui::Rect>& /*out*/) { return false; }
  // Whether the live layer moves now (a voice sounds): the host keeps its readout-rate repaint going.
  virtual bool animating() const noexcept { return false; }
  // The voice reader the face shows (null: none) and its poll (true: what the face shows changed).
  virtual VoiceTapReader* voices() const noexcept { return nullptr; }
  // SM.10: the host says whether the face is on screen (its canvas shown, the face inside its viewport) whenever that
  // changes: a face whose reader may stop for it while hidden passes it on (VoiceTapReader::shown). Default: nothing.
  // AQ.9: from false on the host neither polls nor paints the face, so whatever works for its displays has to be let go
  // here (an analysis feed is a thread at work); its next paint takes it again.
  virtual void setShown(bool /*shown*/) {}
  // The smaller side, in device px at a UI scale of 1, under which the host takes the face for not on screen (setShown): a
  // plugin's editor a few px high is not worth opening. 0: any size counts.
  virtual float leastShownPx() const noexcept { return 0.0f; }
  // What the face keeps that the document does not (a group panel's unbound tabs, by element id): the host drops a face
  // out of sight for long and gives this to the one it makes in its place.
  virtual void saveLocal(std::vector<std::pair<uint32_t, double>>& /*out*/) const {}
  virtual void restoreLocal(std::span<const std::pair<uint32_t, double>> /*from*/) {}
  // AQ.9: the part of the face (face-local) that is on screen, said before a poll: what stands still is not painted, and a
  // display would take itself for hidden (paint_probe.h). Default: nothing.
  virtual void setShownPart(const ui::Rect& /*part*/) {}
  virtual bool pollVoices() { return false; }
  // DT.1: FRAME TICKS for what follows the transport without a voice reader (a tempo slider's markings follow the tempo
  // at the playhead). The host calls frameTick() on each visible face when it wakes (kTransport, kSignal) and at its
  // readout poll (OP.2) while ticking() — a compare per element, true: the live layer changed (the host damages liveRects).
  virtual bool frameTick() { return false; }
  virtual bool ticking() const noexcept { return false; }
  // ---- bug-mod-ghost: the MODULATION GHOSTS (pq/views/live_modulation.h) ----
  // While live modulation moves a param the face shows, the face draws a translucent ghost of that control at the
  // modulated value (a knob's pointer, a slider's handle, a breakpoint, a response's silhouette); the solid control
  // stays at the knob. The host, at its frame ticks: pollGhosts() (reads the modulation — shared, at most once per UI
  // frame — and returns whether a ghost moved: damage the face's liveRects, or a PanelHost only the controls whose ghost
  // moved), keeps ticking while ghostsLive(), and calls paintGhosts() right BEFORE paintLive (the ghost under the solid
  // controls; the solid paint is the last one, so what a face lays out in it — a breakpoint a press hits — is the
  // knob's). A group panel draws its elements' ghosts inside paintLive and does nothing here. Nothing is read while no
  // shown param is modulated or the engine sleeps.
  virtual bool pollGhosts() { return false; }
  // SW.P2: after a pollGhosts that said a ghost moved, the face-local rects of only the controls whose ghost (or shown
  // value) moved, appended; false: not known (the host damages liveRects). A group panel knows (its live keys); AQ.6: a
  // meta face where its ghosts are (MetaFace::ghostParts).
  virtual bool ghostRects(std::vector<ui::Rect>& /*out*/) { return false; }
  virtual bool ghostsLive() const { return false; }
  // CP.13a: at the host's polls: `part` of the face (face-local) is on screen. The face tells its target what in it shows the
  // playback as it is now beyond its taps (a control with a ghost, an arpeggiator's step): a track that sleeps wakes for it
  // (ViewContext::liveShown). A group panel looks through its elements every kTellSeconds at most.
  virtual void tellShown(const ui::Rect& /*part*/) {}
  static constexpr double kTellSeconds = 0.1;
  virtual void paintGhosts(ui::FacePainter& /*p*/, const FaceEnv& /*env*/) {}
  // TX.spectrum: where the face finds the analysis of its instance's signal (a Spectrum module's face: asked at every poll
  // and paint, since the tap appears once the unit is compiled; null: none) and how it asks its host to poll it again
  // (sound arrived while it rested). Faces that show no analysis ignore it (wantsAnalysis false).
  virtual void setAnalysis(std::function<devices::SpectrumFeed*()> /*feedOf*/, std::function<void()> /*wakeHost*/) {}
  virtual bool wantsAnalysis() const noexcept { return false; }

  // ---- interaction ----
  virtual int32_t hitTest(ui::Vec2 local, float pxPerUnit) const noexcept = 0;
  // true: consumed (a press on a control captures until Up). Down / Move / Up / Wheel / Leave.
  virtual bool onPointer(const FacePointer& e) = 0;
  // MD.1: whether an Alt+press at face-local `local` is the face's (a knob's depth arc) — the circuit pans on Alt+drag
  // everywhere else.
  // MD.4: `pxPerUnit` (device px per face unit; 0: not known) widens a ring's grab at small zooms (depthArcAt).
  virtual bool altPress(ui::Vec2 /*local*/, float /*pxPerUnit*/ = 0.0f) const { return false; }
  // BR23.A: whether face-local `local` shows something that has its own meaning for Alt (a plugin's editor): every Alt
  // press there, any button, is the face's, with its modifiers; the circuit does not pan. Not altPress: that one also
  // says "a modulation range is here" (CircuitCanvas::faceDepthAt).
  virtual bool ownsAlt(ui::Vec2 /*local*/) const { return false; }
  virtual bool dragging() const noexcept = 0;
  // While dragging: the drag sets a value, so the host may hand over the newest move alone, once per frame
  // (ui::Widget::holdsMoves). False: every point counts (a drawn curve, painted bars).
  virtual bool holdsMoves() const noexcept { return false; }
  // TMM.7: a key while this face holds the canvas's key focus (the last press went to it); true: consumed.
  virtual bool onKey(const ui::KeyEvent& /*e*/) { return false; }
  // KB.2: a key nothing in the app used, while this face holds the key focus (ui::Widget::onLeftoverKey).
  virtual bool onLeftoverKey(const ui::KeyEvent& /*e*/) { return false; }
  // TX.panel-faces: text while it holds the key focus and wantsText() (a panel's number box being typed into).
  virtual bool onText(const ui::TextEvent& /*e*/) { return false; }
  virtual bool wantsText() const noexcept { return false; }
  // The key focus went elsewhere (a press outside the face): a type-in commits.
  virtual void focusLost() {}
  // MX.24: element `element` (a panel element's id; 0: the first that has a text to type) takes the keys with its text
  // selected (Element::focusText); the host then gives this face its key focus. False: no such field.
  virtual bool focusText(uint32_t /*element*/) { return false; }
  // SW.U4: KEYBOARD FOCUS on the face's controls (a panel's elements; Tab / Shift+Tab while it shows): the control after
  // (before) the one holding it takes it — none: the first (last) — with its focus ring drawn; it then takes the keys
  // (arrows step it, Enter types or presses, Space presses, Esc gives the keys back). `wrap`: past the last comes the
  // first; otherwise false there and the face lets the key focus go (its host's Tab moves on). False: no control.
  virtual bool focusControl(bool /*backwards*/, bool /*wrap*/) { return false; }
  // SW.U4: the part (hitTest's index) that holds the keyboard focus, its ring drawn; kNone: none.
  virtual int32_t keyFocusPart() const noexcept { return -1; }
  virtual void cancelDrag() = 0;  // capture lost / Esc: the drag's edits are undone
  // GU.13: a run of wheel notches on a control ended (the host's timer after the last notch, or any press): one undo step.
  virtual void endWheel() {}
  virtual ui::Cursor cursor(int32_t part) const noexcept;
  // The info view's text for a part (title, body).
  virtual void describe(int32_t part, std::string& title, std::string& body) const;
  // TX.patching / TX.panel-faces: the param whose control is under face-local point `local` ("": none): a wire dropped
  // there drives that param.
  virtual std::string paramAt(ui::Vec2 /*local*/) const { return {}; }
  // DR.1: the Sampler (its group) that takes an audio file dropped at `local` — a drum pad's (the Drum Sampler's pad
  // grid); invalid: none here (the host then treats the whole block as the target, as before).
  virtual doc::DeviceId sampleTargetAt(ui::Vec2 /*local*/) const { return {}; }
  // BR.AF: a meta face's own sample slot is under `local` (the Sampler's "Drop a sample here" well): the element hosting
  // it (EngineSection) names its engine as the sample target.
  virtual bool sampleWellAt(ui::Vec2 /*local*/) const { return false; }
  // DR.1: a file is dragged over `local` (nullopt: it left): the face lights the place a drop would go to. True: repaint.
  virtual bool setSampleHover(std::optional<ui::Vec2> /*local*/) { return false; }
  // TX.mod-all: where a wire into param `param` ends (ControlAnchor); nullopt: no visible control shows it now (the host
  // keeps a pin on the edge for it). Value- and state-dependent (a slider's handle, an envelope's breakpoint, the
  // panel's selected band): the host asks again whenever it draws the wire.
  virtual std::optional<ControlAnchor> controlAnchor(std::string_view /*param*/) const { return std::nullopt; }
  // TX.mod-all: where the param's control is placed when it shows, whatever the face's state now (a panel's control on
  // another tab or band, or one a setting hides: its place in the panel's description); the host lays the wire's
  // route out to it. nullopt: the face has no control for it at all (the host keeps a pin). Default: controlAnchor.
  virtual std::optional<ControlAnchor> controlHome(std::string_view param) const { return controlAnchor(param); }
  int32_t hoveredPart() const noexcept { return hovered_; }
  // Returns whether it changed (the host repaints the face).
  virtual bool setHoveredPart(int32_t part) noexcept;

  // ---- DT.3: horizontal stretch ----
  // A face that can be WIDENED by a drag of its left or right edge (the host's ↔ zones on its edges; its height stays)
  // says how wide it may be, face units; nullopt (default): a fixed width. stretchTo makes it `width` wide (clamped to
  // the range) where the face keeps its size — a group's panel: its document panel, an undoable edit (the host wraps a
  // drag in one store gesture) — and returns whether it changed. The host reads worldSize() again after it.
  struct StretchRange {
    float min = 0.0f, max = 0.0f;
  };
  virtual std::optional<StretchRange> stretchX() const { return std::nullopt; }
  virtual bool stretchTo(float /*width*/) { return false; }

  // ---- the face's own clock (TX.panel-faces) ----
  // The host it is drawn in (null: detached).
  virtual void attach(FaceHost* /*host*/) {}
  // Runs what is due at `now` (the host tree's clock); true when the face must repaint.
  virtual bool update(double /*now*/) { return false; }
  // When update() must run next (+inf: nothing pending; ≤ the host's now: at the next frame).
  virtual double nextWake() const noexcept;
  // The host's zoom settled at `pxPerUnit` device px per world unit: rebuild what depends on the scale (a panel's layout
  // and fonts); true when the face must repaint. needsPrepare: whether prepare would rebuild (the host asks for a frame).
  virtual bool needsPrepare(float /*pxPerUnit*/) const noexcept { return false; }
  virtual bool prepare(float /*pxPerUnit*/) { return false; }
  // AQ.6: where the last prepare() that answered true changed what is drawn (face-local rects, appended). False: not
  // known, the whole face.
  virtual bool preparedRects(std::vector<ui::Rect>& /*out*/) const { return false; }

protected:
  int32_t hovered_ = kNone;
};

class MetaFace : public Face {
public:
  explicit MetaFace(const meta::Type& t) : type_(&t) {}

  const meta::Type& type() const noexcept { return *type_; }
  const meta::Type* metaType() const noexcept override { return type_; }
  void bind(std::unique_ptr<MetaTarget> target, VoiceTapReader* voices);
  // (bug-mod-ghost: during paintGhosts, the ghost pass's target — the modulated values, no edits.)
  MetaTarget& target() const noexcept { return ghost_ != nullptr ? *ghost_ : *target_; }
  bool hasTarget() const noexcept { return target_ != nullptr; }  // TX.knob-curves
  VoiceTapReader* voices() const noexcept override { return voices_; }

  bool animating() const noexcept override { return voiceCount_ > 0; }
  // bug-mod-ghost (Face): every face's ghost, with no code in it — paintGhosts paints paintLive again over itself with
  // a target whose value(i) is param i at its ghost position (MetaTarget::ghostPosition), FaceEnv::ghost set and a
  // ghost painter (FacePainter::setGhost: kGhostOpacity, no text). Only while some param has a ghost.
  bool pollGhosts() override;
  bool ghostsLive() const override;
  void tellShown(const ui::Rect& part) override;  // CP.13a
  void paintGhosts(ui::FacePainter& p, const FaceEnv& env) override;
  bool hasGhost() const;  // a param has a ghost now
  // AQ.6: where the ghosts of now are painted (face units), appended: all of the face while a param has one, by default. A
  // face whose ghost pass draws in a few places names them: a ghost that moves (up to 60 times a second) then repaints
  // only those, and of a panel that shows the face in sections only the sections holding one.
  virtual void ghostParts(std::vector<ui::Rect>& out) const {
    if (hasGhost()) out.push_back({0.0f, 0.0f, worldSize().x, worldSize().y});
  }
  // (Face) The parts of now and those painted since the last call.
  bool ghostRects(std::vector<ui::Rect>& out) override {
    ghostTrail_.take(*this, out);
    return true;
  }
  // The parts a host painted since it last asked: a ghost that goes leaves its place to be repainted.
  struct GhostTrail {
    std::vector<ui::Rect> painted, now;
    void paintedNow(const MetaFace& f) {
      now.clear();
      f.ghostParts(now);
      for (const ui::Rect& r : now)
        if (std::find_if(painted.begin(), painted.end(), [&](const ui::Rect& q) {
              return q.x0 == r.x0 && q.y0 == r.y0 && q.x1 == r.x1 && q.y1 == r.y1;
            }) == painted.end())
          painted.push_back(r);
    }
    void take(const MetaFace& f, std::vector<ui::Rect>& out) {
      out.insert(out.end(), painted.begin(), painted.end());
      painted.clear();
      f.ghostParts(out);
    }
  };
  static constexpr float kGhostOpacity = 0.42f;
  // Reads the voice reader into the face (the host calls it at most once per displayed frame, never from paint, so a
  // partial repaint of several rects draws one state); true when what the face shows changed (new records, or a face's
  // own animation still running: voicesPolled).
  bool pollVoices() override;
  static constexpr uint32_t kMaxVoices = 16;
  std::span<const FaceVoice> sounding() const noexcept { return {voiceBuf_.data(), voiceCount_}; }

  void describe(int32_t part, std::string& title, std::string& body) const override;
  // TX.knob-curves: the jacks, then a small glyph of the curve beside each control whose knob curve is switched off its
  // declared one (paramRect's top-right corner).
  void paintJacks(ui::FacePainter& p, const FaceEnv& env) const override;
  // TMM.10: the face-local rect of the control that edits param `param` (meta::Type::params index), where a host
  // marks it (the Device view's automation LEDs, cable drops, Show Automation); nullopt: no such control.
  virtual std::optional<ui::Rect> paramRect(size_t /*param*/) const noexcept { return std::nullopt; }
  // TX.panel-faces: the name of the param whose paramRect holds `local`.
  std::string paramAt(ui::Vec2 local) const override;
  // TX.mod-all: by default the centre of the param's paramRect, its radius half the rect's smaller side (faces with
  // knobs and handles say exactly where they are).
  std::optional<ControlAnchor> controlAnchor(std::string_view param) const override;

  // ---- MD.2: DEPTH ARCS on the face's own controls (pq/views/depth_arcs.h) ----
  // While a Depth cable reaches param i (MD.3: always, focused or not) and the face says where its control's arcs go
  // (depthTrack), they are drawn (paintDepthArcs, last in paintLive), hit first (depthHit: a part kDepthPart + i · kDepthStride + the
  // arc's index), and pressed (depthPointer, first in onPointer: a drag sets the depth, Alt+click flips the polarity;
  // dragging() includes depthDragging(), cancelDrag cancelDepthDrag()). describe() names an arc's cables.
  static constexpr int32_t kDepthPart = 1 << 28, kDepthStride = 64;
  static constexpr bool isDepthPart(int32_t part) noexcept { return part >= kDepthPart; }
  bool altPress(ui::Vec2 local, float pxPerUnit = 0.0f) const override { return depthHit(local, pxPerUnit) != kNone; }
  bool holdsMoves() const noexcept override { return depthDragging(); }
  // MD.4: whether the face draws param i's ranges itself (it has a depthTrack for it); a group panel showing the face draws
  // the others' (round the param's paramRect: panel::Element::depthTrackFor).
  bool drawsDepth(size_t param) const { return depthTrack(param).has_value(); }

  // ---- SI.4: a COMPACT variant, and what its host's right-click menu offers ----
  // A face that has a compact variant (the Phase Scope's strip: a third of its height, +3 … −inf dB, its chips gone)
  // switches to it and returns true; its worldSize() is then the variant's. Set by the panel element showing it (style
  // `compact`), before it is painted. False: the face has none (nothing changes).
  virtual bool setCompact(bool /*on*/) { return false; }
  // What the chips a variant has no room for would do, as commands of the host's context menu (a panel's engine
  // element opens it on a right press; `checked`: the state a toggle is in). None: the host's own menu.
  struct Command {
    std::string label;
    int32_t id = 0;
    bool checked = false;
  };
  virtual void commands(std::vector<Command>& /*out*/) const {}
  // Runs command `id`; `at` is the press that opened the menu (face-local, with the host's room: a sheet opens beside).
  virtual bool runCommand(int32_t /*id*/, const FacePointer& /*at*/) { return false; }

  // The clock faces animate by (seconds; steady). Tests replace it (null: the steady clock again).
  static void setClock(double (*clock)());
  static double clockNow();

protected:
  // MD.2: where param i's depth arcs go (face-local units; nullopt: none on this face). MD.4: default, the generic place
  // round its paramRect (genericDepthTrack: a ring round a squarish control, a band beside a long one); a face that has
  // a paramRect draws them (paintDepthArcs, depthHit, depthPointer: the Noise face's slope too).
  virtual std::optional<DepthTrack> depthTrack(size_t param) const {
    if (const std::optional<ui::Rect> r = paramRect(param)) return genericDepthTrack(*r);
    return std::nullopt;
  }
  int32_t depthHit(ui::Vec2 local, float pxPerUnit = 0.0f) const;  // (pxPerUnit: depthArcAt's)
  int32_t depthHotAt(ui::Vec2 local) const;  // MD.3: the param whose rings or control `local` is over (−1: none)
  bool depthPointer(const FacePointer& e);
  void paintDepthArcs(ui::FacePainter& p, const FaceEnv& env) const;
  bool depthDragging() const noexcept { return depthDrag_.active(); }
  void cancelDepthDrag();
  // Called by pollVoices after each poll (`changed`: what it read changed what is shown); returns whether the face must
  // repaint (a face with its own animation, such as voice fades, returns true while it runs).
  virtual bool voicesPolled(bool changed) { return changed; }
  bool justBound_ = true;  // set by bind(): the next poll is the first one (voices sounding already appear, unfaded)
  std::array<FaceVoice, kMaxVoices> voiceBuf_{};
  uint32_t voiceCount_ = 0;
  uint64_t voiceSerial_ = 0;

private:
  const meta::Type* type_;
  std::unique_ptr<MetaTarget> target_;
  MetaTarget* ghost_ = nullptr;  // bug-mod-ghost: the ghost pass's target while paintGhosts runs
  GhostTrail ghostTrail_;        // AQ.6
  DepthArcDrag depthDrag_;      // MD.2
  int32_t depthHot_ = -1;       // MD.3: the param under the pointer (its rings drawn lit while hovered)
  uint64_t ghostSerial_ = 0;
  VoiceTapReader* voices_ = nullptr;
};

// Paints a whole face without a host's tiles (static layers drawn directly in their colours, then jacks and the live
// layer): goldens and benchmarks outside a canvas.
void paintFace(MetaFace& f, ui::FacePainter& p, const FaceEnv& env);

// ---- registry ----
// The face of type `t` (null: the type has no face; it is drawn as a plain subcircuit block).
std::unique_ptr<MetaFace> makeFace(const meta::Type& t);
bool hasFace(const meta::Type& t) noexcept;
// worldSize of the type's face ({0, 0}: none), without making one.
ui::Vec2 faceSize(const meta::Type& t) noexcept;
// TMM.13-fix2: captionAt of the type's face ({2, −6} without one), without making one each time.
ui::Vec2 faceCaptionAt(const meta::Type& t) noexcept;
// TX.orbit-ports: shape() of the type's face (the default without one), without making one each time.
FaceShape faceShape(const meta::Type& t) noexcept;
// Registers a face factory for a type id (built-in faces register themselves; tests may add one).
using FaceFactory = std::unique_ptr<MetaFace> (*)(const meta::Type& t);

}  // namespace pq::views
