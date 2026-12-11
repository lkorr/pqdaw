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
//             of X with coefficient A, linear in X, not in A); with none (only y delayed) BR.AA: X when the equation
//             reads it (the signal by convention, as a program's setup), else the first letter as above.
//   static    Out over x = −1 … 1, `points` uniform; a step (a comparison, a gate, floor, an if) is found by bisection and
//             drawn as two points at one x (a vertical edge, no slanted segment across a grid cell).
//   response  the magnitude response |H(e^jw)| from x to Out, from the TRANSFER FUNCTION built from the expression (below,
//             MX.15): exact when the circuit is LINEAR in x at the held values (the check: every operation on the way is
//             affine in what x and y reach, at the held values). Nonlinear: MX.20 — the small-signal (Local) curve at
//             the operating point the z-plane uses (below), none when there is no rest at that level or no slope. A
//             pole on or outside the unit circle is Unstable (no curve: a magnitude there is no response). Stability needs no roots when the feedback's
//             coefficients sum below 1 in magnitude (Rouché); otherwise the poles decide — found here up to
//             kMathRootsInline, above that the response is Unchecked (the curve is written; the face finds the poles on
//             a background job and labels it then).
//
// Not RT code: the face calls it on the UI thread when the equation or a held value changes, never per frame. Costs:
// static 256 points × (1 + settle) simulator steps (+ ≤ 40 per step found); response one pass over the expression's nodes
// (a few probes of each nonlinear-looking operation) and points × terms complex powers — independent of the delays'
// lengths (a delay of 65536 is one term).

#include <array>
#include <atomic>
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
// STATIC: Out at x = −range … range (MX.24: the plot's zoom; 1 by default; `points` ≥ 2 uniform, plus two points at each
// step found), the other letters at `values` (values[setup.letter] unread). `out` is replaced.
void mathPlotStatic(const MathExpr& e, const MathPlotSetup& s, const std::array<double, kMathLetters>& values, double tolerance,
                    uint32_t points, std::vector<MathPlotPoint>& out, double range = 1.0);

// MX.20: Local — the small-signal response at the operating point (a SmallSignal transfer: math_plot.h "transfer"),
// written like Exact; Runaway — no rest at this level (no curve); Nonlinear — nothing to linearise (NoRest / None).
enum class MathResponseKind : uint8_t { Exact, Nonlinear, Unstable, Unchecked, Local, Runaway };
struct MathResponse {
  MathResponseKind kind = MathResponseKind::Exact;
  uint32_t order = 0;  // H's order (the longest delay path, in samples)
};
// RESPONSE: |H| in dB at each of `hz` (`db[k]`; −inf where H is 0) for a circuit running at `sampleRate` (the module's,
// its oversampling counted). Exact, Local and Unchecked write `db`; Nonlinear, Runaway and Unstable do not. BR.Y: `phase` (empty: not
// wanted; else as long as `db`) gets arg H in radians, the principal value −π … π (NaN where H is 0) — what an allpass
// does while its magnitude stays flat.
MathResponse mathPlotResponse(const MathExpr& e, const MathPlotSetup& s, const std::array<double, kMathLetters>& values,
                              double tolerance, double sampleRate, std::span<const double> hz, std::span<double> db,
                              std::span<double> phase = {});

// MX.17: the response of a transfer function already built (an expression's or a program's: below).
struct MathTransfer;
MathResponse mathPlotResponse(const MathTransfer& t, double sampleRate, std::span<const double> hz, std::span<double> db,
                              std::span<double> phase = {});

// ---- MX.14 / MX.15: the transfer function, its poles and zeros (docs/plans/MX.md "MX.15") -----------------------------
// H(z) from the plotted letter x to Out of a RESPONSE setup, built from the EXPRESSION (no state is probed: a delay of
// 65536 samples is one term). Every node's small-signal value is P(z)·x + Q(z)·y, P and Q SPARSE polynomials in z^-1
// (MathTerm: c · z^-k), composed bottom up: x → P = 1, y → Q = 1, a delay of n shifts by n, + − and negation add, a
// product or quotient by a value x and y do not reach scales by that value at rest, anything else by its derivative at
// rest in each operand x or y reaches. Then H = P / (1 − Q) at the root (y is the root's own value).
//   Exact        every operation on the way is AFFINE in what x and y reach (a product of two such, a quotient by one, a
//                function of one, a comparison fails the check: a probe at unit steps and at random combinations scaled
//                1, −3.7, 0.37, relative 1e-9) — the rest point does not matter; held letters are constants, a delay over
//                them reads their held value. An affine offset (a held letter added in) is not part of H.
//   SmallSignal  otherwise: the derivatives at the OPERATING POINT — MX.20 (bug 2026-12-09_09-27-16): x held at its
//                LEVEL, values[s.letter] (the caller's: the face passes the plotted input's live level or its typed
//                value; it was 0 always, so `A + B · y[-1]²` linearised at y* = 0, where its loop has no slope, showed
//                H = 1 whatever B), and y at the steady state y* = R(y*), R the expression with every delay reading its
//                operand's rest value and y = y* (Newton on y* from 0, central differences, ε = 1e-6 × max(1, |value|)).
//                An unstable rest is a rest too (its poles show why a circuit oscillates).
//   Runaway      (MX.20) no y* at this level, R finite: linearised where the loop comes CLOSEST to a rest (the y of the
//                smallest |R(y) − y|, a scan then a golden-section refinement) — there R's slope is 1, so a pole sits on
//                the unit circle: "no stable rest: unstable at this level", poles drawn.
//   NoRest       nothing to linearise: R not finite, or a slope across a discontinuity (a step of x or y at the operating
//                point: the central difference at ε and at 16 ε disagree).
// An affine (Exact) H does not depend on the level; `level` and `restY` record the point either way.
// Orders: H's order N = the largest exponent of num or den. Poles = roots of z^N · den, zeros of z^N · num (descending:
// exponent k is power N − k); a pure delay's roots at z = 0 are kept; the rest by Aberth–Ehrlich on the sparse
// polynomial (complex double; started on the circle of radius |c_low / c_high|^(1/m); a root is done when |p| is at
// rounding level); a pole and a zero closer than 1e-9 × max(1, |p|) cancel. `unstable`: a pole on or outside the unit
// circle (still drawn: that is the point). Up to kMathRootsInline the face finds them on the UI thread, up to
// kMathMaxRoots on a background job; above, none (the surface and the response still are).
// Not RT code. Costs: the transfer O(nodes · terms); the roots O(m² · sweeps) (m = 4096: ~1 s, off the UI thread).
struct MathTerm {
  uint32_t k = 0;  // c · z^-k
  double c = 0.0;
};
enum class MathZKind : uint8_t { Exact, SmallSignal, NoRest, None, Runaway };
inline constexpr uint32_t kMathRootsInline = 64, kMathMaxRoots = 4096;
struct MathTransfer {
  MathZKind kind = MathZKind::None;
  std::vector<MathTerm> num, den;  // H(z) = Σ num / Σ den; ascending k, no zero coefficient; den[0] = {0, 1}
  uint32_t order = 0;              // the largest k of either
  double gain = 0.0;               // num's coefficient of its smallest k: z^N · num's leading one (den is monic in z)
  // Σ |den[k ≥ 1]| < 1: every pole inside the unit circle without finding one (|Σ q_k z^-k| < 1 on and outside it).
  bool stableBound = false;
  // MX.17b: the steps of the program's reference run to find its rest point (a program's small-signal case only: 0
  // for an expression and for a program linear in its signal — nothing is simulated per update there).
  uint32_t settleSteps = 0;
  // MX.20: the operating point — x's level (values[letter]) and y there (a program: its last line's value).
  double level = 0.0, restY = 0.0;
  // H(z) for any z ≠ 0 (both sums scaled by z^K, K the order inside the unit circle and 0 outside: no overflow at any
  // order); also num and den so scaled (|H| = |n| / |d|).
  std::complex<double> at(std::complex<double> z) const noexcept;
  void at(std::complex<double> z, std::complex<double>& n, std::complex<double>& d) const noexcept;
};
MathTransfer mathPlotTransfer(const MathExpr& e, const MathPlotSetup& s, const std::array<double, kMathLetters>& values,
                              double tolerance);

// MX.17 (docs/plans/MX.md "MX.17"): a PROGRAM's setup and transfer function. A program that is one expression
// (mathScriptFlatten) is that expression's. Otherwise (a line feeds back on itself, or lines read each other from
// above their definition) the setup is a RESPONSE of the first input letter read through a delay on any line (none —
// the memory is all in lines —: X when the program reads it, else A, else the first input), and H is solved over the LINES: a line that x does not reach (the coefficient lines: W =
// 2 pi A / sr, alpha = sin(W) / (2 Q) …) is a NUMBER — its value with the inputs held, x = 0 (the program's reference
// run until it stands still) —; every line x reaches is linearised as an expression is (Exact when each is affine in x,
// its own y and the lines it reads; else SmallSignal at the rest the run settled on, NoRest when it did not settle):
// L_i = P_i · x + Q_i · L_i + Σ M_ij · L_j, P, Q, M sparse polynomials in z^-1 — a linear system over the lines, solved
// for the last line by elimination (cross-multiplying, no division: the lines are few), H = num / den normalised to
// den's constant term 1. Common factors of num and den show as pole–zero pairs, which mathPlotRoots cancels.
// MX.20: x is held at its level (values[setup.letter]) in the reference run; a run that does not stand still but stays
// finite (a limit cycle, a slow runaway) is linearised at its last state: Runaway.
MathPlotSetup mathPlotSetup(const MathScript& s);
MathTransfer mathPlotTransfer(const MathScript& s, const MathPlotSetup& setup, const std::array<double, kMathLetters>& values,
                              double tolerance);

struct MathZPlane {
  MathZKind kind = MathZKind::None;
  uint32_t order = 0;
  bool roots = false;     // poles / zeros found (false: order > kMathMaxRoots, the transfer has none, or cancelled)
  bool unstable = false;
  double gain = 0.0;
  std::vector<std::complex<double>> poles, zeros;
};
// The poles and zeros of `t` (`out` replaced). `cancel` (any thread may set it): checked every few roots — returns false
// at once, `out` then partial. Safe on any thread (allocates; not RT).
bool mathPlotRoots(const MathTransfer& t, MathZPlane& out, const std::atomic<bool>* cancel = nullptr);
// The transfer and its roots at once (up to kMathMaxRoots).
MathZPlane mathPlotZPlane(const MathExpr& e, const MathPlotSetup& s, const std::array<double, kMathLetters>& values, double tolerance);

// ---- MX.22: the impulse response h[n] (docs/plans/MX.md "MX.22") ----------------------------------------------------
// The Math plot's Impulse view: what x → Out does to one impulse, sample by sample, over an automatic length.
//   Exact      (an affine H, the transfer's Exact): h from H itself — the recursion h[n] = num_n − Σ_{k≥1} den_k h[n−k]
//              (sparse: cost length × den's terms) —, the same H the Response view and the z-plane draw. Its stability as
//              mathPlotResponse decides it: Σ|den_k| < 1, else the poles up to kMathRootsInline (Unstable: no h), above
//              that Unchecked (h written; the caller finds the poles off the UI thread as for the Response).
//   Local      a circuit NON-LINEAR in its signal: the response actually COMPUTED by running the circuit (the reference
//              simulator, MathExprSimulator / MathScriptSimulator) — x held at its level (values[letter], the operating
//              point MX.20 linearises at) until the circuit stands still (Unsettled when it does not within
//              kMathImpulseSettle steps, Runaway when the transfer found no rest either; not finite: Runaway), then three
//              copies of that state run on: x at its level, and with a kick of ±`kick` (1e-4 × max(1, |level|)) on the
//              first sample; h = (out₊ − out₋) / (2 kick) (central: the curvature cancels), and the kick's second-order
//              part (out₊ + out₋ − 2 out₀) / (2 kick) must stay under 2 % of h's peak + 1e-3, else Nonlinear (a step at
//              the operating point: no small-signal response — the honest answer, not a curve). A response that does not
//              decay is Unstable unless the transfer's poles at the same rest say it is stable (then it is long).
//   Length     until |h| stays under −80 dB of its peak for max(2 × the longest delay, 64) samples; h is cut 10 % (≥ 4
//              samples) after its last sample above −60 dB (at least 16 samples; H = 0: 16 zeros); at most `cap`
//              (`decayed` false: the first `cap` samples).
// Not RT code (UI thread, on change only). Costs: Exact length × terms (a one-pole of 0.999: 7·10³ × 2); Local (settle +
// 3 × length) simulator steps — at most kMathImpulseSettle + 3 × cap.
enum class MathImpulseKind : uint8_t { Exact, Local, Unstable, Unchecked, Runaway, Unsettled, Nonlinear };
inline constexpr uint32_t kMathImpulseCap = 1u << 16, kMathImpulseSettle = 1u << 17;
struct MathImpulse {
  MathImpulseKind kind = MathImpulseKind::Nonlinear;
  std::vector<double> h;   // h[0 … length) (Exact, Local, Unchecked; else empty)
  bool decayed = false;    // fell under −80 dB of its peak before `cap`
  uint32_t steps = 0;      // simulator steps run (Exact: 0)
  double level = 0.0, restY = 0.0, kick = 0.0;  // Local: the operating point (x's level, Out at rest), the kick's size
};
// From the transfer alone (Exact; any other kind: `out` says why there is none — Runaway, Unstable or Nonlinear).
void mathPlotImpulse(const MathTransfer& t, MathImpulse& out, uint32_t cap = kMathImpulseCap);
// The expression's / program's (`t` its transfer at the same values: Exact → from H; else simulated, above).
void mathPlotImpulse(const MathExpr& e, const MathPlotSetup& s, const std::array<double, kMathLetters>& values, double tolerance,
                     const MathTransfer& t, MathImpulse& out, uint32_t cap = kMathImpulseCap);
void mathPlotImpulse(const MathScript& p, const MathPlotSetup& s, const std::array<double, kMathLetters>& values, double tolerance,
                     const MathTransfer& t, MathImpulse& out, uint32_t cap = kMathImpulseCap);

// The roots of a polynomial (descending coefficients, c[0] ≠ 0) by Aberth–Ehrlich: c.size() − 1 of them (exposed for the
// tests).
std::vector<std::complex<double>> mathPolyRoots(std::span<const double> c);

}  // namespace pq::doc
