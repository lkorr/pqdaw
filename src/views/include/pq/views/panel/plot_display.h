#pragma once

// LF.1: test access to the `plot` display (plot_element.cpp): a golden's live dot without a running engine, and what the
// plot drew.

#include <optional>

#include "pq/views/panel/element.h"

namespace pq::views::panel::test {

// Shows (x, y) as the plot's live dot (and, without a static curve, sweeps it). False: not a plot.
bool showPlotDot(Element& e, double x, double y);
// The y the plot's static curve draws at `x` (as of its last paint); nullopt: not a plot, or no curve.
std::optional<double> plotDrawn(const Element& e, double x);

}  // namespace pq::views::panel::test
