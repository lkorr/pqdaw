#pragma once

// SD.1: what the user draws on a screenshot of a bug report (pq/views/bug_report/shot_draw.h is the tool). A mark is kept
// as its shape in the picture's own pixels, so it can be undone, rubbed out and named in report.md; the pictures written
// have the marks burned in (the shot without them is written beside: shot_N_clean.png). Pure functions, any thread.

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "pq/ui/color.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/image.h"

namespace pq::views::bugreport {

enum class MarkTool : uint8_t { Pen, Arrow, Line, Box, Circle, Eraser };  // Eraser: a tool only, never a mark

struct Mark {
  MarkTool tool = MarkTool::Pen;
  ui::Rgba color = 0;
  float width = 5.0f;           // px of the picture
  std::vector<ui::Vec2> pts;    // Pen: the line; Arrow, Line: from, to; Box, Circle: two opposite corners
};

struct MarkColor {
  const char* name;
  ui::Rgba color;
};
inline constexpr MarkColor kMarkColors[] = {{"red", ui::rgba(255, 45, 45)},    {"orange", ui::rgba(255, 150, 20)},
                                            {"yellow", ui::rgba(255, 235, 40)}, {"green", ui::rgba(50, 220, 80)},
                                            {"blue", ui::rgba(50, 140, 255)},   {"pink", ui::rgba(255, 70, 220)},
                                            {"white", ui::rgba(255, 255, 255)}, {"black", ui::rgba(0, 0, 0)}};
inline constexpr float kMarkWidths[] = {3.0f, 5.0f, 10.0f};  // logical px

// What the tool has in hand (kept from shot to shot of a draft).
struct MarkStyle {
  MarkTool tool = MarkTool::Pen;
  uint8_t color = 0, width = 1;  // into the lists above
};

// The mark as polylines (a circle: a closed one of many points; a single point: a dot).
std::vector<std::vector<ui::Vec2>> markPaths(const Mark& m);
struct MarkBounds {
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};
MarkBounds markBounds(const Mark& m);  // with half the line's width around
// Whether the eraser of radius `r` at `p` touches the mark's line.
bool markTouched(const Mark& m, ui::Vec2 p, float r);
// The second corner / end of a shape with Shift held: a square, a round circle, a line at a multiple of 45°.
ui::Vec2 constrained(MarkTool tool, ui::Vec2 from, ui::Vec2 to);
// Draws the marks into the picture, the first at the bottom, antialiased.
void burnMarks(ui::Image& img, std::span<const Mark> marks);
// "red circle at [x,y wxh], blue arrow from x,y to x,y" for report.md.
std::string describeMarks(std::span<const Mark> marks);

}  // namespace pq::views::bugreport
