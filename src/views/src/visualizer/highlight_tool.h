#pragma once

// VS.3: the highlight's gesture, the same in both of the Visualizer's pictures (each has its own):
//   drag             a loop, closed by a straight line from its end to its start
//   Shift + drag     a box
//   drag inside it   moves it
//   a press without a drag is a click: the owner's (the spectrogram: the start marker)
//   Esc, the pointer lost: the highlight is again what it was before the press
// Painted: everything else darker, a light line around. What is in it and the card with the numbers: highlight.h,
// highlight_readout.h.
//
// Turned, in a loop (VS.23), it may go over the place where the end of the loop has its beginning next to it. It is then in both, and
// so is all that is measured. A finished one that is moved over it goes round as well, but not one that is longer than what lies there.
//
// UI thread. While it is drawn only what the new piece of line encloses is painted again.

#include <functional>
#include <limits>
#include <memory>
#include <vector>

#include "highlight.h"
#include "plot_tool.h"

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

  const HighlightShape& shape() const noexcept { return shape_; }
  bool has() const noexcept { return !shape_.empty(); }
  bool drawing() const noexcept { return state_ >= State::Loop; }
  void clear();
  // VS.32: this one again, or none; a drag that is on its way ends.
  void put(const HighlightShape& s);
  // The highlight, or what it was before the drag that is on its way. The same object as long as it is the same.
  const std::shared_ptr<const HighlightShape>& settled() const;

  bool pointer(const ui::PointerEvent& e, const PlotMap& map) override;
  bool cancel() override;
  void paint(ui::PaintContext& ctx, const PlotMap& map) override;
  void lines(const PlotMap& map, const std::function<void(const Line&)>& line) const override;  // … the one that is being drawn
  bool timing() const override { return state_ != State::Idle; }
  bool runsOn() const override { return true; }
  ui::Cursor cursorAt(ui::Vec2 p, const PlotMap& map) const override;

private:
  enum class State : uint8_t { Idle, Pressed, Loop, Box, Move };
  HighlightPoint at(ui::Vec2 p, const PlotMap& map) const noexcept;
  void drag(const ui::PointerEvent& e, const PlotMap& map);
  void changed(const ui::IRect& part);
  void lay(const PlotMap& map);
  double x0_, x1_;
  HighlightShape shape_, before_;
  mutable std::shared_ptr<const HighlightShape> settled_;
  bool runs_ = false;     // it was begun with a PlotMap::land:
  HighlightShape drawn_;  // … shape_ in the ticks of the gesture, which count on where the song jumps
  bool round_ = false;    // … where it is to go round
  State state_ = State::Idle;
  ui::PointerEvent press_;
  HighlightPoint from_;  // the press; Move: where the pointer was last
  std::vector<HighlightShape::Stretch> strips_;  // painting
  std::vector<ui::Vec2> line_;
};

}  // namespace pq::views::visualizer
