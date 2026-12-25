#pragma once

// IS.4: letters as SHAPES, for text far larger than an interface's: a name that grows with a zoomed picture. The glyph atlas is
// for a few small sizes (pq/ui/text.h: a font of 160 px fills a page of its four with one alphabet); here the outlines of the
// font are cut into triangles once, in units of the type's size, and drawn at any size from those, with a soft edge as
// addRoundedRectFilled has one. Unhinted: from about 50 px on that cannot be told from the atlas's letters. UI thread.

#include <cstdint>
#include <span>
#include <vector>

#include "pq/ui/color.h"
#include "pq/ui/draw_list.h"

namespace pq::ui {

struct TextOutline {
  struct Rim {
    Vec2 p, out;  // a point of a contour; from there out of the ink, as long as one px across the edge
  };
  struct Letter {
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
    uint32_t points = 0, indices = 0, rim = 0, rings = 0;  // where the next one's begin
  };
  std::vector<Vec2> points;        // the ink, in units of the type's size: the baseline's left end is (0, 0), y down
  std::vector<uint32_t> indices;   // … as triangles; of a letter: from its first point
  std::vector<Rim> rim;            // the contours, closed
  std::vector<uint32_t> ringEnds;  // the end of each in `rim`
  std::vector<Letter> letters;
  float advance = 0.0f;

  bool empty() const noexcept { return letters.empty(); }
  // One more letter: `contour` points, `ends` the end of each contour; ink where they wind round (non-zero).
  void add(std::span<const Vec2> contour, std::span<const uint32_t> ends);
};

// Drawn `size` px large, its baseline from `baseline` on. Letters outside the draw list's clip cost a compare. No allocation.
void drawOutline(DrawList& dl, const TextOutline& text, Vec2 baseline, float size, Rgba col);

}  // namespace pq::ui
