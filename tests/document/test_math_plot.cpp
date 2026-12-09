// MX.12 (docs/plans/MX.md "MX.12"; pq/document/math_plot.h): the curve the Math face plots for its equation.
//   - SETUP: the plotted letter (A, else the first); static unless a delay holds x or y appears; the settling run.
//   - STATIC: a line, a gate (its step two points at one x, at the threshold), clip (continuous: no step points), a
//     held letter under a delay reads its held value.
//   - RESPONSE: a typed one-pole and a biquad difference equation vs their analytic |H| (0.01 dB); a pure delay is 0 dB;
//     the held offset is not part of H; tanh in the loop, a gate of x's past → Nonlinear; A + y[-1] → Unstable.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <numbers>
#include <string_view>
#include <vector>

#include "pq/document/math_expr.h"
#include "pq/document/math_plot.h"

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
    CHECK(r.length > 100);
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
    CHECK(r.length == 4);
    for (const double d : db) CHECK(std::fabs(d) < 1e-9);
  }
  {
    // A comb with z^-n: 1 + 0.5 z^-2 → |1 + 0.5 e^{-2jw}|.
    const MathResponse r = response("A + 0.5 * A * z^-2", {}, db, hz);
    REQUIRE(r.kind == MathResponseKind::Exact);
    for (size_t k = 0; k < hz.size(); ++k) CHECK(std::fabs(db[k] - analyticDb(hz[k], 1, 0, 0.5, 0, 0)) < 1e-6);
  }
}

TEST_CASE("MX.12 response: nonlinear with memory → no curve; a pole on or outside the unit circle → Unstable") {
  const std::vector<double> hz = logGrid(16);
  std::vector<double> db;
  CHECK(response("tanh(A + 0.5 * y[-1])", {}, db, hz).kind == MathResponseKind::Nonlinear);
  CHECK(response("A * A[-1]", {}, db, hz).kind == MathResponseKind::Nonlinear);
  CHECK(response("(A > 0) + 0.5 * y[-1]", {}, db, hz).kind == MathResponseKind::Nonlinear);
  CHECK(response("softclip(A + 0.9 * y[-1])", {}, db, hz).kind == MathResponseKind::Nonlinear);
  // A gain on A that a HELD comparison gives is linear in A.
  CHECK(response("A * (B > 0.5) + 0.5 * y[-1]", letters({{'B', 1.0}}), db, hz).kind == MathResponseKind::Exact);
  CHECK(response("A + y[-1]", {}, db, hz).kind == MathResponseKind::Unstable);
  CHECK(response("A + 1.01 * y[-1]", {}, db, hz).kind == MathResponseKind::Unstable);
  CHECK(response("A - y[-2]", {}, db, hz).kind == MathResponseKind::Unstable);  // (poles at ±j: rings forever)
  // A stable but very slow pole (|p| = 0.99999: ~1.6 M samples to −140 dB) does not settle within the cap.
  CHECK(response("A + 0.99999 * y[-1]", {}, db, hz).kind == MathResponseKind::Unsettled);
}

TEST_CASE("MX.12 response: what a curve costs (reported, not asserted: wall clock)") {
  const std::vector<double> hz = logGrid(160);
  std::vector<double> db;
  auto timed = [&](std::string_view eq, const std::array<double, kMathLetters>& v) {
    const auto t0 = std::chrono::steady_clock::now();
    const MathResponse r = response(eq, v, db, hz);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    MESSAGE(eq << ": " << ms << " ms, " << r.length << " samples, kind " << static_cast<int>(r.kind));
  };
  timed("A * B + y[-1] * (1 - B)", letters({{'B', 0.01}}));
  timed("B * A + C * A[-1] + D * A[-2] - F * y[-1] - G * y[-2]", letters({{'B', 0.1}, {'C', 0.2}, {'D', 0.1}, {'F', -1.2}, {'G', 0.5}}));
  timed("A + 0.99999 * y[-1]", {});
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

// H(z) from the result's num / den.
Cx evalH(const MathZPlane& z, Cx at) {
  Cx n(0.0, 0.0), d(0.0, 0.0);
  for (const double c : z.num) n = n * at + c;
  for (const double c : z.den) d = d * at + c;
  return n / d;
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

TEST_CASE("MX.14 z-plane: the simulator's state round-trips (every ring slot, oldest first)") {
  MathExprSimulator sim(parse("A[-2] + 0.5 * y[-1]"));
  REQUIRE(sim.stateSize() == 3);
  std::array<double, kMathLetters> v{};
  for (int n = 0; n < 5; ++n) {
    v[0] = n + 1.0;
    (void)sim.step(v, kMathDefaultTolerance);
  }
  std::vector<double> s(3), t(3);
  sim.state(s);
  CHECK(s[1] == 4.0);  // (A's ring after y's: A[n−2] = 4, A[n−1] = 5 — oldest first)
  CHECK(s[2] == 5.0);
  MathExprSimulator copy = sim;
  MathExprSimulator other(parse("A[-2] + 0.5 * y[-1]"));
  other.setState(s);
  other.state(t);
  CHECK(t == s);
  v[0] = 0.25;
  CHECK(other.step(v, kMathDefaultTolerance) == copy.step(v, kMathDefaultTolerance));
  CHECK(other.step(v, kMathDefaultTolerance) == copy.step(v, kMathDefaultTolerance));
}

TEST_CASE("MX.14 z-plane: a one-pole and a biquad difference equation — poles and zeros vs analytic to 1e-9, exact, the "
          "realisation minimal") {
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
    CHECK(z.states == 6);  // A[-1] 1, A[-2] 2, y[-1] 1, y[-2] 2 …
    CHECK(z.order == 2);   // … minimal: 2
    const double pim = std::sqrt(0.25 - 0.0625), zim = std::sqrt(0.16 - 0.09) / 0.4;
    sameRoots(z.poles, {Cx(0.25, pim), Cx(0.25, -pim)}, 1e-9, "biquad poles");
    sameRoots(z.zeros, {Cx(-0.75, zim), Cx(-0.75, -zim)}, 1e-9, "biquad zeros");
    // H on the unit circle = the difference equation's analytic response.
    for (const double f : {50.0, 1000.0, 9000.0}) {
      const double w = 2.0 * std::numbers::pi * f / kRate;
      CHECK(20.0 * std::log10(std::abs(evalH(z, std::polar(1.0, w)))) ==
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

TEST_CASE("MX.14 z-plane: tanh in the loop — the small-signal pole at rest; a loop that never rests; over 32 states") {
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
  CHECK(zplane("tanh(A + B - 2 * y[-1])", letters({{'B', 0.1}})).kind == MathZKind::NoRest);  // (a 2-cycle)
  CHECK(zplane("A[-16] + 0.5 * y[-16] + A[-1]").kind == MathZKind::TooLarge);  // (33 ring slots)
  CHECK(zplane("A[-16] + 0.5 * y[-16]").kind == MathZKind::Exact);
}

TEST_CASE("MX.14 z-plane: redundant ring slots add no pole–zero pair (a duplicated delay, a held letter's past, a "
          "nonlinearity only of a held letter, a ring read times 0)") {
  {
    const MathZPlane z = zplane("A[-1] + A[-1]");  // 2 / z
    CHECK(z.states == 2);
    CHECK(z.order == 1);
    sameRoots(z.poles, {Cx(0.0, 0.0)}, 1e-12, "duplicated delay");
    CHECK(z.zeros.empty());
    CHECK(z.gain == doctest::Approx(2.0));
  }
  {
    // C's ring: x (A, the lowest delayed letter) never reaches it. H = z^-1 / (1 - 0.5 z^-1) = 1 / (z - 0.5).
    const MathZPlane z = zplane("A[-1] + C[-3] + 0.5 * y[-1]", letters({{'C', 0.7}}));
    CHECK(z.states == 5);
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

TEST_CASE("MX.14 z-plane: what it costs at order 32 (reported, not asserted: wall clock)") {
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
  timed("tanh(A + B - 2 * y[-1]) + 0 * A[-15] + 0 * A[-16]", letters({{'B', 0.1}}));  // (no rest: the whole search)
}
