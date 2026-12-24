#pragma once

// VS.46: the EQ's own command in a block's menu, the same one in the Device view and in the circuit.

#include <functional>
#include <optional>
#include <string>
#include <utility>

#include "pq/document/paint_eq.h"
#include "pq/ui/overlay.h"
#include "pq/views/view_context.h"

namespace pq::views {

// "Merge into the EQ Before" for block `d` (doc::eqMerge); off, with the reason, where the two would not sound the same as one.
// nullopt: it is no EQ, or there is none before it. `apply` gets the edit of the document as it is when the item is clicked.
inline std::optional<ui::MenuItem> mergeEqItem(ViewContext& ctx, doc::DeviceId d, std::function<void(const doc::ops::EditResult&)> apply) {
  if (ctx.doc() == nullptr) return std::nullopt;
  const doc::EqMerge m = doc::eqMerge(*ctx.doc(), d);
  if (!m.into.valid()) return std::nullopt;
  ui::MenuItem item = ui::MenuItem::item("Merge into the EQ Before", [c = &ctx, d, apply = std::move(apply)] { apply(doc::ops::mergeEqs(*c->doc(), c->store().ids(), d)); });
  item.enabled = m.problem.empty();
  if (!m.problem.empty()) item.info = m.problem;
  return item;
}

}  // namespace pq::views
