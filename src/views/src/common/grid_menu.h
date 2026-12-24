#pragma once

// GZ.1: the menu of the editing grid (ViewContext::grid, one for every editor): Adaptive Grid > Narrowest … Widest (its
// step follows the zoom), Fixed Grid > 8 Bars … 1/64, the tuplets, Snap to Grid, Off. The arrangement's right-click menu
// lists it; the piano roll's and the sample display's have it as "Grid"; a press on the control bar's grid opens it.
#include <vector>

#include "pq/ui/overlay.h"

namespace pq::views {

class ViewContext;

std::vector<ui::MenuItem> gridMenuItems(ViewContext& ctx);
ui::MenuItem gridSubmenu(ViewContext& ctx);  // "Grid" >

}  // namespace pq::views
