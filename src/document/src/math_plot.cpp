// MX.12: the Math face's plot of its equation (pq/document/math_plot.h); MX.14: its z-plane.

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
  const uint32_t first = e.uses(0) ? 0u : static_cast<uint32_t>(std::countr_zero(e.variables));
  // Operands come before their users (parse order): one forward pass. reads: the letters the subtree reads (bit 31: y);
  // delayed: the letters read under a delay somewhere below the node; depth: the longest chain of delays below it.
  constexpr uint32_t kY = 1u << 31;
  const size_t n = static_cast<size_t>(e.root) + 1;
  std::vector<uint32_t> reads(n, 0), delayed(n, 0), depth(n, 0);
  for (size_t i = 0; i < n; ++i) {
    const MathNode& m = e.nodes[i];
    reads[i] = m.op == MathOp::Variable ? 1u << m.letter : m.op == MathOp::Output ? kY : 0u;
    for (const int32_t a : m.args) {
      const size_t k = static_cast<size_t>(a);
      reads[i] |= reads[k];
      delayed[i] |= delayed[k];
      depth[i] = std::max(depth[i], depth[k]);
    }
    if (m.op == MathOp::Delay) {
      delayed[i] |= reads[i];
      depth[i] += static_cast<uint32_t>(m.number);
    }
  }
  s.settle = depth[n - 1];
  // MX.14 (bug 2026-12-08_17-25-29): a RESPONSE setup plots against the first letter read through a delay — the signal
  // the filter filters (`X - (A * X + X[-1] - A * y[-1])` is a filter of X with coefficient A, linear in X, not in A);
  // none (only y is delayed): the first letter as before.
  const uint32_t mem = delayed[n - 1] & ~kY;
  const bool response = (mem >> first & 1u) != 0 || e.feedback;
  s.mode = response ? MathPlotMode::Response : MathPlotMode::Static;
  s.letter = response && mem != 0 ? static_cast<uint32_t>(std::countr_zero(mem)) : first;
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

// ---- MX.14: the z-plane ----------------------------------------------------------------------------------------------
namespace {

using Cx = std::complex<double>;

constexpr double kZLinearTol = 1e-8;  // the affine check, relative
constexpr double kSmallStep = 1e-6;   // small-signal central differences (× max(1, |slot|))
constexpr double kRestTol = 1e-11;    // the state stands still (× (1 + its size)): a rest this close linearises the same
constexpr double kCancel = 1e-9;      // a pole and a zero this close (× max(1, |p|)) cancel
constexpr double kExactRank = 1e-10;  // Krylov: a new direction smaller than this × ‖A‖ is none (exact probes) …
constexpr double kSmallRank = 1e-7;   // … (small-signal probes: their noise is ~1e-10)

// A dense n × n matrix, row-major.
struct Mat {
  size_t n = 0;
  std::vector<double> a;
  explicit Mat(size_t n_ = 0) : n(n_), a(n_ * n_, 0.0) {}
  double& operator()(size_t r, size_t c) { return a[r * n + c]; }
  double operator()(size_t r, size_t c) const { return a[r * n + c]; }
};

// One step of the circuit as a map: (state, x) → (Out, next state).
struct StepMap {
  MathExprSimulator sim;
  std::array<double, kMathLetters> v;
  uint32_t letter;
  double tol;
  double operator()(std::span<const double> s, double u, std::span<double> next) {
    sim.setState(s);
    v[letter] = u;
    const double y = sim.step(v, tol);
    sim.state(next);
    return y;
  }
};

// x' = A·x + B·u, y = C·x + D·u.
struct Linear {
  Mat A;
  std::vector<double> B, C;
  double D = 0.0;
};

double dot(std::span<const double> a, std::span<const double> b) {
  double s = 0.0;
  for (size_t i = 0; i < a.size(); ++i) s += a[i] * b[i];
  return s;
}

void mul(const Mat& A, std::span<const double> x, std::span<double> out, bool transposed = false) {
  for (size_t i = 0; i < A.n; ++i) {
    double acc = 0.0;
    for (size_t c = 0; c < A.n; ++c) acc += (transposed ? A(c, i) : A(i, c)) * x[c];
    out[i] = acc;
  }
}

// The linearisation at (s0, x = 0): central differences with step h(j) for slot j (h(n) for x).
template <class Step>
Linear probe(StepMap& f, std::span<const double> s0, Step h) {
  const size_t n = s0.size();
  Linear L;
  L.A = Mat(n);
  L.B.assign(n, 0.0);
  L.C.assign(n, 0.0);
  std::vector<double> sp(s0.begin(), s0.end()), sm = sp, np(n), nm(n);
  for (size_t j = 0; j <= n; ++j) {
    const double d = h(j);
    double yp = 0.0, ym = 0.0;
    if (j < n) {
      sp[j] = s0[j] + d, sm[j] = s0[j] - d;
      yp = f(sp, 0.0, np), ym = f(sm, 0.0, nm);
      sp[j] = sm[j] = s0[j];
    } else {
      yp = f(sp, d, np), ym = f(sm, -d, nm);
    }
    const double k = 0.5 / d;
    for (size_t i = 0; i < n; ++i) (j < n ? L.A(i, j) : L.B[i]) = (np[i] - nm[i]) * k;
    (j < n ? L.C[j] : L.D) = (yp - ym) * k;
  }
  return L;
}

double frobenius(const Mat& m) {
  double s = 0.0;
  for (const double x : m.a) s += x * x;
  return std::sqrt(s);
}

// An orthonormal basis of span{b, M·b, M²·b, …} (M = A or Aᵀ; Arnoldi, Gram–Schmidt twice): a direction whose new part
// is at most `rank` × ‖A‖ ends it.
std::vector<std::vector<double>> krylov(const Mat& A, std::span<const double> b, double rank, bool transposed) {
  const size_t n = A.n;
  std::vector<std::vector<double>> q;
  const double nb = std::sqrt(dot(b, b)), floor = rank * std::max(frobenius(A), 1e-300);
  if (!(nb > 0.0) || !std::isfinite(nb)) return q;
  q.emplace_back(b.begin(), b.end());
  for (double& x : q.back()) x /= nb;
  std::vector<double> w(n);
  while (q.size() < n) {
    mul(A, q.back(), w, transposed);
    for (int pass = 0; pass < 2; ++pass)
      for (const std::vector<double>& qi : q) {
        const double c = dot(qi, w);
        for (size_t i = 0; i < n; ++i) w[i] -= c * qi[i];
      }
    const double nw = std::sqrt(dot(w, w));
    if (!(nw > floor) || !std::isfinite(nw)) break;
    q.emplace_back(w);
    for (double& x : q.back()) x /= nw;
  }
  return q;
}

// The system restricted to the basis Q (its columns q): Qᵀ·A·Q, Qᵀ·B, C·Q.
Linear restrict(const Linear& L, const std::vector<std::vector<double>>& q) {
  const size_t n = L.A.n, k = q.size();
  Linear R;
  R.A = Mat(k);
  R.B.assign(k, 0.0);
  R.C.assign(k, 0.0);
  R.D = L.D;
  std::vector<double> aq(n);
  for (size_t j = 0; j < k; ++j) {
    mul(L.A, q[j], aq);
    for (size_t i = 0; i < k; ++i) R.A(i, j) = dot(q[i], aq);
    R.B[j] = dot(q[j], L.B);
    R.C[j] = dot(L.C, q[j]);
  }
  return R;
}

// The characteristic polynomial of an upper Hessenberg matrix (descending coefficients, monic), by the recurrence
// p_k = (z − h_kk)·p_{k−1} − Σ_{i<k} h_ik·(Π_{j=i+1..k} h_{j,j−1})·p_{i−1} (1-based).
std::vector<double> charpolyHessenberg(const Mat& H) {
  const size_t m = H.n;
  std::vector<std::vector<double>> p(m + 1);  // ascending powers
  p[0] = {1.0};
  for (size_t k = 1; k <= m; ++k) {
    std::vector<double>& pk = p[k];
    pk.assign(k + 1, 0.0);
    const std::vector<double>& prev = p[k - 1];
    for (size_t d = 0; d < prev.size(); ++d) {
      pk[d + 1] += prev[d];
      pk[d] -= H(k - 1, k - 1) * prev[d];
    }
    double prod = 1.0;
    for (size_t i = k - 1; i >= 1; --i) {  // (0-based: row i − 1, the product of the subdiagonal i … k − 1)
      prod *= H(i, i - 1);
      const double c = H(i - 1, k - 1) * prod;
      if (c != 0.0)
        for (size_t d = 0; d < p[i - 1].size(); ++d) pk[d] -= c * p[i - 1][d];
    }
  }
  return {p[m].rbegin(), p[m].rend()};
}

// gain · Π (z − r), descending (the real parts: the roots of a real polynomial come in conjugate pairs).
std::vector<double> fromRoots(std::span<const Cx> roots, double gain) {
  std::vector<Cx> p{Cx(1.0, 0.0)};
  for (const Cx r : roots) {
    p.push_back(Cx(0.0, 0.0));
    for (size_t i = p.size() - 1; i > 0; --i) p[i] -= r * p[i - 1];
  }
  std::vector<double> out(p.size());
  for (size_t i = 0; i < p.size(); ++i) out[i] = gain * p[i].real();
  return out;
}

}  // namespace

std::vector<std::complex<double>> mathPolyRoots(std::span<const double> c) {
  std::vector<Cx> roots;
  if (c.size() < 2 || c[0] == 0.0) return roots;
  double big = 0.0;
  for (const double x : c) big = std::max(big, std::fabs(x));
  size_t m = c.size() - 1;
  // Zero trailing coefficients (to rounding): roots at z = 0, a pure delay's.
  while (m > 0 && std::fabs(c[m]) <= 1e-15 * big) {
    roots.push_back(Cx(0.0, 0.0));
    --m;
  }
  if (m == 0) return roots;
  std::vector<double> a(c.begin(), c.begin() + static_cast<std::ptrdiff_t>(m) + 1);
  for (double& x : a) x /= c[0];
  if (m == 1) {
    roots.push_back(Cx(-a[1], 0.0));
    return roots;
  }
  // Aberth–Ehrlich: start on the circle of the roots' geometric mean modulus (turned off any symmetry), Gauss–Seidel
  // updates until every correction is at rounding level.
  const double r = std::pow(std::fabs(a[m]), 1.0 / static_cast<double>(m));
  std::vector<Cx> z(m);
  for (size_t i = 0; i < m; ++i) z[i] = std::polar(r, 2.0 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(m) + 0.4);
  // (a root whose correction fell to rounding level is done: later sweeps skip it — the cost follows the slow ones)
  std::vector<char> done(m, 0);
  size_t left = m;
  for (int it = 0; it < 500 && left > 0; ++it)
    for (size_t i = 0; i < m; ++i) {
      if (done[i] != 0) continue;
      Cx p(1.0, 0.0), dp(0.0, 0.0);
      for (size_t k = 1; k <= m; ++k) {
        dp = dp * z[i] + p;
        p = p * z[i] + a[k];
      }
      if (p == Cx(0.0, 0.0)) {
        done[i] = 1, --left;
        continue;
      }
      Cx sum(0.0, 0.0);
      for (size_t j = 0; j < m; ++j)
        if (j != i) sum += 1.0 / (z[i] - z[j]);
      const Cx ratio = dp == Cx(0.0, 0.0) ? Cx(1e-3 * std::max(1.0, r), 1e-3) : p / dp;
      const Cx w = ratio / (1.0 - ratio * sum);
      if (!std::isfinite(w.real()) || !std::isfinite(w.imag())) continue;
      z[i] -= w;
      if (std::abs(w) <= 1e-15 * std::max(1.0, std::abs(z[i]))) done[i] = 1, --left;
    }
  for (Cx& x : z) {
    if (std::fabs(x.imag()) <= 1e-13 * std::max(1.0, std::abs(x))) x = Cx(x.real(), 0.0);
    roots.push_back(x);
  }
  return roots;
}

MathZPlane mathPlotZPlane(const MathExpr& e, const MathPlotSetup& s, const std::array<double, kMathLetters>& values, double tolerance) {
  MathZPlane z;
  if (s.mode != MathPlotMode::Response) return z;
  StepMap f{MathExprSimulator(e), values, s.letter, tolerance};
  const size_t n = f.sim.stateSize();
  z.states = static_cast<uint32_t>(n);
  if (n > kMathZMaxStates) {
    z.kind = MathZKind::TooLarge;
    return z;
  }
  // Linear? Unit probes at the zero state (any state does for an affine step), checked along what x reaches.
  std::vector<double> s0(n, 0.0);
  Linear L = probe(f, s0, [](size_t) { return 1.0; });
  std::vector<std::vector<double>> q = krylov(L.A, L.B, kExactRank, false);
  bool linear = true;
  {
    std::vector<double> next0(n), next(n), sd(n);
    const double y0 = f(s0, 0.0, next0);
    uint32_t seed = 0x2545F491u;  // (a fixed LCG: the same check every time)
    auto rnd = [&] {
      seed = seed * 1664525u + 1013904223u;
      return static_cast<double>(seed >> 8) / static_cast<double>(1u << 24) * 2.0 - 1.0;
    };
    for (const double scale : {1.0, -3.7, 0.37}) {
      std::fill(sd.begin(), sd.end(), 0.0);
      for (const std::vector<double>& qi : q) {
        const double c = scale * rnd();
        for (size_t i = 0; i < n; ++i) sd[i] += c * qi[i];
      }
      const double u = scale * rnd();
      const double y = f(sd, u, next);
      const double py = y0 + L.D * u + dot(L.C, sd);
      double big = std::max({std::fabs(y), std::fabs(y0), std::fabs(py)}), worst = std::fabs(y - py);
      for (size_t i = 0; i < n; ++i) {
        double p = next0[i] + L.B[i] * u;
        for (size_t c = 0; c < n; ++c) p += L.A(i, c) * sd[c];
        big = std::max({big, std::fabs(p), std::fabs(next[i])});
        worst = std::max(worst, std::fabs(next[i] - p));
      }
      if (!std::isfinite(y) || !std::isfinite(worst) || worst > kZLinearTol * big) {
        linear = false;
        break;
      }
    }
  }
  double rank = kExactRank;
  if (linear) {
    z.kind = MathZKind::Exact;
  } else {
    // The rest with x = 0: run until the state stands still.
    f.sim.reset();
    f.v[s.letter] = 0.0;
    std::vector<double> prev(n, 0.0), cur(n);
    bool rest = n == 0;
    for (uint32_t t = 0; t < kMathRestMax && !rest; ++t) {
      (void)f.sim.step(f.v, tolerance);
      f.sim.state(cur);
      double d = 0.0, mag = 0.0;
      bool finite = true;
      for (size_t i = 0; i < n; ++i) {
        finite = finite && std::isfinite(cur[i]);
        d = std::max(d, std::fabs(cur[i] - prev[i]));
        mag = std::max(mag, std::fabs(cur[i]));
      }
      if (!finite) break;
      rest = d <= kRestTol * (1.0 + mag);
      prev.swap(cur);
    }
    if (!rest) {
      z.kind = MathZKind::NoRest;
      return z;
    }
    s0 = prev;
    L = probe(f, s0, [&](size_t j) { return kSmallStep * (j < n ? std::max(1.0, std::fabs(s0[j])) : 1.0); });
    rank = kSmallRank;
    q = krylov(L.A, L.B, rank, false);
    z.kind = MathZKind::SmallSignal;
  }
  // Minimal: what x reaches, then of that what Out sees (Arnoldi on Aᵀ from Cᵀ: Pᵀ·Aᵀ·P is upper Hessenberg).
  const Linear R = restrict(L, q);
  const std::vector<std::vector<double>> pb = krylov(R.A, R.C, rank, true);
  const Linear M = restrict(R, pb);
  const size_t m = pb.size();
  z.order = static_cast<uint32_t>(m);
  Mat H(m);  // Mᵀ, the rounding below the subdiagonal dropped
  for (size_t i = 0; i < m; ++i)
    for (size_t j = 0; j < m; ++j) H(i, j) = i > j + 1 ? 0.0 : M.A(j, i);
  const std::vector<double> den = charpolyHessenberg(H);
  // The impulse response's first m + 1 samples; num = den ∗ them, to degree m.
  std::vector<double> h(m + 1), x(M.B), ax(m);
  h[0] = M.D;
  for (size_t t = 1; t <= m; ++t) {
    h[t] = dot(M.C, x);
    mul(M.A, x, ax);
    x.swap(ax);
  }
  std::vector<double> num(m + 1, 0.0);
  for (size_t t = 0; t <= m; ++t)
    for (size_t i = 0; i <= t; ++i) num[t] += den[i] * h[t - i];
  // Leading coefficients at rounding level: zeros at infinity (fewer finite zeros).
  double big = 0.0;
  for (const double c : num) big = std::max(big, std::fabs(c));
  size_t lead = 0;
  while (lead < num.size() && std::fabs(num[lead]) <= 1e-12 * big) ++lead;
  std::vector<Cx> poles = mathPolyRoots(den), zeros;
  if (lead < num.size()) {
    z.gain = num[lead];
    zeros = mathPolyRoots(std::span<const double>(num).subspan(lead));
  }
  if (z.gain == 0.0) poles.clear();  // H = 0: x never reaches Out
  // A pole and a zero that coincide cancel (what the reduction left at rounding level).
  for (size_t i = 0; i < poles.size();) {
    size_t best = zeros.size();
    double dist = kCancel * std::max(1.0, std::abs(poles[i]));
    for (size_t j = 0; j < zeros.size(); ++j)
      if (const double d = std::abs(poles[i] - zeros[j]); d <= dist) dist = d, best = j;
    if (best < zeros.size()) {
      zeros.erase(zeros.begin() + static_cast<std::ptrdiff_t>(best));
      poles.erase(poles.begin() + static_cast<std::ptrdiff_t>(i));
    } else {
      ++i;
    }
  }
  for (const Cx p : poles) z.unstable = z.unstable || std::abs(p) >= 1.0 - 1e-12;
  z.den = fromRoots(poles, 1.0);
  z.num = fromRoots(zeros, z.gain);
  z.poles = std::move(poles);
  z.zeros = std::move(zeros);
  return z;
}

}  // namespace pq::doc
