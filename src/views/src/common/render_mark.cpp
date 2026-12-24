#include "render_mark.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "paint.h"
#include "pq/ui/theme.h"
#include "pq/views/view_context.h"

namespace pq::views {

using namespace pq::ui;

namespace {
// The service's errors begin with its name, for the log.
std::string plain(std::string_view why) {
  constexpr std::string_view kFrom = "freeze: ";
  if (why.starts_with(kFrom)) why.remove_prefix(kFrom.size());
  return std::string(why);
}
}  // namespace

RenderMark::RenderMark(ViewContext& ctx) : Widget("render-mark"), ctx_(ctx), renders_(ctx.renders()) {
  setHittable(false);
  renders_->listen(this);
}

// Between the title's colour and its ink, no further than kFaintContrast needs: the ink itself has 4.5 or more.
Rgba RenderMark::faintInk(Rgba ink, Rgba under) noexcept {
  float lo = 0.0f, hi = 1.0f;
  for (int k = 0; k < 8; ++k) {
    const float mid = 0.5f * (lo + hi);
    (contrastRatio(lerp(under, ink, mid), under) >= kFaintContrast ? hi : lo) = mid;
  }
  return lerp(under, ink, hi);
}

RenderMark::~RenderMark() { renders_->drop(this); }

IRect RenderMark::placeIn(const IRect& title, UiScale s, float right) noexcept {
  const int32_t side = std::min(title.h - 2 * s.px(2.0f), s.px(13.0f)), end = s.px(right);
  if (side < s.px(6.0f) || title.w < side + end + s.px(18.0f)) return {};  // (18: the fold triangle)
  return {title.right() - end - side, title.y + (title.h - side) / 2, side, side};
}

void RenderMark::show(doc::TrackId track, bool frozen, Rgba fill) {
  if (track_ != track) renders_->release(this);
  track_ = track;
  frozen_ = frozen;
  if (std::exchange(fill_, fill) != fill) markDirty();
  read();
}

void RenderMark::read() {
  Look now{Glyph::None, 0, frozen_};
  std::string tip;
  const auto under = [&](uint32_t percent) {
    now.glyph = Glyph::Filling;
    now.step = static_cast<uint8_t>(1 + std::min(percent, 100u) * (kFillSteps - 2) / 100);  // (full is for a render that plays)
    return std::to_string(percent) + " %";
  };
  if (frozen_) {
    const FreezeView& f = ctx_.freezeStatus(track_);
    switch (f.state) {
      case FreezeView::State::Rendering:
        if (f.waiting) {
          now.glyph = Glyph::Waiting;
          tip = "Frozen: waiting to be rendered (the track plays live meanwhile)";
        } else {
          tip = "Frozen: rendering " + under(static_cast<uint32_t>(std::lround(100.0f * std::clamp(f.progress, 0.0f, 1.0f)))) +
                " (the track plays live meanwhile)";
        }
        break;
      case FreezeView::State::Failed:
        now.glyph = Glyph::Failed;
        tip = "Freeze failed: " + plain(f.error) + " (the track plays live)";
        break;
      case FreezeView::State::Ready:
        now.glyph = Glyph::Playing;
        tip = "Frozen: the track plays its render (Unfreeze Track to edit it)";
        break;
      case FreezeView::State::None:
        now.glyph = Glyph::Playing;
        tip = "Frozen (Unfreeze Track to edit it)";
        break;
    }
  } else {
    const TrackRender& r = renders_->of(track_);
    switch (r.state) {
      case TrackRender::State::None:
      case TrackRender::State::Never: break;  // (RenderReason)
      case TrackRender::State::Waiting:
        now.glyph = Glyph::Waiting;
        tip = "Waiting to be flattened, to save CPU. It plays live until then.";
        break;
      case TrackRender::State::Rendering:
        if (r.percent == TrackRender::kUnknown) {
          now.glyph = Glyph::Turning;
          tip = "Being flattened in the background, to save CPU. It plays live until that is done.";
        } else {
          tip = "Being flattened in the background, to save CPU: " + under(r.percent) + ". It plays live until that is done.";
        }
        break;
      case TrackRender::State::Ready:
        now.glyph = Glyph::Ready;
        tip = "Flattened, but playing live right now. Its recording takes over while the song plays.";
        break;
      case TrackRender::State::Playing:
        now.glyph = Glyph::Playing;
        tip = "Flattened: its recording plays instead of the live track, which saves CPU. Select the track or change it and it plays live again.";
        break;
      case TrackRender::State::Failed:
        now.glyph = Glyph::Failed;
        tip = "Could not be flattened, it plays live: " + plain(r.why);
        break;
    }
  }
  tip_ = std::move(tip);
  const Look before = std::exchange(look_, now);
  if (look_ == before) return;
  if (period() <= 0.0) renders_->release(this);
  markDirty();  // (a clock is started by the paint, if the icon is on screen)
  if ((before.glyph != Glyph::None) != taken()) {
    setHittable(taken());
    if (onTaken) onTaken();
  }
}

// A frozen track's progress comes with ViewContext::pollFreeze, which has a clock of its own.
double RenderMark::period() const noexcept {
  if (look_.frozen) return 0.0;
  switch (look_.glyph) {
    case Glyph::Waiting: return kWaitSeconds;
    case Glyph::Filling: return kFillSeconds;
    case Glyph::Turning: return kTurnSeconds;
    default: return 0.0;
  }
}

void RenderMark::onTimer(uint32_t id) {
  if (id != timer_) return;
  timer_ = 0;
  if (period() <= 0.0 || tree() == nullptr) return;
  if (tree()->shownPart(*this, rect()).empty()) {  // scrolled away or hidden: the next paint starts it again
    renders_->release(this);
    return;
  }
  if (look_.glyph == Glyph::Turning) {
    turn_ = (turn_ + 1) % kTurnSteps;
    markDirty();
  }
  renders_->refresh(this);
  if (const double p = period(); p > 0.0 && timer_ == 0) timer_ = requestTimer(p);
}

void RenderMark::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  const IRect r = rect();
  if (r.empty() || !taken()) return;
  if (const double p = period(); p > 0.0 && timer_ == 0) timer_ = requestTimer(p);
  if (th == nullptr) return;
  DrawList& dl = ctx.dl;
  const Rgba under = !look_.frozen ? fill_ : look_.glyph == Glyph::Failed ? th->code.error : th->track.frozen;
  if (look_.frozen) dl.addRoundedRectFilled(r.toRect(), static_cast<float>(ctx.scale.px(2.0f)), under);
  const Rgba ink = textOn(*th, under);  // (the window's background, as it was, is as light as the badge in a light theme)
  const float side = static_cast<float>(std::min(r.w, r.h));
  const Vec2 c{static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)};
  const float thin = std::max(1.0f, static_cast<float>(ctx.scale.px(1.0f)));
  constexpr float kTwoPi = 2.0f * std::numbers::pi_v<float>;
  const auto ring = [&](float from, float part) {
    const float radius = 0.36f * side, w = 0.16f * side;
    dl.addCircleStroke(c, radius, withAlpha(ink, 80), w);
    dl.addArcStroke(c, radius, from, from + kTwoPi * part, ink, w);
  };
  switch (look_.glyph) {
    case Glyph::None: break;
    case Glyph::Waiting:
      for (const float x : {-0.31f, 0.0f, 0.31f}) dl.addCircleFilled({c.x + x * side, c.y}, 0.1f * side, ink);
      break;
    case Glyph::Filling: ring(-0.25f * kTwoPi, static_cast<float>(look_.step) / static_cast<float>(kFillSteps)); break;
    case Glyph::Turning: ring(kTwoPi * (static_cast<float>(turn_) / static_cast<float>(kTurnSteps) - 0.25f), 0.25f); break;
    case Glyph::Failed:
      if (!look_.frozen) {
        const float w = 0.16f * side;
        dl.addRoundedRectFilled({c.x - 0.5f * w, c.y - 0.42f * side, c.x + 0.5f * w, c.y + 0.12f * side}, 0.0f, ink);
        dl.addRoundedRectFilled({c.x - 0.5f * w, c.y + 0.26f * side, c.x + 0.5f * w, c.y + 0.42f * side}, 0.0f, ink);
        break;
      }
      [[fallthrough]];
    case Glyph::Playing: paint::snowflake(dl, c, (look_.frozen ? 0.36f : 0.46f) * side, look_.frozen ? thin : 2.0f * thin, ink); break;
    // (Not 1 px: its slanted arms would cover no pixel fully, and look fainter than that.)
    case Glyph::Ready: paint::snowflake(dl, c, 0.46f * side, 1.35f * thin, faintInk(ink, under)); break;
  }
}

RenderReason::RenderReason(ViewContext& ctx) : Widget("render-reason"), renders_(ctx.renders()) {
  setHittable(false);
  renders_->listen(this);
}

RenderReason::~RenderReason() { renders_->drop(this); }

void RenderReason::show(doc::TrackId track, bool frozen) {
  track_ = track;
  frozen_ = frozen;
  read();
}

void RenderReason::read() {
  const TrackRender& r = renders_->of(track_);
  if (!frozen_ && r.state == TrackRender::State::Never) tip_ = "Not flattened: " + r.why;
  else tip_.clear();
  setHittable(!tip_.empty());
}

}  // namespace pq::views
