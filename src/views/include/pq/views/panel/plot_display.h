#pragma once

// LF.1: test access to the `plot` display (plot_element.cpp): a golden's live dot without a running engine, and what the
// plot drew.

#include <optional>

#include "pq/views/panel/element.h"

namespace pq::views::panel::test {

// Shows (x, y) as the plot's live dot and sweeps it (as an output frame of the tap: off the curve, the plot draws the
// sweep). False: not a plot.
bool showPlotDot(Element& e, double x, double y);
// The y the plot draws at `x` (as of its last paint): its static curve, or (no curve, or LF.3: the output departs from
// it) the swept output there, else the curve; nullopt: not a plot, or nothing drawn there.
std::optional<double> plotDrawn(const Element& e, double x);
// BR21.D: the per-voice traces (a plot whose signals run per voice): how many it draws, the y voice slot `slot`'s trace
// draws at `x` (nullopt: none there, or no such voice), and the slot of the newest (the solid one; -1: none).
uint32_t plotVoices(const Element& e);
std::optional<double> plotVoiceDrawn(const Element& e, uint32_t slot, double x);
int64_t plotNewestVoice(const Element& e);

}  // namespace pq::views::panel::test
