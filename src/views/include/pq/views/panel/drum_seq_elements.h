#pragma once

// DR.4: the Drum Sequencer panel's element kind (drum_seq_elements.cpp: drumpattern; it registers with the generic
// kinds, pq/views/panel/element.h). What tests read of it. UI thread only.

#include <cstdint>
#include <optional>
#include <string>

#include "pq/document/note_pattern.h"
#include "pq/views/panel/element.h"

namespace pq::views::panel::test {

// A drumpattern's bar as it shows it from target `t` now (null: not one), its lit step (−1: none, −2: not one), how
// often it computed its bar, and the middle of its bar chip (element-local; a click shows the phrase's next bar).
const doc::DrumPattern* drumPatternOf(Element& e, const PanelTarget& t);
int32_t drumPatternLit(const Element& e);
uint64_t drumPatternComputes(const Element& e);
// DQ.1b: how often it resolved its device in the document (once per target revision, not per frame or paint).
uint64_t drumPatternResolves(const Element& e);
std::optional<ui::Vec2> drumPatternBarChip(const Element& e);
// DS.2: the pages — the page shown (Density 0, Level, Nudge, Chance, Bars, Follow 5), the selected row (−1: none), and
// element-local points: a page's tab, row `row`'s fader at value fraction `f` (0 bottom … 1 top), its cell of phrase
// bar `bar` (the Bars page), its name in the grid (a click selects it); the selected row's values line.
int32_t drumPatternPage(const Element& e);
int32_t drumPatternSelected(const Element& e);
void drumPatternShow(Element& e, int32_t page, int32_t row);  // a page and a selected row (−1: none), as a click would
std::optional<ui::Vec2> drumPatternTab(const Element& e, size_t page);
std::optional<ui::Vec2> drumPatternFader(const Element& e, size_t row, float fraction);
std::optional<ui::Vec2> drumPatternBarCell(const Element& e, size_t row, int32_t bar);
std::optional<ui::Vec2> drumPatternRowName(const Element& e, size_t row);
std::string drumPatternSelectionLine(const Element& e, const PanelTarget& t);

}  // namespace pq::views::panel::test
