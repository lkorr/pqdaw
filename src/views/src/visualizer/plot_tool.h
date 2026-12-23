#pragma once

// VS.3 – VS.5: what the pointer does in the Visualizer's spectrogram. PrintPane holds at most one PlotTool (setTool); without
// one a left click places the start marker. The highlight (VS.3), the EQ lines (VS.4) and the EQ brush (VS.5) are tools.
// UI thread.

#include <algorithm>
#include <functional>
#include <memory>

#include "lane_time.h"
#include "pq/dsp/source_analyzer.h"
#include "pq/ui/input.h"
#include "pq/ui/widget.h"

namespace pq::views::visualizer {

class RowGain;  // row_gain.h

// The picture's place and what it shows, device px ↔ song ticks and frequency (in PrintStore rows, dsp::sourceRowOf).
struct PlotMap {
  ui::IRect rect;             // the picture
  double tick0 = 0.0;         // at its left edge
  double ticksPerPx = 1.0;
  double row0 = 0.0, row1 = 1.0;  // at its lower and its upper edge
  float scale = 1.0f;         // device px per logical px
  LaneTime time;              // VS.15: a tool that works on lanes: its ticks are theirs

  double tickAt(float x) const noexcept { return time.lane(tick0 + (static_cast<double>(x) - rect.x) * ticksPerPx); }
  float xOf(double tick) const noexcept { return static_cast<float>(rect.x + (time.heard(tick) - tick0) / ticksPerPx); }
  double rowAt(float y) const noexcept {
    return row0 + (static_cast<double>(rect.y + rect.h) - static_cast<double>(y)) / std::max(1, rect.h) * (row1 - row0);
  }
  float yOf(double row) const noexcept { return static_cast<float>(rect.y + rect.h - (row - row0) / (row1 - row0) * rect.h); }
  float hzAt(float y) const noexcept { return dsp::sourceRowHz(static_cast<float>(rowAt(y))); }
  float yOfHz(float hz) const noexcept { return yOf(static_cast<double>(dsp::sourceRowOf(hz))); }
};

class PlotTool {
public:
  virtual ~PlotTool() = default;
  // The first look at every pointer event over the picture. True: taken. After a Down it took, every event up to the Up is its
  // own, wherever the pointer is. False: the pane does what it always does (left click: start marker; wheel: zoom, scroll).
  virtual bool pointer(const ui::PointerEvent& e, const PlotMap& map) = 0;
  // The pointer left the picture (no press held).
  virtual void leave() {}
  // Esc, the capture is lost, or the tool is taken away in the middle of a gesture: it ends without an edit.
  // True: there was something to cancel.
  virtual bool cancel() { return false; }
  virtual bool key(const ui::KeyEvent&) { return false; }
  // Over the picture, under the playhead and the start marker; clipped to map.rect.
  virtual void paint(ui::PaintContext& ctx, const PlotMap& map) = 0;
  virtual ui::Cursor cursorAt(ui::Vec2, const PlotMap&) const { return ui::Cursor::Arrow; }

  // VS.4: what is painted and not in the document yet, as a gain on the one source shown: the picture shows it at once.
  // Null: nothing. A changed one is another object (RowGain::differs says where; only those columns are drawn again).
  virtual std::shared_ptr<const RowGain> preview() const { return nullptr; }

  // Set by the pane: this part of the picture is to be drawn again (device px; empty: all of it).
  std::function<void(const ui::IRect&)> damage;
  // Set by the window: preview() is another one.
  std::function<void()> previewChanged;
};

}  // namespace pq::views::visualizer
