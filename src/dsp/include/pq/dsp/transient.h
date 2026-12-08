#pragma once

// TD.1: the transient detector (the `transient` atom, kernels_transient.cpp; docs/plans/TD.md "TD.1"). A reproduction of
// LHI Audio ST4b's detector (tools/fixtures/st4b_detector_model.py, class Detector, its mid bands), run on each channel
// of a stereo pair; the two channels' amounts are linked by their maximum. Per sample and channel, every coefficient
// coef(T) = 1 − exp(−1 / (T · fs)):
//   prefilter  a two-pole SVF at the Focus frequency fc (default 1 kHz): hp = x − v2 − k·v1, k = 18.1. ST4b computes
//              a1 = 1 / (1 + k·g²) — the textbook SVF with damping g·(k − 1) instead of k — so its resonance moves with
//              the rate (+23.6 dB at 1 kHz at 48 kHz, +29.9 dB at 96 kHz). Ours keeps the 48 kHz SHAPE at every rate
//              (QUESTIONS Q?-TD.1-a): g = tan(π·fc / fs) (prewarped at fc) and the damping K = tan(π·fc / 48 kHz)·(k − 1)
//              of the 48 kHz filter, a1 = 1 / (1 + g·(g + K)) written so that at 48 kHz it is the model's expression.
//   rectifier  r = (sqrt(hp² + 0.03) − sqrt(0.03)) · 1.188094
//   env1       adaptive attack: q = clamp((r − 3.2·env1) / PK − 0.92, 0, 1), a = P + (1 − P)·0.18·q², P = coef(10.37 ms);
//              w = (clamp((r − env1) / env1, −1, 1) + 1) / 2, c = a·w + (1 − w)·R1, R1 = coef(19 ms)
//   peak hold  PK decays by exp(−1 / (27 ms·fs)) per sample except during a 28 ms hold a new peak (≥ the decayed
//              value) restarts; X = 1 at a new peak above 1e-6, else X·(1 − P)
//   env2       attack coef(37 ms), release R2·(1 − 0.35·sqrt(X)) with R2 = coef(29 ms), the same blend; Y follows env2
//              with env2's coefficient; mix = 0.88·env2 + 0.12·Y
//   amount     t = 1.6·(env1 / mix − 1.6), u = t + t³·(0.16489087 + 0.00985468·t²), s = max(0, 0.5·u / sqrt(1 + u²) +
//              0.495) ∈ [0, 0.995]; a division by 0 gives 0 (as the model's guards), except that s is 0 where mix is 0
//              (exact silence: the model's floor there is 0.00102) — so a silent, flushed detector outputs exactly 0.
// The arithmetic is the model's, in double (the rectifier's sqrt(hp² + 0.03) − sqrt(0.03) cancels catastrophically in
// float for |hp| ≲ 1e-3: see tests/dsp/test_transient.cpp), the two channels in one SSE2 double pair.

#include <cmath>
#include <cstdint>
#include <numbers>

namespace pq::dsp {

inline constexpr double kTransientK = 18.1;               // the prefilter's k
inline constexpr double kTransientShapeRate = 48000.0;    // the rate whose prefilter shape every rate keeps
inline constexpr double kTransientFocusHz = 1000.0;       // the default prefilter centre (ST4b's)
inline constexpr double kTransientFocusMin = 250.0, kTransientFocusMax = 4000.0;
inline constexpr double kTransientRectBias = 0.03, kTransientRectGain = 1.188094;
inline constexpr double kTransientPeakSeconds = 0.01037;  // P's time (env1's attack, X's decay)
inline constexpr double kTransientRelease1 = 0.019, kTransientRelease2 = 0.029;  // ST4b's mid bands
inline constexpr double kTransientAttack2 = 0.037;
inline constexpr double kTransientDecaySeconds = 0.027, kTransientHoldMs = 28.0;
// The bang (kernels_transient.cpp): defaults and ranges the module's controls use.
// Threshold 0.5: tuned on the fixtures (tools/fixtures/gen_transient_fixtures.py --sweep): the drum loop's 8 hits are
// found from 0.30 to 0.65, and up to 0.55 each within 2 ms of its hit (the default Lookahead; a hat in a kick's tail is
// the slowest: 54 samples at 0.5, 110 at 0.6); a tone fading in bangs once, at its start.
inline constexpr double kTransientThreshold = 0.5;
inline constexpr double kTransientHysteresis = 0.1;  // re-armed below max(Threshold − this, Threshold / 2)
inline constexpr double kTransientRetrigger = 0.03, kTransientRetriggerMin = 0.005, kTransientRetriggerMax = 0.5;

// The prefilter's coefficients at rate `fs` for centre `focusHz` (clamped to [kTransientFocusMin, min(max, 0.45·fs)]).
struct TransientPrefilter {
  double a1 = 0.0, a2 = 0.0, a3 = 0.0, k = kTransientK;
};
inline TransientPrefilter transientPrefilter(double fs, double focusHz) noexcept {  // RT-safe
  double fc = focusHz == focusHz ? focusHz : kTransientFocusHz;  // (NaN: the default)
  const double hi = std::fmin(kTransientFocusMax, 0.45 * fs);
  fc = fc < kTransientFocusMin ? kTransientFocusMin : fc > hi ? hi : fc;
  const double g = std::tan(std::numbers::pi * fc / fs);
  const double damp = std::tan(std::numbers::pi * fc / kTransientShapeRate) * (kTransientK - 1.0);
  // 1 + k·g² + g·(K − g·(k − 1)) = 1 + g·(g + K); the second term is exactly 0 at 48 kHz (K == g·(k − 1)), leaving the
  // model's 1 / (1 + k·g·g).
  TransientPrefilter f;
  f.a1 = 1.0 / (1.0 + kTransientK * g * g + g * (damp - g * (kTransientK - 1.0)));
  f.a2 = g * f.a1;
  f.a3 = g * g * f.a1;
  return f;
}

}  // namespace pq::dsp
