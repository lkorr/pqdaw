#pragma once

// DR.4: the Drum Sequencer panel's element kind (drum_seq_elements.cpp: drumpattern; it registers with the generic
// kinds, pq/views/panel/element.h). What tests read of it. UI thread only.

#include <cstdint>
#include <optional>

#include "pq/document/note_pattern.h"
#include "pq/views/panel/element.h"

namespace pq::views::panel::test {

// A drumpattern's bar as it shows it from target `t` now (null: not one), its lit step (−1: none, −2: not one), how
// often it computed its bar, and the middle of its bar chip (element-local; a click shows the phrase's next bar).
const doc::DrumPattern* drumPatternOf(Element& e, const PanelTarget& t);
int32_t drumPatternLit(const Element& e);
uint64_t drumPatternComputes(const Element& e);
std::optional<ui::Vec2> drumPatternBarChip(const Element& e);

}  // namespace pq::views::panel::test
