#include "edge_filter.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "../common/paint.h"

namespace pq::views::visualizer {

using namespace pq::ui;

namespace {
constexpr Rgba kTint = rgba(120, 175, 255);  // (EqLines': what takes away)
constexpr float kDrawn = 28.0f;              // logical px around the pointer: what is written beside it, over or under a line
}  // namespace

void EdgeFilter::setRefusal(std::string why) {
  if (why == refusal_) return;
  refusal_ = std::move(why);
  said_.reset();
  if (!ready() && !press_) leave();
}

std::optional<EqLines::End> EdgeFilter::edgeAt(Vec2 p, const PlotMap& map) const noexcept {
  const float zone = kZone * map.scale, top = static_cast<float>(map.rect.y), bottom = static_cast<float>(map.rect.bottom());
  if (bottom - top < 4.0f * zone || p.x < static_cast<float>(map.rect.x) || p.x >= static_cast<float>(map.rect.right()) || p.y < top || p.y >= bottom) return std::nullopt;
  if (p.y < top + zone) return End::High;
  if (p.y >= bottom - zone) return End::Low;
  return std::nullopt;
}

const doc::PaintBand* EdgeFilter::under(Vec2 p, const PlotMap& map, std::optional<End>& edge) const noexcept {
  edge.reset();
  if (!ready()) return nullptr;
  bool other = false;
  const doc::PaintBand* b = lines_.filterUnder(p.y, map, &other);
  if (other) return nullptr;  // (a line that was drawn up to the edge can be taken back from there)
  edge = edgeAt(p, map);
  return edge ? lines_.filterAt(*edge) : b;
}

void EdgeFilter::point(std::optional<End> edge, doc::DeviceId band, const PlotMap* map, Vec2 at) {
  const bool same = edge == edge_;
  edge_ = edge;
  const float x = std::exchange(x_, at.x);
  lines_.setHand({band, at.x, !edge});
  if (!damage) return;
  if (!same) damage({});
  else if (map != nullptr && x != at.x && (edge || band.valid())) {
    const float reach = kDrawn * map->scale;
    damage({map->rect.x, static_cast<int32_t>(at.y - reach), map->rect.w, static_cast<int32_t>(2.0f * reach)});
  }
}

bool EdgeFilter::hover(Vec2 p, const PlotMap& map) {
  std::optional<End> edge;
  const doc::PaintBand* b = under(p, map, edge);
  if (!ready()) {
    // Why there is no handle, once for each time the pointer comes there.
    const std::optional<End> at = refusal_.empty() ? std::nullopt : edgeAt(p, map);
    if (std::exchange(said_, at) != at && at) ctx_.setStatus(std::string(EqLines::nameOf(*at)) + ": " + refusal_);
  }
  point(edge, b != nullptr ? b->id : doc::DeviceId{}, &map, p);
  return edge || b != nullptr;
}

void EdgeFilter::drag(const PointerEvent& e, const PlotMap& map) {
  Press& d = *press_;
  if (d.resting) {
    if (std::hypot(e.pos.x - d.at.x, e.pos.y - d.at.y) < EqLines::kSlip * map.scale) return;
    d.resting = false;  // (and all of the way counts)
  }
  d.y += (e.pos.y - d.lastY) * ((e.mods & mod::kShift) != 0 ? 0.1f : 1.0f);
  d.lastY = e.pos.y;
  // How far in it is.
  const float in = d.end == End::High ? d.y - static_cast<float>(map.rect.y) : static_cast<float>(map.rect.bottom()) - d.y;
  if (!d.out && in < kZone * map.scale) return;
  d.out = true;
  const bool gone = in <= kBack * map.scale;
  lines_.pullTo(gone ? std::nullopt : std::optional(static_cast<double>(map.hzAt(d.y))));
  const std::optional<End> edge = gone ? std::optional(d.end) : std::nullopt;
  point(edge, gone ? doc::DeviceId{} : lines_.selected(), &map, e.pos);
}

bool EdgeFilter::pointer(const PointerEvent& e, const PlotMap& map) {
  if (press_ && !lines_.pulling()) press_.reset();  // (it was taken back under the hand: undone, the track frozen or gone)
  if (e.type == PointerType::Move) {
    if (!press_) return hover(e.pos, map);
    drag(e, map);
    return true;
  }
  if (press_) {
    if (e.type == PointerType::Wheel) {
      if (lines_.selected().valid()) (void)lines_.slope(lines_.selected(), static_cast<double>(e.wheel.y));
    } else if (e.type == PointerType::Up && e.button == PointerButton::Left) {
      const Press d = *std::exchange(press_, std::nullopt);
      if (d.resting && lines_.pulling() && lines_.filterAt(d.end) == nullptr) {
        // A click: just inside, in this picture too.
        const float in = 2.0f * kZone * map.scale;
        const double hz = EqLines::kPulledHz[static_cast<size_t>(d.end)];
        lines_.pullTo(d.end == End::High ? std::min(hz, static_cast<double>(map.hzAt(static_cast<float>(map.rect.y) + in)))
                                         : std::max(hz, static_cast<double>(map.hzAt(static_cast<float>(map.rect.bottom()) - in))));
      }
      lines_.letGo();
      (void)hover(e.pos, map);
    }
    return true;  // (another button during the drag)
  }
  std::optional<End> edge;
  const doc::PaintBand* b = under(e.pos, map, edge);
  if (e.type == PointerType::Wheel) {
    if (b == nullptr || e.wheel.y == 0.0f || (e.mods & (mod::kCtrl | mod::kAlt | mod::kShift | mod::kSuper)) != 0) return false;
    return lines_.slope(b->id, static_cast<double>(e.wheel.y));
  }
  if (e.type != PointerType::Down) return false;
  if (e.button == PointerButton::Right) {
    if (b == nullptr) return false;
    (void)lines_.remove(b->id);
    (void)hover(e.pos, map);
    return true;
  }
  if (e.button != PointerButton::Left) return false;
  if (!edge && b == nullptr) {
    if (!lines_.inHand() && lines_.selected().valid()) lines_.select({});  // (else Delete would take away what was left long ago)
    return false;
  }
  const End end = edge ? *edge : *EqLines::endOf(*b);
  if (!lines_.pull(end, edge ? doc::DeviceId{} : b->id)) return true;
  press_ = Press{end, e.pos, e.pos.y, edge ? e.pos.y : map.yOfHz(static_cast<float>(b->frequency.at(0.0))), true, !edge};
  return true;
}

bool EdgeFilter::cancel() {
  if (!std::exchange(press_, std::nullopt)) return false;
  (void)lines_.cancel();
  leave();
  return true;
}

bool EdgeFilter::key(const KeyEvent& e) {
  const doc::PaintBand* b = lines_.inHand() ? nullptr : lines_.selectedBand();
  return b != nullptr && EqLines::endOf(*b) && lines_.key(e);
}

Cursor EdgeFilter::cursorAt(Vec2 p, const PlotMap& map) const {
  std::optional<End> edge;
  return press_ || under(p, map, edge) != nullptr || edge ? Cursor::ResizeNS : Cursor::Arrow;
}

void EdgeFilter::paint(PaintContext& ctx, const PlotMap& map) {
  if (!lines_.inHand()) lines_.marks = marks, lines_.middles = middles, lines_.paintFilters(ctx, map);
  if (!edge_ || map.rect.empty()) return;
  const bool top = *edge_ == End::High;
  const float x0 = static_cast<float>(map.rect.x), x1 = static_cast<float>(map.rect.right()), h = std::max(2.0f, std::round(3.0f * map.scale));
  const float y = static_cast<float>(top ? map.rect.y : map.rect.bottom()) - (top ? 0.0f : h);
  ctx.dl.addRectFilled({x0, y, x1, y + h}, withAlpha(kTint, press_ ? 240 : 200));
  const FontId font = ctx.res.uiFonts != nullptr ? ctx.res.uiFonts->small : kNoFont;
  if (ctx.res.text == nullptr || font == kNoFont) return;
  const doc::PaintBand* b = press_ && press_->out ? nullptr : lines_.filterAt(*edge_);
  const std::string text = b != nullptr ? EqLines::filterText(*b) : std::string(EqLines::nameOf(*edge_));
  const int32_t tall = ctx.scale.px(15.0f), pad = ctx.scale.px(5.0f), gap = ctx.scale.px(3.0f), w = ctx.res.text->measure(font, text) + 2 * pad, in = static_cast<int32_t>(h) + gap;
  const int32_t left = map.rect.x + gap, right = std::max(left, map.rect.right() - gap - w), beside = static_cast<int32_t>(x_) + ctx.scale.px(14.0f);
  const IRect box{std::clamp(beside <= right ? beside : beside - w - ctx.scale.px(28.0f), left, right), top ? map.rect.y + in : map.rect.bottom() - in - tall, w, tall};
  ctx.dl.addRoundedRectFilled(box.toRect(), static_cast<float>(ctx.scale.px(3.0f)), rgba(12, 12, 14, 200));
  (void)paint::text(ctx, font, box, text, kTint, TextAlign::Left, pad, 0);
}

}  // namespace pq::views::visualizer
