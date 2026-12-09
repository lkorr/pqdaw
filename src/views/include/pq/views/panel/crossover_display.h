#pragma once

// MB.2: test access to the Multiband Split's crossover display (crossover_element.cpp, kind "crossover"): where it drew
// its handles and dots and what its curves are, without a feed or a GPU. Element-local world units.

#include <optional>

#include "pq/views/devices/analysis.h"
#include "pq/views/panel/element.h"

namespace pq::views::panel::test {

// Shows `s` as the input spectrum (a golden's, without a running engine). False: not a crossover display.
bool showCrossoverSpectrum(Element& e, devices::SpectrumSnapshot s);
// The number of bands it shows (as of its last paint or pointer event); 0: not one.
uint32_t crossoverBands(const Element& e);
// Crossover c's handle x (its line), band b's dot; nullopt: none.
std::optional<float> crossoverHandleX(const Element& e, uint32_t c);
std::optional<ui::Vec2> crossoverDot(const Element& e, uint32_t b);
// Band b's curve (its gain included; mutes and solos not) and the total (Out: every band at its gain, mute and solo) in
// dB at `hz`, as the display computes them (the kernel's analytic magnitude); nullopt: none.
std::optional<double> crossoverBandDb(const Element& e, uint32_t b, double hz);
std::optional<double> crossoverTotalDb(const Element& e, double hz);
// The axis: x on the element ↔ Hz (log 20 Hz … 20 kHz across its width), y ↔ dB.
float crossoverX(const Element& e, double hz);
float crossoverY(const Element& e, double db);

}  // namespace pq::views::panel::test
