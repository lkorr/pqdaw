#pragma once

// GR.8 (docs/plans/GR.md "GR.8"): the arrangement's groove strip — the editor of a groove region
// (doc::GrooveRegion: a groove warping song ticks over a range, on one track / group or the whole song). A time
// selection shows a "Groove" chip in the ruler's marker row; clicking it adds a region over the selection (snapped to
// whole periods from its start; period a beat, divisions from the arrangement grid, nodes straight so nothing changes
// until the user warps it; ops::addGrooveRegion, one undo step) and opens the strip on it, directly under the ruler
// across the view: the shared editor (views/common/groove_editor.h) over the lanes' columns, the header chips (target,
// automation, period, divisions, amount, swing, delete, close) in the column above the track headers. Existing regions
// are brackets in the ruler (the song's, and those of the selected tracks; a click opens the strip on one) and a thin
// tint over their target's lane row. A node drag or a header value drag is one undo step (a store gesture: one
// SetGrooveRegions per frame at most, dispatchReplacing'd); Esc cancels a drag, then closes the strip.
//
// The strip edits ONE region, keyed by (target, range.start): every edit keeps the start, so the key holds; a target
// change moves the key with it. When the region leaves the document (undo, delete) the strip closes. UI thread only.

#include <cstdint>
#include <optional>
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

  // ---- the region edited ----
  bool open() const noexcept { return open_; }
  doc::TrackId target() const noexcept { return target_; }
  Ticks start() const noexcept { return start_; }
  // The open region in the current document (null: closed, or gone).
  const doc::GrooveRegion* region() const noexcept;
  bool isOpen(const doc::GrooveRegion& r) const noexcept { return open_ && r.target == target_ && r.range.start == start_; }
  // Opens the strip on an existing region (false: none there).
  bool openOn(doc::TrackId target, Ticks start);
  // The chip: a new region over the time selection (see the top), opened. False (the reason in the status line)
  // without a non-empty time selection or when the op refuses.
  bool createFromSelection();
  void close();

  // ---- what the chips choose from ----
  // A new region's target: the selected track when exactly one is selected, else the song.
  doc::TrackId defaultTarget() const;
  // The target chip's choices: the anchor track (the first selected track, else the region's target track), its
  // enclosing groups from the nearest out, then the song (an invalid id); the region's own target always among them.
  struct Choice {
    doc::TrackId id;
    std::string name;
  };
  std::vector<Choice> targetChoices() const;
  enum class Period : uint8_t { Beat, Bar, TwoBars };
  // From the signature at `at` (the region's start).
  Ticks periodTicks(Period p, Ticks at) const noexcept;
  std::optional<Period> periodChoice() const noexcept;  // the shown groove's period, if one of the choices
  // The groove shown: the gesture's latest proposal, else the region's (empty when closed).
  doc::Groove shown() const;
  int64_t divisions() const noexcept;  // nodes + 1 of the shown groove

  // ---- header edits (one undo step each; false: nothing changed, the reason in the status line) ----
  bool setTarget(doc::TrackId t);
  bool setAutomation(bool on);
  bool setPeriod(Period p);       // the same shape over the new period, the range re-snapped to its whole periods
  bool setDivisions(int64_t n);   // doc::grooveResample
  bool deleteRegion();            // and closes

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

  // Whether the ruler draws region `r` as a bracket: the song's, the selected tracks', the open one.
  bool inRuler(const doc::GrooveRegion& r) const;
  // A document change: the strip closes when its region is gone; the header and lane repaint.
  void afterDocumentChange();
  // The header's chips and the lane again (the selected tracks changed: the target choices).
  void refresh();

private:
  const doc::GrooveRegion* find(doc::TrackId target, Ticks start) const noexcept;
  // The edit replacing the open region by `r` (its target / range may differ).
  doc::ops::EditResult replaceWith(const doc::GrooveRegion& r) const;
  // Dispatches `e` as one undo step, the key moved to r's (restored on failure).
  bool commit(const doc::GrooveRegion& r, std::string_view what);
  void setOpen(bool on);
  int64_t gridDivisions(Ticks period, Ticks at) const noexcept;

  ArrangementView& view_;
  GrooveLane* lane_ = nullptr;
  GrooveHeader* header_ = nullptr;
  bool open_ = false;
  doc::TrackId target_;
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

// The strip's chips, in the column above the track headers (the roll's Groove lane header's look).
class GrooveHeader : public ui::Widget {
public:
  explicit GrooveHeader(GrooveStrip& strip);
  void refresh();
  void paint(ui::PaintContext& ctx) override;

private:
  GrooveStrip& s_;
  std::vector<doc::TrackId> targetIds_;  // the target dropdown's items
  ui::Dropdown* target_ = nullptr;
  ui::Toggle* automation_ = nullptr;
  ui::Dropdown* period_ = nullptr;
  ui::DragBox* divisions_ = nullptr;
  ui::DragBox* amount_ = nullptr;
  ui::Fader* swing_ = nullptr;
  ui::Button* delete_ = nullptr;
  ui::Button* close_ = nullptr;
};

}  // namespace pq::views::arrangement
