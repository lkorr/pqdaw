// LF.1 (docs/plans/LX.md "LF.1"): the `plot` display — a SHAPE PLOT: y over x of a group, with a live dot. Any panel can
// place it (the LFO's display; an effect embedding the LFO's panel shows it there too):
//
//   bindings   slot 0: a Signal binding on a group's In (`input`, doc::kGroupInPort): it names the group whose static
//              curve Out = f(In) is drawn (doc::GroupTransfer through views::GroupResponses, as the `transfer` display),
//              and it is the dot's x. Slot 1: a Signal (any output): the dot's y — the LFO binds its final output, so the
//              dot shows what leaves the module (Jitter and Smooth included) at the live phase. Both are ONE trace tap
//              (pq/document/panel.h "Trace taps": a plot is a trace element), so each x comes with its own sample's y.
//   axes       x over `xmin` … `xmax` (0 … 1), y over `ymin` … `ymax` (−1 … 1), linear; `grid` vertical divisions (4),
//              y = 0 brighter.
//   no curve   a group with state between In and Out (the LFO's Random and Wander: noise_step) has no static curve:
//              the plot then draws what the dot swept — per x column the last y seen there — so a random shape shows
//              its last cycle.
//   departs    (LF.3) with a curve, an output off it (Jitter, Smooth, a band-limited jump: more than 1 % of the y range
//              outside the curve around x) makes the plot draw what the output was over the last cycle (per column the
//              last y; the curve in columns the dot has not passed since the curve last changed), until a whole sweep of
//              x lies on the curve again: the curve always agrees with the dot.
//   dot        (1 / 0) the newest (x, y) of the tap. The feed is acquired while the plot paints (let go when it is not
//              painted for 0.5 s): an LFO whose panel is not shown pays the tap's relaxed load per block, nothing more.
//
// Cost: the curve is GroupResponses::transferCurve (re-evaluated only when its stamp moves: a control it reads, a
// structural revision), kPoints points; backdrop and grid are static layers; the curve, sweep and dot every paint.

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include "elements_internal.h"
#include "pq/views/devices/analysis.h"
#include "pq/views/meta/meta_face.h"
#include "pq/views/panel/group_responses.h"
#include "pq/views/panel/plot_display.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

namespace {

constexpr std::array<std::string_view, 2> kSlots = {"x", "y"};
constexpr uint32_t kPoints = 128;
constexpr uint32_t kBins = 128;
constexpr uint32_t kReadMax = 4096;  // frames read per poll (more than a frame's worth at any rate)
constexpr float kPad = 3.0f;

class PlotDisplay final : public Element {
public:
  using Element::Element;
  static constexpr StyleSpec kStyle[] = {
      {"xmin", StyleSpec::Type::Number, 0.0, {}, {}, -1.0e6, 1.0e6},
      {"xmax", StyleSpec::Type::Number, 1.0, {}, {}, -1.0e6, 1.0e6},
      {"ymin", StyleSpec::Type::Number, -1.0, {}, {}, -1.0e6, 1.0e6},
      {"ymax", StyleSpec::Type::Number, 1.0, {}, {}, -1.0e6, 1.0e6},
      {"grid", StyleSpec::Type::Number, 4.0, {}, {}, 0.0, 16.0},
      {"dot", StyleSpec::Type::Number, 1.0, {}, {}, 0.0, 1.0},
  };
  ~PlotDisplay() override { letGo(); }

  // ---- static layers: the backdrop, the grid ----
  uint32_t staticLayerCount() const noexcept override { return 2; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t layer) const noexcept override {
    return layer == 0 ? th.device.display : th.device.displayGrid;
  }
  void paintStatic(ui::FacePainter& p, uint32_t layer) const override {
    const Rgba white = ui::rgba(255, 255, 255);
    if (layer == 0) {
      p.roundedRect({0.0f, 0.0f, desc_.w, desc_.h}, 4.0f, white);
      return;
    }
    const Rect r = plot();
    const int n = static_cast<int>(std::clamp(num("grid", 4.0), 0.0, 16.0));
    for (int k = 1; k < n; ++k) {
      const float x = r.x0 + r.width() * static_cast<float>(k) / static_cast<float>(n);
      p.line({x, r.y0}, {x, r.y1}, 0.6f, white);
    }
    for (const float f : {0.25f, 0.75f}) p.line({r.x0, r.y0 + r.height() * f}, {r.x1, r.y0 + r.height() * f}, 0.6f, white);
  }

  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    if (env.target != nullptr && !env.ghost) {
      painted_ = MetaFace::clockNow();
      hold(*env.target);
      refresh(*env.target);
    }
    const Rect r = plot();
    if (ymin() < 0.0 && ymax() > 0.0) p.line({r.x0, yOf(0.0)}, {r.x1, yOf(0.0)}, 0.8f, th.device.displayGridMajor);
    ui::DrawList& dl = p.drawList();
    const ui::FaceTransform& ft = p.transform();
    dl.pushClip({ft.origin.x + r.x0 * ft.scale, ft.origin.y + r.y0 * ft.scale, ft.origin.x + r.x1 * ft.scale,
                 ft.origin.y + r.y1 * ft.scale});
    const Rgba c = th.device.curve;
    if (curveValid_ && !departs_) {
      p.series(pts_, 5.0f, ui::mulAlpha(c, 0.07f));
      p.series(pts_, 2.8f, ui::mulAlpha(c, 0.16f));
      p.series(pts_, 1.4f, c);
    } else if (curveValid_) {
      // LF.3: the output departs from the curve (Jitter, Smooth, a band-limited jump): what it was over the last cycle,
      // the curve where the dot has not passed since the curve last changed.
      sweepPts_.clear();
      for (uint32_t b = 0; b < kBins; ++b) {
        const double bx = xmin() + (xmax() - xmin()) * (static_cast<double>(b) + 0.5) / kBins;
        const double y = std::isfinite(bins_[b]) ? bins_[b] : curveAt(bx);
        sweepPts_.push_back({xOf(bx), yOf(std::clamp(y, ymin() - (ymax() - ymin()), ymax() + (ymax() - ymin())))});
      }
      p.series(sweepPts_, 5.0f, ui::mulAlpha(c, 0.07f));
      p.series(sweepPts_, 2.8f, ui::mulAlpha(c, 0.16f));
      p.series(sweepPts_, 1.4f, c);
    } else {
      // The sweep: the columns the dot has passed, joined where they are neighbours.
      sweepPts_.clear();
      for (uint32_t b = 0; b < kBins; ++b) {
        if (!std::isfinite(bins_[b])) {
          if (sweepPts_.size() >= 2) p.polyline(sweepPts_, 1.4f, c);
          sweepPts_.clear();
          continue;
        }
        sweepPts_.push_back({r.x0 + r.width() * (static_cast<float>(b) + 0.5f) / kBins, yOf(bins_[b])});
      }
      if (sweepPts_.size() >= 2) p.polyline(sweepPts_, 1.4f, c);
    }
    if (dotOn() && std::isfinite(liveX_) && std::isfinite(liveY_) && liveX_ >= xmin() && liveX_ <= xmax()) {
      const Vec2 d{xOf(liveX_), yOf(std::clamp(liveY_, ymin(), ymax()))};
      p.glow(d, 8.0f, ui::mulAlpha(c, 0.45f));
      p.disc(d, 3.0f, th.face.ink);
      p.ring(d, 3.0f, 1.0f, c);
    }
    dl.popClip();
  }

  // bug-mod-ghost: the silhouette — the curve at the driven controls' ghost positions, translucent over the solid one.
  void paintGhost(ui::FacePainter& p, const ElementEnv& env) override {
    if (env.target == nullptr || env.theme == nullptr) return;
    if (!derive(*env.target, ghostVersion_, ghostPts_, ghostFinite_)) return;
    const Rect r = plot();
    const ui::FaceTransform& ft = p.transform();
    ui::DrawList& dl = p.drawList();
    dl.pushClip({ft.origin.x + r.x0 * ft.scale, ft.origin.y + r.y0 * ft.scale, ft.origin.x + r.x1 * ft.scale,
                 ft.origin.y + r.y1 * ft.scale});
    const Rgba c = env.theme->device.curve;
    p.polyline(ghostPts_, 3.0f, ui::mulAlpha(c, 0.3f));
    p.polyline(ghostPts_, 1.3f, c);
    dl.popClip();
  }

  void bind(PanelTarget& /*t*/, FaceHost* host) override { host_ = host; }
  VoiceTapReader* voiceReader(PanelTarget& t) const override {
    reader_.self = this;
    return held_ || t.traceFeed(desc_) != nullptr ? &reader_ : nullptr;
  }
  bool pollVoices(PanelTarget& t) override {
    if (!held_) return false;
    if (t.traceFeed(desc_) != feed_) {  // (its feed went or changed: let go; the next paint takes the new one)
      letGo();
      return true;
    }
    if (MetaFace::clockNow() - painted_ > 0.5) {  // not painted lately: hidden
      letGo();
      return false;
    }
    return read();
  }
  bool animating() const noexcept override { return held_ && !settled_; }
  uint64_t liveKey(const PanelTarget& /*t*/) const override { return kAnyChange; }
  void describe(const PanelTarget& /*t*/, std::string& title, std::string& body) const override {
    title = "Shape";
    body = curveValid_ && !departs_ ? "The shape over one cycle; the dot is the output now."
           : curveValid_ ? "What the output was over the last cycle (Jitter, Smooth: it departs from the shape); the dot is now."
                         : "What the output was over the last cycle (a random shape has no fixed curve); the dot is now.";
  }

  // ---- tests (pq/views/panel/plot_display.h) ----
  void showDot(double x, double y) noexcept {
    liveX_ = x;
    liveY_ = y;
    observe(x, y);
  }
  std::optional<double> drawnAt(double x) const {
    const bool curve = curveValid_ && ys_.size() == kPoints;
    if (curve && !departs_) return curveAt(x);
    if (x >= xmin() && x <= xmax()) {
      const auto b = static_cast<uint32_t>(std::min((x - xmin()) / (xmax() - xmin()) * kBins, kBins - 1.0));
      if (std::isfinite(bins_[b])) return bins_[b];
    }
    return curve ? std::optional<double>(curveAt(x)) : std::nullopt;
  }
  bool curveValid() const noexcept { return curveValid_; }

private:
  struct Reader final : VoiceTapReader {
    const PlotDisplay* self = nullptr;
    uint32_t read(std::span<FaceVoice>) override { return 0; }
    uint64_t serial() const noexcept override { return 0; }
    bool live() const noexcept override { return self != nullptr && self->animating(); }
  };

  double xmin() const noexcept { return num("xmin", 0.0); }
  double xmax() const noexcept { const double a = num("xmax", 1.0); return a > xmin() ? a : xmin() + 1.0; }
  double ymin() const noexcept { return num("ymin", -1.0); }
  double ymax() const noexcept { const double a = num("ymax", 1.0); return a > ymin() ? a : ymin() + 1.0; }
  bool dotOn() const noexcept { return num("dot", 1.0) >= 0.5; }
  Rect plot() const noexcept { return {kPad, kPad, desc_.w - kPad, desc_.h - kPad}; }
  float xOf(double x) const noexcept {
    const Rect r = plot();
    return r.x0 + static_cast<float>((x - xmin()) / (xmax() - xmin())) * r.width();
  }
  float yOf(double y) const noexcept {
    const Rect r = plot();
    return r.y1 - static_cast<float>((y - ymin()) / (ymax() - ymin())) * r.height();
  }

  // ---- the curve ----
  void refresh(PanelTarget& t) {
    const bool was = curveValid_;
    const uint64_t before = version_;
    curveValid_ = derive(t, version_, pts_, finite_, &ys_);
    // (a new sweep: the curve went or changed — while the output departs from it, the new curve shows until the dot passes
    // again)
    if ((was && !curveValid_) || version_ != before) clearSweep();
  }
  void clearSweep() noexcept {
    bins_.fill(std::numeric_limits<double>::quiet_NaN());
    clean_.fill(false);
    cleanLeft_ = kBins;
  }
  // The curve's y at x (its points, linearly between them).
  double curveAt(double x) const noexcept {
    if (ys_.size() != kPoints) return std::numeric_limits<double>::quiet_NaN();
    const double u = std::clamp((x - xmin()) / (xmax() - xmin()) * (kPoints - 1), 0.0, static_cast<double>(kPoints - 1));
    const uint32_t k = std::min<uint32_t>(static_cast<uint32_t>(u), kPoints - 2);
    return ys_[k] + (ys_[k + 1] - ys_[k]) * (u - k);
  }
  // LF.3 (ticket 2026-12-17_19-19-46): one (x, y) of the output. It is swept; with a curve, an output off it (outside the
  // span of the curve's two points around x, by more than 1 % of the y range) makes the plot draw what the output was
  // (departs_) until a whole sweep of x passes on the curve again.
  void observe(double x, double y) noexcept {
    sweep(x, y);
    if (!curveValid_ || ys_.size() != kPoints || !std::isfinite(x) || !std::isfinite(y) || x < xmin() || x > xmax()) return;
    const double u = std::clamp((x - xmin()) / (xmax() - xmin()) * (kPoints - 1), 0.0, static_cast<double>(kPoints - 1));
    const uint32_t k = std::min<uint32_t>(static_cast<uint32_t>(u), kPoints - 2);
    const double tol = 0.01 * (ymax() - ymin());
    if (y < std::min(ys_[k], ys_[k + 1]) - tol || y > std::max(ys_[k], ys_[k + 1]) + tol) {
      departs_ = true;
      clean_.fill(false);
      cleanLeft_ = kBins;
      return;
    }
    if (!departs_) return;
    const auto b = static_cast<uint32_t>(std::min((x - xmin()) / (xmax() - xmin()) * kBins, kBins - 1.0));
    if (!clean_[b]) {
      clean_[b] = true;
      if (--cleanLeft_ == 0) departs_ = false;
    }
  }
  bool derive(PanelTarget& t, uint64_t& version, std::vector<Vec2>& pts, bool& finite, std::vector<double>* ys = nullptr) {
    GroupResponses* r = t.responses();
    const doc::Binding* b = binding();
    const GroupResponses::TransferCurve* c =
        r != nullptr && b != nullptr && b->device.valid() ? r->transferCurve(b->device, grid(), gridKey()) : nullptr;
    if (c == nullptr || c->kind == graph::ResponseKind::Unavailable) {
      version = 0;
      return false;
    }
    if (c->version == version) return finite && !pts.empty();
    version = c->version;
    pts.clear();
    if (ys != nullptr) ys->assign(kPoints, 0.0);
    finite = true;
    const double span = ymax() - ymin();
    for (uint32_t k = 0; k < kPoints; ++k) {
      const double y = c->y[static_cast<size_t>(k) * c->out];
      finite = finite && std::isfinite(y);
      if (ys != nullptr) (*ys)[k] = y;
      // (far outside the plot: held just past its edge, so the clipped line keeps its slope into the edge)
      pts.push_back({xOf(xs_[k]), yOf(std::clamp(y, ymin() - span, ymax() + span))});
    }
    return finite;
  }
  const std::vector<float>& grid() {
    if (xs_.empty() || gridFor_ != gridKey()) {
      gridFor_ = gridKey();
      xs_.resize(kPoints);
      for (uint32_t k = 0; k < kPoints; ++k) xs_[k] = static_cast<float>(xmin() + (xmax() - xmin()) * k / (kPoints - 1));
    }
    return xs_;
  }
  uint64_t gridKey() const noexcept {
    const auto q = [](double v) { return static_cast<uint64_t>(static_cast<int64_t>(std::lround(v * 256.0)) & 0xFFFFFF); };
    return 0x504C000000000000ull ^ q(xmin()) << 24 ^ q(xmax());
  }

  // ---- the tap ----
  void hold(PanelTarget& t) {
    if (held_) return;
    feed_ = t.traceFeed(desc_);
    if (feed_ == nullptr) return;
    feed_->acquire(devices::kWantScope);
    feed_->addWaker(this, [this] {
      settled_ = false;
      if (host_ != nullptr)
        if (ui::Widget* w = host_->hostWidget()) w->requestFrame();
    });
    held_ = true;
    settled_ = false;
    end_ = 0;
    (void)read();
  }
  void letGo() {
    if (held_ && feed_ != nullptr) {
      feed_->removeWaker(this);
      feed_->release(devices::kWantScope);
    }
    held_ = false;
    feed_ = nullptr;
  }
  // The frames new since the last read: the newest (x, y), and the sweep when there is no curve. True: something new.
  bool read() {
    if (!held_ || feed_ == nullptr || feed_->scopeChannels() < 3) return false;
    bool settled = true;
    const uint64_t end = feed_->scopeEnd(settled);
    settled_ = settled;
    if (end == end_) return false;
    const auto n = static_cast<uint32_t>(std::min<uint64_t>({end - std::min(end_, end), end, kReadMax}));
    end_ = end;
    if (n == 0) return false;
    x_.resize(n);
    y_.resize(n);
    float* out[devices::SpectrumFeed::kMaxScopeChannels] = {};
    out[1] = x_.data();  // (channel 0: the beat; 1: slot 0; 2: slot 1)
    out[2] = y_.data();
    const uint32_t got = std::min(feed_->scopeRead(end - n, n, out), n);
    if (got == 0) return false;
    for (uint32_t i = n - got; i < n; ++i) observe(x_[i], y_[i]);
    liveX_ = x_[n - 1];
    liveY_ = y_[n - 1];
    return true;
  }
  void sweep(double x, double y) noexcept {
    if (!std::isfinite(x) || !std::isfinite(y) || x < xmin() || x > xmax()) return;
    const auto b = static_cast<uint32_t>(std::min((x - xmin()) / (xmax() - xmin()) * kBins, kBins - 1.0));
    bins_[b] = y;
  }

  FaceHost* host_ = nullptr;
  devices::SpectrumFeed* feed_ = nullptr;
  mutable Reader reader_;
  bool held_ = false, settled_ = true;
  double painted_ = 0.0;
  uint64_t end_ = 0;
  std::vector<float> x_, y_;
  double liveX_ = std::numeric_limits<double>::quiet_NaN(), liveY_ = std::numeric_limits<double>::quiet_NaN();
  std::array<double, kBins> bins_ = [] {
    std::array<double, kBins> a{};
    a.fill(std::numeric_limits<double>::quiet_NaN());
    return a;
  }();
  std::array<bool, kBins> clean_{};  // LF.3: the columns passed on the curve since the output last departed from it
  uint32_t cleanLeft_ = kBins;
  bool departs_ = false;
  std::vector<Vec2> sweepPts_;
  std::vector<float> xs_;
  uint64_t gridFor_ = 0;
  std::vector<Vec2> pts_;
  std::vector<double> ys_;
  uint64_t version_ = 0;
  bool curveValid_ = false, finite_ = false;
  uint64_t ghostVersion_ = 0;  // bug-mod-ghost: the silhouette's evaluation and points
  bool ghostFinite_ = false;
  std::vector<Vec2> ghostPts_;
};

std::unique_ptr<Element> makePlot(const doc::PanelElement& d) { return std::make_unique<PlotDisplay>(d); }

}  // namespace

void registerPlotElement(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                     float, float, ElementFactory)) {
  reg("plot", "Shape Plot", PlotDisplay::kStyle, kSlots, 160, 100, &makePlot);
}

namespace test {

bool showPlotDot(Element& e, double x, double y) {
  auto* p = dynamic_cast<PlotDisplay*>(&e);
  if (p == nullptr) return false;
  p->showDot(x, y);
  return true;
}

std::optional<double> plotDrawn(const Element& e, double x) {
  const auto* p = dynamic_cast<const PlotDisplay*>(&e);
  if (p == nullptr) return std::nullopt;
  return p->drawnAt(x);
}

}  // namespace test

}  // namespace pq::views::panel
