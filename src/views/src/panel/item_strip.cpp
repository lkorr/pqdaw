// VS.45: a strip of items on a panel (pq/views/panel/item_strip.h; pq/document/item_strip.h): its window on one face, the button
// that folds it (kind doc::kItemsKind) and the bar that shows and moves the window (kind doc::kItemBarKind).
#include "pq/views/panel/item_strip.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <string>

#include "elements_internal.h"
#include "eq_plot.h"
#include "pq/document/edit_panels.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/input.h"
#include "pq/ui/theme.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

// ---- the window -----------------------------------------------------------------------------------------------------

namespace {
constexpr float kEdge = 0.25f;
}

bool StripView::inWindow(const doc::ItemStrip::Item& i) const noexcept {
  const float a = i.row < from.size() ? from[i.row] : strip.x;
  return i.x >= a - kEdge && i.right() <= a + width + kEdge;
}

bool StripView::all() const noexcept {
  const std::span<const doc::ItemStrip::Item> v = items();
  return v.empty() || (inWindow(v.front()) && inWindow(v.back()));
}

void StripView::hold(size_t at) noexcept {
  const std::span<const doc::ItemStrip::Item> v = items();
  if (at >= v.size() || row >= rows.size()) return;
  rows[row].hand = v[at].group;
  rows[row].handAt = at;
  held_ = true;
}

bool StripView::settle(bool openNow, doc::DeviceId selected, bool fresh) {
  const float w = strip.shown(openNow);
  const uint32_t n = strip.rows();
  bool moved = fresh || openNow != open || w != width || rows.size() != n;
  if (!moved && !held_ && !want_ && selected == selected_) return false;
  const bool reveal = openNow != open || selected != selected_ || rows.empty();
  rows.resize(n);
  from.resize(n, strip.x);
  for (uint32_t r = 0; r < n; ++r) {
    const std::span<const doc::ItemStrip::Item> v = strip.row(r);
    Row& k = rows[r];
    if (v.empty()) {
      k = {};
      from[r] = strip.x;
      continue;
    }
    const auto find = [&](doc::DeviceId g, size_t gone) {  // (an item that went: the one in its place)
      for (size_t i = 0; g.valid() && i < v.size(); ++i)
        if (v[i].group == g) return i;
      return gone;
    };
    const size_t sel = find(selected, v.size());
    const size_t hand = sel < v.size() ? sel : find(k.hand, std::min(k.handAt, v.size() - 1));
    k.hand = v[hand].group;
    k.handAt = hand;
    size_t first = hand;
    if (openNow) {
      first = find(k.first, std::min(k.firstAt, v.size() - 1));
      if (want_ && r == row) {
        first = 0;
        for (size_t i = 1; i < v.size(); ++i)
          if (std::fabs(v[i].x - *want_) < std::fabs(v[first].x - *want_)) first = i;
      } else if (reveal && (sel < v.size() || openNow != open)) {
        first = std::min(first, hand);
        while (first < hand && v[hand].right() - v[first].x + strip.lead > w + kEdge) ++first;
      }
      while (first > 0 && v.back().right() - v[first - 1].x + strip.lead <= w + kEdge) --first;  // (no room left empty behind the last)
      k.first = v[first].group;
      k.firstAt = first;
    }
    const float at = v[first].x - strip.lead;
    moved = moved || from[r] != at;
    from[r] = at;
  }
  open = openNow;
  width = w;
  selected_ = selected;
  want_.reset();
  held_ = false;
  return moved;
}

namespace {

// ---- the fold ----------------------------------------------------------------------------------------------------------
// A button: three sliders, the strip's name, how many items there are, a chevron the way the strip goes (right: it unfolds).
class ItemsFold final : public Element, public StripPart {
public:
  using Element::Element;
  static constexpr StyleSpec kStyle[] = {
      {"title", StyleSpec::Type::Text, 0, "Items"},
      {"open", StyleSpec::Type::Number, 1.0, {}, {}, 0.0, 1.0},  // until the user folds it
      {doc::kItemsWidestField, StyleSpec::Type::Number, 0.0, {}, {}, 0.0, doc::kMaxPanelSize},
  };
  void setStrip(StripView* s) override { strip_ = s; }
  std::optional<ControlAnchor> itemAnchor(doc::DeviceId) const override {  // (behind it, wherever it is)
    return ControlAnchor{{desc_.w * 0.5f, desc_.h * 0.5f}, 0.0f, desc_.w * 0.5f};
  }
  bool open(const PanelTarget& t) const { return t.foldOpen(desc_.id).value_or(doc::foldOpenByDefault(desc_)); }
  bool interactive() const noexcept override { return true; }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    const bool o = open(*env.target);
    const Rect r{0.5f, 0.5f, desc_.w - 0.5f, desc_.h - 0.5f};
    p.roundedRect(r, 4.0f, ui::mulAlpha(th.face.track, 0.75f));
    if (env.hovered) p.roundedRect(r, 4.0f, ui::mulAlpha(th.face.hover, 0.45f));
    outlineRect(p, r, 4.0f, 1.0f, env.hovered ? th.face.tick : th.face.frame);
    const Rgba ink = th.face.ink;
    const float cy = desc_.h * 0.5f;
    constexpr float kKnob[3] = {1.8f, -2.0f, 0.4f};
    for (int k = 0; k < 3; ++k) {
      const float x = 7.0f + 3.6f * static_cast<float>(k);
      p.line({x, cy - 4.5f}, {x, cy + 4.5f}, 0.9f, ui::mulAlpha(ink, 0.6f));
      p.disc({x, cy + kKnob[k]}, 1.5f, ink);
    }
    const std::string_view title = txt("title", "Items");
    p.textAligned({20.0f, cy}, title, 7.5f, ink, 0.0f);
    if (strip_ != nullptr)
      p.textAligned({desc_.w - 12.5f, cy}, std::to_string(strip_->items().size()), 7.5f, ui::mulAlpha(ink, 0.7f), 1.0f);
    const float cx = desc_.w - 6.5f, d = o ? 1.4f : -1.4f;
    const Vec2 pts[3] = {{cx + d, cy - 3.0f}, {cx - d, cy}, {cx + d, cy + 3.0f}};
    p.polyline(pts, 1.3f, ink);
  }
  uint64_t liveKey(const PanelTarget& t) const override {
    return 0x4954454D53ull * 8u + (open(t) ? 2u : 0u) + (static_cast<uint64_t>(strip_ != nullptr ? strip_->items().size() : 0) << 32);
  }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    if (e.kind != FacePointer::Kind::Down || e.button != ui::PointerButton::Left) return false;
    const bool to = !open(t);
    const uint32_t fold = desc_.id;
    const doc::Binding* b = binding();
    if (b != nullptr && b->kind == doc::BindingKind::Data && b->device.valid()) {  // kept on the panel of its group
      const doc::DeviceId g = b->device;
      if (t.run([g, fold, to](const doc::Project& p, doc::IdSource&) { return doc::ops::setPanelFold(p, g, fold, to); })) return true;
    }
    t.setFoldOpen(fold, to);
    return true;
  }
  std::optional<double> selection(const PanelTarget& t) const override { return open(t) ? 1.0 : 0.0; }
  void describe(const PanelTarget& t, std::string& title, std::string& body) const override {
    title = std::string(txt("title", "Items"));
    if (strip_ != nullptr) title += " (" + std::to_string(strip_->items().size()) + ")";
    body = open(t) ? "Click to fold the columns away: only the selected one shows." : "Click to show the columns beside each other. Folded, the selected one shows.";
  }

private:
  StripView* strip_ = nullptr;
};

// ---- the bar -------------------------------------------------------------------------------------------------------------
// Every item of the row on show as a mark in its colour, the window's bright in a frame. A press or a drag moves the window
// there (folded: takes that item in hand and selects it), the wheel and the arrow keys go on by one item.
class ItemBar final : public Element, public StripPart {
public:
  using Element::Element;
  void setStrip(StripView* s) override { strip_ = s; }
  bool interactive() const noexcept override { return shown(); }
  bool hit(Vec2 l) const noexcept override { return shown() && l.x >= 0.0f && l.x <= desc_.w && l.y >= -2.0f && l.y <= desc_.h + 1.0f; }
  std::optional<ControlAnchor> itemAnchor(doc::DeviceId group) const override {
    if (!shown() || !group.valid()) return std::nullopt;
    for (const doc::ItemStrip::Item& i : strip_->items())
      if (i.group == group) return ControlAnchor{{0.5f * (at(i.x) + at(i.right())), desc_.h * 0.5f}, 0.0f, 2.0f};
    return std::nullopt;
  }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    if (!shown()) return;
    const ui::Theme& th = *env.theme;
    const float y0 = 1.5f, y1 = desc_.h - 1.5f;
    p.roundedRect({0.0f, y0 - 0.5f, desc_.w, y1 + 0.5f}, 2.0f, ui::mulAlpha(th.face.track, 0.8f));
    const std::span<const doc::ItemStrip::Item> v = strip_->items();
    const doc::DeviceId sel = env.target->selectedGroup();
    for (size_t k = 0; k < v.size(); ++k) {
      const float a = at(v[k].x), b = at(v[k].right()), gap = std::min(0.75f, 0.2f * (b - a));
      const bool in = strip_->inWindow(v[k]);
      const Rgba c = bandColour(static_cast<uint32_t>(k));
      const Rect r{a + gap, y0, b - gap, y1};
      p.roundedRect(r, 1.0f, ui::mulAlpha(c, in ? 0.95f : 0.4f));
      if (sel.valid() && v[k].group == sel) p.line({r.x0, y1 + 1.0f}, {r.x1, y1 + 1.0f}, 0.9f, th.face.handle);
    }
    const float left = strip_->from[strip_->row];
    outlineRect(p, {std::max(0.4f, at(left)), 0.4f, std::min(desc_.w - 0.4f, at(left + strip_->width)), desc_.h - 0.4f}, 2.0f, 0.8f,
                ui::mulAlpha(th.face.handle, env.hovered || drag_ || env.focused ? 0.95f : 0.6f));
  }
  uint64_t liveKey(const PanelTarget& t) const override {
    if (!shown()) return 2;
    uint64_t h = 0x4954454D42ull ^ t.selectedGroup().value;
    for (const uint64_t x : {static_cast<uint64_t>(strip_->items().size()), static_cast<uint64_t>(strip_->row),
                             static_cast<uint64_t>(std::bit_cast<uint32_t>(strip_->from[strip_->row]))})
      h = (h ^ x) * 0x9E3779B97F4A7C15ull;
    return h & ~1ull;
  }
  bool dragging() const noexcept override { return drag_; }
  void cancelDrag(PanelTarget&) override { drag_ = false; }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    using K = FacePointer::Kind;
    switch (e.kind) {
      case K::Down:
        if (e.button != ui::PointerButton::Left || !shown()) return false;
        drag_ = true;
        go(e.local.x, t);
        return true;
      case K::Move:
        if (drag_) go(e.local.x, t);
        return drag_;
      case K::Up: {
        const bool was = drag_;
        drag_ = false;
        return was;
      }
      case K::Wheel: {
        const float d = e.wheel.y != 0.0f ? -e.wheel.y : e.wheel.x;
        return d != 0.0f && shown() && step(d > 0.0f ? 1 : -1, t);
      }
      case K::Leave: return false;
    }
    return false;
  }
  bool onKey(const ui::KeyEvent& e, PanelTarget& t) override {
    if (!e.down || !shown() || (e.mods & ui::mod::kChordMask) != 0 || (e.key != ui::key::kLeft && e.key != ui::key::kRight)) return false;
    return step(e.key == ui::key::kRight ? 1 : -1, t);
  }
  void describe(const PanelTarget&, std::string& title, std::string& body) const override {
    title = "Which columns show";
    body = strip_ != nullptr && !strip_->open ? "Click or drag: the item under the pointer. Wheel, Left / Right: the one before or after it."
                                              : "Click or drag: the columns there. Wheel, Left / Right: one further.";
  }

private:
  bool shown() const noexcept { return strip_ != nullptr && strip_->row < strip_->from.size() && !strip_->all(); }
  // The row on show over the bar's length: strip place → bar and back.
  float at(float x) const noexcept { return (x - strip_->strip.x) / std::max(1.0f, strip_->items().back().right() - strip_->strip.x) * desc_.w; }
  void take(size_t i, PanelTarget& t) {
    strip_->hold(i);
    if (const doc::DeviceId g = strip_->items()[i].group; g.valid()) t.selectGroup(g);
  }
  void go(float l, PanelTarget& t) {
    const std::span<const doc::ItemStrip::Item> v = strip_->items();
    if (v.empty()) return;
    const float x = strip_->strip.x + std::clamp(l / std::max(1.0f, desc_.w), 0.0f, 1.0f) * (v.back().right() - strip_->strip.x);
    if (strip_->open) return strip_->scrollTo(x - 0.5f * strip_->width);
    size_t i = 0;
    while (i + 1 < v.size() && x >= v[i].right()) ++i;
    take(i, t);
  }
  bool step(int dir, PanelTarget& t) {
    const std::span<const doc::ItemStrip::Item> v = strip_->items();
    const StripView::Row& r = strip_->rows[strip_->row];
    const size_t now = strip_->open ? r.firstAt : r.handAt;
    if (v.empty() || (dir < 0 && now == 0) || (dir > 0 && now + 1 >= v.size())) return true;
    const size_t to = dir < 0 ? now - 1 : now + 1;
    if (strip_->open) strip_->scrollTo(v[to].x);  // (the item nearest to it: itself)
    else take(to, t);
    return true;
  }
  StripView* strip_ = nullptr;
  bool drag_ = false;
};

template <class T>
std::unique_ptr<Element> make(const doc::PanelElement& d) {
  return std::make_unique<T>(d);
}

}  // namespace

void registerItemStripElements(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                           std::span<const std::string_view> slots, float w, float h, ElementFactory f)) {
  reg(doc::kItemsKind, "Item Strip", ItemsFold::kStyle, {}, 72, 20, &make<ItemsFold>);
  reg(doc::kItemBarKind, "Item Bar", {}, {}, 120, 6, &make<ItemBar>);
}

}  // namespace pq::views::panel
