#pragma once

// MX.12 (docs/plans/MX.md "MX.12"): the curve the Math face plots for its equation (the `mathplot` element,
// src/views/src/panel/math_plot_element.cpp), computed from the equation itself — the reference rules of math_expr.h
// (MathExprSimulator, double), which the engine's atoms are tested against — with the other letters HELD at given values.
//
//   setup     the plotted letter: A, or the first letter the equation reads when it has no A (none: no letter, no plot).
//             STATIC when no delay holds the plotted letter or y (memory in x: X[-n] / z^-n over an expression that
//             reads it, or y anywhere): Out = f(x); a delay over held letters only reads their held value (the settled
//             state). Otherwise RESPONSE: the static curve does not exist — and the plotted letter is the first letter
//             read through a delay (MX.14: the signal a filter filters — `X - (A * X + X[-1] - A * y[-1])` is a filter
//             of X with coefficient A, linear in X, not in A); with none (only y delayed) the first letter as above.
//   static    Out over x = −1 … 1, `points` uniform; a step (a comparison, a gate, floor, an if) is found by bisection and
//             drawn as two points at one x (a vertical edge, no slanted segment across a grid cell).
//   response  the magnitude response |H(f)| from x to Out, exact when the circuit is LINEAR in x at the held values:
//             the impulse response (the simulator after a settling run, minus its run with x = 0: an affine offset — a
//             held letter added in — is not part of H), up to where it decays below −140 dB of its peak or kMaxLength
//             samples, evaluated at each frequency by a direct sum (rotating phasor: no trig per sample).
//             LINEAR is checked, not assumed: an impulse scaled by −3.7 and a 32-sample pseudo-random burst (±1, the
//             plotted range) must give the scaled response and the convolution over the first 512 samples (relative
//             1e-7) — `tanh`, a gate, a product of x with its own past fail. Nonlinear: no curve. An impulse response
//             that grows or holds (a pole on or outside the unit circle: `A + y[-1]`) is Unstable; one still decaying at
//             kMaxLength is Unsettled (no curve either: a truncated sum would be false).
//
// Not RT code: the face calls it on the UI thread when the equation or a held value changes, never per frame. Costs:
// static 256 points × (1 + settle) simulator steps (+ ≤ 40 per step found); response 2 runs to the decay (+ 2 × 512 for the
// check) and points × length complex multiply-adds — a one-pole at B = 0.01 (≈ 1.3k samples) well under a millisecond,
// the worst case (kMaxLength) ~10 ms.

#include <array>
#include <complex>
#include <cstdint>
#include <span>
#include <vector>

#include "pq/document/math_expr.h"

namespace pq::doc {

enum class MathPlotMode : uint8_t { None, Static, Response };
struct MathPlotSetup {
  MathPlotMode mode = MathPlotMode::None;
  uint32_t letter = 0;  // the plotted letter (0 = A)
  uint32_t settle = 0;  // the longest chain of delays to the output (samples): the settling run
};
MathPlotSetup mathPlotSetup(const MathExpr& e);

struct MathPlotPoint {
  double x = 0.0, y = 0.0;
};
// STATIC: Out at x = −1 … 1 (`points` ≥ 2 uniform, plus two points at each step found), the other letters at `values`
// (values[setup.letter] unread). `out` is replaced.
void mathPlotStatic(const MathExpr& e, const MathPlotSetup& s, const std::array<double, kMathLetters>& values, double tolerance,
                    uint32_t points, std::vector<MathPlotPoint>& out);

enum class MathResponseKind : uint8_t { Exact, Nonlinear, Unstable, Unsettled };
inline constexpr uint32_t kMathResponseMaxLength = 1u << 16;
struct MathResponse {
  MathResponseKind kind = MathResponseKind::Exact;
  uint32_t length = 0;  // samples of the impulse response used
};
// RESPONSE: |H| in dB at each of `hz` (`db[k]`; −inf where H is 0) for a circuit running at `sampleRate` (the module's,
// its oversampling counted). Not Exact: `db` is unwritten.
MathResponse mathPlotResponse(const MathExpr& e, const MathPlotSetup& s, const std::array<double, kMathLetters>& values,
                              double tolerance, double sampleRate, std::span<const double> hz, std::span<double> db);

// ---- MX.14: the z-plane (docs/plans/MX.md "MX.14") ---------------------------------------------------------------
// The transfer function H(z) from the plotted letter x to Out of a RESPONSE setup, its poles and zeros. The circuit is a
// state-space system whose state is every delay ring's slots (MathExprSimulator::state); one step at state s with input
// u gives Out and the next state. A, B, C, D are found by probing that step, perturbing each state slot and u in turn
// (central differences: two steps each), the other letters held:
//   linear     unit perturbations at the zero state, exact — kind Exact — when the step, along the states x can reach,
//              is affine there (to a relative 1e-8: three random combinations of the probed directions and x, at scales
//              1, −3.7, 0.37). An affine offset (a held letter added in) is not part of H.
//   otherwise  central differences, ε = 1e-6 (× max(1, |slot|)) at the REST the circuit settles to with x = 0 (run
//              until the state stands still) — kind SmallSignal (the poles of the small-signal linearisation, labelled
//              "small-signal at rest"); no rest (it diverges, or still moves after kMathRestMax steps): NoRest.
// The realisation is then made MINIMAL — reduced to the states x reaches (an orthonormal Krylov basis of B, A·B, …)
// and of those to the ones Out sees (the same of Cᵀ, Aᵀ·Cᵀ, … in the reduced system), so ring slots that hold a held
// letter's past or duplicate another ring add no pole–zero pair; the second basis leaves the matrix Hessenberg:
//   den = its characteristic polynomial (monic, order m), num = den ∗ the impulse response's first m + 1 samples
//   (h0 = D, hk = C·A^(k−1)·B), both in descending powers of z; poles / zeros their roots (exact zero trailing
//   coefficients: roots at z = 0, a pure delay's — kept; the rest by Aberth–Ehrlich in complex double), a pole and a
//   zero closer than 1e-9 × max(1, |p|) cancelled; num / den rebuilt from what is left (H = gain · Π(z − zi) / Π(z − pi)).
//   `unstable`: a pole on or outside the unit circle (still drawn: that is the point). More than kMathZMaxStates ring
//   slots: TooLarge (nothing computed).
// Not RT code: the face's UI thread, on an equation / held-value change. Cost: 2n + 2 probe steps + 4 for the check;
// nonlinear: the rest search (≤ kMathRestMax steps, stopping when the state stands still) + 2n + 2; O(n³) for the
// reduction and the characteristic polynomial, O(m² · iterations) for the roots.
enum class MathZKind : uint8_t { Exact, SmallSignal, NoRest, TooLarge, None };
inline constexpr uint32_t kMathZMaxStates = 32;
inline constexpr uint32_t kMathRestMax = 1u << 15;
struct MathZPlane {
  MathZKind kind = MathZKind::None;
  uint32_t states = 0;  // ring slots (the raw state)
  uint32_t order = 0;   // the minimal realisation's (den's degree, before cancellation)
  bool unstable = false;
  double gain = 0.0;    // num's leading coefficient (den is monic)
  std::vector<std::complex<double>> poles, zeros;
  std::vector<double> num, den;  // descending powers of z; den.size() = poles + 1, num.size() = zeros + 1
};
MathZPlane mathPlotZPlane(const MathExpr& e, const MathPlotSetup& s, const std::array<double, kMathLetters>& values, double tolerance);

// The roots of a polynomial (descending coefficients, c[0] ≠ 0) by Aberth–Ehrlich: c.size() − 1 of them (exposed for the
// tests).
std::vector<std::complex<double>> mathPolyRoots(std::span<const double> c);

}  // namespace pq::doc
