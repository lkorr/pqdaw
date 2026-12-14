#pragma once

// DR.4: the Drum Sequencer panel's element kinds (drum_seq_elements.cpp: drumpattern, DS.3 drummix; it registers with the generic
// kinds, pq/views/panel/element.h). What tests read of it. UI thread only.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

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
// DS.2 / DS.3: a drumpattern's row `row`'s name in the grid (element-local; a click selects its drum) and the selected
// drum's values line.
std::optional<ui::Vec2> drumPatternRowName(const Element& e, size_t row);
std::string drumPatternSelectionLine(const Element& e, const PanelTarget& t);
// DS.3: the selected drum (an engine::DrumRole: Kick 0, Snare 1 …; view state the drumpattern and the drummix share
// through target `t`), set as a click on its name would; a drummix's column of value `name` ("Density" … "Follow", −1:
// none) and element-local points: column `column`'s slider at value fraction `f` (0 bottom … 1 top), the Bars column's
// cell of phrase bar `bar`, the Follow column's cell `which` (Both 0, Bar, Beat).
int32_t drumSelectedRole(const PanelTarget& t);
void drumSelectRole(PanelTarget& t, int32_t role);
int32_t drumMixColumn(std::string_view name);
std::optional<ui::Vec2> drumMixSlider(const Element& e, size_t column, float fraction);
std::optional<ui::Vec2> drumMixBarCell(const Element& e, const PanelTarget& t, int32_t bar);
std::optional<ui::Vec2> drumMixFollowCell(const Element& e, int32_t which);

}  // namespace pq::views::panel::test
