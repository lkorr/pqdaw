#pragma once

// GU.3 (docs/plans/GU.md "Panels and the panel window"): a GROUP'S PANEL as a Face (pq/views/meta/meta_face.h), so every
// host that draws faces draws it — the project patch canvas (a collapsed group with a panel is drawn as its panel:
// project_patch.h Node::groupPanel), the Device view's group frame (PanelHost below), GU.5's floating panel window.
//
//   source     where the panel comes from: the group's document panel (re-read at each paint and event; the elements
//              are rebuilt only when the panel's pointer changes — a persistent document) or a fixed one (the group
//              inspector's generated panel).
//   elements   one pq/views/panel/element.h Element per document element, in paint order; hit-tested topmost first.
//              An element with a visibility condition is drawn and hit only while its source element (a tabs / menu /
//              toggle) has one of the values. Tabs that bind nothing keep their own selection across rebuilds.
//   drawing    the plate (body + frame) and each shown element: its static layers from the shared ELEMENT TILE CACHE —
//              one coverage tile per (kind + style + size, layer, scale) in the renderer's atlas, shared by every element
//              alike on every panel (200 identical knobs: one raster per layer) — drawn as one quad each (directly while
//              the tile is missing or no atlas exists: goldens); then its live layer. Tiles are built in prepare() (the
//              host's onFrame at a settled zoom), never in paint.
//   input      the canvas's face routing: a press goes to the element under it (it captures until Up), hover moves to
//              the element under the pointer, keys and text to the element the last press went to (a number box being
//              typed into). A press on no element is the block's (kFrame: select / move).
//   target     a PanelTarget (element.h): makeDocPanelTarget binds the document (gestures through the store: one undo
//              step per drag; a setting committed once).
//   folds      SM.9: `fold` elements are section headers (pq/document/panel.h foldLayout): a folded section's elements
//              are hidden, and with the panel's `fit` the elements below move up and the face's size shrinks to the open
//              sections (the hosts lay the block out again: view_change::kPanelFolds). The open state is the target's
//              (view state). Each sync re-reads it; the elements are placed again only when it changed.
//   shape      GU.5b / SM.9: a panel whose bottom element is a circle or an ellipse is that shape; a press outside it
//              is not the panel's (kNone).
//
// UI thread only.

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <string>
#include <vector>

#include "pq/document/panel.h"
#include "pq/document/store.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/widget.h"
#include "pq/views/meta/meta_face.h"
#include "pq/views/panel/element.h"
#include "pq/views/panel/item_strip.h"

namespace pq::views {
class ViewContext;
}

namespace pq::views::panel {

// DS.1: a fold's open state by element id (nullopt: never toggled: its default), and a growing embed as laid out.
using FoldState = std::function<std::optional<bool>(uint32_t)>;
struct EmbedGrowth {
  size_t element = 0;
  float w = 0.0f, h = 0.0f;
};
class GroupPanelFace final : public Face {
public:
  using Source = std::function<doc::PanelPtr()>;
  GroupPanelFace(Source source, std::unique_ptr<PanelTarget> target);
  ~GroupPanelFace() override;

  // ---- geometry ----
  ui::Vec2 worldSize() const noexcept override;  // the panel's shown size (as of the last sync; SM.9: fit folds it)
  // GU.5b: a panel whose bottom element has an outline (Element::outline: a circle shape, the dial) is that shape (no
  // rectangular plate); any other a rounded rect.
  FaceShape shape() const noexcept override;
  bool ownsPlate() const noexcept override { return !round_; }
  static constexpr float kCorner = 8.0f;
  // SW.P3: below this size (device px, the panel's longer side) the panel is a TILE: its plate and frame, a title bar
  // and a few summary marks (its largest elements, each a rect of its mean colour) — no per-element work at all (no
  // live keys, static layers, rings, ghosts, ticks). A control is then a few px or less: unreadable. The marks are made
  // once per layout of the panel (its elements, folds) and theme; values moving under modulation do not change them.
  static constexpr float kTilePx = 16.0f;
  bool tileAt(float pxPerUnit) const noexcept;

  // ---- painting ----
  void paintLive(ui::FacePainter& p, const FaceEnv& env) override;
  void paintJacks(ui::FacePainter& p, const FaceEnv& env) const override;  // SW.P3: none on a tile (under a px each)
  void liveRects(std::vector<ui::Rect>& out) const override;
  // PX.4: the shown elements whose pollVoices / frameTick / update answered true since the last call (and every other
  // element showing the same engine face: Element::liveSource), each its Element::liveRects; false (nothing appended)
  // while a popup is open — the host then repaints the panel.
  bool movedRects(std::vector<ui::Rect>& out) override;
  bool needsPrepare(float pxPerUnit) const noexcept override;
  bool prepare(float pxPerUnit) override;
  bool preparedRects(std::vector<ui::Rect>& out) const override;  // AQ.6: the elements that got a tile
  void attach(FaceHost* host) override;
  // GU.5b: an element's floating popup (the dial's range and curve) and the elements' voices (the phase orbit's dots).
  std::optional<ui::Rect> popupRect() const noexcept override;
  void paintPopup(ui::FacePainter& p, const FaceEnv& env) override;
  void setPopupOverFace(bool on) override;
  VoiceTapReader* voices() const noexcept override;
  void setShown(bool shown) override;  // SM.10: passed on to the elements (and remembered for rebuilt ones)
  void saveLocal(std::vector<std::pair<uint32_t, double>>& out) const override;
  void restoreLocal(std::span<const std::pair<uint32_t, double>> from) override;
  void setShownPart(const ui::Rect& part) override { part_ = part; }  // AQ.9: the next poll tells the elements in it
  bool pollVoices() override;
  bool animating() const noexcept override;
  bool frameTick() override;  // DT.1: the elements' frameTick
  bool ticking() const noexcept override;
  // BR.U: the elements' own clocks (Element::update / nextWake: an engine face's). They were never run: a face inside a
  // panel — every stock analyser — moved only at the readout polls.
  bool update(double now) override;
  double nextWake() const noexcept override;
  // bug-mod-ghost (Face): the elements' MODULATION GHOSTS. paintLive paints each element whose value (or response)
  // live modulation moves, then its ghost over it (Element::ghosted / paintGhost) with a ghost target (each control at
  // its ghost position, no edits; PanelTarget::ghostPass) and a ghost painter. pollGhosts: the target's modulation serial
  // moved while the panel shows a modulated control (a wire drives one; a display read a ghost); ghostsLive: such a
  // control is shown and the modulation is live. paintGhosts: nothing (they are in paintLive).
  bool pollGhosts() override;
  // SW.P2: the elements whose live key (it holds their ghost positions) changed: changedRects; false while a popup is
  // open, the panel is stale (sync would rebuild it) or no keys are known yet.
  bool ghostRects(std::vector<ui::Rect>& out) override;
  bool ghostsLive() const override;
  void tellShown(const ui::Rect& part) override;  // CP.13a: the shown elements in `part` (Element::tellShown); not on a tile
  bool tickElements();  // DT.1: the elements' frameTick alone (frameTick is it)

  // ---- interaction ----
  int32_t hitTest(ui::Vec2 local, float pxPerUnit) const noexcept override;
  bool onPointer(const FacePointer& e) override;
  bool dragging() const noexcept override;
  bool holdsMoves() const noexcept override;
  bool onKey(const ui::KeyEvent& e) override;
  bool onText(const ui::TextEvent& e) override;
  bool wantsText() const noexcept override;
  void focusLost() override;
  bool focusText(uint32_t element) override;
  // SW.U4 (Face): keyboard focus on the shown interactive elements in reading order (rows top to bottom, each left to
  // right; an embedded panel's controls in its place). While an element holds it: Tab / Shift+Tab move it, the element's
  // own keys first (arrows step a value, Enter / a digit type one), then Enter / Space press it (the click a pointer
  // would give at its anchor: a toggle flips, a menu opens, a fold folds), Esc gives the keys back. A press with the
  // pointer ends it (the ring goes).
  bool focusControl(bool backwards, bool wrap) override;
  int32_t keyFocusPart() const noexcept override { return keyFocusShown_ ? focus_ : kNone; }
  // The elements Tab visits now, in order.
  std::vector<int32_t> focusOrder() const;
  void cancelDrag() override;
  void endWheel() override;  // GU.13: every element's wheel run ends (one undo step each)
  ui::Cursor cursor(int32_t part) const noexcept override;
  void describe(int32_t part, std::string& title, std::string& body) const override;
  bool altPress(ui::Vec2 local, float pxPerUnit = 0.0f) const override;  // MD.1: an element's (a knob's depth arc)
  bool setHoveredPart(int32_t part) noexcept override;
  // DT.3: a panel holding an element that stretches (Element::stretchMinWidth) stretches horizontally: from the width
  // where the narrowest-allowed of them is at its minimum up to kMaxStretchWidth. stretchTo: stretchedPanel below, one
  // doc::ops::setGroupPanel on the owner (setOwner) through the target.
  std::optional<StretchRange> stretchX() const override;
  bool stretchTo(float width) override;
  static constexpr float kMaxStretchWidth = 2400.0f;
  // GU.5: a wire into a control inside the group ends on the element bound to it. `param` is the closed group's port for
  // that control (project_patch.h: "<name>@<device id>"; a bare name: a param of the group itself, owner()).
  std::string paramAt(ui::Vec2 local) const override;
  std::optional<ControlAnchor> controlAnchor(std::string_view param) const override;
  std::optional<ControlAnchor> controlHome(std::string_view param) const override;
  // The group whose panel this is (the port keys above name its own params bare); invalid: none known.
  void setOwner(doc::DeviceId group) noexcept { owner_ = group; }
  doc::DeviceId owner() const noexcept { return owner_; }
  // The port key of a Control binding on `group`'s panel ("<name>@<id>", or the name for the group's own) and back
  // (an unbound binding when `key` is malformed).
  static std::string portKey(doc::DeviceId group, const doc::Binding& b);
  static doc::Binding controlOfKey(doc::DeviceId group, std::string_view key);
  // GU.6: where Control binding `want` sits (panel units): an element bound to it, or one inside an embedded child
  // panel; `shownOnly`: only on elements shown now (not on another tab). nullopt: nowhere.
  std::optional<ControlAnchor> bindingAnchor(const doc::Binding& want, bool shownOnly) const;
  // GU.13: every control the shown elements show (Element::visitControls), its rect in panel units; and the control
  // under `local` (a Control binding: an element's own, an engine face's control, an embedded panel's), null: none.
  void visitControls(const Element::ControlVisitor& fn) const;
  const doc::Binding* controlAt(ui::Vec2 local) const;
  // DR.1 (Face): the Sampler that takes a file dropped at `local` (the shown element there says), the drag's hover.
  doc::DeviceId sampleTargetAt(ui::Vec2 local) const override;
  bool setSampleHover(std::optional<ui::Vec2> local) override;
  // Where element i's control sits (panel units): its anchor (a knob's centre) or its rect's centre; nullopt: none.
  std::optional<ControlAnchor> elementAnchor(size_t i) const;
  // GU.5: a mod source's cable on the pointer (a drag from its handle; the face draws it to the pointer and outlines the
  // control a release would wire), and that control's element (-1: none under the pointer).
  bool cableDragging() const noexcept { return cable_ >= 0; }
  int32_t cableTarget() const noexcept { return cableTarget_; }
  // ---- MD.4: the RANGE RINGS of every control (pq/views/depth_arcs.h; docs/plans/MD.md "MD.4") ----
  // Every control a shown element names (visitControls) that a Depth cable drives and whose element does not draw its
  // ranges itself gets them here, where Element::depthTrackFor says (a ring round a squarish control, a band beside a
  // long one, a kind's own line): painted over the element's live layer (a stepped control's on its steps: snapDepthArcs;
  // a control sharing another's place outside it), hit before the elements (a press: the depth drag by the track's law,
  // one undo step; Alt+click: the polarity), lit while the pointer is over the control or its ring (its help leads the
  // element's), damaged with the element. One mechanism for every element kind: a new kind gets its rings with no code.
  // ringAt: the ring of the last paint under `local` (−1: none).
  // (the rings as they are now: worked out again on each call; pxPerUnit: depthArcAt's)
  int32_t ringAt(ui::Vec2 local, float pxPerUnit = 0.0f) const noexcept;

  // ---- the panel ----
  // Re-reads the source: the elements rebuilt when the panel changed (true). Paint and the events call it.
  bool sync();
  // GU.13: the rects (panel units) of the shown elements whose live key (Element::liveKey) changed since the last call,
  // or that were shown or hidden; false: no keys yet (the first call, a rebuild): repaint the whole panel.
  // What changed decides for the elements without a key of their own (Element::kAnyChange: an engine's display, a trace, an
  // embedded panel); the others are compared as ever.
  //   Any        the document or a control: repainted
  //   Elsewhere  BR.V: only params of devices outside this panel's group (PanelHost::notifyChanged): they show none of
  //              them, left alone
  //   Live       AQ.6: only live modulation (a ghost, a live range): what of them shows it (Element::modulatedRects)
  enum class Change : uint8_t { Any, Elsewhere, Live };
  bool changedRects(std::vector<ui::Rect>& out, Change what = Change::Any);
  PanelTarget& target() const noexcept { return *target_; }
  size_t elementCount() const noexcept { return elements_.size(); }
  Element& element(size_t i) const noexcept { return *elements_[i]; }
  int32_t indexOf(uint32_t id) const noexcept;  // −1: none
  // SM.9: the fold layout of the last sync (folds false: the panel has none).
  const doc::FoldLayout& folds() const noexcept { return folds_; }
  bool shown(size_t i) const;                   // its visibility condition holds now
  // VS.45 (item_strip.h): the panel's strip of items as this face shows it (strip.any(): it has one). panel(): what is laid out, the
  // source's panel or, while columns are left out, one without them; the elements are its.
  const StripView& strip() const noexcept { return strip_; }
  const doc::PanelPtr& panel() const noexcept { return panel_; }
  // Counts what the panel lays out: another number, other controls (a section unfolded, other columns of the strip).
  uint64_t layoutCount() const noexcept { return layoutGen_; }
  // Every column in its place, whatever the fold says: the panel's editor works on the document's panel.
  void showWhole(bool on);
  // The element under `local` that takes presses (topmost, shown), −1: none.
  int32_t elementAt(ui::Vec2 local) const;
  // Stats of the last paint (the bench, tests): elements drawn, static layers from tiles / drawn directly.
  struct Stats {
    uint32_t drawn = 0, fromTiles = 0, direct = 0, tilesBuilt = 0;
    uint32_t ghosts = 0;  // bug-mod-ghost: elements whose ghost was painted
    // SW.P7: of the elements drawn, those whose live layer (and ghost) was painted afresh (recorded) and those replayed
    // from their recording.
    uint32_t recorded = 0, replayed = 0;
    uint32_t straight = 0;  // VS.53: of the recorded ones, those drawn straight into the frame: no recording is kept
  };
  const Stats& stats() const noexcept { return stats_; }

private:
  // `window`: another window of the same panel's strip: an element that is the same in both stays the object it is (and what it
  // holds: a band's node picked on the display selects its column while its drag begins). `went`: kept(p, window).
  void rebuild(const doc::PanelPtr& p, bool window, const std::vector<int32_t>& went);
  std::vector<int32_t> kept(const doc::PanelPtr& p, bool window) const;
  void letGo(const std::vector<int32_t>& went, bool window);  // what does not stay ends its drag, its wheel run, its type-in
  doc::PanelPtr shownPanel(bool fresh);  // whole_ as the strip's window has it (whole_ or panel_ itself when nothing is new)
  void settleRow();                      // strip_.row: the row whose items' condition holds
  std::optional<ControlAnchor> columnAnchor(const doc::Binding& want, bool shownOnly) const;  // a control in a column left out
  bool syncFolds();      // SM.9: the elements placed by the fold layout when the open states changed (true)
  void updateShape();    // the outline from the bottom element (as placed)
  bool shownNow(size_t i, std::vector<int8_t>& memo) const;
  bool conditionHolds(size_t i, std::vector<int8_t>& memo) const;  // SM.13: its `when` alone (folds aside)
  std::vector<int8_t>& freshMemo() const;  // memo_ cleared for this many elements (no allocation once grown)
  ui::TileAtlas* atlas() const noexcept;
  bool pointerImpl(const FacePointer& e);
  void wakeFocused();  // TI.1: the host pumps when the focused element has work due

  Source source_;
  std::unique_ptr<PanelTarget> target_;
  doc::PanelPtr panel_;
  std::vector<std::unique_ptr<Element>> elements_;
  std::vector<int32_t> whenSource_;  // AP.6: the source element index of every condition term (−1: not on the panel)
  std::vector<uint32_t> whenFirst_;  // per element (+ one past the last): its first term in whenSource_
  std::vector<int32_t> greySource_;  // BR21.E: per element, the element that greys it (doc::kGreyByField; −1: none)
  bool greyed(size_t i) const;
  FaceHost* host_ = nullptr;
  int32_t capture_ = -1, focus_ = -1;
  bool keyFocusShown_ = false, focusWrap_ = true;  // SW.U4
  ui::FaceTransform lastXf_;                       // SW.U4: the last paint's (a keyboard press's device point)
  bool pressFocused();                             // SW.U4: Enter / Space: a click on the focused element
  int32_t subControl_ = 0;                         // SW.U4: which of the focused element's controls the arrows step
  std::vector<std::pair<doc::Binding, ui::Rect>> focusedControls() const;
  bool stepSubControl(ui::Key k, bool fine);
  mutable std::vector<int8_t> memo_;
  float tilesWanted_ = 0.0f;  // the scale the last paint missed tiles at (0: none missing)
  std::vector<uint8_t> untiled_;     // AQ.6: per element: a static layer was drawn without the tile it gets next (prepare)
  std::vector<ui::Rect> prepared_;   // … those the last prepare() made tiles for
  // AQ.6: a static layer whose picture moves (Fold dragged on a Wavetable: its stack is another at each step) is drawn
  // directly and gets its tile when a key stays or comes back; a tile per step cost a raster pass and was used once.
  static constexpr uint32_t kSeenLayers = 8;
  struct LayerSeen {
    uint64_t key = 0, frame = 0;  // at its last paint without a tile
    bool moving = false;
  };
  std::vector<LayerSeen> layerSeen_;   // per element kSeenLayers (a later layer shares the last)
  std::array<uint64_t, 16> passed_{};  // the last keys seen moving
  uint32_t passedAt_ = 0;
  LayerSeen& layerSeen(size_t i, uint32_t layer);
  bool layerMoves(size_t i, uint32_t layer, uint64_t key, uint64_t frame);
  Stats stats_;
  std::vector<uint64_t> liveKeys_;  // GU.13: per element, its live key at the last changedRects (0: hidden)
  std::vector<uint8_t> moved_;      // PX.4: per element, its live layer moved since the last movedRects
  std::vector<ui::Rect> movedScratch_;
  void markMoved(size_t i);
  void addLocal(size_t i, std::vector<ui::Rect>& out) const;  // movedScratch_ (element i's own rects) in panel units
  // bug-mod-ghost: whether a control on the panel is modulated (cached per target revision and panel), whether the last
  // paint's displays read a ghost, the modulation serial at the last pollGhosts.
  bool modulatedControls() const;
  mutable uint64_t modulatedRev_ = ~0ull;
  mutable doc::PanelPtr modulatedPanel_;
  mutable bool modulated_ = false;
  bool displayGhost_ = false;
  uint64_t ghostSerial_ = 0;
  double toldAt_ = -1e300;  // CP.13a
  doc::DeviceId owner_;
  // GU.5: the mod source whose cable is on the pointer (-1: none), the pointer (panel units), the control under it.
  int32_t cable_ = -1, cableTarget_ = -1;
  ui::Vec2 cableTo_{0.0f, 0.0f};
  int32_t cableTargetAt(ui::Vec2 local) const;
  // MD.4: the rings (panel units) of the last paint, the depth drag on one, the control lit under the pointer.
  struct Ring {
    int32_t element = -1;
    doc::Binding b;
    ui::Rect control;  // the control's rect (panel units)
    DepthTrack track;
    uint32_t arcs = 0;
    DepthLive live;  // AQ.6: the live range it was drawn with
  };
  DepthLive liveOf(const doc::Binding& b) const;  // MD.5: the range the modulation sweeps now (the host's ring)
  void addRings(size_t element, std::vector<Ring>& out) const;  // element i's rings now, appended
  int32_t ringControlAt(ui::Vec2 local, float pxPerUnit) const noexcept;  // the ring whose control or ring `local` is over
  bool setRingHot(int32_t ring);                               // true: what is lit changed
  void refreshRings() const;  // rings_ = every shown element's rings now
  mutable std::vector<Ring> rings_;  // as of the last hit test
  std::vector<Ring> drawn_;          // as the last paint drew them
  std::vector<Ring> ringScratch_;
  std::vector<uint8_t> ringReach_;  // per element: the ring count its last damage rect allowed for
  std::vector<DepthArc> ringArcs_;
  DepthArcDrag ringDrag_;
  bool ringOver_ = false;  // MD.5: the pointer is over a ring (cursor())
  doc::Binding ringHot_;  // the control whose rings are lit (unbound: none)
  int32_t popupAt(ui::Vec2 local) const;  // the element whose open popup holds `local` (−1: none)
  // SM.11: a fold's number field "toggle" (an element's id): a double-click on that element where it takes no press
  // itself (the Sampler's closed waveform) folds / unfolds the fold. The fold whose trigger element holds `local`
  // (and the element's index), or −1.
  int32_t triggerFoldAt(ui::Vec2 local, int32_t* element = nullptr) const;
  bool round_ = false;                    // GU.5b: the bottom element's outline is the panel's
  int8_t shown_ = -1;                     // SM.10: what setShown said last (−1: nothing)
  ui::Rect part_{};                       // AQ.9: what setShownPart said since the last poll (empty: nothing)
  float corner_ = kCorner;                // GU.7: the plate's corner (a bottom plate shape's radius)
  struct AnyReader final : VoiceTapReader {  // GU.7: live while any element's reader is
    const GroupPanelFace* face = nullptr;
    uint32_t read(std::span<FaceVoice> out) override;
    uint64_t serial() const noexcept override;
    bool live() const noexcept override;
  };
  mutable AnyReader any_;
  FaceShape roundShape_;
  doc::FoldLayout folds_;            // SM.9
  std::vector<uint8_t> foldOpen_;    // the fold elements' open states folds_ was made for (paint order)
  bool growing_ = false;             // DS.1: an embed of the panel grows (doc::kEmbedGrowField)
  std::vector<EmbedGrowth> grown_;  // DS.1: the embeds that grew, as the layout placed them
  std::vector<uint8_t> foldScratch_;
  bool foldsLaid_ = false;
  // SW.P3: the tile (kTilePx): its marks (panel units), made for the layout `tileLayout_` (layoutGen_ counts the
  // panel's re-layouts: a new panel, folds) and theme; tiled_: the last paint was a tile (its ticks and ghosts idle).
  struct Mark {
    ui::Rect r;
    ui::Rgba colour = 0;
  };
  static constexpr size_t kTileMarks = 6;
  std::vector<Mark> marks_;
  uint64_t layoutGen_ = 1, tileLayout_ = 0;
  const ui::Theme* tileTheme_ = nullptr;
  ui::Rgba tilePlate_ = 0;  // a round panel's plate: its bottom element's mean colour over the body
  bool tiled_ = false;
  std::unique_ptr<ui::DrawList> markList_;  // the elements painted into to average their colour
  void paintTile(ui::FacePainter& p, const FaceEnv& env);
  ui::Rgba meanColour(Element& e, const ElementEnv& env);
  // ---- SW.P7: each element's RECORDED live layer ----
  // An element's live layer and its ghost, as its last paint drew them (device px, at that paint's transform), and what
  // they were drawn from. A paint replays the recording (ui::DrawList::appendRecorded: the same vertices) unless the
  // element may draw differently: its poll / tick / clock said it moved (dirty_), its live key, hover or focus changed,
  // the transform moved, the paint's clip reaches past the one it was drawn under (a kind may leave out what its clip
  // hides: ui::clipSeries; re-drawn under the union of the two, so one frame's damage rects share it), or the panel's generation recGen_ moved — a rebuild, a re-layout, the target's revision (a
  // document edit, a lane tab), any input to the face, the theme, the UI scale, the text system or an evicted glyph page.
  // An element whose key is Element::kAnyChange (it may show what lands outside any signal: a background job's result),
  // whose paint read a response (GroupResponses::uses) or a display's ghost, or whose recording samples tiles
  // or images is recorded afresh once per host frame (FaceEnv::frame) and replayed for that frame's other damage rects.
  struct LiveRec {
    std::vector<ui::Vertex> vtx;
    std::vector<uint32_t> idx;
    std::vector<ui::DrawCmd> cmd;
    uint64_t gen = 0;    // recGen_ it was made in (0: none)
    uint64_t key = 0;    // the element's live key
    uint64_t frame = 0;  // the host frame it was made or last checked in (0: unknown)
    ui::Vec2 origin{0.0f, 0.0f};
    float scale = 0.0f;
    ui::ClipRect clip{0, 0, 0, 0};  // the clip it was drawn under (device px): replayed only inside it
    uint32_t glyphPages = 0;  // the glyph atlas pages it samples (bit per page): touched when it is replayed
    bool hovered = false, focused = false, ghost = false, sawGhost = false, perFrame = false;
    // VS.53: what is recorded afresh every frame anyway is drawn straight into the frame, and nothing of it kept (`held` false). A
    // recording of it only serves the other damage rects of its frame: it is made for the second one, and at once where the frame
    // before had more than one (`several`).
    bool held = false, several = false;
    uint32_t passes = 0;  // … in frame passFrame
    uint64_t passFrame = 0;
  };
  std::vector<LiveRec> recs_;
  std::vector<uint8_t> dirty_;  // per element: moved since its recording (markMoved)
  std::unique_ptr<ui::DrawList> recList_;
  uint64_t recGen_ = 1;
  void invalidateRecordings() noexcept { ++recGen_; }
  // What the recordings were made with (a change moves recGen_).
  const ui::Theme* recTheme_ = nullptr;
  ui::Theme::Face recFaceTokens_{};
  ui::Theme::Device recDeviceTokens_{};
  ui::Theme::Style recStyle_{};
  ui::Theme::Fonts recFonts_{};
  float recUiScale_ = 0.0f;
  const void* recText_ = nullptr;
  uint64_t recEvictions_ = 0, recRevision_ = ~0ull, recLayout_ = 0;
  void checkRecordings(const ui::Theme& th, float uiScale, const ui::FacePainter& p);
  // VS.45: the source's panel (panel_: what of it is shown), its strip, the elements that know the strip (the fold last), an element of
  // each row.
  doc::PanelPtr whole_;
  StripView strip_;
  bool showWhole_ = false;
  bool lettingGo_ = false;  // letGo is under way: sync waits for it
  std::vector<std::pair<StripPart*, uint32_t>> stripParts_;
  std::vector<int32_t> rowProbe_;
};

// GU.5b: the outline a panel takes from its bottom element (Element::outline, in panel units), nullopt: a rounded rect.
// GU.6: a bottom element embedding a child panel takes the child's outline (looked up in `list`, the group's track's
// blocks; null: an embed is never round).
// SM.9: `folds` (a foldLayout of `panel`): the bottom element as placed (a fit panel's plate shrinks with it).
std::optional<FaceShape> panelShape(const doc::Panel& panel, const std::vector<doc::DevicePtr>* list = nullptr,
                                    const doc::FoldLayout* folds = nullptr);
// SM.9: the fold layout of a group's panel as its view state (ViewState::panelWindows' entry; null: none) has its folds.
// SM.11: a fold's visibility condition is read from `list` (the group's track's blocks; null: every fold shows) where its
// source is bound to a SETTING (the setting's stored value or its default: a tabs / menu over a 0-based setting shows
// that index, a toggle 0 / 1); a source bound otherwise (or unbound) counts as holding.
doc::FoldLayout viewFoldLayout(const doc::Panel& panel, const doc::PanelWindowView* view,
                               const std::vector<doc::DevicePtr>* list = nullptr);
// DS.1: the same with the folds' open states from `fold` (nullopt: the fold's default), and the embeds that grow
// (doc::kEmbedGrowField) grown: settledFoldLayout without them, growEmbeds alone (true: one grew; `grown` lists each
// growing embed's element index and its shown width and height). A growing embed's children are looked up in `list`
// (none: nothing grows) and laid out with their folds as `fold` has them under doc::embedFoldId.
doc::FoldLayout foldLayoutOf(const doc::Panel& panel, const FoldState& fold, const std::vector<doc::DevicePtr>* list,
                             std::vector<EmbedGrowth>* grown = nullptr);
doc::FoldLayout settledFoldLayout(const doc::Panel& panel, const FoldState& fold, const std::vector<doc::DevicePtr>* list);
bool growEmbeds(const doc::Panel& panel, doc::FoldLayout& f, const FoldState& fold, const std::vector<doc::DevicePtr>* list,
                std::vector<EmbedGrowth>* grown = nullptr);

// GU.5b: the face of a VALUE BLOCK in a circuit (an opened group's): one knob filling w × h, bound to the block's
// `value` (its name above, its value below).
doc::Panel valueKnobPanel(doc::DeviceId block, float w, float h);

// The group's document panel: Device::panel of `group` in the current snapshot (null: none).
// BR21.B: `strip` (every face but the panel editor's): the panel with the strip under it (doc::withStrip: Mix + OS).
// BR22.B: `bar` > 0: the strip ALONE, that wide — what a group without a panel shows on its closed face and an opened
// group on its frame.
// PS.1: `presets`: a built-in module's strip begins with its preset (doc::StripPreset; the circuit's closed faces).
GroupPanelFace::Source docPanelSource(ViewContext& ctx, doc::DeviceId group, bool strip = true, float bar = 0.0f, bool presets = false);
// A PanelTarget on the document, for the panel of group `group`: bindings resolved through the context's device library
// (a control: its param's label and curve — the device's own or the declared one —; a setting: the group's polyphony
// specs, a patch's `real const`, a meta module's setting), edits through doc::ops in store gestures. `menuHost`: the
// widget menus open from (null: none).
std::unique_ptr<PanelTarget> makeDocPanelTarget(ViewContext& ctx, doc::DeviceId group, std::function<ui::Widget*()> menuHost);

// The generated panel of a group's own settings (the GROUP INSPECTOR, GU.3: an instrument group's polyphony — voices,
// mono, legato, glide, steal —, and its Oversample menu, 1× … 8× with each factor's latency; any other group's Oversample
// is on its strip) as number / toggle / menu elements bound to its settings, `width` wide.
doc::Panel inspectorPanel(doc::DeviceId group, float width);

// A widget that hosts one Face fitted into its rect (aspect kept, centred, whole device px at its origin), routing pointer
// events, keys and text to it as the canvas does, preparing it at its scale in onFrame (its tiles). A panel repaints when
// its document changes (notifyChanged); its voices are polled at the readout rate (OP.2) only while its reader is live or it animates
// (idle: no timer; wake() looks again). GU.13: its controls take the DEVICE-PANEL GESTURES (FacePointer::valueGestures:
// the wheel, a run of notches one undo step ended kWheelRunSeconds after the last; the keys after a press) and its
// popups are drawn over it. The Device view's frames (a group's panel, its inspector, a leaf's: block_frame.h) and the
// panel window use it.
class PanelHost final : public ui::Widget, public FaceHost {
public:
  PanelHost(std::string name, std::unique_ptr<Face> face);
  ~PanelHost() override;
  Face& face() const noexcept { return *face_; }
  GroupPanelFace* panelFace() const noexcept;  // the face as a group panel (null: another kind)
  ui::FaceTransform transform() const noexcept;
  // GU.13: the panel's controls in device px (GroupPanelFace::visitControls mapped through transform(), clipped to the
  // host's rect; nothing while it is hidden or another kind of face), the control under device point `p`, the rect of
  // a control and the top centre of its anchor (where a cable ends on it).
  using ControlFn = std::function<void(const doc::Binding& b, const ui::IRect& r)>;
  void visitControls(const ControlFn& fn) const;
  bool inView() const noexcept;  // whether it names any: not hidden, and it has a place
  const doc::Binding* controlAt(ui::Vec2 p) const;
  std::optional<ui::IRect> controlRect(const doc::Binding& b) const;
  std::optional<ui::Vec2> controlPoint(const doc::Binding& b) const;
  // The document changed: repaint (and re-sync a group panel). BR.V: `elsewhere`: only params of devices that are not
  // in this panel's group changed (and no rack's macro) — GroupPanelFace::changedRects.
  void notifyChanged(bool elsewhere = false);
  // AQ.6: only live modulation moved something (a ghost; a ring set through PanelTarget::setModulation).
  void notifyModulated();
  // GU.13: the face's voices may have become live (a note while nothing animated): it polls again.
  void wake();
  // OP.2: the same without a repaint: arms the readout poll when it is not running (nothing while it is). For a caller
  // that asks at every presented frame (the app, while any voice tap has unread records): wake() damages the whole
  // host each time, which kept frames coming at the display's rate for as long as a note sounded.
  void wakeVoices();
  // DT.1: the transport started or stopped: the face's frame ticks (a tempo slider) poll while it plays; nothing is
  // repainted unless a tick says so.
  void transportChanged();
  static constexpr double kWheelRunSeconds = 0.4;  // ui::ValueControl::kWheelGestureSeconds
  // GU.5: the face part under the pointer changed (a panel window's link line follows the hovered element).
  std::function<void()> onHoverPart;
  // VS.45: the panel has other controls than before (GroupPanelFace::layoutCount): who sets something on every control there is (the
  // Device view its modulation rings) does so again.
  std::function<void()> onControls;
  int32_t hoveredPart() const noexcept { return hover_; }

  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  bool holdsMoves() const noexcept override { return captured_ && face_->holdsMoves(); }
  bool onKey(const ui::KeyEvent& e) override;
  bool onText(const ui::TextEvent& e) override;
  void onFrame(double now) override;
  void onCaptureLost() override;
  void onFocusChanged(bool focused) override;
  void onHoverChanged(bool hovered) override;
  void onTimer(uint32_t id) override;
  void finishWheelRun() override { endWheel(); }  // SW-A-03
  ui::Cursor cursorAt(ui::Vec2 p) const override;
  ui::InfoText info() const override;
  // FaceHost
  ui::Widget* hostWidget() noexcept override { return this; }
  void faceNeedsUpdate(Face& f) noexcept override;
  void wakePoll() noexcept override;

private:
  // AQ.9: whether any of the panel is on screen: not in a hidden view (the Device view behind the clip view), not scrolled
  // out. Tells the face when that changed (Face::setShown).
  bool onScreen() { return !shownNow().empty(); }
  ui::IRect shownNow();  // the part of it that is (device px)
  void sayShown(bool on);
  int8_t shown_ = -1;  // what the face heard last (−1: nothing)
  FacePointer pointerOf(const ui::PointerEvent& e) const;
  void ghostTick();  // bug-mod-ghost
  void pumpFace();   // BR.U: Face::update at the tree's clock, the next wake armed
  // PX.4: a poll moved the face: damage Face::movedRects (the elements that moved), else the whole panel.
  void damageMoved();
  void damageFaceRects(const std::vector<ui::Rect>& rs);  // face-local rects, mapped and clipped to the widget
  void damageChanged(GroupPanelFace::Change what);
  std::vector<ui::Rect> movedRects_;
  std::unique_ptr<Face> face_;
  int32_t hover_ = Face::kNone;
  bool captured_ = false;
  uint32_t wheelTimer_ = 0, voiceTimer_ = 0;  // GU.13
  uint32_t updateTimer_ = 0;                   // BR.U: the face's next wake (Face::nextWake)
  void endWheel();
  mutable std::string title_, body_;
  void sayControls();  // onControls when the face lays out other controls
  uint64_t laid_ = 0;
};

}  // namespace pq::views::panel
