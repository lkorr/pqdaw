// MX.12: the Math face's plot of its equation (pq/document/math_plot.h); MX.14 / MX.15: its transfer function, z-plane.

#include "pq/document/math_plot.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <complex>
#include <limits>
#include <numbers>
#include <optional>

namespace pq::doc {

namespace {

using Cx = std::complex<double>;

constexpr int kBisect = 40;            // a step's bisection (2^-40 of a grid cell)
constexpr uint32_t kMaxSteps = 64;     // steps refined at most
constexpr double kAffineTol = 1e-9;    // an operation's affine check, relative
constexpr double kSmallStep = 1e-6;    // small-signal central differences (× max(1, |value|))
constexpr double kCancel = 1e-9;       // a pole and a zero this close (× max(1, |p|)) cancel
constexpr double kDropTerm = 1e-14;    // a term this small against the largest of its sum is rounding: dropped
constexpr int kRestIterations = 100;   // Newton on the rest y*
constexpr double kStepCheck = 1e-4;    // MX.20: slopes at ε and 16 ε disagreeing by more (relative): a discontinuity

// Every node's value at REST (math_plot.h "transfer"): a delay reads its operand's value, y reads `y`; `v` the letters
// (the plotted one included: the caller sets it). Operands come before their users.
void rest(const MathExpr& e, std::span<const char> constant, const std::array<double, kMathLetters>& v, double tol, double y,
          std::vector<double>& out) {
  out.assign(e.nodes.size(), 0.0);
  const size_t n = static_cast<size_t>(e.root) + 1;
  for (size_t i = 0; i < n; ++i) {
    const MathNode& m = e.nodes[i];
    if (m.op == MathOp::Delay) out[i] = out[static_cast<size_t>(m.args[0])];
    else if (m.op == MathOp::Output) out[i] = y;
    else out[i] = mathExprNodeValue(e, static_cast<int32_t>(i), out, constant, v, tol);
  }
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
  // none (only y is delayed): BR.AA (bug 2026-12-10_16-44-20) X when the equation reads it — the signal by convention,
  // as a program's setup has it — else the first letter as before: `X + y[-1] * B` is a one-pole of X with coefficient
  // B (linear in X: an exact H), not a response to B linearised round X's live sample, whose sign flipped with it.
  const uint32_t mem = delayed[n - 1] & ~kY;
  const bool response = (mem >> first & 1u) != 0 || e.feedback;
  constexpr uint32_t kX = 'X' - 'A';
  s.mode = response ? MathPlotMode::Response : MathPlotMode::Static;
  s.letter = response && mem != 0 ? static_cast<uint32_t>(std::countr_zero(mem)) : response && e.uses(kX) ? kX : first;
  return s;
}

void mathPlotStatic(const MathExpr& e, const MathPlotSetup& s, const std::array<double, kMathLetters>& values, double tolerance,
                    uint32_t points, std::vector<MathPlotPoint>& out, double range) {
  out.clear();
  if (s.mode != MathPlotMode::Static) return;
  if (!(range > 0.0) || !std::isfinite(range)) range = 1.0;
  points = std::max<uint32_t>(points, 2);
  // (Out once every held delay has its held value: the rest — a static setup's delays hold no x and no y, so that is
  // the simulator's output after `settle` steps, at the cost of one pass over the nodes whatever the delays' lengths)
  const std::vector<char> constant = mathExprConstantNodes(e);
  std::vector<double> at;
  std::array<double, kMathLetters> v = values;
  auto f = [&](double x) {
    v[s.letter] = x;
    rest(e, constant, v, tolerance, 0.0, at);
    return at[static_cast<size_t>(e.root)];
  };
  std::vector<MathPlotPoint> grid(points);
  double lo = std::numeric_limits<double>::infinity(), hi = -lo;
  for (uint32_t k = 0; k < points; ++k) {
    const double x = range * (-1.0 + 2.0 * static_cast<double>(k) / (points - 1));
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

// ---- MX.15: the transfer function from the expression -----------------------------------------------------------------
namespace {

using Poly = std::vector<MathTerm>;  // ascending k

// a · sa + b · sb (either may be null), b shifted by `shift` samples; no zero coefficient.
Poly combine(const Poly* a, double sa, const Poly* b, double sb, uint32_t shift = 0) {
  Poly out;
  const size_t na = a != nullptr ? a->size() : 0, nb = b != nullptr ? b->size() : 0;
  out.reserve(na + nb);
  size_t i = 0, j = 0;
  while (i < na || j < nb) {
    const uint64_t ka = i < na ? (*a)[i].k : UINT64_MAX, kb = j < nb ? static_cast<uint64_t>((*b)[j].k) + shift : UINT64_MAX;
    MathTerm t;
    if (ka < kb) t = {static_cast<uint32_t>(ka), sa * (*a)[i++].c};
    else if (kb < ka) t = {static_cast<uint32_t>(kb), sb * (*b)[j++].c};
    else t = {static_cast<uint32_t>(ka), sa * (*a)[i++].c + sb * (*b)[j++].c};
    if (t.c != 0.0) out.push_back(t);
  }
  return out;
}

// What x and y do to one node: its value is P·x + Q·y (small signal).
// MX.17 (a program's line): besides x and its own y a line reads other LINES — `more[k]`: what line-source k does to
// the node (empty for an expression).
struct Lin {
  Poly p, q;
  std::vector<Poly> more;
};
Lin combine(const Lin& a, double sa, const Lin* b, double sb, uint32_t shift = 0) {
  Lin out{combine(&a.p, sa, b != nullptr ? &b->p : nullptr, sb, shift), combine(&a.q, sa, b != nullptr ? &b->q : nullptr, sb, shift), {}};
  const size_t n = std::max(a.more.size(), b != nullptr ? b->more.size() : size_t{0});
  out.more.resize(n);
  for (size_t k = 0; k < n; ++k)
    out.more[k] = combine(k < a.more.size() ? &a.more[k] : nullptr, sa, b != nullptr && k < b->more.size() ? &b->more[k] : nullptr, sb, shift);
  return out;
}

struct Linearise {
  const MathExpr& e;
  double tol;
  std::vector<char> constant;
  std::vector<char> dep;               // x or y below the node (through delays too)
  std::array<double, kMathLetters> v;  // the letters, x = 0
  // What each letter is: −1 held, 0 x, 1 + k line-source k (MX.17: a program's line reading other lines).
  std::array<int32_t, kMathLetters> source;
  size_t lines = 0;  // the line-sources

  Linearise(const MathExpr& ex, const MathPlotSetup& s, const std::array<double, kMathLetters>& values, double t)
      : Linearise(ex, oneSource(s.letter), 0, values, t) {}  // (MX.20: x at its level, values[s.letter])
  static std::array<int32_t, kMathLetters> oneSource(uint32_t letter) {
    std::array<int32_t, kMathLetters> src;
    src.fill(-1);
    src[letter] = 0;
    return src;
  }
  // `values`: every letter at the operating point (x: its level; a line-source: that line's rest value).
  Linearise(const MathExpr& ex, const std::array<int32_t, kMathLetters>& src, size_t lineSources,
            const std::array<double, kMathLetters>& values, double t)
      : e(ex), tol(t), constant(mathExprConstantNodes(ex)), dep(ex.nodes.size(), 0), v(values), source(src), lines(lineSources) {
    const size_t n = static_cast<size_t>(e.root) + 1;
    for (size_t i = 0; i < n; ++i) {
      const MathNode& m = e.nodes[i];
      bool d = (m.op == MathOp::Variable && source[m.letter] >= 0) || m.op == MathOp::Output;
      for (const int32_t a : m.args) d = d || dep[static_cast<size_t>(a)] != 0;
      dep[i] = d ? 1 : 0;
    }
  }

  // Node i's value with the operands' values `at`.
  double value(size_t i, const std::vector<double>& at) const {
    return mathExprNodeValue(e, static_cast<int32_t>(i), at, constant, v, tol);
  }

  // Every node's P, Q at the rest `r`. `exact`: each operation's slopes at unit steps, then the affine check (false when
  // one fails); else central differences at ε (small signal).
  bool run(std::vector<double> r, bool exact, std::vector<Lin>& lin) const {
    lin.assign(e.nodes.size(), {});
    const size_t n = static_cast<size_t>(e.root) + 1;
    uint32_t seed = 0x2545F491u;  // (a fixed LCG: the same check every time)
    auto rnd = [&] {
      seed = seed * 1664525u + 1013904223u;
      return static_cast<double>(seed >> 8) / static_cast<double>(1u << 24) * 2.0 - 1.0;
    };
    std::vector<std::pair<size_t, double>> g;  // (operand node, slope)
    std::vector<double> saved;
    for (size_t i = 0; i < n; ++i) {
      if (dep[i] == 0) continue;
      const MathNode& m = e.nodes[i];
      const auto A = [&](size_t k) -> const Lin& { return lin[static_cast<size_t>(m.args[k])]; };
      const auto D = [&](size_t k) { return dep[static_cast<size_t>(m.args[k])] != 0; };
      const auto R = [&](size_t k) { return r[static_cast<size_t>(m.args[k])]; };
      Lin& out = lin[i];
      switch (m.op) {
        case MathOp::Variable:
          if (source[m.letter] == 0) {
            out.p = {{0, 1.0}};
          } else {
            out.more.resize(lines);
            out.more[static_cast<size_t>(source[m.letter] - 1)] = {{0, 1.0}};
          }
          continue;
        case MathOp::Output: out.q = {{0, 1.0}}; continue;
        case MathOp::Neg: out = combine(A(0), -1.0, nullptr, 0.0); continue;
        case MathOp::Add:
        case MathOp::Sub: {
          const double sb = m.op == MathOp::Add ? 1.0 : -1.0;
          if (D(0) && D(1)) out = combine(A(0), 1.0, &A(1), sb);
          else out = D(0) ? A(0) : combine(A(1), sb, nullptr, 0.0);
          continue;
        }
        case MathOp::Mul:
          if (D(0) && D(1)) {
            if (exact) return false;
            out = combine(A(0), R(1), &A(1), R(0));
          } else {
            out = D(0) ? combine(A(0), R(1), nullptr, 0.0) : combine(A(1), R(0), nullptr, 0.0);
          }
          continue;
        case MathOp::Div: {
          if (D(1) && exact) return false;
          const double b = R(1);
          if (std::fabs(b) < kMathDivEpsilon) continue;  // (÷ by |b| < 1e-9 is 0: so is its slope)
          if (!D(1)) out = combine(A(0), 1.0 / b, nullptr, 0.0);
          else if (!D(0)) out = combine(A(1), -R(0) / (b * b), nullptr, 0.0);
          else out = combine(A(0), 1.0 / b, &A(1), -R(0) / (b * b));
          continue;
        }
        case MathOp::Delay: out = combine(A(0), 0.0, &A(0), 1.0, static_cast<uint32_t>(m.number)); continue;
        default: break;
      }
      // Any other operation: its slope in each operand x or y reaches, by central differences (r changed and restored).
      g.clear();
      for (size_t k = 0; k < m.args.size(); ++k) {
        const size_t a = static_cast<size_t>(m.args[k]);
        if (dep[a] == 0 || std::any_of(g.begin(), g.end(), [&](const auto& x) { return x.first == a; })) continue;
        const double x0 = r[a], h = exact ? 1.0 : kSmallStep * std::max(1.0, std::fabs(x0));
        r[a] = x0 + h;
        const double up = value(i, r);
        r[a] = x0 - h;
        const double dn = value(i, r);
        r[a] = x0;
        const double slope = (up - dn) / (2.0 * h);
        if (!exact) {  // MX.20: a step at the operating point has no slope (it grows as ε shrinks): nothing to linearise
          r[a] = x0 + 16.0 * h;
          const double up16 = value(i, r);
          r[a] = x0 - 16.0 * h;
          const double dn16 = value(i, r);
          r[a] = x0;
          const double wide = (up16 - dn16) / (32.0 * h);
          if (!std::isfinite(slope) || std::fabs(slope - wide) > kStepCheck * std::max({1.0, std::fabs(slope), std::fabs(wide)}))
            return false;
        }
        g.emplace_back(a, slope);
      }
      if (exact) {
        // Affine in them? Random combinations at three scales against the slopes.
        const double f0 = value(i, r);
        for (const double scale : {1.0, -3.7, 0.37}) {
          double want = f0, big = std::fabs(f0);
          saved.clear();
          for (const auto& [a, slope] : g) {
            const double u = rnd(), d = scale * (u < 0.0 ? -0.5 + 0.5 * u : 0.5 + 0.5 * u);  // (|d| ≥ scale / 2)
            saved.push_back(r[a]);
            r[a] += d;
            want += slope * d;
            big = std::max(big, std::fabs(slope * d));
          }
          const double got = value(i, r);
          for (size_t k = 0; k < g.size(); ++k) r[g[k].first] = saved[k];
          if (!std::isfinite(got) || !std::isfinite(want) ||
              std::fabs(got - want) > kAffineTol * std::max({1.0, big, std::fabs(got)}))
            return false;
        }
      }
      for (const auto& [a, slope] : g)
        if (slope != 0.0 && std::isfinite(slope)) out = combine(out, 1.0, &lin[a], slope);
    }
    return true;
  }

  // The rest: y* = R(y*), R the root's value at rest with y = y* (Newton, a halving line search). False: none found.
  // `r`: every node's value there.
  bool restPoint(std::vector<double>& r) const {
    auto R = [&](double y) {
      rest(e, constant, v, tol, y, r);
      return r[static_cast<size_t>(e.root)];
    };
    if (!e.feedback) return std::isfinite(R(0.0));
    double y = 0.0, g = R(y) - y;
    for (int it = 0; it < kRestIterations; ++it) {
      if (!std::isfinite(g)) return false;
      if (std::fabs(g) <= 1e-13 * (1.0 + std::fabs(y))) {
        (void)R(y);
        return true;
      }
      const double h = kSmallStep * std::max(1.0, std::fabs(y));
      const double dg = (R(y + h) - R(y - h)) / (2.0 * h) - 1.0;
      if (!(std::fabs(dg) > 0.0) || !std::isfinite(dg)) return false;
      const double step = -g / dg;
      double lambda = 1.0;
      bool better = false;
      for (int half = 0; half < 40 && !better; ++half, lambda *= 0.5) {
        const double yn = y + lambda * step, gn = R(yn) - yn;
        if (std::isfinite(gn) && std::fabs(gn) < std::fabs(g)) {
          y = yn, g = gn;
          better = true;
        }
      }
      if (!better) return false;
    }
    return false;
  }

  // MX.20: no rest — the y where the loop comes closest to one (the smallest |R(y) − y|): a scan of ±10^(−4 … 6) (from 0
  // outward: a tie keeps the one nearest 0), then golden sections between the scan's neighbours. False: R nowhere finite.
  // `r`: every node's value there.
  bool closest(std::vector<double>& r) const {
    auto G = [&](double y) {
      rest(e, constant, v, tol, y, r);
      const double g = std::fabs(r[static_cast<size_t>(e.root)] - y);
      return std::isfinite(g) ? g : std::numeric_limits<double>::infinity();
    };
    std::vector<double> ys{0.0};
    for (int k = 0; k <= 200; ++k) {
      const double m = std::pow(10.0, -4.0 + 10.0 * k / 200.0);
      ys.push_back(m);
      ys.push_back(-m);
    }
    std::sort(ys.begin(), ys.end());
    size_t best = 0;
    double bestG = std::numeric_limits<double>::infinity(), bestAbs = 0.0;
    for (size_t i = 0; i < ys.size(); ++i)
      if (const double g = G(ys[i]); g < bestG || (g == bestG && std::fabs(ys[i]) < bestAbs)) best = i, bestG = g, bestAbs = std::fabs(ys[i]);
    if (!std::isfinite(bestG)) return false;
    double a = ys[best > 0 ? best - 1 : 0], b = ys[std::min(best + 1, ys.size() - 1)];
    const double phi = 0.5 * (std::sqrt(5.0) - 1.0);
    double c = b - phi * (b - a), d = a + phi * (b - a), gc = G(c), gd = G(d);
    for (int it = 0; it < 80 && b - a > 1e-12 * std::max(1.0, std::fabs(a)); ++it) {
      if (gc <= gd) b = d, d = c, gd = gc, c = b - phi * (b - a), gc = G(c);
      else a = c, c = d, gc = gd, d = a + phi * (b - a), gd = G(d);
    }
    const double y = G(ys[best]) <= std::min(gc, gd) ? ys[best] : gc <= gd ? c : d;
    (void)G(y);
    return true;
  }
};

// Drops the terms at rounding level against the largest of `p`.
void clean(Poly& p) {
  double big = 0.0;
  for (const MathTerm& t : p) big = std::max(big, std::fabs(t.c));
  std::erase_if(p, [&](const MathTerm& t) { return std::fabs(t.c) <= kDropTerm * big; });
}

// Σ c · z^(K − k) (math_plot.h MathTransfer::at), z ≠ 0 given as ln |z| and arg z.
Cx scaledSum(const Poly& p, double lr, double th, uint32_t K) {
  Cx acc(0.0, 0.0);
  for (const MathTerm& t : p) {
    const double x = static_cast<double>(K) - static_cast<double>(t.k);
    acc += t.c * std::polar(std::exp(x * lr), x * th);
  }
  return acc;
}

// The same sum for a SHORT polynomial (order ≤ kMathRootsInline), by Horner over the gaps between its terms (ascending
// k): inside the unit circle Σ c · z^(order − k) in z, on and outside it Σ c · z^-k in 1 / z — the variable's magnitude
// is ≤ 1 either way, so nothing overflows.
Cx hornerSum(const Poly& p, Cx z, uint32_t order, bool inside) {
  Cx acc(0.0, 0.0);
  auto times = [&acc](Cx v, uint32_t n) {
    for (; n > 0; --n) acc *= v;
  };
  if (inside) {  // the highest power of z first: k ascending
    uint32_t at = 0;
    for (const MathTerm& t : p) {
      times(z, t.k - at);
      acc += t.c;
      at = t.k;
    }
    times(z, order - at);
    return acc;
  }
  const Cx w = 1.0 / z;  // the highest power of 1 / z first: k descending
  uint32_t at = p.empty() ? 0u : p.back().k;
  for (size_t i = p.size(); i-- > 0;) {
    times(w, at - p[i].k);
    acc += p[i].c;
    at = p[i].k;
  }
  times(w, at);
  return acc;
}

}  // namespace

void MathTransfer::at(Cx z, Cx& n, Cx& d) const noexcept {
  const double r = std::abs(z);
  if (!(r > 0.0)) {  // z = 0: what z^order · Σ c z^-k tends to — the term of k = order
    n = d = Cx(0.0, 0.0);
    for (const MathTerm& t : num) n += t.k == order ? Cx(t.c, 0.0) : Cx(0.0, 0.0);
    for (const MathTerm& t : den) d += t.k == order ? Cx(t.c, 0.0) : Cx(0.0, 0.0);
    return;
  }
  const uint32_t K = r < 1.0 ? order : 0u;
  if (order <= kMathRootsInline) {  // BR.Y: a short H by Horner (a complex product per power: no exp, cos or sin)
    n = hornerSum(num, z, order, K != 0);
    d = hornerSum(den, z, order, K != 0);
    return;
  }
  const double lr = std::log(r), th = std::arg(z);
  n = scaledSum(num, lr, th, K);
  d = scaledSum(den, lr, th, K);
}

Cx MathTransfer::at(Cx z) const noexcept {
  Cx n, d;
  at(z, n, d);
  return n / d;
}

MathTransfer mathPlotTransfer(const MathExpr& e, const MathPlotSetup& s, const std::array<double, kMathLetters>& values,
                              double tolerance) {
  MathTransfer t;
  if (s.mode != MathPlotMode::Response || e.root < 0) return t;
  const Linearise L(e, s, values, tolerance);
  std::vector<double> r;
  std::vector<Lin> lin;
  rest(e, L.constant, L.v, tolerance, 0.0, r);  // (the held values; x and y 0: an affine circuit's point does not matter)
  t.level = values[s.letter];
  if (L.run(r, true, lin)) {
    t.kind = MathZKind::Exact;
  } else {
    t.kind = MathZKind::SmallSignal;
    if (!L.restPoint(r)) {
      t.kind = MathZKind::Runaway;
      if (!L.closest(r)) {
        t.kind = MathZKind::NoRest;
        return t;
      }
    }
    if (!L.run(r, false, lin)) {
      t = {};
      t.kind = MathZKind::NoRest;
      return t;
    }
  }
  t.restY = r[static_cast<size_t>(e.root)];  // (y's value where it is read: the rest y*, or Runaway's closest y)
  if (e.feedback)
    for (size_t i = 0; i < r.size(); ++i)
      if (e.nodes[i].op == MathOp::Output) {
        t.restY = r[i];
        break;
      }
  const Lin& root = lin[static_cast<size_t>(e.root)];
  t.num = root.p;
  clean(t.num);
  Poly q = root.q;
  clean(q);
  t.den = combine(nullptr, 0.0, &q, -1.0);
  t.den.insert(t.den.begin(), MathTerm{0, 1.0});  // (every y is under a delay: q has no k = 0)
  double feedback = 0.0;
  for (const MathTerm& x : t.den) {
    t.order = std::max(t.order, x.k);
    if (x.k > 0) feedback += std::fabs(x.c);
  }
  for (const MathTerm& x : t.num) t.order = std::max(t.order, x.k);
  t.stableBound = feedback < 1.0;
  t.gain = t.num.empty() ? 0.0 : t.num.front().c;
  return t;
}

// ---- MX.17: a program's transfer function (math_plot.h "MX.17") --------------------------------------------------------
namespace {

Poly mul(const Poly& a, const Poly& b) {
  Poly out;
  for (const MathTerm& x : a) {
    Poly shifted;
    shifted.reserve(b.size());
    for (const MathTerm& y : b) shifted.push_back({x.k + y.k, x.c * y.c});
    out = combine(&out, 1.0, &shifted, 1.0);
  }
  return out;
}

// num / den as a MathTransfer of `kind` (den's constant term made 1; a common pure delay taken out).
MathTransfer finished(Poly num, Poly den, MathZKind kind) {
  MathTransfer t;
  clean(num);
  clean(den);
  if (den.empty()) return t;
  if (const uint32_t low = den.front().k; low > 0) {  // z^-low a factor of den: of num too, or H is no transfer
    if (!num.empty() && num.front().k < low) return t;
    for (MathTerm& x : num) x.k -= low;
    for (MathTerm& x : den) x.k -= low;
  }
  const double c0 = den.front().c;
  for (MathTerm& x : num) x.c /= c0;
  for (MathTerm& x : den) x.c /= c0;
  den.front().c = 1.0;
  t.kind = kind;
  t.num = std::move(num);
  t.den = std::move(den);
  double feedback = 0.0;
  for (const MathTerm& x : t.den) {
    t.order = std::max(t.order, x.k);
    if (x.k > 0) feedback += std::fabs(x.c);
  }
  for (const MathTerm& x : t.num) t.order = std::max(t.order, x.k);
  t.stableBound = feedback < 1.0;
  t.gain = t.num.empty() ? 0.0 : t.num.front().c;
  return t;
}

}  // namespace

MathPlotSetup mathPlotSetup(const MathScript& s) {
  if (s.lines.empty()) return {};
  if (s.single()) return mathPlotSetup(s.lines[0].expr);
  if (const std::optional<MathExpr> flat = mathScriptFlatten(s)) return mathPlotSetup(*flat);
  MathPlotSetup out;
  if (s.variables == 0) return out;
  // The first input read through a delay on any line (the signal the filter filters); none (the memory is all in
  // lines: a state-variable filter): X when the program reads it (the signal by convention), else A, else the first.
  uint32_t mem = 0;
  for (const MathScriptLine& line : s.lines) {
    const MathExpr& e = line.expr;
    if (e.root < 0) continue;
    const size_t n = static_cast<size_t>(e.root) + 1;
    std::vector<uint32_t> reads(n, 0);
    for (size_t i = 0; i < n; ++i) {
      const MathNode& m = e.nodes[i];
      if (m.op == MathOp::Variable && line.reads[m.letter] < 0) reads[i] = 1u << m.letter;
      for (const int32_t a : m.args) reads[i] |= reads[static_cast<size_t>(a)];
      if (m.op == MathOp::Delay) mem |= reads[i];
    }
  }
  mem &= s.variables;
  out.mode = MathPlotMode::Response;
  out.letter = mem != 0 ? static_cast<uint32_t>(std::countr_zero(mem))
               : s.uses('X' - 'A') ? static_cast<uint32_t>('X' - 'A') : s.uses(0) ? 0u : static_cast<uint32_t>(std::countr_zero(s.variables));
  return out;
}

MathTransfer mathPlotTransfer(const MathScript& s, const MathPlotSetup& setup, const std::array<double, kMathLetters>& values,
                              double tolerance) {
  if (s.lines.empty() || setup.mode != MathPlotMode::Response) return {};
  if (s.single()) return mathPlotTransfer(s.lines[0].expr, setup, values, tolerance);
  if (const std::optional<MathExpr> flat = mathScriptFlatten(s)) return mathPlotTransfer(*flat, setup, values, tolerance);
  const size_t n = s.lines.size();
  // The lines x reaches (through any read, delayed or not).
  std::vector<char> dep(n, 0);
  for (bool more = true; more;) {
    more = false;
    for (size_t i = 0; i < n; ++i) {
      if (dep[i] != 0) continue;
      const MathScriptLine& line = s.lines[i];
      bool d = false;
      for (uint32_t l = 0; l < kMathLetters && !d; ++l)
        if (line.expr.uses(l)) d = line.reads[l] < 0 ? l == setup.letter : dep[static_cast<size_t>(line.reads[l])] != 0;
      if (d) dep[i] = 1, more = true;
    }
  }
  if (dep[s.out] == 0) return finished({}, {{0, 1.0}}, MathZKind::Exact);  // x never reaches Out: H = 0
  // The operating point. MX.17b: the lines x does not reach (the coefficient lines) are PLAIN EVALUATIONS at the held
  // inputs, in order — a delay there reads its operand's held value —; the lines x reaches rest at 0 for the exact
  // (affine) case, where the rest does not matter. Only a coefficient line with memory of its own (its own y, a read
  // from above its definition) or the small-signal case needs the program's reference run with x held at its level
  // (MX.20: values[setup.letter]) until every line stands still (`simulate`): never per update for a program linear in
  // its signal.
  const std::array<double, kMathLetters>& v = values;
  std::vector<double> at(n, 0.0);
  bool settled = false;
  uint32_t ran = 0;
  auto simulate = [&] {
    MathScriptSimulator sim(s);
    sim.setRate(s.lines[0].expr.rate);
    uint32_t longest = 1;
    for (const MathScriptLine& line : s.lines)
      for (const MathNode& m : line.expr.nodes)
        if (m.op == MathOp::Delay) longest = std::max(longest, static_cast<uint32_t>(m.number));
    const uint32_t most = std::min<uint32_t>(1u << 16, 64u * longest + 4096u);
    std::fill(at.begin(), at.end(), 0.0);
    for (uint32_t step = 0, still = 0; step < most && !settled; ++step) {
      ++ran;
      (void)sim.step(v, tolerance);
      bool same = true;
      for (size_t i = 0; i < n; ++i) {
        const double x = sim.line(i);
        same = same && std::isfinite(x) && std::fabs(x - at[i]) <= 1e-12 * std::max(1.0, std::fabs(x));
        at[i] = x;
      }
      still = same ? still + 1 : 0;
      settled = still > longest;
    }
  };
  bool plain = true;
  {
    std::vector<double> r;
    for (size_t i = 0; i < n && plain; ++i) {
      if (dep[i] != 0) continue;
      const MathScriptLine& line = s.lines[i];
      plain = !line.expr.feedback;
      std::array<double, kMathLetters> lv = v;
      for (uint32_t l = 0; l < kMathLetters && plain; ++l) {
        if (!line.expr.uses(l) || line.reads[l] < 0) continue;
        plain = static_cast<size_t>(line.reads[l]) < i;
        if (plain) lv[l] = at[static_cast<size_t>(line.reads[l])];
      }
      if (!plain) break;
      rest(line.expr, mathExprConstantNodes(line.expr), lv, tolerance, 0.0, r);
      at[i] = r[static_cast<size_t>(line.expr.root)];
    }
  }
  if (!plain) simulate();
  // The lines x reaches, in order with the output line last (MX.23: y = may stand above other lines): their rows of the
  // system; the last row's variable is the answer.
  std::vector<int32_t> index(n, -1);
  std::vector<size_t> rows;
  for (size_t i = 0; i <= n; ++i) {
    const size_t r = i < n ? i : s.out;
    if (dep[r] == 0 || (i < n && i == s.out)) continue;
    index[r] = static_cast<int32_t>(rows.size());
    rows.push_back(r);
  }
  const size_t m = rows.size();
  std::vector<std::vector<Poly>> A(m, std::vector<Poly>(m));
  std::vector<Poly> b(m);
  auto build = [&](bool exact) {
    for (size_t a = 0; a < m; ++a) {
      const MathScriptLine& line = s.lines[rows[a]];
      std::array<int32_t, kMathLetters> source;
      source.fill(-1);
      std::array<double, kMathLetters> lv = v;
      for (uint32_t l = 0; l < kMathLetters; ++l) {
        if (!line.expr.uses(l)) continue;
        if (line.reads[l] < 0) {
          if (l == setup.letter) source[l] = 0;
          continue;
        }
        const size_t from = static_cast<size_t>(line.reads[l]);
        lv[l] = at[from];
        if (dep[from] != 0) source[l] = 1 + index[from];
      }
      const Linearise L(line.expr, source, m, lv, tolerance);
      std::vector<double> r;
      rest(line.expr, L.constant, lv, tolerance, at[rows[a]], r);
      std::vector<Lin> lin;
      if (!L.run(r, exact, lin)) return false;
      Lin& root = lin[static_cast<size_t>(line.expr.root)];
      root.more.resize(m);
      // L_a = p · x + q · L_a + Σ more[c] · L_c   →   row a: (1 − q) L_a − Σ more[c] L_c = p x
      for (size_t c = 0; c < m; ++c) A[a][c] = combine(nullptr, 0.0, &root.more[c], -1.0);
      const Poly one{{0, 1.0}};
      A[a][a] = combine(&one, 1.0, &root.q, -1.0);
      A[a][a] = combine(&A[a][a], 1.0, &root.more[a], -1.0);
      b[a] = root.p;
    }
    return true;
  };
  MathZKind kind = MathZKind::Exact;
  if (!build(true)) {
    MathTransfer none;
    none.kind = MathZKind::NoRest;
    if (plain) simulate();  // the small-signal case: the rest it is linearised at
    none.settleSteps = ran;
    // MX.20: a run that never stood still but stayed finite (a limit cycle, a slow runaway): linearised at its last state.
    const bool finite = std::all_of(at.begin(), at.end(), [](double x) { return std::isfinite(x); });
    if (!settled && !finite) return none;
    if (!build(false)) return none;
    kind = settled ? MathZKind::SmallSignal : MathZKind::Runaway;
  }
  // Elimination, cross-multiplying (no division of polynomials): row r ← A[k][k] · row r − A[r][k] · row k.
  for (size_t k = 0; k + 1 < m; ++k) {
    if (A[k][k].empty()) {
      size_t swap = k + 1;
      while (swap + 1 < m && A[swap][k].empty()) ++swap;  // (never the last row: its variable is the answer)
      if (swap + 1 >= m || A[swap][k].empty()) continue;
      std::swap(A[k], A[swap]);
      std::swap(b[k], b[swap]);
    }
    for (size_t r = k + 1; r < m; ++r) {
      if (A[r][k].empty()) continue;
      const Poly f = A[r][k], piv = A[k][k];
      for (size_t c = k; c < m; ++c) {
        const Poly x = mul(piv, A[r][c]), y = mul(f, A[k][c]);
        A[r][c] = combine(&x, 1.0, &y, -1.0);
        clean(A[r][c]);
      }
      const Poly x = mul(piv, b[r]), y = mul(f, b[k]);
      b[r] = combine(&x, 1.0, &y, -1.0);
      clean(b[r]);
    }
  }
  MathTransfer out = finished(std::move(b[m - 1]), std::move(A[m - 1][m - 1]), kind);
  out.settleSteps = ran;
  out.level = v[setup.letter];
  out.restY = at[s.out];
  return out;
}

// ---- roots ----------------------------------------------------------------------------------------------------------
namespace {

struct Power {
  uint32_t p = 0;
  double c = 0.0;
};

// The roots of Σ c · z^p (ascending p, nonzero c) by Aberth–Ehrlich. False: cancelled.
bool sparseRoots(std::vector<Power> t, std::vector<Cx>& roots, const std::atomic<bool>* cancel) {
  roots.clear();
  if (t.empty()) return true;
  // Roots at z = 0: the lowest power (a pure delay's).
  const uint32_t low = t.front().p;
  for (uint32_t i = 0; i < low; ++i) roots.push_back(Cx(0.0, 0.0));
  if (t.size() == 1) return true;
  for (Power& x : t) x.p -= low;
  const uint32_t m = t.back().p;
  const double lead = t.back().c;
  for (Power& x : t) x.c /= lead;
  if (m == 1) {
    roots.push_back(Cx(-t.front().c, 0.0));
    return true;
  }
  const double md = static_cast<double>(m);
  const double r0 = std::pow(std::fabs(t.front().c), 1.0 / md);
  std::vector<Cx> z(m);
  for (size_t i = 0; i < m; ++i) z[i] = std::polar(r0, 2.0 * std::numbers::pi * static_cast<double>(i) / md + 0.4);
  // p(z) / p'(z) = z · S0 / S1, S0 = Σ c z^(p − E), S1 = Σ c p z^(p − E), E = m outside the unit circle and 0 inside (no
  // overflow at any degree); |S0| at rounding level of Σ |c| |z|^(p − E) is a root.
  auto newton = [&](Cx x, Cx& ratio, bool& converged) {
    const double r = std::abs(x);
    converged = false;
    if (!(r > 0.0)) {
      ratio = Cx(1e-3, 1e-3);
      return;
    }
    const double E = r >= 1.0 ? md : 0.0, lr = std::log(r), th = std::arg(x);
    Cx s0(0.0, 0.0), s1(0.0, 0.0);
    double bound = 0.0;
    for (const Power& w : t) {
      const double x2 = static_cast<double>(w.p) - E, mag = std::exp(x2 * lr);
      const Cx zp = std::polar(mag, x2 * th);
      s0 += w.c * zp;
      s1 += w.c * static_cast<double>(w.p) * zp;
      bound += std::fabs(w.c) * mag;
    }
    converged = std::abs(s0) <= 8.0 * md * std::numeric_limits<double>::epsilon() * bound;
    ratio = s1 == Cx(0.0, 0.0) ? Cx(1e-3 * std::max(1.0, r), 1e-3) : x * s0 / s1;
  };
  std::vector<char> done(m, 0);
  size_t left = m;
  for (int it = 0; it < 500 && left > 0; ++it)
    for (size_t i = 0; i < m; ++i) {
      if ((i & 63u) == 0 && cancel != nullptr && cancel->load(std::memory_order_relaxed)) return false;
      if (done[i] != 0) continue;
      Cx ratio;
      bool converged = false;
      newton(z[i], ratio, converged);
      if (converged) {
        done[i] = 1, --left;
        continue;
      }
      Cx sum(0.0, 0.0);
      for (size_t j = 0; j < m; ++j)
        if (j != i) sum += 1.0 / (z[i] - z[j]);
      const Cx w = ratio / (1.0 - ratio * sum);
      if (!std::isfinite(w.real()) || !std::isfinite(w.imag())) continue;
      z[i] -= w;
      if (std::abs(w) <= 1e-15 * std::max(1.0, std::abs(z[i]))) done[i] = 1, --left;
    }
  for (Cx& x : z) {
    if (std::fabs(x.imag()) <= 1e-13 * std::max(1.0, std::abs(x))) x = Cx(x.real(), 0.0);
    roots.push_back(x);
  }
  return true;
}

// z^order · Σ c z^-k as powers, ascending.
std::vector<Power> powers(const Poly& p, uint32_t order) {
  std::vector<Power> out;
  out.reserve(p.size());
  for (auto it = p.rbegin(); it != p.rend(); ++it) out.push_back({order - it->k, it->c});
  return out;
}

}  // namespace

std::vector<std::complex<double>> mathPolyRoots(std::span<const double> c) {
  std::vector<Cx> roots;
  if (c.size() < 2 || c[0] == 0.0) return roots;
  std::vector<Power> t;
  const auto m = static_cast<uint32_t>(c.size() - 1);
  for (uint32_t p = 0; p <= m; ++p)
    if (const double x = c[m - p]; x != 0.0) t.push_back({p, x});
  (void)sparseRoots(std::move(t), roots, nullptr);
  return roots;
}

bool mathPlotRoots(const MathTransfer& t, MathZPlane& out, const std::atomic<bool>* cancel) {
  out = {};
  out.kind = t.kind;
  out.order = t.order;
  out.gain = t.gain;
  if ((t.kind != MathZKind::Exact && t.kind != MathZKind::SmallSignal && t.kind != MathZKind::Runaway) || t.order > kMathMaxRoots)
    return false;
  if (t.num.empty()) {  // H = 0: x never reaches Out
    out.roots = true;
    return true;
  }
  if (!sparseRoots(powers(t.den, t.order), out.poles, cancel) || !sparseRoots(powers(t.num, t.order), out.zeros, cancel)) return false;
  // A pole and a zero that coincide cancel (a common factor of num and den).
  std::vector<Cx>& poles = out.poles;
  std::vector<Cx>& zeros = out.zeros;
  for (size_t i = 0; i < poles.size();) {
    if ((i & 63u) == 0 && cancel != nullptr && cancel->load(std::memory_order_relaxed)) return false;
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
  // (MX.20: Runaway is unstable by what it is — no rest at this level —, whatever its closest point's poles round to)
  out.unstable = t.kind == MathZKind::Runaway;
  for (const Cx p : poles) out.unstable = out.unstable || std::abs(p) >= 1.0 - 1e-12;
  out.roots = true;
  return true;
}

MathZPlane mathPlotZPlane(const MathExpr& e, const MathPlotSetup& s, const std::array<double, kMathLetters>& values, double tolerance) {
  MathZPlane z;
  (void)mathPlotRoots(mathPlotTransfer(e, s, values, tolerance), z);
  return z;
}

MathResponse mathPlotResponse(const MathExpr& e, const MathPlotSetup& s, const std::array<double, kMathLetters>& values,
                              double tolerance, double sampleRate, std::span<const double> hz, std::span<double> db,
                              std::span<double> phase) {
  return mathPlotResponse(mathPlotTransfer(e, s, values, tolerance), sampleRate, hz, db, phase);
}

MathResponse mathPlotResponse(const MathTransfer& t, double sampleRate, std::span<const double> hz, std::span<double> db,
                              std::span<double> phase) {
  MathResponse r;
  r.order = t.order;
  if (t.kind == MathZKind::Runaway) {  // MX.20: no rest at this level — no response there
    r.kind = MathResponseKind::Runaway;
    return r;
  }
  if ((t.kind != MathZKind::Exact && t.kind != MathZKind::SmallSignal) || sampleRate <= 0.0) {
    r.kind = MathResponseKind::Nonlinear;
    return r;
  }
  if (t.kind == MathZKind::SmallSignal) r.kind = MathResponseKind::Local;  // (MX.20: the same linearisation as the z-plane)
  if (!t.stableBound) {
    if (t.order <= kMathRootsInline) {
      MathZPlane z;
      (void)mathPlotRoots(t, z);
      if (z.unstable) {
        r.kind = MathResponseKind::Unstable;
        return r;
      }
    } else {
      r.kind = MathResponseKind::Unchecked;
    }
  }
  const size_t m = std::min(hz.size(), db.size());
  for (size_t k = 0; k < m; ++k) {
    const Cx h = t.at(std::polar(1.0, 2.0 * std::numbers::pi * hz[k] / sampleRate));
    const double mag = std::abs(h);
    db[k] = mag > 0.0 ? 20.0 * std::log10(mag) : -std::numeric_limits<double>::infinity();
    if (k < phase.size()) phase[k] = mag > 0.0 && std::isfinite(mag) ? std::arg(h) : std::numeric_limits<double>::quiet_NaN();
  }
  return r;
}


// ---- MX.22: the impulse response (math_plot.h "MX.22") ------------------------------------------------------------------
namespace {

constexpr double kImpulseShown = 1e-3;   // −60 dB of the peak: the length shown ends after the last sample above
constexpr double kImpulseQuiet = 1e-4;   // −80 dB: a sample this small is quiet
constexpr double kKick = 1e-4;           // Local: the kick, × max(1, |level|)
constexpr double kKickBent = 0.02;       // Local: the kick's second-order part over h's peak at most (+ kKickFloor)
constexpr double kKickFloor = 1e-3;
constexpr double kBlownUp = 1e30;        // a recursion past this: unstable

// The length rule: fed sample by sample, says when h has decayed (quiet for `window` samples after a peak, or no peak
// at all for that long) and where to cut it.
struct DecayTracker {
  uint32_t window = 64;
  double peak = 0.0;
  uint32_t quiet = 0;
  size_t lastShown = 0;  // the last sample above kImpulseShown × peak, + 1 (0: none)
  bool push(double v, size_t n) noexcept {
    const double a = std::fabs(v);
    if (a > peak) peak = a;
    if (peak > 0.0 && a >= kImpulseShown * peak) lastShown = n + 1;
    quiet = peak > 0.0 && a >= kImpulseQuiet * peak ? 0 : quiet + 1;
    return quiet >= window;
  }
  size_t length(size_t computed) const noexcept {
    if (lastShown == 0) return std::min<size_t>(computed, 16);
    return std::min(computed, std::max<size_t>(16, lastShown + std::max<size_t>(4, lastShown / 10)));
  }
};

uint32_t longestDelay(const MathExpr& e) {
  uint32_t n = 0;
  for (const MathNode& m : e.nodes)
    if (m.op == MathOp::Delay) n = std::max(n, static_cast<uint32_t>(m.number));
  return n;
}
uint32_t longestDelay(const MathScript& p) {
  uint32_t n = 0;
  for (const MathScriptLine& l : p.lines) n = std::max(n, longestDelay(l.expr));
  return n;
}

// Whether the transfer's poles are known to be inside the unit circle (Σ|den| < 1, or found up to kMathRootsInline).
bool knownStable(const MathTransfer& t) {
  if (t.stableBound) return true;
  if (t.order > kMathRootsInline) return false;
  MathZPlane z;
  return mathPlotRoots(t, z) && !z.unstable;
}

// Local: the circuit run (`sim` fresh) — settled at x's level, then the ± kicks (math_plot.h "MX.22").
template <class Sim>
void simulateImpulse(Sim sim, uint32_t letter, const std::array<double, kMathLetters>& values, double tolerance, uint32_t longest,
                     const MathTransfer& t, uint32_t cap, MathImpulse& out) {
  out.h.clear();
  out.decayed = false;
  out.steps = 0;
  const double level = values[letter];
  out.level = level;
  out.restY = 0.0;
  out.kick = kKick * std::max(1.0, std::fabs(level));
  // Settle: Out unchanged (relative 1e-12) for longer than the longest delay.
  double y = 0.0;
  bool settled = false;
  for (uint32_t step = 0, still = 0; step < kMathImpulseSettle && !settled; ++step) {
    const double v = sim.step(values, tolerance);
    ++out.steps;
    if (!std::isfinite(v)) {
      out.kind = MathImpulseKind::Runaway;
      return;
    }
    still = std::fabs(v - y) <= 1e-12 * std::max(1.0, std::fabs(v)) ? still + 1 : 0;
    y = v;
    settled = still > longest + 1;
  }
  if (!settled) {
    out.kind = t.kind == MathZKind::Runaway ? MathImpulseKind::Runaway : MathImpulseKind::Unsettled;
    return;
  }
  out.restY = y;
  // The transfer linearised at this same rest (Newton's y* is the rest the run reached): its poles may vouch for a long
  // response — or say at once that this rest is unstable (a run can sit on an unstable rest exactly: tanh(1.5 y) at 0).
  const bool sameRest = t.kind == MathZKind::SmallSignal && std::fabs(t.restY - y) <= 1e-6 * std::max(1.0, std::fabs(y));
  const bool vouched = sameRest && knownStable(t);
  if (sameRest && !vouched && (t.stableBound || t.order <= kMathRootsInline)) {
    out.kind = MathImpulseKind::Unstable;  // (the poles were found: one is on or outside the unit circle)
    return;
  }
  Sim base = sim, up = sim, down = std::move(sim);
  std::array<double, kMathLetters> vu = values, vd = values;
  vu[letter] = level + out.kick;
  vd[letter] = level - out.kick;
  DecayTracker dt;
  dt.window = std::max(2u * longest, 64u);
  double bent = 0.0;
  for (size_t n = 0; n < cap; ++n) {
    const double y0 = base.step(values, tolerance);
    const double yu = up.step(n == 0 ? vu : values, tolerance);
    const double yd = down.step(n == 0 ? vd : values, tolerance);
    out.steps += 3;
    const double h = (yu - yd) / (2.0 * out.kick);
    if (!std::isfinite(h) || !std::isfinite(y0)) {
      out.kind = MathImpulseKind::Unstable;
      out.h.clear();
      return;
    }
    bent = std::max(bent, std::fabs(yu + yd - 2.0 * y0) / (2.0 * out.kick));
    out.h.push_back(h);
    if (dt.push(h, n)) {
      out.decayed = true;
      break;
    }
  }
  if (bent > kKickBent * dt.peak + kKickFloor) {
    out.kind = MathImpulseKind::Nonlinear;
    out.h.clear();
    return;
  }
  if (!out.decayed && !vouched) {
    // Not decayed by the cap and nothing vouches for the poles: unstable when its last window still holds half its peak
    // (it grows, or rings on undamped), else long.
    double tail = 0.0;
    for (size_t i = out.h.size() > dt.window ? out.h.size() - dt.window : 0; i < out.h.size(); ++i) tail = std::max(tail, std::fabs(out.h[i]));
    if (dt.peak > 0.0 && tail >= 0.5 * dt.peak) {
      out.kind = MathImpulseKind::Unstable;
      out.h.clear();
      return;
    }
  }
  if (out.decayed) out.h.resize(dt.length(out.h.size()));
  out.kind = MathImpulseKind::Local;
}

}  // namespace

void mathPlotImpulse(const MathTransfer& t, MathImpulse& out, uint32_t cap) {
  out.h.clear();
  out.decayed = false;
  out.steps = 0;
  out.level = t.level, out.restY = t.restY, out.kick = 0.0;
  if (t.kind == MathZKind::Runaway) {
    out.kind = MathImpulseKind::Runaway;
    return;
  }
  if (t.kind != MathZKind::Exact) {
    out.kind = MathImpulseKind::Nonlinear;
    return;
  }
  out.kind = MathImpulseKind::Exact;
  if (!t.stableBound) {
    if (t.order <= kMathRootsInline) {
      MathZPlane z;
      (void)mathPlotRoots(t, z);
      if (z.unstable) {
        out.kind = MathImpulseKind::Unstable;
        return;
      }
    } else {
      out.kind = MathImpulseKind::Unchecked;
    }
  }
  // h[n] = num_n − Σ_{k≥1} den_k h[n−k] (den[0] = 1; both ascending in k).
  DecayTracker dt;
  dt.window = std::max(2u * t.order, 64u);
  out.h.reserve(std::min<size_t>(cap, 4096));
  size_t ni = 0;
  for (size_t n = 0; n < cap; ++n) {
    double h = 0.0;
    while (ni < t.num.size() && t.num[ni].k < n) ++ni;
    if (ni < t.num.size() && t.num[ni].k == n) h = t.num[ni].c;
    for (size_t j = 1; j < t.den.size() && t.den[j].k <= n; ++j) h -= t.den[j].c * out.h[n - t.den[j].k];
    if (!std::isfinite(h) || std::fabs(h) > kBlownUp) {  // (an Unchecked one whose poles are outside: it blows up)
      out.kind = MathImpulseKind::Unstable;
      out.h.clear();
      return;
    }
    out.h.push_back(h);
    if (dt.push(h, n)) {
      out.decayed = true;
      break;
    }
  }
  if (out.decayed) out.h.resize(dt.length(out.h.size()));
}

void mathPlotImpulse(const MathExpr& e, const MathPlotSetup& s, const std::array<double, kMathLetters>& values, double tolerance,
                     const MathTransfer& t, MathImpulse& out, uint32_t cap) {
  if (s.mode != MathPlotMode::Response || e.root < 0) {
    out = {};
    return;
  }
  if (t.kind == MathZKind::Exact || t.kind == MathZKind::None) {
    mathPlotImpulse(t, out, cap);
    return;
  }
  simulateImpulse(MathExprSimulator(e), s.letter, values, tolerance, longestDelay(e), t, cap, out);
}

void mathPlotImpulse(const MathScript& p, const MathPlotSetup& s, const std::array<double, kMathLetters>& values, double tolerance,
                     const MathTransfer& t, MathImpulse& out, uint32_t cap) {
  if (s.mode != MathPlotMode::Response || p.lines.empty()) {
    out = {};
    return;
  }
  if (t.kind == MathZKind::Exact || t.kind == MathZKind::None) {
    mathPlotImpulse(t, out, cap);
    return;
  }
  MathScriptSimulator sim(p);
  sim.setRate(p.lines[0].expr.rate);
  simulateImpulse(std::move(sim), s.letter, values, tolerance, longestDelay(p), t, cap, out);
}

}  // namespace pq::doc
