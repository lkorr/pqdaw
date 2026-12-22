// Real FFT (pq/dsp/fft.h).

#include "pq/dsp/fft.h"

#include <pffft/pffft.h>

#include <algorithm>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstring>

namespace pq::dsp {

namespace {
constexpr uint32_t kPffftMin = 32;  // pffft_min_fft_size(PFFFT_REAL)

float* alignedFloats(uint32_t n) { return static_cast<float*>(pffft_aligned_malloc(sizeof(float) * n)); }
}  // namespace

bool RealFft::validSize(uint32_t n) noexcept {
  if (n < 8 || n > 65536) return false;
  if (n < kPffftMin) return std::has_single_bit(n);
  if (n % kPffftMin != 0) return false;
  for (const uint32_t f : {2u, 3u, 5u})
    while (n % f == 0) n /= f;
  return n == 1;
}

uint32_t RealFft::goodSize(uint32_t n) noexcept {
  if (n <= 8) return 8;
  if (n <= kPffftMin) return std::bit_ceil(n);
  // Multiples of 32 up to the next power of two: at most a few hundred candidates, each a handful of divisions.
  const uint32_t top = std::min<uint32_t>(std::bit_ceil(n), 65536);
  for (uint32_t m = (n + kPffftMin - 1) / kPffftMin * kPffftMin; m < top; m += kPffftMin)
    if (validSize(m)) return m;
  return top;
}

void RealFft::AlignedFree::operator()(float* p) const noexcept { pffft_aligned_free(p); }
void RealFft::SetupFree::operator()(PFFFT_Setup* s) const noexcept { pffft_destroy_setup(s); }

RealFft::RealFft(uint32_t n) : n_(n) {
  assert(validSize(n));
  buf_.reset(alignedFloats(n));
  if (n >= kPffftMin) {
    setup_.reset(pffft_new_setup(static_cast<int>(n), PFFFT_REAL));
    in_.reset(alignedFloats(n));
    work_.reset(alignedFloats(n));
    return;
  }
  const double pi = 3.14159265358979323846;
  cos_.resize(n);
  sin_.resize(n);
  for (uint32_t j = 0; j < n; ++j) {
    const double a = -2.0 * pi * static_cast<double>(j) / static_cast<double>(n);
    cos_[j] = static_cast<float>(std::cos(a));
    sin_[j] = static_cast<float>(std::sin(a));
  }
}

RealFft::~RealFft() = default;
RealFft::RealFft(RealFft&&) noexcept = default;
RealFft& RealFft::operator=(RealFft&&) noexcept = default;  // lint-static-ok: a defaulted move assignment, not a static

void RealFft::transform(const float* x) noexcept {
  float* out = buf_.get();
  if (setup_) {
    const float* src = x;
    if ((reinterpret_cast<uintptr_t>(x) & 15u) != 0) {  // PFFFT reads 16-byte aligned SIMD vectors
      std::memcpy(in_.get(), x, sizeof(float) * n_);
      src = in_.get();
    }
    pffft_transform_ordered(setup_.get(), src, out, work_.get(), PFFFT_FORWARD);
    return;
  }
  // n = 8 / 16: the DFT directly, in the same layout.
  const uint32_t h = n_ / 2;
  float x0 = 0.0f, xh = 0.0f;
  for (uint32_t i = 0; i < n_; ++i) {
    x0 += x[i];
    xh += (i & 1u) ? -x[i] : x[i];
  }
  out[0] = x0;
  out[1] = xh;
  for (uint32_t k = 1; k < h; ++k) {
    float r = 0.0f, im = 0.0f;
    for (uint32_t i = 0; i < n_; ++i) {
      const uint32_t j = (k * i) & (n_ - 1);
      r += x[i] * cos_[j];
      im += x[i] * sin_[j];
    }
    out[2 * k] = r;
    out[2 * k + 1] = im;
  }
}

void RealFft::forward(const float* x, float* re, float* im) noexcept {
  transform(x);
  const float* b = buf_.get();
  const uint32_t h = n_ / 2;
  re[0] = b[0];
  im[0] = 0.0f;
  re[h] = b[1];
  im[h] = 0.0f;
  for (uint32_t k = 1; k < h; ++k) {
    re[k] = b[2 * k];
    im[k] = b[2 * k + 1];
  }
}

void RealFft::power(const float* x, float* out) noexcept {
  transform(x);
  const float* b = buf_.get();
  const uint32_t h = n_ / 2;
  out[0] = b[0] * b[0];
  out[h] = b[1] * b[1];
  for (uint32_t k = 1; k < h; ++k) out[k] = b[2 * k] * b[2 * k] + b[2 * k + 1] * b[2 * k + 1];
}

void RealFft::inverse(const float* re, const float* im, float* x) noexcept {
  float* b = buf_.get();
  const uint32_t h = n_ / 2;
  if (setup_) {
    b[0] = re[0];
    b[1] = re[h];
    for (uint32_t k = 1; k < h; ++k) {
      b[2 * k] = re[k];
      b[2 * k + 1] = im[k];
    }
    float* dst = (reinterpret_cast<uintptr_t>(x) & 15u) != 0 ? in_.get() : x;
    pffft_transform_ordered(setup_.get(), b, dst, work_.get(), PFFFT_BACKWARD);
    if (dst != x) std::memcpy(x, dst, sizeof(float) * n_);
    return;
  }
  // n = 8 / 16: the sum directly (cos_ / sin_ hold e^(−2πij/n); the inverse's sine is the negated one).
  for (uint32_t i = 0; i < n_; ++i) {
    float s = re[0] + ((i & 1u) ? -re[h] : re[h]);
    for (uint32_t k = 1; k < h; ++k) {
      const uint32_t j = (k * i) & (n_ - 1);
      s += 2.0f * (re[k] * cos_[j] + im[k] * sin_[j]);
    }
    x[i] = s;
  }
}

const float* RealFft::autocorrelate(const float* x, uint32_t len) noexcept {
  assert(setup_ && len <= n_);
  float* in = in_.get();
  std::memcpy(in, x, sizeof(float) * len);
  std::memset(in + len, 0, sizeof(float) * (n_ - len));
  float* z = buf_.get();
  pffft_transform(setup_.get(), in, z, work_.get(), PFFFT_FORWARD);
  // PFFFT's internal order for a real transform: blocks of 2·S floats (S = its SIMD width, 4 with SSE), S real parts
  // then their S imaginary parts; the first block's lane 0 holds X(0) (real slot) and X(n/2) (imaginary slot), both
  // real (as pffft_zconvolve_accumulate reads them). |X|² in place.
  const auto S = static_cast<uint32_t>(pffft_simd_size());
  const float dc = z[0], ny = z[S];
  for (uint32_t b = 0; b < n_; b += 2 * S) {
    for (uint32_t j = 0; j < S; ++j) {
      const float re = z[b + j], im = z[b + S + j];
      z[b + j] = re * re + im * im;
      z[b + S + j] = 0.0f;
    }
  }
  z[0] = dc * dc;
  z[S] = ny * ny;
  pffft_transform(setup_.get(), z, in, work_.get(), PFFFT_BACKWARD);
  return in;
}

bool ComplexFft::validSize(uint32_t n) noexcept {
  if (n < 16 || n > 65536 || n % 16 != 0) return false;
  for (const uint32_t f : {2u, 3u, 5u})
    while (n % f == 0) n /= f;
  return n == 1;
}

void ComplexFft::AlignedFree::operator()(float* p) const noexcept { pffft_aligned_free(p); }
void ComplexFft::SetupFree::operator()(PFFFT_Setup* s) const noexcept { pffft_destroy_setup(s); }

ComplexFft::ComplexFft(uint32_t n) : n_(n) {
  assert(validSize(n));
  setup_.reset(pffft_new_setup(static_cast<int>(n), PFFFT_COMPLEX));
  work_.reset(alignedFloats(2 * n));
}

ComplexFft::~ComplexFft() = default;

void ComplexFft::forward(const float* z, float* out) noexcept {
  assert(((reinterpret_cast<uintptr_t>(z) | reinterpret_cast<uintptr_t>(out)) & 15u) == 0);
  pffft_transform_ordered(setup_.get(), z, out, work_.get(), PFFFT_FORWARD);
}

}  // namespace pq::dsp
