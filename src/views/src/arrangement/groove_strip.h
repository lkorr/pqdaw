#pragma once

// GR.8 / GR.12 (docs/plans/GR.md "GR.8", "GR.11", "Round 3"): the arrangement's groove strip, the editor of the
// tracks' groove lanes. Every track has ONE groove lane, straight by default; a doc::GrooveRegion is a SECTION of one
// track's lane (a groove warping song ticks over a range). A time selection shows a "Groove" chip in the ruler's
// marker row; clicking it adds sections over the selection (snapped to whole periods from its start; period a beat,
// divisions from the arrangement grid, nodes straight so nothing changes until the user warps it) and opens the strip
// on them. The SELECTION decides the tracks: the selected tracks (the header selection, or the rows a range drag
// covers); a selected group stands for itself and every track inside it. One section PER TRACK, identical grooves,
// all added in one undo step (ops::setGrooveSections). Without a track in the selection the chip refuses (the reason
// in the status line): there is no song-wide groove. Where the strip opens:
//   - one track: inline, directly ABOVE that track's row inside the scrolling track list (the rows below move down by
//     its height while it is open; a target hidden in a folded group: above the folded group's row);
//   - several tracks: under the ruler across the view; every row and header that is not a target is dimmed (a
//     translucent wash, TrackStack / BottomTracks paintOver).
// The strip: the shared editor (views/common/groove_editor.h) over the lanes' columns, the header chips (automation,
// period, divisions, amount, swing, delete, close; what it edits as a label) in the header column. Existing sections
// are brackets in the ruler (those of the selected tracks; a click opens the strip on that ONE section, inline above
// its track) and a thin tint over their track's lane row. A node drag or a header value drag is one undo step (a store
// gesture: one SetGrooveRegions per frame at most, writing every section of the set, dispatchReplacing'd); Esc cancels
// a drag, then closes the strip.
//
// The strip edits a SET of sections sharing one start, keyed by (track, range.start) for each of its targets: every
// edit writes the same groove / range / automation to all of them (one SetGrooveRegions), so they stay identical while
// open. There is no "track set" in the model: closed, they are ordinary independent per-track sections. A section of
// the set that leaves the document (undo) leaves the set; the strip closes with the last one. UI thread only.

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "../common/groove_editor.h"
#include "pq/core/time.h"
#include "pq/document/edit_ops.h"
#include "pq/document/groove.h"
#include "pq/document/model.h"
#include "pq/ui/controls.h"
#include "pq/ui/widget.h"

namespace pq::views {
class ArrangementView;
struct ArrangementRow;
}

namespace pq::views::arrangement {

inline constexpr float kGrooveStripHeight = 130.0f;  // as the piano roll's Groove lane (roll::kGrooveLaneHeight)
inline constexpr float kGrooveChipWidth = 46.0f;     // the ruler's "Groove" chip (logical px)
inline constexpr int64_t kMaxGrooveDivisions = 64;

class GrooveLane;
class GrooveHeader;

class GrooveStrip {
public:
  explicit GrooveStrip(ArrangementView& view);
  void attach(GrooveLane& lane, GrooveHeader& header);

  // ---- the regions edited ----
  bool open() const noexcept { return open_; }
  // The set's target tracks and their shared start; target() is the first (the set's template).
  std::span<const doc::TrackId> targets() const noexcept { return targets_; }
  doc::TrackId target() const noexcept { return targets_.empty() ? doc::TrackId{} : targets_.front(); }
  Ticks start() const noexcept { return start_; }
  // Open inline above a track's row (one target), not under the ruler. Fixed while open.
  bool inlined() const noexcept { return open_ && inline_; }
  // The first region of the set in the current document (null: closed, or gone): the one shown.
  const doc::GrooveRegion* region() const noexcept;
  bool isOpen(const doc::GrooveRegion& r) const noexcept;
  // Opens the strip on one existing region (false: none there).
  bool openOn(doc::TrackId target, Ticks start);
  // Opens it on the regions of `targets` starting at `start` (those that exist; false: none does).
  bool openOnSet(std::vector<doc::TrackId> targets, Ticks start);
  // The chip: new sections over the time selection for selectionTargets() (see the top), opened. False (the reason in
  // the status line) without a non-empty time selection, without a track in the selection, or when the op refuses.
  bool createFromSelection();
  void close();
  // New sections' targets: the selected tracks (in selection order), a group followed by every track inside it.
  // Empty: no track is selected.
  std::vector<doc::TrackId> selectionTargets() const;
  // What the strip edits, for its title: the track's name or "N tracks".
  std::string targetLabel() const;
  // GR.11: the rows are dimmed (open under the ruler), and whether row `i` of `rows` is not one of the targets.
  bool dimming() const noexcept;
  bool dimsRow(std::span<const ArrangementRow> rows, size_t i) const noexcept;
  bool dimsTrack(doc::TrackId id) const noexcept;  // a bottom row (return / master): not a target
  enum class Period : uint8_t { Beat, Bar, TwoBars };
  // From the signature at `at` (the region's start).
  Ticks periodTicks(Period p, Ticks at) const noexcept;
  std::optional<Period> periodChoice() const noexcept;  // the shown groove's period, if one of the choices
  // The groove shown: the gesture's latest proposal, else the region's (empty when closed).
  doc::Groove shown() const;
  int64_t divisions() const noexcept;  // nodes + 1 of the shown groove

  // ---- header edits (one undo step each, every region of the set; false: nothing changed, the reason in the status line) ----
  bool setAutomation(bool on);
  bool setPeriod(Period p);       // the same shape over the new period, the range re-snapped to its whole periods
  bool setDivisions(int64_t n);   // doc::grooveResample
  bool deleteRegion();            // every region of the set, and closes

  // ---- a groove gesture (a node drag, a header value drag): RollState's pattern ----
  // begin; any number of previews (the document follows once per frame at most: one SetGrooveRegions
  // dispatchReplacing'd inside one store gesture); end(true) = ONE undo step, end(false) restores the document.
  void beginGesture(std::string label);
  void preview(const doc::Groove& g);
  void flush();
  void endGesture(bool commit);
  bool gestureOpen() const noexcept { return gesture_.has_value(); }
  const doc::Groove& gestureBase() const noexcept;
  // Esc: a node drag dropped (true), else the strip closed (true when it was open).
  bool escape();

  // The editor the lane drives: groove, axis (the arrangement's song axis) and the region's whole cycles.
  groove::GrooveEditor editor;
  void syncEditor(float uiScale);

  // Whether the ruler draws section `r` as a bracket: the selected tracks', the open one.
  bool inRuler(const doc::GrooveRegion& r) const;
  // A document change: the strip closes when its region is gone; the header and lane repaint.
  void afterDocumentChange();
  // The header's chips and the lane again.
  void refresh();

private:
  const doc::GrooveRegion* find(doc::TrackId target, Ticks start) const noexcept;
  // The edit replacing every region of the set by `tmpl` on each target (its range may differ; one SetGrooveRegions).
  doc::ops::EditResult replaceWith(const doc::GrooveRegion& tmpl, std::string label) const;
  // Dispatches that as one undo step, the start moved to tmpl's (restored on failure).
  bool commit(const doc::GrooveRegion& tmpl, std::string_view what);
  void setOpen(bool on);
  int64_t gridDivisions(Ticks period, Ticks at) const noexcept;

  ArrangementView& view_;
  GrooveLane* lane_ = nullptr;
  GrooveHeader* header_ = nullptr;
  bool open_ = false;
  bool inline_ = false;
  std::vector<doc::TrackId> targets_;
  Ticks start_ = 0;
  struct Gesture {
    doc::Groove base;
    std::optional<doc::Groove> shown;
    std::optional<doc::Groove> pending;
    std::string label;
    bool open = false;  // the store gesture began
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
class GrooveHeader : public ui::Widget {
public:
  explicit GrooveHeader(GrooveStrip& strip);
  void refresh();
  void paint(ui::PaintContext& ctx) override;

private:
  GrooveStrip& s_;
  ui::Label* target_ = nullptr;  // what the strip edits
  ui::Toggle* automation_ = nullptr;
  ui::Dropdown* period_ = nullptr;
  ui::DragBox* divisions_ = nullptr;
  ui::DragBox* amount_ = nullptr;
  ui::Fader* swing_ = nullptr;
  ui::Button* delete_ = nullptr;
  ui::Button* close_ = nullptr;
};

}  // namespace pq::views::arrangement
