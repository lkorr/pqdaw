// Real FFT (pq/dsp/fft.h).

#include "pq/dsp/fft.h"

#include <pffft/pffft.h>

#include <bit>
#include <cassert>
#include <cmath>
#include <cstring>

namespace pq::dsp {

namespace {
constexpr uint32_t kPffftMin = 32;  // pffft_min_fft_size(PFFFT_REAL)

float* alignedFloats(uint32_t n) { return static_cast<float*>(pffft_aligned_malloc(sizeof(float) * n)); }
}  // namespace

void RealFft::AlignedFree::operator()(float* p) const noexcept { pffft_aligned_free(p); }
void RealFft::SetupFree::operator()(PFFFT_Setup* s) const noexcept { pffft_destroy_setup(s); }

RealFft::RealFft(uint32_t n) : n_(n) {
  assert(std::has_single_bit(n) && n >= 8 && n <= 65536);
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

}  // namespace pq::dsp
