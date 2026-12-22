// LV.2: the Matrix's routing view ("matrixroute"; pq/views/panel/matrix_route.h). UI thread only.

#include "pq/views/panel/matrix_route.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "elements_internal.h"
#include "pq/document/lanes.h"
#include "pq/document/model.h"
#include "pq/document/modules_lanes.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

bool MatrixRouteWeights::update(uint32_t lanes, double mix) noexcept {
  if (!doc::laneCountValid(lanes)) lanes = 0;
  mix = std::clamp(std::isfinite(mix) ? mix : 0.0, 0.0, 1.0);
  if (lanes == lanes_ && mix == mix_) return false;
  lanes_ = lanes;
  mix_ = mix;
  if (lanes != 0) doc::matrixMixWeights(lanes, mix, m_);
  ++computed_;
  return true;
}

bool MatrixRouteWeights::shown(uint32_t out, uint32_t in) const noexcept {
  return out < lanes_ && in < lanes_ && std::abs(weight(out, in)) >= kShownBelow;
}

uint32_t MatrixRouteWeights::shownCount() const noexcept {
  uint32_t n = 0;
  for (uint32_t i = 0; i < lanes_; ++i)
    for (uint32_t j = 0; j < lanes_; ++j) n += shown(i, j) ? 1u : 0u;
  return n;
}

namespace {

constexpr std::string_view kSlots[] = {"mix", "lanes"};
constexpr float kHeadH = 9.0f;   // the row of names (In · Mix k · Out)
constexpr float kSide = 4.0f;    // the dots' inset from the sides
constexpr float kGap = 16.0f;    // between two bundles: the stage's delays
constexpr float kNamePx = 6.0f;

uint64_t hashMix(uint64_t h, uint64_t v) noexcept { return (h ^ v) * 0x100000001B3ull + (h >> 29); }

class MatrixRoute final : public Element {
public:
  static constexpr StyleSpec kStyle[] = {
      {"positive", StyleSpec::Type::Token, 0, "value"},
      {"negative", StyleSpec::Type::Token, 0, "signal"},
  };
  using Element::Element;

  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    if (env.target != nullptr) readGroup(*env.target);
    paint(p, env, live_, false);
  }
  // The ghost: only the cables (the modulated Mix); the dots, bars and names do not move with it.
  void paintGhost(ui::FacePainter& p, const ElementEnv& env) override { paint(p, env, ghost_, true); }
  uint64_t liveKey(const PanelTarget& t) const override {
    readGroup(t);
    uint64_t h = 0x4D524F55ull;
    if (const doc::Binding* b = binding()) {
      h = hashMix(h, t.info(*b).generation);
      h = hashMix(h, std::bit_cast<uint64_t>(t.position(*b)));
    }
    return hashMix(h, (static_cast<uint64_t>(lanes_) << 40) ^ (static_cast<uint64_t>(stages_) << 32) ^ off_);
  }
  void describe(const PanelTarget& t, std::string& title, std::string& body) const override {
    readGroup(t);
    title = "Routing: " + std::to_string(lanes_) + " lanes" + (stages_ > 1 ? ", " + std::to_string(stages_) + " stages" : "");
    body = "Where each input lane (left) goes in each output lane (right) at the current Mix: orange adds, blue subtracts, "
           "a stronger line carries more. Mix 0 passes every lane straight; Mix 1 spreads each over all lanes. Between "
           "stages, the bars are the lanes' delays.";
  }

private:
  double mixOf(const PanelTarget& t) const {
    const doc::Binding* b = binding();
    if (b == nullptr) return 0.0;
    const BoundInfo& info = t.info(*b);
    const double pos = t.position(*b);
    return info.valid ? dsp::evalCurve(info.curve, pos) : pos;
  }
  // N, Stages and the lane mask from the Matrix group (slot 1), once per document and target revision.
  void readGroup(const PanelTarget& t) const {
    const doc::Project* p = t.project();
    if (p == nullptr) return;
    const uint64_t rev = t.revision();
    if (p == of_ && rev == rev_) return;
    of_ = p;
    rev_ = rev;
    lanes_ = 0, stages_ = 1, off_ = 0;
    const doc::Binding* b = binding(1);
    if (b == nullptr) return;
    const doc::Device* g = doc::findDevice(*p, b->device).device;
    if (g == nullptr) return;
    if (const doc::DeviceValue* v = g->setting(doc::kLaneCountSetting); v != nullptr && v->value >= 1.0 && v->value <= 16.0)
      lanes_ = doc::laneCountValid(static_cast<uint32_t>(v->value)) ? static_cast<uint32_t>(v->value) : 0u;
    if (const doc::DeviceValue* v = g->setting(doc::kMatrixStagesSetting); v != nullptr && v->value >= 1.0 && v->value <= doc::kMaxMatrixStages)
      stages_ = static_cast<uint32_t>(v->value);
    off_ = lanes_ != 0 ? doc::laneMaskOn(doc::laneMaskOff(*g), lanes_) : 0u;
  }
  bool off(uint32_t lane) const noexcept { return lane < 32 && ((off_ >> lane) & 1u) != 0; }

  void paint(ui::FacePainter& p, const ElementEnv& env, MatrixRouteWeights& w, bool ghost) {
    const ui::Theme& th = *env.theme;
    const uint32_t n = lanes_, s = std::max<uint32_t>(stages_, 1);
    if (n == 0 || env.target == nullptr) return;
    (void)w.update(n, mixOf(*env.target));
    const float W = desc_.w, H = desc_.h;
    const float pitch = (H - kHeadH - 1.0f) / static_cast<float>(n);
    const float x0 = kSide, x1 = W - kSide;
    const float gap = s > 1 ? kGap : 0.0f;
    const float bw = (x1 - x0 - gap * static_cast<float>(s - 1)) / static_cast<float>(s);
    const auto laneY = [&](uint32_t i) { return kHeadH + (static_cast<float>(i) + 0.5f) * pitch; };
    const auto bundleX = [&](uint32_t k) { return x0 + static_cast<float>(k) * (bw + gap); };
    const Rgba pos = colour(th, "positive", "value", th.face.value), neg = colour(th, "negative", "signal", th.face.signal);

    // The cables: one line per shown weight per bundle (the same matrix at every stage).
    for (uint32_t k = 0; k < s; ++k) {
      const float a = bundleX(k), b = a + bw;
      for (uint32_t i = 0; i < n; ++i)
        for (uint32_t j = 0; j < n; ++j) {
          const double v = w.weight(i, j);
          const float m = static_cast<float>(std::abs(v));
          if (m < MatrixRouteWeights::kShownBelow) continue;
          const float alpha = (0.22f + 0.78f * m) * (off(i) || off(j) ? 0.25f : 1.0f);
          p.line({a, laneY(j)}, {b, laneY(i)}, 0.3f + 0.9f * m, ui::mulAlpha(v > 0.0 ? pos : neg, alpha));
        }
    }
    if (ghost) return;

    // The delays between bundles: a thin lane line and a bar as long as the lane's share of the stage's span.
    const float barH = std::clamp(pitch * 0.45f, 0.8f, 3.0f);
    const Rgba lane = ui::mulAlpha(th.face.ink, 0.25f), bar = ui::mulAlpha(th.face.ink, 0.6f);
    for (uint32_t k = 1; k < s; ++k) {
      const float a = bundleX(k) - gap, b = bundleX(k);
      for (uint32_t i = 0; i < n; ++i) {
        const float y = laneY(i), dim = off(i) ? 0.35f : 1.0f;
        p.line({a, y}, {b, y}, 0.5f, ui::mulAlpha(lane, dim));
        const float len = (gap - 5.0f) * static_cast<float>(doc::matrixStageTime(n, k, i));
        p.roundedRect({a + 2.5f, y - barH * 0.5f, a + 2.5f + std::max(len, 0.8f), y + barH * 0.5f}, barH * 0.5f, ui::mulAlpha(bar, dim));
      }
    }
    // The dots: every bundle's inputs and outputs.
    const float r = std::clamp(pitch * 0.26f, 0.8f, 2.2f);
    const Rgba dot = th.face.ink;
    for (uint32_t k = 0; k < s; ++k)
      for (const float x : {bundleX(k), bundleX(k) + bw})
        for (uint32_t i = 0; i < n; ++i) p.disc({x, laneY(i)}, r, ui::mulAlpha(dot, off(i) ? 0.3f : 0.85f));
    // The names: In, Mix k (S > 1) / Mix, Out.
    const Rgba ink = ui::mulAlpha(th.face.ink, 0.6f);
    const float ny = kHeadH * 0.5f;
    p.textAligned({x0, ny}, "In", kNamePx, ink, 0.0f);
    p.textAligned({x1, ny}, "Out", kNamePx, ink, 1.0f);
    for (uint32_t k = 0; k < s; ++k) {
      const char* names[] = {"Mix 1", "Mix 2", "Mix 3", "Mix 4"};
      p.text({bundleX(k) + bw * 0.5f, ny}, s > 1 ? names[std::min<uint32_t>(k, 3)] : "Mix", kNamePx, ink);
    }
  }

  MatrixRouteWeights live_, ghost_;  // the ghost pass's own cache: live and ghost alternate every frame
  mutable const doc::Project* of_ = nullptr;
  mutable uint64_t rev_ = 0;
  mutable uint32_t lanes_ = 0, stages_ = 1, off_ = 0;
};

std::unique_ptr<Element> makeMatrixRoute(const doc::PanelElement& d) { return std::make_unique<MatrixRoute>(d); }

}  // namespace

void registerMatrixRouteElement(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                            float, float, ElementFactory)) {
  reg("matrixroute", "Matrix Routing", MatrixRoute::kStyle, kSlots, 164, 96, &makeMatrixRoute);
}

}  // namespace pq::views::panel
