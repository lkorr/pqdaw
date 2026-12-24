#pragma once

// VS.42: the EQ Brush with another shape than a Bell in hand draws a line: where the filter's cutoff is at each moment (a shelf's corner, the
// middle of a Band Pass). pq/document/edit_eq_path.h makes a stroke of it. Here is the way of the hand as such a line, and what is seen at
// the pointer instead of the brush's ring: the cutoff as a bar, with a fade towards what goes (or is raised).
//
// The pen: as a pencil draws an envelope. There is one value at a time: going back over it draws that part anew. The song may run on under a
// still hand: the line goes on with it. Where the song jumps under it, a loop's end or a place that is clicked, the line ends, and
// another one begins on the other side.
//
// UI thread.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "plot_tool.h"
#include "pq/document/edit_eq_path.h"
#include "tool_strip.h"

namespace pq::views::visualizer {

class PathPen {
public:
  using Piece = std::vector<doc::EqPath::Point>;  // ticks: the lanes'
  static constexpr double kLeap = 0.25;                              // of the picture: further at once is a jump
  static constexpr double kStep = static_cast<double>(kPpq) / 32.0;  // from the line that is left to one that was drawn into it: at least so long

  void down(ui::Vec2 at, const PlotMap& map);
  // The pointer, or the picture under it, has moved. True: the line is another one.
  bool to(ui::Vec2 at, const PlotMap& map);
  // The pointer has been where nothing can be drawn (PlotTool::leave).
  void away() noexcept { gone_ = true; }
  const std::vector<Piece>& pieces() const noexcept { return pieces_; }  // in the order they were begun
  double hz() const noexcept { return hz_; }                             // where it is now

private:
  bool write(double a, double b, double hzA, double hzB);  // a <= b; false: the line is as it was
  std::vector<Piece> pieces_;
  float x_ = 0.0f;
  double tick_ = 0.0, hz_ = 0.0;  // where it was last; tick as heard
  uint32_t run_ = 0;              // PlotMap::run
  int64_t turn_ = 0;              // … turn
  bool gone_ = false;
};

// The filter that `s` draws with a line at `hz`.
doc::EqPath pathWith(const PaintSettings& s, std::vector<PathPen::Piece> pieces = {});
// "Low Pass  1.20 kHz", "Band Pass  500 Hz to 2.00 kHz", "High Shelf  8.00 kHz  −6.0 dB".
std::string pathText(const PaintSettings& s, double hz);

// The filter's line, or a Band Pass' two sides, along what is drawn: for paint(), and over the turned picture.
void pathLines(const PlotMap& map, const PaintSettings& s, const std::vector<PathPen::Piece>& pieces, const std::function<void(const PlotTool::Line&)>& draw);
// At the pointer: device px; and the same as lines, over the turned picture.
void paintPathHand(ui::PaintContext& ctx, const PlotMap& map, ui::Vec2 at, const PaintSettings& s);
void pathHandLines(const PlotMap& map, ui::Vec2 at, const PaintSettings& s, const std::function<void(const PlotTool::Line&)>& draw);
ui::IRect pathHandRect(const PlotMap& map, ui::Vec2 at, const PaintSettings& s) noexcept;

}  // namespace pq::views::visualizer
