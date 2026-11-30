#pragma once

// The static envelope law of an audio clip (pq/engine/audio_sequence.h "Envelope"), shared by the clip player (which
// evaluates it in song samples) and the views (SX.3: the arrangement draws each clip's waveform multiplied by it, in
// ticks), so what is drawn is what plays:
//   fade in   over [bodyStart, inEnd)      automationShape(x, inCurve)        (x = 0 … 1 over the window)
//   fade out  over [outStart, bodyEnd)     1 − automationShape(x, outCurve)
//   crossfade in  over [xinStart, xinEnd)  sin(π/2 · u), or u when xinLinear (equal gain)
//   crossfade out over [xoutStart, xoutEnd) cos(π/2 · u), or 1 − u when xoutLinear
// The product of the windows that contain t; the clip gain multiplies it (not included here). `centre` is where a
// crossfade samples its position inside a time unit: 0.5 for whole song samples (the sample's centre), 0 for a
// continuous position (ticks). Header-only, allocation-free, RT-safe.

#include <cmath>
#include <cstdint>
#include <numbers>

#include "pq/core/automation_curve.h"

namespace pq {

// The clip player's edge declick (AudioBuildOptions::declickSeconds): an edge without a crossfade whose fade is shorter
// gets a linear fade of this length instead.
inline constexpr double kClipEdgeDeclickSeconds = 0.002;

inline double clipFadeInShape(double x, double curve) noexcept { return automationShape(x, curve); }          // RT-safe
inline double clipFadeOutShape(double x, double curve) noexcept { return 1.0 - automationShape(x, curve); }   // RT-safe
inline double clipCrossfadeInShape(double u, bool linear) noexcept {  // RT-safe
  return linear ? u : std::sin(0.5 * std::numbers::pi * u);
}
inline double clipCrossfadeOutShape(double u, bool linear) noexcept {  // RT-safe
  return linear ? 1.0 - u : std::cos(0.5 * std::numbers::pi * u);
}

// The shape at t of an envelope E (any struct with the members bodyStart, bodyEnd, inEnd, inCurve, outStart, outCurve,
// xinStart, xinEnd, xinLinear, xoutStart, xoutEnd, xoutLinear, all positions in one unit T). RT-safe.
template <class E, class T>
inline double clipEnvelopeShape(const E& e, T t, double centre) noexcept {
  double g = 1.0;
  if (t >= e.bodyStart && t < e.inEnd)
    g *= clipFadeInShape(static_cast<double>(t - e.bodyStart) / static_cast<double>(e.inEnd - e.bodyStart), e.inCurve);
  if (t >= e.outStart && t < e.bodyEnd)
    g *= clipFadeOutShape(static_cast<double>(t - e.outStart) / static_cast<double>(e.bodyEnd - e.outStart), e.outCurve);
  if (t >= e.xinStart && t < e.xinEnd)
    g *= clipCrossfadeInShape((static_cast<double>(t - e.xinStart) + centre) / static_cast<double>(e.xinEnd - e.xinStart), e.xinLinear);
  if (t >= e.xoutStart && t < e.xoutEnd)
    g *= clipCrossfadeOutShape((static_cast<double>(t - e.xoutStart) + centre) / static_cast<double>(e.xoutEnd - e.xoutStart),
                               e.xoutLinear);
  return g;
}

// SW.2 (SW-B-11): clipEnvelopeShape(e, t, 0.5) over consecutive samples t0, t0 + 1, … of a run that no window edge
// splits (the clip player's song samples), by
// recurrences from the exact values at t0 instead of transcendentals per sample: an exponential fade's e^{kx} by its
// ratio per sample, a crossfade's sin / cos by a rotation, a linear one directly. Restarted per run (a block's piece),
// so the error does not grow past a block (< 1e-12 relative in double; the result is a float).
class ClipEnvelopeRun {
public:
  // false: a window edge falls inside (t0, t0 + n): evaluate clipEnvelopeShape per sample instead. RT-safe.
  template <class E, class T>
  bool begin(const E& c, T t0, uint32_t n) noexcept {
    const T t1 = t0 + static_cast<T>(n);
    terms_ = 0;
    i_ = 0;
    auto window = [&](T a, T b, auto&& add) {
      if (b <= a || t1 <= a || b <= t0) return true;   // empty, or not in the run
      if (a > t0 || b < t1) return false;    // an edge inside it
      add(static_cast<double>(b - a));
      return true;
    };
    auto expo = [&](double x0, double len, double curve, bool out) {
      Term& m = term_[terms_++];
      const double k = kAutomationCurveK * curve;
      if (std::abs(k) < kAutomationLinearK) {  // automationShape: x
        m = {Kind::Linear, out ? 1.0 - x0 : x0, out ? -1.0 / len : 1.0 / len, 0.0, 0.0, 0.0};
        return;
      }
      const double d = std::expm1(k);
      m = {Kind::Exp, out ? 1.0 + 1.0 / d : -1.0 / d, out ? -1.0 / d : 1.0 / d, std::exp(k * x0), std::exp(k / len), 0.0};
    };
    auto cross = [&](double u0, double len, bool linear, bool out) {
      Term& m = term_[terms_++];
      if (linear) {
        m = {Kind::Linear, out ? 1.0 - u0 : u0, out ? -1.0 / len : 1.0 / len, 0.0, 0.0, 0.0};
        return;
      }
      const double th = 0.5 * std::numbers::pi * u0, dt = 0.5 * std::numbers::pi / len;
      m = {out ? Kind::Cos : Kind::Sin, 0.0, 0.0, std::sin(th), std::cos(th), dt};
      m.cd = std::cos(dt), m.sd = std::sin(dt);
    };
    const double ft0 = static_cast<double>(t0);
    return window(c.bodyStart, c.inEnd, [&](double len) { expo((ft0 - static_cast<double>(c.bodyStart)) / len, len, c.inCurve, false); }) &&
           window(c.outStart, c.bodyEnd, [&](double len) { expo((ft0 - static_cast<double>(c.outStart)) / len, len, c.outCurve, true); }) &&
           window(c.xinStart, c.xinEnd, [&](double len) { cross((ft0 - static_cast<double>(c.xinStart) + 0.5) / len, len, c.xinLinear, false); }) &&
           window(c.xoutStart, c.xoutEnd, [&](double len) { cross((ft0 - static_cast<double>(c.xoutStart) + 0.5) / len, len, c.xoutLinear, true); });
  }
  // The shape at the run's next sample. RT-safe.
  float next() noexcept {
    double g = 1.0;
    for (uint32_t j = 0; j < terms_; ++j) {
      Term& m = term_[j];
      switch (m.kind) {
        case Kind::Linear:
          g *= m.a + m.b * static_cast<double>(i_);
          break;
        case Kind::Exp:
          g *= m.a + m.b * m.e;
          m.e *= m.r;
          break;
        case Kind::Sin:
        case Kind::Cos: {
          g *= m.kind == Kind::Sin ? m.e : m.r;
          const double sn = m.e * m.cd + m.r * m.sd, cs = m.r * m.cd - m.e * m.sd;
          m.e = sn, m.r = cs;
          break;
        }
      }
    }
    ++i_;
    return static_cast<float>(g);
  }

private:
  enum class Kind : uint8_t { Linear, Exp, Sin, Cos };
  struct Term {
    Kind kind;
    double a, b;  // Linear: a + b·i; Exp: a + b·e
    double e, r;  // Exp: e^{kx} and its ratio per sample; Sin / Cos: sin θ, cos θ
    double dt;    // Sin / Cos: the angle per sample
    double cd = 1.0, sd = 0.0;
  };
  Term term_[4];
  uint32_t terms_ = 0;
  uint32_t i_ = 0;
};

}  // namespace pq
