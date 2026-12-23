#pragma once

// VS.13: the outline of a mark (eq_marks.h): where half of a stroke's or a line's dB are left, as lines over time and frequency.
//
//     rows  ▲      ╭──────╮ hi              Along the song, one look after another says which rows are above a half; stretches that
//           │   ╭──╯      ╰──╮              follow each other are the two sides of one shape. It closes in a point where the mark
//           │ ‹               ›  tips       grows out of nothing, straight where it begins at once. Where two shapes run into one
//           │   ╰──╮      ╭──╯              (two bands of one stroke), the one that goes on has no wall between them.
//           └──────╰──────╯─ lo ──► ticks
//
// Lines and not texels of the picture: sharp however close one looks, and the turned view lays them over its land.

#include <functional>
#include <span>
#include <vector>

namespace pq::views::visualizer {

struct OutlinePoint {
  double tick = 0.0;
  float row = 0.0f;  // of the picture: r + 0.5 is the middle of row r
};
using OutlinePath = std::vector<OutlinePoint>;

// `read(tick, rows)`: how much there is at every row, 0 … 1 (kRows of them, 32-byte aligned). `ticks` ascend.
void traceOutline(std::span<const double> ticks, const std::function<void(double, float*)>& read, std::vector<OutlinePath>& out);
// The rows where one that is the same all along the song passes a half.
void crossings(const float* rows, std::vector<float>& out);
// What of a path lies between two ticks; a part each time it comes in again.
void clipPath(std::span<const OutlinePoint> path, double tick0, double tick1, OutlinePath& scratch, const std::function<void(std::span<const OutlinePoint>)>& part);

}  // namespace pq::views::visualizer
