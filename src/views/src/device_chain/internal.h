#pragma once

// Private to the device view (T4.1; racks T4.8): its sizes (logical px), the view's shared state (Impl) and the frames
// it shows — a leaf's framed panel (DeviceFrame, device_chain.cpp: GU.13 a panel::BlockFrame), a group's panel
// (group_frame.cpp) or a rack (RackFrame, rack_frame.cpp: its macro panel, its chain list with the chain mixer and the
// zone editor, and the frames of the chain it shows, nested to any depth). Every frame's panels are PanelHosts of the one
// panel system (hosts()): the view's control features (drop targets, LEDs, rings, map mode, the control menu) visit
// their controls alike.

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <optional>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "../common/drag.h"
#include "pq/document/main_path.h"
#include "pq/document/meta.h"
#include "pq/document/edit_core.h"
#include "pq/document/racks.h"
#include "pq/views/arrangement/automation_follow.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/device_chain/wiring.h"
#include "pq/views/devices/device_model.h"
#include "pq/views/panel/block_frame.h"

namespace pq::views {

namespace project_patch {
class ProjectPatchView;
}
namespace panel {
class PanelHost;
}

namespace device_chain {

inline constexpr float kTitleH = 20.0f;    // a device panel's title bar (T4.6's frame)
inline constexpr float kFrameGap = 4.0f;   // between frames
inline constexpr float kChainPad = 4.0f;   // around the chain
inline constexpr float kAddW = 132.0f;     // the add slot at the end of the chain

class FrameBase;
class FreeRackPanel;
class FrozenVeil;  // FZ.3

// Where a dragged device would land (T4.8: a rack's chain list or the chain a rack shows, besides the track's chain).
struct DropTarget {
  // TX.free-rack: Free = onto the free-device rack (out of the chain).
  enum class Kind : uint8_t { None, Track, Chain, NewChain, Free };
  Kind kind = Kind::None;
  uint32_t index = 0;   // Track / Chain: the position among the list's devices (the dragged one counted, if it is there)
  doc::ChainId chain;   // Chain
  doc::DeviceId rack;   // NewChain: the rack that gets a new chain
  ui::IRect marker;     // device px: what paintOver draws (a line, or a row outline)
  bool row = false;     // the marker outlines a row (a chain) instead of being an insertion line
  // T4.16c: the drop would be refused (a rack into itself or a rack inside it, an instrument into an Audio Effect
  // Rack): no marker, the NotAllowed cursor, nothing happens on release (the status line says why).
  const char* refused = nullptr;
};

}  // namespace device_chain

// A leaf block's frame template (per patch, built on first use): its signature and its title.
struct PanelTemplate {
  devices::DeviceSignature sig;
  std::string title;
};

struct DeviceChainView::Impl {
  DeviceChainView& view;
  ui::ScrollView* scroll = nullptr;
  ui::Widget* content = nullptr;
  // BR.I: the Device view's auto height — a fit is due on the next frame (forced: even when the need is unchanged), and
  // the chain height the last fit (or layout) saw.
  bool fitPending = false, fitForced = false;
  float fitNeed = -1.0f;
  struct FitObserver final : ui::TreeObserver {  // fits right after the layout that showed the change
    DeviceChainView* view = nullptr;
    void onLayout() override { view->fitHeight(); }
  } fitObserver;
  ui::UiTree* fitTree = nullptr;  // where fitObserver is registered (installDeviceChain)
  std::vector<device_chain::FrameBase*> frames;       // the track's chain (top level)
  // TMM.13-fix2 (MM review H1): frames a sync replaced, kept alive until the next frame. A sync runs from a store
  // listener, i.e. inside whatever dispatched the edit, and that can be a key handler of the frame's own embedded
  // ProjectPatchView (Delete / Ctrl+Shift+G in a group's panel): destroying the frame there returned into freed memory.
  std::vector<std::unique_ptr<ui::Widget>> retiredFrames;
  std::vector<doc::DevicePtr> shown;                  // what each top-level frame shows (pointer-equal while unchanged)
  doc::Snapshot shownFrom;                            // keeps `shown` alive
  doc::MainPath mainPath;                             // TX.all-free: the shown track's main path (of `shownFrom`)
  // SW.P1: doc::trackStages of the shown track, kept per document (chainLinks runs on every cable refresh, i.e. every
  // layout pass; a track of modules has thousands of devices).
  mutable doc::Snapshot stagesFrom;
  mutable doc::TrackId stagesTrack;
  mutable std::vector<doc::ChainStage> stages;
  // SW.P1: the shown track's devices by id with their outermost group, per document (inFreeRack, the cable ends: a
  // Track::deviceIndex + doc::outermostGroup walk per call was O(devices) each, many per cable per layout pass).
  struct DevIx {
    const doc::Device* device = nullptr;
    doc::DeviceId outer;  // its outermost group (invalid: top level)
  };
  mutable doc::Snapshot ixFrom;
  mutable doc::TrackId ixTrack;
  mutable std::unordered_map<uint32_t, DevIx> ix;
  const DevIx* devIx(doc::DeviceId id) const;
  std::map<uint32_t, device_chain::FrameBase*> all;   // T4.8: every frame shown (rack contents too), by device id
  // Reordering by dragging a title bar (T4.8: into and out of rack chains too).
  drag::Tracker drag;
  doc::DeviceId dragging;
  // AU.8: what the drag takes along: the selected devices of the pressed one's list (it among them), in their order.
  std::vector<doc::DeviceId> dragged;
  bool collapse = false;  // released without a drag, a plain press on one of several selected leaves it alone selected
  bool drags(doc::DeviceId id) const noexcept { return std::find(dragged.begin(), dragged.end(), id) != dragged.end(); }
  device_chain::DropTarget drop;
  // T4.8: per rack (by device id): the chain its frame shows, its zone editor's tab (kZonesHidden: hidden).
  static constexpr uint8_t kZonesHidden = 0xFF;
  std::map<uint32_t, doc::ChainId> shownChain;
  std::map<uint32_t, uint8_t> zoneTab;
  // GU.9: what a rack's frame shows (view state, by its frame's id: a rack has no options of its own any more).
  std::map<uint32_t, bool> rackShowChains, rackShowMacros;
  std::map<uint32_t, uint32_t> rackVisibleMacros;
  std::unordered_set<uint32_t> rackHeld;  // the shown track's racks' chains, macros and selectors (sync)
  // M4 review M9 (DeviceChainView::kMaxNestedRackFrames): the nesting of the rack frame being built (its ctor reads it).
  uint32_t nestingBuilt = 0;
  // T4.8: macro map mode — the rack whose Map is on, and the macro picked (−1: none yet).
  doc::DeviceId mapRack;
  int32_t mapMacro = -1;
  ui::Widget* mapOverlay = nullptr;
  ui::Widget* midiOverlay = nullptr;  // VP.9: MIDI Map mode's overlay (midi_map.cpp), over the macro map overlay
  device_chain::FrozenVeil* frozenVeil = nullptr;  // FZ.3: over the frames while the shown track is frozen (last child)
  void syncMidiMap();  // VP.9: the overlay shown while ViewContext::midiMapMode() (midi_map.cpp)

  explicit Impl(DeviceChainView& v) : view(v) {}
  ViewContext& ctx() const noexcept { return view.ctx_; }
  const doc::Project& doc() const noexcept { return *view.ctx_.doc(); }
  const doc::Track* track() const noexcept {
    return view.track_.valid() ? doc::findTrackPtr(*view.ctx_.doc(), view.track_) : nullptr;
  }
  // Runs an edit builder's result as one undo step; false when there was nothing to do.
  bool run(const doc::ops::EditResult& e, bool selectResult = true);
  // Inside a store gesture (a drag): applies the edit at once (Live: values follow the pointer), one undo step at the end.
  void live(const doc::ops::EditResult& e);
  int32_t frameIndex(doc::DeviceId id) const noexcept;  // among the top-level frames
  device_chain::FrameBase* frameOf(doc::DeviceId id) const noexcept;  // any level
  // One panel template per device patch (signature + description), built on first use. T4.4-fix1: keyed by what the
  // device plays — the stock patch's name, or a user device's own root (its name carries the device id and its graph's
  // hash: a new graph, a new template); "" for a device with nothing to play.
  std::map<std::string, std::unique_ptr<PanelTemplate>, std::less<>> templates;
  static std::string templateKey(const doc::DeviceLibrary* lib, const doc::Device& d);
  const PanelTemplate* templateFor(const doc::Device& d);
  // GU.13: the param `param` of block `device` as its patch declares it, with the block's own knob curve (null: none).
  const devices::ParamInfo* paramInfo(doc::DeviceId device, std::string_view param);
  std::map<const graph::Patch*, std::unique_ptr<devices::DeviceSignature>> sigs;
  devices::ParamInfo paramScratch;
  // GU.13: the frame that shows `device`'s controls: its own, else its outermost group's (a member's on the panel).
  device_chain::FrameBase* frameFor(doc::DeviceId device) const;
  // The panel host showing control `device`.`param` now (null: none) and the control's binding there.
  panel::PanelHost* hostOf(doc::DeviceId device, std::string_view param, doc::Binding* binding = nullptr) const;
  void startDrag(doc::DeviceId id, const ui::PointerEvent& e);
  void moveDrag(const ui::PointerEvent& e);
  void endDrag(bool commit);
  std::vector<doc::DeviceId> dragList(doc::DeviceId id) const;
  const char* refusal(const device_chain::DropTarget& d, doc::DeviceId moved) const;  // why `moved` cannot go there (null: it can)
  // The edit that puts `id` at the drop, or right in front of `before` (valid: the one of the drag placed last).
  doc::ops::EditResult placeDragged(const device_chain::DropTarget& d, doc::DeviceId id, doc::DeviceId before) const;
  // T4.8: rebuilds `all` from the frames (after any frame was added or removed).
  void reindex();
  // T4.8: the device menu for a list: the catalog's instruments (where they go) and audio effects, and the racks; a
  // pick adds into `track`'s chain (chain invalid) or into `chain` at `index`.
  std::vector<ui::MenuItem> deviceMenu(doc::TrackId track, doc::ChainId chain, uint32_t index, bool instruments);
  // T4.8: map mode.
  void setMapMode(doc::DeviceId rack);  // invalid: off
  // T4.7: the modulated params of the shown chain, the knob travel their wires sum to, their last sweeps.
  std::vector<ModTarget> ringTargets;
  std::vector<float> ringSpan;
  std::vector<uint8_t> ringUnits;  // TX.knob-curves: what the sweep is in (device_chain.cpp ringLaw: 0 travel, 1 Add, 2 Units)
  std::vector<ModSweep> ringSweeps;
  // SW.6 (SW-A-19): ringTargets by device (indices), and the controls a macro drives (by device: their params), built
  // with the targets so a poll or a knob-drag step only looks them up.
  std::unordered_map<uint32_t, std::vector<uint32_t>> ringByDevice;
  std::unordered_map<uint32_t, std::vector<std::string>> mappedByDevice;
  uint32_t ringTimer = 0;
  bool ringsLit = false;
  // AQ.6: rings and automated positions are set on the controls of panels that have a place on screen. A panel made by
  // this sync has none yet, nor has one of a hidden view (another track selected with the engine asleep: no ring, and an
  // automated knob at its own value, until the next edit). 1: some were left out, the next paint knows their places; 2: set
  // them at the next frame.
  uint8_t panelsLate = 0;
  // T4.18 / TL.6: the automated params of the shown track (pq/views/arrangement/automation_follow.h: shared with the
  // project patch view) and its 30 Hz poll that moves their knobs to the envelope at the playhead while the transport
  // plays; `autoShown`: the targets whose control a frame shows (indices into follow.targets()).
  AutomationFollow follow;
  std::vector<uint32_t> autoShown;
  bool chainAuto = false;  // a rack chain's volume / pan lane on the shown track
  // TX.groups: a group panel's width (logical px) after its right edge was dragged, by group id (this session).
  std::map<uint32_t, float> groupWidths;
  // CI.1: the groups whose circuit is open in their frame: its size (logical px, fixed when it opened so an edit in it
  // does not resize the frame under the pointer; w follows a drag of the frame's right edge). 0: not measured yet.
  struct OpenCircuit {
    float w = 0.0f, h = 0.0f;  // of the circuit itself
    bool under = false;        // under the panel instead of right of it
  };
  std::map<uint32_t, OpenCircuit> circuits;
  bool heightRaised = false;  // the detail area stands taller than the user's height for an open circuit
  // TX.free-rack: the free-device rack over the chain (free_rack.cpp), and a block of it dragged over the chain (the
  // drop marker shows where it lands; `drop` holds it).
  device_chain::FreeRackPanel* freeRack = nullptr;
  doc::DeviceId rackDragging;
  // TX.free-rack: per shown device (by id), its non-const inputs (not params) and outputs (outs, then exports), from
  // the patch it plays: where cables enter and leave its frame. Filled in sync().
  struct Ports {
    std::vector<std::string> inputs, outputs;
  };
  std::map<uint32_t, Ports> ports;
  const Ports* portsOf(doc::DeviceId id) const noexcept {
    const auto it = ports.find(id.value);
    return it == ports.end() ? nullptr : &it->second;
  }
  void refreshPorts();
  // The drop slot (and its marker) of the track's chain for a device dragged at `pos` (`dragged`: its frame, if it is
  // one of the chain's).
  device_chain::DropTarget trackSlot(ui::Vec2 pos, doc::DeviceId dragged) const;

  // The controls of autoShown, by its index. (Kept, not made for a look: a panel's target remembers what a binding is by the
  // address it is asked with.)
  std::vector<doc::Binding> autoControls;
  // Control `k` of them stands at `pos` (none: its own value) on every panel of its frame, whether one shows it now or not: a
  // condition may read it, a curve hold it, and it may come in later. False: none of those panels is in view.
  bool showAutomated(size_t k, std::optional<double> pos);
  std::vector<panel::PanelHost*> autoMoved;  // the panels something moved on, until they have looked for it
  std::vector<panel::PanelHost*> autoHosts;  // scratch
};

namespace device_chain {

// What the chain shows for one device: its panel (DeviceFrame) or a rack (RackFrame).
class FrameBase : public ui::Widget {
public:
  FrameBase(std::string name, DeviceChainView::Impl& impl, ViewContext& ctx, doc::DeviceId id)
      : Widget(std::move(name)), impl_(impl), ctx_(ctx), id_(id) {}
  doc::DeviceId id() const noexcept { return id_; }
  virtual float logicalWidth() const = 0;
  virtual float logicalHeight(float available) const = 0;
  // BR.I: the logical height its panels need at 1:1 (the chain is at least this tall; it scrolls when the view is
  // shorter, and the Device view's auto height follows the tallest).
  virtual float naturalHeight() const = 0;
  // The width in a chain `available` logical px tall (a group's mini circuit fits that height: Q?-BR.I-a).
  virtual float logicalWidthFor(float /*available*/) const { return logicalWidth(); }
  // BR.V: a change no device panel, frame or cable of the Device view shows: clips and notes only, or only values of
  // the track mixers (volume, pan, mute, solo, sends, arm, monitor).
  static bool notInDevicePanels(const doc::ChangeSet& c) noexcept {
    if (c.flags == doc::kChangeSequence) return true;
    if (c.flags != doc::kChangeParam || c.params.empty()) return false;
    for (const doc::ParamRef& r : c.params)
      if (!doc::isTrackParam(r.kind)) return false;
    return true;
  }
  // The device (or something inside it) changed in the document: show it (values, settings, activation, structure).
  virtual void update(const doc::Device& d) = 0;
  // Whether update(d) can show `d` (else the frame is rebuilt).
  virtual bool keeps(const doc::Device& /*d*/) const { return true; }
  // GU.9: what it shows is derived from more than its device (a rack: its chains, macros, wires): sync updates it on
  // every edit, not only when its device changed.
  virtual bool derived() const noexcept { return false; }
  // Only these params changed (a Param ChangeSet): repaint what shows them.
  virtual void paramsChanged(const doc::Device& d, std::span<const doc::ParamRef> params) = 0;
  // A leaf's framed panel (a rack: its macro panel); null: none (a group frame: its own panel hosts).
  virtual panel::BlockFrame* panel() const noexcept { return nullptr; }
  // GU.13: the panel hosts the frame shows (a leaf's, a group's panel and inspector, a rack's macros; not those of the
  // frames inside a rack): their controls are the view's drop targets, LEDs, rings and map targets.
  virtual void hosts(std::vector<panel::PanelHost*>& out) const;
  virtual bool isRack() const noexcept { return false; }
  // CI.1: shows / drops the circuit beside its panel (Impl::circuits holds which are open); false: it has none to show.
  virtual bool showCircuit(bool /*on*/) { return false; }
  virtual project_patch::ProjectPatchView* circuitView() const noexcept { return nullptr; }
  // Adds itself (and what it shows inside: a rack's frames) to `all`.
  virtual void collect(std::map<uint32_t, FrameBase*>& all) { all[id_.value] = this; }
  // T4.16c: itself, then (a rack) the frames of the chain it shows, in display order (left → right): the order Left /
  // Right walk. A folded rack shows none of its devices.
  virtual void appendShown(std::vector<FrameBase*>& out) { out.push_back(this); }
  // T4.16c: items the right-click menu at `p` adds first (a rack: Rename Macro over a macro knob).
  virtual void contextItems(ui::Vec2 /*p*/, std::vector<ui::MenuItem>& /*items*/) {}
  // T4.18: the automation lanes of the shown track or the playhead changed: a rack re-shows its chains' volume / pan
  // (an automated one: the envelope at the playhead and an LED).
  virtual void automationChanged() {}
  // T4.18 / GU.13: the control under `p` on one of the frame's panels, as the block param it edits (a rack's macro: its
  // value block's); nullopt: none.
  virtual std::optional<std::pair<doc::DeviceId, std::string>> controlAt(ui::Vec2 p) const;
  // T4.18: the controls on the frame's panels with an automation lane: Live's LED on each (paintOver; grey: overridden).
  struct Mark {
    doc::DeviceId device;
    std::string param;
    bool overridden = false;
    bool operator==(const Mark&) const = default;
  };
  void setAutomated(std::vector<Mark> marks);
  const std::vector<Mark>& automated() const noexcept { return automated_; }
  // Where the panels show the control of each of them now (device px; none: not shown). One visit for all: which controls are
  // shown takes their conditions, a painted EQ has fifty marks, and they are drawn with every paint of the frame.
  std::vector<std::optional<ui::IRect>> automatedRects() const;
  // T4.8: a drop for a dragged device at `p` inside this frame (racks: their chain list and shown chain).
  virtual bool dropAt(ui::Vec2 /*p*/, DropTarget& /*out*/) { return false; }
  // The title-bar band a reorder drag starts from.
  virtual bool inTitle(ui::Vec2 p) const;
  // VP.7: a plugin device's "+" in the title bar (device px; empty: none).
  ui::IRect exposeButton() const;
  void setSelected(bool s);
  bool selected() const noexcept { return selected_; }

  bool onPointer(const ui::PointerEvent& e) override;
  // M4 review L2: Esc, a lost capture or focus (alt-tab) cancel a reorder drag (nothing moves).
  bool onKey(const ui::KeyEvent& e) override;
  void onCaptureLost() override;
  void onInteractionCancelled() override;
  void paintOver(ui::PaintContext& ctx) override;
  // T4.16c: the title bar moves the device (a reorder drag); the rest inherits (the panel's parts decide).
  ui::Cursor cursorAt(ui::Vec2 p) const override;

protected:
  DeviceChainView::Impl& impl_;
  ViewContext& ctx_;
  doc::DeviceId id_;
  bool selected_ = false;
  std::vector<Mark> automated_;  // T4.18
};

// A frame for `d` (a rack or a device).
std::unique_ptr<FrameBase> makeFrame(DeviceChainView::Impl& impl, ViewContext& ctx, const doc::Device& d);
std::unique_ptr<FrameBase> makeRackFrame(DeviceChainView::Impl& impl, ViewContext& ctx, const doc::Device& d);
// TX.groups (group_frame.cpp): a group's frame — its panel is the circuit of its contents (an embedded, scoped project
// patch view); groupPatchView: that view, or null for another frame.
std::unique_ptr<FrameBase> makeGroupFrame(DeviceChainView::Impl& impl, ViewContext& ctx, const doc::Device& d);
project_patch::ProjectPatchView* groupPatchView(FrameBase& f);
// GU.3: a group frame's panel host (its panel with elements; null: it shows its mini circuit) or its inspector (an
// instrument group's polyphony; null: none).
panel::PanelHost* groupPanelHost(FrameBase& f, bool inspector);
// GU.11 / GU.13: the controls frame `f`'s panels show now (FrameBase::hosts: a leaf's knobs, a module's, a rack's
// macros), each as (block, param, its rect in device px clipped to its panel, its host); `fn` returns true to stop.
// Bindings into a native engine's inner meta instance are left out (no cable ends there).
struct PanelControl {
  doc::DeviceId device;
  std::string_view param;  // the element's binding (alive while the visit runs)
  ui::IRect rect;
  panel::PanelHost* host = nullptr;
  const doc::Binding* binding = nullptr;
};
void forEachPanelControl(const FrameBase& f, const std::function<bool(const PanelControl&)>& fn);
// The devices the Device view shows for a rack chain: all of them, in order.
std::vector<doc::DevicePtr> shownDevices(const std::vector<doc::DevicePtr>& list);
// TX.all-free (SPEC §15 2026-11-03 "everything is free"): the blocks the Device view lists for a track — its MAIN PATH,
// in signal order (doc::mainPath; a group's members are never on it: its panel shows them). Blocks off the path are in
// the free rack.
std::vector<doc::DevicePtr> pathDevices(const doc::Project& p, const doc::Track& t, const doc::MainPath& path);
// Devices of a rack's chain are framed like the track's: by makeFrame.
// GU.9 (rack_frame.cpp): the rack chain a device sits in directly (its group is a chain of a rack: doc::RackInfo), its
// index among the chain's devices and those devices (the snapshot's pointers); none: not in a rack chain.
struct ChainPlace {
  std::optional<doc::RackInfo> rack;
  doc::ChainId chain;
  int32_t index = -1;
  std::vector<doc::DevicePtr> list;
  bool inChain() const noexcept { return chain.valid(); }
};
ChainPlace chainPlaceOf(const doc::Project& p, doc::DeviceId device);
// M4 review L3 / GU.9: a value block's knob position as played — its own plus what Travel wires (an outer rack's macro
// mapped onto it) add, down the chain of mappings.
double playedPosition(const doc::Project& p, doc::DeviceId block, uint32_t depth = 0);
// The macro mapping onto device.param (its rack, the mapping); nullopt: none.
std::optional<std::pair<doc::RackInfo, doc::RackMapping>> macroMappingOf(const doc::Project& p, doc::DeviceId device,
                                                                         std::string_view param);
// FZ.3 (docs/plans/RB.md D4): over a frozen track's blocks — the chain's frames and add slot (`rack` false), or the
// free rack's canvas (`rack` true). Greys them under an icy veil; a kept block (doc::frozenKeep: its output still
// reaches another track, so it keeps running) gets only a light frost and a "running" mark. Presses do not reach the
// blocks (the views offer no edit of frozen content; doc::apply is the safety net): one explains in the status line
// with an Unfreeze action (ViewContext::refuseFrozen). The wheel passes through (the chain scrolls).
class FrozenVeil final : public ui::Widget {
public:
  FrozenVeil(DeviceChainView::Impl& impl, bool rack);
  void set(doc::TrackId track, std::vector<doc::DeviceId> kept, uint32_t keptFree);
  doc::TrackId track() const noexcept { return track_; }
  bool kept(doc::DeviceId d) const noexcept;
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  ui::Cursor cursorAt(ui::Vec2) const override { return ui::Cursor::Arrow; }
  std::string_view tooltip() const override;
  ui::InfoText info() const override;

private:
  DeviceChainView::Impl& impl_;
  bool rack_ = false;
  doc::TrackId track_;
  std::vector<doc::DeviceId> kept_;  // sorted
  uint32_t keptFree_ = 0;            // the free rack: how many of its blocks keep running
};

// T4.8: the map-mode overlay (rack_frame.cpp): over the chain while a rack's Map is on.
std::unique_ptr<ui::Widget> makeMapOverlay(DeviceChainView::Impl& impl);

// TX.free-rack (free_rack.cpp): the free-device rack over the chain — a tab strip (collapse / expand, the count, Add
// Free Device) and, expanded, the embedded circuit of the shown track's free devices with a resize handle under it.
class FreeRackPanel final : public ui::Widget {
public:
  FreeRackPanel(DeviceChainView::Impl& impl, ViewContext& ctx);
  project_patch::ProjectPatchView& view() const noexcept { return *view_; }
  bool open() const noexcept { return open_; }
  void setOpen(bool open);  // grows / shrinks the detail area (DeviceChainView::onRackHeight) and saves the prefs
  float bodyHeight() const noexcept { return height_; }
  void setBodyHeight(float logicalPx);
  float logicalHeight() const noexcept;  // the tab, and the body and handle while open
  void follow(doc::TrackId track);       // the shown track (its free devices; the count in the tab)
  // FZ.3: the shown track is frozen (`frozen` its kept blocks): the canvas is veiled (FrozenVeil); else no veil.
  void setFrozen(doc::TrackId track, bool frozen, const std::vector<doc::DeviceId>& kept);
  FrozenVeil* frozenVeil() const noexcept { return veil_; }
  void setDropHighlight(bool on);        // a chain device dragged over it
  ui::IRect plusRect() const noexcept;   // the tab's Add Free Device button (device px)
  ui::IRect handleRect() const noexcept; // the resize handle (empty while collapsed)

  void arrange(ui::LayoutPass& pass) override;
  void paint(ui::PaintContext& ctx) override;
  void paintOver(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onCaptureLost() override;
  ui::Cursor cursorAt(ui::Vec2 p) const override;
  ui::InfoText info() const override;

private:
  void savePrefs();
  void applyHeight();
  uint32_t freeCount() const;

  DeviceChainView::Impl& impl_;
  ViewContext& ctx_;
  project_patch::ProjectPatchView* view_ = nullptr;
  FrozenVeil* veil_ = nullptr;  // FZ.3
  doc::TrackId track_;
  mutable doc::Snapshot countOf_;  // (freeCount)
  mutable doc::TrackId countTrack_;
  mutable uint32_t count_ = 0;
  bool open_ = false;
  float height_ = 200.0f;
  bool resizing_ = false, highlight_ = false;
  float pressY_ = 0.0f, h0_ = 0.0f;
};

}  // namespace device_chain

}  // namespace pq::views
