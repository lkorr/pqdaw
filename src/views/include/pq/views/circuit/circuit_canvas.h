#pragma once

// The circuit canvas (T4.2, SPEC §7.3): a zoomable, pannable schematic of one CircuitScene — symbols, orthogonal wires
// coloured and thickened by kind and rate (bool thin green-ish, param thin grey, audio thicker in the signal colour,
// poly doubled, modulation into a parameter dashed), junction dots where a net branches (crossings have none), labels,
// selection and hit testing. It is the base of the circuit editor (T4.4: editing, text pane), live probing (T4.5) and
// the project patch view (T4.13); those build on the hooks below rather than on its internals.
//
// View: `View::x/y` is the world point at the canvas's top-left corner and `zoom` the logical px per world unit (device
// px = zoom × UI scale). Ctrl+wheel zooms at the pointer, the wheel pans (Shift: horizontally), the middle button (or
// Alt + left) drags the view, F fits the scene, = / − zoom, Esc clears the selection. Left click selects a node or wire
// (Shift adds, Ctrl toggles), a left drag on empty space selects with a rubber band, a double-click on a subcircuit or
// filter calls onOpen.
//
// Level of detail by zoom: Far (< 0.3): nodes as outlined boxes, wires 1 px in one colour, no dots or text — the whole
// picture cached in world-anchored chunks of 256 device px (two coverage tiles each: wires, nodes), so a pan or a settled
// frame draws ≈ 2 quads per chunk whatever the patch's size; while zooming the previous level's chunks are stretched,
// missing chunks are drawn directly and built in onFrame (≤ 4 per frame); the selection and the hovered item are drawn
// over them; Mid (< 0.75): symbols and
// styled wires with junction dots; Near: also titles, captions and (from zoom 1) pin labels in the UI font. Symbol bodies
// are cached as coverage tiles (pq/ui/tile_atlas.h, two per distinct body: fill and stroke) rasterised once per zoom
// level (pq/ui/raster.h) after a zoom settles, so a settled frame draws each symbol as two quads; while zooming, the
// previous level's tiles are drawn stretched, and without a tile atlas (no GPU) the bodies are drawn directly.
// Culling goes through the scene's spatial grid. Pan and zoom repaint the canvas; a selection or hover change repaints
// only the canvas too. Idle: no frames, no timers.
//
// Meta-module faces (TMM.4, pq/views/meta/meta_face.h): a node of CircuitScene::faces is drawn as its face instead of a
// symbol, at EVERY level of detail (Far included: faces are left out of the Far chunks and drawn over them, so zooming
// out removes nothing). A face's static layers are coverage tiles per exact zoom shared by every face of its type (built
// with the symbol tiles after a zoom settles, stretched meanwhile); its jacks and live layer are geometry each frame.
// Pointer events over a face's control go to the face in face-local world units (a drag at zoom 0.05 works as at 3);
// over its frame they select / move / open the node as for any block. While a bound VoiceTapReader is live and its face
// visible, a readout timer (OP.2) polls the readers and damages only the faces' live rects; otherwise nothing runs.
// TX.panel-faces: the same path hosts device panels (SceneFace::panel, made by panelMaker: pq/views/devices/
// panel_face.h) — any views::Face; a face with its own clock wakes the canvas (FaceHost::faceNeedsUpdate, Face::nextWake)
// and is laid out again once a zoom settles (Face::prepare).
//
// Hanging cables (TX.cables, SceneWire::cable; pq/views/circuit/cables.h): a cable wire is drawn over the blocks (after
// the faces and labels) as a glossy tube — width by zoom, a cylindrical shade across it, a specular highlight, a soft
// drop shadow, a plug at each end, coloured by its signal kind — following its simulated rope (CableSim: the scene's
// rest shape until something moves; a block moved, a drag offset or a control's anchor moving makes it swing and
// settle). Frames run only while a cable is awake; idle = none. A cable over a face whose control the pointer is on is
// drawn at kCableFade, and a press there goes to the control unless it is on a cable's end (its plug). Far: the rest
// shapes in the cached chunks, thin and in one colour, no motion, no glow. Glow: the host's cableLevels (0 … 1 per cable)
// polled on the readout grid (OP.2: ui::Widget::requestReadoutTimer) only while cableSignalLive() (and once after) and only for visible cables; a glowing
// cable is lit around (additive) with light flowing along it from source to target. Silent: no polls, no repaints.
// SW.P6: a poll damages a few rects along a lit rope (not its bounding box), every poll while its light flows (3 px
// and wider), a thinner one only when its halo's level moved a visible step.
//
// UI thread only.

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pq/graph/patch.h"
#include "pq/ui/widget.h"
#include "pq/views/circuit/circuit_scene.h"
#include "pq/views/meta/meta_face.h"

namespace pq::views::circuit {

struct CanvasHit {
  enum class Kind : uint8_t { None, Node, Pin, Wire };
  Kind kind = Kind::None;
  uint32_t index = UINT32_MAX;  // node, pin or wire index in the scene
  bool operator==(const CanvasHit&) const = default;
};

class CircuitCanvas : public ui::Widget {
public:
  explicit CircuitCanvas(std::string name = "circuit");
  ~CircuitCanvas() override;

  // The scene to show (shared: a canvas never changes it). fit = frame the whole scene at the next layout. keepTiles
  // (T4.4: an edited patch's next scene): symbol body tiles stay (a body's pixels depend only on its bodyKey and the
  // zoom), so an edit rasterises only the bodies that are new; the far-level chunks are rebuilt either way.
  // BR.B: a host must not call it while the canvas paints (painting()): a face's paint that edits the document (a panel
  // rebuilt under an open drag cancels its gesture) reaches the host's document handler there — the host defers its
  // rebuild to its next frame. If one does anyway, the canvas stops that paint where it is (its faces were rebuilt
  // under it) and paints again the next frame.
  void setScene(std::shared_ptr<const CircuitScene> scene, bool fit = true, bool keepTiles = false);
  const std::shared_ptr<const CircuitScene>& scene() const noexcept;
  bool painting() const noexcept;

  struct View {
    double x = 0.0, y = 0.0;  // world point at the canvas's top-left corner
    double zoom = 1.0;        // logical px per world unit
    bool operator==(const View&) const = default;
  };
  static constexpr double kMinZoom = 0.02;
  static constexpr double kMaxZoom = 8.0;
  static constexpr double kFarZoom = 0.3;    // below: Far detail
  static constexpr double kNearZoom = 0.75;  // from here: Near (text)
  static constexpr double kPinLabelZoom = 1.0;
  static constexpr double kZoomSettleSeconds = 0.12;  // tiles are rebuilt this long after the last zoom step
  const View& view() const noexcept;
  void setView(const View& v);
  void fitAll();                                // the whole scene, centred, at most zoom 2
  // M4 review M15: the view a patch opens at: fitAll when that is readable (≥ kNearZoom), else kNearZoom on the
  // outputs (setScene(…, fit = true) does this).
  void fitToRead();
  void zoomAt(ui::Vec2 device, double factor);  // keeps the world point under `device` where it is
  void panBy(float dxDevice, float dyDevice);
  // MX.18 (docs/plans/MX.md "MX.18"): the zoom's limits.
  //  - setZoomLimits: what setView clamps to (default kMinZoom … kMaxZoom). A host that re-roots its scene (the project
  //    patch view: the view's zoom is relative to the interior it is rooted in) sets them wide.
  //  - A zoom STEP (zoomAt: the wheel, + / −) stops at a floor and a cap and never moves a zoom that is already past
  //    one further out: the floor is where the whole scene with a margin is seen (half the zoom that fits it, at most
  //    1, never under the limits' min) — more than that shows nothing; the cap is the limits' max, or what the host's
  //    onZoomCap gives for a step about that device point (when set).
  //  - setFarLevel(false): the Far level of detail (the cached far picture) is never used — the nodes' own levels
  //    (SceneNode::boxZoom / sketchZoom) decide alone (a rooted scene shows what its outer scene showed).
  //  - onViewMoved: the view changed (a set, a pan, a zoom, a fit). Not called while nothing moves. A host must not
  //    replace the scene inside it (it may come from inside a pointer event): it notes it and acts at its next frame.
  void setZoomLimits(double min, double max);
  double zoomFloor() const noexcept;
  void setFarLevel(bool on);
  // IS.4: how thin the cables get, zoomed out (logical px; default 1.25): a scene with no far level has them thinner, and
  // paler the further out.
  void setLeastCable(float px);
  std::function<double(ui::Vec2 device)> onZoomCap;
  std::function<double()> onZoomFloor;  // SS.1: the host's floor, where that is further out than the scene's (0: none)
  std::function<void()> onViewMoved;
  std::function<void()> onMovedByHand;  // IS.5: … about to be, by a pan or a zoom of the user's (a host's own flight ends there)
  float deviceScale() const noexcept;           // device px per world unit (zoom × UI scale)
  ui::Vec2 toDevice(graph::Point2 world) const noexcept;
  graph::Point2 toWorld(ui::Vec2 device) const noexcept;

  enum class Lod : uint8_t { Far, Mid, Near };
  Lod lod() const noexcept;

  // Topmost pin, else node, else wire under a device point (pins within 5 px, wires within 4 px).
  CanvasHit hitTest(ui::Vec2 device) const noexcept;
  // T4.16c: what the pointer rests on (the last move's hit test, as drawn in the hover colour; not updated during a
  // drag), and whether a middle / Alt drag is panning the view now (subclasses' cursorAt).
  const CanvasHit& hovered() const noexcept;
  bool panning() const noexcept;
  // Alt is held: a left press pans (T4.16-fix1: the cursor shows it before the press).
  bool altHeld() const noexcept;

  struct Selection {
    std::vector<uint32_t> nodes, wires;  // sorted
  };
  const Selection& selection() const noexcept;
  void select(std::span<const uint32_t> nodes, std::span<const uint32_t> wires, bool add = false);
  void clearSelection();
  bool nodeSelected(uint32_t node) const noexcept;
  bool wireSelected(uint32_t wire) const noexcept;

  // Hooks for the views built on the canvas.
  std::function<void()> onSelectionChanged;
  std::function<void(const CanvasHit&)> onHoverChanged;
  std::function<void(uint32_t node)> onOpen;  // double-click on a subcircuit or filter
  // BR.J (Q?-BR.I-b): where the scene's pins are drawn in device px (pinPoint, toDevice) changed outside a layout of
  // the canvas: a new scene, the view panned / zoomed / fitted, an orbiting port's slide step, hold or snap. A host
  // that draws over the canvas at its pins (the cable layer over the free rack) follows here; nothing runs while
  // nothing moves (no per-frame poll). May be called during a layout pass (a host's arrange rebuilds the scene).
  std::function<void()> onPinsMoved;
  // T4.5 (bool wires lit when high): drawn in circuit.wireBoolLit. Repaints only when the flag changes.
  void setWireLit(uint32_t wire, bool lit);
  // CD.1: one scene wire drawn as a selected one is, the selection untouched (a host's drop target; UINT32_MAX: none; a new
  // scene has none).
  void markWire(uint32_t wire);
  uint32_t markedWire() const noexcept;
  // T5.x-circuit-chain (M4 review L13): pin stubs drawn only from the Near level (the overviews built on the canvas: the
  // project patch view and the track chain circuit read as boxes and wires when zoomed out). Off by default.
  void setPinStubsNearOnly(bool on);
  // ... and the terminal name pills (M15: below Near, inputs / params / outputs / exports keep their names) only from
  // this zoom (0, the default: at every level). The overviews set kFarZoom: zoomed far out, a whole device's
  // terminals would bury its boundary's title.
  void setTerminalPillMinZoom(double zoom);
  // TMM.13-fix2: a fit that leaves room across puts the contents at the left edge (the margin in), not centred.
  void setFitAlignLeft(bool on) noexcept;

  // ---- TMM.4: meta-module faces ----
  // What a face of the scene edits and shows (the host's document target and voice reader). Unset, or a null target:
  // the type's defaults, read-only. setScene calls it for every face; rebindFaces() again (the host's state moved).
  struct FaceBinding {
    std::unique_ptr<MetaTarget> target;
    VoiceTapReader* voices = nullptr;
    // TX.spectrum: where a face that shows its signal's analysis finds its feed (Face::setAnalysis; empty: none).
    std::function<devices::SpectrumFeed*()> analysis;
  };
  std::function<FaceBinding(const SceneFace&)> faceBinder;
  void rebindFaces();
  // The meta face on scene node `node` (null: none), the meta faces in scene order.
  MetaFace* faceOn(uint32_t node) const noexcept;
  // BR.ui: the face of any kind on scene node `node` (a meta face, a panel, a mixer face; null: none).
  Face* hostedFace(uint32_t node) const noexcept;
  // MX.24: the face on scene node `node` takes the key focus with its element `element`'s text selected (Face::focusText;
  // the canvas takes the tree's focus). False: no face there, or no such field.
  bool focusFaceText(uint32_t node, uint32_t element);
  // SW.U4: THE KEYBOARD on the canvas. selectNeighbour: the nearest shown block from the one selected in direction
  // (dx, dy) (nothing selected: the one nearest the view's centre) becomes the selection, panned into view when it is
  // not. focusFaceControls: the face on scene node `node` takes the key focus with its first control focused
  // (Face::focusControl, wrapping: Tab / Shift+Tab walk its controls, Esc gives the keys back). onKey: the arrows and
  // Enter (on the one selected block) run these. False: nothing to select / no face or no control there.
  bool selectNeighbour(int dx, int dy);
  bool focusFaceControls(uint32_t node);
  // SW.U4: the context-menu key right-clicks the one selected block's title strip (else the canvas's centre).
  std::optional<ui::Vec2> contextMenuPoint() const override;
  size_t faceCount() const noexcept;
  MetaFace& faceAt(size_t i) const noexcept;
  uint32_t faceNode(size_t i) const noexcept;
  // ---- TX.panel-faces: stock device panels as faces ----
  // Makes the face of a panel entry of the scene (SceneFace::panel): the host's (the project patch view: the device's
  // Device-view panel, bound to the document). Unset or null: the node is drawn as a plain block. A new scene keeps the
  // panel face of the same owner and path. Panels are hosted exactly like meta faces (one path: drawn at every level of
  // detail over the Far chunks, pointer events on their controls routed to them in face-local world units, keys and
  // text for the one the last press went to, their own timers through Face::update / nextWake).
  // SPARSE FACES. A scene of more than kEagerFaces faces makes a face when its block is first on screen and
  // at least kLeastFacePx wide or high, at most kFacesPerFrame a frame; until then, and below that size, the block is drawn
  // as its plain plate. A face off the screen (or too small) for kFaceKeepSeconds is dropped, but for the kFacesKept seen
  // last, also while the canvas's view is hidden; what it alone kept (Face::saveLocal) goes to the one made in its place.
  // Whatever has to do with one block (a press, a hover, faceOn, panelOn, faceAt …) makes its face; the made… accessors and
  // the canvas's own passes over all faces do not. A smaller scene makes all its faces with the scene, and keeps them.
  static constexpr size_t kEagerFaces = 256, kFacesKept = 64;
  static constexpr uint32_t kFacesPerFrame = 32;
  static constexpr float kLeastFacePx = 6.0f;
  static constexpr double kFaceKeepSeconds = 20.0;
  void setEagerFaces(size_t n, size_t kept = kFacesKept);  // (tests; from the next scene on)
  bool sparse() const noexcept;
  size_t facesMade() const noexcept;               // how many there are now
  Face* madeFaceOn(uint32_t node) const noexcept;  // the face of any kind on scene node `node`, null: none or not made
  MetaFace* madeFaceAt(size_t i) const noexcept;   // faceAt, null: not made
  Face* madePanelAt(size_t i) const noexcept;      // panelAt, null: not made
  std::function<void(bool)> onZooming;             // IS.9: zooming() changed
  std::function<void()> onFacesMade;               // sparse: faces were made (from onFrame, once all on screen are there)
  std::function<void()> onFacesDropped;            // sparse: the faces out of sight were looked through (a timer)
  std::function<std::unique_ptr<Face>(const SceneFace&)> panelMaker;
  size_t panelCount() const noexcept;
  Face& panelAt(size_t i) const noexcept;
  uint32_t panelNode(size_t i) const noexcept;
  Face* panelOn(uint32_t node) const noexcept;
  // DR.1: device point `pos` in the units of the face on scene node `node` (its node may be scaled); nullopt: no face.
  std::optional<ui::Vec2> faceLocal(uint32_t node, ui::Vec2 pos) const noexcept;
  // TL.6: repaints part of the face on scene node `node` — face-local rect `local` (null: the whole face) — in device px
  // clipped to the canvas; nothing while it is not on the canvas (an automated control the playhead moved).
  void damageFace(uint32_t node, const ui::Rect* local = nullptr);
  // TL.6: whether the face on scene node `node` is on the canvas now (shown, inside its rect).
  bool faceVisible(uint32_t node) const noexcept;
  // The cables that end on a control follow it now, and are damaged where that moves them (a value changed: a slider's handle). The
  // paint does it too, for a face it lays out; those are damaged for the next frame.
  void followControls();
  // A reader may have become live (a note, the transport): poll the faces now and keep animating while one is live.
  void wakeFaces();
  bool animatingFaces() const noexcept;  // the face readout timer is armed
  // TMM.7: a key for the face the last press went to (a keyframe's Delete); true: consumed. onKey calls it first;
  // hosts that handle keys before CircuitCanvas::onKey (the project view's Delete) call it before theirs.
  bool faceKey(const ui::KeyEvent& e);
  // Benchmarks (A/B): off draws face nodes as plain blocks and routes nothing to them.
  void setFacesShown(bool on);
  bool facesShown() const noexcept;
  // SM.10: the canvas is going off the screen (its view hidden): every face hears setShown(false). (A face on screen
  // again hears setShown(true) at the next paint or poll.)
  void hideFaces();
  // TX.block-drag: a face on a node scaled below this (SceneNode::scale: a block shrunk to a miniature) is drawn but has
  // no controls — presses, hover and wire drops there are the block's (select, move, open), so a tiny block can be
  // grabbed. Zooming out never takes a face's controls (a face far out keeps them, as before); BR20.D: zooming in gives
  // a miniature its controls once it is drawn at least kFaceMiniatureScale of its own size (scale × zoom: a block placed
  // at zoom 16 is scaled to 1/16 to look its usual size there, and its controls work). MX.11: a node with
  // SceneNode::minZoom (inside a circuit area) goes by that instead — its controls from that zoom on; SceneNode::boxZoom:
  // below it the node is drawn as its box outline only (face, cables, sockets, labels left out; not laid out, no tiles,
  // no polls).
  static constexpr float kFaceMiniatureScale = 0.25f;
  static constexpr bool miniatureFace(float scale, double zoom) noexcept {
    return scale < kFaceMiniatureScale && static_cast<double>(scale) * zoom < static_cast<double>(kFaceMiniatureScale);
  }

  // ---- TX.cables ----
  static constexpr float kCableFade = 0.3f;
  // Off (tests, goldens): cables jump to their rest shapes at once; on (default): they swing and settle.
  void setCablesAnimated(bool on);
  bool cablesAnimated() const noexcept;
  bool cablesMoving() const noexcept;  // a cable swings (the canvas runs frames until it settles)
  // SS.2: only what is on it, on nothing: no ground colour, no background art, no grid (a picture that is laid on another ground).
  void setBare(bool on);
  // The cable of scene wire `wire` as it hangs now (world units, source → target; empty: not a cable), its middle.
  std::span<const graph::Point2> cablePoints(uint32_t wire) const noexcept;
  graph::Point2 cableMidpoint(uint32_t wire) const noexcept;
  // CD.1: the scene wires whose cables, as they hang now, pass through world rect (x0, y0) … (x1, y1) (appended to `out`;
  // not those of nodes too small to take the pointer).
  void cablesThrough(float x0, float y0, float x1, float y1, std::vector<uint32_t>& out) const;
  // TX.block-drag: blocks being dragged while the scene still has them where they were. Scene nodes `nodes` (sorted) are
  // LIFTED: drawn `offset` (world units) from their place in a second pass over everything else (their bodies, faces,
  // panels, labels, the wires between them, the host's under- and overlay parts of them: paintUnderlay /
  // paintNodeOverlay with lifting() true), hit-tested there, and their cables plugged into their ports there (they
  // swing). A trace with one end lifted is drawn as a Z between its ends; far out the chunks under them are drawn
  // directly without them. Per move of a drag only the offset changes (no allocation). A new scene drops the lift (the
  // host lifts the new scene's nodes again if the drag goes on); clearNodeDrag: back in place (a cancelled drag).
  void setNodeDrag(std::span<const uint32_t> nodes, graph::Point2 offset);
  void clearNodeDrag();
  // IS.7a: `on`: what is dragged is a copy. The lifted nodes stand where they are with all their cables (hit, plugged and drawn
  // there), and the lifted pass draws them once more at the offset, with the cables between them. Off again with the lift.
  void setDragCopies(bool on);
  bool dragCopies() const noexcept;
  std::span<const uint32_t> draggedNodes() const noexcept;
  graph::Point2 nodeDragOffset() const noexcept;
  // The lifted pass is being painted (paintUnderlay / paintNodeOverlay and what they call draw only the lifted parts).
  bool lifting() const noexcept;
  // TX.drag-grow: while blocks are lifted, nodes a drag moves without dragging them (what makes room for the dragged
  // blocks: the bands under a band that grows, a growing capsule's terminals). Scene nodes `nodes` (sorted, none of them
  // lifted), node i in shift layer layers[i] (< offsets.size()): drawn, hit and plugged offsets[layer] (world units) from
  // their place, each layer in a pass of its own (as the lifted pass: the view shifted by its offset; paintLayer()
  // kShiftLayer0 + layer) after the scene's and before the lifted one. The same sets again (each move of a drag): only
  // the offsets change (no allocation). Empty: none. Dropped with the lift (clearNodeDrag, a new scene). CI.2: also
  // without a drag (nodes a host pins to the canvas's edge).
  static constexpr uint8_t kShiftLayer0 = 2;
  void setNodeShift(std::span<const uint32_t> nodes, std::span<const uint8_t> layers, std::span<const graph::Point2> offsets);
  std::span<const uint32_t> shiftedNodes() const noexcept;
  // Where scene node `node` is drawn from its place now (its lift or shift offset; {0, 0}: in place).
  graph::Point2 nodeOffset(uint32_t node) const noexcept;
  // The layer of scene node `node` (0 in place, 1 lifted, kShiftLayer0 + k shifted) and of the pass being painted (0:
  // the scene; the host's paintUnderlay / paintNodeOverlay draw the parts of the nodes of that layer).
  uint8_t nodeLayer(uint32_t node) const noexcept;
  uint8_t paintLayer() const noexcept;
  // ---- CB.1: orthogonal cables (SceneWire::ortho; pq/views/circuit/ortho.h) ----
  // A signal cable is an orthogonal path, not a rope: placed when its ends, its offsets or its lanes change (the scene,
  // a block's lift, a segment drag) and never animated — cablePlaces() counts the paths computed, cableLanePasses() the
  // bundle passes (a still canvas adds to neither). Its segments: cableSegmentAt (the one under a device point:
  // `slot` kOrthoNone for a stub, else the offset a drag there moves — `vertical`: along x). The hovered one is lit.
  // A segment drag (the host's gesture): beginCableRoute(wire, slot), dragCableRoute(world coordinate on its free
  // axis) on every move — the segment follows (snapping lightly, kCableSnapPx, to a lane beside the other segments
  // running its way and to its automatic place; clamped so its stubs stay), the segments it meets make room (the
  // bundle pass with it pinned) — then endCableRoute(): the offsets to store, the dragged cable's and those of the
  // segments that made room (as drawn, so the bundle stays as arranged); the canvas shows them until the next scene.
  // cancelCableRoute(): back to the scene's offsets.
  static constexpr float kCableSnapPx = 5.0f;
  struct CableSegment {
    uint32_t wire = UINT32_MAX;  // the scene wire (UINT32_MAX: none, or not an orthogonal cable)
    uint8_t seg = 0;             // its path's p[seg] → p[seg + 1]
    uint8_t slot = kOrthoNone;   // the offset that moves it (kOrthoNone: a stub)
    bool vertical = false;       // it is vertical (moves along x)
    bool valid() const noexcept { return wire != UINT32_MAX; }
    bool free() const noexcept { return wire != UINT32_MAX && slot != kOrthoNone; }
  };
  struct CableRouted {
    uint32_t wire = 0;
    OrthoRoute route;
  };
  CableSegment cableSegmentAt(ui::Vec2 device) const;
  CableSegment hoveredCableSegment() const noexcept;
  const OrthoPath* cablePath(uint32_t wire) const noexcept;  // null: not an orthogonal cable
  OrthoRoute cableLanes(uint32_t wire) const noexcept;       // what the bundle pass added to its offsets
  bool beginCableRoute(uint32_t wire, uint8_t slot);
  void dragCableRoute(float world, bool snap = true);
  std::vector<CableRouted> endCableRoute();
  void cancelCableRoute();
  bool routingCable() const noexcept;
  uint64_t cablePlaces() const noexcept;
  uint64_t cableLanePasses() const noexcept;

  // TX.node-menu-fix1: the LOOSE cable — a new connection being drawn out (a drag from an output, a backwards cable,
  // a cable kept on the pointer after a Ctrl-release): a real cable from world point `from` (its port) to `to` (the
  // pointer, or the port / control it snaps to), drawn as every cable (tube, plugs, `style`'s colour) over the blocks
  // and simulated: it trails behind the pointer (kLooseCableCarry) and swings. `snapped`: over a valid target (drawn
  // with the selection halo). Call it on every move; frames run only while it moves. dropLooseCable(): released — the
  // new scene's cable from the same port whose other end is nearest its free end takes its motion over (no pop to the
  // rest shape); if none does, it goes at the next frame. clearLooseCable(): gone at once (a cancelled drag).
  // bug-wire-cut: kLooseSlots of them at once (`slot`; a cut cable's two halves hang on slots 1 and 2). Slot 0 is taken
  // over by any new scene's fitting cable; the others only when dropped (dropLooseCable, against the scene as it is
  // then), so a half still hanging is never taken by the cable the other half just made. clearLooseCable() with no
  // slot clears them all.
  static constexpr uint32_t kLooseSlots = 3;
  void setLooseCable(graph::Point2 from, graph::Point2 to, const WireStyle& style, bool snapped, uint32_t slot = 0);
  void dropLooseCable(uint32_t slot = 0);
  void clearLooseCable();
  void clearLooseCable(uint32_t slot);
  bool looseCable(uint32_t slot = 0) const noexcept;
  bool looseCableSnapped(uint32_t slot = 0) const noexcept;
  bool looseCableMoving(uint32_t slot = 0) const noexcept;
  std::span<const graph::Point2> looseCablePoints(uint32_t slot = 0) const noexcept;
  // The glow: the host fills `levels` (0 = silent … 1) for the listed scene wires from its live sources; whether any
  // may be non-zero now (the transport plays, a source is active). wakeCables(): a source may have become live — poll
  // now, and keep polling while it is live and once after.
  std::function<void(std::span<const uint32_t> wires, std::span<float> levels)> cableLevels;
  std::function<bool()> cableSignalLive;
  void wakeCables();
  float cableGlow(uint32_t wire) const noexcept;
  bool cableGlowPolling() const noexcept;  // the glow readout timer is armed

  // ---- TX.orbit-ports (pq/views/circuit/orbit.h) ----
  // A scene pin with ScenePin::orbit is drawn on its node's outline (SceneNode::outline) where it is NOW: the scene's
  // settled angle, or — while blocks are lifted (setNodeDrag) — the same rule solved live for the ports on the lifted
  // blocks and on their cables' other ends (no other port is solved), the slide eased over kOrbitEaseSeconds (frames
  // only while one slides; at once with setCablesAnimated(false)). Its cables plug in there and it is hit there. Drawn
  // over the cables: an input as a hollow ring, an output as a filled disc with a bright core and a soft glow (its
  // cables' colour; idle: the jack colour), the block's scale; the face does not draw it (FaceJack::visible false).
  graph::Point2 pinPoint(uint32_t pin) const noexcept;  // where scene pin `pin` is drawn now (unshifted by a lift)
  bool pinOrbits(uint32_t pin) const noexcept;
  float portAngle(uint32_t pin) const noexcept;   // its angle now (radians, y down)
  float portTarget(uint32_t pin) const noexcept;  // the angle it slides toward
  bool portsMoving() const noexcept;
  uint64_t portSolves() const noexcept;           // ports' solves so far (benchmarks: only moved ends are solved)
  // The host holds an orbiting port at `angle` (a port dragged along its block's edge, before the host pins it): it is
  // drawn and plugged there at once, and the block's other port gives way (the spacing rule). releasePort: the scene's
  // rule again (a cancelled drag; a new scene drops the hold too).
  void setPortAngle(uint32_t pin, float angle);
  void releasePort(uint32_t pin);


  struct Stats {
    uint32_t nodesPainted = 0, nodesFromTiles = 0, nodesStretched = 0, nodesDirect = 0;
    // TMM.4: faces painted, their static layers from tiles / stretched / drawn directly, face primitives emitted.
    uint32_t facesPainted = 0, faceLayersFromTiles = 0, faceLayersStretched = 0, faceLayersDirect = 0, facePrimitives = 0;
    uint32_t panelsPainted = 0;  // TX.panel-faces: device panels painted (not counted in facesPainted)
    uint32_t wiresPainted = 0, segmentsPainted = 0, junctionsPainted = 0, labelsPainted = 0;
    uint32_t boxNamesPainted = 0;  // IS.8b (not in labelsPainted)
    uint32_t cablesPainted = 0, cablesGlowing = 0;  // TX.cables (near / mid)
    uint64_t cableGlowPolls = 0;
    // Far level: chunks drawn from their tiles, from the previous zoom level's tiles (stretched), or directly.
    uint32_t chunksFromTiles = 0, chunksStretched = 0, chunksDirect = 0;
    uint64_t tilesBuilt = 0, tileFailures = 0, paints = 0;
    uint64_t faceHoverMoves = 0;  // BR.U: hover moves handed to a face (its hit test and onPointer): one a pointer move
    // BR.Y (SceneNode::sketch): sketches drawn with their text so far, and texts fitted into their boxes so far (a
    // still view fits none: a paint draws the cached run).
    uint64_t sketchTexts = 0, sketchFits = 0;
    // What the passes of a frame (`paints`: one a damaged rect) work out before they know what their rect shows, added up over all
    // paints: a control's place asked of its face, a port's place on its outline, blocks and cables of the host's model
    // looked through, points of island outlines put on the screen, a face asked whether it is in view, and what is written of the
    // lights' contour lines. faceSteps: old faces compared with a new scene's (buildFaces).
    uint64_t anchorLooks = 0, portPlaces = 0, modelWalks = 0, outlinePoints = 0, faceLooks = 0, rippleVertices = 0, rippleIndices = 0;
    uint64_t faceSteps = 0;
    // The time in the stages of the paint, added up, while setTimed is on (ground: a part of the underlay).
    double underlayMs = 0.0, groundMs = 0.0, cablesMs = 0.0, portsMs = 0.0, facesMs = 0.0, overlayMs = 0.0;
  };
  const Stats& stats() const noexcept;
  void setTimed(bool on) noexcept;  // (off: the stages do not look at the clock)
  bool zooming() const noexcept;
  bool tilesPending() const noexcept;  // a visible body has no tile at this zoom yet (built in onFrame)
  void dropTiles();                    // benchmarks: forget every tile

  void paint(ui::PaintContext& ctx) override;
  void arrange(ui::LayoutPass& pass) override;
  bool onPointer(const ui::PointerEvent& e) override;
  bool holdsMoves() const noexcept override;  // a face's value drag (Face::holdsMoves)
  bool onKey(const ui::KeyEvent& e) override;
  bool onLeftoverKey(const ui::KeyEvent& e) override;  // KB.2: to the focused face
  bool onText(const ui::TextEvent& e) override;  // TX.panel-faces: the focused face's type-in
  void onFrame(double now) override;
  void onTimer(uint32_t id) override;
  void onCaptureLost() override;
  void onInteractionCancelled() override;
  void finishWheelRun() override;  // SW-A-03: a face's wheel run ends (its undo step)
  // BR.AJ: the middle-button drag (the tree's pan) moves the world under the pointer; Alt+Left stays the canvas's own.
  bool panBegin(ui::Vec2 pos) override;
  void panBy(ui::Vec2 delta) override;
  void panEnd() override;
  ui::InfoText info() const override;
  // T4.16c: Move while panning; otherwise inherited (the read-only viewer: Arrow). The hovered pin is ringed, the
  // hovered node and wire drawn in the hover colour.
  ui::Cursor cursorAt(ui::Vec2 pos) const override;

  struct FaceParamHit {  // (faceParamAt's; public: the project patch view names it)
    uint32_t node = UINT32_MAX;
    std::string param;
  };

protected:
  // A host's own part of the paint counts into the same Stats, and times what it does the same way: as long as a Stage lives.
  Stats& counts() noexcept;
  bool timed() const noexcept;
  class Stage {
  public:
    Stage(CircuitCanvas& c, double Stats::* into) noexcept : into_(c.timed() ? &(c.counts().*into) : nullptr) {
      if (into_ != nullptr) from_ = std::chrono::steady_clock::now();
    }
    ~Stage() {
      if (into_ != nullptr) *into_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from_).count();
    }
    Stage(const Stage&) = delete;
    Stage& operator=(const Stage&) = delete;

  private:
    double* into_;
    std::chrono::steady_clock::time_point from_;
  };
  // TMM.4: a pointer event for the faces (subclasses call it first in onPointer; the canvas's own onPointer does): a
  // press on a face's control and the drag it starts, the hover of controls, a wheel a face uses. True: consumed.
  bool facePointer(const ui::PointerEvent& e);
  // BR23.A: a press on the background starts a selection box (Shift / Ctrl: added to the selection). For subclasses whose
  // background lies over a block (the inside of an opened group or of a circuit area): the moves and the release come
  // through onPointer. A block that holds the pressed point is what the box is drawn IN: the box does not take it.
  void beginBand(const ui::PointerEvent& e);
  bool bandDrawn() const noexcept;  // a selection box is being dragged (past the click slop)
  void rebaseBand();  // a new scene under a selection box, and the selection found again in it: the box adds to that
  // BR.U: a subclass's onPointer that handed `e` to the faces itself (facePointer returned false) and then falls through
  // to CircuitCanvas::onPointer keeps one of these alive meanwhile: the canvas's own onPointer does not hand the same
  // event to the faces again (every hover move was hit-tested by and dispatched to the face under it twice).
  class FacesDone {
  public:
    FacesDone(CircuitCanvas& c, const ui::PointerEvent& e, bool done) noexcept;
    ~FacesDone();
    FacesDone(const FacesDone&) = delete;
    FacesDone& operator=(const FacesDone&) = delete;

  private:
    CircuitCanvas& c_;
    const ui::PointerEvent* prev_;
  };
  // The cursor over a face's control (Inherit: none there) and its info-view text (false: no face part under the
  // pointer).
  ui::Cursor faceCursor(ui::Vec2 pos) const;
  bool faceInfo(ui::InfoText& out) const;
  // TL.1: a face (or its open popup) is under device point `pos`, or a face's drag runs (what is under the face, a lane
  // of the project patch view, does not take the pointer then).
  bool faceTakes(ui::Vec2 pos) const;
  // MD.3: a modulation range (a Depth cable's ring / band on a face's control: Face::altPress) is under device point
  // `pos` — a press there is the range's (its depth drag), not the control's.
  bool faceDepthAt(ui::Vec2 pos) const;
  // TX.patching: the param whose control is under device point `pos` on a face (Face::paramAt: a meta face's control,
  // a panel's knob), with the face's scene node; node UINT32_MAX / param "" when none (a cable drop target).
  FaceParamHit faceParamAt(ui::Vec2 pos) const;
  // TX.node-menu-fix1: where a cable onto param `param` of the face on scene node `node` ends now (world units: the
  // control's rim toward `toward`, as a cable's end onto it); nullopt: no such control shown.
  std::optional<graph::Point2> faceControlPoint(uint32_t node, std::string_view param, graph::Point2 toward) const;
  bool faceDragging() const noexcept;
  // Drawn over the scene, inside the canvas (editing previews, probes): last, once.
  virtual void paintOverlay(ui::PaintContext& /*ctx*/) {}
  // TX.block-drag: what the host draws over its nodes (after the scene's cables): once per pass — lifting() false for
  // the scene (leave lifted nodes' parts out), true for the lifted nodes only (the view is shifted by their
  // offset then, so toDevice places them where they are drawn). TX.drag-grow: with shifted nodes, once per layer too
  // (paintLayer(): draw the parts of the nodes whose nodeLayer is it).
  virtual void paintNodeOverlay(ui::PaintContext& /*ctx*/) {}
  // T4.13: drawn under the scene (after the background, before wires and symbols; at every level of detail, so not
  // cached in the Far chunks): the project patch view's bands and group containers.
  virtual void paintUnderlay(ui::PaintContext& /*ctx*/) {}

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace pq::views::circuit
