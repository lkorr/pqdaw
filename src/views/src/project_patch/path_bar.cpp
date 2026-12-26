// See path_bar.h.

#include "path_bar.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "../common/paint.h"
#include "pq/ui/text.h"
#include "pq/ui/theme.h"

namespace pq::views::project_patch {

using ui::IRect;
using ui::Rgba;
using ui::Toggle;

namespace {

// Logical px.
constexpr float kEdge = 6.0f, kButtonH = 20.0f, kPad = 9.0f, kArrow = 18.0f, kGap = 12.0f, kBetween = 4.0f;
constexpr float kZoomOut = 84.0f, kMore = 24.0f;
constexpr float kStepMax = 180.0f;   // a name as long as this is cut, whatever room there is
constexpr float kStepLeast = 36.0f;  // the last one, however narrow the window
constexpr const char* kChevron = " \xE2\x80\xBA ";

}  // namespace

// ---- the switch ------------------------------------------------------------------------------------------------------

LayoutSwitch::LayoutSwitch(ViewContext& ctx, std::string name) : Widget(std::move(name)), ctx_(ctx) {
  setLayout(ui::LayoutKind::Custom);
  for (size_t i = 0; i < kCircuitLayoutChoices.size(); ++i) {
    const CircuitLayoutChoice& c = kCircuitLayoutChoices[i];
    // (Tool, not Choice: a Choice's lit field is the window's title bar's own colour, there the one that is off looks chosen.)
    Toggle& t = add<Toggle>(c.id, c.name, ui::ToggleStyle::Tool, false);
    t.setInfo(std::string("Layout: ") + c.name, c.info);
    t.setFocusable(false);
    t.setKeepsFocus(true);
    t.onToggle = [this, i](bool) {
      light();  // (one of them always is: the lit one does not go out)
      ViewPrefs p = ctx_.viewPrefs();
      if (p.circuitLayout == kCircuitLayoutChoices[i].layout) return;
      p.circuitLayout = kCircuitLayoutChoices[i].layout;
      ctx_.setViewPrefs(p);
    };
    choices_.push_back(&t);
  }
  light();
  sub_ = ctx_.observe([this](uint32_t bits) {
    if (bits & view_change::kPrefs) light();
  });
}

void LayoutSwitch::light() {
  for (size_t i = 0; i < choices_.size(); ++i) choices_[i]->setOn(ctx_.viewPrefs().circuitLayout == kCircuitLayoutChoices[i].layout);
}

void LayoutSwitch::arrange(ui::LayoutPass& pass) {
  const IRect r = rect();
  const auto n = static_cast<int32_t>(choices_.size());
  for (int32_t i = 0; i < n; ++i) pass.place(*choices_[static_cast<size_t>(i)], {r.x + r.w * i / n, r.y, r.w * (i + 1) / n - r.w * i / n, r.h});
}

void LayoutSwitch::paint(ui::PaintContext& ctx) { ui::paintChoices(ctx, choices_); }

// ---- the bar ---------------------------------------------------------------------------------------------------------

// One button of the bar: an outline in its colour, filled with it, or an arrow alone.
class PathBar::PathButton final : public ui::Button {
public:
  enum class Look : uint8_t { Outline, Filled, Accent, Arrow, ArrowDown };
  PathButton(std::string name, std::string text, Look look) : Button(std::move(name), std::move(text)), look_(look) {
    setFocusable(false);
    setKeepsFocus(true);
  }
  void show(Look look, Rgba colour) {
    if (look == look_ && colour == colour_) return;
    look_ = look, colour_ = colour;
    markDirty();
  }
  void paint(ui::PaintContext& ctx) override {
    const ui::Theme* th = ctx.res.theme;
    const IRect r = rect();
    if (th == nullptr || r.empty()) return;
    const ui::VisualState v = visualState();
    if (look_ == Look::Arrow || look_ == Look::ArrowDown) {
      if (v.pressed || v.hover) ctx.dl.addRoundedRectFilled(r.toRect(), ctx.scale.exact(th->radius.control), v.pressed ? th->control.fillPressed : th->control.fillHover);
      const float cx = static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), cy = static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h);
      const float a = std::round(ctx.scale.exact(3.5f)), b = std::round(ctx.scale.exact(2.0f));
      const Rgba ink = v.hover || v.pressed ? th->text.primary : th->text.secondary;
      if (look_ == Look::Arrow) ctx.dl.addTriangleFilled({cx - b, cy - a}, {cx + b, cy}, {cx - b, cy + a}, ink);
      else ctx.dl.addTriangleFilled({cx - a, cy - b}, {cx + a, cy - b}, {cx, cy + b}, ink);
      return;
    }
    const bool own = ui::alphaOf(colour_) != 0;
    Rgba fill = v.pressed ? th->control.fillPressed : v.hover ? th->control.fillHover : th->control.fill;
    Rgba border = own ? colour_ : th->control.border, ink = th->text.primary;
    if (v.disabled) {
      fill = th->control.fillDisabled, border = th->control.border, ink = th->text.disabled;
    } else if (look_ == Look::Accent || (look_ == Look::Filled && own)) {
      const Rgba c = look_ == Look::Accent ? th->accent.primary : colour_;
      border = c;
      fill = v.pressed ? paint::pressOf(c) : v.hover ? paint::hoverOf(c) : c;
      ink = ui::textOn(*th, fill);
    } else if (look_ == Look::Filled) {  // the master has no colour
      fill = v.pressed ? th->control.fillPressed : v.hover ? th->control.fillHover : th->surface.raised;
      border = th->text.secondary;
    }
    paint::box(ctx.dl, r, ctx.scale.exact(th->radius.control), fill, border);
    if (const ui::ThemeFonts* f = ctx.res.uiFonts) {
      const int32_t pad = std::min(ctx.scale.px(kPad), r.w / 4);
      paint::text(ctx, f->small, r, text(), ink, ui::TextAlign::Center, pad, pad);
    }
  }

private:
  Look look_;
  Rgba colour_ = 0;
};

PathBar::PathBar(ViewContext& ctx, std::string name) : Widget(std::move(name)), ctx_(ctx) {
  setLayout(ui::LayoutKind::Custom);
  zoomOut_ = &add<PathButton>("zoom-out", "\xE2\x86\x91 Zoom out", PathButton::Look::Accent);
  zoomOut_->setInfo("Zoom Out", "One layer out: from an instrument to its track, from a track to its group, in the end to the whole song. Q does "
                                "the same, and Esc when nothing is selected in the circuit. A click on an island goes in.");
  zoomOut_->setEnabled(false);
  zoomOut_->onClick = [this] {
    if (onZoomOut) onZoomOut();
  };
  more_ = &add<PathButton>("more", "\xE2\x80\xA6", PathButton::Look::Outline);
  more_->onClick = [this] { openHidden(); };
  order_ = &add<PathButton>("order", "Order", PathButton::Look::Outline);
  order_->onClick = [this] { openOrder(); };
  shuffle_ = &add<PathButton>("shuffle", "Shuffle", PathButton::Look::Outline);
  shuffle_->onClick = [this] {
    if (onShuffle) onShuffle();
  };
  switch_ = &add<LayoutSwitch>(ctx);
  switch_->setVisible(false);
  showOrder();
  sub_ = ctx_.observe([this](uint32_t bits) {
    if (bits & view_change::kPrefs) showOrder();
  });
}

// ---- in which order the tracks lie -----------------------------------------------------------------------------------

void PathBar::showOrder() {
  const ViewPrefs& p = ctx_.viewPrefs();
  std::string text = "Order", now;
  const bool songs = state_.songsBy.has_value();
  if (songs) {
    now = state_.songsBy->empty() ? "My Places" : *state_.songsBy;
    if (!state_.songsBy->empty()) text += ": " + now;
  }
  for (const IslandOrderChoice& c : kIslandOrders)
    if (!songs && c.order == p.islandOrder) {
      now = c.name;
      if (c.order != IslandOrder::Track) text += std::string(": ") + c.name;
    }
  if (text == order_->text() && !order_->info().empty() && now == orderShown_ && songs == orderOfSongs_) return;
  orderShown_ = now, orderOfSongs_ = songs;
  order_->setText(std::move(text));
  order_->setInfo("Order: " + now, songs ? "How the songs of this folder lie on the map: where you put them, by name or by date. No file is moved."
                                         : "In which order the tracks lie in the circuit: as in the arrangement, by name, by age or by size. Only here: the arrangement's "
                                           "own order stays. What you have put somewhere stays there.");
  shuffle_->setInfo("Shuffle", songs ? "Spreads the songs of this folder out another way. Order > My Places has them where you put them again."
                                     : "Lays the tracks out another way, in the same order. What you have put somewhere stays there, and every mixer stays on its "
                                       "side. Undo brings the last one back.");
  invalidateArrange();
}

void PathBar::openOrder() {
  if (state_.songsBy) {
    if (songOrders) openMenu(*order_, songOrders());
    return;
  }
  std::vector<ui::MenuItem> items;
  for (const IslandOrderChoice& c : kIslandOrders) {
    ui::MenuItem m = ui::MenuItem::item(c.name, [this, order = c.order, life = std::weak_ptr<bool>(alive_)] {
      if (life.expired()) return;
      ViewPrefs p = ctx_.viewPrefs();
      p.islandOrder = order;
      ctx_.setViewPrefs(p);
    });
    m.info = c.info;
    m.checked = ctx_.viewPrefs().islandOrder == c.order;
    items.push_back(std::move(m));
  }
  openMenu(*order_, std::move(items));
}

void PathBar::showSwitch(bool on) {
  on = on && !ctx_.shelved().classicLayout;
  if (switch_->visible() == on) return;
  switch_->setVisible(on);
  invalidateArrange();
}

void PathBar::set(State s) {
  if (s == state_) return;
  state_ = std::move(s);
  zoomOut_->setEnabled(state_.canZoomOut);
  const std::vector<Step>& path = state_.path;
  while (steps_.size() < path.size()) {
    const size_t i = steps_.size();
    PathButton& b = add<PathButton>("step" + std::to_string(i), "", PathButton::Look::Outline);
    b.onClick = [this, i] {
      if (onGo && i < state_.path.size()) onGo(i);
    };
    steps_.push_back(&b);
    PathButton& a = add<PathButton>("inside" + std::to_string(i), "", PathButton::Look::Arrow);
    a.onClick = [this, i] { openInside(i); };
    arrows_.push_back(&a);
  }
  for (size_t i = 0; i < steps_.size(); ++i) {
    PathButton &b = *steps_[i], &a = *arrows_[i];
    b.setVisible(i < path.size());
    const bool here = i + 1 == path.size();
    a.setVisible(i < path.size() && (!here || path[i].holds));
    if (i >= path.size()) continue;
    b.setText(path[i].name);
    b.show(here ? PathButton::Look::Filled : PathButton::Look::Outline, path[i].colour);
    b.setInfo(path[i].kind.empty() ? path[i].name : path[i].name + " \xC2\xB7 " + path[i].kind,
              pathTo(i + 1) + (here ? ". The view is here. Click to see all of it again." : ". Click to go there."));
    a.show(here ? PathButton::Look::ArrowDown : PathButton::Look::Arrow, 0);
    a.setInfo("In " + path[i].name, "What is in " + path[i].name + ": click for the list, and pick where to go.");
  }
  showOrder();
  invalidateArrange();
  markDirty();
}

std::string PathBar::pathTo(size_t end) const {
  std::string s;
  for (size_t i = 0; i < end && i < state_.path.size(); ++i) {
    if (i > 0) s += kChevron;
    s += state_.path[i].name;
  }
  return s;
}

void PathBar::openMenu(PathButton& under, std::vector<ui::MenuItem> items) {
  if (items.empty()) return;
  const IRect r = under.rect();
  (void)ui::openContextMenu(under, {static_cast<float>(r.x), static_cast<float>(r.bottom())}, std::move(items));
}

void PathBar::openInside(size_t step) {
  if (inside && step < state_.path.size()) openMenu(*arrows_[step], inside(step));
}

void PathBar::openHidden() {
  std::vector<ui::MenuItem> items;
  for (size_t i = 0; i < hidden_ && i < state_.path.size(); ++i) {
    ui::MenuItem m = ui::MenuItem::item(state_.path[i].name, [this, i, life = std::weak_ptr<bool>(alive_)] {
      if (!life.expired() && onGo && i < state_.path.size()) onGo(i);
    });
    m.swatch = state_.path[i].colour;
    m.info = pathTo(i + 1);
    items.push_back(std::move(m));
  }
  openMenu(*more_, std::move(items));
}

ui::InfoText PathBar::info() const {
  return {"Where the View Is", state_.path.empty() ? std::string("The way from the whole song to what the circuit shows.")
                                                   : pathTo(state_.path.size()) + ". Click a step to see that group or track; Zoom out goes one step back."};
}

int32_t PathBar::textWidth(const std::string& s) const {
  const ui::PaintResources* res = tree() != nullptr ? tree()->resources() : nullptr;
  if (res != nullptr && res->text != nullptr && res->uiFonts != nullptr) return res->text->measure(res->uiFonts->small, s);
  return static_cast<int32_t>(std::lround(7.0f * static_cast<float>(s.size())));  // (a tree without fonts draws no text either)
}

void PathBar::arrange(ui::LayoutPass& pass) {
  const IRect r = rect();
  const int32_t h = std::min(r.h, pass.px(kButtonH)), y = r.y + (r.h - h) / 2;
  const auto place = [&](ui::Widget& w, int32_t x, int32_t width) { pass.place(w, {x, y, std::max(0, width), width > 0 ? h : 0}); };

  int32_t x = r.x + pass.px(kEdge);
  place(*zoomOut_, x, pass.px(kZoomOut));
  x += pass.px(kZoomOut) + pass.px(kGap);
  int32_t right = r.right() - pass.px(kEdge);
  if (switch_->visible()) {
    const int32_t w = pass.px(LayoutSwitch::kWidth), sh = std::min(r.h, pass.px(LayoutSwitch::kHeight));
    right = std::max(x, right - w);
    pass.place(*switch_, {right, r.y + (r.h - sh) / 2, w, sh});
    right -= pass.px(kGap);
  }
  // IS.16: Order and Shuffle, while the end of the path has room beside them.
  const auto wide = [&](const PathButton& b) { return textWidth(std::string(b.text())) + 2 * pass.px(kPad) + 1; };
  const int32_t orderW = wide(*order_), shuffleW = wide(*shuffle_), between = pass.px(kBetween), both = orderW + between + shuffleW;
  const bool room = right - both - pass.px(kGap) >= x + pass.px(kStepLeast) + pass.px(kArrow) + pass.px(kMore);
  place(*order_, right - both, room ? orderW : 0);
  place(*shuffle_, right - shuffleW, room ? shuffleW : 0);
  if (room) right -= both + pass.px(kGap);

  // The path between the two: as many of its last steps as there is room for, the last one at any rate.
  const size_t n = state_.path.size();
  const int32_t arrow = pass.px(kArrow), more = pass.px(kMore);
  const auto width = [&](size_t i) { return std::min(textWidth(state_.path[i].name) + 2 * pass.px(kPad) + 1, pass.px(kStepMax)); };
  const auto behind = [&](size_t i) { return arrows_[i]->visible() ? arrow : 0; };
  size_t first = n;
  int32_t used = 0;
  while (first > 0) {
    const int32_t with = used + width(first - 1) + behind(first - 1);
    if (first < n && x + with + (first > 1 ? more : 0) > right) break;
    used = with;
    --first;
  }
  if (hidden_ != first || first > 0) more_->setInfo("More of the Path", pathTo(first) + ". Click for a menu of these steps.");
  hidden_ = first;
  place(*more_, x, first > 0 ? more : 0);
  if (first > 0) x += more;
  for (size_t i = 0; i < n; ++i) {
    if (i < first) {
      place(*steps_[i], x, 0);
      place(*arrows_[i], x, 0);
      continue;
    }
    int32_t w = width(i);
    if (i + 1 == n) w = std::min(w, std::max(right - x - behind(i), pass.px(kStepLeast)));
    if (x + w > r.right()) w = 0;  // (a window narrower than its least size)
    place(*steps_[i], x, w);
    x += w;
    const int32_t a = x + behind(i) > r.right() ? 0 : behind(i);
    place(*arrows_[i], x, a);
    x += a;
  }
}

void PathBar::paint(ui::PaintContext& ctx) {
  const ui::Theme* th = ctx.res.theme;
  if (th == nullptr) return;
  ctx.dl.addRectFilled(rect().toRect(), th->surface.panel);
}

}  // namespace pq::views::project_patch
