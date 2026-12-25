#pragma once

// VS.53: the dB of a curve that is drawn, eight points at a time: the exponent of the power and a polynomial in its mantissa in place of a
// logarithm. Within 0.0002 dB (tests/views/test_eq_displays.cpp).

#include <immintrin.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>

namespace pq::views::panel {

inline constexpr float kCurveFloorDb = -180.0f;

// 10 · log10 of each, for powers that are normal floats above 0.
inline __m256 curveDb(__m256 power) noexcept {
  const __m256i bits = _mm256_castps_si256(power);
  const __m256 e = _mm256_cvtepi32_ps(_mm256_sub_epi32(_mm256_srli_epi32(bits, 23), _mm256_set1_epi32(127)));
  const __m256 one = _mm256_set1_ps(1.0f);
  const __m256 m = _mm256_or_ps(_mm256_castsi256_ps(_mm256_and_si256(bits, _mm256_set1_epi32(0x007FFFFF))), one);
  // log2 of 1 … 2: (m − 1)(1 + (m − 2)(c0 + c1 m + c2 m² + c3 m³)): exact at both ends, so nothing jumps from one octave to the next.
  __m256 c = _mm256_fmadd_ps(_mm256_set1_ps(0.04514905f), m, _mm256_set1_ps(-0.28387381f));
  c = _mm256_fmadd_ps(c, m, _mm256_set1_ps(0.69947988f));
  c = _mm256_fmadd_ps(c, m, _mm256_set1_ps(-0.90267216f));
  const __m256 l = _mm256_mul_ps(_mm256_sub_ps(m, one), _mm256_fmadd_ps(_mm256_sub_ps(m, _mm256_set1_ps(2.0f)), c, one));
  return _mm256_mul_ps(_mm256_add_ps(e, l), _mm256_set1_ps(3.01029996f));
}

// |h[k · stride]|² in dB for k = 0 … n − 1, not below kCurveFloorDb. Where h is not finite (a singular point) the value before it stays.
inline void curveDb(const std::complex<double>* h, size_t stride, uint32_t n, float* out) noexcept {
  const auto* p = reinterpret_cast<const double*>(h);
  const size_t s = 2 * stride;
  float last = 0.0f;
  uint32_t k = 0;
  for (; k + 8 <= n; k += 8, p += 8 * s) {
    const auto four = [&](const double* q) {
      const __m256d a = _mm256_insertf128_pd(_mm256_castpd128_pd256(_mm_loadu_pd(q)), _mm_loadu_pd(q + 2 * s), 1);
      const __m256d b = _mm256_insertf128_pd(_mm256_castpd128_pd256(_mm_loadu_pd(q + s)), _mm_loadu_pd(q + 3 * s), 1);
      return _mm256_cvtpd_ps(_mm256_hadd_pd(_mm256_mul_pd(a, a), _mm256_mul_pd(b, b)));  // 0 1 2 3
    };
    const __m256 power = _mm256_insertf128_ps(_mm256_castps128_ps256(four(p)), four(p + 4 * s), 1);
    // (False for what is not a number, and for what is infinite.)
    const __m256 finite = _mm256_cmp_ps(power, _mm256_set1_ps(1e38f), _CMP_LT_OQ);
    _mm256_storeu_ps(out + k, curveDb(_mm256_max_ps(power, _mm256_set1_ps(1e-18f))));
    if (const int ok = _mm256_movemask_ps(finite); ok != 0xFF)
      for (uint32_t j = 0; j < 8; ++j)
        if ((ok & (1 << j)) == 0) out[k + j] = k + j > 0 ? out[k + j - 1] : 0.0f;
  }
  if (k > 0) last = out[k - 1];
  for (; k < n; ++k, p += s) {
    const double a = p[0] * p[0] + p[1] * p[1];
    out[k] = last = a < 1e38 ? static_cast<float>(10.0 * std::log10(std::max(a, 1e-18))) : last;
  }
}

}  // namespace pq::views::panel
