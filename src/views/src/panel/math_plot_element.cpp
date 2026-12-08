// MX.12 (docs/plans/MX.md "MX.12"; pq/document/modules.h kMathPlotId; pq/document/math_plot.h): the Math face's
// FUNCTION PLOT (`mathplot`) — the equation itself drawn, beside the Out scope's picture of what it does over time.
//
//   data       the element's `equation` field (doc::mathPanel writes it; the panel is rebuilt with every equation) and
//              the letters' values: a letter's typed value (its Control slot: the knob's curve at its position), or —
//              while a cable replaces it (PanelTarget::replaced) — its newest sample on the face's trace tap. The curve
//              is doc::mathPlotStatic / mathPlotResponse of the equation (its reference rules, the engine's oracle), not
//              of the lowered graph: no lowering is waited for, any letter can be the plotted one, and a cabled letter
//              is just a value (the lowered transfer machinery, GroupTransfer, has none of these: it evaluates a
//              group's In → Out, in dB, and gives no curve when a signal from outside drives the circuit).
//   static     x = the plotted letter over −1 … 1, y = Out auto-fitted to the curve (8 % padding; a flat curve ± 1 about
//              its value), a rule at 0 brighter on both axes, a step drawn as an edge (math_plot.h). The live dot: the
//              newest (letter, Out) sample of the tap, while it falls inside the plot.
//   response   (memory in x: a delay over it, y) |H| in dB over log frequency, 20 Hz … the base rate's Nyquist
//              (evaluated at the module's oversampled rate), dB fitted in 6 dB steps (24 … 96 dB tall). No curve when
//              the circuit is not linear in x or its response does not decay: a short label says which.
//   cost       a curve is computed in the paint that first needs it — when the equation (a new element), a typed
//              value, the Tolerance, the rate or the oversampling changed; a cabled letter's live value at most
//              15 times a second, and only when it moved — never per frame otherwise; a paint draws the cached points,
//              rules and labels (no allocation). The tap's window is the trace scopes' (TraceTail): acquired at the
//              first paint, let go after 0.5 s without one, so a face off screen computes and reads nothing.
// UI thread only.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "elements_internal.h"
#include "pq/document/math_plot.h"
#include "pq/document/modules.h"
#include "pq/dsp/curve.h"
#include "pq/views/meta/meta_face.h"
#include "pq/views/panel/math_plot.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

namespace {

constexpr std::string_view kSlots[] = {"group", "tolerance"};
constexpr StyleSpec kStyle[] = {{"equation", StyleSpec::Type::Text, 0, ""}, {"letters", StyleSpec::Type::Text, 0, ""}};
constexpr uint32_t kStaticPoints = 256, kResponsePoints = 160;
constexpr float kPad = 4.0f, kLabelPx = 5.0f;
constexpr double kLiveInterval = 1.0 / 15.0;  // a cabled letter's value: at most this often
constexpr double kLowHz = 20.0;

std::string numLabel(double v) {
  char b[24];
  const double a = std::fabs(v);
  if (a != 0.0 && (a >= 1e4 || a < 1e-3)) std::snprintf(b, sizeof b, "%.0e", v);
  else std::snprintf(b, sizeof b, "%g", std::fabs(v) < 1e-12 ? 0.0 : v);
  return b;
}
std::string hzLabel(double hz) {
  char b[16];
  if (hz >= 1000.0) std::snprintf(b, sizeof b, "%gk", hz / 1000.0);
  else std::snprintf(b, sizeof b, "%g", hz);
  return b;
}
// A rule step of about span / 4: 1, 2 or 5 × 10^k.
double niceStep(double span) {
  const double raw = span / 4.0, mag = std::pow(10.0, std::floor(std::log10(raw)));
  const double f = raw / mag;
  return (f < 1.5 ? 1.0 : f < 3.5 ? 2.0 : f < 7.5 ? 5.0 : 10.0) * mag;
}

class MathPlot final : public Element {
public:
  explicit MathPlot(doc::PanelElement d) : Element(std::move(d)) {
    expr_ = doc::parseMathExpr(desc_.text("equation", ""));
    if (expr_) setup_ = doc::mathPlotSetup(*expr_);
    const std::string_view names = desc_.text("letters", "");
    for (const char c : names)
      if (c >= 'A' && c <= 'Z') letters_.push_back(static_cast<uint32_t>(c - 'A'));
    // The trace scopes' twin (kind scope, the tap's signals) names the face's one tap for the feed.
    twin_.kind = "scope";
    for (size_t s = doc::kMathPlotValueSlot + letters_.size(); s < desc_.bindings.size(); ++s) twin_.bindings.push_back(desc_.bindings[s]);
    traces_ = twin_.bindings.size() >= 2;
    // What it reads, as bindings of its own (the panel's Data slots only name the blocks: the plot is no control of
    // them): each letter's typed value, the Tolerance, the group's oversampling.
    for (size_t i = 0; i < letters_.size(); ++i) {
      const doc::Binding* b = binding(doc::kMathPlotValueSlot + i);
      values_.push_back(doc::controlBinding(b != nullptr ? b->device : doc::DeviceId{}, std::string(doc::kValueParam)));
    }
    if (const doc::Binding* b = binding(1)) tolerance_ = doc::controlBinding(b->device, std::string(doc::kValueParam));
    if (const doc::Binding* b = binding(0)) oversample_ = doc::settingBinding(b->device, std::string(doc::kGroupOversample));
    for (size_t i = 0; i < letters_.size(); ++i)
      if (letters_[i] == setup_.letter) xSlot_ = static_cast<int>(i);
    outSlot_ = static_cast<int>(twin_.bindings.size()) - 1;
  }
  ~MathPlot() override { tail_.letGo(); }

  // ---- static layer: the well ----
  uint32_t staticLayerCount() const noexcept override { return 1; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t /*layer*/) const noexcept override { return th.device.display; }
  void paintStatic(ui::FacePainter& p, uint32_t /*layer*/) const override {
    p.roundedRect({0.0f, 0.0f, desc_.w, desc_.h}, 4.0f, ui::rgba(255, 255, 255));
  }

  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    dot_ = false;
    if (env.target != nullptr) {
      painted_ = clock();
      if (traces_) (void)tail_.hold(*env.target, twin_);
      refresh(*env.target);
    }
    const Rect r = plot();
    // Rules (faint), the zero rules (brighter), labels — all cached at the evaluation.
    for (const float x : xRules_) p.line({x, r.y0}, {x, r.y1}, 0.6f, th.device.displayGrid);
    for (const float y : yRules_) p.line({r.x0, y}, {r.x1, y}, 0.6f, th.device.displayGrid);
    if (xZero_) p.line({*xZero_, r.y0}, {*xZero_, r.y1}, 0.8f, th.device.displayGridMajor);
    if (yZero_) p.line({r.x0, *yZero_}, {r.x1, *yZero_}, 0.8f, th.device.displayGridMajor);
    for (const Label& l : labels_) p.textAligned(l.at, l.text, kLabelPx, th.device.displayText, l.align);
    ui::DrawList& dl = p.drawList();
    const ui::FaceTransform& ft = p.transform();
    dl.pushClip({ft.origin.x + r.x0 * ft.scale, ft.origin.y + r.y0 * ft.scale, ft.origin.x + r.x1 * ft.scale,
                 ft.origin.y + r.y1 * ft.scale});
    const Rgba c = th.device.curve;
    if (curve_ && pts_.size() >= 2) {
      // (a polyline, not a series: a step is two points at one x — a spline through them would overshoot)
      p.polyline(pts_, 4.0f, ui::mulAlpha(c, 0.1f));
      p.polyline(pts_, 1.4f, c);
      if (setup_.mode == doc::MathPlotMode::Static && tail_.held() && xSlot_ >= 0) {
        const float x = tail_.newest(static_cast<size_t>(xSlot_)), y = tail_.newest(static_cast<size_t>(outSlot_));
        if (std::isfinite(x) && std::isfinite(y) && x >= -1.0f && x <= 1.0f && y >= lo_ && y <= hi_) {
          dotAt_ = {xOf(x), yOf(y)};
          dot_ = true;
          p.glow(dotAt_, 8.0f, ui::mulAlpha(c, 0.45f));
          p.disc(dotAt_, 3.0f, th.face.ink);
          p.ring(dotAt_, 3.0f, 1.0f, c);
        }
      }
    } else if (!label_.empty()) {
      p.text({(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f}, label_, 7.0f, th.device.displayText);
    }
    dl.popClip();
  }
  bool ghosted(const PanelTarget& /*t*/) const override { return false; }
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}
  uint64_t liveKey(const PanelTarget& /*t*/) const override { return kAnyChange; }

  // ---- the tap (the live dot, a cabled letter's value) ----
  bool pollVoices(PanelTarget& t) override {
    if (!tail_.held()) return false;
    if (clock() - painted_ > 0.5) {  // not painted lately: off screen or hidden — let go
      tail_.letGo();
      return false;
    }
    return tail_.poll(t, twin_);
  }
  VoiceTapReader* voiceReader(PanelTarget& t) const override { return traces_ ? tail_.reader(t, twin_) : nullptr; }
  bool animating() const noexcept override { return tail_.live(); }

  void describe(const PanelTarget& /*t*/, std::string& title, std::string& body) const override {
    const char x[2] = {static_cast<char>('A' + setup_.letter), 0};
    if (setup_.mode == doc::MathPlotMode::Response) {
      title = "Plot: frequency response";
      body = std::string("The equation has memory in ") + x +
             ", so Out is no single function of it: its magnitude response from " + x +
             " to Out instead (the other letters held at their values), exact while the equation is linear in " + x + ".";
    } else {
      title = "Plot: Out over " + std::string(x);
      body = std::string("Out as ") + x + " goes from -1 to 1, the other letters at their typed values (a cabled letter at its live "
                                         "value). The dot is the live input and output.";
    }
  }

  test::MathPlotState state() const {
    test::MathPlotState s;
    s.mode = setup_.mode == doc::MathPlotMode::Static     ? test::MathPlotState::Mode::Static
             : setup_.mode == doc::MathPlotMode::Response ? test::MathPlotState::Mode::Response
                                                          : test::MathPlotState::Mode::None;
    s.curve = curve_;
    s.label = label_;
    s.points = pts_;
    s.lo = lo_, s.hi = hi_;
    s.letter = setup_.letter;
    s.evaluations = evaluations_;
    s.dot = dot_;
    s.dotAt = dotAt_;
    return s;
  }

private:
  struct Label {
    Vec2 at;
    std::string text;
    float align = 0.0f;
  };
  static double clock() { return MetaFace::clockNow(); }
  Rect plot() const noexcept { return {kPad, kPad, desc_.w - kPad, desc_.h - kPad}; }
  // Static: x −1 … 1; response: log frequency 20 Hz … Nyquist.
  float xOf(double x) const noexcept {
    const Rect r = plot();
    const double u = setup_.mode == doc::MathPlotMode::Response ? std::log(x / kLowHz) / std::log(nyquist_ / kLowHz) : (x + 1.0) * 0.5;
    return r.x0 + static_cast<float>(u) * r.width();
  }
  float yOf(double y) const noexcept {
    const Rect r = plot();
    const double span = hi_ - lo_;
    // (far outside: held just past the edge, so the clipped line keeps its slope into it)
    const double u = std::clamp((y - lo_) / span, -1.0, 2.0);
    return r.y1 - static_cast<float>(u) * r.height();
  }
  static double value(const PanelTarget& t, const doc::Binding& b) {
    if (!b.device.valid()) return 0.0;
    return dsp::evalCurveUnits(t.info(b).curve, std::clamp(t.position(b), 0.0, 1.0));
  }

  // The values now; a new curve when they moved (see the file comment).
  void refresh(PanelTarget& t) {
    if (!expr_ || setup_.mode == doc::MathPlotMode::None) return;
    std::array<double, doc::kMathLetters> v{};
    std::array<bool, doc::kMathLetters> live{};
    for (size_t i = 0; i < letters_.size(); ++i) {
      const uint32_t l = letters_[i];
      if (l == setup_.letter) continue;  // (the plotted one: unread)
      const doc::Binding& b = values_[i];
      if (!b.device.valid()) continue;
      if (t.replaced(b)) {
        if (const float x = tail_.newest(i); std::isfinite(x)) {
          v[l] = x;
          live[l] = true;
          continue;
        }
      }
      v[l] = value(t, b);
    }
    const double tol = value(t, tolerance_);
    const double os = std::exp2(std::round(std::clamp(value(t, oversample_), 0.0, 3.0)));
    const double rate = t.sampleRate();
    bool typed = !evaluated_ || tol != tol_ || rate != rate_ || os != os_, moved = false;
    for (uint32_t l = 0; l < doc::kMathLetters; ++l) {
      if (v[l] == held_[l]) continue;
      if (!live[l]) typed = true;
      else if (std::fabs(v[l] - held_[l]) > 1e-5 * std::max(1.0, std::fabs(v[l]))) moved = true;
    }
    const double now = clock();
    if (!typed && !(moved && now - evaluatedAt_ >= kLiveInterval)) return;
    held_ = v, tol_ = tol, rate_ = rate, os_ = os;
    evaluatedAt_ = now;
    evaluated_ = true;
    evaluate();
  }

  void evaluate() {
    ++evaluations_;
    pts_.clear();
    xRules_.clear();
    yRules_.clear();
    labels_.clear();
    xZero_.reset();
    yZero_.reset();
    label_.clear();
    curve_ = false;
    const Rect r = plot();
    if (setup_.mode == doc::MathPlotMode::Static) {
      doc::mathPlotStatic(*expr_, setup_, held_, tol_, kStaticPoints, raw_);
      double lo = std::numeric_limits<double>::infinity(), hi = -lo;
      for (const doc::MathPlotPoint& q : raw_)
        if (std::isfinite(q.y)) lo = std::min(lo, q.y), hi = std::max(hi, q.y);
      if (!(hi >= lo)) {
        label_ = "no value";
        return;
      }
      if (hi - lo <= 1e-12 * std::max(1.0, std::fabs(hi))) {
        lo -= 1.0;
        hi += 1.0;
      } else {
        const double pad = 0.08 * (hi - lo);
        lo -= pad;
        hi += pad;
      }
      lo_ = lo, hi_ = hi;
      for (const doc::MathPlotPoint& q : raw_)
        if (std::isfinite(q.y)) pts_.push_back({xOf(q.x), yOf(q.y)});
      curve_ = true;
      // x: rules at ±0.5, 0 brighter; labels −1, 0, 1 and the letter.
      for (const double x : {-0.5, 0.5}) xRules_.push_back(xOf(x));
      xZero_ = xOf(0.0);
      const char name[2] = {static_cast<char>('A' + setup_.letter), 0};
      labels_.push_back({{r.x0 + 1.5f, r.y1 - 2.5f}, "-1", 0.0f});
      labels_.push_back({{xOf(0.0) + 1.5f, r.y1 - 2.5f}, "0", 0.0f});
      labels_.push_back({{r.x1 - 1.5f, r.y1 - 2.5f}, std::string("1  ") + name, 1.0f});
      // y: nice rules, 0 brighter, each labelled at the left.
      const double step = niceStep(hi - lo);
      for (double y = std::ceil(lo / step) * step; y <= hi + 1e-12 * step; y += step) {
        if (std::fabs(y) < 1e-9 * step) continue;
        yRules_.push_back(yOf(y));
        if (yOf(y) < r.y1 - 8.0f && yOf(y) > r.y0 + 3.0f) labels_.push_back({{r.x0 + 1.5f, yOf(y) - 2.5f}, numLabel(y), 0.0f});
      }
      if (lo < 0.0 && hi > 0.0) yZero_ = yOf(0.0);
      return;
    }
    // Response.
    nyquist_ = rate_ * 0.5;
    if (hz_.size() != kResponsePoints || hzRate_ != rate_) {
      hz_.resize(kResponsePoints);
      for (uint32_t k = 0; k < kResponsePoints; ++k)
        hz_[k] = kLowHz * std::pow(nyquist_ / kLowHz, static_cast<double>(k) / (kResponsePoints - 1));
      hzRate_ = rate_;
    }
    db_.resize(kResponsePoints);
    const doc::MathResponse res = doc::mathPlotResponse(*expr_, setup_, held_, tol_, rate_ * os_, hz_, db_);
    for (const double hz : {100.0, 1000.0, 10000.0})
      if (hz < nyquist_) {
        xRules_.push_back(xOf(hz));
        labels_.push_back({{xOf(hz), r.y1 - 2.5f}, hzLabel(hz), 0.5f});
      }
    if (res.kind != doc::MathResponseKind::Exact) {
      lo_ = -24.0, hi_ = 6.0;
      label_ = res.kind == doc::MathResponseKind::Nonlinear  ? "nonlinear with memory: no single curve"
               : res.kind == doc::MathResponseKind::Unstable ? "unstable: the response does not decay"
                                                            : "too slow to settle: no curve";
      return;
    }
    double top = -std::numeric_limits<double>::infinity(), bottom = -top;
    for (const double d : db_)
      if (std::isfinite(d)) top = std::max(top, d), bottom = std::min(bottom, d);
    if (!(top >= bottom)) top = 0.0, bottom = -24.0;  // (H = 0: x never reaches Out — the curve lies on the floor)
    double hi = std::ceil((top + 1.0) / 6.0) * 6.0, lo = std::floor((bottom - 1.0) / 6.0) * 6.0;
    lo = std::clamp(lo, hi - 96.0, hi - 24.0);
    lo_ = lo, hi_ = hi;
    for (uint32_t k = 0; k < kResponsePoints; ++k) pts_.push_back({xOf(hz_[k]), yOf(std::isfinite(db_[k]) ? db_[k] : lo - 1e3)});
    curve_ = true;
    const double step = hi - lo > 48.0 ? 24.0 : hi - lo > 24.0 ? 12.0 : 6.0;
    for (double d = std::ceil(lo / step) * step; d <= hi + 1e-9; d += step) {
      if (std::fabs(d) < 1e-9) continue;
      yRules_.push_back(yOf(d));
      if (yOf(d) < r.y1 - 8.0f && yOf(d) > r.y0 + 3.0f) labels_.push_back({{r.x0 + 1.5f, yOf(d) - 2.5f}, numLabel(d) + " dB", 0.0f});
    }
    if (lo < 0.0 && hi > 0.0) yZero_ = yOf(0.0);
  }

  std::optional<doc::MathExpr> expr_;
  doc::MathPlotSetup setup_;
  std::vector<uint32_t> letters_;  // the face's letters, in row (slot) order
  doc::PanelElement twin_;
  bool traces_ = false;
  int xSlot_ = -1, outSlot_ = 0;   // the plotted letter's and Out's slots of the tap
  std::vector<doc::Binding> values_;  // each letter's typed value (Control), in `letters_` order
  doc::Binding tolerance_, oversample_;
  TraceTail tail_;
  double painted_ = 0.0;
  // The values the curve was computed at.
  std::array<double, doc::kMathLetters> held_{};
  double tol_ = 0.0, rate_ = 0.0, os_ = 1.0, evaluatedAt_ = -1e9;
  bool evaluated_ = false;
  uint64_t evaluations_ = 0;
  // The curve and its axes (element units), from the last evaluation.
  std::vector<doc::MathPlotPoint> raw_;
  std::vector<double> hz_, db_;
  double hzRate_ = 0.0, nyquist_ = 24000.0;
  std::vector<Vec2> pts_;
  std::vector<float> xRules_, yRules_;
  std::optional<float> xZero_, yZero_;
  std::vector<Label> labels_;
  std::string label_;
  double lo_ = -1.0, hi_ = 1.0;
  bool curve_ = false;
  bool dot_ = false;
  Vec2 dotAt_{};
};

std::unique_ptr<Element> makeMathPlot(const doc::PanelElement& d) { return std::make_unique<MathPlot>(d); }

}  // namespace

void registerMathPlotElement(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                         float, float, ElementFactory)) {
  reg(doc::kMathPlotKind, "Function Plot", kStyle, kSlots, 284, doc::kMathPlotH, &makeMathPlot);
}

namespace test {
std::optional<MathPlotState> mathPlotState(const Element& e) {
  const auto* m = dynamic_cast<const MathPlot*>(&e);
  if (m == nullptr) return std::nullopt;
  return m->state();
}
}  // namespace test

}  // namespace pq::views::panel
