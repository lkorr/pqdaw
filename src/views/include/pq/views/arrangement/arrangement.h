#pragma once

// Arrangement view (T3.8, SPEC §9.2–9.4): Ableton Live 12's Arrangement View, display and navigation.
//
//   ┌──────────────────────────────────────────────────────────────┬──────────────────────┐
//   │ overview: the whole song, the visible region framed           │                      │  arrangement/overview
//   ├──────────────────────────────────────────────────────────────┼──────────────────────┤
//   │ ruler: bar numbers + ticks · loop brace · locators / tempo /  │                      │  arrangement/ruler
//   │        signature markers, start marker                        │                      │
//   ├──────────────────────────────────────────────────────────────┼──────────────────┬───┤
//   │ lanes: bar shading, dashed grid lines, clips (title strip +   │ track headers:   │ ▒ │  arrangement/tracks/lanes,
//   │        cached note preview), group summaries, playhead        │ name strip in    │ ▒ │  arrangement/tracks/track[i],
//   │                                                               │ the track colour │   │  arrangement/vscroll
//   │                                                               │ | mixer (T3.10)  │   │
//   ├──────────────────────────────────────────────────────────────┼──────────────────┴───┤
//   │ time ruler: 0:00 0:05 … (min:sec from the tempo map)          │                      │  arrangement/time-ruler
//   └──────────────────────────────────────────────────────────────┴──────────────────────┘
// Look: Live 12's arrangement as in the user's screenshot (theme tokens `arrangement.*`, sampled from it).
//
// Track headers sit right of the lanes, as in Live (the Session/Arrangement mixer sections follow them there).
//
// Horizontal axis: `originTick` (tick at the left edge of the lanes) and `pxPerTick` (logical px per tick; device
// px per tick = pxPerTick × UI scale). Both are view state (not in the document, not undoable: Q15). Vertical: the
// track rows scroll in a ui::ScrollView ("arrangement/tracks") with a scrollbar.
//
// Navigation: wheel scrolls vertically, Shift+wheel (or a horizontal wheel) horizontally, Ctrl+wheel zooms around
// the pointer; a drag in the ruler zooms (vertical) and scrolls (horizontal) around the pressed tick, a click in the
// ruler locates (start marker + TransportPort::locate, snapped to the grid); a click/drag in the overview moves the
// view. Actions (registered in ViewContext::actions()): arrangement.zoomToSelection (Z), arrangement.zoomBack (X),
// arrangement.zoomIn (=), arrangement.zoomOut (-), view.toggleFollow (Ctrl+Shift+F).
//
// Rendering (the T0.7-fix1 partial-redraw contract): everything paints only inside its rect and only what meets
// PaintContext::clip. Rows are a flat list built from the track tree (folded groups hide their members); each
// track keeps its clips' start/end in sorted arrays so a paint finds the visible clips by binary search, and only
// visible rows and clips emit geometry. A clip's note preview is cached and rebuilt only when the clip snapshot
// pointer (or the tuning its pitches resolve in) changes. Grid shading and lines are drawn once per column across
// all visible rows. The playhead is read from the TransportPort only while playing, on a timer due when it next
// crosses a device pixel; a move damages only its old and new columns.
//
// Editing (T3.9, Live's arrangement editing; src/arrangement/editing.cpp):
//   selection   a click on a clip selects it and shows it in the clip view (ctx.setDetailClip; a double-click also
//               shows and focuses the detail view); Shift adds, Ctrl toggles; Ctrl+A selects every clip. A click on
//               empty lane space (or in a clip's body) places the insert marker on that track; a drag there makes a
//               time selection over the tracks it crosses and selects the clips it touches (the rubber band);
//               Shift+click extends it. A click on a track header selects the track.
//   gestures    dragging a clip's title strip moves the selection (relative snap, T3.3 snapDelta, from the pressed
//               clip's start; across tracks by rows), Alt+drag copies, dragging a clip's edge resizes the selection.
//               Every gesture is previewed (the moved clips are drawn at their target, nothing is dispatched) and
//               dispatched once on release: one undo step. Esc cancels. Right-click opens the edit + grid menu.
//               Ctrl+Shift+drag on a clip's body slides what the selected clips play under their bounds (BR25.D, Live;
//               by grid steps, with Alt too off the grid): notes, loops and warp markers with it, audio as far as its
//               file goes. Ctrl+Shift+click toggles the clip in the selection.
//   edits       Ctrl+C/X/V (in-process clipboard of clips: whole selected clips, or the part of each selected
//               track's clips inside a time selection), Ctrl+D, Delete, Ctrl+E (at the insert marker or the time
//               selection's edges), Ctrl+J, Ctrl+L, Ctrl+Shift+M, Ctrl+I, Ctrl+Shift+D, Ctrl+Shift+X (Delete Time), 0
//               (deactivates / reactivates the selected clips, else toggles the selected tracks' activators; Q15),
//               R (reverses the selected audio clips). BR.E: with a time range, 0 and R change only the part inside
//               it (the clips crossing its edges are split there first, in the same undo step).
//               Each is one pq::doc::ops edit (several chained into one Batch where needed) = one undo step.
//   Partial redraw: a selection change damages the selected rows over the changed time span only (whole rows when
//   the selected tracks change); a drag frame damages the dragged clips' old and new rects.
//
// Audio clips (T5.6; src/arrangement/audio_paint.cpp): the waveform (pq/views/waveforms.h overviews, drawn by
// ui::drawWaveform scaled by the clip gain, mirrored when reversed; per clip a tile like the note previews, the samples
// themselves below 256 frames per px), fade curves, the crossfade X, badges (transpose, detune, Re-Pitch BPM, Rev,
// gain) and the red "missing" overlay. Every generic clip edit applies (move / copy between audio tracks, trim, split,
// duplicate, delete, clipboard, range delete); trimming stops at the file's ends (warp Off, unlooped Re-Pitch). Handles
// at the top of the body (shown on the selected or hovered clip): fade-in / fade-out (drag = length, Alt-drag = curve;
// dragged past the edge onto an adjacent clip: that boundary's crossfade), gain (vertical drag, Shift fine,
// double-click = 0 dB). Each handle drag is one store gesture (the document follows the pointer: one undo step).
//
// Track headers, groups, returns and master (T3.10):
//   rows        the main track tree scrolls; the return tracks and the master are pinned at the bottom (`bottom`,
//               Live's layout) with their own lanes (grid only: automation lanes come with T3.15) and headers.
//   headers     a click selects the track (Shift: all from the one before to it, Ctrl toggles); the bottom edge (kResizeGrab) drags the row
//               height (ViewState, not undoable, Q26); right-click opens the track menu (rename, insert, group,
//               ungroup, colour, delete); the selected tracks' headers are tinted. The mixer section on the right is
//               T3.10's MixerStrip (pq/views/mixer/mixer.h, installed by installMixer through setHeaderDecorator).
//   commands    Ctrl+Shift+T / Ctrl+Alt+T insert a MIDI / return track after the selection; Ctrl+G groups the selected
//               tracks (any parents, nesting allowed), Ctrl+Shift+G ungroups the selected groups; Ctrl+R renames the
//               first selected track in place (Enter commits, Esc cancels); Delete with only tracks selected deletes
//               them; `0` toggles the selected tracks' activators = mute (Q15: a Param, no recompile). Each = one undo
//               step.
//   repaint     a Param-only document change (volume, pan, sends, solo: a mixer drag) rebinds the rows and headers
//               without repainting the lanes (the strips repaint only what changed); a mute change repaints them
//               (muted tracks' clips are drawn inactive, as in Live).
//
// Extension points:
//   T3.9  (editing, done): selection() / setSelection(), timeSelection()/setTimeSelection() (Z zooms to it),
//         rows()/rowAt()/tickAtX()/xOfTick() for hit testing, `onPaintOverlay` (drawn after the editing overlay),
//         the "arrangement" key scope and ActionRegistry::set for its actions.
//   T3.10 (headers, mixer): TrackHeader::mixerSection() (a Row host over the header; RT.4: the title stops at the
//         side column, setHeaderSideWidth), setHeaderDecorator() (called whenever a header is bound to a track: add or update
//         controls), heights from the store's ViewState (TrackView::height, logical px).
//   T3.15 (automation lanes): automation() (pq/views/arrangement/automation.h), laneRows() / laneRect() (lanes under
//         their track: ArrangementRow::lanesH), the header's paramChooser() / lanesToggle(), A = automation mode.
//
// Take lanes and comping (T6.10; src/arrangement/takes.cpp; the document side is pq/document/edit_ops.h "Take lanes"):
//   rows        a MIDI or audio track's take lanes (doc::Track::takes) sit right under its row, above its automation
//               lanes (takeRows(); ArrangementRow::takesH). The fold triangle of a track that has takes hides / shows
//               them (TrackView::folded, view state); folded or empty, a track costs nothing for them. Each take lane has
//               a header (name, audition, delete) in the header column.
//   look        a take's clips are drawn as the track's (the same note-preview / waveform caches and tiles); the parts
//               the main lane does NOT take from it are veiled (theme automation.veil), so the bright parts show which
//               take supplies each part of the main lane (an auditioned take is not veiled). The comp selection (the last
//               comped region) is outlined.
//   gestures    a drag (swipe) over a take lane comps that range (snapped to the grid) into the main lane:
//               doc::ops::compRegion (copy, cut what was there, short crossfades on audio), one undo step. A click on a
//               take swaps that take in over the main-lane clip under the click (its whole span; in a gap of the main
//               lane, the take clip's span within the gap). Either becomes the comp selection; Up / Down then comp the
//               same range from the take above / below (takes with nothing there are skipped), one undo step each; Esc
//               or a press elsewhere drops it. Audition (the header's speaker) plays that take instead of the main lane
//               (doc::ops::setAuditionTake: a Sequence change, nothing compiles); the main lane's clips draw inactive
//               meanwhile. Delete (×) removes the take lane (one undo step).
//
// UI thread only. Nothing here is RT-safe.

#include <cstdint>
#include <limits>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "pq/core/grid.h"
#include "pq/core/time.h"
#include "pq/document/model.h"
#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/ui/radial_menu.h"
#include "pq/ui/widget.h"
#include "pq/views/arrangement/automation.h"
#include "pq/views/sample_drop.h"
#include "pq/views/view_context.h"

namespace pq::views {

class Shell;
class ArrangementView;
class SamplePicker;  // SP.1: pq/views/browser/sample_picker.h

namespace arrangement {
class Model;
class FileDrop;
class Editor;
class LaneCanvas;
class Ruler;
class TimeRuler;
class Overview;
class TrackStack;
class BottomTracks;
class LaneHeader;
class TakeHeader;
class Comper;
class ReenableButton;
class EditSurface;
class ArrangementSurface;
class Surfaces;
class GrooveStrip;  // GR.8
class GrooveOverlay;  // GR.14
}  // namespace arrangement

// Layout metrics in logical px.
namespace arrangement_metrics {
inline constexpr float kOverviewHeight = 16.0f;
inline constexpr float kRulerHeight = 40.0f;      // numbers 17 + loop brace 11 + marker row 12 (Live: brace below)
inline constexpr float kRulerNumberRow = 17.0f;
inline constexpr float kRulerLoopRow = 11.0f;
inline constexpr float kTimeRulerHeight = 18.0f;  // min:sec ruler under the tracks (Live)
// RT.4: the header is a name column (title, then the mixer's volume + pan and the input line under it) and the
// mixer's side column at the right (toggles, output, Monitor, meter; pq/views/mixer/mixer.h). 280 fits the name
// column's widest line (Audio From + channel: 162 px) with one group level of indent to spare.
inline constexpr float kHeaderWidth = 280.0f;
inline constexpr float kHeaderSideWidth = 110.0f;  // T3.10 / RT.4: the mixer's side column (the title ends there)
inline constexpr float kHeaderLine = 20.0f;        // one header line (= mixer_metrics::kLine)
inline constexpr float kTrackHeight = 68.0f;       // default lane height (ViewState height 0): three header lines (+ sends)
inline constexpr float kMinTrackHeight = 20.0f;
inline constexpr float kMaxTrackHeight = 480.0f;
inline constexpr float kReturnTrackHeight = 40.0f;  // default return row: title + volume / pan (RT.4; was one line)
inline constexpr float kMasterTrackHeight = 40.0f;  // default master row
inline constexpr float kBottomGap = 4.0f;           // divider between the tracks and the returns / master
inline constexpr float kBottomMaxFraction = 0.5f;   // the pinned rows take at most this share of the track area
inline constexpr float kResizeGrab = 3.0f;          // logical px at a header's bottom edge that resize the row
inline constexpr float kChipWidth = 96.0f;          // the header's chip section (tuning chip): name column, line 2
inline constexpr float kChipHeight = 14.0f;
inline constexpr float kTitleHeight = 20.0f;      // track header title bar
inline constexpr float kClipTitleHeight = 14.0f;  // clip title strip
inline constexpr float kGroupIndent = 7.0f;       // header indent per group level
inline constexpr float kDropArea = 40.0f;         // empty lane space below the last track
inline constexpr float kTakeLaneHeight = 34.0f;   // T6.10: a take lane (title strip + a body for the preview)
inline constexpr float kRulerLabelMinPx = 44.0f;  // minimum spacing of ruler labels
// Zoom limits (logical px per tick): 1 px per 16 bars of 4/4 … 2000 px per sixteenth.
inline constexpr double kMinPxPerTick = 1.0 / (16.0 * static_cast<double>(kTicksPerWhole));
// WF.1: zoom in to the samples — 64 logical px per tick is ≥ 32 px per sample wherever a sample is ≥ half a tick
// (kPpq · bpm / (60 · rate) ≥ 0.5: 48 kHz from 7 bpm, 192 kHz from 26 bpm; at 120 bpm / 48 kHz it is 590 px per
// sample). It was 2000 px per 1/16 note (a third of a pixel per sample at 120 bpm). Positions on screen are doubles
// (tick − origin) · k: a tick is 64 px apart at most, so they hold.
inline constexpr double kMaxPxPerTick = 64.0;
inline constexpr double kDefaultPxPerTick = 96.0 / static_cast<double>(kTicksPerWhole);  // a 4/4 bar = 96 px (1/4 grid)
// Progressive note previews (frame-time bounds, see LaneCanvas::paint):
// - at most this many preview notes are built per lanes paint (at least one clip); the rest of the clips draw their
//   bodies and get their previews over the next frames;
inline constexpr uint32_t kPreviewBuildNotesPerPaint = 4096;
// - while the zoom is changing (and until kZoomSettleSeconds after the last change) a clip whose notes are denser
//   than this many device px per note draws no preview; the lanes repaint once the zoom settles;
inline constexpr float kZoomPreviewMinPxPerNote = 1.5f;
inline constexpr double kZoomSettleSeconds = 0.15;
// - the preview cache holds up to this many notes (24 bytes each: 12 MiB), or 3 × the most one paint drew; beyond
//   that, previews not drawn in the last kPreviewMaxAgePaints lanes paints are dropped.
inline constexpr size_t kPreviewCacheNotes = size_t{1} << 19;
inline constexpr uint64_t kPreviewMaxAgePaints = 120;
// Preview tiles (T3.8-fix1): with a GPU (PaintResources::tiles), a clip of at least kTileMinNotes notes whose body
// fits a tile is drawn from a mask rendered once per (clip snapshot, tuning, device px per tick, body height) into
// the renderer's TileAtlas (≤ 4 pages of 2048² R8 = 16 MiB GPU) and drawn as one quad, not one rect per note run.
// Tiles are rasterised in LaneCanvas::onFrame (never in paint), at most kTileBuildTexelsPerFrame texels per frame
// (at least one tile), and only once the zoom has settled. Until a clip's tile exists, paint draws its previous
// tile stretched (another zoom or row height), else its notes directly while this paint's fallback stays within
// kTileFallbackRectsPerPaint rects, else only its body; once the tiles are built the lanes repaint (only if a clip
// was drawn approximately: the direct path draws exactly the pixels of the tile).
inline constexpr uint32_t kTileMinNotes = 4;
inline constexpr size_t kTileBuildTexelsPerFrame = size_t{1} << 20;
inline constexpr uint32_t kTileFallbackRectsPerPaint = 4096;
}  // namespace arrangement_metrics

// One visible track row (flattened track tree; members of folded groups are not rows).
struct ArrangementRow {
  doc::TrackId id;
  const doc::Track* track = nullptr;  // valid while ArrangementView::shown() is the snapshot it came from
  int32_t parent = -1;                // row index of the containing group, −1 at the top level
  uint16_t depth = 0;                 // group nesting (0 = top level)
  bool group = false;
  bool folded = false;
  const doc::TuningDef* tuning = nullptr;  // the track's effective tuning (Inherit resolved)
  int32_t y = 0;                      // device px from the top of the track content (bottom rows: of the pinned area)
  int32_t h = 0;                      // device px (the bottom pixel row is the separator)
  bool bottom = false;                // a return or the master (pinned at the bottom, ArrangementView::bottomRows)
  // T3.15: the automation lanes shown under the track (below y + h): laneRows()[firstLane, firstLane + laneCount),
  // lanesH device px in all. rowAt() and the clip editing see only the track's own lane (y … y + h).
  // T6.10: lanesH covers everything under the row: its take lanes first (takeRows()[firstTake, firstTake + takeCount),
  // takesH device px), then its automation lanes.
  int32_t lanesH = 0;
  uint32_t firstLane = 0;
  uint32_t laneCount = 0;
  int32_t takesH = 0;
  uint32_t firstTake = 0;
  uint32_t takeCount = 0;
};

// T6.10: one take lane shown under its track's row (y from the top of the track content, as ArrangementRow::y).
struct TakeLaneRow {
  doc::TrackId track;
  int32_t row = -1;                     // the track's row index (ArrangementView::rows())
  uint32_t index = 0;                   // its index in doc::Track::takes
  doc::LaneId lane;
  const doc::TakeLane* take = nullptr;  // valid while ArrangementView::shown() is the snapshot it came from
  int32_t y = 0;
  int32_t h = 0;                        // device px (the bottom pixel row is the separator)
};

// A track header (display only in T3.8: colour, name, group indent and fold). T3.10 fills mixerSection().
class TrackHeader : public ui::Control {
public:
  TrackHeader(std::string name, ArrangementView& view);
  ~TrackHeader() override;
  // Rebinds to a row (the view reuses headers by row index when rows change).
  void bind(const ArrangementRow& row, std::span<const ArrangementRow> rows);
  doc::TrackId trackId() const noexcept { return id_; }
  const doc::Track* track() const noexcept { return track_; }
  // T3.10's controls go here: a Row host covering the header right of the group stripes, full height (RT.4: the
  // mixer lays out the name column under the title and the side column, ArrangementView::setHeaderSideWidth wide,
  // at the right edge; side width 0 = hidden). Not hittable itself: the title bar and fold triangle under it stay
  // reachable.
  ui::Widget& mixerSection() const noexcept { return *mixer_; }
  // T3.10 / T3.14: a Stack host in the name column's third line (RT.4; lines 0 and 1 are the title and volume /
  // pan; kChipWidth wide, kChipHeight high), for the tuning chip; hidden while the row is too low for it or while
  // the automation-mode parameter chooser takes that line.
  ui::Widget& chipSection() const noexcept { return *chip_; }
  // The fold toggle (groups only; hidden otherwise).
  ui::Control& foldButton() const noexcept { return *fold_; }
  // T3.15: the automation-mode parameter chooser (under the title, shown in automation mode when the row is tall
  // enough) and the lanes toggle (at the title's right end; shown in automation mode or while the lanes are shown).
  ui::Control& paramChooser() const noexcept { return *chooser_; }
  ui::Control& lanesToggle() const noexcept { return *lanesToggle_; }
  // Device-px rect of the title bar (name + fold), for tests and T3.10, and its fill (the track colour, grey when
  // the track is deactivated).
  ui::IRect titleRect() const noexcept;
  ui::Rgba titleColour() const noexcept;

  // Ctrl+R: the title becomes a text field (all selected); Enter / focus loss commits (one undo step), Esc cancels.
  void beginRename();
  bool renaming() const noexcept { return rename_ != nullptr; }
  // Repaints when the track's selected state changed (BR25.B: common/selected_track.h).
  void syncSelected();
  ui::TextEdit* renameField() const noexcept { return rename_; }

  void arrange(ui::LayoutPass& pass) override;
  void paint(ui::PaintContext& ctx) override;
  void paintOver(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onCaptureLost() override;
  void onInteractionCancelled() override { onCaptureLost(); }
  void onFrame(double now) override;
  // FZ.3: a frozen track's render as the header shows it (ViewContext::freezeStatus). frozen(): the document's flag.
  // AF.5: the icon (common/render_mark.h) draws it, and that of a track that sleeps by itself, at one place of the title
  // bar: left of where the lanes toggle comes.
  bool frozen() const noexcept { return frozen_; }
  const FreezeView& freezeShown() const noexcept { return freeze_; }
  ui::IRect freezeBadgeRect() const noexcept;  // empty: not frozen
  ui::IRect renderMarkRect() const noexcept;   // the icon's place, whether it shows or not (empty: no room)
  std::string_view tooltip() const override;
  // T4.16a: ResizeNS over the bottom edge (the height drag) and while resizing; else the arrow (a click selects).
  ui::Cursor cursorAt(ui::Vec2 pos) const override;
  // Whether a press at pos (device px) grabs the bottom edge that resizes the row (kResizeGrab).
  bool onResizeEdge(ui::Vec2 pos) const noexcept;

private:
  void endRename(bool commit);
  ArrangementView& view_;
  ui::TextEdit* rename_ = nullptr;
  bool renameDone_ = false;  // the field is removed at the next frame (not from inside its own callback)
  bool resizing_ = false;
  ui::Vec2 dragPos_{};       // BR23.A: a track's drag: the pointer, and when the view last scrolled for it (0: not yet)
  double dragScrolled_ = 0.0;
  float resizeStartY_ = 0.0f;
  float resizeStartH_ = 0.0f;  // logical px
  doc::TrackId id_;
  const doc::Track* track_ = nullptr;
  std::string name_;
  uint32_t colour_ = 0;
  bool active_ = true;
  bool selected_ = false;
  bool alone_ = false;  // BR25.B: the track itself, not clips or a time in it
  bool group_ = false;
  bool folded_ = false;
  uint16_t depth_ = 0;
  std::vector<uint32_t> ancestorColours_;  // outermost first (group stripes)
  ui::Control* fold_ = nullptr;
  ui::Widget* mixer_ = nullptr;
  ui::Widget* chip_ = nullptr;
  ui::Control* chooser_ = nullptr;      // T3.15
  ui::Control* lanesToggle_ = nullptr;  // T3.15
  bool bottomRow_ = false;
  bool chooserWanted_ = false;          // automation mode: the chooser is laid out when the row has room
  bool frozen_ = false;                 // FZ.3
  FreezeView freeze_;
  ui::Widget* mark_ = nullptr;          // AF.5: a RenderMark
  ui::Widget* reason_ = nullptr;        // ... and a RenderReason, under it
};

class ArrangementView : public ui::Widget {
public:
  explicit ArrangementView(ViewContext& ctx);
  ~ArrangementView() override;
  ViewContext& context() const noexcept { return ctx_; }
  // The snapshot rows() and the headers refer to (the document's current one after every change).
  const doc::Snapshot& shown() const noexcept;

  // ---- horizontal axis -------------------------------------------------------------------------------------
  // TL.1 (SPEC §15 2026-11-08): the visible time range is the context's (ViewContext::timeWindow, shared with the
  // project patch view's band lanes); this view maps it onto its lanes' width — pxPerTick = lanes width / span. While
  // the arrangement is shown a change of its lanes' width keeps the zoom (the span follows); hidden, it follows the span.
  double pxPerTick() const noexcept { return pxPerTick_; }    // logical px per tick
  double originTick() const noexcept { return ctx_.timeWindow().start; }  // tick at the left edge of the lanes
  // Sets both (zoom clamped to the limits, origin ≥ 0) and repaints what depends on them (the shared window: the project
  // patch view's lanes follow).
  void setTimeView(double originTick, double pxPerTick);
  // Zooms by `factor` (> 1 = in) keeping the tick under device x `anchorX` where it is.
  void zoomAt(float anchorX, double factor);
  // Scrolls by device px (positive = later).
  void scrollByPx(double devicePx);
  // CB.2 (user 2026-12-09: "clicking the mouse button should let you drag the view around like you can in circuit
  // view"): a MIDDLE-button drag pans the view, as it pans the circuit canvas — in time and through the tracks, 1:1
  // under the pointer, no inertia; over clips, lanes, automation and the ruler alike, nothing selected or edited.
  // BR.AJ: through the tree's pan (ui::Widget::panBegin: a middle press the lanes and the ruler leave to it), which
  // captures the pointer (the drag goes on outside the view) and shows the pan cursor. The view is where the press had
  // it + the pointer's way since (so after running into an end — tick 0, the last track — it comes back with the
  // pointer, not ahead of it); a scroll or zoom meanwhile (the wheel) starts that over from where it put the view.
  bool panBegin(ui::Vec2 pos) override;
  void panBy(ui::Vec2 delta) override;
  void panEnd() override { panOn_ = false; }
  bool panning() const noexcept { return panOn_; }
  // Device x of a tick / tick at a device x (lanes and ruler share the axis).
  float xOfTick(double tick) const noexcept;
  double tickAtX(float deviceX) const noexcept;
  // Device px per tick at the current UI scale.
  double devicePxPerTick() const noexcept;
  // The visible lanes area (device px): left of the headers, below the ruler.
  ui::IRect lanesViewport() const noexcept;
  // [first, last) tick visible in the lanes.
  TickRange visibleTicks() const noexcept;
  // The end of the arrangement's content (last clip end, loop end, last locator), at least 8 bars.
  Ticks songEnd() const noexcept;

  // ---- vertical ----------------------------------------------------------------------------------------------
  int32_t scrollY() const noexcept;
  void scrollToY(int32_t devicePx);
  // A drag at `pos` near the top or bottom edge of the tracks scrolls them (ui::ScrollView::autoScrollDrag's zone and
  // speed); dt 0: only whether it would.
  bool scrollTracksForDrag(ui::Vec2 pos, double dt);
  // Keep a tick / a row in view (arrow-key navigation, T3.x-fix-look): scrolls only when it is outside the view.
  void revealTick(Ticks t);
  void revealRow(int32_t row);

  // ---- Z / X, zoom in / out ----------------------------------------------------------------------------------
  // T3.9 sets the time selection; Z zooms to it (with no selection Z fits the whole arrangement).
  void setTimeSelection(std::optional<TickRange> r);
  const std::optional<TickRange>& timeSelection() const noexcept { return timeSelection_; }
  void zoomToSelection();  // Z: pushes the current view for X
  bool zoomBack();         // X: the view before the last Z (false when there is none)
  void zoomIn();           // = : ×2 around the selection / the play start, else the centre
  void zoomOut();          // - : ×½ around the same
  float keyZoomX() const noexcept;  // BR22.H: what the zoom keys hold in place (device px)

  // ---- follow ------------------------------------------------------------------------------------------------
  // While playing with follow on, the view pages so the playhead stays visible (Live's Follow, Ctrl+Shift+F). The
  // switch is the context's (ViewContext::follow: every timeline view obeys it). BR.E: the user's view wins — it pages
  // only when the playhead leaves a view it was in (or playback just started), never while a pointer gesture in the
  // view runs (a ruler zoom drag), and not after the user zoomed or scrolled away from the playhead: following resumes
  // once the playhead is in the user's view again (as the piano roll's and the project patch view's follow).
  bool follow() const noexcept { return ctx_.follow(); }
  void setFollow(bool on);

  // ---- rows and headers --------------------------------------------------------------------------------------
  std::span<const ArrangementRow> rows() const noexcept;
  // The return tracks and the master, pinned below the scrolling rows (their y is from the top of that area).
  std::span<const ArrangementRow> bottomRows() const noexcept;
  // Device rect of the pinned area (lanes and headers), window coordinates; empty when it has no rows.
  ui::IRect bottomRect() const noexcept;
  // Row index at a device y (in window coordinates), −1 outside the rows.
  int32_t rowAt(float deviceY) const noexcept;
  // Device rect of a row's lane (window coordinates; may lie outside the visible viewport).
  ui::IRect rowLaneRect(int32_t row) const noexcept;
  TrackHeader* header(doc::TrackId id) const noexcept;
  // Folds/unfolds a group (ViewState, not undoable; Q26).
  void toggleFold(doc::TrackId id);
  // A row's height in logical px (ViewState, not undoable; Q26), clamped to [rowHeights().least, kMaxTrackHeight].
  void setTrackHeight(doc::TrackId id, float logicalPx);
  float trackHeight(doc::TrackId id) const noexcept;
  // BR22.A: the send boxes in a track's header (one per return but itself; 0: the master, or no mixer section), and a
  // row's default and least height: with sends, their lines on top of kTrackHeight / kReturnTrackHeight, and never so low
  // that they are hidden (title, volume / pan, sends).
  size_t sendCount(doc::TrackId id) const noexcept;
  bool isReturn(doc::TrackId id) const noexcept;
  struct RowHeights {
    float normal, least;
  };
  RowHeights rowHeights(const doc::Project& p, const doc::Track& t) const noexcept;
  // T3.10: header width and the width of each header's mixer side column (logical px; RT.4: the title bar ends
  // there, 0 = no mixer section), and a hook run whenever a header is bound to a track (create or update its
  // controls there).
  float headerWidth() const noexcept { return headerWidth_; }
  void setHeaderSideWidth(float logicalPx);
  float headerSideWidth() const noexcept { return sideWidth_; }
  using HeaderDecorator = std::function<void(TrackHeader&, const ArrangementRow&)>;
  void setHeaderDecorator(HeaderDecorator d);
  // T3.9: drawn by the lanes after the clips and before the playhead (selection, drag ghosts). Device px, inside
  // the lanes' clip.
  std::function<void(ui::PaintContext&)> onPaintOverlay;

  // ---- editing (T3.9) ----------------------------------------------------------------------------------------
  struct Selection {
    std::vector<doc::ClipRef> clips;   // selected clips; the first is the one shown in the clip view
    std::vector<doc::TrackId> tracks;  // selected tracks (row order): the clips' tracks or the rows a range covers
    std::optional<TickRange> time;     // the time selection; start == end is the insert marker
    bool range = false;                // made by a drag over time (or Shift-extended): edits act on the time range
                                       // of `tracks`, not on whole clips
    // BR17.C: the insert marker INSIDE a whole-clip selection: a click in a clip's body selects the clip (time = its
    // span) and leaves the marker where it was clicked — a paste, a split (Ctrl+E) and the arrow keys start there.
    std::optional<Ticks> insert;
    bool empty() const noexcept { return clips.empty() && tracks.empty() && !time; }
  };
  const Selection& selection() const noexcept;
  // Replaces the selection (repaints what changed; with showInClipView the first clip goes to the clip view).
  void setSelection(Selection s, bool showInClipView = false);
  // Whole clips: time = their span, tracks = theirs.
  void selectClips(std::span<const doc::ClipRef> clips, bool showInClipView = true);
  void clearSelection();
  bool clipSelected(doc::ClipId id) const noexcept;
  bool dragging() const noexcept;  // a clip move / copy / resize or a range drag is in progress
  // The edits behind the actions (each = one undo step; false when there was nothing to do or it failed, the
  // reason then in the status line).
  bool deleteSelection();
  bool copySelection();
  bool cutSelection();
  bool paste();
  bool duplicateSelection();
  bool splitSelection();
  bool consolidateSelection();
  bool insertMidiClip();
  bool insertTime();
  bool duplicateTime();
  bool deleteTime();
  bool loopSelection();
  bool toggleActive();
  void selectAll();
  // ---- tracks (T3.10; each = one undo step, false when nothing happened, the reason in the status line) --------
  // Selects a track (a header click: Shift all from the one clicked before to it, Ctrl toggles; arrangement::Editor::selectTrack).
  // BR22.C: `takeFocus` false: another view follows its own selection here and keeps the keyboard.
  void selectTrack(doc::TrackId id, ui::Mods mods = 0, bool takeFocus = true);
  // Ctrl+Shift+T (Midi) / Ctrl+Alt+T (Return): after the last selected track (returns: after the last selected return),
  // else at the end; the new track is selected and gets the next palette colour.
  bool newTrack(doc::TrackKind kind);
  bool groupSelection();    // Ctrl+G
  bool ungroupSelection();  // Ctrl+Shift+G
  bool deleteTracks();      // the selected tracks (Delete after a header click, the track menu)
  bool renameSelection();   // Ctrl+R: the first selected track's title becomes a text field
  bool setTracksColour(doc::Colour c);  // the selected tracks
  // Right-click on a header: Rename, Insert MIDI / Return Track, Group, Ungroup, Colour…, Delete.
  ui::Menu* openTrackMenu(doc::TrackId id, ui::Vec2 at);
  // The track colour palette (Live's clip / track colours, theme clipPalette) for the selected tracks.
  ui::Widget* openColourPicker(ui::Vec2 at);
  bool hasClipboard() const noexcept;
  // The right-click menu (edit commands, then the grid: Adaptive / Fixed / tuplets / Snap / Off) at device `at`.
  ui::Menu* openContextMenu(ui::Vec2 at);
  // SW.U4: the context-menu key (Menu, Shift+F10) right-clicks the first selected clip, else the first selected track's
  // title, else the lanes (ui::Widget::contextMenuPoint).
  std::optional<ui::Vec2> contextMenuPoint() const override;
  // Device rect of a clip's lane box in window coordinates (empty when its track is not a row).
  ui::IRect clipRect(const doc::ClipRef& clip) const noexcept;
  // T5.6: an audio clip's handles (fade-in, fade-out, gain) as drawn and hit-tested, device px (empty: the clip is not
  // an audio clip on a row, or too small for handles). ClipHover::zone is 3 / 4 / 5 over them.
  enum class AudioHandle : uint8_t { FadeIn, FadeOut, Gain };
  ui::Rect audioHandleRect(const doc::ClipRef& clip, AudioHandle which) const noexcept;
  // SX.3 (tests): the factor an audio clip on a row draws its waveform with at (fractional) tick t — the clip gain times
  // its fades and crossfades, the clip player's law — and the source frame drawn there (its warp markers' law), NaN
  // when it is not an audio clip on a row or t is outside it.
  double audioEnvelopeAt(const doc::ClipRef& clip, double t) const;
  double audioDrawnFrameAt(const doc::ClipRef& clip, double t) const;
  // SX.6: the clip popup (pq/views/audio_clip/clip_menu.h): open while the selection is exactly one audio clip, around
  // it, centred on where it was pressed; it follows the clip, hides while a drag runs and while the clip is out of view,
  // and is modeless (presses beside it and keys reach the arrangement). It shows on the surface the clip was last
  // pressed on — these lanes or the circuit view's band lanes (TX.lane-edit) — else on whichever of them shows the clip.
  // Esc dismisses it until the selected clips change (dismissClipPopup: false when it was not shown), Ctrl+Space
  // (arrangement.clipMenu) toggles it. clipMenu: the open popup (hidden or shown), else nullptr; clipPopupShown: open and
  // shown; syncClipPopup: a surface's geometry moved outside a layout (the circuit view panned / zoomed).
  ui::RadialMenu* clipMenu() const noexcept;
  bool clipPopupShown() const noexcept;
  bool dismissClipPopup();
  void syncClipPopup();
  // TF.1: Ctrl+Q with MIDI clips selected: the transform menu (pq/views/transform_menu.h) over every note of the selected
  // note clips, centred on `at` (device px; nullopt: the pointer), its popover hugging the clips; Ctrl+Shift+Q the last
  // transform again. nullptr / false: no note clip selected.
  ui::RadialMenu* openTransform(std::optional<ui::Vec2> at = std::nullopt);
  bool repeatTransform();
  // SX.6: a ruler loop / locator drag runs (the clip popup hides meanwhile).
  bool rulerEditing() const noexcept;
  // T4.16b: the clip part highlighted under the pointer (the one a press would grab): zone −1 / +1 an edge, 0 the
  // title strip; an invalid clip when none.
  struct ClipHover {
    doc::ClipRef clip{};
    int zone = 0;
  };
  ClipHover clipHover() const noexcept;
  // Double-click on a clip: installArrangement sets this to show the detail view and focus the clip view.
  std::function<void()> onOpenClip;

  // ---- grooves (GU2.1, src/arrangement/groove_strip.h) --------------------------------------------------------
  // A groove is applied to the selection (tracks x time range) in the GROOVE WINDOW: G, the control bar's Groove button or
  // the ruler's chip open it. Where a groove plays, its rows carry a thin coloured line and a label (the ruler, when every
  // track plays it alike); a click on one opens the window on it. View > Groove Curves on Tracks (GR.14's groove mode)
  // overlays each row's groove with draggable nodes.
  arrangement::GrooveStrip& grooveStrip() const noexcept { return *groove_; }
  arrangement::GrooveOverlay& grooveOverlay() const noexcept { return *grooveOverlay_; }
  bool grooveStripOpen() const noexcept;  // the window is open
  bool grooveMode() const noexcept;       // the groove lines on the rows: the window is open, or they are kept visible
  void setGrooveMode(bool on);            // keeps them visible without the window; on turns automation mode off
  // The curves on the rows: device position of a node of `track`'s section, in the cycle starting at cycleStart.
  ui::Vec2 grooveRowNodePos(doc::TrackId track, Ticks cycleStart, int node) const;
  // Device rects (empty: not shown): the ruler's chip, and the ruler's line of the section starting at `start`.
  ui::Rect grooveChipRect() const;
  ui::Rect grooveBracketRect(Ticks start) const;
  // Device position of a node of the window's curve, in the cycle starting `cycle` ticks into the pattern.
  ui::Vec2 grooveNodePos(Ticks cycle, int node) const;

  // ---- automation (T3.15, pq/views/arrangement/automation.h) ---------------------------------------------------
  ArrangementAutomation& automation() const noexcept { return *automation_; }
  // The automation lanes shown under the rows (y from the top of the track content, as rows()).
  std::span<const AutomationLaneRow> laneRows() const noexcept;
  // Device rect of a lane (window coordinates; may lie outside the visible viewport), and of a pinned row's lane.
  ui::IRect laneRect(size_t laneIndex) const noexcept;
  ui::IRect pinnedRowRect(size_t bottomRow) const noexcept;
  // Rows, lanes and headers are laid out again (lanes shown / hidden, a lane resized).
  // TX.lane-edit: the other surfaces (the lane windows) repaint too (automation mode, a chosen parameter).
  void rowsChanged();

  // ---- take lanes and comping (T6.10) -------------------------------------------------------------------------
  std::span<const TakeLaneRow> takeRows() const noexcept;
  // Device rect of a take lane (window coordinates; may lie outside the visible viewport); the take lane at a device y
  // (window coordinates; −1: none).
  ui::IRect takeRect(size_t takeIndex) const noexcept;
  int32_t takeAt(float deviceY) const noexcept;
  // Whether a track's take lanes are hidden (its fold triangle; view state).
  bool takesFolded(doc::TrackId id) const noexcept;
  // The comp selection: the region last comped (or swapped in) from `lane` on `track`; Up / Down move it between takes.
  struct CompSelection {
    doc::TrackId track;
    doc::LaneId lane;
    TickRange range{};
  };
  const std::optional<CompSelection>& compSelection() const noexcept;
  // Each one undo step (false: nothing happened, the reason in the status line). comp: ops::compRegion of [t0, t1) from
  // `lane`, which becomes the comp selection; stepComp: the selection's range from the take above (−1) / below (+1)
  // that has something there; auditionTake: plays `lane` instead of the main lane (the auditioned lane again, or an
  // invalid id: the main lane); deleteTake: removes the lane.
  bool comp(doc::TrackId track, doc::LaneId lane, Ticks t0, Ticks t1);
  bool stepComp(int32_t dir);
  bool auditionTake(doc::TrackId track, doc::LaneId lane);
  bool deleteTake(doc::TrackId track, doc::LaneId lane);
  const std::vector<arrangement::TakeHeader*>& takeHeaderWidgets() const noexcept { return takeHeaders_; }
  arrangement::Comper& comper() const noexcept { return *comper_; }

  // ---- transport ---------------------------------------------------------------------------------------------
  // The playhead tick last read from the port while playing (nullopt when stopped).
  const std::optional<Ticks>& playhead() const noexcept { return playhead_; }
  // BR.J (bug 2026-11-27_18-05-14): stopped, the line stays where the transport is — where playback stopped or a click
  // placed it (as the roll's, bug-paused-playhead); nullopt while playing (playhead() then).
  const std::optional<Ticks>& stoppedLine() const noexcept { return stoppedAt_; }
  // T6.7: the running recording session as the lanes draw it (TransportPort::recordingOverlay, read with the playhead
  // while recording; its regions on the recorded tracks' rows, without touching the document).
  const RecordingOverlay& recording() const noexcept { return recording_; }
  // BR.Z: stopped with the overlay still active (the session ends once the engine took the stop): the view reads the
  // port again this often until it is not.
  static constexpr double kRecordingEndPoll = 1.0 / 30.0;
  // Locates (the ruler click): start marker + port.locate, `tick` snapped when the grid snaps.
  void locateAt(Ticks tick, bool snapToGrid = true);

  // ---- diagnostics (tests, benchmarks) -------------------------------------------------------------------------
  struct Stats {
    uint64_t rowRebuilds = 0;
    uint64_t rowRepoints = 0;        // SW.6: clip-content changes that kept the rows (repointed, no rebuild)
    uint64_t previewBuilds = 0;      // note previews built (cache misses)
    uint32_t rowsPainted = 0;        // last lanes paint
    uint32_t clipsPainted = 0;
    uint32_t noteRectsEmitted = 0;
    // bug-curve-render: the vertices of the moving notes' strokes drawn directly (last lanes paint) and rasterised into
    // preview tiles (total).
    uint32_t pathVertices = 0;
    uint64_t tilePathVertices = 0;
    uint64_t playheadReads = 0;      // TransportPort::playhead() calls made by the view
    uint32_t previewsDeferred = 0;   // last lanes paint: clips drawn without a preview (build budget / zooming)
    uint64_t previewsEvicted = 0;
    // T3.8-fix1, last lanes paint: clips drawn from their exact tile (and their notes), from a stale tile (stretched),
    // and clips that wanted a tile it did not have yet. Totals: tiles rasterised, and tiles that found no room.
    uint32_t tilesDrawn = 0;
    uint32_t tileNotes = 0;
    uint32_t tilesStale = 0;
    uint32_t tilesMissing = 0;
    uint64_t tilesBuilt = 0;
    uint64_t tileFailures = 0;
    // T5.6, last lanes paint: audio clips whose waveform was drawn directly (no tile) and the columns they drew.
    uint32_t wavesDirect = 0;
    uint32_t waveColumns = 0;
    // WF.1, last lanes paint: of those, the ones drawn from the samples (below the overview's resolution), the ones
    // drawn as the band-limited curve, the ones still drawn from the stretched overview (their samples loading), and
    // the sample dots drawn.
    uint32_t waveSampleDraws = 0;
    uint32_t waveCurveDraws = 0;
    uint32_t waveApprox = 0;
    uint32_t waveDots = 0;
    // T6.10, last lanes paint: take lanes and take clips drawn, and the wall time of the last LaneCanvas::paint (ms).
    uint32_t takeRowsPainted = 0;
    uint32_t takeClipsPainted = 0;
    double lanesPaintMs = 0.0;
  };
  const Stats& stats() const noexcept;
  size_t previewCacheSize() const noexcept;
  // True from a zoom change until kZoomSettleSeconds after the last one (dense clips skip their previews).
  bool zooming() const noexcept { return zooming_; }
  void dropPreviews();  // empties the preview cache (benchmarks, tests)
  size_t previewCacheNotes() const noexcept;
  void setPreviewCacheLimit(size_t notes);  // default kPreviewCacheNotes (tests)

  // ---- widget ------------------------------------------------------------------------------------------------
  void arrange(ui::LayoutPass& pass) override;
  void paint(ui::PaintContext& ctx) override;
  void onTimer(uint32_t id) override;
  void onFrame(double now) override;
  void onFocusChanged(bool focused) override;
  bool onKey(const ui::KeyEvent& e) override;
  bool onKeyAtPointer(const ui::KeyEvent& e) override;  // BR22.A: Tab
  // SP.1: Tab (with the arrangement focused, no text field) opens the sample picker (pq/views/browser/sample_picker.h)
  // at the pointer; this opens it at device point `at`: over a track's lane a placement lands on that track at the
  // snapped time of `at` (as a file dropped there), elsewhere on the selected track at the insert marker. The clips it
  // places are selected. Null without an overlay layer.
  SamplePicker* openSamplePicker(ui::Vec2 at, bool atPointer = true);  // (BR.X: false: never a lane spot)

  // Internal (the view's own widgets).
  arrangement::Model& model() const noexcept { return *model_; }
  arrangement::Editor& editor() const noexcept { return *editor_; }
  arrangement::LaneCanvas& lanes() const noexcept { return *lanes_; }
  arrangement::FileDrop& fileDrop() const noexcept { return *fileDrop_; }  // T5.7
  // TX.lane-edit: the surfaces the editor and the automation edit on (the lanes, and the project patch view's lane
  // windows registered there; src/arrangement/edit_surface.h).
  arrangement::Surfaces& surfaces() const noexcept { return *surfaces_; }
  // T5.7: the plan of the files hovering over the lanes (empty: none) and whether a drag hovers (tests).
  const SampleDropPlan& dropPlan() const noexcept;
  bool dropHovering() const noexcept;
  ui::ScrollView& trackScroll() const noexcept { return *scroll_; }
  void markAxisDirty();  // the horizontal axis changed: ruler, overview and lanes repaint
  void syncHeaderSelection();  // the selected tracks changed: their headers' tint
  const std::vector<TrackHeader*>& headerWidgets() const noexcept { return headers_; }

  // CI.1: a widget under a track's row (below its take and automation lanes: ArrangementRow::lanesH holds it), across the
  // lanes and the header column, `height` logical px tall; it scrolls with the rows. One per track; hidden while its
  // track has no row (a folded group around it). setRowPanel replaces the track's; takeRowPanel removes it.
  struct RowPanel {
    doc::TrackId track;
    float height = 0.0f;
    ui::Widget* widget = nullptr;
    int32_t y = 0, h = 0;  // device px, as ArrangementRow::y (rebuildRows)
  };
  ui::Widget& setRowPanel(doc::TrackId track, std::unique_ptr<ui::Widget> w, float height);
  std::unique_ptr<ui::Widget> takeRowPanel(doc::TrackId track);
  void setRowPanelHeight(doc::TrackId track, float height);
  const RowPanel* rowPanel(doc::TrackId track) const noexcept;
  const std::vector<RowPanel>& rowPanels() const noexcept { return rowPanels_; }
  const std::vector<arrangement::LaneHeader*>& laneHeaderWidgets() const noexcept { return laneHeaders_; }
  ui::Widget* reenableButton() const noexcept;

private:
  void onDocument(const doc::StoreEvent& e);
  void onViewChange(uint32_t bits);
  // TL.1: the shared time window → this view's axis (pxPerTick_ from the lanes' width; pinnedPpt_ when this view set it).
  void applyTimeWindow();
  double axisLogicalWidth() const noexcept;
  void rebuildRows(bool lanesUnchanged = false);
  void syncHeaders();
  // `changed`: receives the indices of the rows whose node is another one.
  void rebindTrackNodes(std::vector<size_t>* changed = nullptr);  // a mixer Param change: new track nodes, same rows (T3.x-fix-paint)
  bool repointClipRows(const doc::Project& before);   // SW.6: a clip-content change: new track nodes, same rows; false when the shape moved
  void refreshTransport();
  void schedulePlayhead(double jumpsIn);
  void readPlayhead();
  void damagePlayheadColumn(Ticks t);
  void reportResolvedGrid();
  void registerActions();
  void pushZoom();

  ViewContext& ctx_;
  std::unique_ptr<arrangement::Model> model_;
  uint64_t samplesRewritten_ = 0;  // ViewContext::samplesRewritten as the model's audio layouts have it
  std::unique_ptr<arrangement::ArrangementSurface> ownSurface_;  // TX.lane-edit
  std::unique_ptr<arrangement::Surfaces> surfaces_;
  std::unique_ptr<arrangement::Editor> editor_;
  std::unique_ptr<ArrangementAutomation> automation_;
  std::unique_ptr<arrangement::FileDrop> fileDrop_;  // T5.7
  std::shared_ptr<char> pickerLife_ = std::make_shared<char>();  // SP.1: the picker's callback outlives nothing
  std::shared_ptr<char> transformLife_ = std::make_shared<char>();  // TF.1: the transform menu's host outlives nothing
  ViewContext::Subscription docSub_, viewSub_;
  arrangement::Overview* overview_ = nullptr;
  arrangement::Ruler* ruler_ = nullptr;
  arrangement::TimeRuler* timeRuler_ = nullptr;
  ui::Widget* timeCorner_ = nullptr;
  ui::ScrollView* scroll_ = nullptr;
  arrangement::TrackStack* stack_ = nullptr;
  arrangement::LaneCanvas* lanes_ = nullptr;
  ui::Widget* rulerCorner_ = nullptr;
  ui::Widget* overviewCorner_ = nullptr;
  std::vector<TrackHeader*> headers_;
  std::vector<TrackHeader*> bottomHeaders_;
  std::vector<arrangement::LaneHeader*> laneHeaders_;  // T3.15: one per laneRows() entry
  std::vector<arrangement::TakeHeader*> takeHeaders_;  // T6.10: one per takeRows() entry
  std::vector<RowPanel> rowPanels_;                    // CI.1
  std::unique_ptr<arrangement::Comper> comper_;        // T6.10
  std::unique_ptr<arrangement::GrooveStrip> groove_;   // GR.8
  std::unique_ptr<arrangement::GrooveOverlay> grooveOverlay_;  // GR.14
  ui::Widget* vscroll_ = nullptr;
  arrangement::ReenableButton* reenable_ = nullptr;     // T3.15: above the headers, shown while automation is overridden
  arrangement::BottomTracks* bottom_ = nullptr;
  HeaderDecorator decorator_;

  double appliedStart_ = 0.0;  // TL.1: the window's start the axis was last drawn at (change detection only)
  double pxPerTick_ = arrangement_metrics::kDefaultPxPerTick;
  bool panOn_ = false;  // CB.2: the view as the pan found it, the pointer's way since, and what the pan last set
  ui::Vec2 panWay_{0, 0};
  double panOrigin_ = 0.0, panSetOrigin_ = 0.0;
  int32_t panScrollY_ = 0, panSetScrollY_ = 0;
  int32_t axisW_ = 0;          // TL.1: the lanes' width (device px) at the last layout that gave them one
  float axisScale_ = 1.0f;
  std::optional<double> pinnedPpt_;
  float headerWidth_ = arrangement_metrics::kHeaderWidth;
  float sideWidth_ = arrangement_metrics::kHeaderSideWidth;
  float rowsScale_ = 0.0f;  // UI scale the rows' device px were computed at
  std::optional<TickRange> timeSelection_;
  struct SavedView {
    double origin, pxPerTick;
  };
  std::vector<SavedView> zoomStack_;
  std::optional<Ticks> playhead_;
  std::optional<Ticks> stoppedAt_;  // BR.J
  uint32_t playheadTimer_ = 0;
  // BR.E follow: playback just started (a page may bring the playhead into view); a page held back by a gesture (it
  // comes when the gesture ends, unless the user changed the view meanwhile); the view change being follow's own.
  bool followStart_ = false;
  bool followHeld_ = false;
  bool followPaging_ = false;
  bool gestureInView() const noexcept;  // the pointer is captured by this view or a widget in it
  RecordingOverlay recording_;  // T6.7
  void readRecording();         // T6.7: the overlay, damaging the rows whose regions changed
  bool zooming_ = false;
  uint32_t settleTimer_ = 0;
  uint32_t freezeTimer_ = 0;  // FZ.3: 10 Hz ViewContext::pollFreeze while a frozen track's render is not final
  void scheduleFreezePoll(double delay);
};

// Installs the arrangement into ShellSlot::TrackArea (called from installDefaultContent), registers its actions and
// focuses it (the arrangement's key scope is active from the start, like Live's).
ArrangementView& installArrangement(Shell& shell);

}  // namespace pq::views
