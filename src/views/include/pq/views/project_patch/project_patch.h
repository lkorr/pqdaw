#pragma once

// The project patch (T4.13, SPEC §15 2026-10-24 "VISUAL PROGRAMMING VIEW / INTERPRETATION OF PROJECT FILE"): the
// whole project drawn as one circuit, as data. One model, two views: this is not a second file structure, it is the
// lowered ProjectGraph the engine runs (pq/document/lower.h, pq/graph/project.h) read back onto the document entities it
// came from, plus an automatic layout that mirrors the arrangement.
//
//   band       one per track, in lane order (the main tree depth-first, then the returns, then the master): a strip
//              holding the track's chain left → right. Deactivated tracks keep a band (dim, no nodes: they are not in
//              the graph), so every lane of the arrangement has its band.
//   lane       (TL.1, SPEC §15 2026-11-08 "track lanes in the circuit view") every band ENDS IN ITS TRACK'S LANE: a strip
//              across the bottom of the band (Band::laneY / laneH), every band's over the same x range (ProjectPatch::
//              laneX0 … laneX1, so one ruler labels them all), on which the view draws the track's timeline as the
//              arrangement does (clips, notes, waveforms; group / return / master lanes have no clip row). A MIDI or audio
//              track's source is that lane — a model node of kind Lane whose rect IS the strip (hidden in the scene: no
//              block, no pins) with the outputs the track's signal leaves by: a MIDI track's `notes` (wired to the
//              instrument, per voice) and its note outputs (doc::kNoteOutputs: Hz, gate, velocity), an audio track's
//              `out` (its clip player). Each cable from it leaves the lane's TOP EDGE at its own x (doc::Wire::tap,
//              band-local; none: TL.7 at the lane's left end: Edge::tapX). Group, return, master: a summing node (Σ) whose
//              one input is every Audio wire routed into the track (several wires into one port sum,
//              graph::ProjectWire), on the spine as before.
//   device     one block per device of the track (the call `d<id>` of the track patch, NodeId nodeIdFor(Device, id, 0));
//              deactivated or missing devices stay in place, dim and bypassed. TX.all-free: every block is free; until
//              placed (a nudge), the blocks of the main path sit on the band's spine in signal order and the others on a
//              row under it.
//              Pins: its audio in / out, its exports (the jacks), and the params a modulation wire drives (TX.mod-all:
//              on a face or panel block a wired param whose control is visible has no pin: its wire ends on the control,
//              Port::anchored).
//   mixer      the track's mixer (drawn by the view as its face: header with M / S, pan knob, volume fader with the
//              level meter, one row per send): input `in`, outputs `out` (the routing) and one send pin per lowered
//              send (to a return), each level with its row (pinOffset). TX.mixer-look: the track's output, so the
//              band's TOP-RIGHT block — right of every other block of the band (its path, the row under it, wherever
//              their nudges put them), at the band's top — unless the user placed it (doc::PatchNudge::mixerPlaced:
//              from the band's top-left corner, so it travels with the band and no other block's move shifts it).
//   output     the master's "Out" terminal after its mixer.
//   input      (BR.patch-io) a band's input socket at its left edge: every audio track gets one (BR.input-port: its
//              lane's chain edges are drawn into it, round the band's left edge, with its recording input `track.in`),
//              its cable going to where its clips' signal enters the chain (each chain edge from its lane's `out`: the
//              first block, or the mixer); a summing band (group, return, master) fed by buses gets one, the buses
//              ending there and a cable going on into its Σ. BR22.B (user 2026-12-21: "input cables need to come from the
//              leftmost part of the circuit track"): every MIDI track gets one too, the JACK of its notes: each link of
//              its notes is drawn out of it, any number of them, and a press on it draws one more (as on an audio
//              track's: ProjectCanvas::pinAt answers the lane's main output there).
//   tuning     (BR.tuning-block, user 2026-11-13: "the tuning module to be a physical object paired with every midi channel")
//              every MIDI band's TUNING BLOCK (lanes() mode only: not in a scoped model), HITCHED OUTSIDE its band
//              (BR.tuning-outside, user 2026-11-13: "its supposed to sit right outside of the thing"): in the gutter left
//              of the bands, its right edge kTuningGap left of kLeft (every depth: one column), level with the band's
//              spine; the band's chain starts at its left edge as without one. Not a device: a view of the track's
//              tuning (doc::TuningAssignment, as the track resolves it), derived from the track like its mixer. Closed
//              (the default), a narrow vertical panel labelled TUNING; opened (doc::PatchNudge::tuningOpen: a
//              double-click, its menu) it grows LEFTWARD in place to the MOS circle, and its Wheel button
//              (PatchNudge::tuningWheel) grows it further left to the full wheel, the region chart beside the circle —
//              the right edge, and so the circle, stays where it was (tuning_face.cpp). The band grows to hold it.
//              BR22.B: a plain panel with no sockets and no cables (the notes come out of the band's `input` jack). It
//              cannot be deleted or rewired.
//   groove     (GL.2) every MIDI and audio band's GROOVE BLOCK (lanes() mode only), hitched outside its band like the
//              tuning block, in the same gutter LEFT of it (its right edge kGrooveGap left of the tuning block's left edge;
//              without a tuning block, where the tuning block's right edge would be), level with it on the spine. A view
//              of the track's groove (the arrangement's groove lane), not a device: no sockets, it cannot be deleted.
//              Closed (the default) a narrow vertical plate labelled GROOVE; opened (doc::PatchNudge::grooveOpen: a
//              double-click, its menu) it grows LEFTWARD in place to its groove circle and controls (groove_face.cpp).
//   group      a container around its band and its members' bands; its own chain starts right of its members' mixers.
// Edges: TX.all-free — every document wire is one edge (notes, chain, modulation: EdgeKind; BR.patch-io: one per frame it
// crosses more, Edge::hops), the main path's links included; route (a track's `out` → the summing input of its group or the master: graph wire out → in), send (a
// mixer's send pin → a return's summing input: graph wire post / pre → s<id>; a send at −∞ is in the graph too and drawn
// dim); across tracks a wire is also a graph wire m<id> → m<id>.
//
// Layout (world units = logical px at zoom 1, multiples of 4): bands stacked in lane order, a group's members indented
// under it, each band's lane at its bottom (BR.input-port: a group's band has none; its height: doc::PatchNudge::laneH, else kLaneH; a FOLDED band —
// PatchNudge::folded — is its title strip and its lane, its blocks and their wires hidden: Node::folded); signal left → right; a group's own chain starts right of its members' mixers; returns start right of every
// main track (their sends arrive by buses), the master right of everything. Then the stored nudges (doc::ViewState::
// patchNudges: by track id for a band, by device id for a block), the mixers (TX.mixer-look: placed, or pushed right of
// any block nudged past them) and the wires' orthogonal routes (buses into each
// summing input: every wire into one input shares its channel, as a summing bus; BR.patch-io: down a trunk right of the
// mixers, along the gap above its band, into the band's input socket at its left edge — a cable on from there to the Σ).
// TX.resize: a scaled block (the nudge's scale) takes its scaled size in the layout — the blocks after it move right,
// its band's spine moves down to its main pin and the band grows to hold it, the routes reach its scaled pins and
// anchors — so neighbours make room (positions after a scaled block are not multiples of 4).
//
// Pure and UI-free (UI thread; ~O(tracks + devices + wires)). The scene for the canvas is buildProjectScene
// (project_patch_view.h).

#include <algorithm>
#include <cstdint>
#include <memory>
#include <functional>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "pq/document/circuit_places.h"
#include "pq/document/devices.h"
#include "pq/document/lower.h"
#include "pq/document/model.h"
#include "pq/document/store.h"
#include "pq/graph/patch.h"
#include "pq/graph/project.h"
#include "pq/meta/type.h"
#include "pq/views/circuit/orbit.h"
#include "pq/views/circuit/ortho.h"
#include "pq/views/circuit/symbols.h"
#include "pq/views/island_order.h"
#include "pq/views/project_patch/island_outline.h"

namespace pq::doc {
struct WiresByTrack;  // pq/document/racks.h
}
namespace pq::views::project_patch {

inline constexpr uint32_t kNone = 0xFFFFFFFFu;

// IS.1: a model's LAYOUT is one of the document's four (doc::CircuitLayout: each has places of its own in the project), or
// none of them: STRIPS, the one they replace (the bands under each other, below), whose places are ViewState::patchNudges'.
inline constexpr std::nullopt_t kStrips = std::nullopt;

// TX.groups: Terminal = the inner side of an opened group's frame sockets (`device` = the group's id). BR.patch-io (user
// 2026-11-13: the group's input and output "should be consistent with the general look and feel of the cables and module
// input/output nodes"): no block of its own — a zero-width strip on the capsule's frame edge (In: its left edge, its
// outputs; Out: its right edge, its inputs) whose ports sit exactly where the capsule's own ports are (Port::y): port 0
// the group's main In (kGroupInPort) / Out (kGroupOutPort), then one per connection crossing the frame, in the closed
// block's port order and keys ("<port>@<device id>"). Each socket is drawn once, as a module's port (circuit::ScenePin::
// socket); a crossing wire is drawn as two cables, outside → the capsule's port, the terminal's port → inside.
// BR.patch-io: Input = a band's input socket on its LEFT edge (Band::input): an audio track's input (its lane's signal
// drawn into it and its recording input track.in; a cable into where its clip signal enters its chain) or a summing band's bus input (its routes and sends end there; a
// cable on into its Σ). Zero-size, one output "in".
// BR.tuning-block: Tuning = a MIDI band's tuning block (see "tuning" above; Band::tuning).
// RT.3 (docs/plans/RT.md "The circuit view"): AudioIn = an audio band's Audio In terminal (Band::audioIn): its record /
// monitor input, a chip over the left end of its lane's top edge ("Audio In" and its source: "Ext. In 1/2", "No Input",
// "Resampling", nothing while a cable is drawn into it; audioInChip) with one input pin, a socket at the chip's left
// edge. A cable dropped on it (from any audio output: a block's, a track's source, a MIXER's out) is the track's Audio
// From (doc::Wire::recordInput; one source: it replaces the old one). Its port's label is the chip's source text.
// BR.K: the hover text of a dead-end port (Port::deadEnd).
inline constexpr std::string_view kDeadEndInputText = "Nothing reads this input \xE2\x80\x94 the audio stops here.";
inline constexpr std::string_view kDeadEndOutputText = "Nothing reads this output \xE2\x80\x94 the audio stops here.";
// IS.4: Track = a MIDI or audio track's TRACK NODE (track_face.h), its band's source where a layout has no lanes (Band::source:
// what a Lane is there): its outputs are the lane's.
enum class NodeKind : uint8_t { Lane, Sum, Device, Mixer, Output, Terminal, Input, Tuning, AudioIn, Groove, Strip, Track };
inline constexpr bool playsTrack(NodeKind k) noexcept { return k == NodeKind::Lane || k == NodeKind::Track; }  // its notes or clips

struct Port {
  std::string name;   // the graph port (`in`, `out`, an export, a param, `notes`, a note output, "s<id>" for a send)
  std::string label;  // drawn next to the pin ("" = none)
  bool param = false;  // Device input: a param a modulation wire drives (a wire dropped on it targets that param)
  // TX.mod-all (the user: "the cables actually touch on / go directly to the location of the knob or slider they are
  // modulating itself instead of added made up input ports"): a param of a face or panel block whose control is
  // visible has NO pin: its wires end on the control. (ax, ay) is the control's centre (node-local world units) when the
  // layout was made (LayoutOptions::controlAnchor); TX.cables: its cable hangs onto it, and the canvas moves the end to
  // wherever the control is when it paints (Face::controlAnchor). Its invisible scene pin sits at inputEntry (the
  // block's edge nearest the control). Such ports take no pin row.
  bool anchored = false;
  float ax = 0, ay = 0;
  // TMM.13-fix2 (MM review H6): how far left of ax a top / bottom entry runs down (the control's clear column: beside
  // its labels, not through them); the canvas then enters the control from its left.
  float aclear = 0;
  // TX.cable-look: the face's key of the control when it is not the port's own name (a closed group's main input landing
  // on the control its signal is added to inside: "value@<id>"; the canvas follows that control).
  std::string anchorKey;
  // BR.patch-io: an opened capsule's frame socket (the capsule's ports, its terminals' and a band's Input): its row, the
  // offset from the node's top in world units (< 0: the node's own rows, pinOffset).
  float y = -1.0f;
  float x = 0.0f;  // IS.4: … and how far right of the node's edge it is (an island's edge is no straight line)
  // MX.4: a closed group's port that its panel shows as a JACK element (doc panel kind "jack": an Input binding for an
  // input, a Signal binding for an output; Q?-MX.3-a option 2). The pin IS the jack: at (jx, jy), the jack's centre
  // (node-local world units, scaled with the block), drawn by the canvas as a socket there and hit there; its cables
  // start / end there (inputEntry, outPortPoint). Present wired or not (an unwired one is still pluggable); no pin row,
  // no orbit.
  bool jack = false;
  float jx = 0, jy = 0;
  uint32_t jackElement = 0;  // BR22.H: its element in the panel (a folded section above it moves it: ProjectPatch settles jy)
  // BR.K (user 2026-11-28: "a tiny ! marker wherever audio doesn't output to anything"): a group's pass-through port
  // where audio stops — its In (the capsule's main input and its In terminal's port) while audio arrives at the group's
  // main input and no wire reads its In; its Out (the In terminal's twin and an opened capsule's main output) while
  // something feeds Out and nothing reads the group's main output. Derived from the document's wires when the model is
  // built (markDeadEnds), drawn as a small "!" next to the pin, explained on hover. Never a device's own port: a device
  // consumes its inputs, and its unwired output shows as such.
  bool deadEnd = false;
  // FD.9: an INPUT a cut cable ends on (Edge::typeError: the playback link refused the cable from its compile — a
  // stereo cable into a Matrix set to 8 lanes). Set by the view with the edges' errors; drawn as a "!" tag in the error
  // colour beside the pin from the middle zoom level up, the reason on hover of the pin and of the block. Any block,
  // any refusal: nothing here knows what a lane is.
  bool refused = false;
  // BR20.A: an input a cable from an instrument's In reaches that reads no note signal (Edge::notesRefused): drawn as
  // the small "!" in the warning colour beside the pin, doc::kNotesRefusal on hover.
  bool notesRefused = false;
};

struct Node {
  NodeKind kind = NodeKind::Device;
  // BR17.G: the latency the block reports (doc::reportedLatencySeconds, ms; a group: the largest inside it); > 0: the
  // cables leaving it carry a latency tag (canvas). Not the 1-sample delay of a loop (Edge::delayed: its z⁻¹ tag).
  float latencyMs = 0.0f;
  uint32_t band = kNone;
  doc::DeviceId device;        // Device
  std::string title;           // device display name, "Notes" / "Audio" (a lane), "Σ", "Mixer", "Out"
  bool lowered = true;         // Device: its call is in the track patch (active, in the library, of its kind)
  bool active = true;          // Device: its activator
  // BP.1 (ProjectPatchView::bypassButton): a MODULE — any block but an atom or a value block (a stock module, a user
  // group, a native engine, a plugin, a visualiser, a note device) — carries the Bypass button at its face's top right;
  // `bypassHover`: its face has no header room (a compact single-operation Math face), so the button shows on hover only.
  bool bypassable = false;
  bool bypassHover = false;
  bool missing = false;        // Device: its patch is not in the library
  bool instrument = false;     // Device: an instrument
  // AP.2 (pq/document/note_devices.h): a NOTE DEVICE — never in the graph (the lowering dissolves it), so not `lowered`,
  // yet it plays (not veiled while active); `notesOut`: the notes reach it (its chain stage gives Notes), so the cable
  // out of its main output is a notes cable (EdgeKind::Notes, per voice).
  // AR.1: `declNotesIn` / `declNotesOut`: its main input / output is DECLARED Notes (doc::declaredMainSignals) — what a
  // cable may join there (doc::notesWireClash), and a cable out of such an output into a main input is drawn as a
  // notes cable whether or not the notes reach the block yet (a half-wired note device: amber on its wired side).
  bool noteStage = false;
  bool frozen = false;  // VS.53: Device: its track's render plays in its place (LayoutOptions::frozen): veiled, "frozen"
  bool notesOut = false;
  bool declNotesIn = false, declNotesOut = false;
  bool expanded = false;       // Device: drawn opened to its atoms (LayoutOptions::expanded)
  // FD.5 (doc lanes.h "Lane mask"): a module on a lane cable (doc::LaneWidths::on) — its cable's lane count (0: none: no
  // tabs) and the lanes it does not process (bits below that count). Set by the view per model build; drawn as a page
  // stack with a strip of tabs over the block's top edge (ProjectCanvas::laneTabRect), never part of the layout.
  uint8_t maskLanes = 0;
  uint32_t lanesOff = 0;
  // FD.10 / FD.11 (doc lanes.h "Lane tabs"): the lanes (bits below maskLanes) for which a control of the module has an
  // offset from All (doc::moduleLaneOffsets): their tabs carry a mark.
  uint32_t laneOffsets = 0;
  bool folded = false;         // TL.1: on a folded band (hidden: not drawn, not hit, its wires neither)
  // TX.all-free: off its track's main path (doc::mainPath): placed on the row under the path until a nudge moves it, and
  // listed in the Device view's free rack.
  bool offPath = false;
  // GU.9 (pq/document/racks.h): part of a rack — one of its chains, a macro, its selector (not in the free rack).
  bool rack = false;
  // SV.2 (chain_buttons.cpp): a rack's chain, at any depth, by its mixer's Gate block (invalid: none): its settings on, solo.
  doc::DeviceId chainGate;
  bool chainOn = true, chainSolo = false;
  // TX.all-free: the input a wire into its main port (doc::kMainPort) ends on (−1: none, an unplugged meta module).
  int32_t mainIn = 0;
  // TMM.4: a chain meta device ("meta:<type>") whose type has a face: drawn as its face (the block's size), unless
  // opened to its atoms; `meta` is set for every chain meta device (its atoms are generated: opened, read-only).
  const meta::Type* face = nullptr;
  bool meta = false;
  // AP.9: a device whose TYPE supplies its own panel (LayoutOptions::typePanel: a note device's, the Arpeggiator's) is
  // drawn AS that panel, as a closed group is (`groupPanel` set too: a GroupPanelFace bound to the device, its own params
  // the panel's bare port keys): the block is the panel's shown size (its folds as the view state has them; taller when
  // its pins need it), its pins on the edges, a wire into a control it shows ending on the control.
  bool typePanel = false;
  // VP.6: a plugin device whose editor is projected into its block (doc::PluginEditorMode::Node; LayoutOptions::
  // editorFace): drawn as the editor's picture under a title strip (metrics::kEditorTitleH), the block the editor's
  // size (`editorW` × `editorH` world units, unscaled) — larger when its pins need it.
  bool editor = false;
  float editorW = 0.0f, editorH = 0.0f;
  // PB.4: a plugin device whose editor is NOT projected into its block (Off, in its Window, refused by the node probe,
  // still opening, no editor, no editor host) is drawn as its PLUGIN FACE (project_patch/plugin_face.cpp): its name,
  // vendor and format, an "Open editor" button and its params as knobs (pluginFaceSize) — never an empty box.
  bool pluginFace = false;
  // A closed group's members (any depth): a wire to / from one of them ends on the group's block at a port named
  // "<port>@<device id>" (labelled with the port's name).
  std::vector<doc::DeviceId> inner;
  graph::NodeId call;          // Device (lowered): the call node's NodeId in the track patch
  std::vector<Port> inputs, outputs;
  float x = 0, y = 0, w = 0, h = 0;  // world rect
  // TX.resize: a device block's uniform scale (doc::PatchNudge::scale; 1 for every other node and an opened device): w, h,
  // the pins' rows (pinOffset) and the anchors (Port::ax / ay) are already scaled; its face or panel is drawn at it.
  // TX.group-resize: inside an opened group whose own scale is not 1 (an opened group's nudge scale scales its contents,
  // its capsule keeps 1), times that group's (and each enclosing opened group's): a terminal's too.
  float scale = 1.0f;
  // bug-spawn-resize: while the model is built, the stored scale still to apply (1 once applied: always 1 in a built
  // model). The base layout places every block at its own size and scales it in place afterwards, so a block's size
  // never moves another one (only an overlap does, through the push).
  float pendingScale = 1.0f;
  // TX.groups (doc::Device "Groups"): a group device is a CAPSULE. Opened (`groupOpen`, the default): the block is the
  // capsule's frame around its contents — `members` (free device blocks placed freely inside) and its two terminal nodes
  // `groupIn` / `groupOut` (NodeKind::Terminal: BR.patch-io the inner side of its frame sockets) — not a scene node of its
  // own (the canvas draws the frame); its chain pins (`x` in, `y` out) on its edges at `pinTop`, level with the band's
  // spine, then (BR.patch-io) the closed block's "<port>@<device id>" ports, each a socket on its frame (Port::y). Closed: one block (like a rack:
  // `inner` = its members, wires to and from them end on it as "<port>@<device id>") showing a miniature of its contents
  // (`mini`, in the block's unit square). A member's or terminal's `capsule` is its group's node.
  // GU.2: groups nest — a member may be a group (its capsule inside its parent's, or a closed block there); `capsule` is
  // the innermost capsule a node sits in. `instrument` on a group: an instrument group (the outermost group fed notes),
  // drawn as an instrument; `voices` its polyphony (1: mono; 0: the link's default).
  bool group = false;
  bool groupOpen = false;
  // IS.8: an opened group that is an island: its name's left end and the middle of its height, where its buttons start right of
  // it, and how many times their size they are (world units; labelK 0: they are in the frame's title strip).
  float labelX0 = 0.0f, labelX = 0.0f, labelY = 0.0f, labelK = 0.0f;
  // GU.3 (pq/document/panel.h): a closed group whose panel has elements is drawn AS ITS PANEL (the view's panel maker:
  // pq/views/panel/group_panel_face.h GroupPanelFace), at the panel's size; no miniature (`mini` empty). An empty panel:
  // the miniature as before.
  bool groupPanel = false;
  // GU.5b: a round panel (its bottom element's outline, panel::panelShape: the VCA's dial, the Phase Accumulator's
  // body): its centre and radius in the panel's own units (× scale on the block); its ports orbit the circle.
  bool panelRound = false;
  float roundX = 0.0f, roundY = 0.0f, roundR = 0.0f;
  float roundRY = 0.0f;  // SM.9: an elliptical panel's vertical radius (0: a circle)
  // GU.5b (docs/plans/GU.md 5a, "an opened group is a circuit"): an ATOM BLOCK is drawn as its circuit symbol (the
  // circuit editor's symbol set: ×, +, a phasor, a box with its name …; `symbol` its spec at the block's size, pins at
  // its pin offsets, no title pill), a VALUE BLOCK as a small knob (`valueKnob`; with `groupPanel` set its face is a
  // one-knob panel bound to its `value`, which a wire into it ends on).
  std::shared_ptr<const circuit::SymbolSpec> symbol;
  bool valueKnob = false;
  uint32_t voices = 0;
  uint32_t capsule = kNone;
  std::vector<uint32_t> members;
  uint32_t groupIn = kNone, groupOut = kNone;
  // BR22.B (doc/panel.h "The strip"): the group's STRIP node (NodeKind::Strip) — its Mix bar and OS selector, the one
  // every group's panel has, for a group that shows no panel: at the bottom of an opened group's frame (the frame's
  // margins include it, `fitB`), under a closed one's miniature. A scene node of its own (its face: the strip panel
  // alone), `device` and `capsule` the group; placed with it at the end of the layout; `inner`: the group's Mix block of
  // an opened group (not drawn among the members: the bar is its control, a cable into it ends there).
  uint32_t strip = kNone;
  bool mixBar = false;  // a strip: with the Mix bar (a Mix block, or offered: doc::offersGroupMix), else the OS selector alone
  float pinTop = 0.0f;  // Device: the main pin's offset from the top (0: metrics::kPinTop)
  // TX.drag-grow: an opened capsule's frame before it grew to hold its members (world; the canvas grows it again live
  // from where a drag has them).
  float frameX0 = 0, frameY0 = 0, frameX1 = 0, frameY1 = 0;
  // BR.H: an opened capsule's frame fits its members (their rects, wherever their places put them) with these margins
  // (world units: left, top, right, bottom; the room of its terminals, title strip and strip, at its scale; BR22.C: the
  // same whatever is wired inside);
  // never the empty slot the layouter's rows took (that only places the capsule on its band).
  float fitL = 0, fitT = 0, fitR = 0, fitB = 0;
  // BR.H: how many world units one unit of this node's place (its PatchNudge dx / dy) is — the product of the scales of
  // the opened groups it sits in (1 outside any). A member's place is in its group's own units, so an S-resize of the
  // group scales the places with everything else; the view divides a world move by it before storing it.
  float frameScale = 1.0f;
  struct MiniBox {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // in the block's unit square
    bool terminal = false;
    std::string name;  // TMM.13-fix2 (MM review M9): the member's title, drawn in its box where it fits
  };
  std::vector<MiniBox> mini;
  std::vector<graph::Point2> miniWires;  // pairs of points (unit square): a straight line per wire
  // MX.11 CIRCUIT AREAS (docs/plans/MX.md "MX.11"; pq/document/panel.h kCircuitKind): a closed group drawn as its panel
  // whose panel has a circuit area (`circuit`: a Math module of more than one operation) holds its interior IN that area
  // as real nodes — no open / close state, no mode. Its members but those the area's bindings leave out (on the face
  // already: letters, typed values, Tolerance) are blocks of the model (`areaKids`: their `capsule` is the group's node,
  // so a drag of the group carries them and the push keeps them apart among themselves; a member that is a group is
  // drawn closed there, recursively with its own area), laid out by the group's circuit layout (circuitLayout; a place
  // stored in the group, doc::PatchNudge::placeIn, wins) and fitted into the area, centred, `areaScale` world units per
  // unit of their places (never larger than the group's own scale: Node::frameScale of each). What a left-out member
  // feeds into them or into the group's Out enters through the sockets of `areaIn` (a Terminal strip on the area's left
  // edge: one output per such member and port, keyed "<port>@<member id>", labelled by the member's name), the group's
  // Out through `areaOut` (on its right edge). (areaX, areaY, areaW, areaH): the area in world units.
  // LEVEL OF DETAIL from the on-screen scale of what is inside (canvas zoom × areaScale), the circuit canvas's steps:
  // under metrics::kAreaDetailZoom its blocks are drawn without their faces (nothing of a face laid out or drawn: BR.Y —
  // sketches with their cables and sockets, below, or bare box outlines far out), from it in full; from metrics::kAreaEditZoom they take the pointer (drag, wire, delete, Tab adds
  // into the group, a child's equation typed) — below that every press on the area is the face's. `minZoom` / `boxZoom`
  // on each node in an area (its kids and sockets, any depth): the canvas zooms where those steps begin (0: always).
  bool circuit = false;
  float areaX = 0.0f, areaY = 0.0f, areaW = 0.0f, areaH = 0.0f, areaScale = 1.0f;
  // MX.18 (docs/plans/MX.md "MX.18"): the area's INTERIOR FRAME — a point q of the group's own units (its members'
  // places) is drawn at (areaOx, areaOy) + q · areaScale in this model's world. What a view rooted in the group
  // (LayoutOptions::root) converts through: in that model the same interior has origin (0, 0) and scale 1.
  // `rootHost`: this node is the root's module in a rooted model — kept for its area (areaAt, the sockets' strips, a
  // drop into the group), never drawn or hit itself (its face would be many times the view).
  double areaOx = 0.0, areaOy = 0.0;
  bool rootHost = false;
  // MX.18: a Math module of a single operation drawn as its round face (doc::mathPanelOp): in a circuit area it is its
  // face from the sketch level on (the circle and its glyph ARE the sketch: Node::boxZoom = sketchZoom).
  bool mathOp = false;
  uint32_t areaIn = 0xFFFFFFFFu, areaOut = 0xFFFFFFFFu;
  std::vector<uint32_t> areaKids;
  float minZoom = 0.0f, boxZoom = 0.0f;
  uint8_t level = 0;  // CB.2: how many areas it is nested in (circuit::SceneNode::level: drawn on its group's face)
  // BR.Y: between metrics::kAreaSketchZoom and kAreaDetailZoom (on-screen scale, as above) a block in an area is a
  // SKETCH (circuit::SceneNode::sketch): its box with `sketch` — its panel's equation (a Math module: the text of its
  // "equation" element), else its name — fitted legibly, its cables and sockets drawn; under kAreaSketchZoom the bare
  // outline. `sketchZoom`: the canvas zoom where the sketch begins.
  float sketchZoom = 0.0f;
  std::string sketch;
  // TX.orbit-ports (pq/views/circuit/orbit.h): a closed device block's main input (inputs[mainIn]) and main output
  // (outputs[0]) orbit its outline (circle for a round face, the rounded rect of its face / panel / body otherwise): `at`
  // is the settled port (the angle that makes its cables shortest, or the pinned one: doc::PatchNudge's pins), where
  // its cables start. Off for every other node and port (their pins keep their places).
  struct Orbit {
    bool on = false;
    bool pinned = false;
    float angle = 0.0f;
    graph::Point2 at{0.0f, 0.0f};
  };
  Orbit orbitIn, orbitOut;
  circuit::Outline outline;  // world units (valid while a port orbits)
  int32_t input(std::string_view name) const noexcept;   // −1: none
  int32_t output(std::string_view name) const noexcept;
};

// TX.all-free: every edge between blocks is a document wire (Edge::wire): Notes — from a MIDI track's notes into a
// block's main input; Chain — an audio path inside a band (main port to main port, from the track's own signal, into
// its mixer: the main path's links among them); Modulation — any other wire. (Chain without a wire: the master's mixer
// into Out.)
enum class EdgeKind : uint8_t { Notes, Chain, Route, Send, Modulation };
// TX.cables (SPEC §15 2026-11-02 "cables and the node menu"): every connection between blocks — notes, chain, modulation
// and free wires, a group's frame sockets, a band's input socket — is a hanging cable straight from its source port to its target port (a param
// whose control shows: onto the control); the bus structure stays orthogonal traces: route / send into a Σ and a
// mixer's output (the master's mixer into Out).
// RT.3: a Modulation edge out of a mixer is a cable from its out onto an Audio In (Wire::mixerOut): a cable too.
inline bool isCable(EdgeKind k, NodeKind from) noexcept {
  return k == EdgeKind::Modulation || (k != EdgeKind::Route && k != EdgeKind::Send && from != NodeKind::Mixer);
}

struct Edge {
  EdgeKind kind = EdgeKind::Chain;
  uint32_t from = kNone, fromPort = 0;  // node, index into its outputs
  uint32_t to = kNone, toPort = 0;      // node, index into its inputs
  uint32_t graphWire = kNone;           // the ProjectGraph wire it is (route, send, cross-track modulation)
  doc::WireId wire;                     // Modulation: the document wire
  doc::WireStatus status = doc::WireStatus::Lowered;  // Modulation (Inactive / Refused ones are drawn dim)
  // WI.2: the playback link cut the wire from its compile (ViewContext::wireError; status Refused): drawn in the error
  // colour, the message in its readout. Any kind with a wire (a cut main-path link is a Chain edge).
  bool typeError = false;
  // BR20.A: Inactive because it runs from an instrument's In into something that reads no note signal
  // (doc::WireRefusal::Notes): its readout says why, its input carries the "!" (Port::notesRefused).
  bool notesRefused = false;
  // FD.2 (pq/document/lanes.h): the wire is a lane cable of this many lanes (> 2: the document's estimate); 0: not one.
  // Drawn as a ribbon with its count (circuit::WireStyle::lanes), said in its readout.
  // SL.2: `lanesStereo`: they are stereo lanes (doc::LaneWidths::shapeOf: `lanes` pairs on 2 · lanes channels).
  uint8_t lanes = 0;
  bool lanesStereo = false;
  bool silent = false;                  // Send: its level is −∞ (lowered, plays nothing)
  bool frozen = false;                  // VS.53: a render plays in place of what it carries (LayoutOptions::frozen): drawn dim
  bool delayed = false;                 // an automatic 1-sample delay (a delayed send or wire)
  bool pre = false;                     // Send: pre-fader
  bool voice = false;                   // Notes / a voice source: per voice
  // TX.groups: a Modulation edge into an INPUT (not a param: an audio input, a group's Out): a signal path, drawn solid
  // like the chain (a grouped series reads as the audio it is).
  bool input = false;
  bool cable = false;  // TX.cables: isCable (a hanging cable between its two points), else an orthogonal trace
  // CB.1 (pq/views/circuit/ortho.h; user 2026-12-08): a cable that does not end on a parameter is a SIGNAL cable and is
  // ORTHOGONAL — straight segments and right angles from its source port to its target port, no physics; a cable into a
  // parameter (its target port is a param, or lands on a control: Port::param / anchored) is a MODULATION cable and
  // keeps the hanging rope. Derived from what the wire connects to, never from a module's type. `dirA` / `dirB`: the
  // way it leaves its source and travels into its target (a port on a block's side: Right; an orbiting port: by where
  // it sits; a lane's tap on its top edge: Up; into a tuning block's bottom: Up). `route`: the user's offsets for this
  // stretch (doc::Wire::route[hop]); `routable`: it has a place to store them (a document wire's own stretch).
  bool ortho = false;
  circuit::OrthoDir dirA = circuit::OrthoDir::Right, dirB = circuit::OrthoDir::Right;
  circuit::OrthoRoute route;
  bool routable = false;
  bool curve = false;  // IS.4: a trace (no cable) along `points` as a smooth curve; not: along the axes
  // A trace (route / send): from pin … to pin (orthogonal). TX.cables: a cable has its two ends — the source pin and the
  // target pin, or an anchored param's control centre (n.x + ax, n.y + ay) — and hangs between them (cables.h).
  std::vector<graph::Point2> points;
  uint32_t net = 0;                     // wires into one summing input share a net (junction dots on the bus)
  // TL.1: from a lane (NodeKind::Lane): where the cable leaves its top edge (world x; doc::Wire::tap, else TL.7 at the
  // lane's left end), and whether the wire pins it (Wire::tap set).
  float tapX = 0.0f;
  bool tapPinned = false;
  // BR.patch-io: a wire crossing opened groups' frames is drawn as `hops` edges (hop 0 … hops − 1, consecutive in
  // ProjectPatch::edges, the same document wire): each from one socket to the next — out of each frame it leaves (into its
  // Out terminal's port, on from the capsule's port of that key), into each frame it enters (into the capsule's port, on
  // from its In terminal's). Only its ends are the wire's (checkAgainstGraph joins the pieces).
  uint8_t hop = 0, hops = 1;
  // BR.patch-io: a bus (route / send) into a summing input is drawn to its band's input socket (this Input node; the
  // edge itself still ends on the Σ), and a cable goes on from there into the Σ. BR.input-port: so is an audio lane's
  // chain edge (a trace out of the lane's left end round the band's left edge; the cable on from the socket).
  // BR22.B: and a MIDI lane's notes link (hop 0).
  uint32_t drawnTo = 0xFFFFFFFFu;
};

struct Band {
  doc::TrackId track;
  doc::TrackKind kind = doc::TrackKind::Midi;
  std::string name;
  uint32_t colour = 0x808080;   // 0xRRGGBB
  uint16_t depth = 0;           // group nesting (0 = top level)
  int32_t parent = -1;          // band index of the containing group
  uint32_t lastMember = kNone;  // group: band index of its last descendant (kNone: no members)
  bool active = true;           // the track's activator state (Track::active): lowered
  bool muted = false;
  uint32_t graphTrack = kNone;  // index into the LoweredProject's graph.tracks (kNone: not lowered)
  graph::TrackRole role = graph::TrackRole::Audio;
  uint32_t source = kNone, mixer = kNone, output = kNone;  // node indices (source: the Lane, or the Σ)
  uint32_t input = kNone;  // BR.patch-io: its input socket on its left edge (NodeKind::Input; kNone: none)
  uint32_t tuning = kNone;  // BR.tuning-block: a MIDI band's tuning block (NodeKind::Tuning; kNone: none)
  uint32_t groove = kNone;  // GL.2: a MIDI / audio band's groove block (NodeKind::Groove; kNone: none)
  uint32_t audioIn = kNone;  // RT.3: an audio band's Audio In terminal (NodeKind::AudioIn; kNone: none)
  std::vector<uint32_t> devices;                           // node indices (its blocks, list order)
  float y = 0, h = 0;          // world: the band's strip
  float x0 = 0, x1 = 0;        // world: its strip from the indent to the end of its chain
  // TX.drag-grow: its height before it grew down to hold its blocks and its right end before it reached them (the
  // canvas grows it again live from where a drag has them).
  float baseH = 0, baseX1 = 0;
  // TX.drag-grow: its mixer's x before it was placed right of the band's blocks (mixerFollows: not placed by the user).
  float mixerX0 = 0;
  float mixerPlacedX = 0;  // BR22.B: where the user placed its mixer (mixerFollows false; it may stand further right: mixerGivesWay)
  bool mixerFollows = false;
  // Groups: the container around the group's band and its members' bands.
  float cx0 = 0, cy0 = 0, cx1 = 0, cy1 = 0;
  // TL.1: its lane (world: laneX0 … laneX1 × laneY … laneY + laneH), at the bottom of its strip; a folded
  // band (its circuit collapsed) keeps its title strip and its lane.
  float laneY = 0, laneH = 0;
  float laneX0 = 0, laneX1 = 0;  // IS.3: … and its x range (Strips: ProjectPatch::laneX0 … laneX1 for every band, a laneH of 0 too)
  bool folded = false;
  // CI.1 (ticket 2026-12-21_17-45-35): a folded band reads as an arrangement track: no title strip and no ruler of its own
  // — its lane, and right of it, over its whole height, its HEADER in the track's colour (world x; 0, 0: not folded).
  // Folded neighbours sit kFoldedGap apart. CI.2: with ProjectPatch::mixerColumn an unfolded band has one too.
  float headX0 = 0, headX1 = 0;
  // TL.2: the automation sub-lanes shown under its lane (LayoutOptions::subLanes): their total height (world units), from
  // laneY + laneH down. A folded band keeps them.
  float subH = 0;
  // CV.2: the tracks left out of this model (LayoutOptions::onlyTracks) a cable of this band runs to or from — a sidechain,
  // a modulation, an Audio In, no plain route or send —, and their names ("Drums, Bass": in the band's title strip).
  std::vector<doc::TrackId> linked;
  std::string linkedNames;
};

// IS.3: a REGION: ground that blocks stand on — a track's own, or the inside of an opened device group —, in the region around
// it. Read off the bands and nodes when they have their places (buildProjectPatch), the same way for every layout.
struct Region {
  uint32_t band = kNone;    // the track whose ground it is (on)
  uint32_t node = kNone;    // the opened group's node; kNone: the track's own
  uint32_t parent = kNone;  // the region around it: a group's: the group's it is in, else its track's; a track's: its group
                            // track's (Band::parent; kNone: none)
  uint16_t depth = 0;       // a track's: Band::depth; a group's: one more than its parent's
};

// IS.4: a region drawn as an ISLAND: its outline, its name in the ground (world units; both scale with the zoom).
struct Island {
  enum class Look : uint8_t { Track, Instrument, Effects, Nested, Group, Master };
  Look look = Look::Track;
  IslandOutline outline;
  std::string name, tag;            // `tag`: small, after the name ("16 notes at once")
  float nameX = 0.0f, nameY = 0.0f;  // its left end, the middle of its capitals
  float nameSize = 0.0f;             // of its type; 0: no name
  float grow = 1.0f;                 // how much wider its lines and margins are than a small one's
  float x = 0.0f, y = 0.0f;          // IS.7b: a track's: its origin (doc::PlacePart::Island), world units; what is in it counts from there
  IslandRect nameRoom;               // … what its line goes round for its name (empty: no more than its blocks)
  std::vector<graph::Point2> way;    // … the way of its cable to the Σ around it, which the line there goes round too (IS.16: the
                                     // master's: to the Out)
  float corner = 0.0f;               // IS.16: of one that holds tracks: its line leaves the empty corners out that are more of it than that; 0: none
};
// IS.8: about how wide the ground draws a name (ems of the UI's bold face), closer than the room the layout leaves it; half the height
// a name on an island's line is hit in, in buttons' units (Node::labelK: 0.7 of the name's size is one of 16).
float nameEms(std::string_view name) noexcept;
inline constexpr float kLabelButton = 0.7f, kLabelHalf = 0.6f * 16.0f / kLabelButton;

struct ProjectPatch {
  std::optional<doc::CircuitLayout> layout = kStrips;  // IS.2: LayoutOptions::layout: how it was arranged
  std::vector<Band> bands;
  std::vector<Node> nodes;
  std::vector<Edge> edges;
  std::vector<uint32_t> chains;          // SV.2: the nodes that are chains of a rack (Node::chainGate)
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // bounds of the bands and nodes
  // IS.3: one per band, at the band's index, then one per opened device group in node order: an inner one after an outer one.
  std::vector<Region> regions;
  // TL.1: the x range all lanes have (one ruler over them, playhead and all); IS.3: 0, 0: there are none, or they do not
  // share one (each its own: Band::laneX0 … laneX1), and no pinned ruler.
  float laneX0 = 0, laneX1 = 0;
  uint32_t master = kNone;               // band
  // IS.4: what the layout decided, as data (nothing asks which one it was).
  std::vector<Island> islands;           // by region (index); empty: the layout draws bands and frames
  std::vector<doc::CircuitPlace> homes;  // IS.7b: the homes made in this build, for the view to keep (doc::keepCircuitHomes)
  float mixerScale = 2.0f;               // a mixer's size before the track's own factor (metrics::kMixerScale …)
  bool nudged = true;                    // a track's and a top-level block's place is its PatchNudge's dx, dy (Strips)
  // CI.2: LayoutOptions::mixerColumn — every band's header column right of the lanes (Band::headX0 … headX1, one range).
  bool mixerColumn = false;
  // TX.groups: the model holds only one group's contents (LayoutOptions::scope: the Device view's group panel): one band
  // (its track) without source, mixer or strip, the capsule and what is inside it. TX.free-rack: or one track's free
  // devices (LayoutOptions::freeTrack: the Device view's free-device rack).
  bool scoped = false;
  // MX.18: the model holds only the inside of one circuit area (LayoutOptions::root), in that interior's own units
  // (origin its (0, 0), scale 1): node 0 is the group's module (Node::rootHost), then its sockets and blocks at every
  // depth. `scoped` too (no bands, lanes or strips are drawn or hit).
  bool rooted = false;
  bool partial = false;  // CV.2: some tracks are left out (LayoutOptions::onlyTracks)
  uint32_t bandOf(doc::TrackId t) const noexcept;
  uint32_t nodeOf(doc::DeviceId d) const noexcept;  // a device inside a closed group: the group's block
};

// Layout metrics (world units).
namespace metrics {
inline constexpr float kLeft = 16.0f;       // left edge of a top-level band
inline constexpr float kIndent = 24.0f;     // per group level
inline constexpr float kTitle = 20.0f;      // band title strip (name), above the nodes
inline constexpr float kBandPad = 12.0f;    // under the nodes
inline constexpr float kBandGap = 12.0f;    // between bands
// CI.1: a folded band's header right of its lane (the arrangement's track header), its gap from the lane, the gap between
// two folded bands and the height of a folded band without a lane.
inline constexpr float kFoldedHeadW = 300.0f, kFoldedHeadGap = 2.0f, kFoldedGap = 2.0f, kFoldedBare = 72.0f;
inline constexpr float kColumnPad = 8.0f, kColumnTop = 20.0f, kColumnLaneW = 800.0f;  // CI.2: beside / above the column's mixers; the lanes' least width beside it
inline constexpr float kColumnHeadW = 140.0f;  // CI.3: the column's least width
inline constexpr float kNodeGap = 40.0f;    // between chain nodes
// BR22.B (ticket 2026-12-21_23-26-11 "there must always be a little bit of space between the instrument group and the
// mixer, we always need space to place new modules"): free lane between a band's last block and what ends the lane (its
// mixer, the header column, the lanes' right end).
inline constexpr float kMixerRoom = 160.0f;
inline constexpr float kFreeRowGap = 20.0f;  // TX.patching: between the chain and the free devices' row under it
inline constexpr float kBusGap = 56.0f;     // before a summing node (room for its bus)
inline constexpr float kBusColumn = 8.0f;   // between two buses' columns where they detour right of the mixers
inline constexpr float kPinTop = 24.0f;     // the main pin's offset from a node's top (the band's spine)
inline constexpr float kPinPitch = 12.0f;   // further pins
// TL.1: a band's lane — its default height, the gap above it (from the circuit) and under it (the band's bottom edge),
// and how far in from the deepest band's indent the lanes start. TL.4: a lane's top kLaneRulerH is its compact scrub
// ruler (under the cable tap edge), its clip row below it (kLaneH: both; the clip row as tall as before); a lane is at
// least kLaneMinH (a clip row of 16 under its ruler).
inline constexpr float kLaneRulerH = 16.0f;
inline constexpr float kLaneH = 56.0f + kLaneRulerH;
inline constexpr float kLaneMinH = kLaneRulerH + 16.0f;
inline constexpr float kLaneGapAbove = 8.0f, kLaneGapBelow = 4.0f;
// TL.5: the pin at an automation sub-lane's top left, before its name (logical px: drawn at the UI scale, not zoomed).
inline constexpr float kSubLanePin = 13.0f;
inline constexpr float kLaneInset = 8.0f;
inline constexpr float kSumW = 40.0f, kSumH = 32.0f;
// TX.mixer-look: the mixer's face (MixerFace, src/project_patch/mixer_face.cpp): its main section (header with M / S,
// the pan knob, the volume fader and readouts) kMixerH tall, then one row per send from kMixerSendTop (each send's pin
// on the right edge level with its row); expanded (a double-click), wider: longer send faders and their levels.
inline constexpr float kMixerW = 120.0f, kMixerWideW = 168.0f, kMixerH = 72.0f;
// TL.4: a mixer face's default scale (the user: "2x larger by default"); S-drag resizes it as a block (its track's
// doc::PatchNudge::scale is the factor on this default: 1 = 2×). Node::scale is the effective one.
inline constexpr float kMixerScale = 2.0f;
inline constexpr float kColumnMixerScale = 1.0f;  // CI.3: in the header column (LayoutOptions::mixerColumn)
inline constexpr float kMixerSendTop = 82.0f;  // the first send row's centre (and its pin)
inline constexpr float kExpandedPad = 16.0f;                // around an expanded device's atoms
inline constexpr float kCapsuleTitle = 20.0f;               // TX.groups: an opened group's title strip
inline constexpr float kCapsulePad = 12.0f;                 // around its contents
inline constexpr float kStripMaxW = 240.0f, kStripOsOnlyW = 60.0f, kStripInset = 20.0f, kStripFoot = 6.0f;  // BR22.B: on an opened frame (its corners' curve)
inline constexpr float kTerminalGap = 40.0f;  // BR22.C: an opened group's terminals to its members (its frame's side margins)
inline constexpr float kTerminalW = 36.0f, kTerminalH = 32.0f;  // its In / Out terminals' room in its inner layout
// BR.patch-io: frame sockets at least this far apart along the frame's edge; a band's input socket this far in from its
// left edge (clear of its colour bar).
inline constexpr float kSocketPitch = 16.0f, kInputInset = 8.0f;
inline constexpr float kInputRoom = 40.0f;  // … and a track with one (audio; BR22.B: MIDI) starts its chain this much further right
// BR.tuning-block: a MIDI band's tuning block — closed (a narrow vertical panel), opened (its MOS circle; the face's own
// header strip on top), BR.tuning-outside: grown to the full wheel (the region chart, kTuningWheelW, left of the circle
// column; as tall) — and the gutter between its right edge and the bands' left edge (kLeft).
inline constexpr float kTuningW = 16.0f, kTuningH = 80.0f;
inline constexpr float kTuningOpenW = 320.0f, kTuningOpenH = 432.0f, kTuningHeaderH = 28.0f;
inline constexpr float kTuningWheelW = 560.0f;
inline constexpr float kTuningGap = 40.0f;
// GL.2: a band's groove block — closed (a plate as the tuning block's), opened (the groove circle over its controls; the
// face's own header strip on top) — and the gap between it and the tuning block on its right.
inline constexpr float kGrooveW = 16.0f, kGrooveH = 80.0f;
inline constexpr float kGrooveOpenW = 300.0f, kGrooveOpenH = 540.0f, kGrooveHeaderH = 28.0f;
inline constexpr float kGrooveGap = 16.0f;
inline constexpr float kClosedGroupW = 168.0f, kClosedGroupH = 96.0f;  // a closed group's block (its miniature)
// MX.11 (Node "CIRCUIT AREAS"): the on-screen scales (canvas zoom × the area's scale) where an area's inside is drawn in
// full (circuit::CircuitCanvas::kFarZoom's step) and edited (kNearZoom's: titles and pins); the margin round its blocks
// inside the area, in the units of their places (the sockets' room left and right, a pad above and below).
// (BR.Y: detail 0.3 → 0.75, the edit zoom: under it a face's own text is under 7 px and takes no pointer anyway — the
// sketch, its equation at 8 … 16 px, reads better until the face can be used)
inline constexpr float kAreaDetailZoom = 0.75f, kAreaEditZoom = 0.75f;
inline constexpr float kAreaSketchZoom = 0.04f;  // BR.Y: from here a block in an area is a sketch (below: its outline)
inline constexpr float kAreaSideRoom = 28.0f, kAreaPad = 12.0f;
inline constexpr float kValueKnobW = 48.0f, kValueKnobH = 56.0f;      // GU.5b: a value block's knob
inline constexpr float kEditorTitleH = 20.0f;  // VP.6: a node editor's title strip (above the editor's picture)
// BR.S: a node editor's foot (under its picture and strip): its resize grip sits there, not over the picture's corner
// (where plugins have their own resize handle).
inline constexpr float kEditorFootH = 10.0f;
// PB.4: a plugin face (Node::pluginFace): the title strip (kEditorTitleH), a line for vendor and format, the "Open
// editor" button, then up to kPluginFaceKnobs knobs in rows of kPluginFaceCols cells, a "+n more" line under them.
inline constexpr float kPluginFaceInfoH = 14.0f, kPluginFaceButtonH = 18.0f, kPluginFacePad = 6.0f;
inline constexpr float kPluginFaceCellW = 46.0f, kPluginFaceCellH = 50.0f, kPluginFaceMoreH = 12.0f, kPluginFaceMinW = 148.0f;
inline constexpr size_t kPluginFaceKnobs = 8, kPluginFaceCols = 4;
// PB.7: a node editor's PARAMETER STRIP under its picture: one row per strip param (doc::pluginStripParams) — its name,
// a horizontal slider, its value — kStripPad above and below the rows; the node is at least kStripMinW wide with one.
// (BR.S: kStripValueW 52 -> 66: the plugin's own value text with its unit, and the × of a configured row)
inline constexpr float kStripRowH = 18.0f, kStripPad = 4.0f, kStripMinW = 220.0f, kStripNameW = 0.34f, kStripValueW = 66.0f;
}  // namespace metrics

// PB.4: the params plugin device `d`'s face shows as knobs (plugin_face.cpp): PB.7: its strip params first (`strip`:
// doc::pluginStripParams), then the plugin's own params that are not hidden, read-only or its bypass, those with a value
// on the device (a knob turned before) first, each group in the plugin's order; at most metrics::kPluginFaceKnobs, or as
// many as the user put in the strip (Device::configured) where that is more; `more` (out): how many such params it leaves out.
std::vector<uint32_t> pluginFaceParams(const doc::Device& d, std::span<const uint32_t> strip, size_t* more = nullptr);
// The face's size (world units) for plugin device `d` (its knob count and whether a "+n more" line shows).
ui::Vec2 pluginFaceSize(const doc::Device& d, std::span<const uint32_t> strip);
// PB.4 / PB.7: the centre of knob `i` of a plugin face `blockW` wide (face-local world units).
ui::Vec2 pluginFaceKnobAt(size_t i, size_t count, float blockW);
// PB.7: a node editor's strip: its height for `rows` rows (0: none), and row `i`'s rect and slider groove (face-local
// world units; the strip starts under the picture at `top` = kEditorTitleH + the editor's height).
float pluginStripHeight(size_t rows) noexcept;
ui::Rect pluginStripRow(size_t i, float top, float blockW) noexcept;
ui::Rect pluginStripGroove(size_t i, float top, float blockW) noexcept;

// An expanded device (opened to its atoms in place): the size of what is drawn inside its frame, from the view.
struct ExpandedSize {
  doc::DeviceId device;
  float w = 0, h = 0;  // inner bounds (world units); the frame adds kExpandedPad around and the title strip on top
};

// PF.2: what a build keeps for the next one, owned by the view (UI thread only).
//   layouts   opened groups' inner circuit layouts (graph::autoLayout, the costly part of a re-layout). An entry is
//             keyed by its group and the exact bytes of everything the layouter reads (its contents' roles, sizes,
//             port names and pin rows, the wires among them), so an edit that changes any of them misses and lays out
//             again; a build drops the entries it did not use.
//   derived   the tables derived from the document alone (the wires by track; each track's main path, stages and
//             racks), reused while LayoutOptions::snapshot and ::lowering are the very ones of the last build (a
//             resize, a nudge, a fold: view state only); held with them, so the pointers into the document stay valid.
class IslandArranger;  // IS.16: island_shapes.h

struct ModelCache {
  struct Entry {
    std::string key;                  // the layouter's inputs, serialised
    std::vector<graph::Point2> pos;   // each content's top-left from the layouter
    uint64_t used = 0;                // the build that last used it
  };
  std::unordered_map<uint32_t, Entry> entries;  // by group device id
  // BR.H: the places this build gave and the store does not have yet — a member of an opened group without a place
  // in it (laid out for the first time, or just moved in) at the layouter's place, `group` its group; `pin`: group
  // `device`'s slot then (x its chain pins' row, w × h; PatchNudge::pinTop, slotW, slotH); a block outside any group whose stored place was in
  // one (moved out, an undo): none (group 0, at 0, 0), which the view stores at once. It stores the others on the next
  // document change or move (ProjectPatchView::commitPlaces): until then they follow the layouter (a face settling its
  // size). The build already placed the blocks there: storing moves nothing, no second build.
  struct Placed {
    uint32_t device = 0, group = 0;
    float x = 0, y = 0;
    bool pin = false;
    float w = 0, h = 0;  // `pin`: its slot's size
    bool wall = false;   // BR22.B: a top-level block of a band shifted right by x (Builder::holdWall): added to its nudge
  };
  std::vector<Placed> placed;
  uint64_t epoch = 0;
  uint64_t hits = 0, misses = 0;  // layouts reused / made (tests)
  std::shared_ptr<const void> snapshot, lowering;
  std::shared_ptr<void> derived;
  std::shared_ptr<IslandArranger> arranger;  // IS.16: where the islands lay in the last build, and what for
  uint32_t arranged = 0;                     // … how often they had to be arranged so far (tests)
};

struct LayoutOptions {
  // PF.2: the view's cache (null: nothing kept) and what the document-derived part of it is keyed on (the build's
  // snapshot and lowering; null: not kept).
  ModelCache* layoutCache = nullptr;
  std::shared_ptr<const void> snapshot, lowering;
  // SW-A-04: `snapshot` differs from the cache's last one by view-only (Meta) edits alone (a rename, a colour, a panel's
  // look; the same lowering): the build keeps what the document's structure decides (graph indices, wire states, closed
  // groups' crossings, dead ends) and the per-track paths of the tracks it shares with the last snapshot.
  bool metaOnly = false;
  const doc::FrozenParts* frozen = nullptr;  // VS.53: what the renders that play replace (null: nothing)
  std::span<const ExpandedSize> expanded;
  std::span<const doc::TrackId> expandedMixers;  // mixer strips shown expanded (one row per send)
  const std::unordered_map<uint32_t, doc::PatchNudge>* nudges = nullptr;  // ViewState::patchNudges
  // SM.9: the groups' panel view state (ViewState::panelWindows): a closed group's panel is laid out with its folds.
  const std::unordered_map<uint32_t, doc::PanelWindowView>* panelViews = nullptr;
  // AP.9: the panel a device's type supplies (pq/views/panel/block_frame.h typePanel; the view keeps one per device),
  // null for none. Unset: no device is drawn as its type's panel.
  std::function<doc::PanelPtr(const doc::Device&)> typePanel;
  // VP.6: the editor size (world units) of a plugin device shown as a node editor, nullopt for any other (Node mode
  // off, not open yet). Unset: no node editors.
  std::function<std::optional<ui::Vec2>(const doc::Device&)> editorFace;
  // TX.mod-all: the centre (node-local world units) of the control that shows `param` on a device's face or panel, or
  // nullopt when none shows it (the param keeps a pin). Asked only for face and panel blocks' wired params. Unset: every
  // wired param has a pin.
  // (x, y) the control's centre, z how far left of it its clear column is (Port::aclear).
  struct Anchor {
    float x = 0, y = 0, clear = 0;
  };
  std::function<std::optional<Anchor>(const doc::Device&, std::string_view param)> controlAnchor;
  // SS.8b: doc::voiceContexts of the project, when the caller has them (null: worked out at the first group that asks).
  const doc::VoiceContexts* voices = nullptr;
  // … and of the project too, when the caller has them (null: made here): doc::GroupMixIndex, doc::wiresByTrack.
  std::shared_ptr<const doc::GroupMixIndex> mixes;
  std::shared_ptr<const doc::WiresByTrack> trackWires;
  // TX.groups: the groups drawn closed (a block with a miniature); every other group is opened (its capsule).
  std::span<const doc::DeviceId> closedGroups;
  // TX.groups: only this group (opened) and its contents (ProjectPatch::scoped; the Device view's group panel).
  doc::DeviceId scope;
  // MX.18 (unbounded zoom into nested circuits: a floating origin per container): only the inside of this group's
  // circuit area, laid out in the group's own units (ProjectPatch::rooted) — the same blocks, places, sockets, cables
  // and levels of detail as the area shows them in any outer model, × 1 / its areaScale about its origin, so float
  // world coordinates stay exact however deep the group is nested. Ignored (an unrooted model) when the group has no
  // node with a circuit area (gone, no area, inside a group drawn as a miniature). Wins over `scope` / `freeTrack`.
  doc::DeviceId root;
  // TX.free-rack: only this track's blocks off its main path (TX.all-free) that are not group members (a group off the
  // path with its contents), and the wires among them (ProjectPatch::scoped; the Device view's free rack). Ignored with
  // `scope`.
  doc::TrackId freeTrack;
  // TL.2: per track id, the total height (world units) of the automation sub-lanes shown under its lane (the
  // arrangement's per-track shown lanes, ArrangementAutomation; their heights its lane heights, logical px = world
  // units). Absent: none. Ignored in a scoped model (no lanes).
  const std::unordered_map<uint32_t, float>* subLanes = nullptr;
  // BR.Z: per track id, the height of its band's circuit (its strip without the lane block: Band::h − laneBlock) HELD
  // from before a document change that moved none of its blocks (ProjectPatchView::holdPlaces): the band keeps that
  // height (a block placed past it still grows it), whatever its path's and its off-path row's slots would take now —
  // so the bands under it do not move either. Absent: the layout's own. Not for a folded band.
  const std::unordered_map<uint32_t, float>* bandHeights = nullptr;
  // CI.2 (ticket 2026-12-21_20-23-15, the floating circuit): one column right of the lanes holds every band's header, and
  // an unfolded band's mixer (and the master's Out) under it, wherever the user placed it in the other circuit views.
  // The canvas keeps the column in view (ProjectCanvas::columnShift). Ignored in a scoped model.
  bool mixerColumn = false;
  // CV.2 (the user, 2026-12-23: "I want it to only show the device that you're currently clicked on"): only these tracks'
  // bands, a group with its members, a member whose group is not listed as a top-level band. Empty (or none of them in the
  // project): every track. A cable between two of them is drawn; one to a track left out is not (Band::linked names it).
  std::span<const doc::TrackId> onlyTracks;
  // IS.1: where everything stands (layouts.cpp). Built so far: Strips, Islands (IS.4).
  std::optional<doc::CircuitLayout> layout = kStrips;
  float aspect = 1.6f;  // IS.4: of the window (width / height) a layout that fills it arranges for
  const doc::ViewState* view = nullptr;  // IS.7b: where the homes made so far are (doc::circuitSpot); null: everything is new
  // IS.16: in which order the islands are arranged (where the rows stand, and the shuffles, are the project's).
  IslandOrder islandOrder = IslandOrder::Track;
  uint32_t arrangement() const noexcept { return arrangementOf(islandOrder); }  // the homes' (doc::LayoutPlaces)
};

// TX.mod-all: which edge of its block an anchored param's wire enters by (the one nearest the control; never the
// right edge, which holds the outputs), and where (world units).
enum class EntrySide : uint8_t { Left, Top, Bottom };
// TMM.13-fix2 (MM review H6): the left edge only for a control in the face's first column (its clear column reaches the
// edge); any other is entered down (or up) the gap beside it, never across the controls left of it.
inline EntrySide entrySide(const Node& n, const Port& p) noexcept {
  const float dl = p.ax, dt = p.ay, db = n.h - p.ay;
  if (p.ax - p.aclear <= 2.0f || (p.aclear == 0.0f && dl <= dt && dl <= db)) return EntrySide::Left;
  return dt <= db ? EntrySide::Top : EntrySide::Bottom;
}

// GU.2: whether model node `n` sits inside the opened capsule `cap` at any depth.
inline bool insideNode(const ProjectPatch& pp, uint32_t n, uint32_t cap) noexcept {
  if (cap == kNone) return false;
  uint32_t guard = 0;
  for (uint32_t c = n < pp.nodes.size() ? pp.nodes[n].capsule : kNone; c != kNone && c < pp.nodes.size() && guard < 32;
       c = pp.nodes[c].capsule, ++guard)
    if (c == cap) return true;
  return false;
}

// A world rect (x0, y0) … (x1, y1).
struct LaneRect {
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};
// BR22.B (Ctrl+G): blocks at `blocks` packed: their rough rows kept, stacked close; across, each as far left as its order
// allows — right of one in its row, or of one a cable (`cables`: index pairs) reaches it from, with room for the cable.
// No order reversed, none overlap; the gaps at `scale` (the blocks'). Their new top-left corners, from (0, 0).
std::vector<graph::Point2> packBlocks(std::span<const LaneRect> blocks, std::span<const std::pair<uint32_t, uint32_t>> cables,
                                      float scale = 1.0f);
// IS.3: region `r`'s rect: a track's own ground (a group track's: the container around its members), an opened group's frame.
LaneRect regionRect(const ProjectPatch& pp, const Region& r) noexcept;
// IS.3: the innermost region at world point `w` on band `band`'s ground (kNone: on any): an opened group's, but never that of a
// node of `skip` or of one inside it (what is being dragged), else the band's own (kNone for band kNone). WHICH band's ground
// a point is on is the layout's to say: ProjectCanvas::bandAt.
uint32_t regionAt(const ProjectPatch& pp, graph::Point2 w, uint32_t band, std::span<const uint32_t> skip = {}) noexcept;
// TL.1: band `b`'s whole lane (world units): its top edge (the cable taps), its ruler, its clip row. (IS.3: all of it is in the
// band; the model is still handed in, as to all of these.)
inline LaneRect laneStrip(const ProjectPatch&, const Band& b) noexcept { return {b.laneX0, b.laneY, b.laneX1, b.laneY + b.laneH}; }
// TL.4: its compact scrub ruler along its top, and its body under it (the clip row: what the lane editor edits).
inline LaneRect laneRuler(const ProjectPatch&, const Band& b) noexcept {
  return {b.laneX0, b.laneY, b.laneX1, b.laneY + (b.folded ? 0.0f : std::min(b.laneH, metrics::kLaneRulerH))};  // CI.1: folded: none
}
inline LaneRect laneBody(const ProjectPatch&, const Band& b) noexcept {
  return {b.laneX0, b.laneY + (b.folded ? 0.0f : std::min(b.laneH, metrics::kLaneRulerH)), b.laneX1, b.laneY + b.laneH};
}
// Whether a band's lane has a clip row (a MIDI or an audio track; group / return / master lanes hold automation only).
inline bool hasClipRow(const Band& b) noexcept { return b.kind == doc::TrackKind::Midi || b.kind == doc::TrackKind::Audio; }
// TL.2: band `b`'s automation sub-lanes, all of them (world units: under its lane, as wide; empty when none).
inline LaneRect subLanesBody(const ProjectPatch&, const Band& b) noexcept {
  return {b.laneX0, b.laneY + b.laneH, b.laneX1, b.laneY + b.laneH + b.subH};
}
// The space a band's lane takes at its bottom (with its gaps; TL.2: and its automation sub-lanes under it).
inline float laneBlock(const Band& b) noexcept {
  if (!(b.laneH > 0.0f)) return 0.0f;
  return b.folded ? b.laneH + b.subH : metrics::kLaneGapAbove + b.laneH + b.subH + metrics::kLaneGapBelow;  // CI.1
}
// BR22.B: the leftmost x a top-level block of band `b` may have (ticket 2026-12-21_23-32-36): right of the band's left edge
// and of its input jack — where the layout starts its main path.
inline float bandWall(const Band& b) noexcept {
  return b.x0 + 8.0f + (b.input != kNone ? metrics::kInputRoom : 0.0f);
}
// BR22.B: whether a mixer the user placed at (x, y, h) moves right of a block at (bx, by, bh): one that starts left of it at
// its height (metrics::kMixerRoom between them).
inline bool mixerGivesWay(float x, float y, float h, float bx, float by, float bh) noexcept {
  return bx < x && by < y + h && by + bh > y;
}
// CI.1: where band `b`'s title is (its name, fold triangle, automation toggle; a drag there moves the band): the strip
// along its top, or its header right of the lane when folded.
inline LaneRect bandTitleRect(const Band& b) noexcept {
  return b.folded && b.headX1 > b.headX0 ? LaneRect{b.headX0, b.y, b.headX1, b.y + b.h} : LaneRect{b.x0 - 8.0f, b.y, b.x1, b.y + metrics::kTitle};
}
// TL.1: a MIDI lane's PORT CHIPS over the left end of its top edge, one per output of its lane node in order (its notes,
// then doc::kNoteOutputs: Hz, gate, velocity): a cable drawn up from one is of that output. World units.
inline constexpr std::string_view kLanePortLabels[] = {"notes", "Hz", "gate", "vel"};
inline constexpr float kLaneChipH = 12.0f, kLaneChipGap = 2.0f, kLaneChipLeft = 4.0f;
inline constexpr float lanePortChipW(size_t port) noexcept { return 7.0f * static_cast<float>(kLanePortLabels[port].size()) + 10.0f; }
// Chip `port` of band `b`'s lane (empty: not a MIDI lane, no such output, the lane too narrow for it).
inline LaneRect lanePortChip(const ProjectPatch&, const Band& b, size_t port) noexcept {
  if (b.kind != doc::TrackKind::Midi || b.laneH <= 0.0f || b.folded || port >= std::size(kLanePortLabels)) return {};
  float x = b.laneX0 + kLaneChipLeft;
  for (size_t i = 0; i < port; ++i) x += lanePortChipW(i) + kLaneChipGap;
  if (x + lanePortChipW(port) > b.laneX1) return {};
  return {x, b.laneY - kLaneChipH - 1.0f, x + lanePortChipW(port), b.laneY - 1.0f};
}

// RT.3: an audio band's Audio In terminal over the left end of its lane's top edge (where a MIDI lane has its port
// chips): "Audio In", then its source chip when there is one (`source`: Port::label of its input). World units.
// The node's rect starts at its socket (x0); the chip's body starts kAudioInRing right of it (room for the ring).
inline constexpr std::string_view kAudioInLabel = "Audio In";
inline constexpr float kAudioInPad = 5.0f, kAudioInCharW = 6.0f, kAudioInRing = 7.0f;
inline float audioInLabelW() noexcept { return kAudioInCharW * static_cast<float>(kAudioInLabel.size()) + 2.0f * kAudioInPad; }
inline float audioInChipW(std::string_view source) noexcept {
  const float label = kAudioInRing + audioInLabelW();
  return source.empty() ? label : label + kAudioInCharW * static_cast<float>(source.size()) + 2.0f * kAudioInPad;
}
inline LaneRect audioInChip(const ProjectPatch&, const Band& b, std::string_view source) noexcept {
  if (b.kind != doc::TrackKind::Audio || b.laneH <= 0.0f) return {};
  const float x = b.laneX0 + kLaneChipLeft;
  return {x, b.laneY - kLaneChipH - 1.0f, std::min(x + audioInChipW(source), b.laneX1), b.laneY - 1.0f};
}

// The y offset of pin `i` (an input, or an output) from its node's top: the main pin (0) at the band's spine, the rest
// a row below each; a Σ's and Out's at their middle. TL.1: a lane's (hidden) pins on its top edge.
inline float pinOffset(const Node& n, size_t i) noexcept {
  if (n.symbol && i < n.symbol->inputs.size()) return n.symbol->inputs[i].y;  // GU.5b (inputs: pinOffset(n, i, false) for outputs)
  switch (n.kind) {
    case NodeKind::Sum: return 16.0f;
    case NodeKind::Output: return 8.0f;
    case NodeKind::Lane:
    case NodeKind::Input: return 0.0f;
    case NodeKind::Device:  // TX.resize; TX.groups: an opened group's chain pins at its inner spine
      return ((n.pinTop > 0.0f ? n.pinTop : metrics::kPinTop) + metrics::kPinPitch * static_cast<float>(i)) * n.scale;
    case NodeKind::Terminal: return metrics::kTerminalH * 0.5f * n.scale;  // TX.group-resize: scaled with its group
    case NodeKind::Tuning: return metrics::kPinTop;  // BR.tuning-block: no pins (BR22.B); its top level with the band's spine
    case NodeKind::Strip: return n.h * 0.5f;
    case NodeKind::Track: return n.h * 0.5f;  // IS.4 (its ports say where: Port::y)
    case NodeKind::Groove: return metrics::kPinTop;  // GL.2: no pins; its top level with the tuning block's
    case NodeKind::Mixer:  // TX.mixer-look: in / out under the header; a send's pin level with its row (TL.4: scaled)
      return (i == 0 ? metrics::kPinTop : metrics::kMixerSendTop + metrics::kPinPitch * static_cast<float>(i - 1)) * n.scale;
    default: return metrics::kPinTop + metrics::kPinPitch * static_cast<float>(i);
  }
}

// GU.5b: input `i` (input) or output `i` of `n`: an atom block's symbol puts its inputs and outputs at their own rows.
// BR.patch-io: a frame socket at its own row (Port::y).
inline float pinOffset(const Node& n, size_t i, bool input) noexcept {
  if (const std::vector<Port>& ports = input ? n.inputs : n.outputs; i < ports.size() && ports[i].jack) return ports[i].jy;  // MX.4
  if (const std::vector<Port>& ports = input ? n.inputs : n.outputs; i < ports.size() && ports[i].y >= 0.0f) return ports[i].y;
  if (n.symbol) {
    const std::vector<circuit::PinSpec>& pins = input ? n.symbol->inputs : n.symbol->outputs;
    if (i < pins.size()) return pins[i].y;
  }
  if (n.symbol && !input) return n.h * 0.5f;
  return pinOffset(n, i);
}

// Where input `i`'s wires meet node `n` (world units): its pin on the left edge, or (TX.mod-all) for an anchored param
// the point of the edge nearest its control, level with it (the canvas draws on from there to the control).
inline graph::Point2 inputEntry(const Node& n, size_t i) noexcept {
  if (i < n.inputs.size() && n.inputs[i].jack) return {n.x + n.inputs[i].jx, n.y + n.inputs[i].jy};  // MX.4: on its jack
  if (i < n.inputs.size() && n.inputs[i].anchored) {
    const Port& p = n.inputs[i];
    switch (entrySide(n, p)) {
      case EntrySide::Left: return {n.x, n.y + p.ay};
      case EntrySide::Top: return {n.x + std::max(2.0f, p.ax - p.aclear), n.y};
      case EntrySide::Bottom: return {n.x + std::max(2.0f, p.ax - p.aclear), n.y + n.h};
    }
  }
  return {n.x + (i < n.inputs.size() ? n.inputs[i].x : 0.0f), n.y + pinOffset(n, i, true)};
}

// TX.orbit-ports: where output `i` / input `i` of `n` meets its wires — an orbiting main port's settled place (Node::
// Orbit), else its pin on the right edge / inputEntry.
inline graph::Point2 outPortPoint(const Node& n, size_t i) noexcept {
  if (i < n.outputs.size() && n.outputs[i].jack) return {n.x + n.outputs[i].jx, n.y + n.outputs[i].jy};  // MX.4: on its jack
  if (i == 0 && n.orbitOut.on) return n.orbitOut.at;
  if (n.kind == NodeKind::Lane) return {n.x, n.y};  // TL.1: each cable at its own tap (Edge::tapX)
  return {n.x + n.w + (i < n.outputs.size() ? n.outputs[i].x : 0.0f), n.y + pinOffset(n, i, false)};
}
inline graph::Point2 inPortPoint(const Node& n, size_t i) noexcept {
  if (n.orbitIn.on && n.mainIn >= 0 && i == static_cast<size_t>(n.mainIn)) return n.orbitIn.at;
  return inputEntry(n, i);
}
inline bool portOrbits(const Node& n, size_t i, bool input) noexcept {
  return input ? n.orbitIn.on && n.mainIn >= 0 && i == static_cast<size_t>(n.mainIn) : n.orbitOut.on && i == 0;
}

// The project patch of `project` as lowered into `lowered` (doc::lower with the same project; its library for device
// ports), described with `devices` (the blocks' names; may be null). Never fails: what is not lowered is drawn dim.
ProjectPatch buildProjectPatch(const doc::Project& project, const doc::LoweredProject& lowered,
                               const doc::DeviceLibrary* devices, const LayoutOptions& options = {});

// Checks a patch against the graph it was built from (tests, debug builds): every lowered track has exactly one band
// with its role; every device call `d<id>` of a track patch is a lowered Device node of that band (and every lowered
// Device node is a call); every graph wire is exactly one edge of the matching kind between the matching bands' nodes
// (out → in: route into the destination's Σ; post / pre → s<id>: a send of the source's mixer into the return's Σ;
// m<id>: the modulation edge of wire id), and every other edge is internal (notes, chain, same-track modulation into a
// param pin the track patch drives); groups contain their members. Returns "" when they match, else the first
// difference.
std::string checkAgainstGraph(const ProjectPatch& patch, const doc::Project& project, const doc::LoweredProject& lowered);

}  // namespace pq::views::project_patch
