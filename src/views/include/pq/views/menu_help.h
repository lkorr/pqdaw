#pragma once

// SW.U3: the menus' hover help. What a stock menu entry does, in a line, keyed by its label: the info view shows it
// while the entry is highlighted (ui::Menu::info, through UiTree::setMenuHelp, which Shell::create sets). An entry whose
// label is not here says it itself (ui::MenuItem::info) or inherits the line of the submenu item that opened its menu
// (a list of names). tests/views/test_help_audit.cpp fails on a stock entry that ends with none.

#include <string_view>

namespace pq::views {

// The line for a menu entry labelled `label` ("": none). A table entry ending in '*' matches every label starting with
// what is before it ("Equave *": "Equave 0", "Equave +2"). No allocation.
std::string_view menuHelp(std::string_view label) noexcept;

}  // namespace pq::views
