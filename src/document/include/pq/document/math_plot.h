#pragma once

// MX.12 (docs/plans/MX.md "MX.12"): the curve the Math face plots for its equation (the `mathplot` element,
// src/views/src/panel/math_plot_element.cpp), computed from the equation itself — the reference rules of math_expr.h
// (MathExprSimulator, double), which the engine's atoms are tested against — with the other letters HELD at given values.
//
//   setup     the plotted letter: A, or the first letter the equation reads when it has no A (none: no letter, no plot).
//             STATIC when no delay holds the plotted letter or y (memory in x: X[-n] / z^-n over an expression that
//             reads it, or y anywhere): Out = f(x); a delay over held letters only reads their held value (the settled
//             state). Otherwise RESPONSE: the static curve does not exist.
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

}  // namespace pq::doc
