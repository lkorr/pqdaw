// MX.12 (docs/plans/MX.md "MX.12"; pq/document/math_plot.h): the curve the Math face plots for its equation.
//   - SETUP: the plotted letter (A, else the first); static unless a delay holds x or y appears; the settling run.
//   - STATIC: a line, a gate (its step two points at one x, at the threshold), clip (continuous: no step points), a
//     held letter under a delay reads its held value.
//   - RESPONSE: a typed one-pole and a biquad difference equation vs their analytic |H| (0.01 dB); a pure delay is 0 dB;
//     the held offset is not part of H; tanh in the loop, a gate of x's past → Nonlinear; A + y[-1] → Unstable; a slow
//     pole is a curve (MX.15: H from the expression, no decay run); a comb of 1000 samples, order > 64 Unchecked.
//   - MX.15 TRANSFER: H(z) built from the expression (sparse in z^-1), its poles and zeros — one-pole, biquad, the combs
//     (8 and 100 poles on radius 0.5^(1/n)), FIR, a pure delay, unstable, small-signal tanh at rest (also of a 50-sample
//     loop), an unstable rest, no rest, held letters' delays, the cost.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <numbers>
#include <string_view>
#include <vector>

#include "pq/document/math_expr.h"
#include "pq/document/math_plot.h"
#include "pq/document/modules_math.h"
#include "pq/document/serialize.h"

using namespace pq;
using namespace pq::doc;

namespace {

MathExpr parse(std::string_view s) {
  const std::optional<MathExpr> e = parseMathExpr(s);
  REQUIRE_MESSAGE(e.has_value(), s);
  return *e;
}

std::array<double, kMathLetters> letters(std::initializer_list<std::pair<char, double>> vs) {
  std::array<double, kMathLetters> v{};
  for (const auto& [l, x] : vs) v[static_cast<size_t>(l - 'A')] = x;
  return v;
}

std::vector<MathPlotPoint> plotStatic(std::string_view eq, const std::array<double, kMathLetters>& v, uint32_t points = 65) {
  const MathExpr e = parse(eq);
  const MathPlotSetup s = mathPlotSetup(e);
  REQUIRE(s.mode == MathPlotMode::Static);
  std::vector<MathPlotPoint> out;
  mathPlotStatic(e, s, v, kMathDefaultTolerance, points, out);
  return out;
}

constexpr double kRate = 48000.0;

std::vector<double> logGrid(uint32_t n) {
  std::vector<double> hz(n);
  for (uint32_t k = 0; k < n; ++k) hz[k] = 20.0 * std::pow(kRate * 0.5 / 20.0, static_cast<double>(k) / (n - 1));
  return hz;
}

// |H(e^jw)| in dB of b0 + b1 z^-1 + b2 z^-2 over 1 + a1 z^-1 + a2 z^-2.
double analyticDb(double f, double b0, double b1, double b2, double a1, double a2) {
  const double w = 2.0 * std::numbers::pi * f / kRate;
  const std::complex<double> z1 = std::polar(1.0, -w), z2 = z1 * z1;
  return 20.0 * std::log10(std::abs((b0 + b1 * z1 + b2 * z2) / (1.0 + a1 * z1 + a2 * z2)));
}

MathResponse response(std::string_view eq, const std::array<double, kMathLetters>& v, std::vector<double>& db,
                      const std::vector<double>& hz) {
  const MathExpr e = parse(eq);
  const MathPlotSetup s = mathPlotSetup(e);
  REQUIRE(s.mode == MathPlotMode::Response);
  db.assign(hz.size(), 0.0);
  return mathPlotResponse(e, s, v, kMathDefaultTolerance, kRate, hz, db);
}

}  // namespace

TEST_CASE("MX.12 plot setup: the plotted letter, static vs response, the settling run") {
  CHECK(mathPlotSetup(parse("A * (1 - B)")).mode == MathPlotMode::Static);
  CHECK(mathPlotSetup(parse("A * (1 - B)")).letter == 0);
  const MathPlotSetup bc = mathPlotSetup(parse("C * 2 + B"));
  CHECK(bc.mode == MathPlotMode::Static);
  CHECK(bc.letter == 1);  // (no A: the first letter, B)
  CHECK(mathPlotSetup(parse("0.5")).mode == MathPlotMode::None);
  // A delay over a held letter only: still a function of A (B[-1] reads B's held value).
  const MathPlotSetup held = mathPlotSetup(parse("A * B[-2]"));
  CHECK(held.mode == MathPlotMode::Static);
  CHECK(held.settle == 2);
  CHECK(mathPlotSetup(parse("A + A[-1]")).mode == MathPlotMode::Response);
  CHECK(mathPlotSetup(parse("A * B + y[-1] * (1 - B)")).mode == MathPlotMode::Response);
  CHECK(mathPlotSetup(parse("B * z^-3 + A")).mode == MathPlotMode::Static);
  CHECK(mathPlotSetup(parse("(A + B)[-1]")).mode == MathPlotMode::Response);
}

TEST_CASE("MX.12 static plot: a line, a gate's clean step, clip (continuous), a delayed held letter at its held value") {
  {
    const auto pts = plotStatic("A * (1 - B)", letters({{'B', 0.25}}));
    REQUIRE(pts.size() == 65);
    for (const MathPlotPoint& p : pts) CHECK(p.y == doctest::Approx(0.75 * p.x).epsilon(1e-12));
    CHECK(pts.front().x == -1.0);
    CHECK(pts.back().x == 1.0);
  }
  {
    // A > B at B = 0.2: 0 up to the threshold, 1 past it; the step is two points at one x (no slanted segment).
    const auto pts = plotStatic("A > B", letters({{'B', 0.2}}));
    REQUIRE(pts.size() == 67);
    size_t rises = 0;
    for (size_t k = 0; k + 1 < pts.size(); ++k) {
      CHECK(pts[k + 1].x >= pts[k].x);
      if (pts[k + 1].y != pts[k].y) {
        ++rises;
        CHECK(pts[k + 1].x - pts[k].x < 1e-9);  // vertical
        CHECK(pts[k].x == doctest::Approx(0.2).epsilon(1e-9));
        CHECK(pts[k].y == 0.0);
        CHECK(pts[k + 1].y == 1.0);
      }
    }
    CHECK(rises == 1);
  }
  {
    // clip(2A, 0.5): continuous — the knee is no step, no extra points.
    const auto pts = plotStatic("clip(2 * A, 0.5)", {});
    CHECK(pts.size() == 65);
    for (const MathPlotPoint& p : pts) CHECK(p.y == doctest::Approx(std::clamp(2.0 * p.x, -0.5, 0.5)));
  }
  {
    // floor(4A): eight steps over −1 … 1 (at −0.75 … 0.75, and at 1 itself: floor(4) = 4), each two points at one x.
    const auto pts = plotStatic("floor(4 * A)", {}, 129);
    size_t vertical = 0;
    for (size_t k = 0; k + 1 < pts.size(); ++k) vertical += pts[k + 1].y != pts[k].y && pts[k + 1].x - pts[k].x < 1e-9 ? 1 : 0;
    CHECK(vertical == 8);
  }
  {
    // A delayed held letter: its held value (the settled state), not the 0 of a delay's first sample.
    const auto pts = plotStatic("A * B[-2]", letters({{'B', 0.5}}));
    for (const MathPlotPoint& p : pts) CHECK(p.y == doctest::Approx(0.5 * p.x));
  }
}

TEST_CASE("MX.12 response: a typed one-pole and a biquad difference equation vs their analytic magnitude") {
  const std::vector<double> hz = logGrid(96);
  std::vector<double> db;
  {
    // One-pole lowpass: y = B·A + (1 − B)·y[-1]; H = B / (1 − (1 − B) z^-1).
    const double b = 0.05;
    const MathResponse r = response("A * B + y[-1] * (1 - B)", letters({{'B', b}}), db, hz);
    REQUIRE(r.kind == MathResponseKind::Exact);
    CHECK(r.order == 1);
    for (size_t k = 0; k < hz.size(); ++k) CHECK(std::fabs(db[k] - analyticDb(hz[k], b, 0, 0, -(1 - b), 0)) < 0.01);
  }
  {
    // An RBJ lowpass at 1 kHz, Q 0.707, as typed coefficients (B, C, D the feed-forward, F, G the feedback).
    const double w0 = 2.0 * std::numbers::pi * 1000.0 / kRate, alpha = std::sin(w0) / (2.0 * 0.707);
    const double a0 = 1.0 + alpha, b0 = (1.0 - std::cos(w0)) / 2.0 / a0, b1 = (1.0 - std::cos(w0)) / a0, b2 = b0;
    const double a1 = -2.0 * std::cos(w0) / a0, a2 = (1.0 - alpha) / a0;
    const MathResponse r = response("B * A + C * A[-1] + D * A[-2] - F * y[-1] - G * y[-2]",
                                    letters({{'B', b0}, {'C', b1}, {'D', b2}, {'F', a1}, {'G', a2}}), db, hz);
    REQUIRE(r.kind == MathResponseKind::Exact);
    for (size_t k = 0; k < hz.size(); ++k) {
      const double want = analyticDb(hz[k], b0, b1, b2, a1, a2);
      if (want > -100.0) CHECK(std::fabs(db[k] - want) < 0.01);
    }
  }
  {
    // A pure delay: 0 dB everywhere; the held offset C (added in) is not part of H.
    const MathResponse r = response("A[-3] + C", letters({{'C', 0.7}}), db, hz);
    REQUIRE(r.kind == MathResponseKind::Exact);
    CHECK(r.order == 3);
    for (const double d : db) CHECK(std::fabs(d) < 1e-9);
  }
  {
    // A comb with z^-n: 1 + 0.5 z^-2 → |1 + 0.5 e^{-2jw}|.
    const MathResponse r = response("A + 0.5 * A * z^-2", {}, db, hz);
    REQUIRE(r.kind == MathResponseKind::Exact);
    for (size_t k = 0; k < hz.size(); ++k) CHECK(std::fabs(db[k] - analyticDb(hz[k], 1, 0, 0.5, 0, 0)) < 1e-6);
  }
}

TEST_CASE("MX.12 response: nonlinear with memory → (MX.20) the LOCAL curve at the operating point, none across a step; a "
          "pole on or outside the unit circle → Unstable") {
  const std::vector<double> hz = logGrid(16);
  std::vector<double> db;
  // MX.20: the z-plane's linearisation (it was "no curve" while the z-plane showed the small-signal poles): tanh's slope
  // 1 at rest 0 — the one-pole 0.5's curve.
  REQUIRE(response("tanh(A + 0.5 * y[-1])", {}, db, hz).kind == MathResponseKind::Local);
  for (size_t k = 0; k < hz.size(); ++k) CHECK(std::fabs(db[k] - analyticDb(hz[k], 1, 0, 0, -0.5, 0)) < 1e-6);
  // A · A[-1] at A's level 0.5: H = 0.5 + 0.5 z^-1 (at level 0 it is H = 0, the floor).
  REQUIRE(response("A * A[-1]", letters({{'A', 0.5}}), db, hz).kind == MathResponseKind::Local);
  for (size_t k = 0; k < hz.size(); ++k)
    if (const double want = analyticDb(hz[k], 0.5, 0.5, 0, 0, 0); want > -100.0) CHECK(std::fabs(db[k] - want) < 1e-6);
  CHECK(response("(A > 0) + 0.5 * y[-1]", {}, db, hz).kind == MathResponseKind::Nonlinear);  // (a step at the point: no slope)
  CHECK(response("softclip(A + 0.9 * y[-1])", {}, db, hz).kind == MathResponseKind::Local);
  // A gain on A that a HELD comparison gives is linear in A.
  CHECK(response("A * (B > 0.5) + 0.5 * y[-1]", letters({{'B', 1.0}}), db, hz).kind == MathResponseKind::Exact);
  CHECK(response("A + y[-1]", {}, db, hz).kind == MathResponseKind::Unstable);
  CHECK(response("A + 1.01 * y[-1]", {}, db, hz).kind == MathResponseKind::Unstable);
  CHECK(response("A - y[-2]", {}, db, hz).kind == MathResponseKind::Unstable);  // (poles at ±j: rings forever)
  // MX.15: a stable but very slow pole (|p| = 0.99999: ~1.6 M samples to −140 dB) is a curve now (H from the expression:
  // no decay run): 51.6 dB at 20 Hz, its analytic value.
  REQUIRE(response("A + 0.99999 * y[-1]", {}, db, hz).kind == MathResponseKind::Exact);
  CHECK(db.front() == doctest::Approx(analyticDb(hz.front(), 1, 0, 0, -0.99999, 0)).epsilon(1e-9));
  // A comb of 1000 samples whose feedback sums above 1 in magnitude needs its poles: past kMathRootsInline, Unchecked (the
  // curve written, the face finds them on its background job).
  const MathResponse c = response("A + 0.6 * y[-1000] + 0.5 * y[-999]", {}, db, hz);
  CHECK(c.kind == MathResponseKind::Unchecked);
  CHECK(c.order == 1000);
  CHECK(std::isfinite(db[3]));
  // Below 1: stable without them (Rouché), Exact.
  CHECK(response("A + 0.5 * y[-1000]", {}, db, hz).kind == MathResponseKind::Exact);
}

TEST_CASE("MX.12 response: what a curve costs (reported, not asserted: wall clock)") {
  const std::vector<double> hz = logGrid(160);
  std::vector<double> db;
  auto timed = [&](std::string_view eq, const std::array<double, kMathLetters>& v) {
    const auto t0 = std::chrono::steady_clock::now();
    const MathResponse r = response(eq, v, db, hz);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    MESSAGE(eq << ": " << ms << " ms, order " << r.order << ", kind " << static_cast<int>(r.kind));
  };
  timed("A * B + y[-1] * (1 - B)", letters({{'B', 0.01}}));
  timed("B * A + C * A[-1] + D * A[-2] - F * y[-1] - G * y[-2]", letters({{'B', 0.1}, {'C', 0.2}, {'D', 0.1}, {'F', -1.2}, {'G', 0.5}}));
  timed("A + 0.99999 * y[-1]", {});
  timed("A + 0.5 * y[-65536]", {});
  const auto t0 = std::chrono::steady_clock::now();
  (void)plotStatic("tanh(3 * A) * (A > B)", letters({{'B', 0.1}}), 256);
  MESSAGE("static tanh(3A)(A > B), 256 points: " << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() << " ms");
}

// ---- MX.14: the z-plane ----------------------------------------------------------------------------------------------
namespace {

using Cx = std::complex<double>;

MathZPlane zplane(std::string_view eq, const std::array<double, kMathLetters>& v = {}) {
  const MathExpr e = parse(eq);
  const MathPlotSetup s = mathPlotSetup(e);
  REQUIRE_MESSAGE(s.mode == MathPlotMode::Response, eq);
  return mathPlotZPlane(e, s, v, kMathDefaultTolerance);
}

// Every one of `want` is in `got` to `tol` (each matched once), and nothing else is.
void sameRoots(std::vector<Cx> got, const std::vector<Cx>& want, double tol, std::string_view what) {
  INFO(what);
  REQUIRE(got.size() == want.size());
  for (const Cx w : want) {
    auto best = std::min_element(got.begin(), got.end(), [&](Cx a, Cx b) { return std::abs(a - w) < std::abs(b - w); });
    REQUIRE(best != got.end());
    CHECK_MESSAGE(std::abs(*best - w) <= tol, "want " << w.real() << " + " << w.imag() << "i, nearest " << best->real() << " + "
                                                         << best->imag() << "i");
    got.erase(best);
  }
}

// H(z) of the transfer behind `eq`.
Cx evalH(std::string_view eq, Cx at, const std::array<double, kMathLetters>& v = {}) {
  const MathExpr e = parse(eq);
  return mathPlotTransfer(e, mathPlotSetup(e), v, kMathDefaultTolerance).at(at);
}

}  // namespace

TEST_CASE("MX.14 (bug 2026-12-08_17-25-29): a response plots against the first letter read through a delay — the "
          "user's filter of X with coefficient A is linear in X: exact, its pole and zero") {
  const MathPlotSetup s = mathPlotSetup(parse("X - (A * X + X[-1] - A * y[-1])"));
  CHECK(s.mode == MathPlotMode::Response);
  CHECK(s.letter == static_cast<uint32_t>('X' - 'A'));
  CHECK(mathPlotSetup(parse("A * B + y[-1] * (1 - B)")).letter == 0);  // (only y delayed: the first letter, A)
  CHECK(mathPlotSetup(parse("B * y[-1] + C[-1]")).letter == 2);         // C, not B
  CHECK(mathPlotSetup(parse("A + B[-1]")).mode == MathPlotMode::Static);  // (static setups unchanged)
  // y = X − A·X − X[−1] + A·y[−1]: H = (1 − A − z^-1) / (1 − A·z^-1) = ((1 − A)·z − 1) / (z − A).
  const MathZPlane z = mathPlotZPlane(parse("X - (A * X + X[-1] - A * y[-1])"), s, letters({{'A', 0.6}}), kMathDefaultTolerance);
  CHECK(z.kind == MathZKind::Exact);
  CHECK_FALSE(z.unstable);
  sameRoots(z.poles, {Cx(0.6, 0.0)}, 1e-12, "the user's pole");
  sameRoots(z.zeros, {Cx(1.0 / 0.4, 0.0)}, 1e-12, "the user's zero");
  CHECK(z.gain == doctest::Approx(0.4).epsilon(1e-12));
  // And the MX.12 response is a curve now (was "nonlinear": it plotted against A).
  const std::vector<double> hz = logGrid(16);
  std::vector<double> db(hz.size());
  CHECK(mathPlotResponse(parse("X - (A * X + X[-1] - A * y[-1])"), s, letters({{'A', 0.6}}), kMathDefaultTolerance, kRate, hz, db).kind ==
        MathResponseKind::Exact);
}

TEST_CASE("MX.15 transfer: sparse terms from the expression — a 65536-sample comb is two terms, a delay of a held letter "
          "none, a held offset not part of H, H(z) at any |z| without overflow") {
  const MathExpr comb = parse("A + 0.5 * y[-65536]");
  const MathTransfer t = mathPlotTransfer(comb, mathPlotSetup(comb), {}, kMathDefaultTolerance);
  CHECK(t.kind == MathZKind::Exact);
  CHECK(t.order == 65536);
  REQUIRE(t.num.size() == 1);
  CHECK(t.num[0].k == 0);
  CHECK(t.num[0].c == 1.0);
  REQUIRE(t.den.size() == 2);
  CHECK(t.den[1].k == 65536);
  CHECK(t.den[1].c == -0.5);
  CHECK(t.stableBound);
  // H = 1 / (1 − 0.5 z^-65536): → 0 inside |z| < 0.5^(1/65536) far enough, → 1 far outside, huge beside a pole.
  CHECK(std::abs(t.at(Cx(0.5, 0.0))) < 1e-12);
  CHECK(std::abs(t.at(Cx(1.3, 0.0)) - 1.0) < 1e-12);
  CHECK(std::abs(t.at(Cx(std::pow(0.5, 1.0 / 65536.0) * (1.0 + 1e-12), 0.0))) > 1e3);
  // Held letters: B[-3] a constant, C added in — H = 1 + 0.25 z^-2 whatever they are.
  const MathExpr held = parse("A * B[-3] + 0.25 * A[-2] * B + C");
  const MathTransfer h = mathPlotTransfer(held, mathPlotSetup(held), letters({{'B', 1.0}, {'C', 0.7}}), kMathDefaultTolerance);
  CHECK(h.kind == MathZKind::Exact);
  REQUIRE(h.num.size() == 2);
  CHECK(h.num[1].k == 2);
  CHECK(h.num[1].c == 0.25);
  CHECK(h.den.size() == 1);
}

TEST_CASE("MX.14 z-plane: a one-pole and a biquad difference equation — poles and zeros vs analytic to 1e-9, exact, the "
          "transfer minimal") {
  {
    const MathZPlane z = zplane("A * B + y[-1] * (1 - B)", letters({{'B', 0.05}}));
    CHECK(z.kind == MathZKind::Exact);
    CHECK_FALSE(z.unstable);
    sameRoots(z.poles, {Cx(0.95, 0.0)}, 1e-9, "one-pole poles");
    sameRoots(z.zeros, {Cx(0.0, 0.0)}, 1e-9, "one-pole zeros (B·z / (z − 0.95): the zero at 0 kept)");
    CHECK(z.gain == doctest::Approx(0.05).epsilon(1e-12));
  }
  {
    // (0.2 z² + 0.3 z + 0.2) / (z² − 0.5 z + 0.25)
    const MathZPlane z = zplane("0.2 * A + 0.3 * A[-1] + 0.2 * A[-2] + 0.5 * y[-1] - 0.25 * y[-2]");
    CHECK(z.kind == MathZKind::Exact);
    CHECK(z.order == 2);
    const double pim = std::sqrt(0.25 - 0.0625), zim = std::sqrt(0.16 - 0.09) / 0.4;
    sameRoots(z.poles, {Cx(0.25, pim), Cx(0.25, -pim)}, 1e-9, "biquad poles");
    sameRoots(z.zeros, {Cx(-0.75, zim), Cx(-0.75, -zim)}, 1e-9, "biquad zeros");
    // H on the unit circle = the difference equation's analytic response.
    for (const double f : {50.0, 1000.0, 9000.0}) {
      const double w = 2.0 * std::numbers::pi * f / kRate;
      CHECK(20.0 * std::log10(std::abs(evalH("0.2 * A + 0.3 * A[-1] + 0.2 * A[-2] + 0.5 * y[-1] - 0.25 * y[-2]", std::polar(1.0, w)))) ==
            doctest::Approx(analyticDb(f, 0.2, 0.3, 0.2, -0.5, 0.25)).epsilon(1e-9));
    }
  }
}

TEST_CASE("MX.14 z-plane: a comb (8 poles on radius 0.5^(1/8), 8 zeros at 0), an FIR difference (zero at 1, pole at 0), "
          "a pure delay, an unstable pole still given") {
  {
    const MathZPlane z = zplane("A + 0.5 * y[-8]");
    CHECK(z.kind == MathZKind::Exact);
    REQUIRE(z.poles.size() == 8);
    std::vector<Cx> want;
    for (int k = 0; k < 8; ++k) want.push_back(std::polar(std::pow(0.5, 1.0 / 8.0), 2.0 * std::numbers::pi * k / 8.0));
    sameRoots(z.poles, want, 1e-9, "comb poles");
    sameRoots(z.zeros, std::vector<Cx>(8, Cx(0.0, 0.0)), 1e-12, "comb zeros");
    CHECK_FALSE(z.unstable);
  }
  {
    const MathZPlane z = zplane("A - A[-1]");
    CHECK(z.kind == MathZKind::Exact);
    sameRoots(z.zeros, {Cx(1.0, 0.0)}, 1e-12, "FIR zero");
    sameRoots(z.poles, {Cx(0.0, 0.0)}, 1e-12, "FIR pole");
  }
  {
    const MathZPlane z = zplane("A[-3]");  // a pure delay: three poles at 0, no zero
    sameRoots(z.poles, std::vector<Cx>(3, Cx(0.0, 0.0)), 1e-12, "delay poles");
    CHECK(z.zeros.empty());
  }
  {
    const MathZPlane z = zplane("A + 1.1 * y[-1]");
    CHECK(z.kind == MathZKind::Exact);
    CHECK(z.unstable);
    sameRoots(z.poles, {Cx(1.1, 0.0)}, 1e-12, "unstable pole");
    // (with a held offset that makes it run away: still exact — the offset is not part of H)
    const MathZPlane w = zplane("A + 1.1 * y[-1] + B", letters({{'B', 0.3}}));
    CHECK(w.kind == MathZKind::Exact);
    sameRoots(w.poles, {Cx(1.1, 0.0)}, 1e-12, "unstable pole, offset");
    CHECK(zplane("A + y[-1]").unstable);  // (on the unit circle)
  }
}

TEST_CASE("MX.14 z-plane: tanh in the loop — the small-signal pole at rest (MX.15: the rest is the fixed point, an unstable "
          "one too); no rest; no order cap") {
  {
    const MathZPlane z = zplane("tanh(A + 0.9 * y[-1])");
    CHECK(z.kind == MathZKind::SmallSignal);
    sameRoots(z.poles, {Cx(0.9, 0.0)}, 1e-8, "small-signal pole");
    // At a rest away from 0 the slope is tanh's there: y* = tanh(0.9 y* + B), pole 0.9 · (1 − y*²).
    const MathZPlane w = zplane("tanh(A + 0.9 * y[-1] + B)", letters({{'B', 0.5}}));
    CHECK(w.kind == MathZKind::SmallSignal);
    double y = 0.0;
    for (int i = 0; i < 2000; ++i) y = std::tanh(0.9 * y + 0.5);
    sameRoots(w.poles, {Cx(0.9 * (1.0 - y * y), 0.0)}, 1e-8, "small-signal pole at a rest off 0");
  }
  {
    // A loop that settles into a 2-cycle: its rest y* = tanh(0.1 − 2 y*) is unstable — the pole −2 (1 − y*²) past −1 says
    // why it oscillates (MX.14 found no rest here: the simulator never stood still).
    const MathZPlane w = zplane("tanh(A + B - 2 * y[-1])", letters({{'B', 0.1}}));
    CHECK(w.kind == MathZKind::SmallSignal);
    double y = 0.0;
    for (int i = 0; i < 200; ++i) {
      const double t = std::tanh(0.1 - 2.0 * y);
      y -= (t - y) / (-2.0 * (1.0 - t * t) - 1.0);
    }
    sameRoots(w.poles, {Cx(-2.0 * (1.0 - y * y), 0.0)}, 1e-7, "unstable rest");
    CHECK(w.unstable);
  }
  {
    // y = y + 1: no fixed point. MX.20: linearised where the loop comes closest to one (here anywhere: the slope is 1
    // everywhere) — the pole on the unit circle, Runaway (it was NoRest, no surface).
    const MathZPlane z = zplane("softclip(A) + y[-1] + 1");
    CHECK(z.kind == MathZKind::Runaway);
    sameRoots(z.poles, {Cx(1.0, 0.0)}, 1e-6, "runaway pole");
    CHECK(z.unstable);
  }
  // MX.15: no order cap (MX.14's 32 ring slots).
  const MathZPlane big = zplane("A[-16] + 0.5 * y[-16] + A[-1]");
  CHECK(big.kind == MathZKind::Exact);
  CHECK(big.poles.size() == 16);
}

TEST_CASE("MX.15 z-plane: a comb of 100 samples (100 poles on radius 0.5^(1/100) to 1e-9, 100 zeros at 0); the user's filter "
          "of X unchanged; small-signal tanh around a 50-sample loop; over kMathMaxRoots no roots; a cancel") {
  {
    const MathZPlane z = zplane("A + 0.5 * y[-100]");
    CHECK(z.kind == MathZKind::Exact);
    CHECK(z.roots);
    REQUIRE(z.poles.size() == 100);
    std::vector<Cx> want;
    for (int k = 0; k < 100; ++k) want.push_back(std::polar(std::pow(0.5, 1.0 / 100.0), 2.0 * std::numbers::pi * k / 100.0));
    sameRoots(z.poles, want, 1e-9, "100-pole comb");
    sameRoots(z.zeros, std::vector<Cx>(100, Cx(0.0, 0.0)), 1e-12, "comb zeros");
    CHECK_FALSE(z.unstable);
  }
  {
    const MathZPlane z = zplane("X - (A * X + X[-1] - A * y[-1])", letters({{'A', 0.6}}));
    CHECK(z.kind == MathZKind::Exact);
    sameRoots(z.poles, {Cx(0.6, 0.0)}, 1e-12, "the user's pole");
    sameRoots(z.zeros, {Cx(1.0 / 0.4, 0.0)}, 1e-12, "the user's zero");
  }
  {
    // tanh(A + 0.9 y[-50]) at rest 0: slope 1 → 50 poles on radius 0.9^(1/50).
    const MathZPlane z = zplane("tanh(A + 0.9 * y[-50])");
    CHECK(z.kind == MathZKind::SmallSignal);
    std::vector<Cx> want;
    for (int k = 0; k < 50; ++k) want.push_back(std::polar(std::pow(0.9, 1.0 / 50.0), 2.0 * std::numbers::pi * k / 50.0));
    sameRoots(z.poles, want, 1e-8, "small-signal comb");
  }
  {
    const MathExpr e = parse("A + 0.5 * y[-5000]");
    const MathTransfer t = mathPlotTransfer(e, mathPlotSetup(e), {}, kMathDefaultTolerance);
    MathZPlane z;
    CHECK_FALSE(mathPlotRoots(t, z));
    CHECK_FALSE(z.roots);
    CHECK(z.order == 5000);
    // (a cancel flag set before the start: false at once)
    const MathExpr e2 = parse("A + 0.5 * y[-200]");
    std::atomic<bool> cancel{true};
    CHECK_FALSE(mathPlotRoots(mathPlotTransfer(e2, mathPlotSetup(e2), {}, kMathDefaultTolerance), z, &cancel));
  }
}

TEST_CASE("MX.14 z-plane: redundant ring slots add no pole–zero pair (a duplicated delay, a held letter's past, a "
          "nonlinearity only of a held letter, a ring read times 0)") {
  {
    const MathZPlane z = zplane("A[-1] + A[-1]");  // 2 / z
    CHECK(z.order == 1);
    sameRoots(z.poles, {Cx(0.0, 0.0)}, 1e-12, "duplicated delay");
    CHECK(z.zeros.empty());
    CHECK(z.gain == doctest::Approx(2.0));
  }
  {
    // C's ring: x (A, the lowest delayed letter) never reaches it. H = z^-1 / (1 - 0.5 z^-1) = 1 / (z - 0.5).
    const MathZPlane z = zplane("A[-1] + C[-3] + 0.5 * y[-1]", letters({{'C', 0.7}}));
    CHECK(z.order == 1);
    sameRoots(z.poles, {Cx(0.5, 0.0)}, 1e-12, "held letter's ring");
    CHECK(z.zeros.empty());
  }
  {
    const MathZPlane z = zplane("A[-1] + tanh(B[-1])", letters({{'B', 0.7}}));
    CHECK(z.kind == MathZKind::Exact);  // (the nonlinearity is of a state x never reaches)
    sameRoots(z.poles, {Cx(0.0, 0.0)}, 1e-12, "tanh of a held letter");
  }
  {
    const MathZPlane z = zplane("A + 0.5 * y[-1] + 0 * A[-2]");  // (Out never sees A's ring)
    sameRoots(z.poles, {Cx(0.5, 0.0)}, 1e-12, "a dead ring");
    sameRoots(z.zeros, {Cx(0.0, 0.0)}, 1e-12, "a dead ring (zero)");
  }
}

TEST_CASE("MX.14 z-plane: Aberth–Ehrlich roots (a cubic's, a double root, roots decades apart)") {
  sameRoots(mathPolyRoots(std::vector<double>{1.0, 0.0, 0.0, -1.0}),
            {Cx(1.0, 0.0), std::polar(1.0, 2.0 * std::numbers::pi / 3.0), std::polar(1.0, -2.0 * std::numbers::pi / 3.0)}, 1e-12, "z³ − 1");
  sameRoots(mathPolyRoots(std::vector<double>{1.0, -1.0, 0.25}), {Cx(0.5, 0.0), Cx(0.5, 0.0)}, 1e-7, "(z − 0.5)²");
  sameRoots(mathPolyRoots(std::vector<double>{1.0, -100.01, 1.0}), {Cx(100.0, 0.0), Cx(0.01, 0.0)}, 1e-10, "100, 0.01");
}

TEST_CASE("MX.15 z-plane: what it costs — the transfer at any order, the roots up to kMathMaxRoots (reported, not asserted: "
          "wall clock)") {
  auto timed = [&](std::string_view eq, const std::array<double, kMathLetters>& v) {
    MathZPlane z;
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 10; ++i) z = zplane(eq, v);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / 10.0;
    MESSAGE(eq << ": " << ms << " ms, kind " << static_cast<int>(z.kind) << ", order " << z.order << ", " << z.poles.size() << " poles");
  };
  timed("A[-16] + 0.5 * y[-16]", {});
  timed("0.1 * A + 0.3 * A[-7] + 0.4 * y[-9] - 0.3 * y[-16]", {});
  timed("tanh(A[-16] + 0.5 * y[-16])", {});
  timed("A + 0.5 * y[-64]", {});
  timed("A + 0.5 * y[-512]", {});
  {
    const MathExpr e = parse("A + 0.6 * y[-4096] + 0.3 * y[-4095]");
    const auto t0 = std::chrono::steady_clock::now();
    const MathTransfer t = mathPlotTransfer(e, mathPlotSetup(e), {}, kMathDefaultTolerance);
    const auto t1 = std::chrono::steady_clock::now();
    MathZPlane z;
    (void)mathPlotRoots(t, z);
    const auto t2 = std::chrono::steady_clock::now();
    MESSAGE("order 4096: transfer " << std::chrono::duration<double, std::milli>(t1 - t0).count() << " ms, roots "
                                    << std::chrono::duration<double, std::milli>(t2 - t1).count() << " ms, " << z.poles.size() << " poles");
  }
}

// ---- BR.Y: the response's phase --------------------------------------------------------------------------------------
// Bug 2026-12-08_17-07-55: "A * X + X[-1] - A * y[-1]" (A = 0.97) — a first-order allpass, H = (A + z^-1) / (1 + A z^-1):
// the magnitude is 0 dB everywhere (the flat line the face showed is right), all it does is turn the phase, 0 at DC to
// −180° at Nyquist, −90° where tan(w / 2) = (1 + A) / (1 − A): 23.77 kHz at A = 0.97 (nothing audible below), 232 Hz at
// A = −0.97. The response's phase says so; the simulator (the engine's oracle) plays exactly that filter.
TEST_CASE("BR.Y response phase: the first-order allpass A * X + X[-1] - A * y[-1] — 0 dB everywhere, arg H the analytic "
          "allpass's; the simulator's steady sine has that gain and phase; a pure delay's phase is -w n") {
  const std::vector<double> hz = logGrid(96);
  for (const double a : {0.97, -0.97, 0.5}) {
    CAPTURE(a);
    const MathExpr e = parse("A * X + X[-1] - A * y[-1]");
    const MathPlotSetup s = mathPlotSetup(e);
    REQUIRE(s.mode == MathPlotMode::Response);
    CHECK(s.letter == static_cast<uint32_t>('X' - 'A'));
    std::vector<double> db(hz.size()), ph(hz.size());
    const MathResponse r = mathPlotResponse(e, s, letters({{'A', a}}), kMathDefaultTolerance, kRate, hz, db, ph);
    REQUIRE(r.kind == MathResponseKind::Exact);
    CHECK(r.order == 1);
    for (size_t k = 0; k < hz.size(); ++k) {
      const std::complex<double> z1 = std::polar(1.0, -2.0 * std::numbers::pi * hz[k] / kRate);
      const double want = std::arg((a + z1) / (1.0 + a * z1));
      CHECK(std::fabs(db[k]) < 1e-9);
      CHECK(std::fabs(ph[k] - want) < 1e-9);
      CHECK(ph[k] <= 1e-12);  // (a lag everywhere)
    }
    // The quarter turn: tan(w / 2) = (1 + a) / (1 − a).
    const double quarter = std::atan((1.0 + a) / (1.0 - a)) / std::numbers::pi * kRate;
    const std::vector<double> at{quarter};
    std::vector<double> d1(1), p1(1);
    (void)mathPlotResponse(e, s, letters({{'A', a}}), kMathDefaultTolerance, kRate, at, d1, p1);
    CHECK(p1[0] == doctest::Approx(-std::numbers::pi / 2.0).epsilon(1e-9));
    if (a == 0.97) CHECK(quarter == doctest::Approx(23767.0).epsilon(0.001));
    if (a == -0.97) CHECK(quarter == doctest::Approx(232.7).epsilon(0.005));
    // The simulator on a steady 1 kHz sine: the output is that sine at gain 1, turned by arg H(1 kHz).
    MathExprSimulator sim(e);
    std::array<double, kMathLetters> v = letters({{'A', a}});
    const double w = 2.0 * std::numbers::pi * 1000.0 / kRate;
    const std::complex<double> z1 = std::polar(1.0, -w);
    const double turn = std::arg((a + z1) / (1.0 + a * z1));
    double worst = 0.0;
    for (uint32_t n = 0; n < 48000; ++n) {
      v['X' - 'A'] = std::sin(w * n);
      const double y = sim.step(v, kMathDefaultTolerance);
      if (n >= 24000) worst = std::max(worst, std::fabs(y - std::sin(w * n + turn)));  // (the start's transient gone: |a|^n)
    }
    CHECK(worst < 1e-9);
  }
  {
    // A pure delay of 3: |H| = 1, arg H = −3 w (the principal value).
    const MathExpr e = parse("A[-3]");
    const MathPlotSetup s = mathPlotSetup(e);
    std::vector<double> db(hz.size()), ph(hz.size());
    REQUIRE(mathPlotResponse(e, s, {}, kMathDefaultTolerance, kRate, hz, db, ph).kind == MathResponseKind::Exact);
    for (size_t k = 0; k < hz.size(); ++k)
      CHECK(std::abs(std::polar(1.0, ph[k]) - std::polar(1.0, -3.0 * 2.0 * std::numbers::pi * hz[k] / kRate)) < 1e-9);
  }
  {
    // H = 0 (x never reaches Out through the held 0): −inf dB, no phase.
    const MathExpr e = parse("B * A[-1]");
    const MathPlotSetup s = mathPlotSetup(e);
    std::vector<double> db(hz.size()), ph(hz.size(), 1.0);
    (void)mathPlotResponse(e, s, letters({{'B', 0.0}}), kMathDefaultTolerance, kRate, hz, db, ph);
    for (size_t k = 0; k < hz.size(); ++k) {
      CHECK(db[k] == -std::numeric_limits<double>::infinity());
      CHECK(std::isnan(ph[k]));
    }
  }
}

// MathTransfer::at of a short H is Horner's sum (BR.Y: no exp / cos / sin per term — a cabled coefficient moves the
// z-plane's 3.5k-vertex mesh at every poll); the same value as the long form's power sums, inside, on and outside the
// unit circle and at gaps between terms.
TEST_CASE("BR.Y transfer: a short H's value by Horner equals the direct sum of its terms at any z") {
  for (const char* text : {"0.2 * A + 0.3 * A[-1] + 0.2 * A[-2] + 1.6 * y[-1] - 0.81 * y[-2]", "A[-3] + 0.5 * A[-17] - 0.4 * y[-9]",
                           "A * 0.5 + A[-64] + 0.3 * y[-64]", "A[-5]"}) {
    CAPTURE(std::string(text));
    const MathExpr e = parse(text);
    const MathTransfer t = mathPlotTransfer(e, mathPlotSetup(e), {}, kMathDefaultTolerance);
    REQUIRE(t.kind == MathZKind::Exact);
    REQUIRE(t.order <= kMathRootsInline);
    for (const double radius : {0.05, 0.6, 0.999, 1.0, 1.001, 1.3, 4.0})
      for (int a = 0; a < 16; ++a) {
        const std::complex<double> z = std::polar(radius, 0.1 + 2.0 * std::numbers::pi * a / 16.0);
        std::complex<double> n(0.0, 0.0), d(0.0, 0.0);
        for (const MathTerm& x : t.num) n += x.c * std::pow(z, -static_cast<double>(x.k));
        for (const MathTerm& x : t.den) d += x.c * std::pow(z, -static_cast<double>(x.k));
        const std::complex<double> want = n / d, got = t.at(z);
        CHECK(std::abs(got - want) <= 1e-9 * std::max(1.0, std::abs(want)));
      }
  }
}

// ---- MX.17: a program's transfer function ----------------------------------------------------------------------------
namespace {
MathScript program(std::string_view text) {
  MathExprError err;
  const std::optional<MathScript> s = parseMathScript(text, &err);
  REQUIRE_MESSAGE(s.has_value(), std::string(text) << ": " << err.message);
  return *s;
}
// H(e^jw) of a program by its reference: the impulse response summed (the program must be linear in x and decay).
std::complex<double> measured(const MathScript& s, uint32_t letter, std::array<double, kMathLetters> v, double hz, uint32_t n = 1u << 15) {
  MathScriptSimulator sim(s);
  std::complex<double> sum(0.0, 0.0);
  const double w = 2.0 * std::numbers::pi * hz / kRate;
  for (uint32_t k = 0; k < n; ++k) {
    v[letter] = k == 0 ? 1.0 : 0.0;
    sum += sim.step(v, kMathDefaultTolerance) * std::polar(1.0, -w * k);
  }
  return sum;
}
constexpr const char* kBandpassText =
    "W = 6.283185307179586 * A / sr\n"
    "alpha = sin(W) / (2 * Q)\n"
    "b1 = -2 * cos(W) / (1 + alpha)\n"
    "a2 = (1 - alpha) / (1 + alpha)\n"
    "ap = a2 * X + b1 * X[-1] + X[-2] - b1 * ap[-1] - a2 * ap[-2]\n"
    "X - ap";
// The band-pass X − allpass of the RBJ coefficients: H = (1 − a2)(1 − z^-2) / (1 + a1 z^-1 + a2 z^-2).
struct Rbj {
  double a1, a2;
  Rbj(double fc, double q) {
    const double w = 2.0 * std::numbers::pi * fc / kRate, alpha = std::sin(w) / (2.0 * q);
    a1 = -2.0 * std::cos(w) / (1.0 + alpha);
    a2 = (1.0 - alpha) / (1.0 + alpha);
  }
  std::complex<double> at(double hz) const {
    const std::complex<double> z1 = std::polar(1.0, -2.0 * std::numbers::pi * hz / kRate), z2 = z1 * z1;
    return (1.0 - a2) * (1.0 - z2) / (1.0 + a1 * z1 + a2 * z2);
  }
  std::complex<double> pole() const { return {-a1 / 2.0, std::sqrt(std::max(0.0, a2 - a1 * a1 / 4.0))}; }
};
// Whether `roots` holds `want` (to 1e-9).
bool holds(const std::vector<std::complex<double>>& roots, std::complex<double> want) {
  return std::any_of(roots.begin(), roots.end(), [&](std::complex<double> r) { return std::abs(r - want) < 1e-9; });
}
// `sign`: −1 for allpass − X (the same filter, inverted).
void checkBandpass(const MathScript& s, char cutoff, char q, double fc, double qv, double sign = 1.0) {
  CAPTURE(fc);
  CAPTURE(qv);
  const MathPlotSetup setup = mathPlotSetup(s);
  REQUIRE(setup.mode == MathPlotMode::Response);
  CHECK(setup.letter == static_cast<uint32_t>('X' - 'A'));  // the signal the filter filters
  const std::array<double, kMathLetters> v = letters({{cutoff, fc}, {q, qv}});
  const MathTransfer t = mathPlotTransfer(s, setup, v, kMathDefaultTolerance);
  REQUIRE(t.kind == MathZKind::Exact);
  CHECK(t.order == 2);
  const Rbj want(fc, qv);
  // The response: the analytic band-pass, magnitude and phase.
  const std::vector<double> hz = logGrid(64);
  std::vector<double> db(hz.size()), ph(hz.size());
  const MathResponse r = mathPlotResponse(t, kRate, hz, db, ph);
  CHECK(r.kind == MathResponseKind::Exact);
  for (size_t k = 0; k < hz.size(); ++k) {
    const std::complex<double> h = sign * want.at(hz[k]);
    CHECK(std::abs(t.at(std::polar(1.0, 2.0 * std::numbers::pi * hz[k] / kRate)) - h) < 1e-9 * std::max(1.0, std::abs(h)));
    CHECK(std::fabs(db[k] - 20.0 * std::log10(std::abs(h))) < 1e-6);
  }
  // Poles: the conjugate pair of 1 + a1 z^-1 + a2 z^-2; zeros: z = 1 and z = −1.
  MathZPlane z;
  REQUIRE(mathPlotRoots(t, z));
  REQUIRE(z.roots);
  CHECK_FALSE(z.unstable);
  REQUIRE(z.poles.size() == 2);
  REQUIRE(z.zeros.size() == 2);
  CHECK(holds(z.poles, want.pole()));
  CHECK(holds(z.poles, std::conj(want.pole())));
  CHECK(holds(z.zeros, {1.0, 0.0}));
  CHECK(holds(z.zeros, {-1.0, 0.0}));
}
}  // namespace

TEST_CASE("MX.17 a program's H(z): the band-pass program (a line that feeds back on itself; coefficient lines of sin / cos "
          "of the inputs) is Exact in X — the analytic RBJ band-pass's response, poles and zeros at two cutoff / Q "
          "settings; it follows the rate (sr)") {
  const MathScript s = program(kBandpassText);
  CHECK_FALSE(mathScriptFlatten(s).has_value());
  checkBandpass(s, 'A', 'Q', 1000.0, 2.0);
  checkBandpass(s, 'A', 'Q', 5000.0, 0.7);
  // At 96 kHz (an oversampled module) the same cutoff sits an octave lower on the circle.
  MathScript fast = s;
  for (MathScriptLine& l : fast.lines) l.expr.rate = 96000.0;
  const MathTransfer t = mathPlotTransfer(fast, mathPlotSetup(fast), letters({{'A', 2000.0}, {'Q', 2.0}}), kMathDefaultTolerance);
  REQUIRE(t.kind == MathZKind::Exact);
  const Rbj want(1000.0, 2.0);  // (2 kHz at 96 kHz is the angle of 1 kHz at 48 kHz)
  CHECK(std::abs(t.at(std::polar(1.0, 0.3)) - want.at(0.3 / (2.0 * std::numbers::pi) * kRate)) < 1e-9);
}

TEST_CASE("MX.17 a program's H(z): the hand-built nested circuit of bug 2026-12-08_20-51-34 (tests/app/fixtures/"
          "mx16_bandpass) prints as a program, so it has the same plot — the analytic band-pass at two settings") {
  const auto loaded = loadProject(std::string(PQ_TEST_DATA_DIR) + "/app/fixtures/mx16_bandpass");
  REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error().message));
  const std::optional<std::string> text = mathCircuitEquation(*loaded->project, DeviceId{7110});
  REQUIRE(text.has_value());
  const MathScript s = program(*text);
  REQUIRE(s.lines.size() == 6);
  // (its inputs: A the cutoff in Hz, B the Q, X the signal; the rate is the literal 48000 its user typed)
  CHECK(mathScriptOutputLine(*text) == "m5 - X");  // (its user wired allpass − X: the band-pass inverted)
  checkBandpass(s, 'A', 'B', 1000.0, 2.0, -1.0);
  checkBandpass(s, 'A', 'B', 5000.0, 0.7, -1.0);
}

TEST_CASE("MX.17 a program's H(z): lines that read each other delayed (the state-variable filter: a linear system over "
          "the lines) — H equals the reference's impulse response summed; a nonlinear line in the signal's path is "
          "small-signal; a signal that never reaches Out gives H = 0; a one-expression program is its expression's") {
  const MathScript svf = program("g = tan(3.141592653589793 * A / sr)\n"
                                 "k = 1 / Q\n"
                                 "d = 1 / (1 + g * (g + k))\n"
                                 "v3 = X - s2[-1]\n"
                                 "v1 = d * (s1[-1] + g * v3)\n"
                                 "v2 = s2[-1] + g * v1\n"
                                 "s1 = 2 * v1 - s1[-1]\n"
                                 "s2 = 2 * v2 - s2[-1]\n"
                                 "v1");
  const MathPlotSetup setup = mathPlotSetup(svf);
  REQUIRE(setup.mode == MathPlotMode::Response);
  CHECK(setup.letter == static_cast<uint32_t>('X' - 'A'));
  const std::array<double, kMathLetters> v = letters({{'A', 1500.0}, {'Q', 3.0}});
  const MathTransfer t = mathPlotTransfer(svf, setup, v, kMathDefaultTolerance);
  REQUIRE(t.kind == MathZKind::Exact);
  for (const double hz : {100.0, 1500.0, 4000.0, 15000.0}) {
    const std::complex<double> want = measured(svf, setup.letter, v, hz);
    CHECK(std::abs(t.at(std::polar(1.0, 2.0 * std::numbers::pi * hz / kRate)) - want) < 1e-7 * std::max(1.0, std::abs(want)));
  }
  MathZPlane z;
  REQUIRE(mathPlotRoots(t, z));
  CHECK_FALSE(z.unstable);
  CHECK(z.poles.size() == 2);  // (what the elimination multiplied in cancels: a second-order filter)
  // The band-pass program against its reference too (the same check, another way).
  const MathScript bp = program(kBandpassText);
  const std::array<double, kMathLetters> bv = letters({{'A', 800.0}, {'Q', 1.5}});
  const MathTransfer bt = mathPlotTransfer(bp, mathPlotSetup(bp), bv, kMathDefaultTolerance);
  for (const double hz : {200.0, 800.0, 6000.0}) {
    const std::complex<double> want = measured(bp, 'X' - 'A', bv, hz);
    CHECK(std::abs(bt.at(std::polar(1.0, 2.0 * std::numbers::pi * hz / kRate)) - want) < 1e-7 * std::max(1.0, std::abs(want)));
  }
  // Nonlinear in the signal's path: the small-signal H at rest (tanh's slope 1 at 0: the pole 0.5).
  const MathScript soft = program("g = tanh(X + 0.5 * g[-1])\ng * B");
  const MathTransfer st = mathPlotTransfer(soft, mathPlotSetup(soft), letters({{'B', 2.0}}), kMathDefaultTolerance);
  REQUIRE(st.kind == MathZKind::SmallSignal);
  MathZPlane sz;
  REQUIRE(mathPlotRoots(st, sz));
  REQUIRE(sz.poles.size() == 1);
  CHECK(std::abs(sz.poles[0] - std::complex<double>(0.5, 0.0)) < 1e-6);
  CHECK(st.gain == doctest::Approx(2.0).epsilon(1e-6));
  // The plotted letter never reaches Out: H = 0.
  const MathScript apart = program("g = 0.5 * g[-1] + B\nu = X[-1] * 0\ng + u * 0");
  const MathPlotSetup as = mathPlotSetup(apart);
  CHECK(as.letter == static_cast<uint32_t>('X' - 'A'));
  const MathTransfer at = mathPlotTransfer(apart, as, {}, kMathDefaultTolerance);
  CHECK(at.kind == MathZKind::Exact);
  CHECK(std::abs(at.at(std::polar(1.0, 0.7))) < 1e-12);
  // One expression: exactly its expression's transfer.
  const MathScript ff = program("g = A * 0.5\ng + 0.25 * y[-1]");
  const MathExpr flat = *mathScriptFlatten(ff);
  const MathTransfer a = mathPlotTransfer(ff, mathPlotSetup(ff), {}, kMathDefaultTolerance);
  const MathTransfer b = mathPlotTransfer(flat, mathPlotSetup(flat), {}, kMathDefaultTolerance);
  CHECK(std::abs(a.at(std::polar(1.0, 1.1)) - b.at(std::polar(1.0, 1.1))) < 1e-12);
}

// ---- MX.17b: what a program's transfer costs -------------------------------------------------------------------------
TEST_CASE("MX.17b a program's H(z): the linear case runs NO simulator (the coefficient lines are plain evaluations at the "
          "held inputs; the rest point is found only for the small-signal case); what an update costs (reported)") {
  const MathScript s = program(kBandpassText);
  const MathPlotSetup setup = mathPlotSetup(s);
  std::array<double, kMathLetters> v = letters({{'A', 1000.0}, {'Q', 2.0}});
  const MathTransfer t = mathPlotTransfer(s, setup, v, kMathDefaultTolerance);
  REQUIRE(t.kind == MathZKind::Exact);
  CHECK(t.settleSteps == 0);  // no simulation for a program linear in its signal
  // A coefficient line with a delay of a held input, and one that reads a line above: still plain evaluations.
  // (X is the signal: the first input read through a delay; Z is held)
  const MathScript held = program("c = Z[-3] * 0.5\nd = c + 0.25\ng = d * X[-1] + c * g[-1]\ng");
  REQUIRE(mathPlotSetup(held).letter == static_cast<uint32_t>('X' - 'A'));
  const MathTransfer ht = mathPlotTransfer(held, mathPlotSetup(held), letters({{'Z', 0.8}}), kMathDefaultTolerance);
  REQUIRE(ht.kind == MathZKind::Exact);
  CHECK(ht.settleSteps == 0);
  MathZPlane hz;
  REQUIRE(mathPlotRoots(ht, hz));
  REQUIRE(hz.poles.size() == 1);
  CHECK(std::abs(hz.poles[0] - std::complex<double>(0.4, 0.0)) < 1e-12);
  CHECK(ht.gain == doctest::Approx(0.65));
  // Nonlinear in the signal: the rest is needed — the simulator runs.
  const MathScript soft = program("g = tanh(X + 0.5 * g[-1])\ng * B");
  const MathTransfer st = mathPlotTransfer(soft, mathPlotSetup(soft), letters({{'B', 2.0}}), kMathDefaultTolerance);
  CHECK(st.kind == MathZKind::SmallSignal);
  CHECK(st.settleSteps > 0);
  // The cost of an update with the cutoff moving (the transfer, then its roots).
  constexpr int kRuns = 2000;
  double sink = 0.0;
  auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < kRuns; ++i) {
    v[0] = 500.0 + i;
    sink += mathPlotTransfer(s, setup, v, kMathDefaultTolerance).gain;
  }
  const double transferUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / kRuns;
  t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < kRuns; ++i) {
    MathZPlane z;
    (void)mathPlotRoots(t, z);
    sink += z.gain;
  }
  const double rootsUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / kRuns;
  const MathExpr biquad = parse("B * A + C * A[-1] + D * A[-2] - F * y[-1] - G * y[-2]");
  const MathPlotSetup bs = mathPlotSetup(biquad);
  const std::array<double, kMathLetters> bv = letters({{'B', 0.2}, {'C', 0.3}, {'D', 0.2}, {'F', -1.6}, {'G', 0.81}});
  t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < kRuns; ++i) sink += mathPlotTransfer(biquad, bs, bv, kMathDefaultTolerance).gain;
  const double biquadUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / kRuns;
  MESSAGE("band-pass program: transfer " << transferUs << " us, roots " << rootsUs << " us; a one-line biquad's transfer " << biquadUs
                                         << " us (" << sink * 0.0 << ")");
}


// ---- MX.20 (bug 2026-12-09_09-27-16): the operating point of a circuit non-linear in its feedback --------------------
TEST_CASE("MX.20 z-plane: A + y[-1] * B * y[-1] (the user's) is linearised at the rest it reaches with A held at its "
          "LEVEL — the pole 2 B y* moves with B and with the level (it sat at y* = 0, H = 1, whatever B); at level 0 the "
          "loop has no slope; past 4 B A = 1 no rest: Runaway, the pole on the unit circle; the Response the same H") {
  const MathExpr e = parse("A + y[-1] * B * y[-1]");
  const MathPlotSetup s = mathPlotSetup(e);
  REQUIRE(s.mode == MathPlotMode::Response);
  REQUIRE(s.letter == 0u);
  const std::vector<double> hz = logGrid(16);
  std::vector<double> db(hz.size());
  std::vector<double> seen;
  for (const double b : {0.3, 0.59, 0.8})
    for (const double a : {0.05, 0.2}) {
      CAPTURE(b);
      CAPTURE(a);
      const std::array<double, kMathLetters> v = letters({{'A', a}, {'B', b}});
      const MathTransfer t = mathPlotTransfer(e, s, v, kMathDefaultTolerance);
      REQUIRE(t.kind == MathZKind::SmallSignal);
      const double y = (1.0 - std::sqrt(1.0 - 4.0 * b * a)) / (2.0 * b);  // the stable rest of y = a + b y²
      CHECK(t.level == a);
      CHECK(t.restY == doctest::Approx(y).epsilon(1e-10));
      const MathZPlane z = mathPlotZPlane(e, s, v, kMathDefaultTolerance);
      sameRoots(z.poles, {Cx(2.0 * b * y, 0.0)}, 1e-8, "2 B y*");  // the analytic Jacobian
      CHECK_FALSE(z.unstable);
      seen.push_back(z.poles.at(0).real());
      // The Response: the same linearisation (one pole at 2 B y*, gain 1).
      REQUIRE(mathPlotResponse(e, s, v, kMathDefaultTolerance, kRate, hz, db).kind == MathResponseKind::Local);
      for (size_t k = 0; k < hz.size(); ++k) CHECK(std::fabs(db[k] - analyticDb(hz[k], 1, 0, 0, -2.0 * b * y, 0)) < 1e-6);
    }
  std::sort(seen.begin(), seen.end());
  CHECK(std::adjacent_find(seen.begin(), seen.end(), [](double x, double y) { return std::fabs(x - y) < 1e-6; }) == seen.end());
  {
    // Level 0 (A silent): the rest is y* = 0, where B · y² has no slope — H = 1, no pole, whatever B (honest: the face
    // names the point, so a flat plot reads as "no loop gain here", not as broken).
    const MathTransfer t = mathPlotTransfer(e, s, letters({{'B', 0.59}}), kMathDefaultTolerance);
    CHECK(t.kind == MathZKind::SmallSignal);
    CHECK(t.restY == 0.0);
    CHECK(t.den.size() == 1);
  }
  {
    // 4 B A > 1: y = A + B y² has no fixed point — the loop runs away at this level. Linearised where it comes closest
    // (y = 1 / (2 B), where the slope 2 B y is 1): the pole at z = 1.
    const std::array<double, kMathLetters> v = letters({{'A', 0.5}, {'B', 0.59}});
    const MathTransfer t = mathPlotTransfer(e, s, v, kMathDefaultTolerance);
    REQUIRE(t.kind == MathZKind::Runaway);
    CHECK(t.restY == doctest::Approx(1.0 / (2.0 * 0.59)).epsilon(1e-5));
    const MathZPlane z = mathPlotZPlane(e, s, v, kMathDefaultTolerance);
    REQUIRE(z.roots);
    sameRoots(z.poles, {Cx(1.0, 0.0)}, 1e-5, "runaway pole");
    CHECK(z.unstable);
    CHECK(mathPlotResponse(e, s, v, kMathDefaultTolerance, kRate, hz, db).kind == MathResponseKind::Runaway);
  }
}

TEST_CASE("MX.20 z-plane: linear circuits do not depend on the level (exact, no simulation); a program non-linear in its "
          "signal settles with x at its level; one that never stands still is Runaway at its last state") {
  // A biquad of A: the same H at level 0 and 0.7, exact.
  const MathExpr bq = parse("0.2 * A + 0.3 * A[-1] + 0.2 * A[-2] + 1.6 * y[-1] - 0.81 * y[-2]");
  const MathPlotSetup bs = mathPlotSetup(bq);
  const MathTransfer t0 = mathPlotTransfer(bq, bs, {}, kMathDefaultTolerance);
  const MathTransfer t1 = mathPlotTransfer(bq, bs, letters({{'A', 0.7}}), kMathDefaultTolerance);
  REQUIRE(t0.kind == MathZKind::Exact);
  REQUIRE(t1.kind == MathZKind::Exact);
  CHECK(std::abs(t0.at(std::polar(1.0, 0.7)) - t1.at(std::polar(1.0, 0.7))) < 1e-12);
  // The band-pass program at a signal level: exact, the coefficient lines plain evaluations (MX.17b: no simulator).
  const MathScript bp = program(kBandpassText);
  const MathPlotSetup ps = mathPlotSetup(bp);
  std::array<double, kMathLetters> v = letters({{'A', 1000.0}, {'Q', 2.0}});
  v[ps.letter] = 0.5;
  const MathTransfer pt = mathPlotTransfer(bp, ps, v, kMathDefaultTolerance);
  CHECK(pt.kind == MathZKind::Exact);
  CHECK(pt.settleSteps == 0);
  // A program's line non-linear in X, X at 0.3: g* = tanh(0.3 + 0.5 g*), the pole 0.5 (1 − g*²).
  const MathScript soft = program("g = tanh(X + 0.5 * g[-1])\ng * B");
  const MathPlotSetup ss = mathPlotSetup(soft);
  std::array<double, kMathLetters> sv = letters({{'B', 2.0}});
  sv[ss.letter] = 0.3;
  const MathTransfer st = mathPlotTransfer(soft, ss, sv, kMathDefaultTolerance);
  REQUIRE(st.kind == MathZKind::SmallSignal);
  double g = 0.0;
  for (int i = 0; i < 4000; ++i) g = std::tanh(0.3 + 0.5 * g);
  MathZPlane sz;
  REQUIRE(mathPlotRoots(st, sz));
  sameRoots(sz.poles, {Cx(0.5 * (1.0 - g * g), 0.0)}, 1e-8, "program pole at the level");
  // A 2-cycle (tanh(X + 0.1 − 2 g[-1]): its rest is unstable, the run never stands still): Runaway, linearised at the
  // run's last state — unstable by what it is (no rest at this level), whatever that state's one pole is.
  const MathScript cyc = program("g = tanh(X + 0.1 - 2 * g[-1])\ng * B");
  const MathPlotSetup cs = mathPlotSetup(cyc);
  const MathTransfer ct = mathPlotTransfer(cyc, cs, letters({{'B', 1.0}}), kMathDefaultTolerance);
  REQUIRE(ct.kind == MathZKind::Runaway);
  MathZPlane cz;
  REQUIRE(mathPlotRoots(ct, cz));
  REQUIRE(cz.poles.size() == 1);
  CHECK(cz.unstable);
}

// ---- MX.22: the impulse response -----------------------------------------------------------------------------------------
namespace {
MathImpulse impulseOf(const MathExpr& e, const std::array<double, kMathLetters>& v, MathTransfer* tOut = nullptr) {
  const MathPlotSetup s = mathPlotSetup(e);
  REQUIRE(s.mode == MathPlotMode::Response);
  const MathTransfer t = mathPlotTransfer(e, s, v, kMathDefaultTolerance);
  if (tOut != nullptr) *tOut = t;
  MathImpulse m;
  mathPlotImpulse(e, s, v, kMathDefaultTolerance, t, m);
  return m;
}
}  // namespace

TEST_CASE("MX.22 impulse: exact from H — a one-pole A + y[-1] * B is B^n, a biquad its analytic r^n sin((n+1)θ) / sin θ "
          "sum, a comb 0.5^k every 100 samples; the length ends after −60 dB; no simulation for a linear circuit") {
  for (const double b : {0.7, -0.5, 0.95}) {
    CAPTURE(b);
    const MathImpulse m = impulseOf(parse("A + y[-1] * B"), letters({{'B', b}}));
    REQUIRE(m.kind == MathImpulseKind::Exact);
    CHECK(m.decayed);
    CHECK(m.steps == 0);
    REQUIRE(m.h.size() >= 16);
    for (size_t n = 0; n < m.h.size(); ++n) CHECK(m.h[n] == doctest::Approx(std::pow(b, static_cast<double>(n))).epsilon(1e-12));
    // The length: past the last sample above −60 dB (|b|^n ≥ 1e-3), by 10 % (≥ 4), at least 16.
    const size_t last = static_cast<size_t>(std::floor(std::log(1e-3) / std::log(std::fabs(b)))) + 1;
    CHECK(m.h.size() == std::max<size_t>(16, last + std::max<size_t>(4, last / 10)));
  }
  {  // The biquad: poles 0.9 e^{±jθ}, cos θ = 1.6 / 1.8; g[n] = r^n sin((n+1)θ) / sin θ, h = 0.2 g[n] + 0.3 g[n−1] + 0.2 g[n−2].
    const MathImpulse m = impulseOf(parse("0.2 * A + 0.3 * A[-1] + 0.2 * A[-2] + 1.6 * y[-1] - 0.81 * y[-2]"), {});
    REQUIRE(m.kind == MathImpulseKind::Exact);
    CHECK(m.decayed);
    const double r = 0.9, th = std::acos(1.6 / 1.8);
    auto g = [&](long n) { return n < 0 ? 0.0 : std::pow(r, static_cast<double>(n)) * std::sin((n + 1) * th) / std::sin(th); };
    REQUIRE(m.h.size() > 60);  // (0.9^n · 2.2 under 1e-3 of the peak: ~ 80 samples)
    double peak = 0.0;
    for (size_t n = 0; n < m.h.size(); ++n) {
      const long k = static_cast<long>(n);
      const double want = 0.2 * g(k) + 0.3 * g(k - 1) + 0.2 * g(k - 2);
      CHECK(std::fabs(m.h[n] - want) < 1e-12);
      peak = std::max(peak, std::fabs(want));
    }
    // It ends where it has died away: the last 10 % under −60 dB of the peak, the samples before it not all.
    CHECK(std::fabs(m.h.back()) < 1e-3 * peak);
  }
  {  // The comb A + 0.5 * y[-100]: 0.5^k at 100 k, 0 between; −60 dB at k = 10, so 1000 + samples.
    const MathImpulse m = impulseOf(parse("A + 0.5 * y[-100]"), {});
    REQUIRE(m.kind == MathImpulseKind::Exact);
    CHECK(m.decayed);
    REQUIRE(m.h.size() > 900);
    for (size_t n = 0; n < m.h.size(); ++n) CHECK(m.h[n] == (n % 100 == 0 ? std::pow(0.5, static_cast<double>(n / 100)) : 0.0));
    CHECK(m.h.size() == 901 + 90);  // (the last above −60 dB: 0.5^9 at 900 — 0.5^10 < 1e-3 —, then 10 % more)
  }
  {  // A pure delay: one sample at 1000.
    const MathImpulse m = impulseOf(parse("A[-1000]"), {});
    REQUIRE(m.kind == MathImpulseKind::Exact);
    REQUIRE(m.h.size() > 1000);
    CHECK(m.h[1000] == 1.0);
    CHECK(std::count(m.h.begin(), m.h.end(), 0.0) == static_cast<long>(m.h.size()) - 1);
  }
  {  // Unstable: no h. A pole 0.99999: not died away within the cap — the first kMathImpulseCap samples, exact.
    CHECK(impulseOf(parse("A + y[-1] * B"), letters({{'B', 1.1}})).kind == MathImpulseKind::Unstable);
    CHECK(impulseOf(parse("A + y[-1]"), {}).kind == MathImpulseKind::Unstable);
    const MathImpulse slow = impulseOf(parse("A + y[-1] * B"), letters({{'B', 0.99999}}));
    REQUIRE(slow.kind == MathImpulseKind::Exact);
    CHECK_FALSE(slow.decayed);
    CHECK(slow.h.size() == kMathImpulseCap);
  }
}

TEST_CASE("BR.AA impulse (ticket 2026-12-10_16-44-20): X + y[-1] * B plots X (the signal, as a program's setup) — an exact "
          "one-pole B^n whatever X's live value; with no X the first letter as before") {
  const MathExpr e = parse("X + y[-1] * B");
  const MathPlotSetup s = mathPlotSetup(e);
  CHECK(s.mode == MathPlotMode::Response);
  CHECK(s.letter == static_cast<uint32_t>('X' - 'A'));
  std::vector<double> first;
  for (const double x : {0.3, -0.3, 0.0, -0.06}) {  // X's value (a live sample's sign) does not reach h
    CAPTURE(x);
    const MathImpulse m = impulseOf(e, letters({{'B', 0.47}, {'X', x}}));
    REQUIRE(m.kind == MathImpulseKind::Exact);
    for (size_t n = 0; n < m.h.size(); ++n) CHECK(m.h[n] == doctest::Approx(std::pow(0.47, static_cast<double>(n))).epsilon(1e-12));
    if (first.empty()) first = m.h;
    CHECK(m.h == first);
  }
  CHECK(mathPlotSetup(parse("B + y[-1] * C")).letter == 1u);  // (no X, no A: the first letter, B)
  CHECK(mathPlotSetup(parse("A + y[-1] * B")).letter == 0u);  // (no X: A)
  CHECK(mathPlotSetup(parse("A + y[-1] * X")).letter == static_cast<uint32_t>('X' - 'A'));  // (X by convention, as a program)
}

TEST_CASE("MX.22 impulse (ticket 2026-12-09_17-18-09): tanh(A) + y[-1] * B — current main linearises it at the operating "
          "point (MX.20: small-signal, not \"no single curve\"); its impulse response RUN on the circuit at A's level is "
          "tanh'(level) · B^n, labelled with the point") {
  const MathExpr e = parse("tanh(A) + y[-1] * B");
  for (const double level : {0.0, 0.5}) {
    CAPTURE(level);
    MathTransfer t;
    const MathImpulse m = impulseOf(e, letters({{'A', level}, {'B', 0.93}}), &t);
    // What the Response / z-plane show today: the local H = tanh'(level) / (1 − 0.93 z^-1).
    REQUIRE(t.kind == MathZKind::SmallSignal);
    REQUIRE(t.den.size() == 2);
    CHECK(t.den[1].c == doctest::Approx(-0.93));
    std::vector<double> db(1);
    CHECK(mathPlotResponse(t, kRate, std::vector<double>{20.0}, db).kind == MathResponseKind::Local);
    // The impulse: simulated (steps > 0), at that point.
    REQUIRE(m.kind == MathImpulseKind::Local);
    CHECK(m.steps > 0);
    CHECK(m.decayed);
    CHECK(m.level == level);
    const double slope = 1.0 - std::tanh(level) * std::tanh(level);
    CHECK(m.restY == doctest::Approx(std::tanh(level) / (1.0 - 0.93)).epsilon(1e-9));
    REQUIRE(m.h.size() > 90);  // (0.93^n under 1e-3: 96 samples)
    for (size_t n = 0; n < m.h.size(); ++n)
      CHECK(std::fabs(m.h[n] - slope * std::pow(0.93, static_cast<double>(n))) < 1e-6);
  }
}

TEST_CASE("MX.22 impulse: non-linear circuits run on the circuit — tanh in the loop matches its local H's impulse "
          "response; a step at the point is Nonlinear; an unstable rest is Unstable; no rest is Runaway; a program "
          "settles with X at its level") {
  {  // tanh(A + 0.9 y[-1]) at A = 0.3: the run's h is the local H's (to the kick's second order).
    MathTransfer t;
    const MathImpulse m = impulseOf(parse("tanh(A + 0.9 * y[-1])"), letters({{'A', 0.3}}), &t);
    REQUIRE(t.kind == MathZKind::SmallSignal);
    REQUIRE(m.kind == MathImpulseKind::Local);
    MathTransfer lin = t;
    lin.kind = MathZKind::Exact;  // (its H as if exact: the reference)
    MathImpulse want;
    mathPlotImpulse(lin, want);
    REQUIRE(want.kind == MathImpulseKind::Exact);
    REQUIRE(m.h.size() >= 16);
    CHECK(std::abs(static_cast<long>(m.h.size()) - static_cast<long>(want.h.size())) <= 1);  // (the same cut, to a sample)
    for (size_t n = 0; n < std::min(m.h.size(), want.h.size()); ++n) CHECK(std::fabs(m.h[n] - want.h[n]) < 1e-6);
    CHECK(m.restY == doctest::Approx(t.restY).epsilon(1e-9));
  }
  // A step at the operating point: no small-signal response.
  CHECK(impulseOf(parse("(A > 0) + 0.5 * y[-1]"), {}).kind == MathImpulseKind::Nonlinear);
  // The run stands on an unstable rest exactly (tanh(1.5 y) at y = 0): its poles say so.
  CHECK(impulseOf(parse("tanh(A + 1.5 * y[-1])"), {}).kind == MathImpulseKind::Unstable);
  // A + B y[-1]² with 4 B A > 1: no rest at this level.
  CHECK(impulseOf(parse("A + y[-1] * B * y[-1]"), letters({{'A', 0.5}, {'B', 1.0}})).kind == MathImpulseKind::Runaway);
  // ... and with a rest (A 0.2, B 0.5: y* = (1 − √(1 − 4 B A)) / (2 B), the pole 2 B y*): B y*-scaled geometric.
  {
    const MathImpulse m = impulseOf(parse("A + y[-1] * B * y[-1]"), letters({{'A', 0.2}, {'B', 0.5}}));
    REQUIRE(m.kind == MathImpulseKind::Local);
    const double ys = (1.0 - std::sqrt(1.0 - 4.0 * 0.5 * 0.2)) / (2.0 * 0.5), p = 2.0 * 0.5 * ys;
    CHECK(m.restY == doctest::Approx(ys).epsilon(1e-9));
    for (size_t n = 0; n < m.h.size(); ++n) CHECK(std::fabs(m.h[n] - std::pow(p, static_cast<double>(n))) < 1e-6);
  }
  {  // A program non-linear in X, X at 0.3: h = B (1 − g*²) · (0.5 (1 − g*²))^n.
    const MathScript soft = program("g = tanh(X + 0.5 * g[-1])\ng * B");
    const MathPlotSetup ss = mathPlotSetup(soft);
    std::array<double, kMathLetters> sv = letters({{'B', 2.0}});
    sv[ss.letter] = 0.3;
    const MathTransfer st = mathPlotTransfer(soft, ss, sv, kMathDefaultTolerance);
    MathImpulse m;
    mathPlotImpulse(soft, ss, sv, kMathDefaultTolerance, st, m);
    REQUIRE(m.kind == MathImpulseKind::Local);
    double g = 0.0;
    for (int i = 0; i < 4000; ++i) g = std::tanh(0.3 + 0.5 * g);
    const double s = 1.0 - g * g;
    REQUIRE(m.h.size() >= 16);
    for (size_t n = 0; n < m.h.size(); ++n) CHECK(std::fabs(m.h[n] - 2.0 * s * std::pow(0.5 * s, static_cast<double>(n))) < 1e-6);
    // The 2-cycle program: never settles — Runaway.
    const MathScript cyc = program("g = tanh(X + 0.1 - 2 * g[-1])\ng * B");
    const MathPlotSetup cs = mathPlotSetup(cyc);
    const std::array<double, kMathLetters> cv = letters({{'B', 1.0}});
    MathImpulse cm;
    mathPlotImpulse(cyc, cs, cv, kMathDefaultTolerance, mathPlotTransfer(cyc, cs, cv, kMathDefaultTolerance), cm);
    CHECK(cm.kind == MathImpulseKind::Runaway);
  }
  {  // The band-pass program (linear in X): from H, and equal to the program's own run to a unit impulse.
    const MathScript bp = program(kBandpassText);
    const MathPlotSetup ps = mathPlotSetup(bp);
    const std::array<double, kMathLetters> v = letters({{'A', 1000.0}, {'Q', 2.0}});
    MathImpulse m;
    mathPlotImpulse(bp, ps, v, kMathDefaultTolerance, mathPlotTransfer(bp, ps, v, kMathDefaultTolerance), m);
    REQUIRE(m.kind == MathImpulseKind::Exact);
    CHECK(m.steps == 0);
    MathScriptSimulator sim(bp);
    std::array<double, kMathLetters> x = v;
    for (size_t n = 0; n < m.h.size(); ++n) {
      x[ps.letter] = n == 0 ? 1.0 : 0.0;
      CHECK(std::fabs(m.h[n] - sim.step(x, kMathDefaultTolerance)) < 1e-9);
    }
  }
}

TEST_CASE("MX.22 impulse: what it costs (reported, not asserted: wall clock)") {
  auto time = [](const char* what, const MathExpr& e, const std::array<double, kMathLetters>& v) {
    const auto t0 = std::chrono::steady_clock::now();
    const MathImpulse m = impulseOf(e, v);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    MESSAGE(std::string(what) << ": " << m.h.size() << " samples, " << m.steps << " simulator steps, " << ms << " ms");
  };
  time("one-pole 0.999 (exact)", parse("A + y[-1] * B"), letters({{'B', 0.999}}));
  time("biquad (exact)", parse("0.2 * A + 0.3 * A[-1] + 0.2 * A[-2] + 1.6 * y[-1] - 0.81 * y[-2]"), {});
  time("tanh(A) + y[-1] * B, B 0.93 (run)", parse("tanh(A) + y[-1] * B"), letters({{'A', 0.5}, {'B', 0.93}}));
  time("0.5 * tanh(A) + 0.999 * y[-1] (run, slow settle and decay)", parse("0.5 * tanh(A) + 0.999 * y[-1]"), letters({{'A', 0.1}}));
}
