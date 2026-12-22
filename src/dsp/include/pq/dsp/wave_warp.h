#pragma once

// The wavetable module's warp / fold / sync formulas (TMM.1; SPEC §15 2026-11-01 "meta modules", docs/plans/MM.md
// Decisions → DSP). ONE formula set, shared by the frame-table builder (which bakes static values into the table,
// evaluating these templates in double and on 2nd-order jets for the bake's discontinuity corrections), by the
// live audio-rate path (TMM.8, float / SIMD instantiations) and by the tests.
//
// Order of application for an input phase φ ∈ [0, 1) and the frame's cycle x(·) (period 1):
//   ψ = syncPhase(φ, sync);  t = warpPhase(mode, ψ, warp);  WT.3: a = pdPhase(t.a, pd), b = pdPhase(t.b, pd);
//   v = (1 − t.mixB)·x(a) + t.mixB·x(b);  out = shapeValue(v, valueShape(fold, drive, bias))
// (shapedTaps and shapedValue below compose them; with drive = bias = 0 shapeValue is foldValue).
// Every control's 0 is the identity (exactly, in any precision): warp 0 → t.a = ψ, t.mixB = 0; fold 0 → v; sync 0
// → φ. The ranges keep the read phase's slope ≤ 16 per control (sync ≤ 16×, pulse width ≤ 16×, bend ≤ 4×), which is
// what the builder's 16× bake resolution is sized for (combinations multiply, and the fold's spread θ too:
// frameBakeResolution).
//
// T is the phase / value type (double, float, the builder's jets); the control amounts are plain scalars (they are
// constant over a bake and per block on the live path). Formulas only use + − × ÷, comparisons, floor and sin, found
// by argument-dependent lookup so a jet type can supply them.
//
//   syncPhase   ψ = frac(φ·s), s = 1 + 15·sync, sync ∈ [0, 1]: hard sync, the cycle read s times per period (the last
//               read is cut short when s is not an integer: a jump at φ = 0, which the bake corrects analytically).
//   warpPhase   warp ∈ [−1, 1]:
//               Bend        a = ψ / (c + (1 − c)·ψ), c = 2^(−2·warp) ∈ [¼, 4]: a smooth (rational) asymmetric curve,
//                           slope 1/c at 0 and c at 1; warp > 0 hurries the first part of the cycle.
//               Mirror      a = ψ, b = the phase folded about ½ (warp > 0: ½ − |ψ − ½|, reading [0, ½] forth and
//                           back; warp < 0: ½ + |ψ − ½|, the second half), mixB = |warp|. Continuous in ψ and in
//                           warp; |warp| = 1 is the fully mirrored cycle. (A phase-only mirror that is continuous
//                           and reaches the identity at 0 cannot have a bounded slope, so Mirror crossfades two reads.)
//               PulseWidth  the half-cycles squeezed to w and 1 − w: a = ψ·½/w below w, ½ + (ψ − w)·½/(1 − w) above;
//                           w = ½·(1 − (15/16)·warp) ∈ [1/32, 31/32]. Continuous.
//   pdPhase     WT.3, phase distortion (the Casio CZ's, a smooth "squeeze"), pd ∈ [−1, 1]: a + pd·sin(2πa)/(2π) on
//               each tap. Periodic and C∞ (a(0) = 0, a(½) = ½, a(1) = 1; slope 1 + pd·cos(2πa) ∈ [0, 2], the same
//               at both ends), so it adds no breakpoint: pd > 0 hurries both ends of the cycle and lingers at its
//               middle, pd < 0 the reverse.
//   shapeValue  WT.3 / WT.6, the value stage: w = (v + bias·(v² − ½)) / (1 + |bias|/2) (WT.6: the bias's own
//               asymmetry on the wave — a quadratic bend: on a full-scale sine exactly a DC-free 2nd harmonic, −6 dB
//               at |bias| = 1, peaks kept within ±1; it doubles the band at most); then the fold (below) of the wave
//               offset by the bias (its symmetry), p = fold(w + bias), or p = w without a fold; without drive
//               out = p − fold(bias) (w without a fold). With drive (g = 10·drive),
//                 out = k(g)·tanh(g·(p − c)) + r,   c = p at v = 0 (silence),  r = (c − fold(bias))/√(1 + g²),
//               k(g) = √(1 + g²/2)/g keeping a full-scale sine's RMS within 0.3 dB of the dry one: the knob changes the
//               colour, not the level (WT.6). BR22.E: the drive is centred on SILENCE, so the wave crosses its
//               threshold wherever v changes sign, at any level, bias and fold; WT.6 drove w + bias, and at bias −1
//               that is ≤ −½ for the whole wave: tanh sat at −1 throughout and the output fell to 0 (ticket
//               2026-12-21_22-47-37: −55 dB at drive 0.6, −80 dB at 1). r is the DC the wave has at silence without
//               drive, fading as g grows, so that out → p − fold(bias) as g → 0. Smooth: no breakpoint.
//   foldValue   fold ∈ [0, 1], θ = 12π·fold: v → sin(θ·v)/sin(θ) while θ < π/2 (a soft saturation that keeps ±1 at
//               ±1 and tends to v as θ → 0), sin(θ·v) above (folding: up to 24 folds of a full-scale input at fold = 1;
//               bug-wavetable: 3× TMM.1's 4π — the param's knob curve puts the old range in the lower half,
//               pq/meta/wavetable.h). Every consumer reads kFoldMaxTheta: the builder's bake (its resolution grows
//               with θ: frameBakeResolution), the live kernel and its band (1 + θ: kernels_wave_live.cpp), the face.

#include <cmath>
#include <cstdint>
#include <numbers>

namespace pq::dsp {

enum class WarpMode : uint8_t { Bend, Mirror, PulseWidth };
inline constexpr uint32_t kWarpModeCount = 3;

inline constexpr double kSyncMaxRatio = 16.0;      // s at sync = 1
inline constexpr double kBendMaxSlope = 4.0;       // c at warp = −1 (1/c at +1)
inline constexpr double kPulseMinWidth = 1.0 / 32.0;
inline constexpr double kFoldMaxTheta = 12.0 * std::numbers::pi;
inline constexpr double kDriveMaxGain = 10.0;  // WT.6: g at drive = 1 (+20 dB into tanh; WT.3 had 16, peak-normalised)

template <class T>
struct WarpTaps {
  T a;          // first read phase
  T b;          // second read phase (Mirror only)
  double mixB;  // weight of the second read (0 except Mirror)
};

// ψ = frac(φ·(1 + 15·sync)). φ in [0, 1). RT-safe for arithmetic T.
template <class T, class A>
inline T syncPhase(T phase, A sync) noexcept {
  using std::floor;
  if (sync == A(0)) return phase;
  const T s = phase * T(1.0 + (kSyncMaxRatio - 1.0) * static_cast<double>(sync));
  return s - floor(s);
}

// The bend curve's c for an amount (computed once per block / bake).
inline double bendCurve(double warp) noexcept { return std::exp2(-2.0 * warp); }
// Pulse width w for an amount.
inline double pulseWidth(double warp) noexcept { return 0.5 * (1.0 - (1.0 - 2.0 * kPulseMinWidth) * warp); }

template <class T, class A>
inline WarpTaps<T> warpPhase(WarpMode mode, T phase, A warp) noexcept {
  const double w = static_cast<double>(warp);
  if (w == 0.0) return {phase, phase, 0.0};
  switch (mode) {
    case WarpMode::Bend: {
      const double c = bendCurve(w);
      return {phase / (T(c) + T(1.0 - c) * phase), phase, 0.0};
    }
    case WarpMode::Mirror: {
      const T b = phase < T(0.5) ? (w > 0 ? phase : T(1.0) - phase) : (w > 0 ? T(1.0) - phase : phase);
      return {phase, b, w > 0 ? w : -w};
    }
    case WarpMode::PulseWidth: {
      const double pw = pulseWidth(w);
      const T a = phase < T(pw) ? phase * T(0.5 / pw) : T(0.5) + (phase - T(pw)) * T(0.5 / (1.0 - pw));
      return {a, phase, 0.0};
    }
  }
  return {phase, phase, 0.0};
}

// The fold's θ and normalisation for an amount (once per block / bake): out = sin(θ·v)·norm.
struct FoldShape {
  double theta = 0;
  double norm = 1;
};
inline FoldShape foldShape(double fold) noexcept {
  const double theta = kFoldMaxTheta * fold;
  return {theta, theta < 0.5 * std::numbers::pi ? 1.0 / std::sin(theta) : 1.0};
}

template <class T, class A>
inline T foldValue(T v, A fold) noexcept {
  using std::sin;
  if (fold == A(0)) return v;
  const FoldShape f = foldShape(static_cast<double>(fold));
  return sin(v * T(f.theta)) * T(f.norm);
}

// WT.3: phase distortion of a tap phase (see the top). RT-safe for arithmetic T.
template <class T, class A>
inline T pdPhase(T a, A pd) noexcept {
  using std::sin;
  if (pd == A(0)) return a;
  constexpr double k2Pi = 2.0 * std::numbers::pi;
  return a + sin(a * T(k2Pi)) * T(static_cast<double>(pd) / k2Pi);
}

// WT.6: the drive's level compensation k(g) = √(1 + g²/2)/g (a full-scale sine's RMS through k·tanh(g·v) stays
// within 0.3 dB of the sine's; → 1/g as g → 0). One sqrt and one divide: cheap enough per sample on the live path.
inline double driveNorm(double g) noexcept { return std::sqrt(1.0 + 0.5 * g * g) / g; }
// BR22.E: how much of the wave's DC at silence the drive keeps (1 as g → 0).
inline double driveRest(double g) noexcept { return 1.0 / std::sqrt(1.0 + g * g); }
// WT.6: the bias's own asymmetry's normalisation 1/(1 + |bias|/2) (the bent wave's peaks within ±1).
inline double biasNorm(double bias) noexcept { return 1.0 / (1.0 + 0.5 * std::fabs(bias)); }

// WT.3: the value stage's constants for an amount set (once per block / bake).
struct ValueShape {
  FoldShape fold;        // θ = 0: no fold
  double gain = 0;       // g (0: no drive)
  double gainNorm = 1;   // k(g) (WT.6: driveNorm)
  double bias = 0;
  double biasNorm = 1;   // WT.6: 1/(1 + |bias|/2)
  double offset = 0;     // fold(bias): subtracted without drive
  double centre = 0;     // BR22.E: the drive's input at silence, and what it adds after the tanh (the top)
  double rest = 0;
  bool core() const noexcept { return fold.theta != 0.0 || gain != 0.0; }  // fold or drive on
  bool identity() const noexcept { return !core() && bias == 0.0; }
};
inline ValueShape valueShape(double fold, double drive, double bias) noexcept {
  ValueShape s;
  s.fold = fold != 0.0 ? foldShape(fold) : FoldShape{};
  s.gain = kDriveMaxGain * drive;
  s.gainNorm = s.gain != 0.0 ? driveNorm(s.gain) : 1.0;
  s.bias = bias;
  s.biasNorm = biasNorm(bias);
  if (bias != 0.0 && s.core()) {
    const double silent = -0.5 * bias * s.biasNorm;  // w at v = 0
    const bool folds = s.fold.theta != 0.0;
    if (folds) s.offset = std::sin(bias * s.fold.theta) * s.fold.norm;
    s.centre = folds ? std::sin((silent + bias) * s.fold.theta) * s.fold.norm : silent;
    s.rest = (s.centre - s.offset) * driveRest(s.gain);
  }
  return s;
}
template <class T>
inline T shapeValue(T v, const ValueShape& s) noexcept {
  using std::sin;
  using std::tanh;
  T p = v;
  if (s.bias != 0.0) p = (v + T(s.bias) * (v * v - T(0.5))) * T(s.biasNorm);
  if (s.fold.theta != 0.0) p = sin((p + T(s.bias)) * T(s.fold.theta)) * T(s.fold.norm);
  if (s.gain != 0.0) return tanh((p - T(s.centre)) * T(s.gain)) * T(s.gainNorm) + T(s.rest);
  return s.offset != 0.0 ? p - T(s.offset) : p;
}

// WT.3: every control in one place, and the composed read's taps / value stage (the order at the top).
struct Shaping {
  WarpMode mode = WarpMode::Bend;
  double warp = 0, fold = 0, sync = 0, pd = 0, drive = 0, bias = 0;
};
template <class T>
inline WarpTaps<T> shapedTaps(const Shaping& c, T phase) noexcept {
  WarpTaps<T> t = warpPhase(c.mode, syncPhase(phase, c.sync), c.warp);
  if (c.pd != 0.0) {
    t.a = pdPhase(t.a, c.pd);
    t.b = pdPhase(t.b, c.pd);
  }
  return t;
}

// The phases φ ∈ [0, 1) where the composed read (sync, then warp) has a kink or a jump: every sync sub-period start
// k/s (k = 0 … ⌈s⌉ − 1; φ = 0 is always one) and, inside each sub-period, the warp's kink (Mirror ½, PulseWidth w).
// Writes at most `cap` ascending values; returns the count. Used by the builder's bake (discontinuity corrections).
inline uint32_t warpBreakpoints(WarpMode mode, double warp, double sync, double* out, uint32_t cap) noexcept {
  const double s = 1.0 + (kSyncMaxRatio - 1.0) * sync;
  double kink = -1.0;
  if (warp != 0.0) {
    if (mode == WarpMode::Mirror) kink = 0.5;
    if (mode == WarpMode::PulseWidth) kink = pulseWidth(warp);
  }
  uint32_t n = 0;
  for (uint32_t k = 0; n < cap; ++k) {
    const double start = static_cast<double>(k) / s;
    if (start >= 1.0) break;
    out[n++] = start;
    if (kink > 0.0 && n < cap) {
      const double p = (static_cast<double>(k) + kink) / s;
      if (p < 1.0) out[n++] = p;
    }
  }
  return n;
}

}  // namespace pq::dsp
