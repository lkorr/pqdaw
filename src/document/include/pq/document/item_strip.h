#pragma once

// VS.45: a STRIP OF ITEMS on a group's panel, and its fold. A module with as many columns of controls as the user makes of
// something (the EQ's bands) lays them out side by side, and with fifteen of them the face was one very long strip. The panel
// still holds every column where it belongs; what a FACE shows of it follows from the strip's fold (itemsPanel below):
//   folded   ONE column: the item that is selected (the views: PanelTarget::selectedGroup, a node pressed on the response
//            display), always as wide as the widest, so the face does not jump from one to the next
//   open     whole columns side by side, at most as many as "widest" units hold: a WINDOW, moved by the strip's bar and by
//            selecting an item outside it
// What lies on the strip's right comes up to it and what ends there (the plate, the Mix bar) gets shorter (ItemStrip::beside), so
// the panel is narrower by what is not shown (foldLayout has the same width: a block in the circuit, a frame in the Device view, an
// embed are sized by it). The columns not shown are not on the face's panel at all: no element is made, asked, laid out or
// drawn for them. Everything fits: the face shows the panel itself.
//
// On the panel (all of it ordinary style fields, for any module):
//   kItemsKind    the fold: a button (a name, how many there are, a chevron). "title"; "widest": the most it shows open, in units (0: no
//                 limit). Folded until the user opens it (EQ.7). With a Data binding to the panel's own group the user's choice is kept ON THE PANEL (kFoldChosenField, ops::setPanelFold): one undo step, saved, and a copy of
//                 the module has it too. Without one it is view state, as every other fold's (panel.h "fold sections").
//   an item       every element of a column has the number fields "section" (the fold's id) and kItemField (1 …, a column's own
//                 number). Columns that lie over each other because only one row is shown at a time (an EQ's two chains) have
//                 another kItemRowField each. An element of a column with a Panel binding names the group the column is of.
//   kItemBarKind  in the section without an item: the bar under the columns, as long as the strip. It shows every item as a mark,
//                 which of them are in the window, and moves it. Nothing on it while all of them are shown.
// A panel has one strip (a second one shows all its columns, its fold is a plain button). It lies horizontally.
// A panel from before its module laid the strip out like this has none: ops::foldItems lays it out first, and so does the module's next
// edit that lays its panel out. EQ.7: a saved song's EQs get theirs as it is read (eqStripsRefreshed, modules_eq.h).

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "pq/document/panel.h"

namespace pq::doc {

inline constexpr std::string_view kItemsKind = "items", kItemBarKind = "itembar";
inline constexpr std::string_view kItemField = "item", kItemRowField = "row", kItemsWidestField = "widest";

struct ItemStrip {
  struct Item {
    uint32_t item = 0, row = 0;
    float x = 0.0f, w = 0.0f;  // panel units
    DeviceId group;            // what it is of (invalid: nothing says)
    float right() const noexcept { return x + w; }
  };
  int32_t fold = -1;           // the fold's element (its index); −1: the panel has no strip
  float x = 0.0f, w = 0.0f;    // the whole strip
  float lead = 0.0f;           // from its left edge to its first item (as much is kept on both sides of what shows)
  float widest = 0.0f;         // the most it shows open (0: no limit)
  std::vector<Item> items;     // by row, from left to right

  bool any() const noexcept { return fold >= 0; }
  // The width it shows. Folded: the widest item's, and the lead on both sides; open never less than that.
  float shown(bool open) const noexcept;
  // Where something of the panel that is not in the strip stands while `width` units of the strip show. What ends past the window keeps
  // its distance to the panel's right edge: it moves, or, when it begins on the strip's left (the plate, the Mix bar), gets shorter. Only
  // what would leave the window on its left (a control put over the columns that go) ends where the window does instead.
  struct Span {
    float x = 0.0f, w = 0.0f;
  };
  Span beside(float ex, float ew, float width) const noexcept;
  // The other way about: where it has to be on the panel to stand at `ex`, `ew` wide, while `width` units show.
  Span aside(float ex, float ew, float width) const noexcept;
  std::span<const Item> row(uint32_t r) const noexcept;
  uint32_t rows() const noexcept { return items.empty() ? 0u : items.back().row + 1u; }
};
ItemStrip itemStrip(const Panel& p);

// `p` as a face shows it: `width` units of its strip, row r from strip place from[r] on (a row without one: from the strip's
// start; the window that begins with item i starts at i.x − lead). Only whole items show. The element ids and their order stay.
Panel itemsPanel(const Panel& p, const ItemStrip& s, float width, std::span<const float> from);

// How wide `p` is as it shows itself: with its strip as the fold on it says (without one: p.width). What a host gives a panel it places.
float shownWidth(const Panel& p);

}  // namespace pq::doc
