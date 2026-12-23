#pragma once

// Cross-device wiring in the views (T4.7, SPEC §7.3 / §9 / §11 "Wiring"; the document side is pq/document/model.h
// "Modulation wires", the lowering pq/document/lower.h).
//
//   wire     press a device's output jack (the strip along the top of its panel) and drag: a cable follows the pointer;
//            every knob it can modulate on the shown chain is outlined. Drop on a knob: one undo step (AddWire,
//            amount 50 %). To reach another track, hover its row in the arrangement (the Device view switches to it
//            after a moment; near the top or bottom edge the track list scrolls) and drop on its knob. Esc cancels.
//   amount   drag the cable's badge (the dot in the middle of the cable) up / down: −100 % … +100 % of the knob's
//            travel (one store gesture = one undo step; a Param change: no compile). Double-click resets it to 50 %.
//   delete   click the badge and press Delete, or its right-click menu (Delete Wire; also Invert, Reducer ▸ for a
//            voice source into a global target).
//   show     View > Cables (view.cycleCables): Show → Fade → Hide. Hidden, the layer does not exist for painting or
//            hit testing (no cost).
//   path     (TX.free-rack) the layer also draws the chain's own signal path (the notes into the first device, audio from
//            device to device along the frames' feet; a switched-off device passed by; free devices take no part), wires
//            into inputs (sockets on a frame's left edge: a drop target too), note-source wires (from the chain's left
//            end) and wires from the free-device rack (from the blocks' pins, or its collapsed tab) down to the knobs.
// Cables are feathered bezier ribbons (ui/lines.h) over the whole window, coloured by rate: a voice (per-note) source,
// an audio-rate source, a param-rate source (theme `cable.*`). A wire with an automatic 1-sample delay (it closes a
// loop) shows "z⁻¹" on its badge; an inactive wire (an end switched off) is drawn dashed and dim. An end on a track not
// shown in the Device view is drawn at that track's header in the arrangement (or the edge of its list when scrolled
// away), so a cross-track cable leaves the Device view and rises to the track it reaches. Ends are recomputed after
// every layout pass (TreeObserver::onLayout: scrolling, a splitter, folding), and only the old and new cable rects
// are damaged, so cables follow scrolling at frame rate and cost nothing while nothing moves.
//
// The live ring (SPEC §11 "a modulated knob shows a live ring of its modulation range"): each modulated knob of the
// shown chain draws the range its wires can sweep (knob ± Σ|amount|, a faint arc) and the part the modulation swept
// since the last poll (a bright arc), read from a ModulationSource (the app: a display ring per driven control, AQ.8: which
// the engine writes only while it is asked for) at 30 Hz while the source is live and a modulated knob is shown. Nothing
// polls otherwise.
//
// bug-mod-ghost: ModSweep::now is where the modulation has the param now (its ring's newest value); the
// ghosts (views::LiveModulation, pq/views/live_modulation.h) read it with readModulationNow for every host.
//
// UI thread only.

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "pq/document/lower.h"
#include "pq/document/model.h"
#include "pq/document/wire_types.h"
#include "pq/ui/widget.h"
#include "pq/views/view_context.h"

namespace pq::views {

class Shell;

// A modulated param, and how far its modulation swept it since the previous read (in its tap's domain,
// doc::ModulationTap::Domain: knob travel for a Travel wire, the curve's or the DSP units for an added one; ≥ 0).
struct ModTarget {
  doc::DeviceId device;
  std::string param;
};
struct ModSweep {
  bool known = false;  // false: no tap for it (not lowered yet, or no source)
  float up = 0.0f;     // the farthest it went above the knob
  float down = 0.0f;   // … below the knob
  // bug-mod-ghost: where the modulation has it NOW, relative to the knob (the newest value of its ring: up > 0, same
  // domain; per voice the newest sounding voice's). 0 while nothing runs. The ghosts draw it.
  float now = 0.0f;
};

// AQ.6: whether a cable into (device, param) drives a CONTROL — a real param of the device's patch — which is what has a
// modulation tap (lower.h "Modulation wires"): the rings and the ghosts ask for these only. Most cables of a song end on
// an input inside a module (an atom's pin): thousands, each looked up 60 times a second to find no tap. No library (a
// test's context): true. A lookup in the device's patch.
bool drivesControl(const doc::DeviceLibrary* lib, const doc::Device* device, std::string_view param);

// Where the rings' levels come from (the app implements it over the engine's display rings; plain data in and out).
class ModulationSource {
public:
  virtual ~ModulationSource() = default;
  // True while the sweeps may be non-zero (the engine runs). The rings poll only then, and once more after.
  virtual bool modulationLive() const noexcept = 0;
  // Sweeps since this consumer's previous read, for `targets` into `out` (same size).
  virtual void readModulation(std::span<const ModTarget> targets, std::span<ModSweep> out) noexcept = 0;
  // bug-mod-ghost: only `known` and `now` for `targets` (the sweeps left 0), consuming nothing: any number of readers
  // (views::LiveModulation, the ghosts of every host) leave the rings' sweeps to readModulation.
  virtual void readModulationNow(std::span<const ModTarget> targets, std::span<ModSweep> out) noexcept = 0;
};

// Fixed sweeps (tests, scenes); zero while not live, as the engine's while it sleeps.
class FixedModulationSource final : public ModulationSource {
public:
  void set(doc::DeviceId device, std::string param, ModSweep s);
  void setLive(bool live) noexcept { live_ = live; }
  bool modulationLive() const noexcept override { return live_; }
  void readModulation(std::span<const ModTarget> targets, std::span<ModSweep> out) noexcept override;
  void readModulationNow(std::span<const ModTarget> targets, std::span<ModSweep> out) noexcept override;
  uint64_t reads() const noexcept { return reads_; }
  uint64_t nowReads() const noexcept { return nowReads_; }
  size_t asked() const noexcept { return asked_; }        // the targets of the last readModulation
  size_t nowAsked() const noexcept { return nowAsked_; }  // … readModulationNow

private:
  struct Entry {
    doc::DeviceId device;
    std::string param;
    ModSweep sweep;
  };
  std::vector<Entry> entries_;
  bool live_ = false;
  uint64_t reads_ = 0, nowReads_ = 0;
  size_t asked_ = 0, nowAsked_ = 0;
};

enum class CableMode : uint8_t { Show, Fade, Hide };

class DeviceChainView;
class ArrangementView;

// The cable layer: a full-window widget between the shell's main content and its overlay (ShellSlot::Cables).
class CableLayer : public ui::Widget, private ui::TreeObserver {
public:
  CableLayer(ViewContext& ctx, Shell& shell);
  ~CableLayer() override;

  CableMode mode() const noexcept { return mode_; }
  void setMode(CableMode m);
  void cycleMode();  // Show → Fade → Hide → Show (view.cycleCables)

  // ---- dragging a new cable (DeviceChainView starts it from a jack press) ----
  void beginDrag(doc::DeviceId from, std::string port, ui::Vec2 pos);
  bool dragging() const noexcept { return drag_.active; }
  // The drop target under `pos` while dragging (none: device invalid).
  struct Target {
    doc::DeviceId device;
    std::string param;
  };
  Target targetAt(ui::Vec2 pos) const;
  // WI.3: whether the dragged (or last dragged) cable's declared type clashes with target `t` (doc::declaredWireClash): the target then
  // shows the no-drop state (its outline in the error colour, the NotAllowed cursor), the status line says why and a
  // release there connects nothing.
  doc::WireClash clashWith(const Target& t) const;

  // ---- what is drawn (tests) ----
  // TX.free-rack: what a cable is — a document wire (a modulation wire into a param, a wire into an input: TX.patching's
  // parallel routes, a note-source wire), or a link of the chain's own signal path (DeviceChainView::chainLinks: series
  // audio, the notes into the first device; not a document wire: not selectable or deletable, its badge reads it).
  enum class Kind : uint8_t { Wire, Chain };
  struct Cable {
    doc::WireId wire;           // invalid: a chain link (or the cable being dragged)
    Kind kind = Kind::Wire;
    uint64_t key = 0;           // stable identity across refreshes (a wire's id; a link's ends)
    ui::Vec2 a, b;              // device px: source (jack) end, target (knob) end
    bool aDocked = false;       // the source end is on a jack (else at a track header / edge)
    bool bDocked = false;       // the target end is on its knob (else at its panel / a header / an edge)
    uint8_t da = 0, db = 0;     // TX.free-rack: which way each end leaves (DeviceChainView::EndDir)
    bool input = false;         // TX.free-rack: it ends on an input (a signal path, not a param)
    doc::WireStatus status = doc::WireStatus::Lowered;
    // WI.2: the playback link cut it from the compile (ViewContext::wireError: its signal failed type inference; status
    // Refused): drawn in the error colour, the message in its tooltip.
    bool typeError = false;
    uint8_t rate = 0;           // 0 param, 1 audio, 2 voice (the source's rate, from the device kind and export)
    uint8_t role = 0;           // TMM.13-fix2 (M10): its colour — 0 modulation (mint), 1 the audio path (blue), 2 notes (amber)
    // TMM.13-fix2 (MM review H6): one end is in the collapsed free-device rack: the cable is drawn only while its badge
    // (on the chain end's control) is hovered or it is selected.
    bool tucked = false;
    // TMM.13-fix2 (MM review L22): a chain link also draws the audio path through the device before it, along the frame's
    // foot from the previous link's end to its own start (the joints were isolated dots): from t0 to t1 when `through`.
    bool through = false;
    ui::Vec2 t0, t1;
    ui::IRect badge{};          // the badge's rect (empty: no badge)
    ui::IRect bounds{};         // what the cable paints (damage)
    std::string label;          // TX.free-rack: what its badge's tooltip says ("Saturator → Utility · audio (chain)")
  };
  std::span<const Cable> cables() const noexcept { return cables_; }
  doc::WireId selected() const noexcept { return selected_; }
  void select(doc::WireId w);
  bool deleteSelected();  // wire.delete: one undo step
  // Recomputes the ends now and damages what moved (normally after each layout pass); true when something moved.
  bool refresh();
  // BR.J (Q?-BR.I-b): the free rack's pins moved without a layout (DeviceChainView::onRackPinsMoved: its scene rebuilt
  // after a new wire, a pan, an orbiting port's slide step): refresh() when a drawn cable ends in the open rack — none
  // does: no work. Mid layout pass: nothing (onLayout follows).
  void rackPinsMoved();
  // The wire under a badge at `pos` (invalid: none).
  doc::WireId badgeAt(ui::Vec2 pos) const noexcept;

  void paint(ui::PaintContext& ctx) override;
  void arrange(ui::LayoutPass& pass) override;
  bool onPointer(const ui::PointerEvent& e) override;
  bool onKey(const ui::KeyEvent& e) override;
  void onTimer(uint32_t id) override;
  void onCaptureLost() override;
  void onInteractionCancelled() override;
  // T4.16c: while dragging, Crosshair over a knob it can wire, Arrow over the arrangement's rows, else NotAllowed.
  ui::Cursor cursorAt(ui::Vec2 pos) const override;
  // T4.16c: a hovered badge lights its cable (only the old and new cables repaint). TX.free-rack: by cable key.
  void hoverBadge(uint64_t key, bool on);
  doc::WireId hoveredWire() const noexcept;
  uint64_t hoveredKey() const noexcept { return hoverKey_; }
  // TX.free-rack: the cable a badge stands for (null: gone).
  const Cable* cableOf(uint64_t key) const noexcept;

  struct Impl;

private:
  void onLayout() override;  // TreeObserver
  void onStore(const doc::StoreEvent& e);
  void rebuildStatus();
  void plan(const DeviceChainView& chain);  // SW.P1: Impl::plan for the current document (kept while it is unchanged)
  void endDrag(bool commit, ui::Vec2 pos);
  void updateDragCursor();

  ViewContext& ctx_;
  std::unique_ptr<Impl> impl_;
  ViewContext::Subscription sub_, observer_;
  CableMode mode_ = CableMode::Show;
  std::vector<Cable> cables_;
  doc::WireId selected_;
  struct Drag {
    bool active = false;
    doc::DeviceId from;
    std::string port;
    ui::Vec2 pos{};
    doc::TrackId hoverTrack;
    uint32_t hoverTicks = 0;  // drag ticks (1/60 s) over hoverTrack
    uint32_t timer = 0;
    ui::Cursor cursor = ui::Cursor::Crosshair;  // what a release at `pos` would do (updated on each move)
    doc::WireClash clash = doc::WireClash::None;  // WI.3: of the target under `pos` (updated on each move)
  } drag_;
  uint64_t hoverKey_ = 0;
};

// Installs the cable layer into ShellSlot::Cables and the view.cycleCables / wire.delete actions; links the Device
// view's jacks to it. After installDeviceChain.
CableLayer& installWiring(Shell& shell);
CableLayer* findCableLayer(Shell& shell) noexcept;

}  // namespace pq::views
