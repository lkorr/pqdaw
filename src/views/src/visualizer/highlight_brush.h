#pragma once

// Find's brush: what a round brush went over, as outlines (HighlightShape::set). Pure.
//
//   how      a grid of nodes, a few px apart, each of which knows how far inside the paint it lies (px; negative: outside, to the nearest
//            edge). A piece of the stroke is a disc drawn along a line. Where two lie over each other the deeper one counts, so paint over
//            paint is nothing more. The outline goes where that distance is 0 between two nodes: it is all but linear there, so it is right
//            to a hundredth of a px, however wide the cells are.
//   shapes   add(shape) paints what is in one: a stroke that is added to a highlight, whatever that was drawn with.
//   outlines what is inside lies at their left; none crosses itself or another one, holes go the other way round. Points on them that say
//            nothing (kLeast) are left out, and which ones depends only on what is near: a stroke that goes on changes nothing elsewhere,
//            so only `changed()` has to be drawn again.
//   costs    a piece of a stroke: the nodes under it; the outlines: one look at every node, eight at a time. More than kMost nodes (a stroke
//            over all of a song that runs by, zoomed in): the cells get twice as wide.
//
// UI thread. All in device px; x and rows only on the way in and out (perX, perRow).

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

#include "highlight.h"

namespace pq::views::visualizer {

class BrushOutline {
public:
  static constexpr size_t kMost = size_t{1} << 19;  // nodes
  static constexpr double kLeast = 0.25;            // px an outline may be off by the points that are left out
  struct Limits {  // nothing is painted beyond them
    double x0 = -std::numeric_limits<double>::infinity(), y0 = x0, x1 = -x0, y1 = -x0;
  };

  // Nothing is painted. `cell`: the least distance of two nodes; `perX`, `perRow`: px.
  void begin(double cell, double perX, double perRow);
  // A disc of `radius` px from a to b (the same: a dab).
  void add(HighlightPoint a, HighlightPoint b, double radius, const Limits& limits);
  void add(const HighlightShape& shape);

  // What is painted now.
  void outlines(HighlightShape& out);
  // Where the outlines may be others than they were at the last changed(): px. Nothing: anywhere.
  struct Box {
    double x0 = 0.0, y0 = 0.0, x1 = 0.0, y1 = 0.0;
  };
  std::optional<Box> changed();

private:
  static constexpr int64_t kBlock = 16;  // cells: which points are left out between two of its lines depends on nothing beyond them
  struct Px {
    double x = 0.0, y = 0.0;
  };
  void room(double x0, double y0, double x1, double y1);
  void coarser();
  void touched(double x0, double y0, double x1, double y1);
  void trace();
  void keep(size_t from, size_t to);
  Px placeOf(int32_t edge) const noexcept;

  double cell_ = 2.0, perX_ = 1.0, perRow_ = 1.0;
  int64_t i0_ = 0, j0_ = 0;  // the first node: at (i0, j0) · cell
  int32_t w_ = 0, h_ = 0;
  std::vector<float> f_, spare_;  // px inside; scratch
  std::vector<HighlightShape::Stretch> lines_;
  std::vector<int32_t> next_;  // of the grid's edge 2 · node + (0: to the right, 1: up) that an outline goes through: the one it goes through next
  std::vector<int32_t> starts_;
  std::vector<uint32_t> in_;   // a bit for every node: inside
  std::vector<Px> way_;        // one outline …
  std::vector<uint8_t> kept_;  // … which points of it stay
  std::vector<size_t> on_;     // … which are on a line of the blocks
  std::vector<HighlightPoint> points_;
  std::vector<size_t> ends_;
  std::optional<Box> changed_;
  bool all_ = false;  // … anywhere
};

}  // namespace pq::views::visualizer
