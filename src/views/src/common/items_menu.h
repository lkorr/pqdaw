#pragma once

// VS.45: a block's menu entry for the strip of items on its face (pq/document/item_strip.h: an EQ's bands), the same one in the
// Device view and in the circuit.

#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "pq/document/edit_panels.h"
#include "pq/ui/overlay.h"
#include "pq/views/view_context.h"

namespace pq::views {

// "Fold Bands" / "Show Bands" (the title of the strip's own button) for each of `blocks` that has a strip, all in one step
// (doc::ops::foldItems); it folds as long as one of them is open. An EQ of a song from before its bands could fold has no button on its
// face yet: this is its way to one. nullopt: none of them has anything to fold. `apply` gets the edit of the document as it is when the
// item is clicked.
inline std::optional<ui::MenuItem> foldItemsItem(ViewContext& ctx, const std::vector<doc::DeviceId>& blocks,
                                                 std::function<void(const doc::ops::EditResult&)> apply) {
  if (ctx.doc() == nullptr) return std::nullopt;
  std::vector<doc::DeviceId> with;
  std::string title;
  bool open = false;
  for (const doc::DeviceId d : blocks) {
    const std::optional<doc::ops::ItemsFold> f = doc::ops::itemsFold(*ctx.doc(), d);
    if (!f) continue;
    if (with.empty()) title = f->title;
    open = open || f->open;
    with.push_back(d);
  }
  if (with.empty()) return std::nullopt;
  ui::MenuItem item = ui::MenuItem::item((open ? "Fold " : "Show ") + title, [c = &ctx, with = std::move(with), open, apply = std::move(apply)] {
    apply(doc::ops::foldItems(*c->doc(), with, !open));
  });
  item.info = open ? "Folds the columns of controls away: only the selected one shows." : "Shows the columns of controls beside each other again.";
  return item;
}

}  // namespace pq::views
