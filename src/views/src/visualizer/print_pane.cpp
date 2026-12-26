#include "print_pane.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <utility>

#include "../common/paint.h"
#include "../common/playhead_pace.h"
#include "../meta/stereo_ribbon.h"
#include "pq/core/grid.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/lines.h"
#include "turn_view.h"

namespace pq::views::visualizer {

using namespace pq::ui;
using dsp::PrintStore;
namespace am = arrangement_metrics;

namespace {

constexpr double kColumn = static_cast<double>(PrintStore::kColumnTicks);
constexpr double kMaxColumnPx = 32.0;   // device px a grid column may take: there is nothing finer to see
constexpr double kMinNodePx = 0.5;      // and the coarsest columns are never packed closer than this
constexpr double kReach = 2.0;          // seconds behind the playhead the analysis may still be printing at
constexpr double kShortFrame = 0.010;   // seconds: a display that wants the next one sooner
constexpr double kJump = 0.25;          // … the playhead moves between two looks at most, unless it jumped
constexpr double kEndPx = 2.0;          // device px from the end of the stretch to a playhead that stays there
constexpr float kClickSlop = 3.0f;
constexpr Rgba kGround = signal_theme::kBackground;

// The theme's line colours are made for its own grounds; the picture's is dark in every theme.
Rgba onGround(Rgba c) noexcept { return contrastRatio(c, kGround) >= 4.5 ? c : rgba(236, 236, 230); }

// The pane's time as the arrangement's ruler draws and works on it.
class PaneAxis final : public arrangement::RulerAxis {
public:
  PaneAxis(PrintPane& p, ViewContext& ctx) : p_(p), ctx_(ctx) {}
  ViewContext& context() const override { return ctx_; }
  const doc::Project& project() const override { return *ctx_.doc(); }
  float x0() const override { return static_cast<float>(p_.plotRect().x); }
  double origin() const override { return p_.originTick(); }
  double devicePxPerTick() const override { return p_.devicePxPerTick(); }
  double pxPerTick() const override { return p_.pxPerTick(); }
  IRect range() const override { return p_.plotRect(); }
  void setTimeView(double origin, double pxPerTick) override { p_.setTimeView(origin, pxPerTick); }
  void zoomAt(float x, double factor) override { p_.zoomAt(x, factor); }
  void scrollByPx(double px) override { p_.scrollByPx(px); }
  void locateAt(Ticks t, bool snap) override {
    ctx_.jumpTo(snap ? p_.snapped(static_cast<double>(t), mod::kNone) : std::max<Ticks>(0, t));
  }
  std::optional<Ticks> playhead() const override { return p_.playhead(); }
  Widget* focusTarget() override { return &p_; }
  float numbersEnd() const override { return p_.numbersEnd(); }

private:
  PrintPane& p_;
  ViewContext& ctx_;
};

}  // namespace

// ---- the picture ---------------------------------------------------------------------------------------------------------

class PrintPane::Plot final : public Control {
public:
  explicit Plot(PrintPane& p) : Control("picture"), p_(p) {
    setInfo("Spectrogram",
            "Every track's sound over the song, each in its own colour: the brighter, the louder. It fills in as the song plays. "
            "Faded parts under a yellow line are older than the track's last edit, hatched parts have not been played yet, or so much was played since "
            "that they had to be forgotten: play them again. Point at a sound "
            "to read whose it is. Click to set where playback "
            "starts. Paint over a sound to read which tracks are in it: Shift adds, Alt + drag changes the brush's size, Region draws around it. Ctrl+wheel zooms in time, Ctrl+Alt+wheel in frequency; Shift+wheel and wheel scroll. "
            "Drag in from the bottom edge for a high-pass filter, from the top edge for a low-pass filter. "
            "Drag with the middle button to move it, with the right one to turn it into the landscape that 3D shows. Z, or a double-click of the middle button, shows the whole song, X goes back. "
            "It lies still while the playhead goes through it; Follow Playhead lets the song run under the playhead instead.");
  }
  void paint(PaintContext& ctx) override { p_.paintPlot(ctx); }
  void onHoverChanged(bool hovered) override {
    if (hovered) return;
    p_.toolsLeave();
    p_.pointer_.reset();
    p_.readPointer();
  }
  void onFocusChanged(bool) override {}
  void onCaptureLost() override {
    if (p_.turn_->pulling()) (void)p_.turn_->cancel();
    (void)p_.cancelGesture();
    p_.over_ = false;
  }
  bool onKey(const KeyEvent& e) override { return e.down && e.key == key::kEscape && p_.cancelGesture(); }  // (it holds the pointer)
  Cursor cursorAt(Vec2 at) const override {
    if (p_.turn_->byHand()) return Cursor::Move;
    return p_.toolCursor(at, Control::cursorAt(at));
  }
  bool onPointer(const PointerEvent& e) override {
    if (e.type == PointerType::Down) p_.wheeledAt_.reset();
    // The right button's drag turns it, whatever is in hand; its click is the tool's (TurnView::pull).
    if (p_.turn_->pulling() || (e.type == PointerType::Down && e.button == PointerButton::Right && p_.holder_ == nullptr && !p_.over_)) {
      if (UiTree* t = tree(); t != nullptr && e.type == PointerType::Down) t->setFocus(&p_);
      p_.turn_->pull(e);
      return true;
    }
    if (e.type == PointerType::Down && e.button == PointerButton::Middle && e.clickCount == 2) {
      p_.fitSong();
      p_.setRows(0.0, kRows);
      return true;
    }
    const bool took = !p_.wheelsOn(e) && p_.toolPointer(e, p_.plotMap());
    if (e.type != PointerType::Wheel) {
      if (took && e.type != PointerType::Up) p_.pointer_.reset();
      else p_.pointer_ = e.pos;
      p_.readPointer();
    }
    if (took) return true;
    if (e.type == PointerType::Down && e.button == PointerButton::Left) {
      if (UiTree* t = tree()) t->setFocus(&p_);
      p_.ctx_.placeStart(p_.snapped(p_.tickAtX(e.pos.x), e.mods));
      return true;
    }
    if (e.type != PointerType::Wheel) return e.type == PointerType::Up && e.button == PointerButton::Left;
    p_.wheel(e);
    return true;
  }

private:
  PrintPane& p_;
};

// ---- the frequency axis --------------------------------------------------------------------------------------------------

class PrintPane::Axis final : public Control {
public:
  explicit Axis(PrintPane& p) : Control("frequency"), p_(p) {
    setInfo("Frequency",
            "Drag up or down to scroll, sideways to zoom around the pressed frequency; the wheel zooms about the pointer. "
            "Double-click: 20 Hz to 20 kHz.");
    setCursor(Cursor::ResizeNS);
  }
  void onHoverChanged(bool) override {}
  void paint(PaintContext& ctx) override {
    paintFreqAxis(ctx, rect(), static_cast<double>(dsp::sourceRowHz(static_cast<float>(p_.row0_))), static_cast<double>(dsp::sourceRowHz(static_cast<float>(p_.row1_))),
                  [&](double hz) { return p_.yOfRow(static_cast<double>(dsp::sourceRowOf(static_cast<float>(hz)))); });
  }
  bool onPointer(const PointerEvent& e) override {
    const float scale = tree() ? tree()->scale() : 1.0f;
    switch (e.type) {
      case PointerType::Down:
        if (e.button != PointerButton::Left) return false;
        if (UiTree* t = tree()) t->setFocus(&p_);
        if (e.clickCount == 2) {
          p_.setRows(0.0, kRows);
          return true;
        }
        press_ = e.pos;
        row_ = p_.rowAtY(e.pos.y);
        seen_ = p_.row1_ - p_.row0_;
        pressed_ = true;
        return true;
      case PointerType::Move: {
        if (!pressed_) return false;
        // The pressed frequency stays under the pointer (as the ruler's drag, turned by 90°).
        const float dx = (e.pos.x - press_.x) / scale;
        const double seen = std::clamp(seen_ * std::exp(-0.01 * static_cast<double>(std::fabs(dx) < kClickSlop ? 0.0f : dx)), kMinRows, double{kRows});
        const IRect r = p_.plotRect();
        const double u = (static_cast<double>(r.bottom()) - static_cast<double>(e.pos.y)) / std::max(1, r.h);
        p_.setRows(row_ - u * seen, row_ + (1.0 - u) * seen);
        return true;
      }
      case PointerType::Up: {
        const bool was = pressed_;
        pressed_ = false;
        return was;
      }
      case PointerType::Wheel:
        if ((e.mods & mod::kShift) != 0) return false;
        p_.zoomRowsAt(e.pos.y, std::pow(1.15, static_cast<double>(e.wheel.y)));
        return true;
      default: return false;
    }
  }
  void onCaptureLost() override { pressed_ = false; }

private:
  PrintPane& p_;
  bool pressed_ = false;
  Vec2 press_{};
  double row_ = 0.0, seen_ = kRows;
};

// ---- the pane ------------------------------------------------------------------------------------------------------------

PrintPane::PrintPane(ViewContext& ctx, VisualizerPort& port) : Widget("spectrogram"), ctx_(ctx), port_(port) {
  setLayout(LayoutKind::Custom);
  setFocusable(true);
  plot_ = &add<Plot>(*this);
  axis_ = &add<Axis>(*this);
  ruler_ = &add<arrangement::Ruler>(std::make_unique<PaneAxis>(*this, ctx), "ruler");
  turn_ = &add<TurnView>(ctx, port, *this, picture_);  // (over all of it)
  runs_ = &add<Toggle>("follow-playhead", "Follow Playhead", ToggleStyle::Accent, ctx.viewPrefs().visualizerRuns);
  runs_->setInfo("Follow Playhead",
                 "The playhead stays where it is and the song runs under it, flat and turned. Off: the song lies still and the playhead goes through it, page by page. "
                 "A loop that fits into the view lies still either way, so you can draw on it while it plays.");
  runs_->onToggle = [this](bool on) {
    ViewPrefs p = ctx_.viewPrefs();
    p.visualizerRuns = on;
    ctx_.setViewPrefs(p);
    slip_ = slid_ = 0.0, aside_ = -1.0, ran_ = false;
    turn_->wake();
  };
  ahead_ = &add<Toggle>("ahead", "Ahead", ToggleStyle::Accent, ctx.viewPrefs().visualizerAhead);
  ahead_->setInfo("Ahead",
                  "While the song plays, what comes after the playhead is there too: as it was printed last, with the EQ as it is now. Paint on it, and hear it when "
                  "the song gets there. Empty where nothing was played yet. Off: only what was heard.");
  ahead_->onToggle = [this](bool on) {
    ViewPrefs p = ctx_.viewPrefs();
    p.visualizerAhead = on;
    ctx_.setViewPrefs(p);
    turn_->comesIn(), turn_->wake(), requestFrame();
  };
  for (Toggle* t : {runs_, ahead_}) t->setFocusable(false);
  // It opens on what the arrangement shows.
  const ViewContext::TimeWindow& w = ctx.timeWindow();
  origin_ = std::max(0.0, w.start);
  openSpan_ = w.span;
  viewSub_ = ctx.observe([this](uint32_t bits) {
    if ((bits & view_change::kTransport) != 0) refreshTransport();
  });
  docSub_ = ctx.subscribe([this](const doc::StoreEvent&) { ruler_->markDirty(); });  // the loop brace, locators, signatures
}

PrintPane::~PrintPane() = default;

void PrintPane::arrange(LayoutPass& pass) {
  const IRect r = rect();
  const int32_t axis = pass.px(kAxisW), ruler = pass.px(am::kRulerHeight);
  const IRect plot{r.x + axis, r.y + ruler, std::max(0, r.w - axis), std::max(0, r.h - ruler)};
  pass.place(*ruler_, {plot.x, r.y, plot.w, std::min(ruler, r.h)});
  pass.place(*plot_, plot);
  pass.place(*axis_, {r.x, r.y, std::min(axis, r.w), r.h});
  pass.place(*turn_, r);
  int32_t right = r.right() - pass.px(kSwitchEdge);
  for (const auto& [t, wide] : {std::pair{ahead_, kAheadW}, std::pair{runs_, kRunsW}}) {
    right -= pass.px(wide);
    pass.place(*t, {right, r.y + pass.px(kSwitchY), pass.px(wide), pass.px(kSwitchH)});
    right -= pass.px(kSwitchGap);
  }
  if (openSpan_ > 0.0 && plot.w > 0) setTimeView(origin_, static_cast<double>(plot.w) / static_cast<double>(pass.scale()) / std::exchange(openSpan_, 0.0));
  if (!marker_) refreshTransport();
  if (onMapped) onMapped();
  turn_->wake();
  catchUp();
}

void PrintPane::catchUp() {
  if (pending_ || away_) printsChanged();
  else if (lift_.moving()) requestFrame();  // (it stood still while a window lay over it)
  if (!away_) return;
  if (playTimer_ == 0) {  // it stands still
    away_ = false;
  } else {
    cancelTimer(playTimer_);
    playTimer_ = requestTimer(0.0);
  }
}

IRect PrintPane::plotRect() const noexcept { return plot_->rect(); }
IRect PrintPane::axisRect() const noexcept { return axis_->rect(); }

double PrintPane::devicePxPerTick() const noexcept { return pxPerTick_ * static_cast<double>(tree() ? tree()->scale() : 1.0f); }

float PrintPane::xOfTick(double tick) const noexcept {
  return static_cast<float>(static_cast<double>(plot_->rect().x) + (tick - origin_) * devicePxPerTick());
}
double PrintPane::tickAtX(float x) const noexcept { return origin_ + (static_cast<double>(x) - static_cast<double>(plot_->rect().x)) / devicePxPerTick(); }

float PrintPane::yOfRow(double row) const noexcept {
  const IRect r = plot_->rect();
  return static_cast<float>(static_cast<double>(r.bottom()) - (row - row0_) / (row1_ - row0_) * static_cast<double>(r.h));
}
double PrintPane::rowAtY(float y) const noexcept {
  const IRect r = plot_->rect();
  return row0_ + (static_cast<double>(r.bottom()) - static_cast<double>(y)) / std::max(1, r.h) * (row1_ - row0_);
}

Ticks PrintPane::snapped(double tick, Mods mods) const {
  const auto t = std::max<Ticks>(0, static_cast<Ticks>(std::llround(tick)));
  if (mod::snapFree(mods)) return t;
  return std::max<Ticks>(0, Grid(ctx_.grid(), ctx_.doc()->timeline->sigMap, pxPerTick_).snap(t));
}

void PrintPane::setTimeView(double origin, double pxPerTick) {
  if (!std::isfinite(origin) || !std::isfinite(pxPerTick) || !(pxPerTick > 0.0)) return;
  if (!gliding_) glide_.reset();
  const double scale = tree() ? static_cast<double>(tree()->scale()) : 1.0;
  const double lo = kMinNodePx / (kColumn * PrintStore::span(PrintStore::kLevels - 1)) / scale, hi = kMaxColumnPx / kColumn / scale;
  const double zoom = std::clamp(pxPerTick, lo, hi);
  // Past a limit (a ruler drag that goes on): the place that would have stayed under the pointer still does.
  if (zoom != pxPerTick) {
    const double per = 1.0 / pxPerTick_ - 1.0 / pxPerTick;
    if (std::fabs(per) > 0.0) {
      const double x = (origin - origin_) / per;
      origin = origin_ + x / pxPerTick_ - x / zoom;
    }
  }
  origin = std::clamp(origin, 0.0, static_cast<double>(doc::kMaxTicks / 2));
  if (origin == origin_ && zoom == pxPerTick_) return;
  origin_ = origin;
  pxPerTick_ = zoom;
  if (!gliding_) ++(paging_ ? paged_ : moved_);
  if (!paging_) {  // the user's view wins (BR.E)
    followStart_ = followHeld_ = false;
    slip_ = slid_ = 0.0;
    const bool there = playhead_ && std::fabs(static_cast<double>(*playhead_) - origin_ - placeOfPlayhead()) * devicePxPerTick() <= kEndPx;  // (a zoom about the playhead)
    aside_ = there || tree() == nullptr ? -1.0 : tree()->now();
  }
  markTimeDirty(paging_ && ran_);
}

// `step`: the song's, under the playhead: nothing that stands beside a place of it goes along, nor is all of it looked at again.
void PrintPane::markTimeDirty(bool step) {
  if (!step && lift_.on()) printsChanged();  // (something else of it is in view)
  turn_->wake();
  ruler_->markDirty();
  plot_->markDirty();
  readPointer();
  if (!step && onMapped) onMapped();
}

void PrintPane::zoomAt(float x, double factor) {
  if (!(factor > 0.0)) return;
  if (runs() && playhead_ && inView(static_cast<double>(*playhead_))) x = xOfTick(static_cast<double>(*playhead_));  // (it stays where it is, also in a loop that stands)
  const double tick = tickAtX(x), zoom = pxPerTick_ * factor;
  const double device = zoom * static_cast<double>(tree() ? tree()->scale() : 1.0f);
  setTimeView(tick - (static_cast<double>(x) - static_cast<double>(plot_->rect().x)) / device, zoom);
}

void PrintPane::scrollByPx(double px) { setTimeView(origin_ + px / devicePxPerTick(), pxPerTick_); }

void PrintPane::fitSong() {
  const IRect r = plot_->rect();
  if (r.w <= 0) return;
  if (zoomStack_.size() == 16) zoomStack_.erase(zoomStack_.begin());
  zoomStack_.push_back({origin_, pxPerTick_});
  const doc::Project& p = *ctx_.doc();
  Ticks end = p.loop.end;
  auto walk = [&](auto&& self, const std::vector<doc::TrackPtr>& tracks) -> void {
    for (const doc::TrackPtr& t : tracks) {
      for (const doc::ClipSlot& c : t->clips) end = std::max(end, c.end());
      self(self, t->children);
    }
  };
  walk(walk, p.tracks);
  end = std::max(end, 2 * kTicksPerWhole);
  setTimeView(0.0, static_cast<double>(r.w) / static_cast<double>(tree() ? tree()->scale() : 1.0f) / (static_cast<double>(end) * 1.01));
}

bool PrintPane::zoomBack() {
  if (zoomStack_.empty()) return false;
  const Saved v = zoomStack_.back();
  zoomStack_.pop_back();
  setTimeView(v.origin, v.pxPerTick);
  return true;
}

void PrintPane::setRows(double a, double b) {
  if (!std::isfinite(a) || !std::isfinite(b)) return;
  if (!gliding_) glide_.reset();
  const double seen = std::clamp(b - a, kMinRows, double{kRows});
  a = std::clamp(a, 0.0, double{kRows} - seen);
  if (a == row0_ && a + seen == row1_) return;
  row0_ = a;
  row1_ = a + seen;
  if (turn_->on()) turn_->markDirty();
  plot_->markDirty();
  readPointer();
  axis_->markDirty();
  if (onMapped) onMapped();
}

// ---- the way back (VS.32) --------------------------------------------------------------------------------------------------

PrintPane::Place PrintPane::place() const { return glide_ ? glide_->to : Place{origin_, pxPerTick_, row0_, row1_, zoomStack_}; }

void PrintPane::goTo(const Place& to) {
  if (to == place()) return;
  glide_ = Glide{{origin_, pxPerTick_, row0_, row1_, {}}, to};
  zoomStack_ = to.back;
  if (onScreen(*this)) requestFrame();
  else glide(HUGE_VAL);
}

void PrintPane::glide(double now) {
  if (glide_->since < 0.0) glide_->since = now;
  const Place &a = glide_->from, &b = glide_->to;
  const double way = std::isinf(now) ? 1.0 : std::clamp((now - glide_->since) / kGlide, 0.0, 1.0), s = way * way * (3.0 - 2.0 * way);
  const auto at = [s](double from, double to) { return from + (to - from) * s; };
  gliding_ = true;
  if (way >= 1.0) {
    setTimeView(b.origin, b.pxPerTick);
    setRows(b.row0, b.row1);
    glide_.reset();
  } else {
    // About the place that stays where it is; without a zoom there is none.
    const double by = std::log(b.pxPerTick / a.pxPerTick), zoom = a.pxPerTick * std::exp(by * s);
    const double stays = std::fabs(by) > 1e-3 ? (a.origin * a.pxPerTick - b.origin * b.pxPerTick) / (a.pxPerTick - b.pxPerTick) : 0.0;
    setTimeView(std::fabs(by) > 1e-3 ? stays - (stays - a.origin) * a.pxPerTick / zoom : at(a.origin, b.origin), zoom);
    setRows(at(a.row0, b.row0), at(a.row1, b.row1));
    requestFrame();
  }
  gliding_ = false;
}

void PrintPane::zoomRowsAt(float y, double factor) {
  if (!(factor > 0.0)) return;
  const double row = rowAtY(y), seen = std::clamp((row1_ - row0_) / factor, kMinRows, double{kRows});
  const double u = (row - row0_) / (row1_ - row0_);
  setRows(row - u * seen, row + (1.0 - u) * seen);
}

void PrintPane::scrollRowsByPx(double px) {
  const double rows = px * (row1_ - row0_) / std::max(1, plot_->rect().h);
  setRows(row0_ + rows, row1_ + rows);
}

void PrintPane::wheel(const PointerEvent& e) {
  if (turn_->on()) {  // (over the highlight's card: the picture under it is the turned one)
    (void)turn_->onPointer(e);
    return;
  }
  wheeledAt_ = e.pos, wheeledBy_ = e.mods;
  const float step = 48.0f * (tree() ? tree()->scale() : 1.0f);
  if ((e.mods & mod::kCtrl) != 0 && (e.mods & mod::kAlt) != 0) zoomRowsAt(e.pos.y, std::pow(1.15, static_cast<double>(e.wheel.y)));
  else if ((e.mods & mod::kCtrl) != 0) zoomAt(e.pos.x, std::pow(1.25, static_cast<double>(e.wheel.y)));
  else if ((e.mods & mod::kShift) != 0 || e.wheel.x != 0.0f) scrollByPx(static_cast<double>((e.wheel.x != 0.0f ? e.wheel.x : -e.wheel.y) * step));
  else scrollRowsByPx(static_cast<double>(e.wheel.y * step));
}

bool PrintPane::wheelsOn(const PointerEvent& e) const noexcept {
  const float reach = TurnView::kSlop * (tree() ? tree()->scale() : 1.0f);
  return e.type == PointerType::Wheel && wheeledAt_ && holder_ == nullptr && !over_ && e.mods == wheeledBy_ && std::fabs(e.pos.x - wheeledAt_->x) < reach &&
         std::fabs(e.pos.y - wheeledAt_->y) < reach;
}

bool PrintPane::panBegin(Vec2 pos) {
  if (turn_->on()) return turn_->panBegin(pos);
  panOn_ = true;
  panWay_ = {0.0f, 0.0f};
  panOrigin_ = panSetOrigin_ = origin_;
  panRow0_ = panSetRow0_ = row0_;
  return true;
}

void PrintPane::panBy(Vec2 d) {
  if (!panOn_) {
    if (turn_->on()) turn_->panBy(d);
    return;
  }
  if (origin_ != panSetOrigin_ || row0_ != panSetRow0_) {  // the wheel moved it meanwhile: it goes on from there
    panWay_ = {0.0f, 0.0f};
    panOrigin_ = origin_;
    panRow0_ = row0_;
  }
  toolsLeave();  // (nothing is pointed at until the pointer moves by itself again)
  if (pointer_) pointer_.reset(), readPointer();
  panWay_.x += d.x;
  panWay_.y += d.y;
  setTimeView(std::max(0.0, panOrigin_ - static_cast<double>(panWay_.x) / devicePxPerTick()), pxPerTick_);
  const double seen = row1_ - row0_, a = panRow0_ + static_cast<double>(panWay_.y) * seen / std::max(1, plot_->rect().h);
  setRows(a, a + seen);
  panSetOrigin_ = origin_;
  panSetRow0_ = row0_;
}

void PrintPane::panEnd() {
  if (!std::exchange(panOn_, false) && turn_->on()) turn_->panEnd();
}

bool PrintPane::cancelDrag() { return turn_->cancel() || cancelGesture() || ruler_->cancelDrag(); }

void PrintPane::turned(bool on) {
  if (on) {
    pointer_.reset();
    readPointer();
  }
  mark();
  markDirty();
  plot_->markDirty();
  axis_->markDirty();
  ruler_->markDirty();
  if (!on) printsChanged();  // (what changed since was only looked at where the box was)
  if (!on && onMapped) onMapped();
}

// ---- the tools -----------------------------------------------------------------------------------------------------------

PlotMap PrintPane::plotMap() const noexcept {
  PlotMap m;
  m.rect = plot_->rect();
  m.tick0 = origin_;
  m.ticksPerPx = 1.0 / devicePxPerTick();
  m.row0 = row0_;
  m.row1 = row1_;
  m.scale = tree() ? tree()->scale() : 1.0f;
  return m;
}

void PrintPane::hold(PlotTool*& place, PlotTool* tool) {
  if (tool == place) return;
  if (PlotTool* const was = place; was != nullptr) {
    if (holder_ == was) (void)cancelGesture();
    if (place != was) return;  // (what it had begun went back, the window heard of it and has put the right one in already)
    place->leave();
    place->damage = nullptr, place->wordChanged = nullptr;
  }
  place = tool;
  if (&place == &tool_ && tool != nullptr && highlight_ != nullptr) highlight_->leave();  // (its ring: another one is in hand)
  if (tool != nullptr) {
    tool->damage = [this](const IRect& part) { damagePlot(part); }, tool->marks = marks_, tool->middles = middles_;
    tool->wordChanged = [this] { turn_->on() ? turn_->wake() : readPointer(); };
  }
  plot_->markDirty();
  if (turn_->on()) turn_->markDirty();
}

void PrintPane::setMarks(MarkLook look, doc::DeviceId lines, bool middles) {
  middles = middles && look != MarkLook::Off;
  if (look == marks_ && lines == markedLines_ && middles == middles_) return;
  const bool drawn = look != marks_ || middles != middles_;
  marks_ = look, markedLines_ = lines, middles_ = middles;
  for (PlotTool* t : {tool_, edges_})
    if (t != nullptr) t->marks = look, t->middles = middles;
  if (drawn) plot_->markDirty(), turn_->markDirty();  // (what the tools draw themselves is not in the picture)
  mark();
}

void PrintPane::mark() {
  // (Turned, the steep land would tear a map's lines: it has the cloud instead.)
  const bool turned = turn_->on();
  const EqMarks::What to{turned && marks_ == MarkLook::Contours ? MarkLook::Cloud : marks_, marks_ != MarkLook::Off || turned, markedLines_};
  if (to == picture_.marks()) return;
  picture_.setMarks(to);
  plot_->markDirty();
  if (turn_->on()) turn_->wake(), turn_->markDirty();
  printsChanged();
}

void PrintPane::damagePlot(const IRect& part) {
  if (turn_->on()) turn_->wake(), turn_->markDirty();  // (a highlight that went, an edit)
  if (part.empty()) {
    plot_->markDirty();
    return;
  }
  UiTree* t = tree();
  const IRect r = intersect(part, plot_->rect());
  if (t != nullptr && !r.empty() && visible()) t->damage().add(r.toRect());
}

// Every event over the picture, and of a press that began there. True: a tool's.
bool PrintPane::toolPointer(const PointerEvent& e, const PlotMap& map, bool turned) {
  if (over_ || holder_ != nullptr) {
    if (holder_ != nullptr && e.type == PointerType::Move && holder_->placing()) {
      turned ? turn_->wake() : requestFrame();
      if (moves_.keep(e)) {
        movesMap_ = map;
        return true;
      }
    } else {
      lastMove(false);
    }
    const bool took = holder_ != nullptr && holder_->pointer(e, map);
    if (e.type != PointerType::Wheel) heldAt_ = e;
    if (e.type == PointerType::Up && e.button == held_) {
      holder_ = nullptr;
      over_ = false;
    }
    return took || e.type != PointerType::Wheel;  // (a wheel the tool leaves zooms and scrolls under its gesture)
  }
  const bool foremost = tool_ != nullptr && tool_->foremost();
  if (foremost && edges_ != nullptr) edges_->leave();
  for (PlotTool* t : {edges_, tool_, highlight_}) {
    if (t == nullptr || (t == edges_ && (turned || foremost)) || (t == highlight_ && (turned ? turn_->hand() != t : tool_ != nullptr)) || !t->pointer(e, map)) continue;
    if (e.type == PointerType::Move && t == edges_)
      for (PlotTool* o : {tool_, highlight_})
        if (o != nullptr) o->leave();
    if (e.type == PointerType::Down) {
      holder_ = t;
      held_ = e.button;
      heldAt_ = e;
      (void)moves_.last();
      if (UiTree* u = tree()) u->setFocus(this);
    }
    return true;
  }
  return false;
}

Cursor PrintPane::toolCursor(Vec2 at, Cursor none) const {
  const PlotMap map = plotMap();
  if (edges_ != nullptr && holder_ == nullptr && !turn_->on() && !(tool_ != nullptr && tool_->foremost()))
    if (const Cursor c = edges_->cursorAt(at, map); c != Cursor::Arrow) return c;
  const PlotTool* t = toolAt();
  return t != nullptr ? t->cursorAt(at, map) : none;
}

void PrintPane::toolsLeave() {
  for (PlotTool* t : {edges_, tool_, highlight_})
    if (t != nullptr && t != holder_) t->leave();
}

bool PrintPane::cancelGesture() {
  if (holder_ == nullptr) return false;
  PlotTool* t = std::exchange(holder_, nullptr);
  over_ = true;
  (void)moves_.last();
  (void)t->cancel();
  turn_->on() ? turn_->wake() : readPointer();  // (nothing is painted any more: no box says so)
  return true;
}

// ---- what is under the pointer -------------------------------------------------------------------------------------------

namespace {
std::string decibels(float db) {
  char buf[24];
  std::snprintf(buf, sizeof buf, "\xE2\x88\x92%.0f dB", static_cast<double>(std::fabs(db)));
  return buf;
}
}  // namespace

std::optional<uint32_t> PrintPane::tell(Vec2 at, const PlotMap& map, std::vector<PointerLine>& lines) {
  std::optional<uint32_t> strongest;
  const float reach = kPointedPx * map.scale;
  const auto level = static_cast<uint32_t>(std::max(0, picture_.level()));
  const auto c0 = static_cast<int64_t>(std::max(0.0, std::floor(map.tickAt(at.x - reach) / kColumn))), c1 = static_cast<int64_t>(std::max(0.0, std::floor(map.tickAt(at.x + reach) / kColumn))) + 1;
  const auto rowIn = [](double v) { return static_cast<uint32_t>(std::clamp(v, 0.0, static_cast<double>(kRows - 1))); };
  const uint32_t r0 = rowIn(map.rowAt(at.y + reach)), r1 = rowIn(map.rowAt(at.y - reach)) + 1;
  struct Heard {
    const PrintPicture::Source* source = nullptr;
    float db = -1e9f;  // through the EQs of now, as it is drawn
  } first, second;
  float amplitudes = 0.0f, apart = 0.0f;  // of all of them there (SumMixer::otherShare)
  const uint32_t here = rowIn(map.rowAt(at.y));
  const bool hidden = map.tickAt(at.x) >= seenTo();
  const PrintStore::View view = port_.prints().view(false);
  const auto loudest = [&](uint32_t number, uint32_t& revision, float& pan, int64_t from, int64_t to) {
    uint8_t most = 0;
    view.blocks(number, from, to, level, [&](const PrintStore::Block& b) {
      if (!b.cells) return;
      const int64_t each = PrintStore::span(b.level);
      for (int64_t k = std::max<int64_t>(0, (from - b.column) / each); k < b.columns && b.column + k * each < to; ++k)
        for (uint32_t row = r0; row < r1; ++row)
          if (const size_t cell = static_cast<size_t>(k) * kRows + row; b.levels[cell] > most)
            most = b.levels[cell], revision = b.revisions[k].load(std::memory_order_relaxed), pan = PrintStore::panOf(b.pans[cell]);
    });
    return most;
  };
  const int64_t in0 = c0 - picture_.earlier(map.tickAt(at.x), kColumn), in1 = in0 + (c1 - c0);  // where the parts are read
  const double t0 = static_cast<double>(in0) * kColumn, t1 = static_cast<double>(in1) * kColumn;
  const PrintPicture::Chain& chain = picture_.chain();
  doc::SideGains sides;  // (what the chain's panning since makes of it)
  const float through = chain.gain != PrintPicture::Chain::kNone ? picture_.chainDb(port_.prints(), view, in0, in1, here, sides) : 0.0f;
  for (const PrintPicture::Source& s : hidden ? std::span<const PrintPicture::Source>() : std::span<const PrintPicture::Source>(sources_)) {
    uint32_t revision = 0;
    float pan = 0.0f;
    const uint8_t most = loudest(s.number, revision, pan, in0, in1);
    if (most == 0) continue;
    const float db = PrintStore::levelDb(most) + picture_.changeDb(s, revision, t0, t1, here, pan, picture_.overOf(s, sides)) + (s.number != chain.added ? through : 0.0f);
    if (const float p = std::pow(10.0f, 0.1f * db); s.number == chain.added) apart += p;
    else amplitudes += std::sqrt(p);
    if (db > first.db) second = std::exchange(first, {&s, db});
    else if (db > second.db) second = {&s, db};
  }
  const double row = map.rowAt(at.y);
  const float hz = dsp::sourceRowHz(static_cast<float>(row));
  // Cancelled: how much of what goes in does not come out, then who goes in. (Not how loud the sum is: it is next to nothing.)
  const std::optional<float> lost = hidden ? std::nullopt : picture_.cancelled(port_.prints(), static_cast<int64_t>(std::max(0.0, std::floor(map.tickAt(at.x) / kColumn))) - picture_.earlier(map.tickAt(at.x), kColumn), here);
  if (lost) lines.push_back({"Cancelled", rgba(255, 255, 255), rgba(255, 255, 255, 235), decibels(*lost)});
  // Summed: how loud the sum is, then what it is made of.
  float seen = first.db, other = 0.0f;
  if (picture_.summed() && !lost && !hidden) {
    uint32_t revision = 0;
    float pan = 0.0f;
    const uint8_t most = loudest(chain.sum, revision, pan, c0, c1);
    seen = most == 0 ? -1e9f : PrintStore::levelDb(most) + picture_.sumChangeDb(revision, t0, t1, here, pan);
    if (brightnessAt(hz, seen) > kLeastBright) {
      lines.push_back({"Sum", 0, rgba(255, 255, 255, 235), decibels(seen)});
      other = SumMixer::otherShare(std::pow(10.0f, 0.1f * seen), amplitudes, apart);
    }
  }
  // Grey: a track that is not among these, or that has changed since one of the two was played.
  const auto sayOther = [&] { lines.push_back({kOtherName, packed(blended({}, {})), rgba(255, 255, 255, 235), {}}); };
  if (other > 0.5f) sayOther();
  // (What cannot be told from the ground has no name.)
  if (first.source != nullptr && other < 0.9f && brightnessAt(hz, seen) > kLeastBright) {
    strongest = first.source->number;
    auto say = [&](const Heard& h, Rgba ink) {
      PointerLine l;
      l.text = nameOf(h.source->number);
      l.swatch = packed(rgbOf(rampAt(h.source->colour, static_cast<float>(row) / static_cast<float>(kRows))));
      l.ink = ink;
      l.value = decibels(h.db - static_cast<float>(lift_.db()));  // (as loud as it is)
      lines.push_back(std::move(l));
    };
    say(first, rgba(255, 255, 255, 235));
    if (second.source != nullptr && (lost || first.db - second.db <= kRunnerDb)) say(second, rgba(255, 255, 255, 190));
    if (other >= 0.1f && other <= 0.5f) sayOther();
  }
  if (tool_ != nullptr) said(*tool_, at, map, lines);  // (what is painted there)
  char freq[24], note[24], bar[kRulerLabelMaxChars], text[128];
  stereo::hzText(hz, freq, sizeof freq);
  stereo::noteText(hz, note, sizeof note);
  const std::string_view where(bar, formatRulerPosition(rulerPosition(ctx_.doc()->timeline->sigMap, static_cast<Ticks>(std::max(0.0, map.tickAt(at.x)))), bar));
  std::snprintf(text, sizeof text, "%s   %s   %.*s", freq, note, static_cast<int>(where.size()), where.data());
  lines.push_back({text, 0, rgba(255, 255, 255, lines.empty() ? 210 : 165), {}});
  if (tool_ != nullptr && holder_ == nullptr)
    if (PlotTool::Word w = tool_->says(at, map); !w.text.empty()) lines.push_back({std::move(w.text), 0, w.ink, {}});
  return strongest;
}

void PrintPane::said(const PlotTool& t, Vec2 at, const PlotMap& map, std::vector<PointerLine>& lines) {
  std::vector<std::string> told;
  t.told(at, map, told);
  for (std::string& s : told) lines.push_back({std::move(s), 0, rgba(255, 255, 255, 210), {}});
}

PointedAt PrintPane::pointedAt(Vec2 at, const PlotMap& map) {
  std::vector<PointerLine> lines;
  PointedAt out;
  out.source = tell(at, map, lines);
  out.other = std::any_of(lines.begin(), lines.end(), [](const PointerLine& l) { return l.text == kOtherName; });
  out.hz = static_cast<double>(map.hzAt(at.y));
  out.tick = map.tickAt(at.x);
  out.tick -= static_cast<double>(picture_.earlier(out.tick, kColumn)) * kColumn;
  return out;
}

void PrintPane::readPointer() {
  std::vector<PointerLine> lines;
  IRect box;
  std::optional<uint32_t> strongest;
  const UiTree* t = tree();
  const PaintResources* res = t != nullptr ? t->resources() : nullptr;
  const IRect r = plot_->rect();
  if (const std::optional<float> reach = holder_ != nullptr && !turn_->on() ? holder_->tells(plotMap()) : std::nullopt) {  // (VS.16: while it is painted)
    const Vec2 at{std::clamp(heldAt_.pos.x, static_cast<float>(r.x), static_cast<float>(r.right())), std::clamp(heldAt_.pos.y, static_cast<float>(r.y), static_cast<float>(r.bottom()))};
    said(*holder_, at, plotMap(), lines);
    const float clear = std::numbers::sqrt2_v<float> / 2.0f * *reach;  // (the corner of the box is outside the ring)
    if (res != nullptr && res->text != nullptr && res->uiFonts != nullptr) box = pointerBox(*res->text, *res->uiFonts, t->uiScale(), lines, at, r, {clear, clear});
  } else if (pointer_ && r.contains(*pointer_)) {
    const Vec2 at = *pointer_;
    strongest = tell(at, plotMap(), lines);
    if (res != nullptr && res->text != nullptr && res->uiFonts != nullptr) box = pointerBox(*res->text, *res->uiFonts, t->uiScale(), lines, at, r);
  }
  if (lines != pointed_ || box != pointedBox_) {
    if (!pointedBox_.empty()) damagePlot(pointedBox_);
    pointed_ = std::move(lines);
    pointedBox_ = box;
    if (!pointedBox_.empty()) damagePlot(pointedBox_);
  }
  if (std::exchange(pointedAt_, strongest) != strongest && onPointed) onPointed(strongest);
}

// ---- keys ----------------------------------------------------------------------------------------------------------------

bool PrintPane::onKey(const KeyEvent& e) {
  if (e.down && e.key == key::kEscape && cancelDrag()) return true;
  if (turn_->key(e)) return true;
  for (PlotTool* t : {edges_, tool_, highlight_})
    if (t != nullptr && !(t == edges_ && turn_->on()) && t->key(e)) return true;
  // (With Ctrl the brush chooses: what a pointer that lies still is on is seen at once. Turned, every frame looks.)
  if ((e.key == key::kLCtrl || e.key == key::kRCtrl) && pointer_ && holder_ == nullptr && !over_ && !turn_->on()) {
    PointerEvent there;
    there.type = PointerType::Move;
    there.pos = *pointer_;
    there.mods = static_cast<Mods>(e.down ? e.mods | mod::kCtrl : e.mods & ~mod::kCtrl);
    if (toolPointer(there, plotMap())) pointer_.reset();
    readPointer();  // (what a click would do is another thing with it)
  }
  if (!e.down || (e.mods & mod::kChordMask) != mod::kNone) return false;
  const IRect r = plot_->rect();
  const float marker = xOfTick(static_cast<double>(ctx_.startMarker()));
  const float x = marker >= static_cast<float>(r.x) && marker <= static_cast<float>(r.right()) ? marker : static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w);
  switch (e.key) {
    case '=': zoomAt(x, 2.0); return true;
    case '-': zoomAt(x, 0.5); return true;
    case 'z': fitSong(); return true;
    case 'x': (void)zoomBack(); return true;
    default: return false;
  }
}

// ---- the prints ----------------------------------------------------------------------------------------------------------

PrintPicture::Span PrintPane::span() const noexcept {
  const IRect r = plot_->rect();
  return {origin_, devicePxPerTick(), static_cast<float>(r.x), static_cast<float>(r.right())};
}

std::string_view PrintPane::nameOf(uint32_t source) const {
  if (source == picture_.chain().added) return kAddedName;
  for (const VisualizerSource& s : port_.sources())
    if (s.source == source) return s.name;
  return {};
}

void PrintPane::setSources(std::span<const PrintPicture::Source> sources, RowGainPtr all, PrintPicture::Chain chain) {
  picture_.setChain(std::move(chain));
  picture_.setSources(sources);
  sources_.assign(sources.begin(), sources.end());
  lift_.show(sources.size() == 1 && sources[0].number == picture_.chain().added ? std::optional(sources[0].number) : std::nullopt, picture_.chain().after);
  if (lift_.on()) lookLift();  // (before it is drawn)
  all_ = std::move(all);
  picture_.setAll(gainProduct({all_, lift_.gain()}));
  turn_->sourcesChanged();
  readPointer();
  printsChanged();
}

// How loud what is seen of it is, in whichever view.
bool PrintPane::lookLift() {
  if (plot_->rect().empty()) return false;  // (not laid out yet: the first look at the prints asks again)
  return lift_.look(port_.prints(), span().from, span().to(), playhead_.has_value());
}

void PrintPane::lifted() {
  picture_.setAll(gainProduct({all_, lift_.gain()}));
  turn_->sourcesChanged();
  plot_->markDirty();
  readPointer();
  printsChanged();
}

std::pair<const char*, const char*> PrintPane::hint() const {
  const dsp::PrintStore& store = port_.prints();
  if (store.bytes() == 0) return {"Play the song: its sound is drawn here as it goes by.", "Colour = the loudest track there, brightness = how loud."};
  // A group's sum is known from when it was first shown (VisualizerPort::shows). (After alone still has the tracks to show, faded.)
  if (const uint32_t sum = picture_.chain().sum; sum != PrintPicture::Chain::kNone && !store.any(sum)) return {"Play the song: from now on its tracks are added up as it goes by.", "What was played before is there without Summed."};
  return {nullptr, nullptr};
}

void PrintPane::setAfter(std::string of) {
  if (of == after_) return;
  after_ = std::move(of);
  damagePlot({});
}

// (Nothing played at all, or no sum of it: hint() says it.)
std::string PrintPane::note() const {
  const PrintPicture::Chain& c = picture_.chain();
  if (after_.empty() || c.after == PrintPicture::Chain::kNone || hint().first != nullptr) return {};
  if (!port_.prints().any(c.after)) return "After " + after_ + ": play the song once.";
  return picture_.summed() ? std::string() : "Each track is an estimate.";
}

void PrintPane::paintHint(PaintContext& ctx, const IRect& in) {
  const auto [say, more] = hint();
  if (say == nullptr || ctx.res.uiFonts == nullptr) return;
  const int32_t line = ctx.scale.px(18.0f), pad = ctx.scale.px(12.0f);
  const bool nothing = port_.prints().bytes() == 0;  // (the very first thing that is seen of it: what it is for as well)
  IRect row{in.x, in.y - (nothing ? line : line / 2), in.w, in.h};
  paint::text(ctx, ctx.res.uiFonts->body, row, say, rgba(255, 255, 255, 165), TextAlign::Center, pad, pad);
  row.y += line;
  paint::text(ctx, ctx.res.uiFonts->body, row, more, rgba(255, 255, 255, 120), TextAlign::Center, pad, pad);
  if (!nothing) return;
  row.y += line;
  paint::text(ctx, ctx.res.uiFonts->body, row, "Then paint over a sound to read whose it is.", rgba(255, 255, 255, 120), TextAlign::Center, pad, pad);
}

void PrintPane::paintLift(PaintContext& ctx, const IRect& in) {
  if (ctx.res.text == nullptr || ctx.res.uiFonts == nullptr) return;
  std::vector<PointerLine> line;
  if (std::string text = note(); !text.empty()) line.push_back({std::move(text), 0, rgba(255, 255, 255, 210), {}});
  if (std::string text = lift_.text(); lift_.state() == PrintLift::State::Nothing && !text.empty()) paint::text(ctx, ctx.res.uiFonts->body, in, text, rgba(255, 255, 255, 120), TextAlign::Center);
  else if (!text.empty()) line.push_back({std::move(text), 0, rgba(255, 255, 255, 210), {}});
  if (line.empty()) return;
  const IRect box = pointerBox(*ctx.res.text, *ctx.res.uiFonts, ctx.scale, line, {0.0f, 0.0f}, in);
  const int32_t gap = ctx.scale.px(8.0f);
  paintPointerBox(ctx, {in.x + gap, in.y + gap, box.w, box.h}, line);
}

void PrintPane::printsChanged() {
  pending_ = true;
  if (onScreen(*this)) requestFrame();  // (else when it is again: arrange)
}

void PrintPane::onFrame(double now) {
  if (glide_) glide(now);
  if (lift_.moving() && onScreen(*this)) {
    if (lift_.move(now - std::exchange(liftedAt_, now))) lifted();
    if (lift_.moving()) requestFrame();
  }
  if (!turn_->on()) {  // (else its frames do that)
    lastMove(true);
    if (stepLater()) plot_->markDirty(), readPointer(), requestFrame();
    if (slip_ != 0.0 && playhead_ && onScreen(*this))
      if (const PlayheadSnapshot ph = ctx_.transport().shownPlayhead(); ph.playing) (void)goAlong(ph.tick);
  }
  (void)look();
}

bool PrintPane::look() {
  if (!pending_ || !onScreen(*this)) return false;
  pending_ = false;
  follow(PrintPicture::Look::All);
  return true;
}

bool PrintPane::hurries() const {
  const double frame = tree() != nullptr ? tree()->refreshPeriod() : 0.0;
  return frame > 0.0 && frame < kShortFrame && holder_ != nullptr && holder_->placing();
}

void PrintPane::follow(PrintPicture::Look look, double from, double to) {
  const UiTree* t = tree();
  if (t == nullptr || t->resources() == nullptr || plot_->rect().empty()) return;
  if (const char* say = hint().first; std::exchange(said_, say) != say) plot_->markDirty();  // (the first print of it: all of the text goes)
  if (std::string say = note(); say != noted_) noted_ = std::move(say), damagePlot({});
  if (look == PrintPicture::Look::All) {
    sinceFull_ = 0.0;
    if (lift_.on()) {
      const bool moved = lift_.moving();
      if (lookLift()) lifted();
      if (!moved && lift_.moving()) liftedAt_ = t->now(), requestFrame();
    }
  }
  if (turn_->on()) {  // (while playing it looks for itself)
    if (look == PrintPicture::Look::All) turn_->printed(look);
    return;
  }
  if (look != PrintPicture::Look::All && picture_.comes()) return printsChanged();  // (a page comes in with the frames, a part with each: not with the timer too)
  picture_.hurry(hurries() ? std::optional(PrintPicture::Hand{tickAtX(heldAt_.pos.x)}) : std::nullopt);
  picture_.inFrame(t->now());
  const PrintPicture::Change c = picture_.sync(t->resources()->images, port_.prints(), span(), look, from, to);
  if (c.any()) damageTicks(c.from, c.to);
  if (c.any() && pointer_)
    if (const double at = tickAtX(pointer_->x), node = kColumn * PrintStore::span(static_cast<uint32_t>(std::max(0, picture_.level()))); at >= c.from - node && at < c.to + node) readPointer();
  if (c.more) printsChanged();
}

void PrintPane::damageTicks(double from, double to) {
  UiTree* t = tree();
  if (t == nullptr) return;
  // (A column's texels reach half a column into its neighbours.)
  const double half = 0.5 * kColumn * PrintStore::span(static_cast<uint32_t>(std::max(0, picture_.level())));
  const IRect r = plot_->rect();
  const auto x0 = static_cast<int32_t>(std::clamp(std::floor(xOfTick(from - half)) - 1.0f, static_cast<float>(r.x), static_cast<float>(r.right())));
  const auto x1 = static_cast<int32_t>(std::clamp(std::ceil(xOfTick(to + half)) + 1.0f, static_cast<float>(r.x), static_cast<float>(r.right())));
  if (x1 > x0) t->damage().add(IRect{x0, r.y, x1 - x0, r.h}.toRect());
}

// The playhead's or the start marker's line in the plot and in the ruler, a pixel on each side too.
void PrintPane::damageLine(Ticks tick) {
  UiTree* t = tree();
  if (t == nullptr) return;
  const IRect r = rect(), p = plot_->rect();
  const int32_t w = std::max(1, t->uiScale().px(1.0f));
  const auto x = static_cast<int32_t>(std::clamp(std::floor(xOfTick(static_cast<double>(tick))), -1.0e6f, 1.0e6f));
  const IRect box = intersect({x - 1, r.y, w + 2, r.h}, {p.x, r.y, p.w, r.h});
  if (!box.empty()) t->damage().add(box.toRect());
}

void PrintPane::paintPlot(PaintContext& ctx) {
  if (turn_->on()) return;
  const IRect r = plot_->rect(), c = intersect(r, ctx.clip);
  if (c.empty()) return;
  catchUp();
  const PrintPicture::Span s = span();
  (void)picture_.sync(ctx.res.images, port_.prints(), s, PrintPicture::Look::None);
  if (ctx.res.theme == nullptr) return;
  ctx.dl.addRectFilled(c.toRect(), kGround);
  ctx.dl.pushClip(c.toRect());
  picture_.draw(ctx.dl, s, r.toRect().y0, r.toRect().y1, row0_, row1_);
  const auto cover = [&](float x0, float x1, float share) {
    x0 = std::max(x0, static_cast<float>(c.x)), x1 = std::min(x1, static_cast<float>(c.right()));
    if (x0 < x1) ctx.dl.addRectFilled({x0, static_cast<float>(c.y), x1, static_cast<float>(c.bottom())}, withAlpha(kGround, static_cast<uint8_t>(std::lround(255.0f * share))));
  };
  if (playhead_ && later_ < 1.0f) {
    const float gone = std::floor(xOfTick(std::max(goes_, stands_)));  // (it is played past there: what was hidden stands now)
    cover(std::floor(xOfTick(stands_)), gone, 1.0f - later_), cover(gone, static_cast<float>(c.right()), 1.0f);
  }
  if (const TickSpan& there = picture_.there(); there.from > s.from || there.to < s.to())  // (a page that is turned: the rest comes with the next frames)
    cover(static_cast<float>(c.x), s.x(std::max(there.from, s.from)), 1.0f), cover(s.x(std::min(there.to, s.to())), static_cast<float>(c.right()), 1.0f);
  const PlotMap m = plotMap();
  FacePainter p(ctx.dl, {{0.0f, 0.0f}, 1.0f});
  const double dash = static_cast<double>((kMarkDash + kMarkGap) * m.scale) * m.ticksPerPx;  // (the dashes stay where they are in the song)
  picture_.outlines(std::floor(tickAtX(static_cast<float>(c.x) - 8.0f) / dash) * dash, tickAtX(static_cast<float>(c.right()) + 8.0f), [&](const EqMarks::Outline& o) {
    outline_.clear();
    for (const OutlinePoint& q : o.points) outline_.push_back({m.xOf(q.tick), m.yOf(static_cast<double>(q.row))});
    if (o.dynamic) p.dashed(outline_, o.width * m.scale, kMarkDash * m.scale, kMarkGap * m.scale, o.colour);
    else strokePolyline(ctx.dl, outline_, o.colour, o.width * m.scale);
  });
  if (tool_ != nullptr && (marks_ == MarkLook::Cloud || marks_ == MarkLook::Contours))
    tool_->held([&](const PlotTool::Held& h) {
      picture_.outlineOf(h.band, h.from, std::floor(tickAtX(static_cast<float>(c.x) - 8.0f) / dash) * dash, tickAtX(static_cast<float>(c.right()) + 8.0f), [&](const EqMarks::Outline& o) {
        outline_.clear();
        for (const OutlinePoint& q : o.points) outline_.push_back({m.xOf(q.tick), m.yOf(static_cast<double>(q.row))});
        strokePolyline(ctx.dl, outline_, rgba(0, 0, 0, h.chosen ? 130 : 80), (h.chosen ? 3.5f : 3.0f) * m.scale);
        const Rgba ink = withAlpha(o.colour, h.chosen ? 235 : 160);
        if (o.dynamic) p.dashed(outline_, kMarkWidth * m.scale, kMarkDash * m.scale, kMarkGap * m.scale, ink);
        else strokePolyline(ctx.dl, outline_, ink, (h.chosen ? 1.5f : 1.0f) * m.scale);
      });
    });
  ctx.dl.popClip();
  paintMarks(ctx);
}

void PrintPane::paintMarks(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  const IRect r = plot_->rect(), c = intersect(r, ctx.clip);
  if (th == nullptr || c.empty()) return;
  const PrintPicture::Span s = span();
  DrawList& dl = ctx.dl;
  const Rect f = r.toRect();
  dl.pushClip(c.toRect());

  // Never printed: a hatched ground, its lines fixed to the song.
  const float gap = std::max(4.0f, std::round(static_cast<float>(ctx.scale.px(9.0f))));
  const double seen = seenTo();
  picture_.unprinted(s, [&](double t0, double t1) {
    t1 = std::min(t1, seen);
    const float x0 = std::max(std::round(s.x(t0)), static_cast<float>(c.x)), x1 = std::min(std::round(s.x(t1)), static_cast<float>(c.right()));
    if (!(x1 > x0)) return;
    dl.addRectFilled({x0, f.y0, x1, f.y1}, rgba(255, 255, 255, 9));
    dl.pushClip({x0, f.y0, x1, f.y1});
    const double shift = std::fmod(origin_ * s.pxPerTick, static_cast<double>(gap));
    const float h = f.height();
    for (float x = f.x0 - static_cast<float>(shift) + gap * std::floor((x0 - h - f.x0) / gap); x < x1 + gap; x += gap) {
      const Vec2 line[4] = {{x, f.y1}, {x + 1.4f, f.y1}, {x + h + 1.4f, f.y0}, {x + h, f.y0}};
      dl.addConvexPolyFilled(line, rgba(255, 255, 255, 14));
    }
    dl.popClip();
  });

  // The frequency rules at 100, 1k and 10k (closer in: the axis' other labels), and the bars.
  const auto& at = th->arrangement;
  frequencies(static_cast<double>(dsp::sourceRowHz(static_cast<float>(row0_))), static_cast<double>(dsp::sourceRowHz(static_cast<float>(row1_))),
              [&](double hz, int rank) {
                if (rank > (row1_ - row0_ < 0.5 * kRows ? 1 : 0)) return;
                const float y = std::round(yOfRow(static_cast<double>(dsp::sourceRowOf(static_cast<float>(hz)))));
                dl.addRectFilled({static_cast<float>(c.x), y, static_cast<float>(c.right()), y + 1.0f}, freqRuleColour(rank));
              });
  const auto from = static_cast<Ticks>(std::max(0.0, std::floor(tickAtX(static_cast<float>(c.x))) - 1.0));
  const auto to = static_cast<Ticks>(std::ceil(tickAtX(static_cast<float>(c.right())))) + 1;
  for (const GridLine& g : Grid::adaptive(am::kRulerLabelMinPx, ctx_.doc()->timeline->sigMap, pxPerTick_).lines(from, to)) {
    const float x = std::floor(xOfTick(static_cast<double>(g.tick)));
    dl.addRectFilled({x, f.y0, x + 1.0f, f.y1}, rgba(255, 255, 255, g.strength == GridStrength::Bar ? 15 : 8));
  }

  // Outdated: a line along the top (faded alone looks like quiet).
  const float mark = std::max(1.0f, std::round(static_cast<float>(ctx.scale.px(kOldLine))));
  picture_.outdated(s, [&](double t0, double t1) {
    t1 = std::min(t1, seen);
    const float x0 = std::max(std::round(s.x(t0)), static_cast<float>(c.x)), x1 = std::min(std::round(s.x(t1)), static_cast<float>(c.right()));
    if (x1 > x0) dl.addRectFilled({x0, f.y0, x1, f.y0 + mark}, withAlpha(signal_theme::kMeterWarn, 200));
  });

  if (highlight_ != nullptr) highlight_->paint(ctx, plotMap());
  if (tool_ != nullptr) tool_->paint(ctx, plotMap());
  if (edges_ != nullptr && !turn_->on()) edges_->paint(ctx, plotMap());

  const float w = static_cast<float>(std::max(1, ctx.scale.px(1.0f)));
  const float marker = std::floor(xOfTick(static_cast<double>(ctx_.startMarker())));
  dl.addRectFilled({marker, f.y0, marker + w, f.y1}, withAlpha(onGround(at.startMarker), 150));
  if (playhead_) {
    const float x = std::floor(xOfTick(static_cast<double>(*playhead_)));
    dl.addRectFilled({x, f.y0, x + w, f.y1}, onGround(at.playhead));
  }
  if (!turn_->on()) paintLift(ctx, r);
  paintPointerBox(ctx, pointedBox_, pointed_);
  if (!turn_->on()) paintHint(ctx, r);
  dl.popClip();
}

// ---- the transport (the rules of ArrangementView::readPlayhead) ----------------------------------------------------------

void PrintPane::refreshTransport() {
  turn_->wake();
  const Ticks marker = ctx_.startMarker();
  if (marker_ && *marker_ != marker) damageLine(*marker_);
  if (!marker_ || *marker_ != marker) damageLine(marker);
  marker_ = marker;
  ruler_->markDirty();
  const PlayheadSnapshot ph = ctx_.transport().shownPlayhead();
  if (ph.playing) {
    if (!playhead_) followStart_ = true;
    if (!playhead_ || *playhead_ != ph.tick) {
      if (playhead_) damageLine(*playhead_);
      putPlayhead(ph.tick);
      damageLine(ph.tick);
    }
    if (playTimer_ == 0) schedulePlayhead(ph.jumpsIn);
    if (!ahead()) requestFrame();  // (what comes goes)
    return;
  }
  if (playhead_) {
    damageLine(*playhead_);
    playhead_.reset();
    printsChanged();
  }
  followStart_ = followHeld_ = false;
  slip_ = slid_ = 0.0, aside_ = -1.0;
  if (std::exchange(ran_, false) && onMapped) onMapped();  // (it stands: what lies beside a place of it goes there)
  if (later_ < 1.0f) requestFrame();
  if (playTimer_ != 0) cancelTimer(playTimer_);
  playTimer_ = 0;
}

// The next look: in the frame that shows the playhead on its next pixel, within 100 ms (VS.26: common/playhead_pace.h).
void PrintPane::schedulePlayhead(double jumpsIn) {
  const Ticks t = playhead_.value_or(0);
  const double ticksPerSecond = ctx_.doc()->timeline->tempoMap.bpmAt(t) / 60.0 * static_cast<double>(kPpq);
  lookedAt_ = tree() != nullptr ? tree()->now() : 0.0;
  playTimer_ = requestFrameTimer(playheadWait(ran_ ? 0.0 : static_cast<double>(xOfTick(static_cast<double>(t))), devicePxPerTick() * ticksPerSecond, jumpsIn));
}

bool PrintPane::gestureInView() const noexcept {
  const UiTree* t = tree();
  const Widget* c = t != nullptr ? t->captured() : nullptr;
  return c != nullptr && (c == this || isAncestorOf(*c));
}

void PrintPane::onTimer(uint32_t id) {
  if (id != playTimer_) return;
  playTimer_ = 0;
  const bool away = !onScreen(*this);
  if (away != away_) {
    away_ = away;
    if (!away) printsChanged(), turn_->wake();
    if (onAway) onAway();
  }
  if (!away) readPlayhead();
  else if (ctx_.transport().playhead().playing) playTimer_ = requestTimer(kAway);  // (where the port hears that something plays)
  else refreshTransport();
}

void PrintPane::lastMove(bool frame) {
  const std::optional<PointerEvent> e = frame ? moves_.frame() : moves_.last();
  if (!e || holder_ == nullptr) return;
  if (frame) turn_->on() ? turn_->wake() : requestFrame();
  (void)holder_->pointer(*e, movesMap_);
}

// The picture moved under a hand that holds a tool: what it does there goes on, also while the pointer is still. (Turned: TurnView's.)
void PrintPane::carry() {
  if (holder_ == nullptr || !holder_->timing() || turn_->on()) return;
  PointerEvent e = heldAt_;
  e.type = PointerType::Move;
  (void)toolPointer(e, plotMap());
  readPointer();
}

void PrintPane::readPlayhead() {
  const PlayheadSnapshot ph = ctx_.transport().shownPlayhead();
  if (!ph.playing) {
    refreshTransport();
    return;
  }
  const Ticks now = goAlong(ph.tick);
  sinceFull_ += tree()->now() - lookedAt_;
  if (sinceFull_ >= kFullLook) {
    follow(PrintPicture::Look::All);
  } else {
    const double reach = kReach * ctx_.doc()->timeline->tempoMap.bpmAt(now) / 60.0 * static_cast<double>(kPpq);
    follow(PrintPicture::Look::Near, std::max(0.0, static_cast<double>(now) - reach), static_cast<double>(now) + kColumn);
  }
  schedulePlayhead(ph.jumpsIn);
}

// ---- with the playhead (VS.48) ---------------------------------------------------------------------------------------------

double PrintPane::shown() const noexcept { return static_cast<double>(plot_->rect().w) / devicePxPerTick(); }

bool PrintPane::inView(double tick) const noexcept {
  const IRect r = plot_->rect();
  const float x = xOfTick(tick);
  return x >= static_cast<float>(r.x) && x < static_cast<float>(r.right() - 1);
}

std::optional<TickSpan> PrintPane::roomFor(Ticks now) const {
  const doc::LoopRegion& loop = ctx_.doc()->loop;
  if (!loop.enabled || now < loop.start || now >= loop.end || (static_cast<double>(loop.end - loop.start) - shown()) * devicePxPerTick() > 1.0) return std::nullopt;
  return TickSpan{static_cast<double>(loop.start), static_cast<double>(loop.end)};
}

double PrintPane::jumpTicks(Ticks at) const noexcept { return kJump * ctx_.doc()->timeline->tempoMap.bpmAt(at) / 60.0 * static_cast<double>(kPpq); }

double PrintPane::seenTo() const noexcept { return playhead_ && later_ < 1.0f ? stands_ : std::numeric_limits<double>::infinity(); }

double PrintPane::placeOfPlayhead() const noexcept { return ahead() ? kPlace * shown() : shown() - kEndPx / devicePxPerTick(); }

void PrintPane::moveTo(double origin) {
  paging_ = true;
  setTimeView(origin, pxPerTick_);
  paging_ = false;
}

Ticks PrintPane::goAlong(Ticks told) {
  const doc::Project& p = *ctx_.doc();
  if (playhead_ && p.loop.enabled && *playhead_ < p.loop.end && told >= p.loop.end && static_cast<double>(told - p.loop.end) < jumpTicks(told)) told = p.loop.end - 1;
  const double was = origin_;
  if (!glide_ && plot_->rect().w > 0) runs() ? run(told) : page(told);
  followStart_ = false;
  if (!playhead_ || *playhead_ != told) {
    const bool moved = !playhead_ || std::floor(xOfTick(static_cast<double>(*playhead_))) != std::floor(xOfTick(static_cast<double>(told)));
    if (moved && playhead_) damageLine(*playhead_);
    putPlayhead(told);
    if (moved) damageLine(told);
  }
  if (origin_ != was) carry();
  if (turn_->on() && inView(static_cast<double>(told))) turn_->wake();
  return told;
}

// Where it goes back in a loop nothing of what was played goes away (stands_): a jump in the picture at every round. Put before that by hand it goes, in a
// while, as when it begins to play.
void PrintPane::putPlayhead(Ticks told) {
  const double now = static_cast<double>(told), stood = stands_;
  const doc::LoopRegion& loop = ctx_.doc()->loop;
  const double jump = jumpTicks(told);
  if (!playhead_) {
    stands_ = now, goes_ = std::numeric_limits<double>::infinity();
  } else if (const double was = static_cast<double>(*playhead_); now >= was - jump) {
    stands_ = std::max(stands_, now);
  } else if (loop.enabled && told >= loop.start && *playhead_ >= loop.start && *playhead_ < loop.end) {
    if (static_cast<double>(loop.end) - was <= jump) stands_ = std::max(stands_, static_cast<double>(loop.end));  // (it was told a little before its end)
  } else {
    stands_ = now;
    // (Not 1: in this frame too nothing is seen from goes_ on.)
    if (!ahead()) goes_ = stood, later_ = laterFrom_ = std::nextafter(1.0f, 0.0f), laterTo_ = 0.0f, laterSince_ = tree()->now(), plot_->markDirty(), requestFrame();
  }
  if (!ahead() && stands_ > stood && std::floor(xOfTick(stood)) != std::floor(xOfTick(stands_))) damageTicks(stood, stands_);
  playhead_ = told;
  if (const double at = pointer_ && !ahead() ? tickAtX(pointer_->x) : -1.0; at >= stood && at < stands_) readPointer();  // (there is something to tell now)
}

// In place: a page when the playhead has left it (the rules of ArrangementView::readPlayhead).
void PrintPane::page(Ticks now) {
  ran_ = false;
  stream(now);
  if (!ctx_.follow() || inView(static_cast<double>(now)) || !(followStart_ || followHeld_ || !playhead_ || inView(static_cast<double>(*playhead_)))) return;
  if (gestureInView() || heldView_) {
    followHeld_ = true;
    return;
  }
  followStart_ = followHeld_ = false;
  const std::optional<TickSpan> loop = roomFor(now);
  const double to = loop ? loop->from : static_cast<double>(now);  // (all of the loop: it is the last one)
  if (to == origin_) return;  // (a loop as wide as the view, and now at its last pixel)
  picture_.comeFrom(static_cast<double>(now)), turn_->comesIn();
  moveTo(to);
}

// VS.23: a page that is turned under a hand would tear away what it is drawing on, one that waits for it stands still for as long as it
// draws. So it moves on with the song instead: from where the playhead is kStreamFrom of the way through it slower and slower, until it
// stays at kStreamAt and all of the picture runs. Let go, it is a page again. (Not where the end of a loop is in view: there it goes back.)
void PrintPane::stream(Ticks now) {
  constexpr double kStreamFrom = 0.75, kStreamAt = 0.94, kMost = 0.985;
  if (holder_ == nullptr || !ctx_.follow() || !playhead_ || now <= *playhead_) return;
  const double wide = shown(), step = static_cast<double>(now - *playhead_), was = (static_cast<double>(*playhead_) - origin_) / wide;
  if (!(wide > 0.0) || was < 0.0 || was >= 1.0 || step > std::min(0.25 * wide, jumpTicks(now))) return;  // (it was not in view, or jumped)
  if (const doc::LoopRegion& loop = ctx_.doc()->loop; loop.enabled && now < loop.end && static_cast<double>(loop.end) <= origin_ + wide) return;
  const double at = (static_cast<double>(now) - origin_) / wide, share = std::clamp((at - kStreamFrom) / (kStreamAt - kStreamFrom), 0.0, 1.0);
  const double to = std::max(origin_ + share * step, static_cast<double>(now) - kMost * wide);
  if (to > origin_) moveTo(to);
}

// Follow Playhead: where the stretch belongs now, and the way there.
void PrintPane::run(Ticks told) {
  const UiTree& t = *tree();
  const double now = static_cast<double>(told), wide = shown(), time = t.now();
  const bool ran = std::exchange(ran_, false), again = playhead_ && *playhead_ == told;  // (told twice in a frame: by the timer and by the turned view)
  if (ran && heldView_ && onMapped) onMapped();
  if (heldView_) return;
  if (followStart_ || !playhead_) aside_ = -1.0;
  if (aside_ >= 0.0) {  // the user's
    if (!inView(now) || time - aside_ < kAside) return;
    aside_ = -1.0;
  }
  const double is = origin_ - slid_;  // … if it did not slide
  double to = now - placeOfPlayhead();
  if (const std::optional<TickSpan> loop = roomFor(told)) {
    // It stands anywhere from where the loop's end comes into view to where its beginning is the first thing there.
    const double least = std::max(0.0, loop->to - wide);
    to = is < least ? std::min(least, std::max(is, to)) : std::min(is, loop->from);
  } else if (now >= is) {
    to = std::max(is, to);  // (the playhead comes to its place by itself)
  }
  to = std::max(0.0, to);
  const double move = to - is, step = playhead_ ? std::max(0.0, now - static_cast<double>(*playhead_)) : 0.0;
  const bool along = move >= 0.0 && step <= jumpTicks(told) && move <= step + kEndPx / devicePxPerTick();  // (else it was put elsewhere, or nobody has looked for a while)
  if (t.captured() != nullptr && (!along || slip_ != 0.0)) {  // no slide under a hand: when it has let go
    slip_ = slid_ = 0.0;
    return;
  }
  if (!along) {
    slip_ = origin_ - to, slides_ = time;
    if (now < is || now >= is + wide) slip_ = 0.0, picture_.comeFrom(now), turn_->comesIn();  // (now was not in it: a page, not a race through the song)
  }
  const double way = std::clamp((time - slides_) / kSlide, 0.0, 1.0), slid = slip_ * (1.0 - way * way * (3.0 - 2.0 * way));
  if (way >= 1.0) slip_ = 0.0;
  if (slip_ != 0.0) requestFrame();
  ran_ = move > 0.0 || slip_ != 0.0 || (ran && again);
  if (to + slid != origin_) moveTo(std::max(0.0, to + slid));
  slid_ = origin_ - to;
}

bool PrintPane::stepLater() {
  const float to = ahead() || !playhead_ ? 1.0f : 0.0f, was = later_;
  const double now = tree() != nullptr ? tree()->now() : 0.0;
  if (std::exchange(laterTo_, to) != to) laterFrom_ = later_, laterSince_ = now, goes_ = std::numeric_limits<double>::infinity();
  const auto way = static_cast<float>(std::clamp((now - laterSince_) / kLaterSeconds, 0.0, 1.0));
  later_ = way >= 1.0f ? to : laterFrom_ + (to - laterFrom_) * way * way * (3.0f - 2.0f * way);
  return later_ != was || later_ != to;
}

void PrintPane::setRuns(bool on) {
  if (on != runs()) runs_->setOn(on), runs_->onToggle(on);
}
void PrintPane::setAhead(bool on) {
  if (on != ahead()) ahead_->setOn(on), ahead_->onToggle(on);
}
float PrintPane::numbersEnd() const noexcept { return static_cast<float>(runs_->rect().x); }
void PrintPane::showSwitches(bool on) { runs_->setVisible(on), ahead_->setVisible(on); }

}  // namespace pq::views::visualizer
