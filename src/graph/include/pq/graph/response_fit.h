#pragma once

// VS.45 (eqface_grid): a response that is one second-order section, found from a few of its values.
//
// A filter band — whatever circuit makes it — is linear with two states at most: H is a quotient of two quadratics in s = j tan(w / 2)
// with real coefficients, five numbers. LinearResponse::evaluate solves the circuit at every frequency it is asked for (~0.15 us each); five
// numbers solved from five of them give the other ~1500 a display draws at a few ns each, to rounding. Nothing here knows what the circuit
// is: the caller checks the section against values it was NOT made from (matches), and anything else — more states, a delay, an oversample
// region — leaves its mark on them far from where it acts, does not match, and is evaluated point by point as before.
//
// Pure math: no allocation, no exceptions.

#include <complex>
#include <cstdint>
#include <optional>
#include <span>

namespace pq::graph {

// A frequency as the section reads it: cos² (w/2), cos sin, sin² (finite at the Nyquist frequency too).
struct FitPoint {
  double cc = 1.0, cs = 0.0, ss = 0.0;
};
FitPoint fitPoint(double hz, double sampleRate) noexcept;

// H = (n0 cc − n2 ss + j n1 cs) / (cc − d2 ss + j d1 cs).
struct SecondOrder {
  double n0 = 0.0, n1 = 0.0, n2 = 0.0, d1 = 0.0, d2 = -1.0;  // (the defaults: 0 everywhere)

  std::complex<double> at(const FitPoint& p) const noexcept {
    const double a = n0 * p.cc - n2 * p.ss, b = n1 * p.cs, c = p.cc - d2 * p.ss, d = d1 * p.cs, r = 1.0 / (c * c + d * d);
    return {(a * c + b * d) * r, (b * c - a * d) * r};
  }
  static SecondOrder constant(double h) noexcept { return {h, 0.0, -h, 0.0, -1.0}; }
  bool zero() const noexcept { return n0 == 0.0 && n1 == 0.0 && n2 == 0.0; }
  // Where it is sharpest, in Hz: its pole's frequency and one half-width to either side (0: it has none there).
  uint32_t peak(double sampleRate, double (&hz)[3]) const noexcept;
};

// At most this many values are read.
inline constexpr uint32_t kFitPoints = 8;
// The section through the values `h` at `p` (at least three of them); null: they are not finite, or no section comes near them.
std::optional<SecondOrder> fitSecondOrder(std::span<const FitPoint> p, std::span<const std::complex<double>> h) noexcept;

// Whether `f` gives `h` at `p`, to 1e−8 of 1 + |H| (under 0.0000002 dB where a display draws it).
bool matches(const SecondOrder& f, std::span<const FitPoint> p, std::span<const std::complex<double>> h) noexcept;

}  // namespace pq::graph
