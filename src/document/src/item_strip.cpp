// VS.45: the strip of items (pq/document/item_strip.h).
#include "pq/document/item_strip.h"

#include <algorithm>
#include <limits>

namespace pq::doc {

namespace {

constexpr float kEdge = 0.25f;  // two edges this close are one
constexpr uint32_t kMaxRows = 16;

// `e`'s item number in the strip of fold `fold` (0: it is in the strip, but no item's), −1: not in the strip.
int64_t itemOf(const PanelElement& e, uint32_t fold) noexcept {
  if (e.number(kFoldSectionField, 0.0) != static_cast<double>(fold)) return -1;
  return static_cast<int64_t>(std::clamp(e.number(kItemField, 0.0), 0.0, 1.0e9));
}
uint32_t rowOf(const PanelElement& e) noexcept {
  return static_cast<uint32_t>(std::clamp(e.number(kItemRowField, 0.0), 0.0, static_cast<double>(kMaxRows - 1)));
}

}  // namespace

float ItemStrip::shown(bool open) const noexcept {
  if (open && widest <= 0.0f) return w;
  float one = 0.0f;
  for (const Item& i : items) one = std::max(one, i.w);
  one += 2.0f * lead;
  return std::min(w, open ? std::max(one, widest) : one);
}

ItemStrip::Span ItemStrip::beside(float ex, float ew, float width) const noexcept {
  const float cut = w - width, over = ex + ew - (x + width);
  if (over <= kEdge) return {ex, ew};
  const bool starts = ex >= x - kEdge;
  const float by = (starts ? ex : ex + ew) - cut >= x - kEdge ? cut : std::min(cut, over);
  return starts ? Span{ex - by, ew} : Span{ex, std::max(1.0f, ew - by)};
}

ItemStrip::Span ItemStrip::aside(float ex, float ew, float width) const noexcept {
  if (ex + ew <= x + width + kEdge) return {ex, ew};
  const float by = w - width;
  return ex >= x - kEdge ? Span{ex + by, ew} : Span{ex, ew + by};
}

std::span<const ItemStrip::Item> ItemStrip::row(uint32_t r) const noexcept {
  const auto a = std::partition_point(items.begin(), items.end(), [r](const Item& i) { return i.row < r; });
  const auto b = std::partition_point(a, items.end(), [r](const Item& i) { return i.row == r; });
  return {a, b};
}

ItemStrip itemStrip(const Panel& p) {
  ItemStrip s;
  for (size_t i = 0; i < p.elements.size() && s.fold < 0; ++i)
    if (p.elements[i].kind == kItemsKind) s.fold = static_cast<int32_t>(i);
  if (s.fold < 0) return s;
  const PanelElement& f = p.elements[static_cast<size_t>(s.fold)];
  s.widest = static_cast<float>(std::max(0.0, f.number(kItemsWidestField, 0.0)));
  float x0 = std::numeric_limits<float>::max(), x1 = std::numeric_limits<float>::lowest();
  for (const PanelElement& e : p.elements) {
    const int64_t n = itemOf(e, f.id);
    if (n < 0) continue;
    x0 = std::min(x0, e.x);
    x1 = std::max(x1, e.x + e.w);
    if (n == 0) continue;
    const auto id = static_cast<uint32_t>(n);
    ItemStrip::Item* it = nullptr;  // (a column's elements follow each other: the last one, nearly always)
    for (size_t k = s.items.size(); k-- > 0 && it == nullptr;)
      if (s.items[k].item == id) it = &s.items[k];
    if (it == nullptr) it = &s.items.emplace_back(ItemStrip::Item{id, rowOf(e), e.x, e.w, {}});
    const float right = std::max(it->right(), e.x + e.w);
    it->x = std::min(it->x, e.x);
    it->w = right - it->x;
    if (const Binding* b = e.binding(); b != nullptr && b->kind == BindingKind::Panel && b->device.valid()) it->group = b->device;
  }
  if (x1 > x0) s.x = x0, s.w = x1 - x0;
  if (!s.items.empty()) s.lead = std::max(0.0f, std::min_element(s.items.begin(), s.items.end(), [](const auto& a, const auto& b) { return a.x < b.x; })->x - s.x);
  std::stable_sort(s.items.begin(), s.items.end(),
                   [](const ItemStrip::Item& a, const ItemStrip::Item& b) { return a.row != b.row ? a.row < b.row : a.x < b.x; });
  return s;
}

float shownWidth(const Panel& p) {
  const ItemStrip s = itemStrip(p);
  return s.any() ? std::max(1.0f, p.width - s.w + s.shown(foldOpenByDefault(p.elements[static_cast<size_t>(s.fold)]))) : p.width;
}

Panel itemsPanel(const Panel& p, const ItemStrip& s, float width, std::span<const float> from) {
  if (!s.any()) return p;
  const uint32_t fold = p.elements[static_cast<size_t>(s.fold)].id;
  width = std::clamp(width, 0.0f, s.w);
  const float cut = s.w - width;
  Panel q;
  q.width = std::max(1.0f, p.width - cut);
  q.height = p.height;
  q.fit = p.fit;
  q.elements.reserve(p.elements.size());
  const ItemStrip::Item* it = nullptr;
  for (const PanelElement& e : p.elements) {
    const int64_t n = itemOf(e, fold);
    float x = e.x, w = e.w;
    if (n > 0) {
      if (it == nullptr || it->item != static_cast<uint32_t>(n)) {
        const auto at = std::find_if(s.items.begin(), s.items.end(), [n](const ItemStrip::Item& i) { return i.item == static_cast<uint32_t>(n); });
        if (at == s.items.end()) continue;
        it = &*at;
      }
      const float left = it->row < from.size() ? from[it->row] : s.x;
      if (it->x < left - kEdge || it->right() > left + width + kEdge) continue;
      x = e.x - left + s.x;
    } else if (n == 0) {  // (the bar)
      w = std::min(w, s.x + width - x);
      if (w <= 0.0f) continue;
    } else if (e.id == kStripOsId) {  // (panel.h withStrip: the menu and the Mix bar before it stay with the right edge)
      x -= cut;
    } else if (e.id == kStripPresetId) {  // (PS.1: at the left edge, where it is)
    } else if (e.id == kStripMixId) {
      w = std::max(1.0f, w - cut);
    } else {
      const ItemStrip::Span b = s.beside(e.x, e.w, width);
      x = b.x;
      w = b.w;
    }
    PanelElement& out = q.elements.emplace_back(e);
    out.x = x;
    out.w = w;
  }
  return q;
}

}  // namespace pq::doc
