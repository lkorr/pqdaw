#pragma once

// VS.3: the highlight's gesture, the same in both of the Visualizer's pictures (each has its own):
//   Brush (VS.39)    drag           paints it: what a round brush goes over, a new one with every drag
//                    Shift + drag   adds to the one that is there, whatever it was drawn with
//                    Alt + drag     sideways: the brush's size, the ring at the pointer (as with the EQ brush. The wheel stays the picture's:
//                                   who looks for something zooms)
//   Region           drag           a loop, closed by a straight line from its end to its start
//                    Shift + drag   a box
//                    drag inside    moves it
//   a press without a drag is a click: the owner's (the spectrogram: the start marker)
//   Esc, the pointer lost: the highlight is again what it was before the press
// Painted: everything else darker, a light line around. What is in it and the card with the numbers: highlight.h,
// highlight_readout.h. How a stroke becomes an outline: highlight_brush.h. It goes no further than the picture is seen: not into what is
// still to be played, or beyond an edge.
//
// Turned, in a loop (VS.23), it may go over the place where the end of the loop has its beginning next to it. It is then in both, and
// so is all that is measured. One that something is added to stays as it lies in the song. A finished one that is moved over it goes
// round as well, but not one that is longer than what lies there.
//
// UI thread. While it is drawn only what the new piece of line encloses, or the new piece of the stroke covers, is painted again.

#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <vector>

#include "highlight.h"
#include "highlight_brush.h"
#include "plot_tool.h"
#include "tool_strip.h"

namespace pq::views::visualizer {

class HighlightTool final : public PlotTool {
public:
  static constexpr float kSlop = 4.0f;    // logical px a press moves before it is a drag
  static constexpr float kLeast = 6.0f;   // logical px: a loop or box thinner than this on the whole is none
  static constexpr float kShaky = 12.0f;  // logical px: … and one that stayed this close to the press was meant as a click
  // The x it may reach: the spectrogram's ticks from 0 on, the stereo image's −1 … +1.
  HighlightTool(double x0, double x1) : x0_(x0), x1_(x1) {}

  std::function<void()> onStart;                         // a drag begins (the shape is still what it was)
  std::function<void()> onShape;                         // the shape is another one
  std::function<void()> onDone;                          // a drag ended with a new or moved highlight
  std::function<void(const ui::PointerEvent&, HighlightPoint)> onClick;  // the press of a click, and what was there then
  // How it draws; onFind: the brush's size was turned in the picture (`done`: let go of).
  void setFind(const FindSettings& f);
  std::function<void(const FindSettings&, bool done)> onFind;

  const HighlightShape& shape() const noexcept { return shape_; }
  bool has() const noexcept { return !shape_.empty(); }
  bool drawing() const noexcept { return state_ >= State::Loop; }
  bool shows() const noexcept { return has() && (!drawing() || state_ == State::Paint); }  // what is in it can be lit: no line that is still open or on its way
  bool anew() const noexcept { return state_ == State::Loop || state_ == State::Box || (state_ == State::Paint && !adds_); }  // … and the one that is drawn has nothing of the one before
  void clear();
  // VS.32: this one again, or none; a drag that is on its way ends.
  void put(const HighlightShape& s);
  // The highlight, or what it was before the drag that is on its way. The same object as long as it is the same.
  const std::shared_ptr<const HighlightShape>& settled() const;

  bool pointer(const ui::PointerEvent& e, const PlotMap& map) override;
  void leave() override;
  bool cancel() override;
  void paint(ui::PaintContext& ctx, const PlotMap& map) override;
  void lines(const PlotMap& map, const std::function<void(const Line&)>& line) const override;  // … the one that is being drawn, the ring
  // Turned, whatever is in hand: the light line around what is lit (shows()), in this map's device px: closed, each time as often as a loop has it.
  void edge(const PlotMap& map, const std::function<void(const Line&)>& line) const;
  bool sizing() const override { return state_ == State::Size; }
  bool timing() const override { return state_ != State::Idle && state_ != State::Size; }
  bool runsOn() const override { return true; }
  ui::Cursor cursorAt(ui::Vec2 p, const PlotMap& map) const override;

private:
  enum class State : uint8_t { Idle, Size, Pressed, Loop, Box, Move, Paint };
  HighlightPoint at(ui::Vec2 p, const PlotMap& map) const noexcept;
  void drag(const ui::PointerEvent& e, const PlotMap& map);
  void paintTo(HighlightPoint p, const PlotMap& map);
  void ringTo(std::optional<ui::Vec2> p, const PlotMap& map);
  ui::IRect ringRect(ui::Vec2 p, const PlotMap& map) const noexcept;
  bool ringed() const noexcept { return ring_.has_value() && (state_ <= State::Pressed || state_ == State::Paint); }
  void changed(const ui::IRect& part);
  void lay(const PlotMap& map);
  void paintShape(ui::PaintContext& ctx, const PlotMap& map, const ui::IRect& clip);
  double x0_, x1_;
  HighlightShape shape_, before_;
  mutable std::shared_ptr<const HighlightShape> settled_;
  bool runs_ = false;     // it was begun with a PlotMap::land:
  HighlightShape drawn_;  // … shape_ in the ticks of the gesture, which count on where the song jumps
  bool round_ = false;    // … where it is to go round
  State state_ = State::Idle;
  ui::PointerEvent press_;
  HighlightPoint from_;  // the press; Move, Paint: where the pointer was last
  FindSettings find_;
  double sizeWas_ = 0.0;            // Size
  std::optional<ui::Vec2> ring_;    // where the ring is drawn
  BrushOutline stroke_;             // Paint
  bool adds_ = false;               // … to what was there: that is in it, and it has the song's ticks
  uint32_t run_ = 0;                // … PlotMap::run
  double radius_ = 0.0, perX_ = 1.0, perRow_ = 1.0;  // … px, and px per tick and row where it began: a stroke has one brush
  std::vector<HighlightShape::Stretch> strips_;  // painting
  std::vector<ui::Vec2> line_;
  std::vector<ui::Rgba> colours_;
};

}  // namespace pq::views::visualizer
