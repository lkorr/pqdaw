#pragma once

// GU2.1 (docs/plans/GU2.md): the arrangement's groove UI. A groove is applied to a SELECTION: highlight tracks x a time
// range, press Groove (G, the control bar, the ruler's chip), and the GROOVE WINDOW (groove_window.h) opens on it: the
// pattern's curve, the rhythm circle and the controls. What it changes plays on those tracks, in that range, nowhere else.
//
//   GrooveStrip   the editing state behind the window: the target tracks and range, the section shown, the gestures. (Its
//                 name is from GR.8, when the editor was a strip under the ruler.) Underneath, grooves are still the
//                 project's named grooves (doc::GrooveSlot, GL.5) and an edit is a doc::GrooveSection of each groove the
//                 target tracks play. A target track whose groove others play too gets one of its own in the same undo
//                 step (doc::ops::splitGrooves), so a track outside the selection never moves.
//   DRAFT         what the window shows before the first edit: the first groove already in the range, else straight
//                 (nothing is stored; opening and closing the window changes nothing). The first edit stores it over the
//                 range on every target, replacing what was there: grooves never stack.
//   FOLLOWING     while the window is open it follows the arrangement's selection (a new range or clip: it shows that
//                 one's groove). An undo that takes the section away leaves the window open on the same tracks and range.
//   MARKS         where a groove plays, its rows show a thin line along their top in the groove's colour with a small
//                 label ("Swing 30 %"); one that every track plays alike is one line in the ruler instead. A click on a
//                 label or a ruler line selects its tracks and range and opens the window on them.
//   GROOVE CURVES ON TRACKS (View menu, off by default; GR.14's groove mode): every row overlays its groove's curve
//                 (GrooveOverlay) with draggable nodes.
//
// Layers (pq/document/groove.h): the beat layer (a pattern inside every beat) and the bar layer (over 1, 2 or 4 bars);
// played time = bar ∘ beat. The window edits one at a time (ViewContext::grooveLayer, shared with the circuit and the
// roll). A node or value drag is one undo step; Esc cancels a drag, then closes the window. UI thread only.

#include <cstdint>
#include <functional>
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
#include "pq/document/edit_notes.h"
#include "pq/document/groove.h"
#include "pq/document/groove_reach.h"
#include "pq/document/model.h"
#include "pq/ui/controls.h"
#include "pq/ui/widget.h"

namespace pq::views {
class ArrangementView;
class ViewContext;
struct ArrangementRow;
}

namespace pq::views::arrangement {

inline constexpr float kGrooveChipWidth = 46.0f;     // the ruler's "Groove" chip (logical px)

// Where a groove plays (GU2.1): a line on a row's top edge, or in the ruler, with its label.
struct GrooveMark {
  doc::GrooveId groove;
  TickRange range;
  ui::Rgba colour;
  std::string label;  // grooveMarkLabel
  doc::TrackId track{};  // only of a "Straight" mark (no groove): its row
};

class GrooveWindow;

// GU3: one of the DIFFERENT grooves the selection plays: every stretch of it with the same settings, on whatever tracks
// and bars. The window shows a row per group; the FOCUSED one is what the curve, the circle and the controls edit.
struct GrooveGroup {
  struct Piece {
    std::vector<doc::GrooveId> targets;  // the tracks' grooves that play it over `range`
    TickRange range;
    std::vector<doc::TrackId> tracks;  // the selected tracks that play them (their own groove may not be made yet)
  };
  doc::GrooveLayers layers;
  bool warpsAutomation = false;
  bool straight = false;  // nothing is applied there: the default pattern, stored by the first edit
  bool varies = false;    // an over-time curve moves it
  std::vector<Piece> pieces;  // by start; never empty
  std::vector<doc::TrackId> tracks;
  std::string label;  // "Swing 48%", "3L 5s", "Straight"
  ui::Rgba colour;
};

class GrooveStrip {
public:
  explicit GrooveStrip(ArrangementView& view);
  ~GrooveStrip();

  // ---- groove mode (GR.14; GU3) ----
  // The rows show their grooves as lines (GrooveOverlay): while the window is open, or always (View > Keep Groove Lines
  // Visible). It and automation mode exclude each other; closing the window brings automation mode back if it was on.
  bool mode() const noexcept { return kept_ || open(); }
  bool kept() const noexcept { return kept_; }
  void keep(bool on);
  void leaveMode();  // automation mode takes the rows: the window closes, the lines go

  // ---- the groups (GU3) ----
  std::span<const GrooveGroup> groups() const noexcept { return groups_; }
  size_t focused() const noexcept { return focus_; }
  void focus(size_t group);
  // The group playing at `tick` of `track` is focused (false: no group of the window's does).
  bool focusAt(doc::TrackId track, Ticks tick);
  // Group `i` as shown (a running gesture's proposal in it), and the layer its controls edit.
  doc::GrooveLayers layersOf(size_t i) const;
  doc::GrooveLayer groupLayer(size_t i) const;
  std::string tracksOf(size_t i) const;  // "Drums, Bass"; past two their numbers: "1, 2, 5"
  std::string barsOf(size_t i) const;    // "bars 1 – 4"; "bars 1 – 4, 9 – 12"
  // Every group's swing moved by `percent` from where the gesture began (the straight stretches stay straight); between
  // beginAllSwing and endGesture.
  void beginAllSwing();
  void previewAllSwing(double percent);
  // The focused groove over the whole selection. One undo step.
  bool makeSame();

  // ---- copy and paste (GU3): the selection's grooves, a row per track, their over-time curves included ----
  bool copy();
  bool cut();
  bool paste();  // at the selection's start: one copied row onto every selected track, several from the first one down
  bool clearSelected();  // straight over the whole selection (Delete)
  bool hasClipboard() const noexcept;

  // ---- the regions edited ----
  // The window is open.
  bool open() const noexcept { return window_ != nullptr; }
  GrooveWindow* window() const noexcept { return window_; }
  // The set's target GROOVES and their shared start; target() is the first (the set's template).
  std::span<const doc::GrooveId> targets() const noexcept { return targets_; }
  doc::GrooveId target() const noexcept { return targets_.empty() ? doc::GrooveId{} : targets_.front(); }
  bool isTargetGroove(doc::GrooveId g) const noexcept;  // of the focused group
  // GU2.1: the tracks edited, and the time range asked for (the section snaps it to whole periods).
  std::span<const doc::TrackId> tracks() const noexcept { return tracks_; }
  TickRange range() const noexcept { return want_; }
  // Track `t` is one of them (its row is a target row).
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
  // The window on selectionTargets() x the time selection; without a range: the loop while it is on, else the whole
  // song. False (the reason in the status line) without a selected track.
  bool openFromSelection();
  // G / the Groove button: opens it on the selection, or closes it.
  void toggle();
  // The window on `tracks` x `range`: the section every target already has exactly there, else a draft (see the top).
  bool edit(std::vector<doc::TrackId> tracks, TickRange range);
  // The arrangement's selection changed: an open window follows it (not during a gesture; a selection without a range
  // or without tracks: it stays).
  void selectionChanged();
  void close();
  void windowClosed();  // the window went (its x, Esc, the layer)
  // The selected tracks (in selection order), a group followed by every track inside it. Empty: no track is selected.
  std::vector<doc::TrackId> selectionTargets() const;
  // What the window edits: "Drums, Bass" / "5 tracks", and "bars 2 – 5".
  std::string trackLabel() const;
  std::string rangeLabel() const;
  // GL.7: "Show Automation" of the edited layer's control `k` of the set's (first) groove, under the first target.
  bool showAutomation(doc::ParamKind k);
  std::optional<doc::ParamRef> paramRef(doc::ParamKind k) const;  // MM.1: the edited layer's param `k` (MIDI mapping)
  ViewContext& viewContext() const noexcept;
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
  // The envelope of a groove parameter over the edited range (the edited layer's; the first target's stands for all).
  const doc::AutomationLane* automation(doc::ParamKind k) const;  // null: none
  bool automated(doc::ParamKind k) const;                         // it moves inside the range
  // The envelope over the range := `points` in every target (none: back to the one value). One undo step.
  bool setAutomationCurve(doc::ParamKind k, std::span<const doc::Breakpoint> points);
  void status(std::string text);  // the status line
  bool removeGroove();            // GU2.1: straight time over the shown range on every target; the window stays

  // ---- what it moves (BR25.C; groove_reach.cpp) ----
  // The window's line: what of the selection the grooves move and how far, or why nothing moves; and the one click that
  // helps (`button` empty: none needed). Of the document as it is; counted again only when that, the tracks or the range
  // change.
  struct Reach {
    enum class Act : uint8_t { None, Swing, Steps, Follow };
    std::string text, button, help;
    Act act = Act::None;
    int64_t steps = 0;                // Steps: how many
    std::vector<doc::ClipRef> clips;  // Follow: the audio clips that do not (doc::ops::moveWithGroove)
  };
  Reach reach() const;
  bool reachAct();  // the button: one undo step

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

  // The editor a node drag on a ROW drives (groove curves on tracks): groove, the arrangement's song axis and the
  // region's whole cycles. (The window's curve has its own.)
  groove::GrooveEditor editor;
  bool showsComposed() const;  // the shown section's other layer warps
  void syncEditor(float uiScale);

  // ---- marks (GU2.1) ----
  using Mark = GrooveMark;
  // The ruler's marks: what more than half of the MIDI and audio tracks play alike. Track `t`'s row (sorted by start): only
  // where it differs from them, a "Straight" stretch included. Cached per document snapshot.
  std::span<const Mark> rowMarks(doc::TrackId t) const;
  // What the row shows: rowMarks, or in groove mode every section.
  std::span<const Mark> shownMarks(doc::TrackId t) const;
  // GU3: the colour of a groove: the same settings the same colour, wherever they play; two different ones two colours
  // (while the palette lasts).
  ui::Rgba colourOf(const doc::GrooveLayers& l) const;
  ui::Rgba straightColour() const;
  std::span<const Mark> rulerMarks() const;
  // Opens the window on a mark: its groove's tracks x its range become the selection.
  bool openMark(const Mark& m);
  // The rows' marks over the clips (`canvas`: the LaneCanvas's rect), and the one whose label or line is at `p`.
  void paintMarks(ui::PaintContext& ctx, const ui::IRect& canvas) const;
  const Mark* markAt(ui::Vec2 p) const;
  ui::Rect markLabelRect(doc::TrackId t, const Mark& m) const;  // device px; empty: no room for the label
  void hoverMark(const Mark* m);
  // A document change: a section of the set gone: the window shows the same tracks and range again.
  void afterDocumentChange();
  // The header's chips and the lane again.
  void refresh();

private:
  const doc::GrooveSection* find(doc::GrooveId target, Ticks start) const noexcept;
  // The default of an off layer at `at` (groove_layer.h layerDefault over the arrangement grid at its zoom); BR25.C: a beat's
  // steps no finer than 16ths, nor than what the selection plays (doc::grooveSteps, made when it is shown: steps_).
  doc::Groove layerDefault(doc::GrooveLayer l, Ticks at, const doc::GrooveLayers* section = nullptr) const;
  // The edited layer of every region of the set set to `g` (doc::ops::setGrooveLayer: one step).
  doc::ops::EditResult layerEdit(const doc::Groove& g, std::string label) const;
  // `e` dispatched as one undo step (a draft is then stored).
  bool commit(const doc::ops::EditResult& e, std::string_view what);
  // A layer edit as one undo step. `storeDraft` false (the period): a draft that stays straight only changes (nothing
  // is stored).
  bool commitLayer(const doc::Groove& g, std::string_view what, bool storeDraft);
  // GU2.1: `edit` over the document with the pending split done first (one step).
  doc::ops::EditResult withSplit(const std::function<doc::ops::EditResult(const doc::Project&)>& edit) const;
  void openWindow();
  void syncMarks() const;
  // GU3: groups_ := what `slots` play in [start_, end) of `p` (see GrooveGroup); the focus on the one holding `keep`.
  void regroup(const doc::Project& p, std::span<const doc::GrooveId> slots, Ticks start, Ticks end, std::optional<std::pair<doc::GrooveId, Ticks>> keep, size_t fallback);
  void setFocus(const doc::Project& p, size_t i);
  void rebuild();  // after an edit: the groups again, the focus kept
  void findSteps(const doc::Project& p, Ticks start);  // steps_ (BR25.C)
  std::vector<doc::GrooveId> allTargets() const;
  doc::ops::EditResult allSwingEdit(double percent) const;
  // `g` in layer `l` of every piece of group `i`.
  doc::ops::EditResult groupEdit(const doc::Project& p, size_t i, doc::GrooveLayer l, const doc::Groove& g, const std::string& label) const;
  using Clipboard = GrooveRangeClipboard;  // TB.10: one for all open projects (pq/views/clipboards.h)
  // GL.4: the set's layer on opening: the first target follows its section (followGrooveLayer), the others take it.
  void adoptLayer();

  ArrangementView& view_;
  GrooveWindow* window_ = nullptr;
  std::shared_ptr<GrooveStrip*> self_;  // the window's way back (null once this is gone)
  bool kept_ = false;
  bool automationWas_ = false;  // automation mode was on when the window opened
  std::vector<GrooveGroup> groups_;
  size_t focus_ = 0;
  TickRange span_{};  // the selection from its first beat
  std::optional<TickRange> lastPaste_;
  mutable doc::Groove virtual_;                      // shown(): an off layer's default
  mutable doc::GrooveLayers layersScratch_;          // shownLayers() during a gesture
  mutable std::vector<Composed> composedCache_;
  std::optional<doc::GrooveSection> draft_;  // the set is not stored yet
  std::vector<doc::GrooveId> targets_;
  std::vector<doc::TrackId> tracks_;
  TickRange want_{};
  Ticks start_ = 0;
  doc::ops::GrooveSplit split_;  // its commands: done with the first edit
  std::shared_ptr<const doc::GrooveList> seen_;  // the grooves edit() last read
  struct Gesture : groove::LayerGesture {
    doc::Snapshot base_doc;  // the document at its begin (the split is done on it at every step)
    std::optional<doc::GrooveSection> draft;  // the draft at its begin (a cancel puts it back)
    bool all = false;     // GU3: every group's swing, by this much
    double by = 0.0;
  };
  std::optional<Gesture> gesture_;
  struct Marks {
    doc::Snapshot doc;
    std::vector<std::pair<doc::TrackId, std::vector<Mark>>> rows;
    std::vector<std::pair<doc::TrackId, std::vector<Mark>>> full;  // every section (groove mode)
    std::vector<std::pair<uint64_t, ui::Rgba>> colours;            // by the layers' hash
    std::vector<Mark> ruler;
    std::vector<doc::GrooveSection> shared;  // the ruler marks' sections
  };
  mutable Marks marks_;
  std::optional<std::pair<doc::GrooveId, Ticks>> hoverMark_;
  int64_t steps_ = 0;     // BR25.C: a beat's steps for what the selection plays (0: nothing shown yet)
  struct Counted {  // BR25.C: what reach() last counted, and for what
    doc::Snapshot doc;
    std::vector<doc::TrackId> tracks;
    TickRange range{};
    doc::GrooveReach reach;
  };
  mutable Counted counted_;
};

// A section's short name: "Swing 30 %", "3L 5s 2:1", "3L 5s 2:1 · Swing 30 %", "By hand"; a straight one its grid ("7 × 3").
std::string grooveMarkLabel(const doc::GrooveLayers& l);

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
    bool idle = false;  // GU3: the focused straight stretch: a dotted line, its points only under the pointer
    ui::Rgba colour{};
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
    std::optional<TickRange> time;       // Selection::time before it
    bool range = false;
  };
  std::optional<Press> press_;
  Hover hover_;
  int32_t hoverRow_ = -1;  // the row under the pointer
};

}  // namespace pq::views::arrangement
