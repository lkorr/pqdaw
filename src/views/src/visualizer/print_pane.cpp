#include "print_pane.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <utility>

#include "../common/paint.h"

namespace pq::views::visualizer {

using namespace pq::ui;
using dsp::PrintStore;
namespace am = arrangement_metrics;

namespace {

constexpr double kColumn = static_cast<double>(PrintStore::kColumnTicks);
constexpr double kMaxColumnPx = 32.0;   // device px a grid column may take: there is nothing finer to see
constexpr double kMinNodePx = 0.5;      // and the coarsest columns are never packed closer than this
constexpr double kReach = 2.0;          // seconds behind the playhead the analysis may still be printing at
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

private:
  PrintPane& p_;
  ViewContext& ctx_;
};

// "1.5k", "250".
size_t formatHz(double hz, std::span<char> buf) {
  const int n = hz >= 999.5 ? std::snprintf(buf.data(), buf.size(), "%.3gk", hz / 1000.0) : std::snprintf(buf.data(), buf.size(), "%.3g", hz);
  return static_cast<size_t>(std::max(0, n));
}

// The frequencies worth a line, the important ones first: decades (rank 0), 2 and 5 (1), 3 and 7 (2), the other digits (3),
// then 1.5 and 2.5 …, the even tenths, the odd ones (4 – 6).
template <class F>
void frequencies(double lo, double hi, F&& f) {
  static constexpr std::array<double, 1> kDecade{1};
  static constexpr std::array<double, 2> kHalves{2, 5}, kThirds{3, 7};
  static constexpr std::array<double, 4> kDigits{4, 6, 8, 9};
  auto pass = [&](std::span<const double> digits, int rank) {
    for (double d = 10.0; d <= 10000.0; d *= 10.0)
      for (const double k : digits)
        if (const double hz = d * k; hz >= lo && hz <= hi) f(hz, rank);
  };
  pass(kDecade, 0);
  pass(kHalves, 1);
  pass(kThirds, 2);
  pass(kDigits, 3);
  for (double d = 10.0; d <= 10000.0; d *= 10.0)
    for (const double k : {1.5, 2.5, 3.5})
      if (const double hz = d * k; hz >= lo && hz <= hi) f(hz, 4);
  for (const int odd : {0, 1})
    for (double d = 10.0; d <= 10000.0; d *= 10.0)
      for (int k = 12 + odd; k < 100; k += 2)
        if (const double hz = d * k * 0.1; k % 10 != 0 && hz >= lo && hz <= hi) f(hz, 5 + odd);
}

}  // namespace

// ---- the picture ---------------------------------------------------------------------------------------------------------

class PrintPane::Plot final : public Control {
public:
  explicit Plot(PrintPane& p) : Control("picture"), p_(p) {
    setInfo("Spectrogram",
            "Every track's sound over the song, each in its own colour: the brighter, the louder. It fills in as the song plays. "
            "Faded parts are older than the track's last edit, hatched parts have not been played yet. Click to set where playback "
            "starts. Ctrl+wheel zooms in time, Ctrl+Alt+wheel in frequency; Shift+wheel and wheel scroll, and so does dragging "
            "with the middle button. Z shows the whole song, X goes back.");
  }
  void paint(PaintContext& ctx) override { p_.paintPlot(ctx); }
  void onHoverChanged(bool) override {}
  void onFocusChanged(bool) override {}
  bool onPointer(const PointerEvent& e) override {
    if (e.type == PointerType::Down && e.button == PointerButton::Left) {
      if (UiTree* t = tree()) t->setFocus(&p_);
      p_.ctx_.placeStart(p_.snapped(p_.tickAtX(e.pos.x), e.mods));
      return true;
    }
    if (e.type != PointerType::Wheel) return e.type == PointerType::Up && e.button == PointerButton::Left;
    const float step = 48.0f * (tree() ? tree()->scale() : 1.0f);
    if ((e.mods & mod::kCtrl) != 0 && (e.mods & mod::kAlt) != 0) p_.zoomRowsAt(e.pos.y, std::pow(1.15, static_cast<double>(e.wheel.y)));
    else if ((e.mods & mod::kCtrl) != 0) p_.zoomAt(e.pos.x, std::pow(1.25, static_cast<double>(e.wheel.y)));
    else if ((e.mods & mod::kShift) != 0 || e.wheel.x != 0.0f) p_.scrollByPx(static_cast<double>((e.wheel.x != 0.0f ? e.wheel.x : -e.wheel.y) * step));
    else p_.scrollRowsByPx(static_cast<double>(e.wheel.y * step));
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
    const Theme* th = ctx.res.theme;
    if (th == nullptr) return;
    const IRect r = rect();
    const float right = static_cast<float>(r.right());
    ctx.dl.addRectFilled(r.toRect(), th->arrangement.ruler);
    ctx.dl.addRectFilled({right - 1.0f, static_cast<float>(r.y), right, static_cast<float>(r.bottom())}, th->arrangement.separator);
    TextSystem* ts = ctx.res.text;
    if (ts == nullptr || ctx.res.uiFonts == nullptr) return;
    const FontId font = ctx.res.uiFonts->small;
    const float size = static_cast<float>(ts->metrics(font).pixelSize), cap = std::round(0.727f * size);
    const float tick = std::round(static_cast<float>(ctx.scale.px(3.0f)));
    float taken[64];
    size_t n = 0;
    frequencies(static_cast<double>(dsp::sourceRowHz(static_cast<float>(p_.row0_))), static_cast<double>(dsp::sourceRowHz(static_cast<float>(p_.row1_))),
                [&](double hz, int rank) {
                  if (rank > 4 && p_.row1_ - p_.row0_ > 0.5 * kRows) return;
                  const float room = std::round((rank < 2 ? 1.4f : rank < 3 ? 1.7f : 2.4f) * size);
                  const float y = std::round(p_.yOfRow(static_cast<double>(dsp::sourceRowOf(static_cast<float>(hz)))));
                  if (n == std::size(taken) || y < static_cast<float>(r.y) + 0.5f * cap + 1.0f || y > static_cast<float>(r.bottom()) - 0.5f * cap - 1.0f) return;
                  for (size_t i = 0; i < n; ++i)
                    if (std::fabs(taken[i] - y) < room) return;
                  taken[n++] = y;
                  char buf[16];
                  const std::string_view s(buf, formatHz(hz, buf));
                  ctx.dl.addRectFilled({right - 1.0f - tick, y, right - 1.0f, y + 1.0f}, withAlpha(th->arrangement.rulerText, 130));
                  const float w = static_cast<float>(ts->measure(font, s));
                  ts->draw(ctx.dl, font, {right - 2.0f * tick - 1.0f - w, y + std::round(0.5f * cap)}, s, th->arrangement.rulerText);
                });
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
  if (openSpan_ > 0.0 && plot.w > 0) setTimeView(origin_, static_cast<double>(plot.w) / static_cast<double>(pass.scale()) / std::exchange(openSpan_, 0.0));
  if (!marker_) refreshTransport();
  // Shown (again): what it missed, and the playhead at once.
  if (pending_ || away_) printsChanged();
  if (away_ && playTimer_ != 0) {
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
  if (!paging_) followStart_ = followHeld_ = false;  // the user's view wins (BR.E)
  markTimeDirty();
}

void PrintPane::markTimeDirty() {
  ruler_->markDirty();
  plot_->markDirty();
}

void PrintPane::zoomAt(float x, double factor) {
  if (!(factor > 0.0)) return;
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
  const double seen = std::clamp(b - a, kMinRows, double{kRows});
  a = std::clamp(a, 0.0, double{kRows} - seen);
  if (a == row0_ && a + seen == row1_) return;
  row0_ = a;
  row1_ = a + seen;
  plot_->markDirty();
  axis_->markDirty();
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

bool PrintPane::panBegin(Vec2) {
  panOn_ = true;
  panWay_ = {0.0f, 0.0f};
  panOrigin_ = panSetOrigin_ = origin_;
  panRow0_ = panSetRow0_ = row0_;
  return true;
}

void PrintPane::panBy(Vec2 d) {
  if (!panOn_) return;
  if (origin_ != panSetOrigin_ || row0_ != panSetRow0_) {  // the wheel moved it meanwhile: it goes on from there
    panWay_ = {0.0f, 0.0f};
    panOrigin_ = origin_;
    panRow0_ = row0_;
  }
  panWay_.x += d.x;
  panWay_.y += d.y;
  setTimeView(std::max(0.0, panOrigin_ - static_cast<double>(panWay_.x) / devicePxPerTick()), pxPerTick_);
  const double seen = row1_ - row0_, a = panRow0_ + static_cast<double>(panWay_.y) * seen / std::max(1, plot_->rect().h);
  setRows(a, a + seen);
  panSetOrigin_ = origin_;
  panSetRow0_ = row0_;
}

bool PrintPane::cancelDrag() { return ruler_->cancelDrag(); }

bool PrintPane::onKey(const KeyEvent& e) {
  if (!e.down || (e.mods & mod::kChordMask) != mod::kNone) return false;
  const IRect r = plot_->rect();
  const float marker = xOfTick(static_cast<double>(ctx_.startMarker()));
  const float x = marker >= static_cast<float>(r.x) && marker <= static_cast<float>(r.right()) ? marker : static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w);
  switch (e.key) {
    case key::kEscape: return cancelDrag();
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

void PrintPane::setSources(std::span<const PrintPicture::Source> sources) {
  picture_.setSources(sources);
  printsChanged();
}

void PrintPane::printsChanged() {
  pending_ = true;
  if (onScreen(*this)) requestFrame();  // (else when it is again: arrange)
}

void PrintPane::onFrame(double) {
  if (!pending_ || !onScreen(*this)) return;
  pending_ = false;
  follow(PrintPicture::Look::All);
}

void PrintPane::follow(PrintPicture::Look look, double from, double to) {
  const UiTree* t = tree();
  if (t == nullptr || t->resources() == nullptr || plot_->rect().empty()) return;
  if (look == PrintPicture::Look::All) sinceFull_ = 0.0;
  const PrintPicture::Change c = picture_.sync(t->resources()->images, port_.prints(), span(), look, from, to);
  if (c.any()) damageTicks(c.from, c.to);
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
  const Theme* th = ctx.res.theme;
  const IRect r = plot_->rect(), c = intersect(r, ctx.clip);
  if (c.empty()) return;
  const PrintPicture::Span s = span();
  (void)picture_.sync(ctx.res.images, port_.prints(), s, PrintPicture::Look::None);
  if (th == nullptr) return;
  DrawList& dl = ctx.dl;
  const Rect f = r.toRect();
  dl.addRectFilled(c.toRect(), kGround);
  dl.pushClip(c.toRect());

  // Never printed: a hatched ground, its lines fixed to the song.
  const float gap = std::max(4.0f, std::round(static_cast<float>(ctx.scale.px(9.0f))));
  picture_.unprinted(s, [&](double t0, double t1) {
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

  picture_.draw(dl, s, f.y0, f.y1, row0_, row1_);

  // The frequency rules at 100, 1k and 10k (closer in: the axis' other labels), and the bars.
  const auto& at = th->arrangement;
  frequencies(static_cast<double>(dsp::sourceRowHz(static_cast<float>(row0_))), static_cast<double>(dsp::sourceRowHz(static_cast<float>(row1_))),
              [&](double hz, int rank) {
                if (rank > (row1_ - row0_ < 0.5 * kRows ? 1 : 0)) return;
                const float y = std::round(yOfRow(static_cast<double>(dsp::sourceRowOf(static_cast<float>(hz)))));
                dl.addRectFilled({static_cast<float>(c.x), y, static_cast<float>(c.right()), y + 1.0f}, rgba(255, 255, 255, rank == 0 ? 20 : 11));
              });
  const auto from = static_cast<Ticks>(std::max(0.0, std::floor(tickAtX(static_cast<float>(c.x))) - 1.0));
  const auto to = static_cast<Ticks>(std::ceil(tickAtX(static_cast<float>(c.right())))) + 1;
  for (const GridLine& g : Grid::adaptive(am::kRulerLabelMinPx, ctx_.doc()->timeline->sigMap, pxPerTick_).lines(from, to)) {
    const float x = std::floor(xOfTick(static_cast<double>(g.tick)));
    dl.addRectFilled({x, f.y0, x + 1.0f, f.y1}, rgba(255, 255, 255, g.strength == GridStrength::Bar ? 15 : 8));
  }

  const float w = static_cast<float>(std::max(1, ctx.scale.px(1.0f)));
  const float marker = std::floor(xOfTick(static_cast<double>(ctx_.startMarker())));
  dl.addRectFilled({marker, f.y0, marker + w, f.y1}, withAlpha(onGround(at.startMarker), 150));
  if (playhead_) {
    const float x = std::floor(xOfTick(static_cast<double>(*playhead_)));
    dl.addRectFilled({x, f.y0, x + w, f.y1}, onGround(at.playhead));
  }
  if (port_.prints().bytes() == 0 && ctx.res.uiFonts != nullptr)
    paint::text(ctx, ctx.res.uiFonts->body, r, "Play the song: its sound is drawn here as it goes by.", rgba(255, 255, 255, 120), TextAlign::Center, ctx.scale.px(12.0f), ctx.scale.px(12.0f));
  dl.popClip();
}

// ---- the transport (the rules of ArrangementView::readPlayhead) ----------------------------------------------------------

void PrintPane::refreshTransport() {
  const Ticks marker = ctx_.startMarker();
  if (marker_ && *marker_ != marker) damageLine(*marker_);
  if (!marker_ || *marker_ != marker) damageLine(marker);
  marker_ = marker;
  ruler_->markDirty();
  const PlayheadSnapshot ph = ctx_.transport().playhead();
  if (ph.playing) {
    if (!playhead_) followStart_ = true;
    if (!playhead_ || *playhead_ != ph.tick) {
      if (playhead_) damageLine(*playhead_);
      playhead_ = ph.tick;
      damageLine(ph.tick);
    }
    if (playTimer_ == 0) schedulePlayhead();
    return;
  }
  if (playhead_) {
    damageLine(*playhead_);
    playhead_.reset();
    printsChanged();
  }
  followStart_ = followHeld_ = false;
  if (playTimer_ != 0) cancelTimer(playTimer_);
  playTimer_ = 0;
}

// The next look: when the playhead will have moved by a pixel, within [a frame at 144 Hz, 100 ms].
void PrintPane::schedulePlayhead() {
  const double ticksPerSecond = ctx_.doc()->timeline->tempoMap.bpmAt(playhead_.value_or(0)) / 60.0 * static_cast<double>(kPpq);
  wait_ = std::clamp(1.0 / (devicePxPerTick() * ticksPerSecond), 1.0 / 144.0, 0.1);
  playTimer_ = requestTimer(wait_);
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
    if (!away) printsChanged();
    if (onAway) onAway();
  }
  if (away) playTimer_ = requestTimer(kAway);
  else readPlayhead();
}

void PrintPane::readPlayhead() {
  const PlayheadSnapshot ph = ctx_.transport().playhead();
  if (!ph.playing) {
    refreshTransport();
    return;
  }
  const IRect r = plot_->rect();
  auto inView = [&](Ticks t) {
    const float x = xOfTick(static_cast<double>(t));
    return x >= static_cast<float>(r.x) && x < static_cast<float>(r.right() - 1);
  };
  if (ctx_.follow() && r.w > 0 && !inView(ph.tick) && (followStart_ || followHeld_ || !playhead_ || inView(*playhead_))) {
    if (gestureInView()) {
      followHeld_ = true;
    } else {
      followStart_ = followHeld_ = false;
      paging_ = true;
      setTimeView(static_cast<double>(ph.tick), pxPerTick_);
      paging_ = false;
    }
  }
  followStart_ = false;
  if (!playhead_ || *playhead_ != ph.tick) {
    const bool moved = !playhead_ || std::floor(xOfTick(static_cast<double>(*playhead_))) != std::floor(xOfTick(static_cast<double>(ph.tick)));
    if (moved && playhead_) damageLine(*playhead_);
    playhead_ = ph.tick;
    if (moved) damageLine(ph.tick);
  }
  sinceFull_ += wait_;
  if (sinceFull_ >= kFullLook) {
    follow(PrintPicture::Look::All);
  } else {
    const double reach = kReach * ctx_.doc()->timeline->tempoMap.bpmAt(ph.tick) / 60.0 * static_cast<double>(kPpq);
    follow(PrintPicture::Look::Near, std::max(0.0, static_cast<double>(ph.tick) - reach), static_cast<double>(ph.tick) + kColumn);
  }
  schedulePlayhead();
}

}  // namespace pq::views::visualizer
