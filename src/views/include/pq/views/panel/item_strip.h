#pragma once

// VS.45: a strip of items on a panel (pq/document/item_strip.h) as ONE FACE shows it: folded to the item in hand, or open with a window
// of whole items. GroupPanelFace keeps one and settles it at every sync; what it shows is a panel of its own (doc::itemsPanel) with
// only the elements of the items in the window, so nothing else is made or drawn. Where the window is belongs to the face, like the
// group it has selected: not saved, other in each view. Whether the strip is folded is the panel's (or view state).

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "pq/document/item_strip.h"
#include "pq/views/meta/meta_face.h"

namespace pq::views::panel {

struct StripView {
  struct Row {
    doc::DeviceId hand, first;  // the item shown while folded, the window's first while open (their groups: an item before them may go)
    size_t handAt = 0, firstAt = 0;
  };
  doc::ItemStrip strip;     // the document's panel's
  bool open = true;
  float width = 0.0f;       // of the window
  uint32_t row = 0;         // the row on show (its items' condition holds; past the last: none does)
  std::vector<Row> rows;
  std::vector<float> from;  // per row: the strip place its window starts at

  std::span<const doc::ItemStrip::Item> items() const noexcept { return strip.row(row); }
  // Every item of the row on show is in its window.
  bool all() const noexcept;
  bool inWindow(const doc::ItemStrip::Item& i) const noexcept;
  // Folded: item `at` of the row on show is the one in hand. Open: the window starts at the item nearest to strip place `x`.
  void hold(size_t at) noexcept;
  void scrollTo(float x) noexcept { want_ = x; }
  // The window for a strip that is `open` now with `selected` selected. Selecting an item, and opening the strip, brings what is in
  // hand into the window. True: the window is another one. `fresh`: `strip` is a new one (the items are found again by their groups).
  bool settle(bool open, doc::DeviceId selected, bool fresh);

private:
  doc::DeviceId selected_;
  std::optional<float> want_;
  bool held_ = false;
};

// An element that shows or moves its panel's strip, or knows where an item is although its column is not shown.
class StripPart {
public:
  virtual ~StripPart() = default;
  virtual void setStrip(StripView* /*strip*/) {}  // the face's (once the elements are made; it outlives them)
  // Where the item of `group` is on it (element-local): a cable into a control of a column that is not shown ends there.
  virtual std::optional<ControlAnchor> itemAnchor(doc::DeviceId /*group*/) const { return std::nullopt; }
};

}  // namespace pq::views::panel
