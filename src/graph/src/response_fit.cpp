#include "pq/graph/response_fit.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace pq::graph {
namespace {

using Cx = std::complex<double>;
constexpr uint32_t kUnknowns = 5;

// Least squares by Householder reflections (the normal equations would square the condition of a narrow band's system). A column that adds
// nothing (a pole and a zero that cancel) gets 0.
bool solve(double (&a)[2 * kFitPoints][kUnknowns + 1], uint32_t rows, double (&x)[kUnknowns]) noexcept {
  double scale[kUnknowns];
  for (uint32_t c = 0; c < kUnknowns; ++c) {
    double n = 0.0;
    for (uint32_t r = 0; r < rows; ++r) n += a[r][c] * a[r][c];
    n = std::sqrt(n);
    if (!std::isfinite(n)) return false;
    scale[c] = n > 0.0 ? 1.0 / n : 0.0;
    for (uint32_t r = 0; r < rows; ++r) a[r][c] *= scale[c];
  }
  double diag[kUnknowns];
  for (uint32_t c = 0; c < kUnknowns; ++c) {
    double n = 0.0;
    for (uint32_t r = c; r < rows; ++r) n += a[r][c] * a[r][c];
    n = std::sqrt(n);
    diag[c] = 0.0;
    if (n < 1e-14) continue;
    const double head = a[c][c] >= 0.0 ? -n : n, v0 = a[c][c] - head;  // (v: v0, then the column under it)
    const double beta = 1.0 / (n * (n + std::fabs(a[c][c])));          // 2 / v·v
    for (uint32_t k = c + 1; k <= kUnknowns; ++k) {
      double dot = v0 * a[c][k];
      for (uint32_t r = c + 1; r < rows; ++r) dot += a[r][c] * a[r][k];
      dot *= beta;
      a[c][k] -= dot * v0;
      for (uint32_t r = c + 1; r < rows; ++r) a[r][k] -= dot * a[r][c];
    }
    diag[c] = head;
  }
  for (uint32_t c = kUnknowns; c-- > 0;) {
    double v = a[c][kUnknowns];
    for (uint32_t k = c + 1; k < kUnknowns; ++k) v -= a[c][k] * x[k];
    x[c] = diag[c] != 0.0 ? v / diag[c] : 0.0;
  }
  for (uint32_t c = 0; c < kUnknowns; ++c) {
    x[c] *= scale[c];
    if (!std::isfinite(x[c])) return false;
  }
  return true;
}

// N − H (D − 1·cc) = H cc, sines read in units of `unit` = tan(w / 2) of a frequency near the band: every term is about 1 there.
bool fitAround(double unit, std::span<const FitPoint> p, std::span<const Cx> h, SecondOrder& out) noexcept {
  double a[2 * kFitPoints][kUnknowns + 1];
  const double u = 1.0 / unit;
  uint32_t rows = 0;
  for (size_t i = 0; i < p.size(); ++i) {
    const double w = 1.0 / (p[i].cc + p[i].ss * u * u);
    const double cc = p[i].cc * w, cs = p[i].cs * u * w, ss = p[i].ss * u * u * w, re = h[i].real(), im = h[i].imag();
    // (columns n0, n1, n2, d1, d2 | the right side)
    const double real[kUnknowns + 1] = {cc, 0.0, -ss, im * cs, re * ss, re * cc};
    const double imag[kUnknowns + 1] = {0.0, cs, 0.0, -re * cs, im * ss, im * cc};
    std::copy(std::begin(real), std::end(real), a[rows++]);
    std::copy(std::begin(imag), std::end(imag), a[rows++]);
  }
  double x[kUnknowns] = {};
  if (!solve(a, rows, x)) return false;
  // What is rounding beside the others is none (a high pass has no n0: its response far below it would end in noise).
  const double top = std::max({std::fabs(x[0]), std::fabs(x[1]), std::fabs(x[2])});
  for (uint32_t k = 0; k < 3; ++k)
    if (std::fabs(x[k]) < 1e-13 * top) x[k] = 0.0;
  out = {x[0], x[1] * u, x[2] * u * u, x[3] * u, x[4] * u * u};
  return true;
}

}  // namespace

FitPoint fitPoint(double hz, double sampleRate) noexcept {
  const double half = std::numbers::pi * hz / sampleRate, c = std::cos(half), s = std::sin(half);
  return {c * c, c * s, s * s};
}

uint32_t SecondOrder::peak(double sampleRate, double (&hz)[3]) const noexcept {
  if (!(d2 > 0.0)) return 0;
  const double at = 1.0 / std::sqrt(d2), wide = std::clamp(0.5 * std::fabs(d1) * at, 1e-6, 0.5);  // (half of 1 / Q)
  const double toHz = sampleRate / std::numbers::pi;
  hz[0] = std::atan(at) * toHz;
  hz[1] = std::atan(at * (1.0 - wide)) * toHz;
  hz[2] = std::atan(at * (1.0 + wide)) * toHz;
  return 3;
}

std::optional<SecondOrder> fitSecondOrder(std::span<const FitPoint> p, std::span<const Cx> h) noexcept {
  const size_t n = std::min<size_t>({p.size(), h.size(), kFitPoints});
  if (n < 3) return std::nullopt;
  bool constant = true;
  for (size_t i = 0; i < n; ++i) {
    if (!std::isfinite(h[i].real()) || !std::isfinite(h[i].imag())) return std::nullopt;
    constant = constant && std::fabs(h[i].imag()) < 1e-14 && std::fabs(h[i].real() - h[0].real()) <= 1e-14 * std::fabs(h[0].real());
  }
  if (constant) return SecondOrder::constant(h[0].real());
  // Twice: the first says where the band is, the second is made around it.
  SecondOrder f;
  if (!fitAround(0.05, p.first(n), h.first(n), f)) return std::nullopt;
  if (f.d2 > 1e-12 && f.d2 < 1e12)
    if (SecondOrder around; fitAround(1.0 / std::sqrt(f.d2), p.first(n), h.first(n), around)) f = around;
  return f;
}

bool matches(const SecondOrder& f, std::span<const FitPoint> p, std::span<const Cx> h) noexcept {
  for (size_t i = 0; i < std::min(p.size(), h.size()); ++i) {
    const Cx e = f.at(p[i]) - h[i];
    if (!(std::fabs(e.real()) + std::fabs(e.imag()) <= 1e-8 * (1.0 + std::fabs(h[i].real()) + std::fabs(h[i].imag())))) return false;
  }
  return true;
}

}  // namespace pq::graph
