#include "legend.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "../common/paint.h"
#include "tool_strip.h"
#include "print_picture.h"

namespace pq::views::visualizer {

using namespace pq::ui;

namespace {
constexpr float kPadX = 6.0f, kSwatch = 10.0f, kArrow = 12.0f, kGap = 2.0f;
}

Legend::Legend(std::string name) : Control(std::move(name)) {}  // (its info: VisualizerWindow::addFollow)

InfoText Legend::info() const {
  if (hover_ < 0 || static_cast<size_t>(hover_) >= items_.size() || items_[static_cast<size_t>(hover_)].track != kAddedTrack) return Control::info();
  return {kAddedName,
          "What the effects on the group or the master track put in themselves: a reverb's tail, echoes, the harmonics of a drive. A volume, an EQ or a slow "
          "compressor puts in nothing. Click it to see it alone, S to hear it alone; it is quiet beside the tracks, so alone it is shown louder, and the picture says by how much, or that "
          "nothing was added. Under long held "
          "notes most of a reverb is missing here: there it only makes the notes themselves louder or quieter."};
}

void Legend::set(std::vector<Item> items, std::string back, doc::TrackId only) {
  if (items == items_ && back == back_ && only == only_) return;
  const bool places = items.size() != items_.size() || back != back_ ||
                      !std::equal(items.begin(), items.end(), items_.begin(), [](const Item& a, const Item& b) { return a.name == b.name && a.group == b.group; });
  items_ = std::move(items);
  back_ = std::move(back);
  only_ = only;
  if (places) {
    placedW_ = -1;
    if (std::exchange(hover_, -2) >= 0 && onHover) onHover({});  // (another name may be under the pointer now, or none: the next move says)
  }
  markDirty();
}

int32_t Legend::place(int32_t width, std::vector<Place>& out) const {
  const UiTree* t = tree();
  const float s = t != nullptr ? t->scale() : 1.0f;
  auto px = [&](float v) { return static_cast<int32_t>(std::lround(v * s)); };
  const PaintResources* res = t != nullptr ? t->resources() : nullptr;
  auto textW = [&](const std::string& n) {
    return res != nullptr && res->text != nullptr && res->uiFonts != nullptr ? res->text->measure(res->uiFonts->small, n)
                                                                           : px(6.5f * static_cast<float>(n.size()));
  };
  std::vector<int32_t> widths;
  for (const Item& i : items_) widths.push_back(textW(i.name));
  int32_t lines = 1;
  for (const float most : {150.0f, 104.0f, 74.0f, 50.0f, 30.0f}) {
    out.clear();
    lines = 1;
    int32_t x = 0;
    auto put = [&](int32_t w) {
      if (x > 0 && x + w > width) x = 0, ++lines;
      out.push_back({x, (lines - 1) * px(kRowH), w});
      x += w + px(kGap);
    };
    put(back_.empty() ? 0 : px(2.0f * kPadX + kArrow) + std::min(textW(back_), px(most)));
    if (back_.empty()) x = 0;
    for (size_t i = 0; i < items_.size(); ++i)
      put(px(2.0f * kPadX + kSwatch + 5.0f) + std::min(widths[i], px(most)) + (items_[i].group ? px(kArrow) : 0));
    if (lines <= kMaxLines) break;
  }
  return lines;
}

void Legend::setCells(std::vector<IRect> cells) {
  if (cells == cells_) return;
  cells_ = std::move(cells);
  markDirty();
}

void Legend::setUp(bool up) {
  if (std::exchange(up_, up) != up) markDirty();
}

int32_t Legend::heightFor(int32_t width) const {
  std::vector<Place> p;
  return place(width, p) * static_cast<int32_t>(std::lround(kRowH * (tree() != nullptr ? tree()->scale() : 1.0f)));
}

void Legend::ensurePlaced() const {
  if (placedW_ == rect().w) return;
  placedW_ = rect().w;
  (void)place(placedW_, places_);
}

IRect Legend::itemRect(size_t i) const noexcept {
  if (!cells_.empty()) return i < cells_.size() ? IRect{rect().x + cells_[i].x, rect().y + cells_[i].y, cells_[i].w, cells_[i].h} : IRect{};
  ensurePlaced();
  const Place& p = places_[i + 1];
  return {rect().x + p.x, rect().y + p.y, p.w, static_cast<int32_t>(std::lround(kRowH * (tree() != nullptr ? tree()->scale() : 1.0f)))};
}

IRect Legend::backRect() const noexcept {
  ensurePlaced();
  const Place& p = places_[0];
  return {rect().x + p.x, rect().y + p.y, p.w, static_cast<int32_t>(std::lround(kRowH * (tree() != nullptr ? tree()->scale() : 1.0f)))};
}

int Legend::hit(Vec2 p) const noexcept {
  if (!back_.empty() && backRect().contains(p)) return -1;
  for (size_t i = 0; i < items_.size(); ++i)
    if (itemRect(i).contains(p)) return static_cast<int>(i);
  return -2;
}

void Legend::hover(int i) {
  if (i == hover_) return;
  hover_ = i;
  markDirty();
  infoChanged();  // (Added has its own)
  if (onHover) onHover(i >= 0 ? items_[static_cast<size_t>(i)].track : doc::TrackId{});
}

void Legend::setLit(doc::TrackId t) {
  if (std::exchange(lit_, t) != t) markDirty();
}

void Legend::onHoverChanged(bool hovered) {
  if (!hovered) hover(-2);
}

Cursor Legend::cursorAt(Vec2 p) const { return hit(p) != -2 ? Cursor::Pointer : Cursor::Arrow; }

bool Legend::onPointer(const PointerEvent& e) {
  if (e.type == PointerType::Move) {
    hover(hit(e.pos));
    return false;
  }
  if (e.type != PointerType::Down || e.button != PointerButton::Left) return false;
  const int i = hit(e.pos);
  // The names may be others since the first click of a double-click: the second one is no click on what came under the pointer.
  const doc::TrackId at = i >= 0 ? items_[static_cast<size_t>(i)].track : doc::TrackId{};
  // (Nor on the group that stands where one was opened a moment ago: the way out takes a click of its own.)
  if (e.clickCount >= 2 && (i != -2) && (up_ || at != pressed_ || (i == -1) != pressedBack_)) return true;
  pressed_ = at, pressedBack_ = i == -1;
  if (i == -1) {
    if (onBack) onBack();
  } else if (i >= 0 && onPick) {
    const Item& it = items_[static_cast<size_t>(i)];
    const IRect r = itemRect(static_cast<size_t>(i));
    const float arrow = kArrow + kPadX;
    const bool onArrow = it.group && e.pos.x >= static_cast<float>(r.right()) - arrow * (tree() != nullptr ? tree()->scale() : 1.0f);
    if ((e.mods & (mod::kShift | mod::kCtrl)) != 0 && !onArrow && onChoose && onChoose(it.track, e.mods)) return true;
    // The second click of a double-click opens a group; on a track it is nothing more than the first one.
    if (e.clickCount == 2 && !it.group) return true;
    onPick(it.track, it.group && (onArrow || e.clickCount == 2));
  }
  return i != -2;
}

void Legend::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  if (th == nullptr) return;
  const FontId font = ctx.res.uiFonts != nullptr ? ctx.res.uiFonts->small : kNoFont;
  const auto px = [&](float v) { return ctx.scale.px(v); };
  const float radius = static_cast<float>(px(3.0f));
  auto arrow = [&](float cx, float cy, bool left, Rgba col) {
    const float h = static_cast<float>(px(3.5f)), d = left ? -1.0f : 1.0f;
    ctx.dl.addTriangleFilled({cx - 0.6f * h * d, cy - h}, {cx + 0.8f * h * d, cy}, {cx - 0.6f * h * d, cy + h}, col);
  };
  auto chip = [&](const IRect& r, Rgba fill) {
    if (alphaOf(fill) != 0) ctx.dl.addRoundedRectFilled(paint::inset(r, px(1.0f)).toRect(), radius, fill);
  };
  if (!back_.empty()) {
    const IRect r = backRect();
    chip(r, hover_ == -1 ? th->control.fillHover : th->control.fill);
    arrow(static_cast<float>(r.x + px(kPadX) + px(3.0f)), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h), true, th->text.primary);
    paint::text(ctx, font, r, back_, th->text.primary, TextAlign::Left, px(kPadX + kArrow), px(kPadX) - 1);
  }
  for (size_t i = 0; i < items_.size(); ++i) {
    const Item& it = items_[i];
    const IRect r = itemRect(i);
    if (!cells_.empty()) {
      paintHead(ctx, r, it, hover_ == static_cast<int>(i) || (lit_.valid() && lit_ == it.track), only_.valid() && only_ != it.track);
      continue;
    }
    const bool hovered = hover_ == static_cast<int>(i) || (lit_.valid() && lit_ == it.track), alone = only_.valid() && only_ == it.track, off = only_.valid() && !alone;
    if (alone || hovered) chip(r, alone ? th->control.fill : withAlpha(th->control.fill, 140));
    // The swatch runs from the colour of the lows to that of the highs.
    const float k = off ? 0.35f : it.sounds ? 1.0f : 0.5f;
    const Rgba lo = setAlpha(packed(rgbOf(rampAt(it.colour, 0.1f))), k), hi = setAlpha(packed(rgbOf(rampAt(it.colour, 0.9f))), k);
    const int32_t h = px(kSwatch), y = r.y + (r.h - h) / 2, x = r.x + px(kPadX);
    if (it.track == kAddedTrack) {  // no track's: a frame, not a grey track's square
      const int32_t line = std::max(1, px(1.5f));
      for (const int32_t at : {y, y + h - line}) ctx.dl.addRectFilledMultiColor(IRect{x, at, h, line}.toRect(), lo, hi, hi, lo);
      ctx.dl.addRectFilled(IRect{x, y + line, line, h - 2 * line}.toRect(), lo);
      ctx.dl.addRectFilled(IRect{x + h - line, y + line, line, h - 2 * line}.toRect(), hi);
    } else {
      ctx.dl.addRectFilledMultiColor(IRect{x, y, h, h}.toRect(), lo, hi, hi, lo);
    }
    if (!off) paintSwatchEdge(ctx, {x, y, h, h}, setAlpha(packed(rgbOf(rampAt(it.colour, 0.5f))), k), th->menu.fill);
    const Rgba text = off || !it.sounds ? th->text.disabled : th->text.primary;
    const int32_t right = px(kPadX) - 1 + (it.group ? px(kArrow) : 0);
    paint::text(ctx, font, r, it.name, hovered ? th->text.primary : text, TextAlign::Left, px(kPadX + kSwatch + 5.0f), right);
    if (it.group) arrow(static_cast<float>(r.right() - px(kPadX) - px(4.0f)), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h), false, hovered ? th->text.primary : th->text.secondary);
  }
}

// The head of a mixer's strip: its colour with the name on it, faded when it is not in the picture.
void Legend::paintHead(PaintContext& ctx, const IRect& r, const Item& it, bool lit, bool off) const {
  if (intersect(r, ctx.clip).empty()) return;
  const Theme& th = *ctx.res.theme;
  const Rgba fill = lerp(th.mixer.background, packed(rgbOf(it.colour)), off || it.out ? 0.3f : it.sounds ? 1.0f : 0.6f), ink = textOn(th, fill);
  const int32_t line = std::max(1, ctx.scale.px(1.0f));
  ctx.dl.addRectFilled(r.toRect(), lit ? th.text.primary : fill);
  if (lit) ctx.dl.addRectFilled(paint::inset(r, line).toRect(), fill);
  const int32_t arrow = ctx.scale.px(kArrow), left = ctx.scale.px(5.0f) + (up_ ? arrow : 0), right = ctx.scale.px(3.0f) + (it.group ? arrow : 0);
  if (ctx.res.uiFonts != nullptr) paint::text(ctx, ctx.res.uiFonts->bodyStrong, r, it.name, ink, TextAlign::Left, left, right);
  if (!it.group && !up_) return;
  const float h = static_cast<float>(ctx.scale.px(3.5f)), d = up_ ? -1.0f : 1.0f;
  const float x = static_cast<float>(up_ ? r.x + ctx.scale.px(8.0f) : r.right() - ctx.scale.px(8.0f)), y = static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h);
  ctx.dl.addTriangleFilled({x - 0.6f * h * d, y - h}, {x + 0.8f * h * d, y}, {x - 0.6f * h * d, y + h}, ink);
}

}  // namespace pq::views::visualizer
