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
