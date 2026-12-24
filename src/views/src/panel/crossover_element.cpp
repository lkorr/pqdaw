// MB.2 (docs/plans/TD.md "MB.2"): the Multiband Split's face elements (pq/document/modules.h "the Multiband Split"):
//
//   crossover      the FILTER DISPLAY (slot 0: a Signal binding on the module group's In — it names the group and is the
//                  input spectrum's tap). x = log frequency 20 Hz … 20 kHz, y = dB (+24 … −36, a rule every 12 dB).
//                  Layers: each band's region (between its crossovers) tinted faintly in its colour, the live input
//                  spectrum faint behind (devices::SpectrumPlot on the same axis: the PFFFT analyser), the grid, each
//                  band's response curve in its colour (its Gain included; a muted band, or one silenced by another's
//                  Solo, dimmed), the total (Out: every band at its Gain, Mute and Solo) thin in the response colour,
//                  one HANDLE per crossover (a thin vertical line, a grab knob on the axis) and one DOT per band at its
//                  centre (the log-centre of its range) on its curve.
//   crossoverband  a band row's text (slot 0 as above; style `band` = its position, `part` = name | range): the name in
//                  the band's colour on its colour swatch with its gain, or its range ("125 Hz – 450 Hz").
//
// Curves: the kernel's own analytic magnitude (pq/dsp/crossover.h, kernels_crossover.cpp): every split section is a
// TPT SVF / one-pole, i.e. the bilinear transform of its analog prototype prewarped at its crossover, so H(f) is the
// prototype at s = j·tan(πf/fs) / tan(πfc/fs) — LR4 low = LP2², high = HP2², allpass (s² − √2s + 1) / (s² + √2s + 1);
// LR2 low = 1 / (1 + s)², high = −s² / (1 + s)², allpass (1 − s) / (1 + s); 6 dB low = 1 / (1 + s), high = 1 − low —
// run through the same balanced plans as the kernel (split at the middle crossover, each half through the other half's
// allpasses), the frequencies sanitised as the kernel does (dsp::crossoverClamp at the target's rate). Complex, so the
// total is exact (the bands at 0 dB sum to an allpass: a flat line).
//
// Gestures (edits through the PanelTarget; one undo step each): drag a handle along x — its crossover's frequency (held
// 1/6 octave inside its neighbours; Shift: fine), its value shown over it while dragging; double-click a handle — the
// crossover's default; drag a dot up / down — the band's Gain (Shift: fine; its value shown); double-click a dot — 0 dB.
// A press anywhere else is the host's (a block: its move).
//
// Cost: the curves are recomputed only when what they depend on changes (the crossovers, Slope, gains, mutes, solos,
// band count, rate: a key compared per paint); kPoints · (splits + plan ops) complex products, ≈ 6 k for 5 bands. The
// geometry is drawn every paint; the spectrum is the shared analyser's frame (polled per displayed frame, none while
// nothing plays). UI thread only.

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdio>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "elements_internal.h"
#include "pq/document/modules_eq.h"
#include "pq/dsp/crossover.h"
#include "pq/dsp/curve.h"
#include "pq/ui/fine_drag.h"
#include "pq/ui/theme.h"
#include "pq/views/devices/spectrum_plot.h"
#include "pq/views/panel/crossover_display.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

namespace {

constexpr uint32_t kMax = doc::kMultibandMaxBands;
constexpr double kLoHz = dsp::kCrossoverMinHz, kHiHz = dsp::kCrossoverMaxHz;
const double kSpan = std::log(kHiHz / kLoHz);
constexpr double kTopDb = 24.0, kBotDb = -36.0, kGainDb = 24.0;
constexpr uint32_t kPoints = 320;  // log-spaced over the axis (≈ 1 per unit across a 360-unit display)

double hzOfT(double t) noexcept { return kLoHz * std::exp(std::clamp(t, 0.0, 1.0) * kSpan); }
double tOfHz(double hz) noexcept { return std::log(std::clamp(hz, kLoHz, kHiHz) / kLoHz) / kSpan; }
const std::array<double, kPoints>& grid() {
  static const std::array<double, kPoints> g = [] {
    std::array<double, kPoints> v{};
    for (uint32_t k = 0; k < kPoints; ++k) v[k] = hzOfT(static_cast<double>(k) / (kPoints - 1));
    return v;
  }();
  return g;
}

Rgba bandColour(uint32_t nameIndex) noexcept {
  return ui::signal_theme::kCrossoverBands[std::min<uint32_t>(nameIndex, std::size(ui::signal_theme::kCrossoverBands) - 1)];
}

std::string fmt(const char* f, double v) {
  char b[48];
  std::snprintf(b, sizeof b, f, v);
  return b;
}
// "125 Hz", "3.5 kHz", "20 kHz".
std::string hzText(double hz) {
  if (hz < 999.5) return fmt("%.0f Hz", hz);
  const double k = hz / 1000.0;
  return std::fabs(k - std::round(k)) < 0.05 ? fmt("%.0f kHz", k) : fmt("%.1f kHz", k);
}

doc::Binding valueOf(doc::DeviceId block) {
  return block.valid() ? doc::controlBinding(block, std::string(doc::kValueParam)) : doc::Binding{};
}
double unitsOf(const PanelTarget& t, const doc::Binding& b) {
  if (!b.bound()) return std::numeric_limits<double>::quiet_NaN();
  const BoundInfo& i = t.info(b);
  if (!i.valid) return std::numeric_limits<double>::quiet_NaN();
  return dsp::evalCurveUnits(i.curve, std::clamp(t.position(b), 0.0, 1.0));
}
// The knob position of `b` that gives `units`.
double positionOf(PanelTarget& t, const doc::Binding& b, double units) {
  const BoundInfo& i = t.info(b);
  if (!i.valid) return t.position(b);
  return std::clamp(dsp::curvePosition(i.curve, dsp::curveOutput(i.curve, units), t.position(b)), 0.0, 1.0);
}

// ---- the module as the face shows it -------------------------------------------------------------------------------

struct Bands {
  doc::DeviceId group;
  uint32_t count = 0;  // 0: not a Multiband Split (or no document)
  uint32_t name[kMax]{};
  doc::Binding xo[kMax - 1], gain[kMax], mute[kMax], solo[kMax], slope;
  double hz[kMax - 1]{}, db[kMax]{};
  bool muted[kMax]{}, soloed[kMax]{};
  dsp::CrossoverSlope slopeV = dsp::CrossoverSlope::Db24;
  double rate = 48000.0;
  uint64_t revision = ~0ull;

  bool anySolo() const noexcept {
    for (uint32_t b = 0; b < count; ++b)
      if (soloed[b]) return true;
    return false;
  }
  bool heard(uint32_t b) const noexcept { return !muted[b] && (soloed[b] || !anySolo()); }
  double lo(uint32_t b) const noexcept { return b == 0 ? kLoHz : hz[b - 1]; }
  double hi(uint32_t b) const noexcept { return b + 1 >= count ? kHiHz : hz[b]; }
  double centre(uint32_t b) const noexcept { return std::sqrt(lo(b) * hi(b)); }

  // Reads the module: its blocks once per target revision, their values every time. False: nothing to show.
  bool read(const PanelTarget& t, doc::DeviceId g) {
    if (revision != t.revision() || group != g) {
      revision = t.revision();
      group = g;
      count = 0;
      const doc::Project* p = t.project();
      const std::optional<doc::MultibandInfo> info = p != nullptr ? doc::multibandInfo(*p, g) : std::nullopt;
      if (!info) return false;
      count = info->bands;
      for (uint32_t c = 0; c + 1 < count; ++c) xo[c] = valueOf(info->crossover[c]);
      for (uint32_t b = 0; b < count; ++b) {
        gain[b] = valueOf(info->band[b].gain);
        mute[b] = valueOf(info->band[b].mute);
        solo[b] = valueOf(info->band[b].solo);
        name[b] = doc::multibandNameIndex(count, b);
      }
      slope = valueOf(info->slope);
    }
    if (count == 0) return false;
    rate = t.sampleRate();
    for (uint32_t c = 0; c + 1 < count; ++c) hz[c] = unitsOf(t, xo[c]);
    dsp::crossoverClamp(hz, count, rate);  // (NaN: the count's default; what the kernel runs)
    for (uint32_t b = 0; b < count; ++b) {
      const double d = unitsOf(t, gain[b]);
      db[b] = std::isfinite(d) ? d : 0.0;
      muted[b] = unitsOf(t, mute[b]) >= 0.5;
      soloed[b] = unitsOf(t, solo[b]) >= 0.5;
    }
    slopeV = dsp::crossoverSlopeOf(static_cast<float>(unitsOf(t, slope)));
    return true;
  }
};

// ---- the kernel's response (see the file comment) ------------------------------------------------------------------

using C = std::complex<double>;
struct Split {
  C lo, hi, ap;
};
Split splitAt(double hz, double fc, double fs, dsp::CrossoverSlope s) noexcept {
  const double nyq = 0.4999 * fs;
  const double w = std::tan(std::numbers::pi * std::min(hz, nyq) / fs) / std::tan(std::numbers::pi * std::min(fc, nyq) / fs);
  const C j(0.0, w), j2 = j * j;
  switch (s) {
    case dsp::CrossoverSlope::Db24: {
      const C d = j2 + std::numbers::sqrt2 * j + 1.0, l = 1.0 / d, h = j2 / d;
      return {l * l, h * h, (j2 - std::numbers::sqrt2 * j + 1.0) / d};
    }
    case dsp::CrossoverSlope::Db12: {
      const C d = (1.0 + j) * (1.0 + j);
      return {1.0 / d, -j2 / d, (1.0 - j) / (1.0 + j)};
    }
    case dsp::CrossoverSlope::Db6:
    default: {
      const C l = 1.0 / (1.0 + j);
      return {l, 1.0 - l, 1.0};
    }
  }
}
// The kernel's plans (kernels_crossover.cpp kPlan2 … kPlan5): a split of `src` (−1: the input) at crossover `c` into
// bands lo and hi, or band `lo` through crossover c's allpass.
struct PlanOp {
  bool split;
  uint8_t c;
  int8_t src;
  uint8_t lo, hi;
};
constexpr PlanOp Sp(uint8_t c, int8_t src, uint8_t lo, uint8_t hi) { return {true, c, src, lo, hi}; }
constexpr PlanOp Ap(uint8_t c, uint8_t band) { return {false, c, 0, band, 0}; }
constexpr PlanOp kPlan2[] = {Sp(0, -1, 0, 1)};
constexpr PlanOp kPlan3[] = {Sp(1, -1, 0, 2), Sp(0, 0, 0, 1), Ap(0, 2)};
constexpr PlanOp kPlan4[] = {Sp(1, -1, 0, 2), Ap(2, 0), Sp(0, 0, 0, 1), Ap(0, 2), Sp(2, 2, 2, 3)};
constexpr PlanOp kPlan5[] = {Sp(2, -1, 0, 3), Ap(3, 0), Sp(1, 0, 0, 2), Sp(0, 0, 0, 1), Ap(0, 2), Ap(0, 3), Ap(1, 3), Sp(3, 3, 3, 4)};
struct Plan {
  const PlanOp* ops;
  uint32_t n;
};
constexpr Plan kPlans[4] = {{kPlan2, 1}, {kPlan3, 3}, {kPlan4, 5}, {kPlan5, 8}};

// Every band's H at `hz` (out[0 … count)).
void bandsAt(const Bands& m, double hz, C* out) noexcept {
  Split s[kMax - 1];
  for (uint32_t c = 0; c + 1 < m.count; ++c) s[c] = splitAt(hz, m.hz[c], m.rate, m.slopeV);
  const Plan& p = kPlans[std::clamp(m.count, 2u, kMax) - 2];
  for (uint32_t k = 0; k < p.n; ++k) {
    const PlanOp& o = p.ops[k];
    if (o.split) {
      const C in = o.src < 0 ? C(1.0) : out[o.src];
      out[o.lo] = in * s[o.c].lo;
      out[o.hi] = in * s[o.c].hi;
    } else {
      out[o.lo] *= s[o.c].ap;
    }
  }
}
double gainOfDb(double g) noexcept { return std::pow(10.0, g / 20.0); }
double toDb(double mag) noexcept { return 20.0 * std::log10(std::max(mag, 1e-9)); }

// The curves at the grid, recomputed only when their inputs change.
struct Curves {
  std::array<std::vector<float>, kMax> band;  // dB, the band's gain included
  std::vector<float> total;
  std::array<double, 4 + kMax * 4> key{};
  bool valid = false;

  void update(const Bands& m) {
    std::array<double, 4 + kMax * 4> k{};
    size_t i = 0;
    k[i++] = m.count;
    k[i++] = static_cast<double>(m.slopeV);
    k[i++] = m.rate;
    for (uint32_t c = 0; c + 1 < kMax; ++c) k[i++] = c + 1 < m.count ? m.hz[c] : 0.0;
    for (uint32_t b = 0; b < kMax; ++b) {
      const bool on = b < m.count;
      k[i++] = on ? m.db[b] : 0.0;
      k[i++] = on && m.muted[b] ? 1.0 : 0.0;
      k[i++] = on && m.soloed[b] ? 1.0 : 0.0;
    }
    if (valid && k == key) return;
    key = k;
    valid = true;
    for (auto& v : band) v.resize(kPoints);
    total.resize(kPoints);
    double g[kMax], heard[kMax];
    for (uint32_t b = 0; b < m.count; ++b) g[b] = gainOfDb(m.db[b]), heard[b] = m.heard(b) ? g[b] : 0.0;
    C h[kMax];
    const auto& hz = grid();
    for (uint32_t p = 0; p < kPoints; ++p) {
      bandsAt(m, hz[p], h);
      C sum(0.0);
      for (uint32_t b = 0; b < m.count; ++b) {
        band[b][p] = static_cast<float>(toDb(std::abs(h[b]) * g[b]));
        sum += h[b] * heard[b];
      }
      total[p] = static_cast<float>(toDb(std::abs(sum)));
    }
  }
  // A curve's value at `hz` (between the grid points either side, in log frequency).
  static double at(const std::vector<float>& v, double hz) noexcept {
    const double k = tOfHz(hz) * (kPoints - 1);
    const auto k0 = std::min(static_cast<uint32_t>(k), kPoints - 2);
    return v[k0] + (v[k0 + 1] - v[k0]) * (k - k0);
  }
};

void chipText(ui::FacePainter& p, const ui::Theme& th, Vec2 c, float maxX, const std::string& s, Rgba col) {
  const float px = 6.0f, w = 0.56f * px * static_cast<float>(s.size()) + 6.0f;
  const float x0 = std::clamp(c.x - w * 0.5f, 2.0f, std::max(2.0f, maxX - 2.0f - w));
  const Rect r{x0, c.y - 5.0f, x0 + w, c.y + 5.0f};
  p.roundedRect(r, 2.5f, ui::mulAlpha(th.device.display, 0.92f));
  outlineRect(p, r, 2.5f, 0.8f, ui::mulAlpha(col, 0.7f));
  p.text({(r.x0 + r.x1) * 0.5f, c.y}, s, px, col);
}

// ---- crossover: the filter display ---------------------------------------------------------------------------------

constexpr std::array<std::string_view, 1> kSlots = {"signal"};

class CrossoverDisplay final : public Element {
public:
  using Element::Element;

  bool interactive() const noexcept override { return true; }
  ui::Cursor cursor() const noexcept override {
    const Hot h = drag_.on ? drag_.hot : hover_;
    if (h.kind == Hot::Handle) return ui::Cursor::ResizeEW;
    if (h.kind == Hot::Dot) return ui::Cursor::ResizeNS;
    return ui::Cursor::Inherit;  // the rest is the host's (a block: its move)
  }
  bool ghosted(const PanelTarget&) const override { return false; }
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}

  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    PanelTarget& t = *env.target;
    if (!env.hovered && !drag_.on) hover_ = {};
    refresh(t);
    const float w = desc_.w, h = desc_.h, top = top_(), bot = bot_();
    ui::DrawList& dl = p.drawList();
    const ui::FaceTransform& tr = p.transform();
    const Rect dev{tr.origin.x, tr.origin.y, tr.origin.x + w * tr.scale, tr.origin.y + h * tr.scale};
    p.roundedRect({0.0f, 0.0f, w, h}, 4.0f, th.device.display);
    dl.pushClip(dev);
    const bool ok = m_.count > 0;
    // The bands' regions.
    if (ok)
      for (uint32_t b = 0; b < m_.count; ++b) {
        const Rgba c = bandColour(m_.name[b]);
        p.roundedRect({xOf(m_.lo(b)), top, xOf(m_.hi(b)), bot}, 0.0f, ui::mulAlpha(c, m_.heard(b) ? 0.075f : 0.025f));
      }
    // The input spectrum, faint behind.
    probe_.seen(MetaFace::clockNow());
    busy_ = true;
    sync(t);
    if (in_.feed() != nullptr || shownForTest_) {
      devices::SpectrumAxis ax;
      ax.x0 = dev.x0;
      ax.x1 = dev.x1;
      ax.freq = dsp::FreqAxis(dsp::FreqScale::Log, static_cast<float>(kLoHz), static_cast<float>(kHiHz));
      in_.wake();
      in_.paintSpectrum(dl, {dev.x0, dev.y0 + top * tr.scale, dev.x1, dev.y0 + bot * tr.scale}, ax, tr.scale);
    }
    busy_ = false;
    paintGrid(p, th);
    if (!ok) {
      p.text({w * 0.5f, h * 0.5f}, "no bands", 6.5f, th.device.displayText);
      dl.popClip();
      return;
    }
    // Each band's curve, filled faintly toward the floor.
    for (uint32_t b = 0; b < m_.count; ++b) {
      const Rgba c = bandColour(m_.name[b]);
      const float a = m_.heard(b) ? 1.0f : 0.35f;
      // Only the span above the floor (a band's skirts would run along the bottom edge under the others).
      const std::vector<float>& v = curves_.band[b];
      uint32_t k0 = 0, k1 = kPoints;
      while (k0 < kPoints && v[k0] < kBotDb) ++k0;
      while (k1 > k0 && v[k1 - 1] < kBotDb) --k1;
      if (k1 <= k0) continue;
      points(v, k0 > 0 ? k0 - 1 : 0, std::min(kPoints, k1 + 1));
      p.fillUnder(pts_, bot, ui::mulAlpha(c, 0.20f * a), ui::mulAlpha(c, 0.0f));
      p.polyline(pts_, 1.3f, ui::mulAlpha(c, a));
    }
    // The total (Out), in its runs above the floor.
    for (uint32_t k = 0; k < kPoints;) {
      while (k < kPoints && curves_.total[k] < kBotDb) ++k;
      const uint32_t k0 = k;
      while (k < kPoints && curves_.total[k] >= kBotDb) ++k;
      if (k <= k0) continue;
      points(curves_.total, k0 > 0 ? k0 - 1 : 0, std::min(kPoints, k + 1));
      p.series(pts_, 1.0f, ui::mulAlpha(th.device.response, 0.8f));
    }
    // The crossovers' handles.
    for (uint32_t c = 0; c + 1 < m_.count; ++c) {
      const float x = xOf(m_.hz[c]);
      const bool hot = isHot(Hot::Handle, c);
      const Rgba col = hot ? th.device.response : ui::mulAlpha(th.device.displayText, 1.4f);
      p.line({x, top}, {x, bot}, hot ? 1.2f : 0.8f, hot ? ui::mulAlpha(col, 0.8f) : ui::mulAlpha(col, 0.6f));
      p.roundedRect({x - kKnobW * 0.5f, bot - kKnobH, x + kKnobW * 0.5f, bot}, 1.8f, col);
      p.line({x, bot - kKnobH + 2.5f}, {x, bot - 2.5f}, 0.7f, th.device.display);
    }
    // The bands' dots.
    for (uint32_t b = 0; b < m_.count; ++b) {
      const Vec2 d = dotPos(b);
      const Rgba c = bandColour(m_.name[b]);
      const bool hot = isHot(Hot::Dot, b);
      p.disc(d, hot ? 5.2f : 4.4f, th.device.display);
      p.disc(d, hot ? 4.2f : 3.4f, m_.heard(b) ? c : ui::mulAlpha(c, 0.45f));
    }
    // The value under a drag.
    if (drag_.on && drag_.hot.kind == Hot::Handle && drag_.hot.index + 1 < m_.count) {
      const doc::Binding& xb = m_.xo[drag_.hot.index];
      chipText(p, th, {xOf(m_.hz[drag_.hot.index]), top + 7.0f}, w, t.format(xb, t.position(xb)), th.device.response);
    } else if (drag_.on && drag_.hot.kind == Hot::Dot && drag_.hot.index < m_.count) {
      const Vec2 d = dotPos(drag_.hot.index);
      chipText(p, th, {d.x, std::max(top + 6.0f, d.y - 11.0f)}, w, fmt("%+.1f dB", m_.db[drag_.hot.index]), bandColour(m_.name[drag_.hot.index]));
    }
    dl.popClip();
    outlineRect(p, {0.5f, 0.5f, w - 0.5f, h - 0.5f}, 4.0f, 1.0f, ui::mulAlpha(th.device.responseGrid, 1.6f));
  }

  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    using K = FacePointer::Kind;
    refresh(t);
    switch (e.kind) {
      case K::Move: {
        if (drag_.on) {
          dragTo(e, t);
          return true;
        }
        const Hot h = hotAt(e.local, e.pxPerUnit);
        const bool changed = h.kind != hover_.kind || h.index != hover_.index;
        hover_ = h;
        return changed;
      }
      case K::Down: {
        if (e.button != ui::PointerButton::Left) return false;
        const Hot h = hotAt(e.local, e.pxPerUnit);
        if (h.kind == Hot::None) return false;
        if (h.kind == Hot::Dot) {
          const doc::Binding& g = m_.gain[h.index];
          if (e.clicks >= 2) {
            t.setOnce(g, positionOf(t, g, 0.0), "Reset Band Gain");
            return true;
          }
          begin(h, e, m_.db[h.index]);
          t.begin(g, "Band Gain");
          return true;
        }
        const doc::Binding& x = m_.xo[h.index];
        if (e.clicks >= 2) {
          t.reset(x);
          return true;
        }
        begin(h, e, m_.hz[h.index]);
        t.begin(x, "Move Crossover");
        return true;
      }
      case K::Up:
        if (!drag_.on) return false;
        drag_.on = false;
        t.end();
        return true;
      case K::Wheel: return false;
      case K::Leave: {
        const bool changed = hover_.kind != Hot::None;
        hover_ = {};
        return changed;
      }
    }
    return false;
  }
  bool dragging() const noexcept override { return drag_.on; }
  void cancelDrag(PanelTarget& t) override {
    if (!drag_.on) return;
    drag_.on = false;
    t.cancel();
  }
  void describe(const PanelTarget&, std::string& title, std::string& body) const override {
    title = "Crossovers";
    body = "The bands' responses over the input spectrum. Drag a crossover's line (or its knob on the axis) to move it "
           "(Shift: fine); double-click it for its default. Drag a band's dot up or down for its gain; double-click it "
           "for 0 dB.";
  }

  // The crossovers and gains are controls: a cable dropped on a handle drives its crossover, on a dot its band's Gain.
  const doc::Binding* controlAt(Vec2 local) const override {
    const Hot h = hotAt(local, 1.0f);
    if (h.kind == Hot::Dot) return &m_.gain[h.index];
    if (h.kind == Hot::Handle) return &m_.xo[h.index];
    return Element::controlAt(local);
  }
  std::optional<ControlAnchor> anchorFor(const doc::Binding& want, bool shownOnly) const override {
    for (uint32_t b = 0; b < m_.count; ++b)
      if (m_.gain[b] == want) return ControlAnchor{dotPos(b), 5.0f, 0.0f};
    for (uint32_t c = 0; c + 1 < m_.count; ++c)
      if (m_.xo[c] == want) return ControlAnchor{{xOf(m_.hz[c]), bot_() - kKnobH * 0.5f}, 5.0f, 0.0f};
    return Element::anchorFor(want, shownOnly);
  }
  // MD.6 (MD.4 "rings everywhere"): the handles and dots are controls the panel's range rings visit — a crossover's
  // knob on the axis, a band's dot — like an EQ's nodes. A crossover's range is a band under its knob along the plot's
  // x (its own travel: x = the frequency), a Gain's the generic ring round its dot.
  void visitControls(const ControlVisitor& fn) const override {
    Element::visitControls(fn);
    const float bot = bot_();
    for (uint32_t c = 0; c + 1 < m_.count; ++c) {
      if (!m_.xo[c].bound()) continue;
      const float x = xOf(m_.hz[c]);
      fn(m_.xo[c], {x - kKnobW * 0.5f, bot - kKnobH, x + kKnobW * 0.5f, bot});
    }
    for (uint32_t b = 0; b < m_.count; ++b) {
      if (!m_.gain[b].bound()) continue;
      const Vec2 d = dotPos(b);
      fn(m_.gain[b], {d.x - kDotHalf, d.y - kDotHalf, d.x + kDotHalf, d.y + kDotHalf});
    }
  }
  std::optional<DepthTrack> depthTrackFor(const doc::Binding& b, const Rect& r) const override {
    for (uint32_t c = 0; c + 1 < m_.count; ++c)
      if (m_.xo[c] == b) {
        const float y = (r.y0 + r.y1) * 0.5f;
        return DepthTrack::linear({0.0f, y}, {desc_.w, y}, {0.0f, 1.0f}, kKnobH * 0.5f + 2.5f).clipTo({0.0f, 0.0f, desc_.w, desc_.h});
      }
    return Element::depthTrackFor(b, r);
  }

  // ---- the analyser (the input spectrum) ----
  VoiceTapReader* voiceReader(PanelTarget& t) const override {
    reader_.feed = feedOf(t);
    return reader_.feed != nullptr ? &reader_ : nullptr;
  }
  // AQ.9: held while it is painted: the paint takes the feed, a poll does not.
  bool pollVoices(PanelTarget& t) override {
    if (in_.feed() == nullptr) return false;
    const double now = MetaFace::clockNow();
    const PaintProbe::Seen seen = probe_.poll(now);
    if (seen == PaintProbe::Seen::Hidden) {
      in_.setFeed(nullptr, {});
      return false;
    }
    busy_ = true;
    sync(t);
    const bool changed = in_.frame(now, true);
    busy_ = false;
    return changed || seen == PaintProbe::Seen::Ask;
  }
  void bind(PanelTarget& /*t*/, FaceHost* host) override { host_ = host; }
  void setShown(bool shown) override {
    if (!shown) in_.setFeed(nullptr, {});
  }
  void stillShown() override { probe_.seen(MetaFace::clockNow()); }
  bool animating() const noexcept override { return in_.feed() != nullptr && in_.feed()->live(); }

  // ---- tests ----
  void showSpectrum(devices::SpectrumSnapshot s) {
    style();
    in_.setShownForTest(std::move(s), 256.0f);
    shownForTest_ = true;
  }
  uint32_t bands() const noexcept { return m_.count; }
  std::optional<float> handleX(uint32_t c) const {
    return c + 1 < m_.count ? std::optional<float>(xOf(m_.hz[c])) : std::nullopt;
  }
  std::optional<Vec2> dot(uint32_t b) const { return b < m_.count ? std::optional<Vec2>(dotPos(b)) : std::nullopt; }
  std::optional<double> bandDb(uint32_t b, double hz) const {
    if (b >= m_.count || !curves_.valid) return std::nullopt;
    return Curves::at(curves_.band[b], hz);
  }
  std::optional<double> totalDb(double hz) const {
    if (m_.count == 0 || !curves_.valid) return std::nullopt;
    return Curves::at(curves_.total, hz);
  }
  float xOf(double hz) const noexcept { return static_cast<float>(tOfHz(hz)) * desc_.w; }
  float yOf(double db) const noexcept {
    return top_() + static_cast<float>((kTopDb - db) / (kTopDb - kBotDb)) * (bot_() - top_());
  }

private:
  static constexpr float kKnobW = 5.0f, kKnobH = 9.0f, kDotHalf = 5.0f;
  struct Hot {
    enum Kind : uint8_t { None, Handle, Dot } kind = None;
    uint32_t index = 0;
  };
  struct Drag {
    bool on = false;
    Hot hot;
    ui::FineDrag way;
    double start = 0.0;  // the crossover's Hz / the band's dB where it begins
  };
  struct Reader final : VoiceTapReader {
    devices::SpectrumFeed* feed = nullptr;
    uint32_t read(std::span<FaceVoice>) override { return 0; }
    uint64_t serial() const noexcept override { return 0; }
    bool live() const noexcept override { return feed != nullptr && feed->live(); }
  };

  float top_() const noexcept { return 4.0f; }
  float bot_() const noexcept { return desc_.h - 11.0f; }
  bool isHot(Hot::Kind k, uint32_t i) const noexcept {
    const Hot h = drag_.on ? drag_.hot : hover_;
    return h.kind == k && h.index == i;
  }
  Vec2 dotPos(uint32_t b) const noexcept {
    const double c = m_.centre(b);
    const double db = curves_.valid ? Curves::at(curves_.band[b], c) : m_.db[b];
    return {xOf(c), std::clamp(yOf(db), top_() + 3.0f, bot_() - 3.0f)};
  }
  // Dots first (small, exact), then the handles (their line, a few units either side).
  Hot hotAt(Vec2 l, float pxPerUnit) const noexcept {
    if (m_.count == 0) return {};
    const float r = std::max(6.0f, 9.0f / std::max(pxPerUnit, 0.1f));
    Hot best;
    float bestD = r * r;
    for (uint32_t b = 0; b < m_.count; ++b) {
      const Vec2 d = dotPos(b);
      const float q = (d.x - l.x) * (d.x - l.x) + (d.y - l.y) * (d.y - l.y);
      if (q <= bestD) best = {Hot::Dot, b}, bestD = q;
    }
    if (best.kind != Hot::None) return best;
    if (l.y < top_() || l.y > bot_() + 2.0f) return {};
    const float reach = std::max(3.5f, 6.0f / std::max(pxPerUnit, 0.1f));
    float bestX = reach;
    for (uint32_t c = 0; c + 1 < m_.count; ++c)
      if (const float d = std::fabs(xOf(m_.hz[c]) - l.x); d <= bestX) best = {Hot::Handle, c}, bestX = d;
    return best;
  }
  void begin(Hot h, const FacePointer& e, double start) {
    drag_ = {};
    drag_.on = true;
    drag_.hot = h;
    drag_.way.press(e.device);
    drag_.start = start;
  }
  void dragTo(const FacePointer& e, PanelTarget& t) {
    const uint32_t i = drag_.hot.index;
    if (drag_.way.turned(e.device, e.mods) && i < m_.count) drag_.start = drag_.hot.kind == Hot::Dot ? m_.db[i] : m_.hz[i];
    const double k = drag_.way.rate() / std::max(e.pxPerUnit, 0.01f);
    if (drag_.hot.kind == Hot::Handle && i + 1 < m_.count) {
      // Held 1/6 octave inside its neighbours (the kernel's own spacing): the handles never cross.
      const double lo = i > 0 ? m_.hz[i - 1] * dsp::kCrossoverSpacing : kLoHz;
      const double hi = i + 2 < m_.count ? m_.hz[i + 1] / dsp::kCrossoverSpacing : kHiHz;
      const float x = xOf(drag_.start) + static_cast<float>(drag_.way.x() * k);
      const double hz = std::clamp(hzOfT(x / std::max(desc_.w, 1.0f)), lo, hi);
      t.setPosition(m_.xo[i], positionOf(t, m_.xo[i], hz));
    } else if (drag_.hot.kind == Hot::Dot && i < m_.count) {
      const double perDb = (bot_() - top_()) / (kTopDb - kBotDb);
      const double db = std::clamp(drag_.start - drag_.way.y() * k / perDb, -kGainDb, kGainDb);
      t.setPosition(m_.gain[i], positionOf(t, m_.gain[i], db));
    }
  }

  void refresh(PanelTarget& t) {
    const doc::Binding* b = binding();
    if (b == nullptr || !m_.read(t, b->device)) {
      m_.count = 0;
      m_.revision = ~0ull;
      return;
    }
    curves_.update(m_);
  }
  void points(const std::vector<float>& db, uint32_t k0 = 0, uint32_t k1 = kPoints) {
    pts_.resize(k1 - k0);
    const float lo = top_() - 4.0f, hi = bot_() + 1.0f;
    const auto& hz = grid();
    for (uint32_t k = k0; k < k1; ++k) pts_[k - k0] = {xOf(hz[k]), std::clamp(yOf(db[k]), lo, hi)};
  }
  void paintGrid(ui::FacePainter& p, const ui::Theme& th) {
    const float w = desc_.w, top = top_(), bot = bot_();
    for (double dec = 10.0; dec <= 10000.0; dec *= 10.0)
      for (int m = 1; m <= 9; ++m) {
        const double f = dec * m;
        if (f < kLoHz || f > kHiHz) continue;
        const float x = xOf(f);
        const bool major = m == 1;
        p.line({x, top}, {x, bot}, major ? 0.9f : 0.5f, major ? ui::mulAlpha(th.device.responseGrid, 2.0f) : th.device.responseGrid);
      }
    for (double db = kTopDb; db >= kBotDb - 1e-9; db -= 12.0) {
      const float y = yOf(db);
      const bool zero = std::fabs(db) < 1e-9;
      p.line({0.0f, y}, {w, y}, zero ? 0.9f : 0.6f, zero ? ui::mulAlpha(th.device.responseGrid, 2.6f) : th.device.responseGrid);
      if (db < kTopDb - 1e-9 && db > kBotDb + 1e-9)
        p.textAligned({w - 3.0f, y - 3.0f}, db > 0 ? fmt("+%.0f", db) : fmt("%.0f", db), 5.8f, th.device.displayText, 1.0f);
    }
    static constexpr std::pair<double, std::string_view> kLabels[] = {{50, "50"},   {100, "100"}, {200, "200"}, {500, "500"},
                                                                     {1000, "1k"}, {2000, "2k"},  {5000, "5k"},  {10000, "10k"}};
    for (const auto& [f, s] : kLabels) p.text({xOf(f), desc_.h - 5.0f}, s, 5.8f, th.device.displayText);
  }
  devices::SpectrumFeed* feedOf(PanelTarget& t) const {
    const doc::Binding* b = binding();
    return b != nullptr && b->kind == doc::BindingKind::Signal ? t.signalFeed(*b) : nullptr;
  }
  void style() {
    if (styled_) return;
    devices::SpectrumPlotStyle s;
    s.bands = s.grid = s.freqLabels = s.dbLabels = false;
    s.floorDb = -90.0f;
    s.ceilDb = -6.0f;
    s.colourFollow = true;
    s.glow = 0.0f;
    s.fill = 0.3f;
    s.alpha = 0.32f;
    s.lineWidth = 1.0f;
    in_.setStyle(s);
    styled_ = true;
  }
  void sync(PanelTarget& t) {
    style();
    if (devices::SpectrumFeed* f = feedOf(t); f != in_.feed())
      in_.setFeed(f, [this] {  // sound after silence: the host polls again (a poll or a paint under way goes on by itself)
        if (!busy_ && host_ != nullptr) host_->wakePoll();
      });
  }

  Bands m_;
  Curves curves_;
  std::vector<Vec2> pts_;
  Hot hover_;
  Drag drag_;
  devices::SpectrumPlot in_;
  FaceHost* host_ = nullptr;
  PaintProbe probe_;
  bool styled_ = false, shownForTest_ = false, busy_ = false;
  mutable Reader reader_;
};

// ---- crossoverband: a band row's name or range ---------------------------------------------------------------------

constexpr std::array<std::string_view, 2> kParts = {"name", "range"};
constexpr StyleSpec kBandStyle[] = {
    {"band", StyleSpec::Type::Number, 0.0, {}, {}, 0.0, static_cast<double>(kMax - 1)},
    {"part", StyleSpec::Type::Choice, 0, "name", kParts},
};

class CrossoverBand final : public Element {
public:
  using Element::Element;
  bool ghosted(const PanelTarget&) const override { return false; }
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    const doc::Binding* bb = binding();
    if (bb == nullptr || !m_.read(*env.target, bb->device)) {
      m_.revision = ~0ull;
      return;
    }
    const auto b = static_cast<uint32_t>(std::lround(num("band", 0.0)));
    if (b >= m_.count) return;
    const float h = desc_.h, cy = h * 0.5f;
    const Rgba c = bandColour(m_.name[b]);
    const float a = m_.heard(b) ? 1.0f : 0.45f;
    if (txt("part", "name") == "range") {
      p.textAligned({0.0f, cy}, hzText(m_.lo(b)) + " \xE2\x80\x93 " + hzText(m_.hi(b)), 7.0f, ui::mulAlpha(th.face.ink, a), 0.0f);
      return;
    }
    p.roundedRect({0.0f, 2.0f, 3.0f, h - 2.0f}, 1.5f, ui::mulAlpha(c, a));
    p.textAligned({8.0f, cy}, doc::multibandName(m_.name[b]), 7.5f, ui::mulAlpha(ui::lerp(c, th.face.ink, 0.25f), a), 0.0f);
    const std::string g = m_.muted[b] ? std::string("muted") : fmt("%+.1f dB", m_.db[b]);
    p.textAligned({desc_.w - 2.0f, cy}, g, 6.5f, ui::mulAlpha(th.face.ink, 0.7f * a), 1.0f);
  }

private:
  Bands m_;
};

template <class T>
std::unique_ptr<Element> make(const doc::PanelElement& d) {
  return std::make_unique<T>(d);
}

}  // namespace

void registerCrossoverElements(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                           float, float, ElementFactory)) {
  reg("crossover", "Crossover Display", {}, kSlots, 364, 150, &make<CrossoverDisplay>);
  reg("crossoverband", "Crossover Band", kBandStyle, kSlots, 92, 22, &make<CrossoverBand>);
}

// ---- tests (pq/views/panel/crossover_display.h) ------------------------------------------------------------------------

namespace test {

bool showCrossoverSpectrum(Element& e, devices::SpectrumSnapshot s) {
  auto* d = dynamic_cast<CrossoverDisplay*>(&e);
  if (d == nullptr) return false;
  d->showSpectrum(std::move(s));
  return true;
}
uint32_t crossoverBands(const Element& e) {
  const auto* d = dynamic_cast<const CrossoverDisplay*>(&e);
  return d != nullptr ? d->bands() : 0u;
}
std::optional<float> crossoverHandleX(const Element& e, uint32_t c) {
  const auto* d = dynamic_cast<const CrossoverDisplay*>(&e);
  return d != nullptr ? d->handleX(c) : std::nullopt;
}
std::optional<ui::Vec2> crossoverDot(const Element& e, uint32_t b) {
  const auto* d = dynamic_cast<const CrossoverDisplay*>(&e);
  return d != nullptr ? d->dot(b) : std::nullopt;
}
std::optional<double> crossoverBandDb(const Element& e, uint32_t b, double hz) {
  const auto* d = dynamic_cast<const CrossoverDisplay*>(&e);
  return d != nullptr ? d->bandDb(b, hz) : std::nullopt;
}
std::optional<double> crossoverTotalDb(const Element& e, double hz) {
  const auto* d = dynamic_cast<const CrossoverDisplay*>(&e);
  return d != nullptr ? d->totalDb(hz) : std::nullopt;
}
float crossoverX(const Element& e, double hz) {
  const auto* d = dynamic_cast<const CrossoverDisplay*>(&e);
  return d != nullptr ? d->xOf(hz) : 0.0f;
}
float crossoverY(const Element& e, double db) {
  const auto* d = dynamic_cast<const CrossoverDisplay*>(&e);
  return d != nullptr ? d->yOf(db) : 0.0f;
}

}  // namespace test

}  // namespace pq::views::panel
