#pragma once

// SHELVED since 2026-12-24 (pq/views/shelved.h): the app does not install it; the circuit view replaces it.
//
// The Device view (T4.1, SPEC §9; QUESTIONS Q129): the detail view's Device tab shows the selected track's MAIN PATH
// (TX.all-free, pq/document/main_path.h: the blocks the main cables lead through from the source to the mixer, in
// signal order) left → right — one frame per block: a group's panel (group_frame.cpp), a leaf's panel in a Live-style
// frame (GU.13, pq/views/panel/block_frame.h: one panel system, the leaf's panel synthetic), a rack's frame — and an add
// slot at the end. Every edit is a document command
// (pq/document/edit_ops.h), one undo step each; the list's gestures rewire the path (ops::insertOnPath / moveOnPath /
// dissolveDevices: the path stays connected):
//   add            the + slot or a right-click: a menu of the device catalog (instruments, audio effects; until M5's
//                  browser), spliced into the path at that place. An instrument replaces the track's instrument (Live).
//   reorder        drag a device's title bar left / right (a marker shows where it lands): dissolved at its old place,
//                  spliced in at the new one (no order rule on the path; a rack's chain keeps its instrument first)
//   remove         Delete (device.delete) or the context menu: dissolved (its neighbours joined)
//   deactivate     the panel's activator, `0` (device.toggleActive) or the context menu
//   copy / paste   Ctrl+C / Ctrl+X / Ctrl+V / Ctrl+D (device.copy, .cut, .paste, .duplicate; an in-process clipboard)
//   off the path   (TX.free-rack, TX.all-free) the blocks off the main path are in the free-device rack over the list:
//                  drag a title bar onto the rack to take a block off the path, a block of the rack onto the list to
//                  splice it in
//
// Every panel's target is the document (panel::makeDocPanelTarget): a control gesture (drag, a wheel run, type-in, reset)
// is one store gesture = one undo step of Param changes (the playback link writes params; no compile); a setting is a
// SetDeviceSetting (one step; that track's unit recompiles); the activator is SetDeviceActive. Changes from elsewhere
// (undo, another view) repaint the panels. GU.13: every panel's controls — a leaf's, a group's, a rack's macros —
// behave alike: right-click Show Automation / Knob Curve, the automation LED, the live modulation ring, the cable drop,
// map mode's tint, the wheel and type-in.
//
// The view follows ViewContext::selectedTrack() (else the clip in the clip view's track) and the context's device
// library (ViewContext::setDeviceLibrary). UI thread only.

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "pq/document/devices.h"
#include "pq/document/model.h"
#include "pq/document/racks.h"
#include "pq/ui/overlay.h"
#include "pq/ui/widget.h"
#include "pq/views/panel/block_frame.h"
#include "pq/views/view_context.h"

namespace pq::views {

class Shell;
class VoiceTapReader;
namespace project_patch {
class ProjectPatchView;
}

class DeviceChainView : public ui::Widget {
public:
  explicit DeviceChainView(ViewContext& ctx);
  ~DeviceChainView() override;

  // Rebuilds every panel.
  void rebuild();

  // The track whose chain is shown (invalid: none) and the selected devices.
  doc::TrackId track() const noexcept { return track_; }
  std::span<const doc::DeviceId> selection() const noexcept { return selection_; }
  void select(std::span<const doc::DeviceId> devices);

  // The edits the keys, menus and drags run (each one undo step; false when there was nothing to do).
  bool addDevice(const doc::DeviceInfo& info);  // after the selected device, else at the end
  bool deleteSelected();
  bool copySelected();
  bool cutSelected();
  bool paste();  // after the selected device, else at the end
  bool duplicateSelected();
  bool toggleSelectedActive();
  bool moveDevice(doc::DeviceId device, uint32_t index);  // index in the chain after removal
  // T5.x-one-circuit: the device's context menu "Open in Circuit View": the project patch view with the device's band
  // opened, framed on the device (ViewContext::openProjectCircuit).
  bool openInCircuitView(doc::DeviceId device);
  // CI.1 (CircuitMode::DeviceStrip, pq/views/project_patch/inline_circuit.h): group `device`'s frame shows the group's
  // circuit (an embedded ProjectPatchView scoped to it) right of its panel, or under it across the Device view's width
  // when a wide circuit reads larger there; as tall as the circuit asks up to kCircuitMaxH; the Device view grows for it (a height the user set comes back when the last one shown closes). Several
  // can be open; an open one stays open while another track is shown (session state). False: no frame of a group (a rack's
  // frame, a leaf) shows it.
  static constexpr float kCircuitMinW = 360.0f, kCircuitMaxW = 1600.0f, kCircuitMinH = 260.0f, kCircuitMaxH = 460.0f;
  static constexpr float kCircuitUnderMinH = 160.0f, kCircuitUnderMaxH = 300.0f;  // under the panel
  bool setCircuitOpen(doc::DeviceId device, bool open);
  bool circuitOpen(doc::DeviceId device) const noexcept;
  void closeCircuits();
  bool circuitShown() const noexcept;  // a frame shown now has its circuit open
  project_patch::ProjectPatchView* circuitOf(doc::DeviceId device) const noexcept;  // null: not open or not shown
  // T4.8: Ctrl+G — the selected devices (of one list) into a new rack (pq/document/edit_ops.h groupDevices).
  bool groupSelected();
  // ---- T5.11: the user library (pq/views/browser/library_load.h) ---------------------------------------------------
  // The device's context menu: "Save Preset" (the browser then renames it inline), "Save as Default Preset" (a new
  // device of its kind starts from it). "Hot-Swap Presets…" and a click on the title bar's preset slot put the browser in
  // hot-swap mode for the device. Presets and built-in items dragged from the browser (or Explorer) onto the chain load
  // after the selected device (one undo step each).
  bool savePreset(doc::DeviceId device, bool asDefault);
  bool hotSwap(doc::DeviceId device);
  ui::DropFeedback dragOver(const ui::DragPayload& p, ui::Vec2 pos, ui::Mods mods) override;
  ui::DropEffect drop(const ui::DragPayload& p, ui::Vec2 pos, ui::Mods mods) override;
  // T4.17: Ctrl+Shift+G: the selected rack (one chain) becomes its devices in place; Ctrl+R: renames the selected device
  // in its title bar (Enter: one undo step). False when there is nothing to do (the reason in the status line).
  bool ungroupSelected();
  bool renameSelected();
  // M4 review UI item 6 (Create menu): an empty Instrument / Audio Effect Rack after the selected device, else at the end.
  bool addRack(bool instrument);
  // AP.2 (Create > Insert Arpeggiator): a note device of `type` onto the shown MIDI track's notes link, after the note
  // effects there and before the instrument (pq/document/note_devices.h). One undo step.
  bool addNoteDevice(std::string_view type);
  // ---- T4.16c: keyboard (Live's Device view; docs/HOTKEYS.md) -------------------------------------------------------
  // Left / Right (device.selectPrev / Next): the neighbouring device in display order — a rack, then the devices of the
  // chain it shows, then what follows the rack — so the arrows walk into and out of rack chains; nothing selected: the
  // first / last. Shift (device.extendPrev / Next): adds the neighbour in the lead device's own list to the selection (or
  // steps back out of it), the devices Ctrl+G groups. Home / End: the first / last device of the selected device's list
  // (else the track's chain). Ctrl+Left / Right (device.moveLeft / Right): moves the one selected device a step along its
  // list (one undo step; the instrument stays first). Up / Down (device.chainUp / Down): the selected rack, or the rack
  // around the selected device, shows its previous / next chain. The selection is scrolled into view.
  bool selectNeighbour(int32_t dir, bool extend);
  bool selectEnd(bool last);
  bool moveSelected(int32_t dir);
  bool showNeighbourChain(int32_t dir);
  std::vector<doc::DeviceId> shownOrder() const;  // every device shown, in display order
  void revealDevice(doc::DeviceId device);        // scrolls the chain so the device's frame is in view
  // ---- T4.8: racks (rack_frame.cpp) --------------------------------------------------------------------------------
  // The chain a rack's frame shows (invalid: none; its first chain by default) and showing another one.
  doc::ChainId shownChain(doc::DeviceId rack) const;
  void showChain(doc::DeviceId rack, doc::ChainId chain);
  // Macro map mode (Live's Map): on for `rack` (invalid: off). While on, a click on one of the rack's macros picks it;
  // then a click on a knob of a device inside the rack (or on the rack's chain selector) maps it to that macro (or
  // unmaps it when it already is), one undo step each.
  void setMapMode(doc::DeviceId rack);
  doc::DeviceId mapRack() const noexcept;
  int32_t mapMacro() const noexcept;
  void pickMacro(int32_t macro);
  // Map mode: maps `device`.`param` to the picked macro (as the overlay's click does).
  bool mapPicked(doc::DeviceId device, std::string_view param);
  // The zone editor of a rack: shown (with the Key / Velocity / Chain tab) or hidden.
  void showZones(doc::DeviceId rack, std::optional<doc::ZoneKind> tab);
  std::optional<doc::ZoneKind> zonesShown(doc::DeviceId rack) const;
  bool onKey(const ui::KeyEvent& e) override;

  // The device menu (the + slot, a right-click on empty space): the catalog's instruments and audio effects, TMM.10:
  // the Meta Modules (a chain meta device: its panel is its face).
  std::vector<ui::MenuItem> deviceMenu();
  // TMM.10: the voice reader of a chain meta device's face ((device, path); "" = the device itself), or null (no
  // dots). The app binds the playback link's voice taps; set before the panels are built (rebuild() after a change).
  std::function<VoiceTapReader*(doc::DeviceId device, std::string_view path)> faceVoices;
  // TMM.10: a face's reader may have become live (a note while nothing animated): the faces shown poll again.
  void wakeFaces();
  // OP.2: only arms the faces' readout polls that are not running (panel::PanelHost::wakeVoices): no repaint. What the
  // app calls after a presented frame while voice taps have unread records.
  void wakeVoices();
  // A device's frame and a leaf's (or a rack's) framed panel (tests).
  ui::Widget* frameOf(doc::DeviceId device) const noexcept;
  panel::BlockFrame* panelOf(doc::DeviceId device) const noexcept;
  // VP.7: a plugin device's "+" (the exposed-params picker, pq/views/device_chain/plugin_param_picker.h) in its frame's
  // title bar, device px (empty: none shown).
  ui::IRect exposeButtonOf(doc::DeviceId device) const noexcept;
  // GU.13: the device-px rect of the control of `device`.`param` shown now — on a leaf's panel, a group's panel (a
  // member's control), a rack's macro panel ("macro<k>" of the rack) — and the panel host it is on; nullopt / null: not
  // shown.
  std::optional<ui::IRect> controlRect(doc::DeviceId device, std::string_view param) const;
  panel::PanelHost* controlHost(doc::DeviceId device, std::string_view param) const;
  ui::Widget* addSlot() const noexcept { return addSlot_; }

  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onTimer(uint32_t id) override;
  void onFrame(double now) override;  // TMM.13-fix2 (H1): drops the frames the last sync replaced

  // ---- T4.7: cross-device wiring (pq/views/device_chain/wiring.h) --------------------------------------------------
  // A jack press (Down) and the pointer events of the drag that follows (Move, Up); installWiring sets it.
  std::function<void(doc::DeviceId device, std::string_view port, const ui::PointerEvent& e)> onJack;
  // BR.J: the free rack's pins moved without a layout (its canvas's onPinsMoved: a rebuilt scene, a pan, an orbiting
  // port's slide): the cable ends there (sourceEnd / targetEnd) moved with them. installWiring sets it.
  std::function<void()> onRackPinsMoved;
  struct ParamControl {
    doc::DeviceId device;
    std::string param;
    ui::IRect rect;  // device px
  };
  // The controls a cable can be dropped on now: the knobs and boxes of real (not bool) params, visible in the chain.
  std::vector<ParamControl> paramControls() const;
  // Device px: a device's jack centre / the top centre of the control bound to one of its params. nullopt: the device
  // is not in the shown chain. `docked` false: it is, but the point is scrolled away or its control is hidden (a
  // folded panel, another tab): the nearest point of its frame inside the chain's viewport.
  std::optional<ui::Vec2> jackPoint(doc::DeviceId device, std::string_view port, bool* docked = nullptr) const;
  std::optional<ui::Vec2> paramPoint(doc::DeviceId device, std::string_view param, bool* docked = nullptr) const;
  // TX.groups: a group member's cable end on its group's panel (outputs: the title bar's left end; params: its right
  // end), or nullopt (not a member, or its group not shown). Never docked.
  std::optional<ui::Vec2> groupPoint(doc::DeviceId device, bool output, bool* docked = nullptr) const;

  // ---- TX.free-rack (SPEC §15 2026-11-01 "resize, groups, and the free-device rack") -------------------------------
  // The free-device rack: a collapsible panel over the chain (its tab: "Free devices · N", a + that adds one) whose
  // body is the circuit of the shown track's free devices (project_patch::ProjectPatchView(ctx, FreeRack): zoom, pan,
  // wire, faces and panels edited in place, S-resize, Delete), the same set as the circuit's free row. Free devices are
  // not frames of the chain. Expanding it grows the detail area by the rack's height (onRackHeight: the shell's
  // splitter, so the arrangement moves up and the chain keeps its height); its bottom edge drags its height. Both are
  // remembered in the view prefs. A chain device's title bar dragged onto the rack takes it out of the chain; a block of
  // the rack dragged onto the chain puts it in there; a wire dragged out of the rack lands on the chain's knobs and
  // inputs (the cable layer takes the drag over). Each edit one undo step.
  static constexpr float kRackTabH = 20.0f, kRackHandleH = 5.0f;
  static constexpr float kRackMinH = 80.0f, kRackMaxH = 640.0f;
  bool freeRackOpen() const noexcept;
  void setFreeRackOpen(bool open);
  float freeRackHeight() const noexcept;  // the canvas's height (logical px) while open
  // The rack's canvas (null: no track shown) and its whole rect (tab included; device px).
  project_patch::ProjectPatchView* freeRackView() const noexcept;
  ui::IRect freeRackRect() const noexcept;
  // The detail area grows (+) or shrinks (−) by this many logical px (installDeviceChain: the shell's splitter).
  std::function<void(float logicalPx)> onRackHeight;
  // Adds a free device of `patch` to the shown track (opens the rack; one undo step).
  bool addFreeDevice(const std::string& patch);
  // TX.all-free: the main-path slot right after the last selected device of the list, else `otherwise`.
  uint32_t slotAfterSelection(uint32_t otherwise) const;
  bool takeIntoRack(doc::DeviceId device);
  // GU.9: one of the shown track's racks' chains, macros or selector (racks.h): their wires are the rack frame's.
  bool heldByRack(doc::DeviceId device) const;  // TX.all-free: a listed device off the main path (one undo step)
  // The document the chain last synced to (heldByRack and the frames follow it; SW.P1: the cable layer's plan key).
  const doc::Snapshot& syncedFrom() const noexcept;
  // BR25.E (ViewContext::showFreeBlock): the rack opened with free block `device` selected in it; false, nothing changed: it is not in
  // the rack, or this view is not on screen.
  bool showFreeBlock(doc::DeviceId device);
  // A free device into the chain before the frame at `slot` (frames.size(): at the end; one undo step). BR25.E: one the sound there
  // would not come out of again stays in the rack, and the status line says what to do with it (doc::ops::dropOnPath).
  bool putIntoChainAt(doc::DeviceId device, uint32_t slot);
  // The slot of the chain a device dropped at device point `pos` lands in (nullopt: not over the chain).
  std::optional<uint32_t> chainSlotAt(ui::Vec2 pos) const;

  // ---- TX.free-rack: the cables of the signal path -------------------------------------------------------------------
  // A cable's end in the Device view: where it is (device px), whether it is on its port (else clamped to an edge or at a
  // panel's title), and which way the cable leaves it: Up (a jack, a knob: from above), Right (an output socket on a
  // frame's right edge, a rack block's output pin), Left (an input socket on a frame's left edge, a rack block's input).
  enum class EndDir : uint8_t { Up, Right, Left, Down };  // Down: the collapsed rack's tab (cables drop from it)
  struct CableEnd {
    ui::Vec2 at{0.0f, 0.0f};
    bool docked = false;
    EndDir dir = EndDir::Up;
  };
  // A device's output `port` (an export's jack, an out's socket; a free device's pin in the rack) / its param or input
  // `port` (a knob; an input socket; in the rack its pin) as a cable end. nullopt: not shown here.
  std::optional<CableEnd> sourceEnd(doc::DeviceId device, std::string_view port) const;
  std::optional<CableEnd> targetEnd(doc::DeviceId device, std::string_view port) const;
  // The shown track's note source (a MIDI track): the left end of the chain, at the signal row.
  std::optional<CableEnd> notesEnd() const;
  // Whether `port` is an input of the device (not a param): its wires end on an input socket.
  bool isInput(doc::DeviceId device, std::string_view port) const;
  // Whether the device is drawn in the free-device rack (a free device of the shown track that is not a member of a
  // group in the chain: those are inside their group's panel).
  bool inFreeRack(doc::DeviceId device) const;
  // The chain's own signal path, link by link (doc::chainStages: active devices in order; free devices take no part, a
  // switched-off one is passed by): what reaches each device's chain input from the previous one (or the note source).
  struct ChainLink {
    doc::DeviceId from;  // invalid: the track's note source
    doc::DeviceId to;
    std::string input;   // the input it enters by
    uint8_t rate = 1;    // 1 audio, 2 per voice (notes or voices)
    CableEnd a, b;
  };
  std::vector<ChainLink> chainLinks() const;
  // The input sockets a cable can be dropped on now (every non-const input of the frames shown), device px.
  struct InputSocket {
    doc::DeviceId device;
    std::string input;
    ui::IRect rect;
  };
  std::vector<InputSocket> inputSockets() const;
  ui::IRect chainViewport() const noexcept;  // the chain's visible area
  void scrollChainBy(int32_t dx);
  ui::ScrollView& chainScroll() const noexcept;  // BR.I: (tests) its scroll position

  // ---- BR.I: panels at 1:1; the Device view's height -----------------------------------------------------------------
  // Every panel draws at 1:1 (none is fitted to the view's height). The chain is as tall as its tallest frame (a leaf's
  // panel, a group's panel, a rack's macros and chain; a group's mini circuit fits the height it gets: Q?-BR.I-a) and
  // scrolls vertically when the view is shorter: the wheel over the chain (where no control or canvas takes it; Shift+wheel: sideways, as before) and the
  // scrollbar at its right edge. The signal row (sockets, chain links) runs along the bottom of the visible part.
  // Auto height (ViewPrefs::deviceViewHeight 0): when the Device view is shown or the height the chain needs changes, right
  // after that layout pass onFitHeight is asked to grow (+) or shrink (−) the detail area by this many logical px so the chain is
  // as tall as it needs (installDeviceChain: the shell's body splitter, within kDetailHeight … half the body's height).
  // Dragging the body splitter sets the user's height (kept in the view prefs; no auto height after); a double-click
  // on it goes back to auto.
  float neededChainHeight() const;  // logical px (the padding included; 0: no frames)
  std::function<void(float logicalPx)> onFitHeight;
  void requestFit(bool force);
  std::function<void()> onRestoreHeight;  // CI.1: the user's own height again (the last open circuit closed)
  void fitHeight();  // now (the frame after a request does it)
  // The knobs' modulation rings: static ranges from the document's wires, live sweeps from the context's
  // ModulationSource (polled at 30 Hz only while it is live and a modulated knob is shown).
  void refreshRings();
  // SW.6: the rings from the targets refreshRings found (the sweeps, the knobs' positions): a poll, a param-only edit.
  void applyRings();
  bool ringsPolling() const noexcept;
  bool ringsWanted() const;  // AQ.6: whether the poll should run now
  // Reads the sweeps once and updates the rings (the 30 Hz timer's work; tests and scenes call it directly).
  void pollRings();
  // T4.18: automated params (Live): their knobs show the envelope's value at the playhead (moving with it while the
  // transport plays: a 30 Hz timer, on only then) and an LED (red; grey while overridden by hand, which also leaves the
  // knob at its own value). refreshAutomation re-reads which params are automated (document / override changes);
  // applyAutomation moves the knobs (the timer's work; tests call it directly).
  void refreshAutomation();
  void applyAutomation();
  bool automationPolling() const noexcept;
  // The LEDs of a device's frame: (param, grey: overridden or macro-mapped); empty: none or no such frame. Tests.
  std::vector<std::pair<std::string, bool>> automationMarks(doc::DeviceId device) const;

  // M4 review M9: rack frames show their chain's devices inline down to this many nested racks; a deeper rack shows its
  // strip, macros and chain list but not its chain's devices, so the widget tree stays shallow however deep racks nest.
  static constexpr uint32_t kMaxNestedRackFrames = 24;

  struct Impl;

private:
  friend struct Impl;
  void onStore(const doc::StoreEvent& e);
  void follow();  // the track to show changed?
  doc::TrackId wantedTrack() const;
  void sync(bool force);  // frames ↔ the shown track's chain
  // TX.free-rack: where a free device's cables meet the collapsed rack's tab (spread along it in list order).
  ui::Vec2 tabPoint(doc::DeviceId device) const;

  ViewContext& ctx_;
  std::unique_ptr<Impl> impl_;
  ViewContext::Subscription sub_, observer_;
  doc::TrackId track_;
  std::vector<doc::DeviceId> selection_;
  // AQ.7: the blocks the selected frames stand for (a rack's frame: its chains, macros and selector), in display order.
  std::vector<doc::DeviceId> selectedBlocks() const;
  ui::Widget* addSlot_ = nullptr;
};

// Installs the Device view into ShellSlot::DeviceDetail and its view actions (device.*).
DeviceChainView& installDeviceChain(Shell& shell);
DeviceChainView* findDeviceChain(Shell& shell) noexcept;  // (null while it is shelved)
// SV.1: instead of it while the Device view is shelved: the bottom panel's height, Create > Insert … (shelved.cpp).
void installWithoutDeviceView(Shell& shell);

}  // namespace pq::views
