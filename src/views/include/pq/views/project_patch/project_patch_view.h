#pragma once

// The project patch view (T4.13, SPEC §15 2026-10-24): a view mode of the arrangement (View > Arrangement / Project
// Patch, Ctrl+W) that shows the whole project as one editable circuit — the model is pq/views/project_patch/
// project_patch.h (the lowered ProjectGraph read back onto the document), drawn on T4.2's CircuitCanvas (levels of
// detail, symbol tiles, the cached far-level chunks), edited through the same document commands as the Ableton view.
//
//   bands      one per track in lane order, tinted in the track colour, its name in the title strip; a group is a
//              container around its members; every band's output is its MIXER (TX.mixer-look: a face in the meta
//              faces' family — header with the track colour and M / S, pan knob, volume fader on Live's law with the
//              level meter over it, a row per send; double-click its frame for longer send faders with their levels) at
//              the band's top right; drag its frame to put it anywhere in its band (view state; its menu's Mixer to
//              Top Right, or Reset Layout, puts it back).
//   lanes      (TL.1, SPEC §15 2026-11-08 "track lanes in the circuit view") every band ENDS IN ITS TRACK'S LANE, inside
//              the band (its colour, its title strip above): the arrangement's lane — clips (colours, names, MIDI notes,
//              audio waveforms from the overview cache), bar and beat lines, the playhead — across the band's width; all
//              lanes span one x range under ONE TIME RULER pinned to the top of the view (the arrangement's Ruler: click
//              locates, the loop brace and locators drag, a vertical drag zooms). The time window is the arrangement's
//              (ViewContext::timeWindow): the same range in both views, each on its own width; zooming / scrolling either
//              moves both. Over a lane or the ruler: Ctrl+wheel zooms time about the pointer, Shift+wheel (or a sideways
//              wheel) scrolls it; the plain wheel pans the canvas. Drag a lane's bottom edge to resize it (view state);
//              a band's fold triangle (or its menu) collapses its circuit, leaving its title strip and lane (Fold All:
//              the view reads as the arrangement). A lane is an editing surface of its track run by the arrangement's
//              own editor and automation (see "lane editing" below): a click on empty lane space sets the insert marker
//              and, stopped, the start marker and the playhead (Space plays from there); select time, Ctrl+Shift+M / the
//              menu make a MIDI clip, clips move / copy / trim / delete / duplicate, audio handles, automation mode (A)
//              draws breakpoints over the clips, Z / X / + / − zoom (the arrangement's chords); double-click a clip opens
//              its editor (a MIDI clip's piano roll, an audio clip's Clip View). Group / return / master lanes have no
//              clip row (their automation: TL.2).
//   sub-lanes  (TL.2) under every lane, its track's automation lanes as the arrangement shows them (one state): the
//              band's toggle after the fold triangle shows / hides them, a press on a control in the band (a face's,
//              a panel's, a value block, the mixer's volume / pan / sends) adds its parameter's, a bottom edge resizes one;
//              the arrangement's ArrangementAutomation draws and edits their envelopes (subLanes(), below).
//   lane cables (TL.1) every cable from a track's own signal leaves its lane's TOP EDGE at its own x, saved on the wire
//              (doc::Wire::tap; default: TL.7 the lane's left end). Drag a cable's lane end along the edge to move it
//              (one undo step); drag up from anywhere else on the top edge to start a new cable from there — a MIDI
//              lane's port chips at the edge's left end (notes, Hz, gate, vel) start a cable of that output (the old Notes
//              node's outputs), the rest of the edge the notes (an audio lane: its audio).
//   one view   (T5.x-one-circuit, SPEC §15 2026-10-31: the whole project is one circuit) every "Open in Circuit View"
//              comes here (ViewContext::openProjectCircuit: openCircuit): the device's band opened, framed on the
//              device and focused; zooming out shows the other bands, groups with their chains, returns, the master
//              chain and Out. (GU.11: there is no Device level: a group opens in place, a leaf has no inside.)
//   zoom       Ctrl+wheel / = / − / F (fit), the wheel pans, middle or Alt drag pans (the canvas's). Semantic zoom:
//              zoomed out, boxes and the bands' names; in, symbols, then titles and pin labels; double-click a band's
//              empty space (or its name) to OPEN the band (T5.x-circuit-chain): zoomed onto it with its groups opened
//              as their capsules; Esc / F back to the whole project (they close again).
//   panels     (GU.3, GU.11) a closed group is drawn as its panel (pq/views/panel/group_panel_face.h), edited in place;
//              a native engine as its face, an atom block as its symbol, a value block as a small knob. Only a group
//              opens (its capsule); a leaf has no inside.
//   edits      (each one undo step, shown at once in the arrangement, mixer and Device view: one document)
//                wire        drag a device's export pin (right side) onto a device → its params (a menu), or onto a
//                            param pin or a face's / panel's control: T4.7's modulation wire (ops::connectWire).
//                            TX.mod-all: a wire into a face's or panel's param ends on its control (no pin); TX.cables:
//                            as a cable hanging straight onto the knob or handle where it is now (project_patch.h
//                            Port::anchored, Face::controlAnchor)
//                re-route    drag a mixer's `out` pin onto a group's or the master's Σ (SetTrackOutput), onto a return's
//                            Σ (its send to 0 dB); drag a send pin onto its return's Σ (send to 0 dB)
//                devices     right-click a band → Add Device ▸ (the device menu), Delete removes the selected blocks,
//                            dragging a block along its band or onto another band moves it (ops::moveDevice; the chain
//                            rule holds), `0` toggles their activators
//                mixer       click M / S on a mixer (mute = the activator, solo exclusive, Ctrl additive); drag its
//                            volume fader and send faders sideways, its pan knob up / down (Shift: fine; double-click:
//                            0 dB / centre) (store gestures; TX.mixer-look: the face's controls)
//                delete      Delete on a selected wire: a modulation wire is removed, a send goes to −∞, a route becomes
//                            Sends Only
//              Ctrl+drag a block or a band's title nudges it (view state, saved with the project, not undoable; the
//              band menu's Reset Layout clears them).
//   node menu  (TX.node-menu, SPEC §15 2026-11-02 "cables and the node menu"; pq/views/circuit/node_menu.h) Tab opens the
//              node menu at the pointer; the chosen node SPAWNS THERE: on the band, opened group capsule or free rack
//              under the pointer (else the nearest band) as a free block (atoms and typed specs as a free device of that
//              one node; a stock instrument or a rack goes into the chain: the instrument first, a rack where the pointer
//              is along the chain). A block in the way and the new one push each other apart (a short physics animation,
//              nudges: view state), and the band grows to hold blocks at or past its edge. Each placement is one undo step.
//                cable → menu   a cable from an output released on empty space opens the menu, nodes with an input
//                               first; the node arrives wired from that output into its MAIN input (its first signal
//                               input; none: not wired). Hold W and drag out of a param pin or a face's / panel's control:
//                               a BACKWARDS cable (kBackWireKey) — dropped on an output pin it wires that output into the
//                               param, on empty space the menu offers sources first and wires the new node's MAIN output
//                               (its first) into the param.
//                cable → cable  BR.AB / BR.AC: a cable from an output released ON a cable (along it, not on a jack or a
//                               block) puts a VCA (× 1) into that cable there and wires the released cable into the
//                               VCA's In too: the two signals sum (insertVcaMerge); the cable is shown selected while
//                               the drag is over it.
//                over a cable   Z inserts a VCA at 1 (meta:vca, its default: x1) between the cable's ends; Tab opens the
//                               menu and inserts the chosen node there (a chain cable: as a device of the chain at that
//                               place; a wire: the wire becomes source → main in, main out → target; a node without an
//                               input or output connects only what it has). Notes, routes and sends are not cut.
//                               bug-wire-cut: X CUTS the cable (any document wire): its two halves hang on the pointer —
//                               a click on an input / control plugs the half from the old output there, on an output the
//                               half into the old input; empty canvas lets go, Esc restores (ProjectCanvas::startCut).
//                over a port    bug-wire-cut: Z over an input (a pin, a control, a mixer's input) with cables into it:
//                               one VCA takes them all and feeds the port (insertVcaAtPort); without cables, nothing.
//                into the path  CD.1 (user 2026-12-22, "drag onto a block"; series_drop.cpp): blocks put down in the
//                               signal path are wired into it. A dragged block (a selection goes as one: by the one input
//                               and the one output its blocks have together) dropped ON A BLOCK goes before it (its left
//                               half) or after it (its right half) and takes over every cable on that side (a mixer: before
//                               it); dropped on a cable, into that cable; within kNearPx of ONE cable (the block held), into that one (two:
//                               nothing — which one is not said). The cable, or the block's half, lights up while the drag is
//                               over it: nothing lit, nothing rewired. Where it was the path closes, in a group too; it goes
//                               into the group and onto the track that hold the place. The row makes room: its blocks
//                               slide by what is missing, and close the space it left (a cable drop that is on neither of
//                               the cable's ends stays exactly where it is dropped). One undo step, the places with it.
//                               Not wired: a block without a main input or output (an LFO), an oscillator where a signal's
//                               cable would be cut for it (doc::ops::placeInSeries says what goes where), a block already in
//                               the path beside a cable it was next to when the drag began. Ctrl+drag (Ctrl held at the drop)
//                               only moves. Shift+drag: the pressed block alone, whatever is selected. A block from Tab, and
//                               pasted blocks, go in by the same rules where they are put (near: to the pointer, not to a big panel's corner; the pointer off the canvas: loose; a duplicate: after its original
//                               when that has one output cable).
//                Delete         (BR21.D) deletes the selected blocks HEALED (dissolveDevices): each goes, and what fed its
//                               main input is wired to what its main output fed (a chain device: the chain closes up).
//                Ctrl+Delete    (BR21.D) deletes the selection plainly: the blocks' cables go with them.
//                Ctrl-release   a cable released with Ctrl held connects and keeps a new cable from the same source on the
//                               pointer (no button held): each click wires one more target (Ctrl+click keeps going, a plain
//                               click ends, Esc drops it).
//   cables     (TX.cables) every connection between blocks (notes, chain, modulation and free wires, a group's terminals)
//              is a hanging cable from port to port drawn over the blocks — a glossy tube with a shadow and plugs, coloured
//              by its signal — simulated: it sways when a block moves (a dragged block carries it) and settles; it glows
//              with its signal while the transport plays (a param's modulation sweep, an audio / note path's track
//              level), with light flowing along it. Routes, sends and a mixer's output stay orthogonal traces.
//   resize     (TX.resize) hold S over a device block (a meta face, a panel, a plain block; not an opened one): the
//              cursor shows ⤡ and a drag scales the block uniformly, its top-left kept, its bottom-right corner
//              following the pointer (0.05× … 3×, a detent at 1×; Shift: steps of 25 %); a face or panel and everything
//              on it (controls, text, sockets, the cable ends on its knobs) in proportion, interactive and laid out at
//              that size (a plain block: its box and pin rows; its labels keep the UI font, as at any zoom). Neighbours make
//              room (the layout re-runs per change: blocks after it move right, the band's spine moves down to its
//              main pin, the band grows). Esc cancels the drag. S + double-click or the block menu's Reset Size: its own
//              size. View state like a nudge (saved, not undoable). S does nothing else in this view; while a text
//              field (a face's or panel's type-in) has the focus, S types.
//   drag       (TX.block-drag, the user 2026-11-03) a block dragged (a selection of blocks with it when it is selected; an
//              opened capsule with its contents; a band by its title) is the block itself at the pointer every frame —
//              its panel / face, its cables plugged into its real ports, drawn over the rest (CircuitCanvas::setNodeDrag;
//              no re-layout while it moves). (TX.drag-grow, the user 2026-11-08: "so you can see exactly how it shifts
//              the space") While it moves, the band and the opened capsules it will be in after the drop grow (or
//              shrink back) live to hold it, exactly as the drop's layout will: a capsule's frame and its In / Out
//              terminals, the band's strip, the bands under it shifting down with everything on them, the group
//              containers (ProjectCanvas "TX.drag-grow": computed from the dragged rects, no re-layout; the shifted
//              nodes drawn by CircuitCanvas::setNodeShift). The drop is the edit (a nudge, one re-layout; onto another
//              band: one undo step) and lands on what was shown; Esc puts everything back. Blocks never overlap: after
//              any move, drop, spawn, resize or layout change, overlapping blocks push each other apart (the one just
//              dropped gives way most) and glide until each has its space with a small gap; bands and capsules grow to
//              hold them; then no frames (see "Push-apart" below; the push is not previewed during the drag). A block
//              shrunk below CircuitCanvas::kFaceMiniatureScale is a miniature (no controls: a press grabs it) while drawn that small.
//   groups     (TX.groups; doc model.h "Groups") select devices (or meta modules, free devices) of one band and press
//              Ctrl+G: they become a group — one capsule in the chain where they were, its contents placed freely inside
//              between its In and Out terminals, the series kept as wires (so it sounds the same); Ctrl+Shift+G (or the
//              block menu's Ungroup) is the exact inverse. Inside a capsule everything is edited as anywhere else (wires,
//              faces, panels, S-resize, Delete, nudges by dragging a block); a block dragged out of the capsule leaves
//              the group, a free block dropped into one joins it. Double-click the capsule's title strip to close it (a
//              block with a miniature of its contents), its menu's Open Group opens it again (no double-click: a group
//              is not opened by accident; view state of this session). Delete on a selected group deletes it with its contents. The Device view shows the group
//              as one device whose panel is this canvas, scoped to the group (ProjectPatchView(ctx, group)).
//   morph      toggling animates between the views (kMorphSeconds): each lane keeps its vertical position and unfolds
//              into its band, its clips move into the band's lane, and back.
//   readouts   resting on a wire shows what is known of its signal: a route / send the source track's meter level
//              (MeterSource), a modulation wire its target's live sweep (ModulationSource); chain wires their kind.
//   automated  (TL.6, the user 2026-11-09: "knobs that are automated should be shown turning of their own accord") every
//              control whose param has an automation lane shows the envelope at the playhead and moves by itself while
//              the transport plays (and when the playhead is located while stopped), as in the Device view (T4.18; one
//              mechanism: pq/views/arrangement/automation_follow.h): meta faces' controls, panel controls of closed
//              groups and embedded panels (native engine sections too), value blocks, the mixer face's volume / pan /
//              sends. Grabbed by hand it overrides (ViewContext::automationOverridden: its own value until Re-enable);
//              a macro-mapped param is left to its macro. A 30 Hz timer runs only while such a control is shown and the
//              transport plays; each tick repaints only the controls that moved (a meta face: the face).
//
// CPU: idle = no frames, no timers. The model, lowering and scene are rebuilt only while shown, after a document change
// that can change them (structural, names, colours, a send turned on / off); a mixer drag or a clip edit only repaints.
// A time zoom or scroll (the shared window) repaints the lanes' rects and the ruler only (the lanes keep their width); a
// lane resize or a fold re-lays out (model + scene, the lowering kept). While playing, a timer wakes when the playhead has
// moved about one device px in the lanes and damages the old and new playhead columns of the visible lanes only. The
// lanes' MIDI notes come from the arrangement's clip previews (one cache for both views), audio from the waveform overviews.
// Painting is the canvas's (tiles; the whole project at a far zoom is ≈ 2 quads per 256-px chunk) plus one pass over
// the visible bands. UI thread only.

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <unordered_map>
#include <span>
#include <string>
#include <vector>

#include "pq/core/result.h"
#include "pq/core/time.h"
#include "pq/document/wire_types.h"
#include "pq/document/commands.h"
#include "pq/document/edit_core.h"
#include "pq/document/series_place.h"
#include "pq/ui/overlay.h"
#include "pq/ui/widget.h"
#include "pq/views/arrangement/automation_follow.h"
#include "pq/views/circuit/circuit_canvas.h"
#include "pq/views/circuit/circuit_scene.h"
#include "pq/views/circuit/node_menu.h"
#include "pq/views/project_patch/device_cost.h"
#include "pq/views/project_patch/project_patch.h"
#include "pq/views/rename_field.h"
#include "pq/views/view_context.h"

namespace pq::ui {
class FacePainter;
}

namespace pq::views {

class Shell;
class MeterSource;
class PluginEditors;  // VP.6 (pq/views/plugin_editors.h)
struct ProbedFile;
class SamplePicker;  // BR.AF (pq/views/browser/sample_picker.h)
class ArrangementView;
namespace panel {
class PanelWindow;
}
namespace arrangement {
class EditSurface;
class Ruler;
}

namespace project_patch {

class LaneEditSurface;  // TX.lane-edit (src/project_patch/internal.h)

// The drawable scene of a project patch: model nodes become scene nodes in model order (an expanded device instead
// contributes its inner patch's nodes after them), model edges become scene wires in edge order (then the wires inside
// expanded devices and the connectors from their frames to their terminals).
struct InnerScene {
  doc::DeviceId device;
  std::shared_ptr<const circuit::CircuitScene> scene;  // the device patch's own scene (circuit::buildScene)
};
struct ProjectScene {
  std::shared_ptr<circuit::CircuitScene> scene;
  std::vector<uint32_t> sceneNode;   // per model node: its scene node (kNone: an expanded device)
  std::vector<uint32_t> modelNode;   // per scene node: the model node (inner nodes: their device's)
  std::vector<uint32_t> modelEdge;   // per scene wire: the model edge (kNone: inside an expanded device)
};
ProjectScene buildProjectScene(const ProjectPatch& patch, std::span<const InnerScene> inner = {});

class ProjectPatchView;
class Ground;  // IS.2 (ground.h)
class PathBar;  // IS.5 (path_bar.h)
class SpaceLayer;  // SS.1 (space_layer.h)
class SavedPlaces;  // IS.3: saved_places.h

// CD.1: a place in the signal path under a drop: a block's half or a mixer (`node`), or a cable (`edge`); model indices.
struct SeriesDrop {
  doc::ops::SeriesPlace at;
  uint32_t node = kNone, edge = kNone;
  bool valid() const noexcept { return node != kNone || edge != kNone; }
  friend bool operator==(const SeriesDrop&, const SeriesDrop&) = default;
};

// The canvas of the view: the circuit canvas plus the bands under the scene and the mixer / clip / readout layer over it,
// and the edit gestures.
class ProjectCanvas : public circuit::CircuitCanvas {
public:
  explicit ProjectCanvas(ProjectPatchView& view);
  ~ProjectCanvas() override;
  void damageReadout();  // BR.U: the hovered wire's readout repaints (its box as last painted)

  // ---- PL.1 (island_light.cpp): the tracks and groups that sound glow with their level, at every zoom -----------------------------
  void wakeLights();  // something may sound: the levels are read on the readout grid until all is silent (nothing while they are)
  // How bright the island of `band` is now: 0 silent, from kLightLeast on it sounds, its beats go up to 1.
  float lightOf(uint32_t band) const noexcept { return band < lightShown_.size() ? lightShown_[band] : 0.0f; }
  // PL.3: how bright it was `ago` seconds before `now` (up to kLightPast): what a line that left it then still carries. lightGoing: it
  // sounds, or lines that left it are still on their way.
  float lightBefore(uint32_t band, double now, float ago) const noexcept;
  bool lightGoing(uint32_t band) const noexcept { return lightOf(band) > 0.0f || (band < lightQuiet_.size() && lightQuiet_[band] < kLightPast * kLightRate); }
  static constexpr float kLightPast = 2.0f, kLightRate = 60.0f;  // seconds kept, steps a second
  bool lightsPolling() const noexcept { return lightTimer_ != 0; }
  static constexpr float kLightLeast = 0.25f;
  void paintLights(ui::PaintContext& ctx) override;
  void paint(ui::PaintContext& ctx) override;  // SS.1: far out among the other songs only the song's ground (space_layer.h); IS.9
  void onTimer(uint32_t id) override;
  using circuit::CircuitCanvas::faceDepthAt;  // MD.4: (tests) a face's range ring under a device point
  using circuit::CircuitCanvas::faceParamAt;
  using CircuitCanvas::panBy;
  bool panBegin(ui::Vec2 pos) override;  // BR.AJ
  void panBy(ui::Vec2 delta) override;
  bool onPointer(const ui::PointerEvent& e) override;
  bool holdsMoves() const noexcept override;  // a face's value drag; a gain or fade handle's in a band's lane
  bool onKey(const ui::KeyEvent& e) override;
  bool onKeyAtPointer(const ui::KeyEvent& e) override;  // BR22.A: Tab; IS.5: Esc
  void onCaptureLost() override;
  void onInteractionCancelled() override;
  // TX.lane-drop: files and browser items dropped onto a band's lane go the arrangement's one drop path
  // (arrangement::FileDrop on this view's lane surface: the same rules, ghosts and undo step as the arrangement's lanes).
  ui::DropFeedback dragOver(const ui::DragPayload& p, ui::Vec2 pos, ui::Mods mods) override;
  void dragLeave() override;
  ui::DropEffect drop(const ui::DragPayload& p, ui::Vec2 pos, ui::Mods mods) override;
  ui::InfoText info() const override;
  // T4.16c: what a press would do — M / S Pointer, the volume / pan / send bars ResizeEW, an output pin (wire)
  // Crosshair, a device block or a band's title Move, panning Move; while dragging: a wire Crosshair (NotAllowed where
  // the drop would be refused), a block Move (NotAllowed off the bands), a bar ResizeEW. Worked out on each move (the
  // same tests as a press), so cursorAt itself costs nothing.
  ui::Cursor cursorAt(ui::Vec2 pos) const override;
  // The status message a wire dropped at `pos` would be refused with (nullptr: it would be made, or nothing happens).
  const char* wireRefusal(ui::Vec2 pos) const;
  // BR21.D: the WARNING MARKS — the "!" drawn beside a port: a group's dead end (Port::deadEnd) or an input a note-less
  // In cable reaches (Port::notesRefused), in the warning colour; an input a refused cable ends on (Port::refused) and a
  // plugin that is not there (ViewContext::pluginProblem; plays wrong: the warning colour), in the error colour. IS.8d (warnings.cpp): at every zoom, further
  // out smaller (`small`: drawn as a shape). Each says its reason in a tooltip popped ABOVE it
  // while the pointer rests on it (no delay: OverlayLayer::showTooltipAbove), hidden when it leaves or on a press. The
  // marks' boxes (device px) are worked out by one function for the paint and the hover.
  struct WarnMark {
    enum class Kind : uint8_t { DeadEnd, NotesRefused, Refused, Plugin, PluginWarning };
    ui::IRect box;
    uint32_t node = 0, port = 0;
    bool input = true;
    Kind kind = Kind::DeadEnd;
    bool small = false;
  };
  void readWarnings();  // which blocks have one: the model is another, or a plugin was loaded
  void warnMarks(std::vector<WarnMark>& out, float us) const;
  // The reason of the mark under device point `pos` ("" none) and its box.
  std::string warnTextAt(ui::Vec2 pos, ui::IRect* box = nullptr) const;
  // (tests) the text of the warning tooltip shown now ("" none).
  const std::string& warnTipShown() const noexcept { return warnTip_; }
  // WI.3: whether the cable being drawn from an output, dropped at `pos` onto an input pin, a face's / panel's control or
  // a mixer, joins ends whose DECLARED types clash (doc::declaredWireClash; wireRefusal then refuses with its text).
  doc::WireClash typeClashAt(ui::Vec2 pos) const;

  // A pin of the scene nearest a device point (within 8 px; hidden pins included), and which side.
  struct PinHit {
    uint32_t node = kNone;  // model node
    uint32_t port = 0;
    bool input = false;
    bool valid() const noexcept { return node != kNone; }
  };
  PinHit pinAt(ui::Vec2 device) const;
  // bug-wire-cut: wireRefusal's rules for a cable from output pin `from` (a device's, a terminal's, a track source's)
  // onto model node `to` (`onPin`: onto its input pin `port`, else its body / a control), without the declared-type
  // check (doc::declaredWireClash, which connectEnds applies).
  const char* dropRefusal(const PinHit& from, uint32_t to, bool onPin, uint32_t port) const;
  // The model node under a device point (an expanded device's frame counts), kNone: none.
  uint32_t nodeAt(ui::Vec2 device) const;
  // BR.B: the block a cable dropped (or hovering) at a device point goes to: nodeAt, but an opened group's frame is the
  // space inside it, not a block (a drop there opens the node menu, as on the empty canvas; its sockets are pins).
  uint32_t wireDropAt(ui::Vec2 device) const;
  // BR22.C: the mixer a cable released at `device` goes into: over its face or its input jack (which stands out of the
  // face, where nodeAt finds nothing), or kNone.
  uint32_t mixerAt(ui::Vec2 device) const;
  // MX.11: the innermost group whose circuit area holds world point `w` while its inside is editable (project_patch.h
  // Node "CIRCUIT AREAS"), never `skip` or one inside it; kNone: none.
  uint32_t areaAt(graph::Point2 w, uint32_t skip = 0xFFFFFFFFu) const;
  // The band under a device point, kNone: none.
  uint32_t bandAt(ui::Vec2 device) const;
  // IS.3: the band what is placed at world point `w` goes to: the one whose ground it is, else the nearest (kNone: no band).
  uint32_t bandNear(graph::Point2 w) const;
  // World rect → device rect.
  ui::Rect deviceRect(float x, float y, float w, float h) const;

  // Lane (TX.lane-edit): a press in a lane went to the arrangement's editor / automation, whose drag runs. TL.1: LaneSize
  // (a lane's bottom edge dragged: its height), Tap (a lane cable's end slid along the lane's top edge).
  // TX.node-menu: BackWire (a backwards cable out of a param). CD.1: MaybeMoveAlone (a Shift-press on a block: a click adds
  // it to the selection, a drag moves it alone).
  // TX.orbit-ports: Port (an orbiting main port dragged along its block's edge: pinned there on release).
  // TX.mixer-look: MaybeMoveMixer / MoveMixer (a mixer pressed outside its controls, then dragged: placed where it is
  // dropped, ProjectPatchView::placeMixer); its controls are its face's (MixerFace: the canvas's face routing).
  // bug-wire-cut: Cut (a cable cut with X: its halves hang on the pointer, no button held).
  enum class Drag : uint8_t {
    None, Wire, MaybeMoveDevice, MoveDevice, Nudge, MaybeMoveMixer, MoveMixer, Resize, Lane, BackWire, MaybeMoveAlone, Port,
    LaneSize, Tap, LaneRuler, Stretch, Cut, MaybeRoute, Route, MoveTrack, MoveRow
  };
  // FD.5 / FD.10 / FD.11: the LANE TABS of a module on a lane cable (Node::maskLanes), drawn from the mid level on a
  // closed and on an opened block alike: the module sits on the FRONT PAGE of a stack (a plate a few px around its
  // block, two card edges behind it offset up-right, darker, with a soft shadow), and on the page's top edge a strip of
  // tabs — first ALL (the master page, selected while no lane is: its controls show and edit All, which moves every
  // lane), then one tab per lane in rows of eight (lanes 9–16 a row above, from lane 1's x). The selected tab is joined
  // to the page (its fill, no edge between); the others sit back (darker, lower, behind the cards). A lane tab shows on
  // / off (a filled dot; off: a dim ring on a dimmer tab) and "own values" (Node::laneOffsets: a pip). A click on a lane
  // tab shows that lane's page (ViewContext::laneTab: the module's controls show and edit that lane); a click on All, Esc
  // or a press on empty canvas: the master page. A double-click on a lane tab switches the lane on / off (one undo step;
  // the page as before the double-click). A right-click: Reset Lane / Copy Lane to All / Reset All Lanes (All: Reset All
  // Lanes). A page flip slides and fades the front page in (kPageFlipSeconds; frames only while it runs). FD.13: every
  // size of the strip, the stack and the Spread column is node units times the device scale, as the module's face (the
  // cell 22 px at 100 % zoom); BR.W: times the block's own scale too (laneScale: an S-resized block's page, tabs and
  // column keep their size against its face). BR.N: the tab row spans the module's page — All and the first row of lanes share its
  // width (a tab 12 … 44 node units wide, 22 tall), so the strip scales with the module at every zoom
  // and lane count; only a module too narrow for 12-unit tabs widens its page to them.
  // `lane`'s tab cell (device px; the layout; kAllTab: the All tab); false: no such tab.
  static constexpr uint32_t kLaneTabsPerRow = 8;
  static constexpr uint32_t kAllTab = 0xFFu;
  static constexpr double kPageFlipSeconds = 0.12;
  bool laneTabRect(uint32_t node, uint32_t lane, ui::Rect& out) const;
  // FD.13: the part of that cell that is drawn — what a press hits (a tab that sits back: from its sunk top to the cards
  // or the row under it; the selected one down to the page) — inside laneClip; false: none drawn.
  bool laneTabShownRect(uint32_t node, uint32_t lane, ui::Rect& out) const;
  // FD.13: `node`'s nominal cell (device px) at the zoom and (BR.W) the block's scale: the Spread column's (BR.N: tabs
  // fit the page).
  float laneTabCellPx(uint32_t node) const;
  // BR.W: the unit `node`'s lane decorations are drawn in: the device scale times the block's scale (Node::scale), so its
  // page, cards, tabs and Spread column keep their size against its face at every block size.
  float laneScale(uint32_t node) const;
  // The front page a module's tabs sit on (device px); false: none.
  bool lanePageRect(uint32_t node, ui::Rect& out) const;
  // FD.13: where module `node`'s lane decorations may be drawn (device px): within each opened capsule it sits in, under
  // the capsule's title strip (the stacks are drawn over the capsule's body, the title keeps its press); else the canvas.
  ui::Rect laneClip(uint32_t node) const;
  // FD.13: the module whose page stack (front page, cards) is drawn at `device` and takes a press there as the module's
  // own (a grab, a selection); kNone: none, or a block, a pin or a tab is drawn there instead.
  uint32_t lanePageAt(ui::Vec2 device) const;
  struct LaneTabHit {
    uint32_t node = graph::kNone, lane = 0;  // lane: kAllTab for All
    bool valid() const noexcept { return node != graph::kNone; }
  };
  // SW-A-06: a tab under a block, a face or a pin (drawn over it) is not hit: they take the press.
  LaneTabHit laneTabAt(ui::Vec2 device) const;
  // FD.12 (docs/plans/FD.md "FD.12"): the SPREAD COLUMN — a narrow column of cells hitched to the left edge of the
  // front page (the same cell size as the tabs), from its top down: SPREAD (the tool: ViewContext::laneSpreadTool — while
  // it is lit a drag on one of the module's knobs sets that control's range instead of its value), EVEN, RANDOM,
  // SCATTER (the shape: of the control last spread, else of the next spread; one undo step when it changes a spread),
  // CLEAR (the spread of the control last spread — none: of every control; Shift: of every control of the module; one
  // undo step) and, while the shape is Random, RE-ROLL (the next seed; one undo step). A click on Spread again or Esc
  // leaves the tool. `button`'s cell (device px); false: no such cell (no tabs, Re-roll while not Random).
  enum class SpreadButton : uint8_t { Tool = 0, Even, Random, Scatter, Clear, Reroll };
  static constexpr uint32_t kSpreadButtons = 6;
  // SW-A-06: the column is shown only for the module it is about to be used on — selected, hovered (the pointer came onto
  // its page; it stays while over the page or the column), its lane page shown or its tool on — so it never covers the
  // ports and cables beside a module nobody is working on. false: no such cell, or the column not shown; FD.13: or the
  // cell would cover another block (the block wins: the cell is neither drawn nor hit).
  bool spreadButtonRect(uint32_t node, SpreadButton button, ui::Rect& out) const;
  bool spreadColumnShown(uint32_t node) const;
  struct SpreadHit {
    uint32_t node = graph::kNone;
    SpreadButton button = SpreadButton::Tool;
    bool valid() const noexcept { return node != graph::kNone; }
  };
  SpreadHit spreadButtonAt(ui::Vec2 device) const;
  // The shape the column shows lit for module `module`: its tool's last control's (with a spread), else the tool's.
  doc::SpreadShape spreadShapeShown(doc::DeviceId module) const;
  // FD.11: the selected lane tab changed (ViewContext::laneTab): the front page of its module (or the one it left)
  // flips in.
  void startPageFlip();
  // Whether a page flip is running (its frames).
  bool pageFlipping() const noexcept { return flip_.valid(); }
  Drag drag() const noexcept { return drag_; }
  // TX.lane-edit: the last press was in a lane (the arrangement's edit chords act there: laneKey).
  bool laneFocused() const noexcept { return laneFocus_; }
  // TL.1: what a press on a lane's edges grabs (device point): its bottom edge (resize), a cable's end on its top edge
  // (slide it), a MIDI lane's port chip, or the rest of its top edge (a new cable from there). TL.2: an automation
  // sub-lane's bottom edge (resize it: SubBottom, `sub` its index in ProjectPatchView::subLanes()).
  struct LaneEdgeHit {
    enum class Kind : uint8_t { None, Bottom, Tap, Port, Top, SubBottom };
    Kind kind = Kind::None;
    uint32_t band = kNone;
    uint32_t edge = kNone;  // Tap: the model edge
    uint32_t port = 0;      // Port / Top: the lane node's output
    float x = 0.0f;         // world x on the edge (Top: where the cable starts)
    uint32_t sub = kNone;   // SubBottom: the sub-lane
  };
  LaneEdgeHit laneEdgeAt(ui::Vec2 device) const;
  // TL.1: a MIDI lane's port chips (project_patch.h lanePortChip: world rect of output `port`).
  LaneRect lanePortChip(uint32_t band, uint32_t port) const;
  // RT.3: the Audio In terminal (model node, NodeKind::AudioIn) whose chip or socket is under a device point; kNone: none.
  // A cable released there is its source; a press there (left or right) opens its Audio From menu.
  uint32_t audioInAt(ui::Vec2 device) const;
  static constexpr float kLaneEdgePx = 4.0f;  // logical px either side of a lane's edge that grab it
  // TL.1: a band's fold triangle in its title strip (world rect).
  static LaneRect foldButtonRect(const Band& b) noexcept;
  // TL.2: a band's automation toggle after it (shows / hides the sub-lanes under its lane; world rect).
  static LaneRect subLaneButtonRect(const Band& b) noexcept;
  // TX.resize: S is held (and no text field has the focus): a left press on a block resizes it; the block a press at
  // `pos` would resize (a closed device block; kNone: none).
  bool resizeHeld() const noexcept;
  uint32_t resizableAt(ui::Vec2 pos) const;
  static constexpr ui::Key kResizeKey = 's';  // (tapped, it solos: the keymap's track.solo, BR22.A)
  // DT.3: HORIZONTAL STRETCH — a press within kStretchEdgePx logical px inside the left or right edge of a block whose face
  // stretches (Face::stretchX: a group's panel with a stretching element) drags that edge: the face's width follows
  // (Face::stretchTo, one store gesture: one undo step; Esc: back), its height stays; dragging the left edge keeps the
  // right one where it was (the block's nudge follows; view state, as every move). The block that edge belongs to
  // (kNone: none; `left`: which edge). A port on the edge is hit first.
  static constexpr float kStretchEdgePx = 5.0f;
  uint32_t stretchEdgeAt(ui::Vec2 pos, bool* left = nullptr) const;
  // TX.node-menu: W held (no text field focused): a left press on a param pin or a face's / panel's control starts a
  // backwards cable out of that param.
  static constexpr ui::Key kBackWireKey = 'w';
  bool backWireHeld() const noexcept;
  // TX.orbit-ports: the scene pin of model node `node`'s port (kNone: not in the scene), and where the port is drawn
  // now (an orbiting one: CircuitCanvas::pinPoint; else the model's pin).
  uint32_t scenePin(uint32_t node, uint32_t port, bool input) const noexcept;
  graph::Point2 portWorld(uint32_t node, uint32_t port, bool input) const noexcept;
  // A press-and-drag on an output port that moves along the block's edge — staying within kPortBandPx of the port's
  // orbit while it travels kPortSlidePx — slides the port; one that leaves the band first draws a cable as before. An
  // input port always slides.
  // A slide that began so and is pulled kPortLeavePx away from the edge, or onto a control or an input of another block
  // (overOtherTarget: one placed closer than that), becomes that cable after all.
  static constexpr float kPortBandPx = 8.0f, kPortSlidePx = 20.0f, kPortLeavePx = 28.0f;
  // TX.node-menu: a cable is held on the pointer after a Ctrl-release (no button held; a click wires the next target).
  bool stickyWire() const noexcept { return sticky_; }
  // bug-wire-cut: X over a cable (a document wire: not a route or a send) CUTS it at the pointer — the wire goes at once
  // (a store gesture "Cut Cable" opens) and its two halves hang from their ports to the pointer (no button held, the
  // loose cable's look, slots kCutSourceSlot / kCutTargetSlot): the SOURCE half (out of the old output: it wants an
  // input) and the TARGET half (into the old input, param or mixer: it wants an output). A left click on an input pin,
  // a face's / panel's control or a mixer connects the source half there (a cable dragged from that output: its rules
  // and refusals; refused, it keeps hanging and the status line says why); on an output pin it connects the target half
  // from that output (a cable dragged into that input: the same rules). Either order; when both are connected the cut
  // ends. A click on empty canvas (or a right click) lets whatever still hangs go (not connected). Esc, a lost capture or
  // focus: the original wire back exactly. The whole cut and its reconnections are ONE undo step.
  static constexpr ui::Key kCutKey = 'x';
  static constexpr ui::Key kOutKey = 'q';  // NV.1: one layer out
  static constexpr uint32_t kCutSourceSlot = 1, kCutTargetSlot = 2;
  bool cutting() const noexcept { return drag_ == Drag::Cut; }
  bool cutSourceHanging() const noexcept { return cutting() && cutSrc_; }
  bool cutTargetHanging() const noexcept { return cutting() && cutDst_; }
  bool startCut(uint32_t edge, ui::Vec2 at);  // false: nothing there to cut (a route, a send; a gesture running)
  void onFocusChanged(bool focused) override;
  void onFrame(double now) override;  // (a cut's halves stay on their ports while those slide: an orbiting port)
  // The model edge of the cable under a device point (the canvas's wire hit test: TX.cables' curves), kNone: none.
  uint32_t edgeAt(ui::Vec2 device) const;
  // TX.node-menu-fix1: a node can go into model edge `edge` (Z, Tab, a splice): a chain cable or a wire (not notes,
  // routes or sends: a bus, or the chain's own note wire).
  bool cuttableEdge(uint32_t edge) const noexcept;
  // CD.1 ("into the path"): where the dragged blocks would be wired in if released now (lit), else none.
  const SeriesDrop& seriesDrop() const noexcept { return drop_; }
  // Where the device point is in the path for `devices` (their own blocks and cables are none): the block's half, the mixer
  // or the cable under it. Not checked (ProjectPatchView::fitsInSeries).
  SeriesDrop pointedPlace(ui::Vec2 pos, std::span<const doc::DeviceId> devices) const;
  // The one cable within reach of world rect `box` that `devices` go into, put down at `at` (in the same group and on the
  // same track; none of `except`); none: no cable, or several.
  static constexpr float kNearPx = 10.0f;   // logical px …
  static constexpr float kNearMax = 24.0f;  // … at most this many world units (zoomed out)
  float nearReach() const;                  // … in world units now
  static constexpr float kRestReach = 4.0f;  // a block in the path: the cables this many reaches from where it was are none
  SeriesDrop nearPlace(LaneRect box, graph::Point2 at, std::span<const doc::DeviceId> devices,
                       std::span<const doc::WireId> except = {}) const;
  // BR.AB / BR.AC: the model edge a cable drawn from an output would merge into through a VCA if released at `pos` (on
  // the cable, not on a jack, a block or a mixer: insertVcaMerge), kNone: none; and the one it is over now (shown
  // selected while hovered).
  uint32_t mergeEdgeAt(ui::Vec2 pos) const;
  uint32_t mergeEdge() const noexcept { return mergeEdge_; }
  // TX.block-drag: a dragged block (a selection of blocks, an opened capsule with its contents, a band by its title) is
  // drawn live where the pointer has it (CircuitCanvas::setNodeDrag), its cables on its ports; the model nodes lifted now
  // (empty / false: no block drag), and the blocks a drag moves (the pressed one, or the selection it belongs to).
  bool lifted(uint32_t modelNode) const noexcept { return liftLayerOf(modelNode) == 1; }
  bool bandLifted(uint32_t band) const noexcept { return (liftBuilt_ && dragBand_ != kNone && band == dragBand_) || bandCarried(band); }
  const std::vector<doc::DeviceId>& dragDevices() const noexcept { return dragDevices_; }
  // TX.drag-grow: while a block (a selection, an opened capsule) is dragged, the band and the opened capsules it will be
  // in after the drop grow live to hold it, by the layout's own rule (a capsule: its frame before growing ∪ its members
  // + kCapsulePad; a band: down to its blocks + kBandPad, right to them), from where the drag has the blocks (their
  // nudges rounded as the drop rounds them) — the bands under a band that grows (or shrinks: the block that grew it moves
  // up) shift by as much with everything on them, a grown capsule's In / Out terminals stay at its edges; drawn so every
  // frame (CircuitCanvas::setNodeShift: the canvas draws those nodes shifted; the strips, containers and frames here
  // from these rects), no re-layout. Where the drop puts the blocks is the drop's own rule on the model as laid out (the
  // band and the capsule under the pointer; no feedback from the growth). In place (a nudge, a mixer placed, a block
  // into / out of a capsule of its band) the rects are the drop's exactly; onto another band only that band grows (the
  // band it leaves closes up at the drop, its path re-joined). A push-apart is the drop's (it glides after it). Esc:
  // back to the model's. O(the model's nodes) per move, no allocation once the drag's sets are built.
  struct WorldRect {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  };
  bool growing() const noexcept;
  WorldRect bandNow(uint32_t band) const noexcept;       // a band's strip as drawn now (x0, y, x1, y + h)
  WorldRect containerNow(uint32_t band) const noexcept;  // a group band's container as drawn now
  WorldRect frameNow(uint32_t node) const noexcept;      // a node's rect as drawn now (an opened capsule: its frame)
  // The layer the canvas draws model node `node` in (CircuitCanvas::nodeLayer: 0 in place, 1 lifted, ≥ 2 shifted).
  uint8_t liftLayerOf(uint32_t node) const noexcept {
    const uint8_t k = node < liftModel_.size() ? liftModel_[node] : uint8_t{0};
    return k == 1 && dragCopies() && paintLayer() != 1 ? uint8_t{0} : k;  // (IS.7a: a copy is dragged: it stands there)
  }
  // ---- IS.7a: drags where the layout has the places (ProjectPatch::nudged off; island_drag.cpp) ----
  // A block, a selection, an opened group (by its title strip) is dragged as anywhere: into the path where the drop is lit
  // (seriesDrop), else onto the island under the pointer: another track's, an opened group's, out of its group. With Ctrl held a
  // copy of it goes there. A track is dragged by its island's name or its node (off the buttons), with the other selected ones:
  // into the group whose island it is over, onto the master's ground out of it, beside the track it is over. The island that takes
  // it is lit. One undo step, by the same edits as in Classic.
  // IS.7b: on its own ground (a block: its island and the water around it; a mixer the same; a track: the group it is in) it stays
  // where it is let go, one undo step too (doc::SetCircuitPlaces); the lines around it follow it there as it is held (heldOnGround).
  // IS.16: a group's own row, or the master's (sum, effects, mixer, the name over it), goes as one: by its sum, its mixer or the
  // master's name (a group's name takes the group). Where it is let go in its island it stays, and the side of it that is on is
  // where a new arrangement puts it; what lies there makes room, nothing else moves.
  struct IslandDrop {
    uint32_t region = kNone;  // the island that takes it (ProjectPatch::regions); kNone: a release here changes nothing
    doc::TrackId track;       // … a block's: the track, and the opened group in it (none: the track itself)
    doc::DeviceId group;      // … a track's: the group track (none: the song), there before `before` (none: at the end)
    doc::TrackId before;
    bool spot = false;        // IS.7b: it stands where it is let go (region kNone: on its own ground)
    uint32_t beside = kNone;  // a dragged track: the band it goes next to (its mark), under or over it
    bool under = false;
    bool refused = false;     // the edit does not take it (its message at the release)
    friend bool operator==(const IslandDrop&, const IslandDrop&) = default;
  };
  const IslandDrop& islandDrop() const noexcept { return target_; }
  bool copying() const noexcept { return copying_; }  // the drag puts down a copy
  bool bandCarried(uint32_t band) const noexcept {    // its island moves with the tracks being dragged (or going back)
    return liftBuilt_ && band < liftBand_.size() && liftBand_[band] != 0;
  }
  bool heldOnGround() const noexcept { return liftBuilt_ && !copying_ && (settle_.on ? settle_.ground : target_.spot && target_.region == kNone); }
  const Island& islandNow(uint32_t region) const;     // as drawn: around what is held on its ground, as it will be there
  bool settling() const noexcept { return settle_.on; }
  // CI.2 (ProjectPatch::mixerColumn): how far left of its place the header column is drawn and hit now (world units, ≤ 0),
  // so that it stays at the canvas's right edge when its own place is past it (CI.3: only with
  // ViewPrefs::circuitPinMixers; else it is always in its place, 0); 0 while it is in view, and zoomed in so
  // far that it would cover more than kColumnMaxPart of the canvas. The mixers in it are a shift layer of the canvas.
  static constexpr float kColumnMaxPart = 0.6f;
  float columnShift() const noexcept;
  void updateColumn(bool force = false);  // the view, the canvas's size or the scene changed
  // TX.block-drag: below this many device px across, a block is hit as if it were this size (a tiny block can be grabbed)
  // and its pins reach no further than kSmallPinReach of its size (its body is not all pins).
  static constexpr float kMinHitPx = 8.0f;
  static constexpr float kSmallPinReach = 0.3f;
  // BR23.A: the background inside `node` (an opened group under its title strip, a circuit area where it is edited): a
  // press there draws a selection box; the title strip (the module around the area) is what moves it.
  bool interiorAt(uint32_t node, ui::Vec2 device) const;
  uint32_t stepRegion() const noexcept;  // NV.1: the island a click under the pointer goes to (lit), or kNone

  void arrange(ui::LayoutPass& pass) override;  // TL.1: the ruler over the top strip; SV.1b: the rename field

  // SV.1b: a type-in over the title of `device` (an opened group's title strip, else the block's top); it stays on it
  // while the canvas moves. `commit` gets the new name (RenameField). False: the device has no block here.
  bool beginRename(doc::DeviceId device, std::function<void(const std::string&)> commit);
  bool beginRename(doc::TrackId track, std::function<void(const std::string&)> commit);  // IS.8: over its island's name
  bool renaming() const noexcept { return rename_.editing(); }
  bool renamingAt(uint32_t node, uint32_t band) const noexcept;  // IS.8: that group's or track's name is being typed (kNone: not asked)
  bool labelButtons(uint32_t node) const;                        // IS.8: the buttons right of that opened group's name are drawn (labelAt)
  ui::IRect renameRect(uint32_t node) const;  // device px, inside the canvas
  ui::IRect renameRect(const LaneRect& name) const;  // IS.8: … over a name on its island's line (world units)

protected:
  void paintUnderlay(ui::PaintContext& ctx) override;
  void paintNodeOverlay(ui::PaintContext& ctx) override;
  void paintOverlay(ui::PaintContext& ctx) override;

private:
  friend class SpaceLayer;
  uint32_t panLane_ = kNone;  // BR.AJ: the band over whose lane the pan began (x moves the time window; kNone: over none)
  friend class ProjectPatchView;
  // IS.3: what holds a drop at world point `w` on band `band`'s ground (kNone: on any): GU.2: the innermost opened group there
  // (regionAt; never the dragged block — `skip`: or one of those dragged — or a group inside it), or, MX.11, the circuit area
  // there while its inside is editable (areaAt; one inside a group: the area). A node; kNone: the track itself.
  uint32_t holderAt(graph::Point2 w, uint32_t band, std::span<const uint32_t> skip) const;
  uint32_t holderAt(graph::Point2 w, uint32_t band) const { return holderAt(w, band, {&dragNode_, 1}); }
  // IS.2: what lies under the blocks, and all that depends on how the tracks are laid out (ground.h): bandAt, the growth
  // of a drag, the pinned column; made anew when the model comes in another layout (afterRebuild).
  friend class Ground;
  std::optional<doc::CircuitLayout> groundLayout_ = kStrips;
  ui::Cursor pressCursor(ui::Vec2 pos) const;  // T4.16c: the cursor for what a left press at `pos` would start
  uint32_t columnBandAt(ui::Vec2 pos) const;     // CI.2: the band whose header column is under a device point (kNone: none)
  bool columnNode(uint32_t node) const noexcept;  // CI.2: a mixer (or the master's Out) in the column
  bool headerClick_ = false;  // CI.2: a header was pressed: released in place it folds / unfolds its band
  std::optional<ui::Mods> headerMods_;  // BR25.B: at the press on a header or title strip (clickTrack); none: a double click's second
  void finishWire(ui::Vec2 pos);
  void finishDeviceMove(ui::Vec2 pos);
  // TX.block-drag: the dragged blocks drawn at the pointer (the lift set built on the first move and after a rebuild);
  // endLift: the drag is over (the drop's scene places them, or they are back in place).
  void liftDrag();
  void buildLift();
  void endLift();
  void holdBand(uint32_t band, ui::Mods mods);  // pressed where its track is taken hold of: a drag moves it, a click selects it
  void holdRow(uint32_t band, std::optional<ui::Mods> mods);  // IS.16: … its own row; none: a click does nothing
  bool dragsRow(uint32_t band) const noexcept;                // … one that has a row to move
  void updateRowDrop(ui::Vec2 pos);
  void finishRowMove(ui::Vec2 pos);
  bool liftRow_ = false;  // what is pressed or dragged (or goes to its place) by dragBand_ is its row alone
  void pickDragDevices(uint32_t pressed);  // the pressed block, or the selection it is in
  bool fixedNode(uint32_t node) const noexcept;  // IS.5: the layout has its place
  bool dragsNode(uint32_t node) const noexcept;  // IS.7a: … but a block can be dragged to where it changes something
  bool dragsBand(uint32_t band) const noexcept;  // … and a track by its island's name
  uint32_t rowBy(uint32_t node) const noexcept;  // IS.16: the band whose own row a drag of `node` moves, or kNone
  bool heldPress(Drag d) const noexcept;         // … a press on what cannot: no drag comes of it
  // NV.1 (step_in.cpp): a click on the island of a track the view is not on goes one layer towards it.
  static constexpr double kWorkZoom = 0.5;  // under it nothing on another track's island is aimed at: all of it is the track
  struct StepIn {
    doc::TrackId to, at;       // where the click goes; the track that was clicked (a double click: there)
    bool name = false;         // on its name
    bool all = false;          // (under kWorkZoom)
    explicit operator bool() const noexcept { return to.valid(); }
  };
  StepIn stepAt(ui::Vec2 pos) const;
  bool stepPointer(const ui::PointerEvent& e);
  void hoverStep(const StepIn& s);
  ui::InfoText stepInfo() const;
  void pollLights();  // PL.1
  uint32_t lightTimer_ = 0;
  bool lightWasLive_ = false, lightsGoing_ = false;
  bool lightsAway_ = false;  // AU1225: something sounds, but a window lies over the canvas (or it is minimised): the next paint looks again
  double lightLast_ = -1.0;
  std::vector<doc::TrackId> lightIds_;
  std::vector<ui::MeterLevels> lightLevels_;
  struct Light {
    float level = 0.0f, mean = 0.0f;  // of the meter, 0 .. 1: as it falls; what it was lately (a beat is what stands above that)
  };
  std::vector<Light> light_;
  std::vector<float> lightShown_;  // per band
  std::vector<uint8_t> lightPast_;  // per band kLightKept steps back in a ring; lightHead_: the newest, made for lightPastAt_
  std::vector<uint32_t> lightQuiet_;  // per band: steps since it last sounded
  static constexpr uint32_t kLightKept = 128;
  uint32_t lightHead_ = 0;
  double lightPastAt_ = 0.0;
  void keepLights(double now);
  StepIn step_, stepped_, hoverStep_;  // the press; the click before (for a double click's second); under the pointer
  ui::Vec2 stepPress_{};
  // IS.7a (island_drag.cpp).
  void updateIslandDrop(ui::Vec2 pos);
  void updateTrackDrop(ui::Vec2 pos);
  std::vector<doc::DeviceId> finishIslandMove(ui::Vec2 pos);  // … what goes to its place now: the blocks, their copies, or nothing
  void finishTrackMove();
  bool onOwnGround(uint32_t band, ui::Vec2 pos) const;  // IS.7b: what is in it stays there
  void pickDragTracks();  // IS.7b: the pressed track, with the selection it is in: the outermost of them (dragBand_: its)
  std::vector<doc::TrackId> dragTracks_;
  void pruneDrag();  // after a rebuild: what else is held and still there, each once
  std::vector<uint8_t> liftBand_;  // per band: its island goes with them (while liftBuilt_)
  // What was let go goes from where it was held to where it stands now (nothing is laid out for it: the lifted picture moves).
  // Between heldNow() and settleFrom() the edit is made.
  struct Settle {
    bool on = false;
    doc::DeviceId device;  // it, or (none) the track, or (`mixer`) its mixer
    doc::TrackId track;
    bool mixer = false;
    bool row = false;     // … or its own row
    bool ground = false;  // it never left its own: the lines around it go with it
    std::vector<doc::DeviceId> devices;
    std::vector<doc::TrackId> tracks;
    graph::Point2 from;       // the middle of it, or of the track's node, as it was held: device px …
    graph::Point2 off, v;     // … and from its place now, on its way: world units
    double last = -1.0;
  };
  Settle settle_;
  Settle heldNow() const;
  void settleFrom(Settle s);
  bool settleLift();             // lifts it at settle_.off; false: it is not there (its group is closed)
  void stepSettle(double now);
  void endSettle();
  IslandDrop target_;
  bool copying_ = false;
  uint32_t stillNode() const;                    // … laid out anew, the block that stays on its place on the screen (kNone: any)
  std::vector<doc::DeviceId> dragDevices_;
  std::vector<uint8_t> liftModel_;  // per model node: its canvas layer (1 lifted, ≥ 2 shifted by the growth)
  std::vector<uint32_t> liftScene_;
  bool liftBuilt_ = false;
  bool liftDragging() const noexcept {
    return drag_ == Drag::MoveDevice || drag_ == Drag::Nudge || drag_ == Drag::MoveMixer || drag_ == Drag::MoveTrack || drag_ == Drag::MoveRow;
  }
  void finishMixerMove(ui::Vec2 pos);  // TX.mixer-look: a mixer dropped (placed there)

  ProjectPatchView& view_;
  std::unique_ptr<Ground> ground_;  // IS.2 (after view_: it reads that)
  Drag drag_ = Drag::None;
  // CB.1: the free segment of an orthogonal cable pressed (Drag::MaybeRoute) or dragged (Drag::Route: the canvas's
  // beginCableRoute … endCableRoute; on release ProjectPatchView::routeCables stores what it returns, one undo step).
  CableSegment routeSeg_;
  bool routePress(const ui::PointerEvent& e);
  bool capsuleTitleAt(const project_patch::Node& n, ui::Vec2 device) const;  // on an opened group's title strip
  bool cablesUnder(uint32_t node, ui::Vec2 device) const;  // MX.18: a press there is the cables' (canvas.cpp)
  ui::Vec2 press_{0, 0}, last_{0, 0};
  PinHit from_{};
  uint32_t dragNode_ = kNone;      // the device / mixer being dragged
  uint32_t dragBand_ = kNone;      // a band's title being nudged
  // TX.resize: the block being resized (by device: the model is rebuilt per step), its scale and size at the press.
  doc::DeviceId resizeDevice_;
  doc::TrackId resizeTrack_;  // TL.4: a mixer face resized (its track; resizeDevice_ invalid)
  float resizeK0_ = 1.0f, resizeW0_ = 0.0f, resizeH0_ = 0.0f;
  bool resizeFrame_ = false;               // BR.H: an opened group's frame (its top-left held: holdFrame)
  float resizeX0_ = 0.0f, resizeY0_ = 0.0f;  // … where it was at the press
  // DT.3: the block whose edge is dragged, which edge, its face's width, its scale, its right edge (world) and its nudge
  // at the press.
  doc::DeviceId stretchDevice_;
  bool stretchLeft_ = false;
  float stretchW0_ = 0.0f, stretchK_ = 1.0f, stretchRight_ = 0.0f, stretchNudge0_ = 0.0f;
  Face* stretchFace(uint32_t node) const;
  // BR.tuning-outside: a left press on an opened tuning block's Wheel button toggles its wheel (true: taken).
  bool tuningWheelPress(ui::Vec2 pos);
  // BP.1: the model node whose Bypass button is under a device point (kNone: none); whether node's button is drawn now
  // (its hit box in `out`, world units); the compact face the pointer is over (its button shows on hover).
  uint32_t bypassAt(ui::Vec2 pos) const;
  // PS.1: the opened group whose title strip shows its preset under a device point (invalid: none; views::presetSlotText), and
  // where the last paint put them (device px, by raw id: the names' widths are the font's).
  doc::DeviceId presetSlotAt(ui::Vec2 pos) const;
  std::unordered_map<uint32_t, ui::Rect> presetSlots_;
  bool bypassShown(uint32_t node, LaneRect& out) const;
  // IS.8 (island_label.cpp): an opened group's label where it is an island (Node::labelK): its name on the line and, while the
  // pointer is in the group, its buttons right of it. What is under a world point: the group whose label it is (kNone: none), the
  // track whose island's name it is; a press on a label (true: taken); its info.
  uint32_t labelAt(graph::Point2 w) const;
  uint32_t trackNameAt(graph::Point2 w) const;  // band
  bool closeAt(uint32_t node, graph::Point2 w) const;
  bool labelPointer(const ui::PointerEvent& e);
  ui::InfoText labelInfo(uint64_t* key = nullptr) const;
  void paintLabel(ui::PaintContext& ctx) const;  // the hovered group's buttons, over the cables and blocks
  uint32_t bypassHover_ = kNone;
  // BR21.D: the warning mark's tooltip (its text while shown) and the hover that keeps it.
  std::string warnTip_;
  mutable std::vector<WarnMark> warnScratch_;  // (warnMarks' list: reused, no allocation per paint / move)
  std::vector<uint32_t> warnPorts_, frozenBlocks_;  // readWarnings
  // What the paint has something to draw for beside its scene, by the model (a paint runs once per damaged rect, and most blocks have
  // none of it): modules with lane tabs, devices drawn as their atoms, closed groups with a miniature, blocks under a veil, those with a
  // Bypass button; delayed edges, edges out of a block that reports latency.
  std::vector<uint32_t> laneNodes_, expandedNodes_, miniNodes_, veiledNodes_, bypassNodes_, delayedEdges_, lateEdges_;
  void readDrawn();  // … another model
  std::vector<std::pair<uint32_t, WarnMark::Kind>> warnPlugins_;
  void paintWarnings(ui::PaintContext& ctx, const ui::IRect& clip) const;
  void hoverWarnMark(const ui::PointerEvent& e);
  void hideWarnTip();
  // SV.2 (chain_buttons.cpp): a rack's chain — its M or S under a device point (node kNone: none), whether that is drawn now
  // (its rect in `out`, world units), a press on it (true: taken), its info, and what is painted of the chains.
  struct ChainButton {
    uint32_t node = kNone;
    bool solo = false;
  };
  ChainButton chainButtonAt(ui::Vec2 pos) const;
  bool chainButtonShown(uint32_t node, bool solo, LaneRect& out) const;
  bool chainPointer(const ui::PointerEvent& e);
  ui::InfoText chainButtonInfo() const;
  void paintChains(ui::PaintContext& ctx);
  // FD.5 / FD.10 / FD.11: a press on a lane tab (select, on / off, its menu).
  bool laneTabPointer(const ui::PointerEvent& e);
  void paintLaneTabs(ui::PaintContext& ctx, uint32_t capsule);  // FD.13: the stacks of the modules in `capsule` (kNone: top level)
  bool laneDecorationFree(uint32_t node, ui::Vec2 device) const;  // FD.13: no other block or pin drawn over node's decorations there
  bool spreadCellFree(uint32_t node, const ui::Rect& cell) const;  // FD.13: a column cell over no other block, inside laneClip
  // FD.12: a press on a cell of the spread column; its cells.
  bool spreadColumnPointer(const ui::PointerEvent& e);
  void paintSpreadColumns(ui::PaintContext& ctx);
  bool spreadCellRect(uint32_t node, SpreadButton button, ui::Rect& out) const;  // (shown or not)
  void hoverSpreadColumn(ui::Vec2 pos);  // SW-A-06: the module whose column the pointer shows (columnHover_)
  doc::DeviceId columnHover_;
  uint64_t laneInfoKey_ = 0;     // FD.13: the tab / column cell the info line names (0: none)
  doc::DeviceId flip_;           // FD.11: the module whose page flips in (none: no flip running)
  double flipT0_ = -1.0;         // its first frame's time (< 0: not started)
  float flipP_ = 1.0f;           // its progress, 0 … 1
  std::optional<ViewContext::LaneTab> flipSeen_;  // the lane tab the last flip was started for
  struct TabPress {  // FD.10: the last single click on a tab and the lane tab before it (a double-click restores it)
    doc::DeviceId device;
    uint32_t lane = 0;
    std::optional<ViewContext::LaneTab> before;
  };
  TabPress tabPress_;
  void stretchDrag(ui::Vec2 pos);
  void endStretch(bool commit);
  ui::Vec2 pointer_{0, 0};         // the last pointer position (the readout is drawn there)
  ui::IRect readoutBox_{};         // BR.U: the hovered wire's readout as last painted (empty: not painted)
  bool gesture_ = false;
  bool outside_ = false;           // TX.free-rack: a block drag is out of the canvas (the host shows where it lands)
  void leaveOutside(ui::Vec2 pos);  // … and no longer (the host's marker goes)
  ui::Cursor hoverCursor_ = ui::Cursor::Arrow;     // T4.16c: pressCursor at the last move
  ui::Cursor wireCursor_ = ui::Cursor::Crosshair;  // T4.16c: during a wire drag
  doc::WireClash hoverClash_ = doc::WireClash::None;  // WI.3: the clash the status line explains while hovering it
  // MX.18: the container path at the canvas's top-left (ProjectPatchView::crumbs), drawn by paintOverlay; a press on a
  // crumb goes there (crumbAt: its index, −1: none).
  void paintCrumbs(ui::PaintContext& ctx);
  int32_t crumbAt(ui::Vec2 device) const noexcept;
  std::vector<ui::Rect> crumbRects_;
  mutable std::string infoTitle_;                  // TMM.10-fix2: a hovered note source's info (info() returns views)
  mutable std::string infoBody_;                   // PB.4: a hovered plugin block's info body
  // TX.lane-edit
  bool curvesLate_ = false;  // IS.9: displays wait for their curves (GroupResponses::setPace)
  bool paintAgain_ = false;  // … and the next frame paints for them
  bool laneFocus_ = false;   // the last press was in a lane, or a click on a track's header (BR25.B)
  bool laneHover_ = false;   // the pointer rests over a window body (laneCursor_ is what a press there would do)
  ui::Cursor laneCursor_ = ui::Cursor::Arrow;
  bool lanePointer(const ui::PointerEvent& e);  // the lanes' share of onPointer (true: taken)
  // TL.1: the lanes' edges (a resize, a cable's end slid along the top edge, a new cable from it), the fold triangle,
  // the time wheel over the lanes; and the ruler placed over the canvas's top.
  bool laneEdgePointer(const ui::PointerEvent& e);
  // TL.4: a press on a lane's compact scrub ruler and its gesture (the view's compact Ruler, in that lane's strip).
  bool laneRulerPointer(const ui::PointerEvent& e);
  uint32_t laneRulerAt(ui::Vec2 device) const;  // the band whose ruler strip is under it (not its top edge), else kNone
  ui::IRect laneRulerStrip_{};          // LaneRuler: the pressed strip (device), the band's it is
  uint32_t laneRulerBand_ = kNone;
  doc::TrackId laneTrack_;               // LaneSize: the lane's track; its height and the press's y at the press
  float laneH0_ = 0.0f;
  std::optional<doc::ParamRef> laneSub_;  // TL.2: LaneSize of that track's automation sub-lane of this parameter
  void restoreLaneSize();
  doc::WireId tapWire_;                  // Tap: the cable whose lane end slides, its world x now
  float tapX_ = 0.0f;
  bool tapMoved_ = false;
  std::optional<graph::Point2> laneStart_;  // Wire from a lane's top edge: where its cable starts (world)
  LaneEdgeHit::Kind laneHoverKind_ = LaneEdgeHit::Kind::None;  // the edge part under the pointer (its highlight)
  uint32_t laneHoverBand_ = kNone, laneHoverEdge_ = kNone, laneHoverPort_ = 0;
  void paintLanePorts(ui::PaintContext& ctx);
  // TX.node-menu
  void finishBackWire(ui::Vec2 pos);
  bool pressBackWire(const ui::PointerEvent& e);  // W + a press on a param pin / control (true: a backwards cable)
  // MX.17 (docs/plans/MX.md "MX.17"; bug 2026-12-08_20-57-19): a cable is also drawn BACKWARDS out of an INPUT PIN by a
  // plain press on it (no W) — every circuit view's one rule for input pins that sit still (an orbiting main input
  // still slides along its block's edge on a plain drag; W draws its cable). Released on an output or an edge point
  // it connects as if drawn the other way (finishBackWire); released where it was pressed it was a click (nothing).
  // Inside a Math module's circuit area such a cable taken to the area's LEFT EDGE where no input point is shows a
  // ghost point "+ C" there, and released adds that input to the module (doc::ops::addMathInput: the next free
  // letter, its jack and typed value on the face, cabled to the input the cable came from; the text follows; one
  // undo step). Found from the documents' ids at every move: a face re-laid out under the drag changes nothing.
public:
  struct EdgeInput {
    uint32_t node = kNone;      // the Math module's node (the area's owner)
    doc::DeviceId group;        // … its device
    graph::Point2 at{0, 0};     // the ghost point (world): on the area's left edge at the pointer's height
    uint32_t letter = 0;        // the letter a release adds
    bool valid() const noexcept { return node != kNone; }
  };
  EdgeInput edgeGhost() const noexcept { return edgeGhost_; }  // the ghost shown now (tests)

private:
  EdgeInput edgeInputAt(ui::Vec2 pos) const;
  static constexpr float kEdgeInputPx = 14.0f;  // the strip either side of the edge (logical px)
  EdgeInput edgeGhost_;                  // BackWire: the ghost point shown now (invalid: none)
  doc::DeviceId backModule_;             // BackWire: the block the cable's pin is on
  bool backPlain_ = false;               // BackWire begun by a plain press on an input pin (a click draws nothing)
  SeriesDrop drop_;                      // CD.1: lit now
  std::vector<doc::WireId> dropRest_;    // CD.1: the cables beside the dragged blocks where they were (blocks in the path)
  bool dropRestKnown_ = false;
  SeriesDrop dropPlace(ui::Vec2 pos);    // CD.1: the drag's place in the path at `pos`
  void updateDrop(ui::Vec2 pos, uint32_t mods);
  void dragToPlace(ui::Vec2 pos, uint32_t mods);  // a move of the drag: the lifted blocks, and what is lit
  void setDrop(const SeriesDrop& d);
  void paintDrop(ui::PaintContext& ctx);
  bool sticky_ = false;                  // a Ctrl-release keeps a cable on the pointer
  bool swallowUp_ = false;               // the release of a held cable's click
  doc::DeviceId fromDevice_;             // the held cable's source (re-resolved after each rebuild)
  std::string fromPort_;
  doc::TrackId fromNotes_;               // … or a note source's output
  doc::DeviceId backDevice_;             // BackWire: the param's device and name, where the cable starts
  std::string backParam_;
  ui::Vec2 backStart_{0, 0};
  uint32_t mergeEdge_ = kNone;           // BR.AB: Wire: the cable a release would merge into via a VCA (mergeEdgeAt)
  Selection mergeKeep_;                   // the selection before that cable was hovered (shown selected meanwhile)
  void updateMergeEdge(ui::Vec2 pos);
  void endMergeEdge();                    // the hover ends: the selection back
  // TX.node-menu-fix1: the cable on the pointer (a Wire drag from an output, a held cable, a backwards cable) is a
  // real cable (CircuitCanvas::setLooseCable) from its port to the pointer, snapped onto the port or control a release
  // would connect (its end there, highlighted). Called on the press and every move.
  void updateLoose(ui::Vec2 pos);
  graph::Point2 backWorld_{0, 0};        // BackWire: where the cable starts (the param's pin, or its control's rim)
  bool menuFromDrop_ = false;            // the last release opened the node menu (the loose cable hangs until it closes)
  void rememberSource();                 // fromDevice_ / fromPort_ / fromNotes_ from from_
  bool resolveSource();                  // from_ from them (false: the source is gone)
  // TX.node-menu-fix1: a document change rebuilds the model while a gesture holds model indices (a block or a band
  // being dragged, a cable's source). The view calls beforeRebuild() with the old model
  // and afterRebuild() with the new one: the indices are found again by identity (kind, device, track); a gesture whose
  // block, band or source went away ends (no stale index is ever read).
  struct NodeKey {
    NodeKind kind = NodeKind::Device;
    doc::DeviceId device;
    doc::TrackId track;
    bool valid = false;
  };
  NodeKey keyOf(uint32_t node) const noexcept;
  uint32_t findKey(const NodeKey& k) const noexcept;
  void beforeRebuild();
  void afterRebuild();
  // TX.orbit-ports: the port being slid along its block's edge (Drag::Port; or a Wire drag from an output port that may
  // still become one: portMaybe_), its scene pin, the angle it is held at.
  PinHit port_{};
  uint32_t portPin_ = kNone;
  bool portMaybe_ = false, portMoved_ = false, portWire_ = false;
  float portAngle_ = 0.0f;
  bool portSlide(ui::Vec2 pos);  // the slide's step (true: it moved the port)
  bool overOtherTarget(ui::Vec2 device, uint32_t node) const;  // a face control or an input pin of a block other than `node`
  NodeKey keepNode_, keepFrom_, keepBypass_;

  doc::TrackId keepBand_, keepRuler_;  // (LaneRuler: its band's)
  struct KeptSegment {  // routeSeg_ while it is only pressed: the document wire, its stretch, the part of a bus drawn elsewhere
    doc::WireId wire;
    uint8_t hop = 0;
    bool elsewhere = false;
  };
  KeptSegment keepSegment_;
  bool findSegment();  // routeSeg_ in the new scene; false: it is gone, or has no such free segment now
  std::string keepFromPort_;
  bool keepFromInput_ = false;

  // bug-wire-cut (startCut): the cut wire as it was (each half keeps its end), which halves still hang, where each hangs
  // from (world: found again by identity after every rebuild — cutResolve; a port that went with the wire keeps the
  // last place), the cable's look. from_ is the source half's output pin while it resolves.
  doc::Wire cutWire_;
  bool cutSrc_ = false, cutDst_ = false;
  graph::Point2 cutSrcAt_{0, 0}, cutDstAt_{0, 0};
  circuit::WireStyle cutStyle_{};
  PinHit cutEnd(bool source) const;  // the model pin of the cut wire's source / target end (invalid: not in the model)
  void cutResolve();
  void updateCut(ui::Vec2 pos);
  void cutPress(ui::Vec2 pos);
  bool cutConnectSource(ui::Vec2 pos);  // the source half onto what is at `pos` (true: connected)
  bool cutConnectTarget(const PinHit& out);  // the target half from output `out`
  void endCut(bool keep);  // keep: the gesture's edits stay (one undo step), what still hangs goes; else all undone

  uint32_t blockOf(doc::DeviceId device) const noexcept;  // its own block (kNone: none, or it is inside a closed group)
  void renameMoved();                                     // the view or the scene changed under the field
  RenameField rename_;
  doc::DeviceId renameDevice_;
  doc::TrackId renameTrack_;  // IS.8: … or the track
};

class ProjectPatchView : public ui::Widget {
public:
  explicit ProjectPatchView(ViewContext& ctx);
  // TX.groups: an EMBEDDED view of one group's contents (the Device view's group panel): the same model, canvas and
  // gestures, scoped to the group (LayoutOptions::scope: its capsule, terminals, members and the wires among them). It is
  // shown while its parent is; it never morphs, binds no view actions and fits the capsule when it first builds.
  ProjectPatchView(ViewContext& ctx, doc::DeviceId scope);
  // TX.free-rack: an EMBEDDED view of one track's free devices (the Device view's free-device rack,
  // LayoutOptions::freeTrack): embedded like a group panel; setRackTrack picks the track (the Device view's), and the
  // view fits its contents again when the track changes. Inside it a block dragged moves freely (a nudge); a block or a
  // wire dragged out of the canvas is handed to the hooks below (the Device view: into the chain, onto a chain knob).
  struct FreeRack {};
  ProjectPatchView(ViewContext& ctx, FreeRack);
  ~ProjectPatchView() override;
  doc::DeviceId scope() const noexcept { return scope_; }
  bool freeRack() const noexcept { return freeRack_; }
  bool embedded() const noexcept { return scope_.valid() || freeRack_; }
  // IS.4: how the tracks are laid out (kStrips: the default; doc::CircuitLayout::Islands: nested outlines). Not in an embedded
  // one. The app's follows ViewPrefs::circuitLayout. IS.5: what the view was on stays in it (the track it had in the middle, or
  // the whole song).
  void setCircuitLayout(std::optional<doc::CircuitLayout> layout);
  std::optional<doc::CircuitLayout> circuitLayout() const noexcept { return layout_; }
  void followLayout(std::optional<doc::CircuitLayout> pref) {  // ViewPrefs::circuitLayout as it is now
    if (embedded() || pref == prefLayout_) return;
    prefLayout_ = pref;
    setCircuitLayout(pref);
  }
  // ---- IS.5 (levels.cpp): a layout that shows the WHOLE SONG whatever is selected: selecting or opening a track from outside
  // moves the camera to it, and one goes about in it by LEVELS: the song, a track (a group's, then its member's), an opened device
  // group in it, the inside of a circuit area (a Math module's). A level is named by its id, so it outlives a rebuild and holds in
  // whatever frame the view is rooted (root.cpp).
  bool wholeSong() const noexcept;  // (layouts.cpp)
  struct Level {
    // SS.1: Folder, Away: around the song, in the songs folder: a folder there, another song (space_layer.h; the app's circuit only).
    enum class Kind : uint8_t { Song, Track, Group, Area, Folder, Away } kind = Kind::Song;
    uint32_t id = 0;  // the track's; the device's; library::SongMap's
    friend bool operator==(const Level&, const Level&) = default;
  };
  static Level levelOf(doc::TrackId t) noexcept { return {Level::Kind::Track, t.value}; }
  // From the song to where the view is (the last one): the deepest level that has its middle and is about as large as the view.
  // Whoever went to a level is on it until the view is moved by hand.
  std::span<const Level> levels() const noexcept { return levels_; }
  std::vector<Level> levelsIn(const Level& l) const;  // what is directly in it, as the document has it
  std::vector<Level> pathTo(const Level& l) const;    // from the song to it; empty: there is no such level
  // The camera to a level, or to several tracks together: all of it in view. False: not there (or the layout has no levels).
  bool goToLevel(Level l, bool animate = true);
  // SS.2 (pq/views/song_picture.h): all of the song in the canvas at once, also one that is small. Then where it is, in device px: the Master's
  // island, all that is to be seen of it (its faint lines and glow, the end of its cable), and its outer line, 0 ... 1 across the island. False:
  // there is none.
  bool framePicture(ui::Rect& island, ui::Rect& all, std::vector<graph::Point2>& outline);
  bool goToTracks(std::span<const doc::TrackId> tracks, bool animate = true);
  // One layer out: all of the level the view is in, or, when that is in view already, of the one around it. False: the whole
  // song is in view.
  bool zoomOut(bool animate = true);
  bool canZoomOut() const;
  // SS.1: the songs around this one (null: a circuit without them: tests, scenes, embedded ones).
  SpaceLayer* songsAround() const noexcept { return space_.get(); }
  void showSongsAround();  // once, before the view is shown; nothing without ViewContext::songSpace() and projectTabs()
  // Moves the view no more than it takes to have these blocks in it (one just made may stand anywhere on its track).
  void reveal(std::span<const doc::DeviceId> devices);
  void reveal(doc::TrackId track);  // … its island (IS.7a: dropped above another track it stood out of view)
  void reveal(double x0, double y0, double x1, double y1);
  void setRackTrack(doc::TrackId track);
  doc::TrackId rackTrack() const noexcept { return rackTrack_; }
  // TX.free-rack hooks (set by the host): a block of the canvas dragged out of it (`drop` false while moving: show
  // where it would land, with `device` invalid when it came back in or the drag ended; true: released there — true
  // when the host took it), and a wire dragged out of it from `from`.`port` (the host takes the drag over: the canvas
  // forgets it).
  std::function<bool(doc::DeviceId device, ui::Vec2 pos, bool drop)> onBlockOutside;
  std::function<void(doc::DeviceId from, const std::string& port, ui::Vec2 pos)> onWireOutside;
  // TX.free-rack: where a device's output `port` (its first output when there is no such port) / its input or param
  // `port` (a pin, or a wired param's control) is drawn now (device px, clamped into the canvas; `docked` false when it
  // was clamped). nullopt: the device has no block here.
  std::optional<ui::Vec2> outputPoint(doc::DeviceId device, std::string_view port, bool* docked = nullptr) const;
  std::optional<ui::Vec2> inputPoint(doc::DeviceId device, std::string_view port, bool* docked = nullptr) const;
  // TX.free-rack: what a wire dropped at device point `pos` would drive (an input pin, a face's / panel's control): the
  // device and its param or input; invalid: nothing there.
  struct WireTarget {
    doc::DeviceId device;
    std::string param;
  };
  WireTarget wireTargetAt(ui::Vec2 pos) const;
  // TX.free-rack: the rack's menu (Add Free Device ▸, Zoom to Fit) at `at`.
  ui::Menu* openRackMenu(ui::Vec2 at);
  // The Add Free Device items for `track` (stock effects, meta modules); a pick runs addFreeDevice, or `pick` when set.
  std::vector<ui::MenuItem> addFreeDeviceItems(doc::TrackId track, std::function<void(const std::string& patch)> pick = {});
  ViewContext& context() const noexcept { return ctx_; }

  // ---- shown, and the morph ------------------------------------------------------------------------------------
  // Shown: the view takes the track area (the arrangement is hidden), like the mixer view. With `animate` the lanes
  // morph into the bands (or back) over kMorphSeconds; without, it switches at once (tests, scenes).
  static constexpr double kMorphSeconds = 0.36;
  bool shown() const noexcept;
  // AF.2: the tracks with an opened circuit (a group's inside, a circuit area large enough to edit; an embedded view: what
  // it holds) in the part of the canvas that is on screen. A closed block is none: its displays keep its track awake.
  void circuitsShown(std::vector<doc::TrackId>& out) const;
  void setShown(bool on, bool animate = true);
  void toggle();  // view.togglePatch
  bool morphing() const noexcept { return morph_.active; }
  float morphProgress() const noexcept { return morph_.t; }  // 0 = the arrangement, 1 = the patch
  // While morphing: where band `band` is drawn now (device px), between its arrangement lane (progress 0) and its
  // place on the canvas (progress 1). Empty when not morphing.
  ui::Rect morphBandRect(uint32_t band) const noexcept;
  // PR.2 (tethers, pq/views/shell/tethers.h): where `clip` is drawn in its track's lane (device px; it may reach outside
  // the canvas when the lane is scrolled away in time; empty: not drawn — the view hidden or embedded, the track without
  // a clip lane), and the canvas's visible rect. onLanesMoved runs whenever the canvas pans or zooms.
  ui::Rect clipLaneRect(const doc::ClipRef& clip) const;
  ui::Rect visibleRect() const;
  std::function<void()> onLanesMoved;

  // ---- the model ----------------------------------------------------------------------------------------------
  // The patch, its lowering and its scene as last built (sync() rebuilds them when the document changed).
  const ProjectPatch& patch() const noexcept { return patch_; }
  const doc::LoweredProject* lowered() const noexcept { return lowered_.get(); }
  const ProjectScene& scene() const noexcept { return scene_; }
  ProjectCanvas& canvas() const noexcept { return *canvas_; }
  void sync();

  // ---- semantic zoom ------------------------------------------------------------------------------------------
  void fitAll(bool animate = true);
  void focusBand(doc::TrackId track, bool animate = true);
  // FD.9 (user 2026-11-28: "you should only be able to open up modules by right-clicking and selecting the option
  // specifically"): NOTHING here opens a group. A group's open / closed state changes only by its menu's Open Group /
  // Close Group (setGroupOpen) and a double-click on an OPEN group's title strip (closes it); framing a band or a
  // device (focusBand, openCircuit, a double-click on a band, fitAll) shows the groups as the user left them. The
  // T5.x-circuit-chain "opened band" (every closed group of a band opened at once, closed again by the next fit) is
  // gone.
  // GU.11: a group opened as its capsule, or closed again (setGroupOpen) and framed; a leaf has no inside (a status
  // line). View state of this session. For code that opens a group explicitly (scenes, tests): no gesture calls it.
  void setDeviceExpanded(doc::DeviceId device, bool expanded);
  bool deviceExpanded(doc::DeviceId device) const noexcept;
  void setMixerExpanded(doc::TrackId track, bool expanded);
  bool mixerExpanded(doc::TrackId track) const noexcept;
  bool animatingView() const noexcept { return viewAnim_.active; }

  // ---- the whole project as one circuit (T5.x-one-circuit) ------------------------------------------------------
  // "Open in Circuit View" (ViewContext::openProjectCircuit): the view shown (at once, without the morph, when it was
  // hidden), framed on `device` (its block, or its frame when the user has it open), or on `track`'s band without one.
  // The device is FOCUSED (its frame outlined) until the next fitAll. FD.9: no group is opened or closed by it.
  bool openCircuit(doc::TrackId track, doc::DeviceId device, bool animate = true);
  doc::DeviceId focusedDevice() const noexcept { return focus_; }
  // Where a device is drawn (world units): its block or opened frame, inside an opened rack its box. False: not drawn.
  bool deviceWorldRect(doc::DeviceId device, LaneRect& out) const;

  // ---- the lanes (TL.1) ----------------------------------------------------------------------------------------
  // Every band's lane shows [laneStart, laneStart + laneSpan): the shared time window (ViewContext::timeWindow, the
  // arrangement's); setting it here moves the arrangement too (clamped by the context). Before any view has set it, it is
  // kDefaultBars bars from the start. While playing it pages on when the playhead runs out of it (as the arrangement's
  // Follow).
  static constexpr int64_t kDefaultBars = 8;
  static constexpr double kLaneZoomStep = 1.25;   // span factor per Ctrl+wheel notch
  static constexpr double kLaneScrollStep = 0.125;  // span fraction per wheel notch
  double laneStart() const noexcept;
  double laneSpan() const noexcept;
  void setLaneTime(double start, double span);
  void scrollLanes(double notches);                  // + = later
  // IS.3: the x range (device px; no height) of band `band`'s lane; kNone: the one all lanes share (ProjectPatch::laneX0 …
  // laneX1: the pinned ruler's; empty: none). Of whatever maps x to time on a lane, `band` says on which.
  ui::Rect laneRange(uint32_t band = kNone) const;
  void scrollLanesPx(double devicePx, uint32_t band = kNone);  // BR.AJ: by device px across the lanes (+ = later)
  void zoomLanes(double notches, float anchor = 0.0f);  // + = zoom in (a shorter span); anchor: 0..1 across the lanes
  float laneAnchor(ui::Vec2 device, uint32_t band = kNone) const;  // where a device x is across the lanes (0..1)
  double laneTickAt(float deviceX, uint32_t band = kNone) const;  // the tick at a device x on the lanes
  // BR.ui: a plain click at device x of a lane moves where play starts there (snapped to the grid at the lanes' zoom; the
  // playhead too while stopped), as a click on a clip lane's empty space does (arrangement::Editor::placeStart).
  void placeStartAt(float deviceX, uint32_t band = kNone);
  // A lane's height (world units; view state saved with the project, kLaneH by default) and a band's folded circuit.
  float laneHeight(doc::TrackId track) const noexcept;
  void setLaneHeight(doc::TrackId track, float h);
  bool bandFolded(doc::TrackId track) const noexcept;
  void setBandFolded(doc::TrackId track, bool folded);
  // BR.tuning-block: a MIDI band's tuning block opened in place to its MOS circle, or closed (view state saved with the
  // project: doc::PatchNudge::tuningOpen; not undoable). A double-click on the block, or its menu. Closing it folds its
  // wheel too.
  bool tuningOpen(doc::TrackId track) const noexcept;
  void setTuningOpen(doc::TrackId track, bool open);
  // BR.tuning-outside: an opened block grown leftward to the full wheel (the region chart beside the circle), or back to
  // the circle (PatchNudge::tuningWheel; showing it opens the block). Its Wheel button, its menu.
  bool tuningWheel(doc::TrackId track) const noexcept;
  void setTuningWheel(doc::TrackId track, bool wheel);
  // GL.2: a band's groove block opened in place to its groove circle, or closed (doc::PatchNudge::grooveOpen; view state
  // saved with the project, not undoable). A double-click on the block, or its menu.
  bool grooveOpen(doc::TrackId track) const noexcept;
  void setGrooveOpen(doc::TrackId track, bool open);
  // GL.5 (ticket 2026-12-14_08-51-06): Ctrl+C on a groove block copies the groove its track plays (ViewContext::
  // grooveClipboard); Ctrl+V on another links that track to the same groove (Main), Ctrl+Shift+V gives it an
  // independent copy as a new named groove (TB.10: copied in another project, a link means this project's groove that plays
  // the same, or the copied one added to it). One undo step each; false (the reason in the status line): nothing done.
  bool copyGroove(doc::TrackId track);
  bool pasteGroove(doc::TrackId track, bool independent);
  void setAllFolded(bool folded);
  // CI.1: every band shown folded but those of `tracks`, which are unfolded (as showTracks opens them).
  void foldAllBut(std::span<const doc::TrackId> tracks);
  // BR22.A: a track clicked in the arrangement beside the floating circuit: its band framed, unfolded if it was folded.
  // A band unfolded only so folds again when the next track is shown; one the user unfolds (or folds: setBandFolded) is
  // theirs and stays. View state: no undo step.
  // CV.2 (the user, 2026-12-23: "if I click on audio track 3, it shouldn't show the entire DAW, it should only show audio
  // track 3 … if you control click on multiple tracks … they'll all appear in circuit view"): only their bands are there (a
  // group's with its members'), one framed, several (or none: the whole project) fitted. With allTracks the whole project
  // stays, the selected track's band framed.
  void showTracks(std::vector<doc::TrackId> tracks);
  void showTrack(doc::TrackId track) { showTracks({track}); }
  // The tracks shown (a group: with its members); empty: every track. Selecting tracks in the arrangement sets them, live
  // (followSelection), and showing the view does. A selection made in the circuit itself (selectHere, a gesture in a band's
  // lane), of tracks it shows, changes nothing about what it shows.
  std::span<const doc::TrackId> shownTracks() const noexcept { return shownTracks_; }
  bool showsTrack(doc::TrackId track) const;
  void followSelection();
  void followClick();  // IS.5: … or were clicked there and are what was selected: in the whole song the camera goes to them again
  template <class F>
  void selectHere(F&& select) {
    ownSelection_ = true;
    select();
    ownSelection_ = false;
    followed_ = selectedTracks();
  }
  // The arrangement's selected tracks (the selected track where it selects none of them, or another).
  std::vector<doc::TrackId> selectedTracks() const;
  bool selectsTrack(doc::TrackId track) const;  // it is one of them, or inside a group that is
  // "Show All Tracks" (a band's menu, the canvas's; for as long as the app runs): the whole project whatever is selected.
  bool allTracks() const noexcept { return allTracks_; }
  void setAllTracks(bool on);
  ui::Menu* openSpaceMenu(ui::Vec2 at);  // a right-click between and around the bands
  // A lane cable's tap: where it leaves its lane's top edge (world x; nullopt: back to the default, the lane's left end). One undo
  // step (doc::SetWireTap).
  bool setCableTap(doc::WireId wire, std::optional<float> worldX);
  // CB.1 (pq/views/circuit/ortho.h, doc::Wire::route): a signal cable's orthogonal path is arranged by dragging its
  // free segments (ProjectCanvas: hover lights the segment and shows the resize cursor of its free axis; the drag
  // moves it, snapping lightly beside the other segments and to its automatic place; the segments it meets make
  // room). routeCables: a drag's result (the canvas's endCableRoute: scene wires and their offsets) stored on their
  // document wires — one SetWireRoute, one undo step ("Route Cable"), a view-only change (no compile). False: nothing
  // to store (not a document wire's own stretch) or refused. resetCableRoute: one segment (`slot`) of model edge
  // `edge` back to automatic (a double-click on it). tidyCables: every offset of the selected cables — or, with none
  // selected, of every cable in the view — reset ("Tidy Cables", one undo step); routedCables: how many that would be.
  bool routeCables(std::span<const circuit::CircuitCanvas::CableRouted> routed);
  bool resetCableRoute(uint32_t edge, uint8_t slot);
  bool tidyCables();
  size_t routedCables() const;
  std::vector<doc::WireId> selectedCables() const;
  // FD.5 (doc lanes.h "Lane mask"): the lane mask of `module` (bit i of `off`: lane i is not processed; 0: every lane).
  // One undo step (doc::ops::setLaneMask): a double-click on a lane tab.
  bool setLaneMask(doc::DeviceId module, uint32_t off);
  // FD.10: a lane tab's menu — Reset Lane, Copy Lane to All, Reset All Lanes (doc::ops::resetLane …; one undo step each,
  // enabled while the module's controls have offsets there); the All tab's (lane kAllTab): Reset All Lanes.
  ui::Menu* openLaneTabMenu(doc::DeviceId module, uint32_t lane, ui::Vec2 at);
  // FD.12: the spread column's actions on module `module` (doc::ops::setLaneSpread / clearLaneSpread; one undo step
  // each; false: nothing to do or refused, with a status saying why). setSpreadShape also sets the tool's shape (what
  // the next spread gets); rerollSpread moves Random's seed on (doc::spreadNextSeed); clearSpread: the last control's,
  // or (`every`, or no last control) every control's.
  void toggleSpreadTool(doc::DeviceId module);
  bool setSpreadShape(doc::DeviceId module, doc::SpreadShape shape);
  bool rerollSpread(doc::DeviceId module);
  bool clearSpread(doc::DeviceId module, bool every);
  // The time ruler over the lanes (the arrangement's Ruler on the lanes' axis; null: none made).
  ui::Widget* ruler() const noexcept { return ruler_; }
  // TL.4: the compact ruler every lane's scrub strip is drawn with and pressed through (a hidden child of the canvas).
  ui::Widget* laneRuler() const noexcept { return laneRuler_; }
  // What band `b`'s lane shows: its clips meeting the time window, each with its world x span inside the lane.
  struct LaneClip {
    doc::ClipId clip;
    float x0 = 0, x1 = 0;
    bool audio = false;
  };
  std::vector<LaneClip> laneClips(uint32_t band) const;
  uint32_t laneAt(ui::Vec2 device) const;            // the band whose lane (TL.2: or sub-lanes) is under a device point (kNone: none)
  doc::ClipRef laneClipAt(ui::Vec2 device) const;    // the clip under a device point in a lane (invalid: none)
  // A clip's editor: the detail view shown in Clip mode on it (a MIDI clip: the piano roll; audio: the Clip View), the
  // clip selected in the arrangement, then onOpenClip (installProjectPatch: the editor takes the keyboard).
  void openClip(const doc::ClipRef& clip);
  std::function<void(const doc::ClipRef&)> onOpenClip;
  // The playhead the lanes draw (read while playing; empty when stopped).
  const std::optional<Ticks>& lanePlayhead() const noexcept { return playhead_; }

  // ---- lane editing (TX.lane-edit) ---------------------------------------------------------------------------------
  // A lane with a clip row is an editing surface of its track: the ARRANGEMENT's own editor and automation run there (one
  // selection, one clipboard, one undo history; src/arrangement/edit_surface.h) — a drag selects time, the clip gestures
  // are the arrangement's (title strip: move, Alt: copy, edges: trim, audio handles: fades / gain), the right-click menu
  // is the arrangement's (Insert MIDI Clip = Ctrl+Shift+M …) plus Automation Mode and the parameter drawn over the clips;
  // in automation mode (A) the chosen parameter's envelope is drawn and edited over the clips as in the arrangement. While
  // the last press was in a lane, the arrangement's edit chords (its keymap scope) act there (laneKey).
  uint32_t laneBodyAt(ui::Vec2 device) const;    // the band whose clip lane is under a device point (kNone: none)
  // A clip lane or (TL.2) an automation sub-lane is under a device point: a press there is the lane editing's.
  bool laneEditAt(ui::Vec2 device) const { return laneBodyAt(device) != kNone || subLaneAt(device) != kNone; }
  bool lanePointer(const ui::PointerEvent& e);   // a press / drag / release in a window (true: taken)
  bool laneDragging() const noexcept;            // a clip, time-selection, handle or breakpoint drag runs in a window
  bool laneHoldsMoves() const noexcept;          // ... and it is a gain or fade handle's (ui::Widget::holdsMoves)
  void laneHover(ui::Vec2 device, ui::Mods mods);  // the part a press would grab, highlighted (and laneCursor's)
  void clearLaneHover();
  ui::Cursor laneCursor(ui::Vec2 device, ui::Mods mods) const;
  bool laneKey(const ui::KeyEvent& e);           // an arrangement edit chord on the windows (true: it ran)
  // BR25.B: a click on a track's header or title strip selects it by the arrangement's rule (Editor::selectTrack: Shift all
  // up to it, Ctrl one more or less) and leaves the keys with the tracks (Ctrl+D, C, X, V, Delete) until the next press.
  // What the view shows stays (selectHere).
  void clickTrack(doc::TrackId track, ui::Mods mods);
  bool trackPicked(doc::TrackId track) const;    // it is what is selected (no clips, no time): drawn framed
  void damageHeaders();                          // … and that changed
  void laneAbort();                              // Esc / capture lost: the window's drag ends without an edit
  arrangement::EditSurface* laneSurface() const noexcept;  // null: no arrangement next to the view (tests)

  // ---- automation sub-lanes (TL.2, docs/plans/TL.md 8, 9) -----------------------------------------------------------
  // Under a band's lane, one sub-lane per parameter the ARRANGEMENT shows under its track (ArrangementAutomation's
  // per-track shown lanes and lane heights: one state, both views agree; a return / master too, shown here only), each as
  // wide as the lane, its height the arrangement's lane height (logical px = world units). They are lanes of the lane
  // surface (EditSurface::laneRows / laneRect): the same envelopes, edited by the same ArrangementAutomation (one
  // selection, one undo history). The band's header toggle (subLaneButtonRect) shows / hides them; a press on a control
  // in a band (a face's or panel's, a value block, the mixer's volume / pan / sends) asks for its parameter's automation
  // (ViewContext::showAutomation: the arrangement shows its lane, so the band does). None without an arrangement.
  struct SubLane {
    uint32_t band = kNone;
    doc::ParamRef param;
    uint32_t index = 0;    // among its track's shown lanes
    float y = 0, h = 0;    // world units (x: the lanes' range)
    uint32_t spec = 0;     // its entry of the shown set it was built from (TL.5: re-pointed in place)
  };
  std::span<const SubLane> subLanes() const noexcept { return subLanes_; }
  // TL.5: bumped whenever a sub-lane's parameter changes without a re-layout (a follow lane re-pointed to a parameter of
  // the same height: the bands keep their geometry, only what the sub-lane shows changes).
  uint64_t subLaneGeneration() const noexcept { return subLaneGen_; }
  // TL.5: the pin on sub-lane i's label (device px; nullopt: not drawn at this zoom). Filled red: a pinned lane (a click
  // unpins it); outlined: the track's follow lane (a click pins its parameter). As ArrangementAutomation::setPinned.
  std::optional<ui::Rect> subLanePinDevice(size_t i) const;
  bool toggleSubLanePin(size_t i);
  // The sub-lane under a device point (index into subLanes(); kNone: none). Its rect / the one showing `param` under
  // `track`'s lane, in device px (nullopt: not shown).
  uint32_t subLaneAt(ui::Vec2 device) const;
  ui::Rect subLaneDevice(size_t i) const;
  std::optional<ui::Rect> subLaneRect(doc::TrackId track, const doc::ParamRef& param) const;
  bool subLanesShown(doc::TrackId track) const;
  void showSubLanes(doc::TrackId track, bool on);
  void setSubLaneHeight(doc::TrackId track, const doc::ParamRef& p, float h);  // ArrangementAutomation::setLaneHeight
  // A press on control `b` (a face's, a panel's, a value block's): its parameter's automation shown (a device param
  // with a lane of its own; a native engine's inner instance has none). False: nothing to show.
  bool showControlAutomation(const doc::Binding& b);
  // `control`: the device control pressed for it (null: the track's mixer control, volume / pan / a send). TL.3: the
  // automation wire's source.
  bool showParamAutomation(doc::TrackId track, const doc::ParamRef& p, const doc::Binding* control = nullptr);

  // TL.3 THE AUTOMATION WIRE (SPEC §15 2026-11-08 "track lanes in the circuit view"): from the last control pressed in a
  // band whose automation sub-lane that press showed (a face's or panel's control, a value block, the mixer's volume /
  // pan / sends) to the nearest point of that sub-lane, clamped to the canvas's visible x range of it: a thin red
  // hanging lead with a soft glow (the cable look's catenary, its sag fading out as the chord turns vertical), drawn in
  // the canvas overlay. Draw-only (no document state, no undo). It follows the control as drawn now (a block dragged or
  // shifted, a fader's cap, a pan / zoom of the canvas, the band folded: the band's title strip) and the sub-lane (its
  // band's shift, resize, scroll). Gone while the sub-lane is hidden, the control's device is gone, after a press
  // elsewhere in the circuit (not on a lane: editing the envelope keeps it) and after Esc. A control inside a closed
  // group: the group's panel element showing it, else the group's block (its edge). Computed on paint only, while
  // there is a source (no cost otherwise; no allocation).
  struct AutomationWire {
    ui::Vec2 from{0.0f, 0.0f}, to{0.0f, 0.0f};  // device px: on the control's rim (a block's edge), on the sub-lane's edge
    ui::Vec2 centre{0.0f, 0.0f};                // the control's centre
    float radius = 0.0f;                        // its rim (device px; 0: a block's edge, a title strip)
    ui::Vec2 normal{0.0f, 1.0f};                // into the sub-lane at `to`
    ui::Rect lane{};                            // the sub-lane as drawn now (device px)
  };
  std::optional<AutomationWire> automationWire() const;
  bool automationWireSource() const noexcept { return autoWire_.has_value(); }
  void clearAutomationWire();
  // A left press in the circuit on model node `node` (kNone: none) and control `ctl` (unbound: none): the wire goes
  // unless the press is on its control or on the block drawing it (a drag of that block, the mixer's other controls).
  void automationWirePress(uint32_t node, const doc::Binding& ctl);

  // TL.6 automated controls follow the playhead (see "automated" above). refreshAutomation re-reads which params are
  // automated and which shown controls show them (a document, override or face change); applyAutomation moves them to
  // the envelope at the playhead (the timer's work; tests call it directly). automatedShown: the controls following
  // now (tests).
  void refreshAutomation();
  void applyAutomation();
  bool automationPolling() const noexcept { return autoFollow_.polling(); }
  size_t automatedShown() const noexcept { return autoControls_.size(); }
  // A shown control following its automation: on a face (checked against the canvas before use), of target `target`.
  struct AutoControl {
    enum class Kind : uint8_t { Panel, Meta, Mixer };
    Kind kind = Kind::Panel;
    Face* face = nullptr;
    uint32_t node = 0;      // its scene node
    uint32_t target = 0;    // index into autoFollow_.targets()
    uint32_t param = 0;     // Meta: the type's param index
    doc::Binding binding;   // Panel: the control
  };

  // ---- edits (each one undo step through pq::doc::ops / commands; false and the reason in the status line when it
  // could not be done) ---------------------------------------------------------------------------------------------
  bool connect(doc::DeviceId from, const std::string& port, doc::DeviceId to, const std::string& param);
  // MX.17: a new input of Math module `math` cabled into (to, param) inside it (doc::ops::addMathInput; one undo step).
  bool addMathInput(doc::DeviceId math, doc::DeviceId to, const std::string& param);
  // TMM.10-fix2: MIDI track `track`'s note source, its note output `port` (doc::kNoteOutputs), into `to`.`param`.
  bool connectNotes(doc::TrackId track, const std::string& port, doc::DeviceId to, const std::string& param);
  // `track`'s output into `target`: a group or the master (its output), a return (its send to 0 dB).
  bool routeTo(doc::TrackId track, doc::TrackId target);
  bool sendOn(doc::TrackId track, doc::TrackId ret);
  // TX.all-free: a cable with these ends (doc::ops::connect; doc::canonicalWire writes two main ports as kMainPort): a
  // device's port or a track's source → a device's param / input or a track's mixer. WI.3: refused (false, the status
  // line says why) when the ends' declared types clash (doc::declaredWireClash).
  // BR22.B: an end onto a group's offered Mix bar (param doc::kGroupMixSetting) makes its Mix block first (one step).
  bool connectEnds(doc::Wire ends);
  // BR22.B: the Mix block of user group `group`, which has none (its bar is offered: doc::offersGroupMix), at 100 %; its
  // control's binding (unbound: refused).
  doc::Binding makeOfferedMix(doc::DeviceId group);
  // A device into `track`'s main path at slot `index` (doc::ops::addDevice; kOffPath: unwired).
  bool addDevice(doc::TrackId track, const std::string& patch, uint32_t index = doc::kAppend);
  // TX.all-free: a block added to `track` unwired (placed under its path; it plays once a cable reaches it).
  bool addFreeDevice(doc::TrackId track, const std::string& patch);
  // TX.all-free: the blocks off their main paths (doc::ops::takeOffPath).
  bool takeOffPath(std::span<const doc::DeviceId> devices);
  bool moveDevice(doc::DeviceId device, doc::TrackId toTrack, uint32_t index);
  // TX.all-free: a block dropped on another band: to that track, off its path, placed at world point `at`.
  bool moveToTrack(doc::DeviceId device, doc::TrackId toTrack, graph::Point2 at);
  // TX.block-drag: a selection of blocks dropped on another band: all to that track (one undo step), each centred at
  // its `at`.
  bool moveToTrack(std::span<const doc::DeviceId> devices, doc::TrackId toTrack, std::span<const graph::Point2> at);
  bool toggleDevicesActive(std::span<const doc::DeviceId> devices);
  // The canvas selection: devices removed, modulation wires removed, sends to −∞, routes to Sends Only; one step.
  // BR21.D: `heal` (Delete) removes the devices as dissolve does — what fed a block's main input is wired to what its
  // main output fed, so the path through it stays connected; without (Ctrl+Delete) their cables simply go with them.
  bool deleteSelection(bool heal = true);
  bool toggleMute(doc::TrackId track);
  bool solo(doc::TrackId track, bool additive);
  // Value gestures (one store gesture each: begin … set* … end).
  void beginValueGesture(const char* label);
  void setVolume(doc::TrackId track, float db);
  void setPan(doc::TrackId track, float pan);
  // TX.pan-laws: the track's pan law menu (Balance, Constant Power, Linear, True Stereo; the current one checked) at
  // `at` (device px). A pick is one undo step ("Pan Law") and recompiles that track only.
  ui::Menu* openPanLawMenu(doc::TrackId track, ui::Vec2 at);
  std::vector<ui::MenuItem> panLawItems(doc::TrackId track);
  void setSend(doc::TrackId track, doc::TrackId ret, float db);
  void endValueGesture();
  void cancelValueGesture();
  // Nudges (view state; saved, not undoable): world units added to a band (track id) or a block (device id).
  // TX.block-drag: several at once (one re-layout); moved blocks are the lighter ones when they push others apart.
  void nudge(uint32_t entity, float dx, float dy);
  // BR22.B: a move by dx of top-level blocks stops at their bands' left edge (bandWall): the dx that is left of it.
  float heldAtWall(std::span<const uint32_t> entities, float dx) const noexcept;
  void nudge(std::span<const uint32_t> entities, float dx, float dy);
  // Reset Layout: every nudge's position (TX.resize: blocks keep their sizes; TX.mixer-look: placed mixers go back). IS.7b: in a
  // layout that has the places itself those put by hand, one undo step, and all is arranged afresh; resetIsland: a track's or a
  // group's own and all in it (doc::ops::resetCircuitLayout).
  void resetLayout();
  void resetIsland(doc::TrackId track);
  // IS.16: the islands another way, as good a one, in the same order, for the window as it is: one undo step. What the user has put
  // somewhere stays there, and so does the side every group's and the master's own row is on.
  void shuffleLayout();
  // ---- IS.7b: places by hand in a layout that has the rest (ProjectPatch::nudged off; island_places.cpp): edits of the document, one
  // undo step each (doc::SetCircuitPlaces). A block and a mixer stand so far from where their track's row begins (rowStart), whatever
  // is wired to them and whatever happens in the row; a track so far from the origin of the island it is in. dx, dy: world units.
  void moveByHand(std::span<const doc::DeviceId> devices, float dx, float dy);  // (those in a device group: nudge, view state)
  bool moveMixer(doc::TrackId track, float dx, float dy);
  bool moveIslands(std::span<const doc::TrackId> tracks, float dx, float dy);
  // `tracks` into `group` (none: the song), there before `before` (none: at the end): with `by`, so far from where they are now, else
  // where the layout puts them.
  bool moveTracksTo(std::span<const doc::TrackId> tracks, doc::TrackId group, doc::TrackId before, std::optional<graph::Point2> by);
  bool placedByHand(doc::PlaceKey key) const noexcept;
  // IS.16: the own row of a group or of the master (its sum, effects, mixer) goes to that side of its island, and stays on it whenever
  // that is arranged anew. What is there makes room, nothing else moves. One undo step.
  bool setMixerSide(doc::TrackId track, doc::RowSide side);
  // … so far from where it is: it stays there (a little off what it would only just touch), and is on the side that is.
  bool moveRow(doc::TrackId track, float dx, float dy);
  // TX.mixer-look: `track`'s mixer placed with its top-left at world point `at` (stored from its band's top-left corner,
  // doc::PatchNudge::mixerPlaced: view state, saved, not undoable; never above the band's title strip); unplaceMixer:
  // back to the band's top right (the layout's). False when nothing changed.
  bool placeMixer(doc::TrackId track, graph::Point2 at);
  bool unplaceMixer(doc::TrackId track);
  bool mixerPlaced(doc::TrackId track) const noexcept;
  // TX.resize (SPEC §15 2026-11-01 "resize, groups, and the free-device rack"): a device block's uniform scale — its face,
  // panel or plain block and everything on it in proportion (doc::PatchNudge::scale: view state like a nudge, saved with
  // the project, not undoable). setBlockScale clamps (clampBlockScale) and re-lays out (neighbours make room); false:
  // unchanged. 1 = its own size.
  float blockScale(doc::DeviceId device) const noexcept;
  bool setBlockScale(doc::DeviceId device, float scale);
  // TL.4: a track's mixer face scale (effective: metrics::kMixerScale times the track's stored factor), resized the same
  // way (S-drag; saved with the project like a block's scale).
  float mixerScale(doc::TrackId track) const noexcept;
  float mixerBaseScale() const noexcept;  // the default: metrics::kMixerScale, in the header column kColumnMixerScale (CI.3)
  bool setMixerScale(doc::TrackId track, float scale);
  // TX.orbit-ports (SPEC §15 2026-11-03): a block's main input / output pinned on its outline at `angle` (radians,
  // quantised to what a file keeps: doc::patchPinQuantise), or back to following its cables (unpinPort). View state like
  // a nudge (doc::PatchNudge's pins: saved, not undoable); re-lays out. false: unchanged.
  bool pinPort(doc::DeviceId device, bool input, float angle);
  bool unpinPort(doc::DeviceId device, bool input);
  bool portPinned(doc::DeviceId device, bool input) const noexcept;
  // TX.orbit-ports: Delete with the pointer on a cable deletes that cable (its document wire; one undo step). false: the
  // edge is no cable with a wire.
  bool deleteCable(uint32_t edge);
  // doc::kMinPatchScale … kMaxPatchScale; `snap`: to kBlockScaleStep (Shift while dragging); else whole percent, with a
  // detent at 1 (within kBlockScaleDetent).
  static float clampBlockScale(float scale, bool snap) noexcept;
  static constexpr float kBlockScaleStep = 0.25f;
  static constexpr float kBlockScaleDetent = 0.04f;

  // The selected devices / tracks (from the canvas selection, and a selected group's capsule), for tests and the menus.
  std::vector<doc::DeviceId> selectedDevices() const;
  // MD.1: the selected cables (their document ids) and the modulation focus they and the selected blocks give
  // (ViewContext::setModulationFocus; set only when the selection's ids changed, so a rebuild that restores it is no
  // change).
  std::vector<doc::WireId> selectedWires() const;
  void syncModulationFocus();

  // ---- TX.node-menu (see the file comment; each one undo step; false + the reason in the status line when refused) -----
  // What a menu choice places: a catalog entry (circuit::NodeItem and its id) or a typed spec (NodeItem::Spec).
  struct NodeChoice {
    circuit::NodeItem item = circuit::NodeItem::Spec;
    std::string id;
    std::string name;
    std::string equation;  // CB.2: a Math module (item Module, id "math") typed with this equation in the same step
  };
  static NodeChoice choiceOf(const circuit::NodeEntry& e);
  static NodeChoice specChoice(std::string spec);
  // CB.2 (user 2026-12-09: "typing in 'zX' in tab menu while hovering over a cable should give you the option to just
  // append a z-x delay to that cable"): the delay a node-menu query names — `z5`, `z-5`, `z^-5`, `z⁻5` (superscript
  // digits too; any case, spaces around ignored) — 1 … doc::kMathMaxDelay samples; 0: the query is no delay (`z`,
  // `z0`, anything else). delayChoice(n): the Math module whose equation is the single delay `A[-n]` (what the
  // equation lowers to today: z1 for 1, a fixed delay line beyond), placed or inserted as any module is.
  static uint32_t delayQuery(std::string_view query) noexcept;
  static NodeChoice delayChoice(uint32_t samples);
  // BR17.F (ticket 2026-12-17_19-08-54): a node-menu query `y=<expr>` (also `y = …`) names a Math module set to that
  // equation: mathQuery gives its canonical text ("" : not such a query, or the equation does not parse), mathChoice
  // the module placed (spawned at the pointer, or into the cable the menu was opened over).
  static std::string mathQuery(std::string_view query);
  static NodeChoice mathChoice(std::string equation);
  // How a spawned node arrives wired: from an output (a device's port, or a MIDI track's note output) into its main
  // input, or its main output into a param (or input) of a device.
  struct SpawnLink {
    enum class Kind : uint8_t { None, FromOutput, IntoParam };
    SpawnLink() {}  // (written out: clang takes no `= {}` of a nested aggregate with default values inside this class)
    Kind kind = Kind::None;
    doc::DeviceId device;  // FromOutput: the source (invalid with `notes`); IntoParam: the target
    std::string port;      // FromOutput: the output; IntoParam: the param or input
    doc::TrackId notes;    // FromOutput: a note source's track
    std::optional<float> tap;  // TL.1: with `notes`, where the cable leaves its lane (band-local; doc::Wire::tap)
    bool loose = false;    // CD.1: None: stays unwired wherever it lands (nobody points there: the pointer is off the canvas)
  };
  // Places `c` at world point `at` (see "node menu" above), wired by `link`. The new device (invalid: refused).
  // bug-spawn-resize (every spawn: here, insertOnEdge / insertVca, insertVcaAtPort): the new block is the same size on
  // screen at any zoom (spawnScale), lands at `at` — if it would overlap a block there, at the nearest free spot
  // (freeSpotFor), nothing else moves for it — and the blocks already there keep their places (keepPlaces: a block that
  // joins the main path or a capsule's circuit shifts no other block's slot).
  doc::DeviceId spawnNode(const NodeChoice& c, graph::Point2 at, const SpawnLink& link = {});
  // A spawned block's scale: its own size at zoom 1 (kSpawnRefZoom), so the same size on screen at the zoom now —
  // kSpawnRefZoom / zoom, clamped to doc::kMinPatchScale … kMaxPatchScale (0.05 … 3: from zoom 1/3 down a spawn is 3×,
  // the largest a block can be resized to) and rounded as clampBlockScale (whole percent, the detent at 1).
  float spawnScale() const noexcept;
  static constexpr double kSpawnRefZoom = 1.0;
  // Where each device block is relative to what holds it: a band's block from the band's top-left (Band::x0, y), a
  // capsule's member from the capsule's frame before it grew (Node::frameX0 / Y0); an opened capsule by that frame too.
  struct Place {
    uint32_t device = 0;
    float x = 0.0f, y = 0.0f;
  };
  std::vector<Place> places() const;
  // After a change that shifts the layout's slots (a block of the main path or of a capsule's circuit added, a face
  // stretched): every block of `before` still there back where it was relative to its holder, through its nudge (whole
  // units; view state), one re-layout (no overlap check in it). True: some moved back.
  bool keepPlaces(const std::vector<Place>& before);
  // BR.M: a re-layout after a document change holds the top-level blocks shown before it where they were (rebuild: a
  // dissolve, a delete, their undo / redo move no other block). A block is held only while it stays on the same band,
  // top level, on a band that gained no block new to it (seenBlocks_) and whose blocks changed (one went or came back)
  // or — BR.Z — whose cables did (a cable deleted or drawn, a block going off or onto its path with it: bandCables;
  // not when one of its blocks changed size in the same change: that band lays out afresh).
  struct Held {
    uint32_t device = 0, track = 0;  // device 0: the band's mixer (BR.Z)
    float x = 0.0f, y = 0.0f;  // from its band's top-left
    float w = 0.0f, h = 0.0f;  // BR.Z: its size as shown (an opened group: its frame's)
  };
  using BandCables = std::unordered_map<uint32_t, std::vector<uint32_t>>;  // track id → its top-level cables' wire ids, sorted
  std::vector<Held> heldPlaces() const;
  BandCables bandCables() const;
  // Nudges the moved ones back (no re-layout); true: some moved.
  bool holdPlaces(const std::vector<Held>& before, const BandCables& cablesBefore,
                  const std::unordered_map<uint32_t, float>& heightsBefore);
  void noteSeenBlocks();  // seenBlocks_ += the top-level blocks of patch_
  // BR.H: how many world units one unit of block `entity`'s stored place is (Node::frameScale; 1 for a band or a block
  // outside any group).
  float placeUnit(uint32_t entity) const noexcept;
  // BR.H: the last build's places of group members that have none stored (pendingPlaces_) into the store — on a
  // document change, before a move or a push: from then on they stay where they are shown.
  // IS.8c: `only`: of the members of these groups (0: the blocks that are in none).
  void commitPlaces();
  void commitPlaces(std::span<const uint32_t> only);
  // IS.8c: group `turned` opens or closes: a group around it whose blocks are all where the app has put them is laid out
  // afresh, by what is open in it then (doc::PatchNudge::byHand), not by what was opened before.
  void layAnewAround(doc::DeviceId turned);
  // BR.H: opened group `group`'s frame moved (its own place) so its top-left is at world `topLeft` again (an S-resize
  // holds it there); re-laid out. False: it is there (within half a unit) or not shown.
  bool holdFrame(doc::DeviceId group, graph::Point2 topLeft);
  // IS.3: what the project remembers of the tracks and blocks here (sizes, pins, folds, places): the one way to it.
  SavedPlaces saved() const;
  // Where a block placed at world point `at` goes: its track, the capsule (innermost opened one under it; the group
  // panel's group) and the band. False: no track to place it on.
  bool placeTarget(graph::Point2 at, doc::TrackId& track, doc::DeviceId& group, uint32_t& band) const;
  // Over a cable (a model edge): `c` between its ends; Z: a VCA at 1. bug-spawn-resize: at world point `at` (where Tab
  // or Z was pressed: the pointer on the cable), else at the middle between the cable's ends.
  bool insertOnEdge(uint32_t edge, const NodeChoice& c, std::optional<graph::Point2> at = {});
  bool insertVca(uint32_t edge, std::optional<graph::Point2> at = {});
  // BR.AB / BR.AC (bug 2026-12-10_17-36-32: "connect wire to wire which merges with a vca"; the user: "two signals
  // going into a single vca would just act as a sum"): a cable dragged out of an output and dropped on a cable
  // (anywhere along it but its jacks): a VCA goes into that cable as insertVca puts one there (where the cable went: its
  // source → the VCA → its target, a path link staying a path; at world point `at`, its knob at the default × 1) and
  // the dragged output (`merge`: FromOutput's fields) is wired into the VCA's In as well, where cables sum: out = the
  // cable's signal + the dragged one. One undo step. False: nothing done (the status line says why).
  bool insertVcaMerge(uint32_t edge, const SpawnLink& merge, graph::Point2 at);
  // bug-wire-cut: Z over an input port (model node `node`'s input `port`: a pin, a face's / panel's control, a mixer's
  // input) with cables into it: ONE VCA module (at 1) beside the port on its input side (its output there; the overlap
  // rule makes room), every cable that went into the port now goes into the VCA's main input, the VCA's output into the
  // port (a main-path cable among them stays a path through the VCA). In the innermost group holding all those cables
  // (doc::wireContainer). One undo step. False: nothing done (no cable into it: the status line says so).
  bool insertVcaAtPort(uint32_t node, uint32_t port);
  // The document wires of the cables into model node `node`'s input `port` a node can go into (Z, Tab), once each.
  std::vector<doc::WireId> cablesInto(uint32_t node, uint32_t port) const;
  // CD.1 ("into the path", above): `devices` go to `at` (doc::ops::placeInSeries), dropped (dx, dy) world units from where
  // they are drawn; the row makes room. One undo step. False: nothing done.
  bool placeInSeries(std::span<const doc::DeviceId> devices, const doc::ops::SeriesPlace& at, float dx, float dy) {
    return placeInSeries(devices, at, dx, dy, nullptr);
  }
  // Whether that edit would do anything (each place is tried once per document and set of blocks: a drag asks per move).
  bool fitsInSeries(std::span<const doc::DeviceId> devices, const doc::ops::SeriesPlace& at) const;
  uint64_t seriesEdits() const noexcept { return seriesEdits_; }  // times such an edit was worked out, but for a copy's (tests)
  // Whether a cable is on a main input or output of one of `devices`.
  bool inSeries(std::span<const doc::DeviceId> devices) const;
  // Delete (BR21.D; the node menu's Delete): `device` goes, its main input's sources wired to its main output's targets.
  bool dissolve(doc::DeviceId device);
  // The menus: spawn at device point `at` (wired by `link`; its filter from the link), or insert on `edge`.
  circuit::NodeMenu* openSpawnMenu(ui::Vec2 at, const SpawnLink& link = {});
  // TX.node-menu-fix1: while a node menu is open, where its choice goes (world units; drawn as a marker), else nullopt.
  const std::optional<graph::Point2>& spawnMark() const noexcept { return spawnMark_; }
  circuit::NodeMenu* openInsertMenu(uint32_t edge, ui::Vec2 at);
  // BR.AF: the sample slot under device point `pos` — a drum pad, a Sampler's well (Face::sampleTargetAt) — as the
  // Sampler group a file goes to (invalid: none). Tab there opens the sample picker (views::openSamplePicker, the
  // arrangement's) whose choice loads that slot through the drop's path (loadSampleFiles); null: no slot there.
  doc::DeviceId sampleSlotAt(ui::Vec2 pos) const;
  SamplePicker* openSamplePickerAt(ui::Vec2 pos);
  // BR.AF: audio files placed as a drop at world point `at` on `track` places them (into `replace` when valid): probed,
  // then dropSamplers, one undo step. The canvas drop, the slot picker and the node menu's Samples tab all come here.
  void loadSampleFiles(std::vector<std::string> audio, graph::Point2 at, doc::TrackId track, doc::DeviceId replace);
  // BR.AF: the node menu's Samples tab: a Sampler loaded with `path` placed at world point `at` (a drop there).
  void placeSampleAt(const std::string& path, graph::Point2 at);

  // ---- SM.8: audio files dropped on the circuit (docs/plans/SM.md "Decisions", Drop) --------------------------------
  // Audio files (Explorer or the browser) dragged over a band's circuit (any band: MIDI, audio, return, master; not its
  // lane, where they are clips: the lane drop) place one Sampler group per file there, the first centred on the drop
  // point, each further one under the previous. On a MIDI band whose main path holds no block the first goes onto the
  // path (notes → sampler → mixer: ops::pasteBlocksAtNotes); everywhere else it lands unwired. Dropped on a Sampler the
  // first file replaces its sample (ops::setSamplerSample). One undo step per drop. Each sampler's root and slices
  // follow from the sample's analysis (SampleAnalysis::whenAnalysed: the detected pitch, unpitched 261.63 Hz; a slice
  // at 0 and at every transient), dispatched into the drop's step while nothing else happened in between.
  struct SampleDropHover {
    bool on = false;
    graph::Point2 at{0.0f, 0.0f};  // world: where the first sampler's centre goes
    uint32_t band = kNone;
    doc::DeviceId replace;         // a Sampler under the pointer (its sample is replaced); CV.2: or a Convolution
                                   // Reverb (the first file is its IR: ops::setConvolutionIr, one undo step)
    uint32_t files = 0;            // the audio files dragged
  };
  const SampleDropHover& sampleDropHover() const noexcept { return sampleHover_; }
  // The Sampler group `device` is, or whose engine it is (invalid: neither).
  doc::DeviceId samplerOf(doc::DeviceId device) const;
  // The drop itself (probed files, Ready): the samplers made or changed, in file order (empty: refused, the reason in
  // the status line).
  std::vector<doc::DeviceId> dropSamplers(std::span<const ProbedFile> files, graph::Point2 at, doc::TrackId track,
                                          doc::DeviceId replace);
  // The main input / output of a device as it is now ("" = none), from its patch's signature (catalog facts).
  circuit::MainPorts mainPorts(doc::DeviceId device) const;
  // Push-apart — TX.block-drag: BLOCKS NEVER OVERLAP, one rule for every block. After every re-layout (a move, a drop, a
  // spawn, a resize, a nudge, a layout change: each rebuild of the model; not while a block is being dragged or resized,
  // whose release settles), blocks of one level (a band's blocks outside capsules; an opened capsule's members) that
  // overlap (closer than kPushDetect: 0, their rects share area; touching is not overlapping) are separated to kPushGap (solved at once along each pair's axis of least overlap, shared by mass:
  // a block's area, a just-moved block a quarter of it so it gives way most, a just-resized one kResizedMass times: it
  // holds its place; only overlapping pairs move — two blocks nearer than the gap but apart stay (bug-spawn-resize);
  // the band's source, mixer, Out and a capsule's terminals stand, its title strip is a wall) and each glides there as a
  // critically damped spring (≈ 0.3 s; nudges, view state), one re-layout per frame while it runs. A capsule or band
  // that grows into others is settled by the next round (IS.8c: at most kPushCascade rounds for each level after one change;
  // one that still overlaps then is left alone until something in it changes, and only that one). Then no frames.
  // A push no gesture caused (a project opened with overlapping blocks) moves them without marking the project changed.
  // Off (tests, scenes): at once. Every device block moves, including chain blocks, opened capsules and opened devices
  // (TX.all-free: every block is free; Q205's "only free blocks" is gone).
  bool pushing() const noexcept { return !push_.bodies.empty(); }
  void setPushAnimated(bool on) noexcept { pushAnimated_ = on; }
  static constexpr float kPushGap = 12.0f;     // world units between blocks pushed apart
  static constexpr float kPushDetect = 0.0f;   // closer than this is an overlap (well under the gap: no re-push)
  static constexpr uint32_t kPushCascade = 4;
  static constexpr float kResizedMass = 1.0e6f;  // a just-resized block's mass factor (its share of a separation ≈ 0)
  uint64_t pushFrames() const noexcept { return push_.frames; }
  uint64_t pushes() const noexcept { return push_.count; }  // pushes started (tests)
  // The rule's check now (a gesture that deferred it ends: an S-resize's release); true: a push started.
  bool settleOverlaps();
  // A push still gliding lands at once (a block drag starts: it moves the blocks from where they end).
  void landPush();
  // The blocks closer than kPushDetect at one level now (world units; tests): pairs of device ids.
  std::vector<std::pair<doc::DeviceId, doc::DeviceId>> overlappingBlocks() const;

  // ---- TX.groups (doc::ops::groupInCircuit / ungroupInCircuit; one undo step each; false + the reason in the status
  // line when refused) -----------------------------------------------------------------------------------------------
  // BR22.B: the group's blocks are packed (packBlocks), its frame where they were; an undo puts them back.
  bool groupDevices(std::span<const doc::DeviceId> devices);
  bool ungroup(doc::DeviceId group);
  bool groupSelection();    // Ctrl+G: the selected devices
  bool ungroupSelection();  // Ctrl+Shift+G: the selected groups (or the groups of the selected members)
  // A device into a group (invalid: out of its group; a device of the series leaves it first): one undo step.
  bool setDeviceGroup(doc::DeviceId device, doc::DeviceId group);
  // The same for a block dropped out of its group, or into circuit area `group`: its centre at world point `at`, then the
  // overlap rule. (AQ.7: not in between: the slot the block gets first may be another block's, and the push that parts
  // the two took it back there from where it was dropped.)
  bool regroupAt(doc::DeviceId device, doc::DeviceId group, graph::Point2 at);
  // BR.H (user 2026-11-20: "highlighting a few modules and trying to put them into the instrument group should shrink
  // them down and try to fit them in"): blocks dropped into opened group `group` (world move dx, dy: where the drag
  // left them) join it — one undo step — keeping their arrangement, scaled by one factor so they fit the group's inner
  // area (its members' room: the frame less its margins), centred where they were dropped as far as that fits; never
  // below kFitMinScale (the group grows to hold them then) nor above their own size. Their cables to blocks outside
  // become crossings of its frame, as any cable into a group. False + the reason in the status line when refused.
  bool moveIntoGroup(std::span<const doc::DeviceId> devices, doc::DeviceId group, float dx, float dy);
  // IS.7a: `devices` (blocks, opened groups) onto `track` and there into the opened `group` (none: the track itself), each with its
  // middle at at[i] where the user has the places; out of the groups they are in. One undo step.
  bool moveToIsland(std::span<const doc::DeviceId> devices, doc::TrackId track, doc::DeviceId group, std::span<const graph::Point2> at);
  // … copies of them: into the path at `at` when that is valid, else onto `track`, into `group`, `dx`, `dy` from the originals. What
  // was made (the top-level blocks), selected; empty: nothing (the status line says why).
  std::vector<doc::DeviceId> copyToIsland(std::span<const doc::DeviceId> devices, const doc::ops::SeriesPlace& at, doc::TrackId track,
                                          doc::DeviceId group, float dx, float dy);
  // Whether they are taken there (tried on a copy of the document, kept per place while the document and the blocks are the same).
  bool fitsOnIsland(std::span<const doc::DeviceId> devices, doc::TrackId track, doc::DeviceId group, bool copies) const;
  // BR.H / BR.J: of a dropped block's size before — the user's "the smallest shrink should be 0.1x" (Q?-BR.H-a).
  static constexpr float kFitMinScale = 0.1f;
  // ---- GU.2: copy / paste of blocks (doc::ops::copyBlocks / pasteBlocks; ViewContext::blockClipboard) and group
  // presets. Ctrl+C copies the selected blocks (a group with everything inside it) and the wires among them; Ctrl+V
  // pastes a fresh copy at the pointer — into the innermost opened capsule under it (or the group panel's group), else
  // free on the band under it — one undo step, the pasted blocks selected. "Save as Group Preset" (a group's block menu)
  // writes it to the User Library (Groups/<name>.pqpreset); the node menu spawns it like any preset.
  bool copyBlocks(std::span<const doc::DeviceId> devices);
  // CX.1, Ctrl+X: copyBlocks of the selected blocks, then deleteSelection(true). False: nothing selected, or not copied.
  bool cutSelection();
  bool copySelection();
  bool pasteAt(graph::Point2 at, bool loose = false);  // loose: as SpawnLink::loose
  // DU.1: Ctrl+D — a copy of the selected blocks (groups with everything inside them, the wires among them) on the same
  // track and in the same group, each placed as far right of its original as the selection is wide (+ a gap), one undo
  // step, the copies selected (the clipboard untouched).
  bool duplicateSelection();
  bool saveGroupPreset(doc::DeviceId group);
  // SV.1b: Ctrl+R, the block menu's Rename — a type-in over the block's title; Enter or a click elsewhere is one undo
  // step (doc::ops::renameDevice), Esc leaves the name. The selection: exactly one block or opened group.
  bool renameBlock(doc::DeviceId device);
  bool renameTrack(doc::TrackId track);  // IS.8: over its island's name
  bool renameSelection();
  // An opened group's capsule (its contents placed inside) or a closed block (a miniature): view state of the session.
  void setGroupOpen(doc::DeviceId group, bool open);
  bool groupOpen(doc::DeviceId group) const noexcept;
  // An opened capsule is no scene node (its contents are): pressing its frame selects the group here (cleared by any
  // other press); its frame is outlined while selected.
  void selectGroup(doc::DeviceId group);
  doc::DeviceId selectedGroup() const noexcept { return selectedGroup_; }

  // ---- GU.5: panel windows and send-to-panel (docs/plans/GU.md "Panels and the panel window"; pq/views/panel/
  // panel_window.h). The main view only (an embedded view has none). ------------------------------------------------
  // A group's panel window: opened by the button in its capsule's title strip (or its block menu's Panel Window),
  // floating over the canvas; its place, size, mode and minimised are view state (doc::ViewState::panelWindows).
  bool setPanelWindowOpen(doc::DeviceId group, bool open);
  bool togglePanelWindow(doc::DeviceId group);
  bool panelWindowOpen(doc::DeviceId group) const noexcept;
  panel::PanelWindow* panelWindow(doc::DeviceId group) const noexcept;  // null: not open
  panel::PanelWindow* panelWindowAt(ui::Vec2 device) const noexcept;    // the topmost open window there
  // The control selected in the circuit: the last control pressed on a face or panel (a closed group's panel: the
  // control inside it), else the one control of a block pressed (a value block). Unbound: none.
  const doc::Binding& selectedControl() const noexcept { return selectedControl_; }
  void setSelectedControl(doc::Binding b);
  // The control under device point `pos` (a face's or panel's control, a param pin; a value block's own), unbound: none.
  doc::Binding controlAt(ui::Vec2 pos) const;
  // A block's controls (its params) or, `outputs`, its outputs: what a block sent to a panel becomes.
  std::vector<doc::Binding> controlsOf(doc::DeviceId device) const;
  // The group a control of `device` is sent to: the innermost group around it whose window is open, else the
  // outermost group around it (invalid: it is in no group).
  doc::DeviceId panelGroupFor(doc::DeviceId device) const;
  // Bindings added to `group`'s panel as elements of their default kinds (panel::defaultElement; the first centred at
  // `panelAt`, panel units, when given): ONE undo step; the window opens on them (selected). Bindings outside the group
  // are refused (false + the status line says why).
  bool sendToPanel(doc::DeviceId group, std::span<const doc::Binding> bindings, std::optional<ui::Vec2> panelAt = {});
  // P / a window's +: the selected control (else the selected blocks' controls) to `group`'s panel (invalid: the
  // control's panelGroupFor).
  bool sendSelectionToPanel(doc::DeviceId group = {});
  // A drag from the circuit released over a window: blocks (their controls), an output (a mod source), a control
  // (W-drag out of it) — sent to that window's group at the drop point.
  bool dropOnPanelWindow(panel::PanelWindow& w, std::span<const doc::Binding> bindings, ui::Vec2 at);
  // A drag from the circuit is over device point `pos` (a window there is highlighted as the drop target); off: none.
  void setPanelDropHover(ui::Vec2 pos, bool on);
  // LINK LINES (in the circuit, under the windows; the panel shows no wires): from a window's element to the control
  // it is bound to — every element's while its group is selected in the circuit or its window is the active one (the
  // last press was in it), else only the hovered element's. Device px.
  struct PanelLink {
    ui::Vec2 from{0.0f, 0.0f}, to{0.0f, 0.0f};
    doc::DeviceId group;
    uint32_t element = 0;  // its id
  };
  std::vector<PanelLink> panelLinks() const;
  // Where a binding's control is drawn in the circuit now (world units; its rim's radius in `radius`): a face's or
  // panel's control, a pin, a closed group's panel element, else its block's centre. nullopt: not drawn.
  std::optional<graph::Point2> controlWorld(const doc::Binding& b, float* radius = nullptr) const;
  // The control's place on the screen (device px: its centre and its rim's radius; TL.3's automation wire). nullopt: not
  // drawn.
  std::optional<std::pair<ui::Vec2, float>> controlDevice(const doc::Binding& b) const;
  // The panel-window button in an opened capsule's title strip (world units).
  static LaneRect panelButtonRect(const Node& capsule) noexcept;
  // IS.8: an island's stand right of its name, `labelScale` times their size: as large as the name, but never too small to hit
  // while the group is wide enough on the screen. The i-th of them (0: its panel window's, 1: Bypass), and the last, which closes it.
  float labelScale(const Node& capsule) const noexcept;
  LaneRect labelButton(const Node& capsule, int i) const noexcept;
  LaneRect closeButtonRect(const Node& capsule) const noexcept;
  // BP.1 (docs/plans/TD.md "BP.1"): the BYPASS BUTTON of a module's face (Node::bypassable; world units): the hit box in
  // `out`, false when node `n` has none. It sits at the face's top right — in the title strip's right end where the face
  // has one (an opened capsule: left of its panel-window button; a plugin's editor or plugin face: left of the strip's
  // own buttons), else in the face's top-right corner (Node::bypassHover: a compact face shows it on hover only). The
  // chain activator's look (a small square, lit while the module is active); none on the group whose circuit an embedded
  // view shows (the Device view's title bar has its activator). A press: bypassPress.
  bool bypassButton(const Node& n, LaneRect& out) const noexcept;
  // The button of model node `node` pressed: ops::toggleDevicesActive on it, or on the selection when it is part of it
  // (one undo step). False: nothing changed.
  bool bypassPress(uint32_t node);
  // SV.2 (chain_buttons.cpp): a rack's chain — the rect of its M (`solo`: S) on its block (world units; false: no chain, or no
  // Bypass button to stand beside). A press turns it over on that chain, and to the same on every selected chain when it is one
  // of them (ops::setChainActive / setChainSolo, one undo step; `add`: beside the chains that are soloed). appendChainItems:
  // the same two in the menu of model node `node`, a chain or a chain's Mixer group.
  bool chainButton(const Node& n, bool solo, LaneRect& out) const noexcept;
  bool chainPress(doc::DeviceId chain, bool solo, bool add);
  void appendChainItems(std::vector<ui::MenuItem>& items, uint32_t node);
  void paintPanelLinks(ui::PaintContext& ctx);  // (the canvas's overlay)
  void paintMidiMap(ui::PaintContext& ctx, ui::FacePainter& p);  // MM.1 (within paintPanelLinks)
  void paintAutomationWire(ui::PaintContext& ctx);  // TL.3 (the canvas's overlay)
  void paintLaneDrop(ui::PaintContext& ctx);        // TX.lane-drop: a drop's ghost clips over the lanes (the overlay)
  void paintSampleDrop(ui::PaintContext& ctx);      // SM.8: where a dragged sample's sampler goes (the overlay)

  // Menus: the band's (add device, focus, reset layout), a block's (delete, (de)activate, open, expand), a wire's.
  ui::Menu* openBandMenu(uint32_t band, ui::Vec2 at);
  ui::Menu* openNodeMenu(uint32_t node, ui::Vec2 at);
  ui::Menu* openWireMenu(uint32_t edge, ui::Vec2 at);
  // RT.3: an Audio In terminal's menu (model node `node`): Audio From and its channels (pq/views/mixer/audio_from.h, the
  // arrangement's and the mixer's menus).
  ui::Menu* openAudioInMenu(uint32_t node, ui::Vec2 at);
  // The params of block `toNode` a wire from `from`.`port` (or, `notes` valid, from that track's note output `port`)
  // can drive; choosing one connects it.
  ui::Menu* openParamMenu(doc::DeviceId from, const std::string& port, uint32_t toNode, ui::Vec2 at, doc::TrackId notes = {});

  // ---- sources and hooks --------------------------------------------------------------------------------------
  void setMeterSource(MeterSource* source);
  MeterSource* meterSource() const noexcept { return meters_; }
  // Per-device CPU cost labels (T4.13; Q134 item 8): the app's ProjectLink. Shown on request (the band menu's Show CPU
  // Cost): metering on, polled at kCostPollSeconds while shown and live, each device labelled with its ns per sample
  // over its block; off: metering off, nothing polled.
  static constexpr double kCostPollSeconds = 0.25;
  void setCostSource(DeviceCostSource* source);
  DeviceCostSource* costSource() const noexcept { return costSource_; }
  void setShowCosts(bool on);
  bool showCosts() const noexcept { return showCosts_; }
  // The label of model node n (its ns per sample, smoothed), or < 0 for none.
  float deviceCost(uint32_t node) const noexcept { return node < costs_.size() ? costs_[node] : -1.0f; }
  void pollCosts();
  // Set by installProjectPatch: hides the other views of the track area (the mixer) when this one is shown.
  std::function<void()> hideOthers;
  // CW.1 (pq/views/project_patch/circuit_window.h): the circuit in a floating window. The view's home is its slot over
  // the track area (setHome; installProjectPatch). While `floats` returns true, setShown(true) calls placeFloating(true)
  // — the window opens and this view moves into it, the arrangement stays where it is (no morph) — and setShown(false)
  // placeFloating(false): the window closes, the view goes home (hidden) and floatingClosed() does what hiding does
  // (× and Esc on the window end there too). shown() holds in the window as at home.
  std::function<bool()> floats;
  std::function<void(bool on)> placeFloating;
  void floatingClosed();
  void setHome(ui::Widget* slot) noexcept { home_ = slot; }
  ui::Widget* home() const noexcept { return home_ != nullptr ? home_ : parent(); }
  bool floating() const noexcept { return home_ != nullptr && parent() != nullptr && parent() != home_; }
  // T4.8 hook: racks are devices whose block will open to their chains; until then a rack is a block like any device.

  // TMM.4: the voice reader of a meta instance's face ((device, path); "" = a chain meta device), or null (no dots).
  // The app binds TMM.2's voice taps here; scenes and tests bind synthetic voices. Changing it: rebindFaces().
  std::function<VoiceTapReader*(doc::DeviceId device, std::string_view path)> faceVoices;
  void rebindFaces();
  // TMM.5: a reader may have become live (the host saw new voice records: a note while nothing animated). The view
  // also wakes its faces while the transport plays (each playhead refresh, when no face timer runs).
  void wakeFaces();
  // TX.cables: what the canvas's cables glow with — per scene wire 0 … 1 (a wire into a param: its modulation sweep; an
  // audio or note path: its track's peak level), and whether a source may be live (the meters, the modulation taps).
  void cableLevels(std::span<const uint32_t> wires, std::span<float> levels);
  bool cableSignalLive() const;


  // The hovered wire's readout (what the overlay draws; tests).
  struct Readout {
    uint32_t edge = kNone;
    std::string title, value;
  };
  const Readout& readout() const noexcept { return readout_; }

  struct Stats {
    uint64_t rebuilds = 0;       // lower + model + scene
    uint64_t repaints = 0;       // document changes that only repainted
    uint64_t valueRepaints = 0;  // … and of those the ones that repainted only the faces that show the value (damageValues)
    double lastRebuildMs = 0.0;  // the last rebuild's wall time (lower + model + scene)
    double lastLowerMs = 0.0;    // PF.2: its lowering's part (0: none, or the link's lowering taken)
    uint64_t sharedLowerings = 0;  // PF.2: rebuilds that took the playback link's lowering instead of lowering
    uint64_t morphFrames = 0;
    double lastMorphPaintMs = 0.0;
    uint64_t reroots = 0;  // MX.18: times the view changed the interior it is rooted in (a rebuild each)
    // Re-layouts without a lowering (a lane resize, a fold, a nudge) and the last one's wall time; playhead reads while
    // playing; lanes painted (with their clips).
    uint64_t relayouts = 0;
    double lastRelayoutMs = 0.0;
    uint64_t playheadReads = 0;
    uint64_t lanesPainted = 0;
    uint64_t rescales = 0;  // TX.resize: block scale changes (each a re-layout)
    uint64_t relabels = 0;  // SW.P2: track name / colour edits written into the shown model (no rebuild)
  };
  const Stats& stats() const noexcept { return stats_; }
  // PF.2: what a build keeps for the next (the opened groups' layouts: hits / misses, tests).
  const ModelCache& layoutCache() const noexcept { return layoutCache_; }
  // SW.P3 (tests: the oracle of what a build keeps): the model and scene built again from nothing kept (no ModelCache:
  // no group layouts, no document-derived tables), the lowering and the view state as they are.
  void rebuildFresh() {
    layoutCache_ = ModelCache{};
    relayout();
  }

  // ---- widget ---------------------------------------------------------------------------------------------------
  void arrange(ui::LayoutPass& pass) override;
  void paint(ui::PaintContext& ctx) override;
  void onFrame(double now) override;
  void onTimer(uint32_t id) override;

  // Internal (the canvas).
  // The track of band `b` in the current document (null: gone). O(1) after the first call per document version (a
  // per-snapshot table: painting never walks the track tree per band).
  const doc::Track* bandTrack(uint32_t b) const noexcept;
  // T5.x-one-circuit: the tuning band `b`'s track plays in (Inherit resolved; the same table as bandTrack), for its
  // lane's note previews; and the arrangement next to this view (its clip previews and audio layouts), or null.
  const doc::TuningDef* bandTuning(uint32_t b) const noexcept;
  ArrangementView* arrangement() const noexcept;
  doc::Snapshot shownSnapshot() const noexcept { return built_; }
  Ticks songEnd() const noexcept { return songEnd_; }
  Stats& mutableStats() noexcept { return stats_; }  // the canvas counts what it paints
  void updateReadout(uint32_t edge);
  void animateViewTo(const circuit::CircuitCanvas::View& v);
  // ---- MX.18 (docs/plans/MX.md "MX.18"; root.cpp): unbounded zoom into nested circuit areas ---------------------
  // While the canvas shows nothing but the inside of one circuit area, the model is that interior alone in the group's
  // own units (LayoutOptions::root) and the canvas's view is relative to it: `rootPath()` — the groups rooted in,
  // outermost first — and the canvas's view are together where the view is. The view re-roots itself at the frame after
  // it moved (rootCheck; tests call it), without anything moving on screen.
  struct RootLevel {
    doc::DeviceId id;
    double ox = 0.0, oy = 0.0, k = 1.0;  // its interior in the frame it was entered from: origin and scale there
    double ax = 0.0, ay = 0.0, aw = 0.0, ah = 0.0;  // its area in its own frame (as last built there)
    double hx = 0.0, hy = 0.0, hw = 0.0, hh = 0.0;  // its module in the frame it was entered from
  };
  std::span<const RootLevel> rootPath() const noexcept { return rootPath_; }
  doc::DeviceId root() const noexcept { return rootPath_.empty() ? doc::DeviceId{} : rootPath_.back().id; }
  void rootCheck();
  // The most a zoom step about `device` may reach (CircuitCanvas::onZoomCap): over a circuit area, far enough that the
  // area covers the canvas about that point (the view roots there and the zoom is relative to it from then on);
  // elsewhere 16.
  double zoomCapAt(ui::Vec2 device) const;
  // The view animated (or set) to show the whole inside of `group`'s circuit area — a block of the model, or a level
  // of the path. False: no such area here.
  bool enterInterior(doc::DeviceId group, bool animate = true);
  // One container out: from the innermost area that takes at least half of the canvas to the area around it, or from
  // the outermost to its module in the project. False: the view is in none.
  bool leaveInterior(bool animate = true);
  // The container path: the track, then each group from the outermost to the innermost area the view is in (as above).
  // Empty: in none. goToCrumb(0): the outermost module framed in the project; i ≥ 1: that group's interior.
  struct Crumb {
    std::string name;
    doc::DeviceId group;  // its interior (invalid: the project)
    doc::DeviceId frame;  // the project's crumb: the module framed there
  };
  std::vector<Crumb> crumbs() const;
  bool goToCrumb(size_t i, bool animate = true);
  // Back to the project's frame (callers that set a view there next: fits, Open in Circuit View).
  void leaveRoots();
  void viewMoved();  // the canvas's onViewMoved
  // TX.panel-faces: the face of a panel entry of the scene (CircuitCanvas::panelMaker).
  std::unique_ptr<Face> makePanel(const circuit::SceneFace& f);

private:
  friend class LaneEditSurface;
  void onDocument(const doc::StoreEvent& e);
  // Values of controls that only faces show (a device's param, a track's volume, pan, send): those faces are damaged, of a panel
  // the elements that show another value, and the cables whose control moved; true. False: something else drawn here may
  // show the change: the whole canvas is to be repainted.
  bool damageValues(const doc::StoreEvent& e);
  // SW.P2: `after` differs from `before` (the snapshot the shown model was built from) only in tracks' names and
  // colours: they are written into the model's bands (nothing else of the model reads them) and true; else nothing
  // changes and false (the caller rebuilds).
  bool relabel(const doc::Project& before, const doc::Project& after);
  void rebuild();
  void relayout();  // model + scene again, the lowering kept (view state changed)
  void ensureTimeWindow();   // TL.1
  int32_t rulerInset() const noexcept;  // TL.1: the ruler's height over the canvas's top (fits leave it free)
  void timeWindowChanged();  // TL.1: the shared window moved: the lanes and the ruler repaint
  void refreshTransport();
  void readPlayhead();
  void schedulePlayhead(double jumpsIn);
  float laneReach() const noexcept;
  void damageLaneColumn(Ticks t);
  // BR.ui: the start marker moved — the rulers that draw it (the top one, every lane's scrub strip) repaint.
  void damageLaneRulers();
  void damageLanes();
  // TL.2: the sub-lanes the arrangement shows now (per track, in band order) into `out`; their heights per track into
  // `heights` (null: not wanted). And: the shown set or a height changed since the model was built: re-layout.
  struct SubLaneSpec {
    doc::TrackId track;
    doc::ParamRef param;
    float h = 0;
    friend bool operator==(const SubLaneSpec&, const SubLaneSpec&) = default;
  };
  void collectSubLanes(std::vector<SubLaneSpec>& out) const;
  void subLanesChanged();
  void frameDevice(doc::DeviceId device, bool animate);
  bool apply(const doc::ops::EditResult& e, const char* what);
  bool dispatch(const doc::Command& c, const char* what);
  void beginMorph(bool in);
  void finishMorph();
  void captureArrangement();
  circuit::CircuitCanvas::View viewForArrangement() const;
  void pollReadout();
  // TX.mod-all: the centre (block-local world units) of the control showing `param` on device `d`'s face or panel
  // (LayoutOptions::controlAnchor): the shown face's (its values, its panel's layout and selection now), else a
  // prototype's of the type / patch (the defaults' layout); nullopt: no visible control.
  std::optional<LayoutOptions::Anchor> controlAnchorOf(const doc::Device& d, std::string_view param);
  // AP.9: the panel `d`'s type supplies (panel::typePanel; LayoutOptions::typePanel), null: none. Built once per device
  // (it depends on the device's id and type only): the layout, the face and the anchors share it.
  doc::PanelPtr typePanelOf(const doc::Device& d);

  ViewContext& ctx_;
  ViewContext::Subscription docSub_;
  ViewContext::Subscription viewSub_, circuitsSub_;
  ProjectCanvas* canvas_ = nullptr;
  MeterSource* meters_ = nullptr;
  doc::Snapshot built_;               // the snapshot the model was built from
  std::shared_ptr<const doc::LoweredProject> lowered_;  // ours, or (PF.2) the playback link's of the same snapshot (VS.53: but for values)
  const doc::DeviceLibrary* loweredWith_ = nullptr;
  // SW-A-04: the snapshot lowered_ stands for: the one lowered, carried on to each later one a view-only change (Meta: a
  // rename, a colour, a panel's look; a cable's tap) made from it, so those never lower again.
  doc::Snapshot loweredFor_;
  doc::FrozenParts frozen_;  // VS.53: LayoutOptions::frozen, as shown
  ModelCache layoutCache_;  // PF.2
  std::vector<ModelCache::Placed> pendingPlaces_;  // BR.H: commitPlaces
  // BR22.B: the places a document step moved blocks from (Ctrl+G packs what it groups), for the undo and redo of that
  // step: the snapshots either side of it, each block's place on the other side (nullopt: none stored). A block the user
  // moves afterwards drops out (its own place then stays: BR.M); a member goes back to where it was grouped from.
  struct PlaceStep {
    std::weak_ptr<const doc::Project> before, after;
    std::vector<std::pair<uint32_t, std::optional<doc::PatchNudge>>> places;
    // BR22.C: the same blocks' places as last shown in snapshot `shownIn` (notePlaceSteps): another view of the circuit
    // (the Device view's) may lay out the undone document first and drop the places the change made meaningless.
    std::vector<std::pair<uint32_t, std::optional<doc::PatchNudge>>> shown;
    std::weak_ptr<const doc::Project> shownIn;
  };
  void notePlaceSteps();
  std::vector<PlaceStep> placeSteps_;
  // CD.1: a step of the blocks of `tracks` as they are now (before an edit), and its end (after it): kept for undo / redo.
  PlaceStep placeStep(std::span<const doc::TrackId> tracks);
  void keepPlaceStep(PlaceStep step);
  // `outer`: the edit is part of a larger one, whose step keeps the places.
  bool placeInSeries(std::span<const doc::DeviceId> devices, const doc::ops::SeriesPlace& at, float dx, float dy, PlaceStep* outer);
  // Blocks just added at `at` (a spawn, a paste), wired to nothing yet: into the path at `pointed` (found before they were
  // there), else into the one cable near them. True: wired; `step` has their places.
  bool wirePlaced(std::span<const doc::DeviceId> placed, const SeriesDrop& pointed, graph::Point2 at, PlaceStep& step);
  struct SeriesFits {  // fitsInSeries: what was tried on `doc` for `devices`
    std::weak_ptr<const doc::Project> doc;
    std::vector<doc::DeviceId> devices;
    std::vector<std::pair<doc::ops::SeriesPlace, bool>> known;
    bool ends = false;
    struct Worked {  // the last one that fits, for the release (seriesEdit): its ids are firstId … endId - 1
      doc::ops::SeriesPlace at;
      const doc::DeviceLibrary* lib = nullptr;
      uint32_t firstId = 0, endId = 0;
      doc::ops::Edit edit;
    };
    std::optional<Worked> worked;
  };
  mutable SeriesFits seriesFits_;
  mutable uint64_t seriesEdits_ = 0;
  // The edit placeInSeries makes: the trial's where that was for this very snapshot, these blocks, this place and these next ids.
  doc::ops::EditResult seriesEdit(std::span<const doc::DeviceId> devices, const doc::ops::SeriesPlace& at);
  struct IslandFits {  // IS.7a: fitsOnIsland, and fitsInSeries of a copy: tried on `with`, the document with the copies beside them
    std::weak_ptr<const doc::Project> doc;
    std::vector<doc::DeviceId> devices;
    struct Known {
      doc::TrackId track;
      doc::DeviceId group;
      bool copies = false, fits = false;
    };
    std::vector<Known> known;
    doc::Snapshot with;
    doc::IdSource ids;
    std::vector<doc::DeviceId> copies;
    bool copied = false;
  };
  mutable IslandFits islandFits_;
  IslandFits& islandFits(std::span<const doc::DeviceId> devices) const;
  const IslandFits& withCopies(std::span<const doc::DeviceId> devices) const;
  bool copyFitsInSeries(std::span<const doc::DeviceId> devices, const doc::ops::SeriesPlace& at) const;
  std::vector<uint32_t> restored_;  // the blocks the next rebuild does not hold where they are shown (restorePlaces)
  void restorePlaces(const doc::StoreEvent& e);
  void movedByHand(uint32_t entity);
  bool rebuildDeferred_ = false;  // BR.B: a rebuild was asked for during the canvas's paint (onFrame does it)
  ProjectPatch patch_;
  ProjectScene scene_;
  bool stale_ = true;
  PluginEditors* editorsListening_ = nullptr;  // VP.6: the editor host this view's layout listener is registered with
  bool fitted_ = false;
  std::optional<doc::CircuitLayout> layout_ = kStrips;  // IS.4
  float aspect_ = 1.6f;                                  // … LayoutOptions::aspect: the view's when the layout was chosen
  uint32_t arrangement_ = 0;                             // IS.16: … LayoutOptions::arrangement, of the last build
  ui::Widget* home_ = nullptr;  // CW.1: the slot over the track area
  Ticks songEnd_ = 0;
  std::vector<doc::TrackId> expandedMixers_;
  doc::DeviceId focus_;           // T5.x-one-circuit: the device "Open in Circuit View" framed
  // The playhead the lanes show (TL.1: the time window is the context's).
  std::optional<Ticks> playhead_;
  Ticks shownStartMarker_ = -1;  // BR.ui: the start marker the rulers last drew (−1: none yet)
  ui::Widget* laneRuler_ = nullptr;  // TL.4
  ui::Widget* ruler_ = nullptr;  // TL.1: a child of the canvas (its top strip; hidden in an embedded view)
  // TL.1: a cable started from a lane's top edge: where (world x) and whose (the wire it makes gets the tap: stampTap).
  struct PendingTap {
    doc::TrackId track;
    float x = 0.0f;
  };
  std::optional<PendingTap> pendingTap_;
  std::vector<doc::TrackId> openedBands_;  // BR22.A: the bands only showTracks / foldAllBut unfolded
  std::vector<doc::TrackId> shownTracks_;  // CV.2: LayoutOptions::onlyTracks
  bool allTracks_ = false;
  bool ownSelection_ = false;  // CV.2: selectHere
  bool setShownTracks(std::vector<doc::TrackId> tracks);  // whether they changed (the model: stale)
  bool openBands(std::span<const doc::TrackId> tracks);   // their folds as showTracks says; whether any changed
  void frameTracks(std::span<const doc::TrackId> tracks);
  bool tapOnly_ = false;   // TL.1: the change being dispatched moves cable taps only (the lowering is kept)
  bool tapGesture_ = false;  // TL.1: a cable's lane end being slid (one store gesture: one undo step)
  void beginTapDrag();
  void endTapDrag(bool commit);
  friend class ProjectCanvas;
  void stampTap(doc::Wire& w);
  // SM.8 (see "audio files dropped on the circuit"): the canvas's drag hooks off the lanes.
  ui::DropFeedback sampleDragOver(const ui::DragPayload& p, ui::Vec2 pos);
  void setSampleHoverFace(uint32_t node, ui::Vec2 local);  // DR.1
  uint32_t sampleHoverNode_ = kNone;                       // DR.1: the scene node whose face shows the drop place
  void sampleDragLeave();
  ui::DropEffect sampleDropAt(const ui::DragPayload& p, ui::Vec2 pos);
  void commitSampleDrop(const std::vector<ProbedFile>& files, graph::Point2 at, doc::TrackId track, doc::DeviceId replace);
  SampleDropHover sampleHover_;
  uint32_t playheadTimer_ = 0;
  // TX.lane-edit: main view only, made and registered with the arrangement next to the view on first use; laneArr_ is
  // that arrangement while the surface is registered (its Surfaces unregister it when the arrangement goes first).
  mutable std::unique_ptr<LaneEditSurface> laneEdit_;
  mutable ArrangementView* laneArr_ = nullptr;
  LaneEditSurface* laneEditReady() const;  // null: embedded, or no arrangement
  // TL.2: the sub-lanes of the model (world), what they were built from, their total height per track (LayoutOptions).
  std::vector<SubLane> subLanes_;
  std::vector<SubLaneSpec> subSpecs_;
  std::unordered_map<uint32_t, float> subHeights_;
  uint64_t subLaneGen_ = 0;  // TL.5
  ArrangementView* laneArrangement() const;  // the arrangement laneEdit_ is registered with (null: none)
  bool valueGesture_ = false;
  Stats stats_;
  Readout readout_;
  std::string readoutBefore_;  // BR.U: pollReadout's scratch (the text before the poll)
  uint32_t readoutTimer_ = 0;
  mutable doc::Snapshot tracksOf_;                  // the snapshot bandTracks_ was filled from
  mutable std::vector<const doc::Track*> bandTracks_;  // per band
  mutable std::vector<const doc::TuningDef*> bandTunings_;  // per band (T5.x-one-circuit)
  DeviceCostSource* costSource_ = nullptr;
  bool showCosts_ = false;
  std::vector<float> costs_;  // per model node (devices; < 0: none)
  uint32_t costTimer_ = 0;
  // TX.groups
  doc::DeviceId scope_;
  // TX.free-rack
  bool freeRack_ = false;
  doc::TrackId rackTrack_;
  ui::IRect fitRect_{};                    // the canvas's rect and view at the last fit (an untouched view refits)
  circuit::CircuitCanvas::View fitView_{};
  void fitEmbedded();
  std::vector<doc::DeviceId> closedGroups_;
  // GU.5b: the groups this view has seen. A group seen for the first time with a panel (a module, a pasted group preset,
  // a loaded project's) starts CLOSED — drawn as its panel —, any other opened; after that only the user opens or closes
  // it (a panel made later does not close an opened group).
  std::vector<uint32_t> seenGroups_;
  // BR.M: every top-level block this view has shown, by device id: its band's track (ids are never reused: a block an
  // undo brings back is known; cleared on a reset).
  std::unordered_map<uint32_t, uint32_t> seenBlocks_;
  // BR.Z: per track id, its band's circuit height held across document changes that moved none of its blocks
  // (LayoutOptions::bandHeights; view state of this session only: a loaded project lays its bands out afresh).
  std::unordered_map<uint32_t, float> heldBandH_;
  doc::DeviceId selectedGroup_;
  std::vector<uint32_t> focusKey_;  // MD.1: the selection's ids the focus was last set from
  std::vector<doc::WireId> focusSet_;  // MD.5: the focus as this view last set it (another writer's: the key is void)
  // TX.mod-all: prototype faces (by meta type) for controlAnchorOf before a block is shown.
  std::unordered_map<const meta::Type*, std::unique_ptr<MetaFace>> anchorFaces_;
  // … and of the last group or type panel asked for: a build asks for each cabled control of a block in turn (dropped with
  // the build: rebuild).
  struct AnchorPanel {
    doc::Snapshot of;  // the document it was made from
    doc::DeviceId device;
    std::unique_ptr<Face> face;
  };
  AnchorPanel anchorPanel_;
  // AP.9: typePanelOf's panels by device id (with the patch they were built for; null: the type has none).
  std::unordered_map<uint32_t, std::pair<std::string, doc::PanelPtr>> typePanels_;
  // GU.5: the panel windows (children over the canvas, by group), the selected control, windows to remove (their group
  // went: removed at the next frame, never inside an event of theirs).
  std::vector<panel::PanelWindow*> windows_;
  doc::Binding selectedControl_;
  // TL.3: the automation wire's source (nullopt: none) and the device rect it was last painted in (its damage).
  struct AutoWireSource {
    doc::TrackId track;  // a mixer control's track (a device control: its device's, looked up when drawn)
    doc::ParamRef param;
    doc::Binding control;  // unbound: the track's mixer
  };
  std::optional<AutoWireSource> autoWire_;
  ui::Rect autoWireBox_{};
  // TL.6: the automated params of the bands' tracks and the shown controls following them (grouped by face); a face is
  // checked against the canvas before use.
  AutomationFollow autoFollow_;
  std::vector<AutoControl> autoControls_;
  std::vector<ui::Rect> autoRects_;  // scratch: a panel's moved controls
  Face* autoFace(const AutoControl& c) const noexcept;  // the face if the canvas still shows it there, else null
  bool windowsStale_ = false;
  void syncWindows();
  panel::PanelWindow& makeWindow(doc::DeviceId group);
  void windowChanged(panel::PanelWindow& w);

  struct Morph {
    bool active = false;
    bool in = true;        // arrangement → patch
    double start = -1.0;   // frame time of the first frame (−1: not started)
    float resumeFrom = 0.0f;  // progress already made (a reversed morph continues from where it was)
    float t = 1.0f;
    struct BandGeom {
      ui::Rect lane, band;  // device px: the arrangement lane, the band on the canvas
    };
    std::vector<BandGeom> bands;  // per model band
    struct ClipGeom {
      ui::Rect lane;   // where it is in the arrangement
      uint32_t band = kNone;
      float u0 = 0, u1 = 0;  // its span in the source node's strip (0..1)
      uint32_t colour = 0;
    };
    std::vector<ClipGeom> clips;
    struct NodeGeom {
      ui::Rect end;  // device px on the canvas
      uint32_t band = kNone;
      uint32_t node = kNone;
    };
    std::vector<NodeGeom> nodes;
  } morph_;

  // TX.node-menu: push-apart. Bodies are device blocks (by id) with their world rect at the start, offset, velocity.
  struct Push {
    struct Body {
      doc::DeviceId device;
      float x = 0, y = 0, w = 0, h = 0;  // world rect when the push began (before the offset)
      float dx = 0, dy = 0, vx = 0, vy = 0;
      float tx = 0, ty = 0;              // the offset it ends at (solved when the push begins)
      float minY = 0;                    // its band's title bottom: never pushed above it
      float mass = 1.0f;                 // TX.block-drag: its share of a separation (0: it stands)
      uint32_t level = 0;                // TX.block-drag: bodies meet only within one level (a band's, a capsule's)
      bool movable = true;
      doc::PatchNudge base;              // its nudge when the push began
      float unit = 1.0f;                 // BR.H: Node::frameScale (its place's units)
    };
    std::vector<Body> bodies;
    double last = -1.0;  // frame time of the last step
    uint64_t frames = 0;
    uint64_t count = 0;
    bool user = false;  // a gesture's (a drop, a spawn, a resize): the project is changed (view state)
  } push_;
  bool pushAnimated_ = true;
  // TX.block-drag: blocks just moved (a drop, a spawn, a nudge) and resized (by device id), what the next check weighs;
  // each level's rounds of pushes since the last change (kPushCascade), by its group's device id (else its track's | kTopLevel).
  std::vector<uint32_t> moved_, resized_;
  struct Rounds {
    uint32_t pushed = 0;
    uint64_t shape = 0;  // given up on: what its blocks were like (levelShape)
  };
  static constexpr uint32_t kTopLevel = 0x80000000u;
  std::unordered_map<uint32_t, Rounds> rounds_;
  uint32_t levelKey(uint32_t level) const noexcept;  // Push::Body::level's
  // IS.8c: a group has opened or closed: the blocks' rects before it, by device id, while what it grew into is pushed apart. It, and
  // the groups around it (`turnHolds_`), stay; makeRoom moves what stood right of it to the right as far as it has to, in
  // order, what stood under it down, and so on: so the signal keeps its order. The rule sees to what is left.
  std::unordered_map<uint32_t, ui::Rect> turnFrom_;
  std::vector<uint32_t> turnHolds_;
  void makeRoom(std::span<Push::Body> level) const;
  static uint64_t levelShape(std::span<const Push::Body> bodies) noexcept;
  bool settleHeld_ = false;  // no check in this re-layout (a push's own; several blocks placed one by one)
  // The bodies of every level of the model, by level (TX.block-drag); with `onlyOverlapping` the levels that overlap.
  void collectBodies(std::vector<Push::Body>& out, bool onlyOverlapping) const;
  bool blockGestureRunning() const noexcept;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);  // the node menu's callbacks check it (the view may go first)
  std::optional<graph::Point2> spawnMark_;  // TX.node-menu-fix1
  bool startPush(bool goesOn = false);  // the rule's check and solve (true: a push started); `goesOn`: the next round of one
  void glide(std::vector<Push::Body> bodies, bool user);  // blocks to their places (tx, ty), animated when shown
  bool stepPush(double seconds);  // false: settled
  void applyPush();
  void finishPushNow();
  // Moves a free block to world point `at`: its centre there, or (TX.node-menu-fix1) with `inPort` its input pin there
  // (a cable dropped from an output: the cable reaches the block where it was dropped), with `outPort` its output pin.
  // bug-spawn-resize: `freeSpot` (a spawn): then, if it overlaps a block of its level, to the nearest free spot
  // (freeSpotFor) — nothing else moves.
  void placeAt(doc::DeviceId device, graph::Point2 at, std::string_view inPort = {}, std::string_view outPort = {},
               bool freeSpot = false);
  // bug-spawn-resize: where model node `node`'s top-left goes so that it overlaps no other body of its level (a band's
  // blocks with its source, mixer and Out; a capsule's members and terminals), at kPushGap from those it then meets,
  // never above its band's title strip: the nearest such place (itself when it overlaps nothing). Candidates are its
  // place and each body's four sides (a nearest free point lies on a body's edge, or at a corner of two): O(n²) places
  // checked nearest first, O(n) each, once per spawn.
  graph::Point2 freeSpotFor(uint32_t node) const;
  // BR.H: the same for a w × h box at `at` (its top-left) among level `level`'s bodies (none of `skip`), not above `minY`.
  graph::Point2 freeSpotRect(uint32_t level, float minY, graph::Point2 at, float w, float h, std::span<const doc::DeviceId> skip) const;
  // bug-spawn-resize: a block just added (`device`, before the edit that adds it is dispatched): its scale for the zoom
  // now (spawnScale; view state, no re-layout here).
  void setSpawnScale(doc::DeviceId device);
  // The spawn edits' common ending: the blocks that were there kept in place (keepPlaces), then `device` placed at
  // `at` (placeAt, its free spot), then the overlap rule. The re-layouts in between do not settle.
  void finishSpawn(const std::vector<Place>& before, doc::DeviceId device, graph::Point2 at, std::string_view inPort,
                   std::string_view outPort) {
    placeSpawn(before, device, at, inPort, outPort);
    focusSpawn(device);
  }
  void placeSpawn(const std::vector<Place>& before, doc::DeviceId device, graph::Point2 at, std::string_view inPort,
                  std::string_view outPort);
  void focusSpawn(doc::DeviceId device);  // MX.24: its text field takes the keys
  bool dispatchSteps(const char* label, std::vector<doc::Command> steps);
  // plain: Z's VCA; `merge` (BR.AC): an output wired into the VCA's In too (insertVcaMerge)
  bool insertImpl(uint32_t edge, const NodeChoice& c, bool plain, std::optional<graph::Point2> at, const SpawnLink* merge = nullptr);

  struct ViewAnim {
    bool active = false;
    double start = -1.0;
    circuit::CircuitCanvas::View from, to;
  } viewAnim_;
  // MX.18 (root.cpp)
  struct AnimTarget {
    bool on = false;
    doc::DeviceId group;  // the interior of this group fitted
    doc::DeviceId frame;  // or: this module framed in the project
    std::optional<Level> level;         // IS.5: or: this level (not an area: `group`)
    std::vector<doc::TrackId> tracks;   // IS.5: or: these tracks together
    bool inProject() const noexcept { return level.has_value() || !tracks.empty(); }
  } animTarget_;
  std::vector<RootLevel> rootPath_;
  bool rootCheck_ = false;  // the view moved: rootCheck at the next frame
  bool rootLost_ = false;   // a rebuild dropped a level (its group or area is gone): what is left is fitted
  void enterRoot(uint32_t node);
  void exitRoot();
  void dropLostRoots(const doc::Project& p);
  void rootBuilt();  // after a rebuild: the canvas's look for a rooted / unrooted model
  uint32_t containerNode() const;
  // IS.5 (levels.cpp)
  void leaveRootsHere();  // out of all roots at once, with what is on screen staying where it is
  bool levelRect(const Level& l, ui::Rect& world) const;  // in the model as it is (false: not in it)
  double levelZoom(const Level& l) const;                 // the zoom goToLevel ends at (0: not in the model)
  bool levelView(const Level& l, circuit::CircuitCanvas::View& to) const;  // … all of it
  bool levelFramed(const Level& l) const;                 // about all of it is in view, and little else
  bool projectTargetView(circuit::CircuitCanvas::View& to) const;  // animTargetView's for AnimTarget::level, tracks
  bool go(AnimTarget t, std::vector<Level> levels, bool animate);
  void readLevels();   // the view moved, or the model is another
  void showLevels();   // … on the path bar
  void levelsChanged(bool wasFramed, bool anew = false);  // after a rebuild; `anew`: all of it lies elsewhere: no flight
  std::vector<ui::MenuItem> levelItems(size_t step);
  ui::MenuItem zoomOutItem();
  void goOneOut();  // SS.1: zoomOut() as Q, the button and the menu ask for it
  bool selectingHere() const;  // a click in the circuit itself selects
  uint32_t takerOf(uint32_t band, graph::Point2 at) const;  // what is put down on `band`'s ground at `at` goes to this one (levels.cpp)
  uint32_t keeperOf(uint32_t band, doc::DeviceId device) const;  // … when it is this block, dragged there from its place
  bool within(uint32_t band, uint32_t outer) const noexcept;    // its island is somewhere in `outer`'s
  doc::TrackId trackOn() const;  // the track the view is on, in any layout (none: more than one)
  std::string levelName(const Level& l) const;
  void layoutChanged();  // the bar is there or not
  // What is on screen stays there over a rebuild: the blocks next to the middle of the view, by identity.
  struct Anchor {
    NodeKind kind;
    uint32_t device, track;
    bool frame;           // an opened group: its frame
    ui::Rect at;          // where it is (world)
    double off;           // how far its middle is from the view's; -1: turning_, the canvas's stillNode; -2: turning_'s track's own node
  };
  doc::DeviceId turning_;  // the group being opened or closed
  // IS.7a: while a drop is made: what it takes elsewhere holds nothing; what is next to the pointer (device px) does.
  struct Dropping {
    ui::Vec2 at{0.0f, 0.0f};
    std::vector<doc::DeviceId> devices;
    doc::TrackId track;
    bool here = false;    // IS.7b: on its own ground: held by the row it is beside, a track by itself; the picture stands while all of the level is in it
    doc::TrackId mixer;   // … a track's mixer is what was let go
    graph::Point2 by{0.0f, 0.0f};  // … a track: how far it was taken
  };
  // IS.7b (island_places.cpp).
  void appendMixerSide(std::vector<ui::MenuItem>& items, uint32_t band);
  void followOrder();  // IS.16: ViewPrefs::islandOrder as it is now
  bool putAt(std::span<const doc::DeviceId> devices, std::span<const graph::Point2> middles, graph::Point2 from);  // `from`: rowStart
  doc::ops::Edit withoutPlaces(doc::ops::Edit e, std::span<const doc::DeviceId> devices) const;
  // An edit made while all of a level was in view: its undo shows all of it again, also where the edit took the view elsewhere —
  // unless the user has moved it since.
  struct FramedAt {
    std::weak_ptr<const doc::Project> doc;  // before the edit
    AnimTarget framed;
    std::vector<Level> levels;
  };
  static constexpr size_t kFramedAts = 64;
  std::vector<FramedAt> framedAt_;  // the latest last
  std::optional<circuit::CircuitCanvas::View> ownView_;  // where the app last put the view (or is taking it)
  bool viewIsOurs() const noexcept;
  void frameAgain(const doc::Snapshot& now);  // after the rebuild for it
  std::optional<Dropping> dropping_;
  std::vector<Anchor> anchors() const;
  circuit::CircuitCanvas::View heldBy(std::span<const Anchor> anchors, const circuit::CircuitCanvas::View& v) const;
  std::vector<Level> levels_;
  AnimTarget framed_;                          // what the camera was last sent to …
  circuit::CircuitCanvas::View framedView_;    // … and where that put it: levels_ and framed_ hold while the view is there
  bool framedNow() const noexcept;
  bool reframe_ = false;                       // the canvas has another size: framed_ again at the next frame
  std::vector<doc::TrackId> followed_;         // the selected tracks when the camera last heard of them
  std::optional<doc::CircuitLayout> prefLayout_ = kStrips;  // ViewPrefs::circuitLayout as last followed
  PathBar* pathBar_ = nullptr;                 // over the canvas (made with the first layout that has levels)
  friend class SpaceLayer;
  std::unique_ptr<SpaceLayer> space_;          // SS.1
  bool animTargetView(circuit::CircuitCanvas::View& to) const;
  bool goTo(AnimTarget t, bool animate);
  static constexpr double kViewAnimSeconds = 0.22;
  static constexpr double kFlightSeconds = 0.32;  // IS.5: to a level or to tracks
};

// Projects for scenes, tests and benchmarks, built through the edit operations (the store's history grows):
//   the user's sketch: a group of "Keys" (Operator → Saturator) and "Pad" (the default synth → VCA) with its own
//   processing (VCA, Utility), a "Mod" track whose LFO modulates the group's Utility width and the keys' Saturator
//   drive, a return "Space" fed by both tracks' sends, a Saturator on the master; clips on Keys and Pad.
//   a wide project: `tracks` MIDI tracks (an effect or two each, a clip each) in groups of eight, two returns, sends.
// GU.11: every device is a module (pasted through doc::ops::addDevice "module:<key>"): a group of blocks on the path;
// a MIDI track's instrument is its instrument group (the default one, or Operator replacing it).
Status buildSketchProject(doc::DocumentStore& store);
Status buildWideProject(doc::DocumentStore& store, uint32_t tracks);
// TMM.4: Phase accumulator faces in chains — "Lead" (a face → Saturator), "Bell" (220 Hz, phase 0.25, amp 2 →
// Saturator), "Sub" (4.5 Hz, phase 0.5, amp 0.5 → VCA) and "Keys" (Operator → Saturator: groups beside them).
Status buildMetaFacesProject(doc::DocumentStore& store);
// The first `count` MIDI tracks headed by a Phase Accumulator module (GU.4: its group preset with its panel; benchmarks:
// a project plus panels).
Status addPhaseAccFaces(doc::DocumentStore& store, uint32_t count);
// TMM.7: a three-keyframe table for scenes, tests and benchmarks: a saw at 0, a square at 0.5 (spectral morph between
// them), a bright vocal-like cycle (odd and formant partials) at 1 (crossfade gap), 64 dense frames.
meta::DataPtr demoWavetableData();
// TMM.7: Wavetable faces — "Wave" (a chain Wavetable with demoWavetableData, warp 0.3 bend, position 0.35 → Saturator)
// and "Pair" (GU.11: the Wavetable Synth, its oscillator Wavetable holding demoWavetableData at position 0.7). Returns
// the Pair instrument group in `pair` when given.
Status buildMetaWavetableProject(doc::DocumentStore& store, doc::DeviceId* pair = nullptr);
// TMM.10: meta modules as chain devices — "Meta Lead" (Phase accumulator → Wavetable with demoWavetableData at
// position 0.35, warp 0.3 → Saturator) and "Meta Bass" (Phase accumulator +1.5 Hz → a saw
// Wavetable, nothing after it). The ids, when given.
struct MetaChainIds {
  doc::TrackId lead;
  doc::DeviceId acc, wt;
  doc::TrackId bass;
  doc::DeviceId bassAcc, bassWt;
};
Status buildMetaChainProject(doc::DocumentStore& store, MetaChainIds* ids = nullptr);
// The instrument of the first `count` MIDI tracks replaced by a chain Wavetable holding `data` (benchmarks).
Status addWavetableFaces(doc::DocumentStore& store, uint32_t count, const meta::DataPtr& data);
// TMM.11: the Envelope — "Pluck" (Phase accumulator → Wavetable → Envelope: a meta voice run whose voices end by the
// envelope; attack 12 ms bent up, decay 0.9 s bent down, sustain 0.35, release 1.2 s bent toward a line) and "Shape"
// (GU.11: the Wavetable Synth with a slower Envelope; `shapeInst` its group). The ids.
struct MetaEnvelopeIds {
  doc::TrackId pluck;
  doc::DeviceId acc, wt, env;
  doc::TrackId shape;
  doc::DeviceId shapeInst;
};
Status buildMetaEnvelopeProject(doc::DocumentStore& store, MetaEnvelopeIds* ids = nullptr);
// TMM.14 / GU.4: the VCA — "Keys" (the default synth, then the VCA module on the path, its knob at 0.62: × 0.60) and
// "Trem" (GU.11: the default synth, then a VCA at × 0.75; `tremInst` that VCA's group). The ids (`vca`: the module's
// group).
struct MetaVcaIds {
  doc::TrackId keys;
  doc::DeviceId vca;
  doc::TrackId trem;
  doc::DeviceId tremInst;
};
Status buildMetaVcaProject(doc::DocumentStore& store, MetaVcaIds* ids = nullptr);
// TX.spectrum: the analysis displays — "Mix" (an audio track: a Saturator at +6 dB drive — GU.11: where EQ Eight was —,
// then a Spectrum meta device). The ids (`eq`: the Saturator's group).
struct MetaSpectrumIds {
  doc::TrackId keys;
  doc::DeviceId eq, spectrum;
};
Status buildSpectrumProject(doc::DocumentStore& store, MetaSpectrumIds* ids = nullptr);
// TX.groups: the user's example — "Keys" plays the default synth → Phase accumulator (110 Hz) → Wavetable (demoWavetable
// Data, position 0.35) → Phase accumulator (3 Hz), with a free LFO (0.5 Hz) wired onto the Wavetable's position; "Bass"
// the default synth → Saturator → Utility. Nothing grouped yet (ops::groupInCircuit needs the device library). The ids.
struct GroupProjectIds {
  doc::TrackId keys;
  doc::DeviceId pa1, wt, pa2, lfo;
  doc::TrackId bass;
  doc::DeviceId sat, util;
};
Status buildGroupProject(doc::DocumentStore& store, GroupProjectIds* ids = nullptr);
// GU.2: groups in groups. "Keys" keeps its instrument group (an instrument: the outermost group fed notes), its Basic
// Synth replaced by In → Phase accumulator → [Osc: In → Wavetable → Out] → Envelope → [Level: In → mul(·, Value) → Out]
// → Out — "Osc" and "Level" plain groups nested in it. "Bass" plays its instrument group (Basic Synth), then a plain
// group "FX" on the path holding Saturator → [Tone: Utility]. The ids.
struct NestedProjectIds {
  doc::TrackId keys;
  doc::DeviceId group, pa, osc, wt, env, level, mul, value;
  doc::TrackId bass;
  doc::DeviceId fx, sat, tone, util;
};
Status buildNestedGroupProject(doc::DocumentStore& store, NestedProjectIds* ids = nullptr);
// TX.free-rack: "Lead" plays the default synth → Saturator → a second Saturator (`filter`: GU.11, where Auto Filter
// was) → Utility; `lfos` free LFO modules (0.25 Hz apart) are each wired onto a knob of the chain (its value blocks:
// Drive, Output, Width, Dry/Wet, Dry/Wet, Balance, Drive, Output, then again), and a free Wavetable feeds the second
// Saturator's input, its position moved by the first LFO. The ids.
struct FreeRackIds {
  doc::TrackId lead;
  doc::DeviceId sat, filter, util;
  std::vector<doc::DeviceId> lfos;
  doc::DeviceId acc;
};
Status buildFreeRackProject(doc::DocumentStore& store, uint32_t lfos = 3, FreeRackIds* ids = nullptr);
// GU.3: "Keys" whose instrument group "Synth" (In → Phase accumulator → mul ← Level → Out; value blocks Level, Cutoff
// (octave 20 Hz … 20 kHz), Drive (logarithmic), Mix (%); legato, steal quietest, 8 voices) has a 480 × 220 PANEL of
// every generic element kind: knobs in four styles, sliders (h, v), number boxes, a button, a mod source, shapes, labels,
// tabs switching a curve editor (Cutoff) and an XY pad + knob, a toggle (mono) and a button-look toggle (legato), a menu
// (steal) and a number (voices) on the group's polyphony settings. The ids (`tabs`: the tabs element's id).
struct PanelProjectIds {
  doc::TrackId keys;
  doc::DeviceId group, pa, mul, level, cutoff, drive, mix;
  uint32_t tabs = 0;
};
Status buildPanelProject(doc::DocumentStore& store, PanelProjectIds* ids = nullptr);

}  // namespace project_patch

// Installs the view into ShellSlot::Patch and binds view.togglePatch (called from installDefaultContent, after the
// mixer: the mixer's toggle hides the patch view and the other way round).
project_patch::ProjectPatchView& installProjectPatch(Shell& shell);
project_patch::ProjectPatchView* findProjectPatch(const Shell& shell) noexcept;

}  // namespace pq::views
