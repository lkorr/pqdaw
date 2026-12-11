#pragma once

// The Kaiser window and the analysers' leakage mask (private to pq_dsp; AU.1: one copy, used by the resampler, the
// band-limit residuals, the stereo meters, the spectrogram and the stereo cloud). Allocation-free; called where
// tables and frames are built, not per sample.

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace pq::dsp::detail {

// The modified Bessel functions I0 and I1 by their power series, to double precision.
inline double besselI0(double x) noexcept {
  double sum = 1.0, term = 1.0;
  const double q = x * x * 0.25;
  for (int k = 1; k < 500; ++k) {
    term *= q / (static_cast<double>(k) * k);
    sum += term;
    if (term <= sum * 1e-17) break;
  }
  return sum;
}
inline double besselI1(double x) noexcept {
  if (std::fabs(x) < 1e-30) return 0.0;
  double sum = 1.0, term = 1.0;
  const double q = x * x * 0.25;
  for (int k = 1; k < 500; ++k) {
    term *= q / (static_cast<double>(k) * (k + 1));
    sum += term;
    if (term <= sum * 1e-17) break;
  }
  return sum * x * 0.5;
}

// The Kaiser window of shape `beta` at sample i of an n-sample frame (x = 2i/n − 1), h, and its derivative dh/di.
inline void kaiserWindow(uint32_t i, uint32_t n, double beta, double& h, double& dh) noexcept {
  const double den = besselI0(beta);
  const double x = 2.0 * static_cast<double>(i) / static_cast<double>(n) - 1.0;
  const double r2 = 1.0 - x * x, sq = std::sqrt(std::max(0.0, r2));
  h = besselI0(beta * sq) / den;
  dh = r2 > 1e-14 ? besselI1(beta * sq) * (-beta * x / sq) * (2.0 / static_cast<double>(n)) / den : 0.0;
}

// The sidelobe leakage envelope of a frame's power spectrum p[0 … bins) (PQ Meter: a windowed float FFT of one sine
// dusts every bin at −78 … −112 dB; a point below the envelope of the frame's own strong bins describes the window, not
// the signal), into mask: a max pyramid, level l attributing the block maxima up to ~2^l bins away with the deduction
// max(58, 36 + 20·log10 2^l) dB (power), i.e. min(10^−5.8, 10^−3.6 · 4^−l). lvl: `bins` floats of scratch.
inline void leakageMask(const float* p, uint32_t bins, float* mask, float* lvl) noexcept {
  constexpr float kNear = 1.58489319e-6f;  // 10^−5.8
  std::fill_n(mask, bins, 0.0f);
  std::copy_n(p, bins, lvl);
  float far = 2.51188643e-4f;  // 10^−3.6 · 4^−l
  uint32_t nb = bins;
  for (uint32_t l = 0; nb != 0; ++l, far *= 0.25f) {
    const float attn = std::min(kNear, far);
    for (uint32_t k = 0; k < bins; ++k) {
      const uint32_t j = k >> l;
      float m = lvl[j];
      if (j > 0) m = std::max(m, lvl[j - 1]);
      if (j + 1 < nb) m = std::max(m, lvl[j + 1]);
      mask[k] = std::max(mask[k], m * attn);
    }
    if (nb == 1) break;
    const uint32_t nb2 = (nb + 1) / 2;
    for (uint32_t j = 0; j < nb2; ++j) lvl[j] = std::max(lvl[2 * j], 2 * j + 1 < nb ? lvl[2 * j + 1] : 0.0f);
    nb = nb2;
  }
}

}  // namespace pq::dsp::detail
