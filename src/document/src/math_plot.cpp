// MX.12: the Math face's plot of its equation (pq/document/math_plot.h).

#include "pq/document/math_plot.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <complex>
#include <limits>
#include <numbers>

namespace pq::doc {

namespace {

constexpr double kDecay = 1e-7;        // −140 dB of the peak: the impulse response has ended
constexpr uint32_t kSettledRun = 256;  // … over this many samples in a row
constexpr uint32_t kGrowthBlock = 4096;  // a block's peak not below the previous one's, twice: it does not decay
constexpr uint32_t kCheck = 512;       // the linearity check's window
constexpr uint32_t kBurst = 32;        // its pseudo-random burst
constexpr double kScaled = -3.7;       // its scaled impulse
constexpr double kLinearTol = 1e-7;    // relative
constexpr int kBisect = 40;            // a step's bisection (2^-40 of a grid cell)
constexpr uint32_t kMaxSteps = 64;     // steps refined at most

// Steps `sim` `n` times with x held at `x` (the other letters at `v`); the last output.
double run(MathExprSimulator& sim, std::array<double, kMathLetters> v, uint32_t letter, double x, double tol, uint32_t n) {
  v[letter] = x;
  double y = 0.0;
  for (uint32_t i = 0; i < n; ++i) y = sim.step(v, tol);
  return y;
}

}  // namespace

MathPlotSetup mathPlotSetup(const MathExpr& e) {
  MathPlotSetup s;
  if (e.root < 0 || e.variables == 0) return s;
  s.letter = e.uses(0) ? 0u : static_cast<uint32_t>(std::countr_zero(e.variables));
  // Operands come before their users (parse order): one forward pass. reads: the subtree reads x or y; memory: a delay
  // holds such a subtree somewhere under the node; depth: the longest chain of delays below it.
  const size_t n = static_cast<size_t>(e.root) + 1;
  std::vector<char> reads(n, 0), memory(n, 0);
  std::vector<uint32_t> depth(n, 0);
  for (size_t i = 0; i < n; ++i) {
    const MathNode& m = e.nodes[i];
    reads[i] = (m.op == MathOp::Variable && m.letter == s.letter) || m.op == MathOp::Output ? 1 : 0;
    for (const int32_t a : m.args) {
      const size_t k = static_cast<size_t>(a);
      reads[i] = static_cast<char>(reads[i] | reads[k]);
      memory[i] = static_cast<char>(memory[i] | memory[k]);
      depth[i] = std::max(depth[i], depth[k]);
    }
    if (m.op == MathOp::Delay) {
      memory[i] = static_cast<char>(memory[i] | reads[i]);
      depth[i] += static_cast<uint32_t>(m.number);
    }
  }
  s.settle = depth[n - 1];
  s.mode = memory[n - 1] != 0 || e.feedback ? MathPlotMode::Response : MathPlotMode::Static;
  return s;
}

void mathPlotStatic(const MathExpr& e, const MathPlotSetup& s, const std::array<double, kMathLetters>& values, double tolerance,
                    uint32_t points, std::vector<MathPlotPoint>& out) {
  out.clear();
  if (s.mode != MathPlotMode::Static) return;
  points = std::max<uint32_t>(points, 2);
  MathExprSimulator sim(e);
  // (Out once every held delay has its held value: settle + 1 steps from a reset.)
  auto f = [&](double x) {
    sim.reset();
    return run(sim, values, s.letter, x, tolerance, s.settle + 1);
  };
  std::vector<MathPlotPoint> grid(points);
  double lo = std::numeric_limits<double>::infinity(), hi = -lo;
  for (uint32_t k = 0; k < points; ++k) {
    const double x = -1.0 + 2.0 * static_cast<double>(k) / (points - 1);
    grid[k] = {x, f(x)};
    if (std::isfinite(grid[k].y)) lo = std::min(lo, grid[k].y), hi = std::max(hi, grid[k].y);
  }
  // A cell whose rise is a large share of the curve's span may hold a step: bisect it (keeping the half with the larger
  // rise); a rise that does not shrink with the cell is a step — two points at its x. A steep but continuous stretch
  // shrinks away and adds nothing.
  const double span = hi > lo ? hi - lo : 0.0;
  uint32_t steps = 0;
  out.reserve(points + 8);
  for (uint32_t k = 0; k < points; ++k) {
    out.push_back(grid[k]);
    if (k + 1 == points || span <= 0.0 || steps >= kMaxSteps) continue;
    MathPlotPoint a = grid[k], b = grid[k + 1];
    const double rise = std::fabs(b.y - a.y);
    if (!(rise > 0.05 * span)) continue;
    for (int i = 0; i < kBisect; ++i) {
      const MathPlotPoint m{0.5 * (a.x + b.x), f(0.5 * (a.x + b.x))};
      if (std::fabs(m.y - a.y) >= std::fabs(b.y - m.y)) b = m;
      else a = m;
    }
    if (std::fabs(b.y - a.y) > 0.5 * rise) {
      const double x = 0.5 * (a.x + b.x);
      out.push_back({x, a.y});
      out.push_back({x, b.y});
      ++steps;
    }
  }
}

MathResponse mathPlotResponse(const MathExpr& e, const MathPlotSetup& s, const std::array<double, kMathLetters>& values,
                              double tolerance, double sampleRate, std::span<const double> hz, std::span<double> db) {
  MathResponse r;
  if (s.mode != MathPlotMode::Response || sampleRate <= 0.0) {
    r.kind = MathResponseKind::Nonlinear;
    return r;
  }
  std::array<double, kMathLetters> v = values;
  v[s.letter] = 0.0;
  // The settled state with x = 0 (every held delay holding its value), forked: the run with x = 0 (y0) and with an
  // impulse (y1); h = y1 − y0.
  MathExprSimulator base(e);
  (void)run(base, v, s.letter, 0.0, tolerance, s.settle);
  MathExprSimulator s0 = base, s1 = base;
  std::vector<double> h, y0;
  h.reserve(4096);
  y0.reserve(4096);
  double peak = 0.0, blockPeak = 0.0, lastBlock = -1.0;
  uint32_t quiet = 0, held = 0;
  std::array<double, kMathLetters> v1 = v;
  auto stepOnce = [&](uint32_t n) {
    v1[s.letter] = n == 0 ? 1.0 : 0.0;
    const double a = s0.step(v, tolerance), b = s1.step(v1, tolerance);
    y0.push_back(a);
    h.push_back(b - a);
    return b - a;
  };
  // The first kCheck samples, then the linearity check on them.
  for (uint32_t n = 0; n < kCheck; ++n) {
    const double x = stepOnce(n);
    if (!std::isfinite(x) || !std::isfinite(y0.back())) {
      r.kind = MathResponseKind::Unstable;
      return r;
    }
    peak = std::max(peak, std::fabs(x));
  }
  {
    // A scaled impulse, and a pseudo-random burst over the plotted range (a fixed LCG: the same check every time).
    MathExprSimulator sa = base, sb = base;
    std::array<double, kBurst> burst{};
    uint32_t seed = 0x9E3779B9u;
    for (double& b : burst) {
      seed = seed * 1664525u + 1013904223u;
      b = static_cast<double>(seed >> 8) / static_cast<double>(1u << 24) * 2.0 - 1.0;
    }
    std::array<double, kMathLetters> va = v, vb = v;
    double scale = 0.0, worst = 0.0;
    for (uint32_t n = 0; n < kCheck; ++n) {
      va[s.letter] = n == 0 ? kScaled : 0.0;
      vb[s.letter] = n < kBurst ? burst[n] : 0.0;
      const double ya = sa.step(va, tolerance) - y0[n], yb = sb.step(vb, tolerance) - y0[n];
      double conv = 0.0;
      for (uint32_t k = 0; k <= std::min(n, kBurst - 1); ++k) conv += burst[k] * h[n - k];
      const double ea = kScaled * h[n];
      if (!std::isfinite(ya) || !std::isfinite(yb)) {
        r.kind = MathResponseKind::Nonlinear;
        return r;
      }
      scale = std::max({scale, std::fabs(y0[n]), std::fabs(ea), std::fabs(conv), std::fabs(ya), std::fabs(yb)});
      worst = std::max({worst, std::fabs(ya - ea), std::fabs(yb - conv)});
    }
    if (worst > kLinearTol * scale) {
      r.kind = MathResponseKind::Nonlinear;
      return r;
    }
  }
  // Then on to the end of the impulse response.
  for (uint32_t n = 0;; ++n) {
    if (n >= kCheck) {
      const double x = stepOnce(n);
      if (!std::isfinite(x) || std::fabs(x) > 1e15) {
        r.kind = MathResponseKind::Unstable;
        return r;
      }
      peak = std::max(peak, std::fabs(x));
    }
    const double a = std::fabs(h[n]);
    blockPeak = std::max(blockPeak, a);
    quiet = a <= kDecay * peak ? quiet + 1 : 0;
    const uint32_t len = n + 1;
    if (len >= s.settle + kSettledRun && quiet >= kSettledRun) break;  // (peak 0: x never reaches Out — H = 0)
    if (len % kGrowthBlock == 0) {
      held = lastBlock >= 0.0 && blockPeak >= lastBlock && blockPeak > kDecay * peak ? held + 1 : 0;
      if (held >= 2) {
        r.kind = MathResponseKind::Unstable;
        r.length = len;
        return r;
      }
      lastBlock = blockPeak;
      blockPeak = 0.0;
    }
    if (len >= kMathResponseMaxLength) {
      r.kind = MathResponseKind::Unsettled;
      r.length = len;
      return r;
    }
  }
  // The sum runs to the last sample above the decay floor.
  size_t len = h.size();
  while (len > 0 && std::fabs(h[len - 1]) <= kDecay * peak) --len;
  r.length = static_cast<uint32_t>(len);
  const size_t m = std::min(hz.size(), db.size());
  for (size_t k = 0; k < m; ++k) {
    const double w = 2.0 * std::numbers::pi * hz[k] / sampleRate;
    const std::complex<double> step(std::cos(w), -std::sin(w));
    std::complex<double> z(1.0, 0.0), acc(0.0, 0.0);
    for (size_t n = 0; n < len; ++n) {
      acc += h[n] * z;
      z *= step;
      if ((n & 1023u) == 1023u) z /= std::abs(z);  // (the phasor kept on the unit circle)
    }
    const double mag = std::abs(acc);
    db[k] = mag > 0.0 ? 20.0 * std::log10(mag) : -std::numeric_limits<double>::infinity();
  }
  return r;
}

}  // namespace pq::doc
