#pragma once

// MX.12: test access to the Math face's function plot (`mathplot`, math_plot_element.cpp): what it drew at its last
// paint.

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "pq/ui/draw_list.h"
#include "pq/views/panel/element.h"

namespace pq::views::panel::test {

struct MathPlotState {
  enum class Mode : uint8_t { None, Static, Response } mode = Mode::None;
  bool curve = false;             // a curve is drawn (else `label` says why not)
  std::string label;              // the no-curve text ("" with a curve)
  std::vector<ui::Vec2> points;   // the curve in element units (left to right)
  double lo = 0.0, hi = 0.0;      // the y axis (static: Out; response: dB)
  uint32_t letter = 0;            // the plotted letter (0 = A)
  uint64_t evaluations = 0;       // curves computed so far (the face caches: not one per frame)
  bool dot = false;               // the live dot was drawn …
  ui::Vec2 dotAt{};               // … here (element units)
};
std::optional<MathPlotState> mathPlotState(const Element& e);

}  // namespace pq::views::panel::test
