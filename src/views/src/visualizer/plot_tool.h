#pragma once

// VS.3 – VS.5: what the pointer does in the Visualizer's spectrogram. PrintPane holds at most one PlotTool (setTool); without
// one a left click places the start marker. The highlight (VS.3), the EQ lines (VS.4) and the EQ brush (VS.5) are tools.
// UI thread.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "lane_time.h"
#include "pq/dsp/source_analyzer.h"
#include "pq/ui/input.h"
#include "pq/ui/widget.h"
#include "pq/views/view_context.h"

namespace pq::views::visualizer {

class LandTime;  // land_time.h
class RowGain;   // row_gain.h

// The picture's place and what it shows, device px ↔ song ticks and frequency (in PrintStore rows, dsp::sourceRowOf).
struct PlotMap {
  ui::IRect rect;             // the picture
  double tick0 = 0.0;         // at its left edge
  double ticksPerPx = 1.0;
  double row0 = 0.0, row1 = 1.0;  // at its lower and its upper edge
  float scale = 1.0f;         // device px per logical px
  LaneTime time;              // VS.15: a tool that works on lanes: its ticks are theirs
  uint32_t run = 0;           // VS.23: another one: the song jumped under the pointer, which has not gone over what lies between
  const LandTime* land = nullptr;  // VS.23, PlotTool::runsOn(): where the song jumps in the picture. A tick of this map is
  double landBy = 0.0;             // … one of its box' + landBy
  // Where the song jumps in the picture, for a brush, whose ring may lie on both sides (PlotTool::leaps()): what is shown before the tick
  // `begins` and after `ends` (heard ones) is `before`, `after` ticks further on in the song than this map has it. `turn`: how often it jumped.
  double begins = -HUGE_VAL, ends = HUGE_VAL, before = 0.0, after = 0.0;
  int64_t turn = 0;

  double heardAt(float x) const noexcept { return tick0 + (static_cast<double>(x) - rect.x) * ticksPerPx; }

  double tickAt(float x) const noexcept { return time.lane(heardAt(x)); }
  float xOf(double tick) const noexcept { return static_cast<float>(rect.x + (time.heard(tick) - tick0) / ticksPerPx); }
  double rowAt(float y) const noexcept {
    return row0 + (static_cast<double>(rect.y + rect.h) - static_cast<double>(y)) / std::max(1, rect.h) * (row1 - row0);
  }
  float yOf(double row) const noexcept { return static_cast<float>(rect.y + rect.h - (row - row0) / (row1 - row0) * rect.h); }
  float hzAt(float y) const noexcept { return dsp::sourceRowHz(static_cast<float>(rowAt(y))); }
  float yOfHz(float hz) const noexcept { return yOf(static_cast<double>(dsp::sourceRowOf(hz))); }
};

// VS.23: where only the pointer's last place counts, a mouse that reports a thousand times a second does not have every report worked out:
// the first Move of a frame is passed on at once, of the others only the last, with the next frame or before whatever comes next.
class FrameMoves {
public:
  // True: it is kept. (Either way a frame has to come: frame().)
  bool keep(const ui::PointerEvent& e) {
    if (!std::exchange(had_, true)) return false;
    kept_ = e;
    return true;
  }
  std::optional<ui::PointerEvent> last() { return std::exchange(kept_, std::nullopt); }
  // A frame begins: the one that was kept, and then another frame has to come. Nothing: the next Move is a first one again.
  std::optional<ui::PointerEvent> frame() {
    std::optional<ui::PointerEvent> e = last();
    had_ = e.has_value();
    return e;
  }

private:
  bool had_ = false;
  std::optional<ui::PointerEvent> kept_;
};

// What is under the pointer, for a menu about it: the loudest track there.
struct PointedAt {
  std::optional<uint32_t> source;  // its print's number; none: nothing can be seen there,
  bool other = false;              // … or only what is of no track that is shown (kOtherName)
  double hz = 1000.0, tick = 0.0;  // … where its print has it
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
  // (VS.35: from what PrintPane::setEdges has, Arrow means that nothing of it is there.)
  virtual ui::Cursor cursorAt(ui::Vec2, const PlotMap&) const { return ui::Cursor::Arrow; }

  // VS.4: what is painted and not in the document yet, as a gain on the one source shown: the picture shows it at once.
  // Null: nothing. A changed one is another object (RowGain::differs says where; only those columns are drawn again).
  virtual std::shared_ptr<const RowGain> preview() const { return nullptr; }

  // VS.13: the turned picture (turn_view.h) hands a tool the same events, at the place of the picture that the pointer is over there.
  // Its lines, in this map's device px: they are laid over the land in paint()'s place. `under`: a dark edge around it.
  struct Line {
    std::span<const ui::Vec2> points;
    ui::Rgba colour = 0;
    float width = 1.0f;  // device px
    bool under = false;
    bool dashed = false;
    bool grips = false;  // pointer() takes hold of it: a pointer on it, where it is seen, is on it
  };
  virtual void lines(const PlotMap&, const std::function<void(const Line&)>&) const {}
  // VS.16: what the tool has done at that place, for the box at the pointer: lines added to `lines`.
  virtual void told(ui::Vec2, const PlotMap&, std::vector<std::string>&) const {}
  // … is what one wants to read while a gesture goes on: then the box is there meanwhile and says that alone, beside what lies under the
  // hand, which reaches this far from the pointer (px of the map). Nothing: no box as long as the button is held.
  virtual std::optional<float> tells(const PlotMap&) const { return std::nullopt; }
  // VS.17: the strokes that are pointed at or selected, by a band of theirs and their first tick: where the marks have no edge of their own
  // (a cloud, contours) the views draw one around these.
  struct Held {
    doc::DeviceId band;
    double from = 0.0;
    bool chosen = false;
  };
  virtual void held(const std::function<void(const Held&)>&) const {}
  // What a click there would do, for the box beside the pointer (no text: nothing that would have to be said).
  struct Word {
    std::string text;
    ui::Rgba ink = 0;
  };
  virtual Word says(ui::Vec2, const PlotMap&) const { return {}; }
  // The gesture that goes on is about how far the pointer goes on the screen, not about places in the picture.
  virtual bool sizing() const { return false; }
  // … is about a place in time. While the song plays, the picture moves on under a gesture (VS.23: turned always, flat once the playhead
  // comes near its end). Then a tool that says so here gets a Move whenever it moved, though the pointer is where it was.
  virtual bool timing() const { return false; }
  // … goes on where the song jumps in the picture (a loop's end beside its beginning; PlotMap::run tells). Another one stays on its side.
  virtual bool leaps() const { return false; }
  // … goes on there too, as one thing: until the button is up its ticks count on over the jump, from the stretch where it was put down
  // (PlotMap::land says what they are in the song).
  virtual bool runsOn() const { return false; }
  // … is about where the pointer is, whatever way it came: FrameMoves.
  virtual bool placing() const { return false; }
  // VS.41: the pointer is its own over what PrintPane::setEdges has too.
  virtual bool foremost() const { return false; }
  // Set by the pane: how the picture shows what the lines and strokes leave in it (eq_marks.h). Off: only the one that is pointed at,
  // selected or held is seen, and that paint() shows.
  MarkLook marks = MarkLook::Off;
  // Set by the pane: a line along the middle of every one too (VS.37). Never while they are off.
  bool middles = false;

  // Set by the pane: this part of the picture is to be drawn again (device px; empty: all of it).
  std::function<void(const ui::IRect&)> damage;
  // … told() or says() has something else to say, though the pointer has not moved.
  std::function<void()> wordChanged;
  // Set by the window: preview() is another one.
  std::function<void()> previewChanged;
};

}  // namespace pq::views::visualizer
