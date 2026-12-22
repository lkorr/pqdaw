#pragma once

// GR.8 / GR.12 / GR.14 / GL.5 (docs/plans/GR.md "Round 3", "GR.14"; BR14.md "GL.5"): the arrangement's groove UI.
// GL.5: grooves are the project's NAMED grooves (doc::GrooveSlot); every track uses one (Inherit → its group → the
// Master, which starts disabled; Main; Off), and a doc::GrooveSection is a section of a groove (warping song ticks over
// a range on every track that uses it). Everything below that says "a track's section" means a section of the groove
// the track uses; the strip's SET is a set of GROOVES (several selected tracks may share one). Grooves look and edit
// like automation:
//
//   GROOVE MODE (G, View > Groove Mode; GrooveStrip::mode, exclusive with automation mode): every track row overlays
//   its groove over its clips (GrooveOverlay): per cycle of each section the faint identity diagonal, the warped
//   polyline and the node dots, a flat line where the track is straight. On a row's body (the clips' title strips stay
//   the clips') the clip gestures are replaced: a node drags (GrooveEditor), a click on a section opens the strip on
//   it, a drag makes a time selection and its release opens the strip on the rows x range it covers.
//
//   THE STRIP (GrooveStrip + GrooveLane + GrooveHeader), ALWAYS UNDER THE RULER: the detailed editor of a SET of
//   sections sharing one start, keyed by (track, range.start) for each of its targets: every edit writes the same
//   groove / range / automation to all of them (ONE step, ops::setGrooveLayer), so they stay identical
//   while open. While it is open its target rows and headers are highlighted (an accent edge bar + a light wash) and
//   every other row is dimmed (TrackStack / BottomTracks paintOver). There is no "track set" in the model: closed,
//   they are ordinary independent per-track sections. A section of the set that leaves the document (undo) leaves the
//   set; the strip closes with the last one.
//
//   A DRAFT: a time selection (in groove mode its release; out of it the ruler's "Groove" chip, which also turns groove
//   mode on) opens the strip on the selected tracks x the range (whole periods from its start) with a draft that is
//   NOT in the document: the first existing section's groove in that range, else straight (period a beat, divisions
//   from the arrangement grid). Automation and the period on a straight draft change the draft only; the first groove
//   edit (GM.2: any of the shared controls — Divisions included, a straight section declares the tracks' grid — or a
//   node drag) stores it on every target in one undo step. The SELECTION decides the tracks: the selected tracks (the
//   header selection, or the rows a range drag covers); a selected group stands for itself and every track inside it.
//   Without a track the chip refuses (the reason in the status line): there is no song-wide groove.
//
// A press on a row section picks its set: the strip's own set when the section is in it, else the section and the
// EQUAL sections (same range and groove) of the other selected tracks when its track is selected, else it alone. A
// node drag on a row is the strip's gesture on that set (the strip is shown when the drag ends, so the rows do not
// move under the pointer). A node drag or a header value drag is one undo step (a store gesture: one SetGroove per groove
// per frame at most, each replacing the gesture's previous step); Esc cancels a drag, then closes the strip; leaving
// groove mode closes the strip; closing the strip leaves groove mode on. Sections are also brackets in the ruler (the
// selected tracks'; a click opens that ONE section) and a thin tint over their track's row. UI thread only.
//
// GL.1 (docs/plans/BR13.md "GL.1"): a section has two LAYERS (pq/document/groove.h "Layers"): the bar layer (span 1, 2
// or 4 bars) and the beat layer (span one beat); played time = bar ∘ beat. The strip edits ONE layer at a time
// (GrooveStrip::layer: the header's Bar | Beat switch; the period menu's Beat picks the beat layer, Bar / 2 Bars /
// 4 Bars the bar layer and its span): the shared controls and the lane's nodes are that layer's. A layer that is off
// shows its default (common/groove_layer.h layerDefault: straight, the grid's cells over its span) and comes on with
// the first edit. The header states the layer's figure and span ("3L 5s over 1 bar"). Where the OTHER layer warps too,
// the lane also draws the composed warp (what plays), fainter, under the edited layer.
//
// GL.4 (docs/plans/BR14.md "GL.4"): the edited layer is the TRACK's (ViewContext::grooveLayer: one per track, shared
// with the circuit's groove block and the piano roll's Groove lane; the strip sets it on every target), and every edit
// is doc::ops::setGrooveLayer. The rows draw the COMPOSED warp (what plays) as their main curve; the edited layer's
// nodes show on a row where they lie on that curve (the other layer warps nothing there) and on the strip's open set.

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "../common/groove_controls.h"
#include "../common/groove_editor.h"
#include "../common/groove_layer.h"
#include "pq/core/time.h"
#include "pq/document/edit_core.h"
#include "pq/document/groove.h"
#include "pq/document/model.h"
#include "pq/ui/controls.h"
#include "pq/ui/widget.h"

namespace pq::views {
class ArrangementView;
class ViewContext;
struct ArrangementRow;
}

namespace pq::views::groove {
class GrooveChip;
}

namespace pq::views::arrangement {

inline constexpr float kGrooveStripHeight = 168.0f;  // GL.1: the roll's Groove lane height + the layer row
inline constexpr float kGrooveChipWidth = 46.0f;     // the ruler's "Groove" chip (logical px)

class GrooveLane;
class GrooveHeader;

class GrooveStrip {
public:
  explicit GrooveStrip(ArrangementView& view);
  void attach(GrooveLane& lane, GrooveHeader& header);

  // ---- groove mode (GR.14) ----
  bool mode() const noexcept { return mode_; }
  // Off closes the strip; on turns automation mode off. The status line says what the mode does.
  void setMode(bool on);

  // ---- the regions edited ----
  // Shown under the ruler.
  bool open() const noexcept { return open_; }
  // The set's target GROOVES and their shared start; target() is the first (the set's template).
  std::span<const doc::GrooveId> targets() const noexcept { return targets_; }
  doc::GrooveId target() const noexcept { return targets_.empty() ? doc::GrooveId{} : targets_.front(); }
  bool isTargetGroove(doc::GrooveId g) const noexcept;
  // Track `t` uses one of the set's grooves (its row is a target row).
  bool isTarget(doc::TrackId t) const noexcept;
  Ticks start() const noexcept { return start_; }
  // The set is a draft: nothing of it is stored yet (see the top).
  bool draft() const noexcept { return draft_.has_value(); }
  // The section shown: the draft, else the first region of the set in the current document (null: no set, or gone).
  const doc::GrooveSection* region() const noexcept;
  // Section `r` of groove `g` is a stored section of the set.
  bool isOpen(doc::GrooveId g, const doc::GrooveSection& r) const noexcept;
  // Opens the strip on one existing section (false: none there).
  bool openOn(doc::GrooveId target, Ticks start);
  // Opens it on the sections of `targets` starting at `start` (those that exist; false: none does).
  bool openOnSet(std::vector<doc::GrooveId> targets, Ticks start);
  // As openOnSet, but a closed strip only takes the set (a row's node drag: show() when it ends).
  bool adopt(std::vector<doc::GrooveId> targets, Ticks start);
  void show();
  // The set a press on `track`'s section starting at `start` edits (see the top; `selected`: selectionTargets() before
  // the press): the groove `track` uses, and the grooves of the other selected tracks with an EQUAL section there.
  std::vector<doc::GrooveId> setFor(doc::TrackId track, Ticks start, std::span<const doc::TrackId> selected) const;
  // The time selection: the strip on selectionTargets() x the range (their equal sections when every target already
  // has the same one exactly there, else a draft: see the top) and groove mode on. False (the reason in the status
  // line) without a non-empty time selection or without a track in the selection.
  bool openFromSelection();
  void close();
  // The selected tracks (in selection order), a group followed by every track inside it. Empty: no track is selected.
  std::vector<doc::TrackId> selectionTargets() const;
  // GL.5: the grooves those tracks use (in that order, once each; an Off track has none).
  std::vector<doc::GrooveId> selectionGrooves() const;
  // What the strip edits, for its title: the groove's name and how many tracks use it ("Master · 6 tracks"), or
  // "N grooves".
  std::string targetLabel() const;
  // GL.5: the track the header's groove chip shows: a selected track that plays the set's groove, else one that does.
  doc::TrackId chipTrack() const;
  // GL.7: "Show Automation" of the edited layer's control `k` of the set's (first) groove, under chipTrack().
  bool showAutomation(doc::ParamKind k);
  std::optional<doc::ParamRef> paramRef(doc::ParamKind k) const;  // MM.1: the edited layer's param `k` (MIDI mapping)
  ViewContext& viewContext() const noexcept;
  // The rows are dimmed / highlighted (open), and whether row `i` of `rows` is not one of the targets.
  bool dimming() const noexcept;
  bool dimsRow(std::span<const ArrangementRow> rows, size_t i) const noexcept;
  bool dimsTrack(doc::TrackId id) const noexcept;  // a bottom row (return / master): not a target
  using Period = groove::Period;
  // From the signature at `at` (the region's start).
  Ticks periodTicks(Period p, Ticks at) const noexcept;
  std::optional<Period> periodChoice() const;  // the shown layer's span, if one of the choices (the beat layer: Beat)
  // GL.1 / GL.4: the layer edited — the first target groove's (ViewContext::grooveLayer; see the top). Switching sets it
  // on every target, ends a running gesture (stored) and repaints the rows.
  doc::GrooveLayer layer() const;
  void setLayer(doc::GrooveLayer l);
  // The section's layers as shown: the region's, the gesture's proposal in the edited layer (default: none open).
  const doc::GrooveLayers& shownLayers() const;
  // The groove shown: the edited layer of shownLayers() — or, while that layer is off, its default (see the top).
  const doc::Groove& shown() const;
  // Layer `which` of `l` (a section starting at `at`), or its default when it is off, in `scratch`.
  const doc::Groove& layerShown(const doc::GrooveLayers& l, Ticks at, doc::Groove& scratch, doc::GrooveLayer which) const;
  // GL.4: the layer groove `g` edits in a section with layers `l` (ViewContext::grooveLayer).
  doc::GrooveLayer layerOf(doc::GrooveId g, const doc::GrooveLayers& l) const;
  // The header's text for the shown layer: its figure over its span ("3L 5s over 1 bar", "4 steps over 1 beat").
  std::string spanLabel() const;
  int64_t divisions() const;  // nodes + 1 of the shown groove
  // GL.1: the composed warp of a section's layers (doc::grooveComposed, Both), and whether each layer warps alone;
  // cached by the layers' hash (the rows repaint often), so a paint does not recompute it.
  struct Composed {
    uint64_t key = 0;
    Ticks period = 0;
    std::vector<WarpNode> nodes;
    bool barWarps = false, beatWarps = false;
  };
  const Composed& composed(const doc::GrooveLayers& l) const;
  // Whether the layer other than `which` warps in `l` (the composed warp then differs from `which`: drawn too).
  bool otherLayerWarps(const doc::GrooveLayers& l, doc::GrooveLayer which) const;

  // ---- header edits (one undo step each, every region of the set; false: nothing changed, the reason in the status line) ----
  bool setAutomation(bool on);
  // Beat: the beat layer edited (nothing stored); Bar / 2 Bars / 4 Bars: the bar layer edited and its span set (the same
  // shape over it; the range re-snapped to whole section periods).
  bool setPeriod(Period p);
  bool setDivisions(int64_t n);   // doc::grooveSetDivisions (stores a draft: the divisions are the tracks' grid there)
  // GM.2 (the shared controls' one-step edits: MOS, Reset): `g` on every section of the set; stores a draft.
  bool setGroove(const doc::Groove& g, std::string_view what);
  void status(std::string text);  // the status line
  bool deleteRegion();            // every region of the set, and closes

  // ---- a groove gesture (a node drag, a header value drag): RollState's pattern ----
  // begin; any number of previews (the document follows once per frame at most: one SetGroove per groove
  // dispatchReplacing'd inside one store gesture); end(true) = ONE undo step, end(false) restores the document.
  void beginGesture(std::string label);
  void preview(const doc::Groove& g);
  void flush();
  void endGesture(bool commit);
  bool gestureOpen() const noexcept { return gesture_.has_value(); }
  const doc::Groove& gestureBase() const noexcept;
  // Esc: a node drag dropped (true; a set a row drag adopted without showing the strip goes with it), else the strip
  // closed (true when it was open).
  bool escape();
  // The gesture's pending preview dispatches on the next frame (the lanes' or the strip lane's onFrame: flush()).
  void requestFlush();

  // The editor the lane drives: groove, axis (the arrangement's song axis) and the region's whole cycles.
  groove::GrooveEditor editor;
  // GL.1: the composed warp drawn under it where the other layer warps (paint only; synced by syncEditor).
  groove::GrooveEditor composedEditor;
  bool showsComposed() const;  // the shown section's other layer warps
  void syncEditor(float uiScale);

  // Whether the ruler draws section `r` as a bracket: the selected tracks', the open one.
  bool inRuler(doc::GrooveId g, const doc::GrooveSection& r) const;
  // A document change: the strip closes when its region is gone; the header and lane repaint.
  void afterDocumentChange();
  // The header's chips and the lane again.
  void refresh();

private:
  const doc::GrooveSection* find(doc::GrooveId target, Ticks start) const noexcept;
  // The default of an off layer at `at` (groove_layer.h layerDefault over the arrangement grid at its zoom).
  doc::Groove layerDefault(doc::GrooveLayer l, Ticks at, const doc::GrooveLayers* section = nullptr) const;
  // The edited layer of every region of the set set to `g` (doc::ops::setGrooveLayer: one step).
  doc::ops::EditResult layerEdit(const doc::Groove& g, std::string label) const;
  // `e` dispatched as one undo step (a draft is then stored).
  bool commit(const doc::ops::EditResult& e, std::string_view what);
  // A layer edit as one undo step. `storeDraft` false (the period): a draft that stays straight only changes (nothing
  // is stored).
  bool commitLayer(const doc::Groove& g, std::string_view what, bool storeDraft);
  void setOpen(bool on);
  // GL.4: the set's layer on opening: the first target follows its section (followGrooveLayer), the others take it.
  void adoptLayer();

  ArrangementView& view_;
  GrooveLane* lane_ = nullptr;
  GrooveHeader* header_ = nullptr;
  bool mode_ = false;
  bool open_ = false;
  mutable doc::Groove virtual_;                      // shown(): an off layer's default
  mutable doc::GrooveLayers layersScratch_;          // shownLayers() during a gesture
  mutable std::vector<Composed> composedCache_;
  std::optional<doc::GrooveSection> draft_;  // the set is not stored yet
  std::vector<doc::GrooveId> targets_;
  Ticks start_ = 0;
  struct Gesture : groove::LayerGesture {
    std::optional<doc::GrooveSection> draft;  // the draft at its begin (a cancel puts it back)
  };
  std::optional<Gesture> gesture_;
};

// The strip's editor area (over the lanes' columns): the arrangement grid as bars / beats, the region's cycles (the
// editor's look), the rest of the view dimmed.
class GrooveLane : public ui::Control {
public:
  GrooveLane(ArrangementView& view, GrooveStrip& strip);
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onCaptureLost() override;
  void onHoverChanged(bool hovered) override;
  void onFrame(double now) override;  // flushes the gesture's pending preview
  ui::Cursor cursorAt(ui::Vec2 p) const override;

private:
  void sync() const;
  ArrangementView& view_;
  GrooveStrip& s_;
};

// The strip's chips, in the header column beside the lane (the roll's Groove lane header's look).
struct StripGrooveHost;
class GrooveHeader : public ui::Widget {
public:
  explicit GrooveHeader(GrooveStrip& strip);
  ~GrooveHeader() override;
  void refresh();
  void paint(ui::PaintContext& ctx) override;

private:
  GrooveStrip& s_;
  groove::GrooveChip* chip_ = nullptr;  // GL.5: the selected tracks' groove chip
  ui::Label* target_ = nullptr;  // what the strip edits
  ui::Toggle* barLayer_ = nullptr;   // GL.1: the layer switch
  ui::Toggle* beatLayer_ = nullptr;
  ui::Label* span_ = nullptr;        // GL.1: "3L 5s over 1 bar"
  ui::Toggle* automation_ = nullptr;
  ui::Dropdown* period_ = nullptr;
  std::unique_ptr<StripGrooveHost> host_;
  groove::Controls* controls_ = nullptr;  // GM.2: divisions, amount, MOS, hardness, rotation, Reset, swing
  ui::Button* delete_ = nullptr;
  ui::Button* close_ = nullptr;
};

// GR.14: groove mode's overlay on the track rows (see the top), painted by the LaneCanvas over the clips and asked
// first for the rows' presses. Stateless but for the hover, the press it follows and paint scratch. Cost: nothing but
// a branch while groove mode is off; on, per paint one pass over the sections per visible row and GrooveEditor::paint
// over the VISIBLE whole cycles only (a section whose cycles are narrower than kOverlayMinCyclePx is one flat band, so
// the primitive count is bounded by the row's width); no allocation per paint once the scratch has grown.
inline constexpr float kOverlayMinCyclePx = 14.0f;  // logical px per cycle below which a section draws as a band

class GrooveOverlay {
  struct Hover {
    doc::TrackId track{};
    Ticks start = 0;  // the section's
    groove::GrooveEditor::Hit hit;
    int32_t row = -1;
  };

public:
  GrooveOverlay(ArrangementView& view, GrooveStrip& strip);

  // The rows' overlays meeting ctx.clip (`canvas`: the LaneCanvas's rect). Only in groove mode.
  void paint(ui::PaintContext& ctx, const ui::IRect& canvas);
  // A lanes pointer event (not the wheel) in groove mode. True: taken (a node drag, a body press handed to the
  // editor's time selection and its release).
  bool pointer(const ui::PointerEvent& e);
  bool dragging() const noexcept { return drag_; }
  // Capture lost: the node drag is dropped (the document as at the press).
  void abortDrag();
  // Esc during a node drag (the strip's escape did the work): forget it.
  void dragEnded() noexcept;
  // Whether a left press at `p` is the overlay's (a row body; not a clip's title strip, not a lane or take row).
  bool takes(ui::Vec2 p) const;
  // The node under the pointer is ringed; true when `p` is the overlay's (the clips show no hover there).
  bool hoverAt(ui::Vec2 p);
  void clearHover();
  // Nullopt: not the overlay's.
  std::optional<ui::Cursor> cursorAt(ui::Vec2 p) const;

  // The row band a track's groove is drawn in (under the clips' title strips), device px; empty: no such row.
  ui::IRect band(int32_t row) const;
  // Device position of node `node` of `track`'s section holding `cycleStart` on its row (tests, scenes); {}: none (or
  // its nodes are not shown).
  ui::Vec2 nodePos(doc::TrackId track, Ticks cycleStart, int node) const;
  // GL.4 (tests): the main curve of `track`'s row at `tick` — its section's composed warp as drawn (the strip's set:
  // its shown layers); null: straight there. And whether the edited layer's nodes show there.
  const GrooveStrip::Composed* curveAt(doc::TrackId track, Ticks tick) const;
  bool nodesShown(doc::TrackId track, Ticks tick) const;

private:
  struct Section {
    Ticks begin = 0, end = 0;
    const doc::GrooveLayers* layers = nullptr;
    bool set = false;  // the strip's set (its shown layers: the draft / the gesture's proposal)
    doc::GrooveLayer layer = doc::GrooveLayer::Beat;  // GL.4: the track's edited layer (the set: the strip's)
    // GL.4: the edited layer's nodes are drawn and dragged: where the other layer warps nothing (they lie on the main
    // curve), and on the strip's set while it is open or dragged.
    bool nodes = true;
    bool live = true;  // GL.5: the groove is enabled (a disabled one plays straight: drawn faint)
  };
  // The edited layer of a section as drawn and dragged (the strip's shown groove for its set), in shown_.
  const doc::Groove& grooveOf(const Section& s) const;
  // `track`'s sections as drawn, sorted by start, into secs_: the strip's set (when the track is a target) and the
  // stored ones it does not replace.
  void collect(doc::TrackId track) const;
  // The scratch editor on a section.
  void setup(const Section& s) const;
  struct NodeHit {
    Section sec;
    groove::GrooveEditor::Hit hit;
    bool valid() const noexcept { return hit.valid(); }
  };
  NodeHit nodeAt(int32_t row, ui::Vec2 p) const;
  // The stored section of the groove `track` uses holding `tick` (null: straight there).
  const doc::GrooveSection* sectionAt(doc::TrackId track, Ticks tick) const;
  void damageRow(int32_t row);
  void setHover(const Hover& h);

  ArrangementView& view_;
  GrooveStrip& s_;
  mutable groove::GrooveEditor ed_;      // scratch: one section at a time (paint, hit tests)
  mutable groove::GrooveEditor composedEd_;  // GL.1 scratch: a section's composed warp (paint only)
  mutable std::vector<Section> secs_;    // scratch
  mutable doc::Groove shown_;            // scratch: the strip's shown groove while collecting
  bool drag_ = false;                    // a node drag on a row (the strip's editor and gesture)
  bool showAfter_ = false;               // the strip opens when the drag ends
  int32_t dragRow_ = -1;
  struct Press {                         // a body press handed to the editor (a click or a range drag)
    doc::TrackId track{};
    Ticks tick = 0;
    std::vector<doc::TrackId> selected;  // selectionTargets() before it
    std::vector<doc::TrackId> tracks;    // Selection::tracks before it
  };
  std::optional<Press> press_;
  Hover hover_;
};

}  // namespace pq::views::arrangement
