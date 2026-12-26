// Real FFT (pq/dsp/fft.h).

#include "pq/dsp/fft.h"

#include <immintrin.h>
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

void RealFft::power(const float* x, float* out, uint32_t bins) noexcept {
  transform(x);
  const float* b = buf_.get();
  const uint32_t h = n_ / 2;
  out[0] = b[0] * b[0];
  if (bins > h) out[h] = b[1] * b[1];
  const uint32_t end = std::min(bins, h);
  for (uint32_t k = 1; k < end; ++k) out[k] = b[2 * k] * b[2 * k] + b[2 * k + 1] * b[2 * k + 1];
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

// ---- ComplexFft: Stockham's transform (decimation in frequency), eight lanes, real and imaginary parts apart ----------------
//
// A pass of radix R takes the n = R m points that are left of each of the s transforms side by side: for p < m, q < s
//   out[q + s (R p + k)] = e^(-2 pi i p k / n) * sum over j of in[q + s (p + m j)] e^(-2 pi i j k / R).
// The first (s = 1) runs over eight p at once and turns its 8 x 8 results round; the others run over q. The result is in order.

namespace {

struct V2 {
  __m256 re, im;
};
inline V2 operator+(V2 a, V2 b) noexcept { return {_mm256_add_ps(a.re, b.re), _mm256_add_ps(a.im, b.im)}; }
inline V2 operator-(V2 a, V2 b) noexcept { return {_mm256_sub_ps(a.re, b.re), _mm256_sub_ps(a.im, b.im)}; }
inline V2 operator*(V2 a, V2 w) noexcept {
  return {_mm256_fmsub_ps(a.re, w.re, _mm256_mul_ps(a.im, w.im)), _mm256_fmadd_ps(a.re, w.im, _mm256_mul_ps(a.im, w.re))};
}
// a - i b and a + i b.
inline V2 lessI(V2 a, V2 b) noexcept { return {_mm256_add_ps(a.re, b.im), _mm256_sub_ps(a.im, b.re)}; }
inline V2 plusI(V2 a, V2 b) noexcept { return {_mm256_sub_ps(a.re, b.im), _mm256_add_ps(a.im, b.re)}; }

template <uint32_t R>
__forceinline void butterfly(V2* a) noexcept {
  if constexpr (R == 3) {
    const __m256 half = _mm256_set1_ps(-0.5f), root = _mm256_set1_ps(0.866025403784438647f);
    const V2 s = a[1] + a[2], d = a[1] - a[2], m{_mm256_fmadd_ps(s.re, half, a[0].re), _mm256_fmadd_ps(s.im, half, a[0].im)};
    const V2 r{_mm256_mul_ps(d.re, root), _mm256_mul_ps(d.im, root)};
    a[0] = a[0] + s, a[1] = lessI(m, r), a[2] = plusI(m, r);
  } else if constexpr (R == 4) {
    const V2 b0 = a[0] + a[2], b1 = a[0] - a[2], b2 = a[1] + a[3], b3 = a[1] - a[3];
    a[0] = b0 + b2, a[1] = lessI(b1, b3), a[2] = b0 - b2, a[3] = plusI(b1, b3);
  } else {
    static_assert(R == 8);
    V2 e[4] = {a[0] + a[4], a[1] + a[5], a[2] + a[6], a[3] + a[7]}, o[4] = {a[0] - a[4], a[1] - a[5], a[2] - a[6], a[3] - a[7]};
    const __m256 root = _mm256_set1_ps(0.707106781186547524f);
    // Times e^(-i pi k / 4).
    o[1] = {_mm256_mul_ps(_mm256_add_ps(o[1].re, o[1].im), root), _mm256_mul_ps(_mm256_sub_ps(o[1].im, o[1].re), root)};
    o[3] = {_mm256_mul_ps(_mm256_sub_ps(o[3].im, o[3].re), root), _mm256_mul_ps(_mm256_add_ps(o[3].re, o[3].im), _mm256_sub_ps(_mm256_setzero_ps(), root))};
    // o[2] times -i is left to the additions.
    const V2 p0 = lessI(o[0], o[2]), p1 = plusI(o[0], o[2]), p2 = o[1] + o[3], p3 = o[1] - o[3];
    butterfly<4>(e);
    a[0] = e[0], a[2] = e[1], a[4] = e[2], a[6] = e[3];
    a[1] = p0 + p2, a[5] = p0 - p2, a[3] = lessI(p1, p3), a[7] = plusI(p1, p3);
  }
}

// Rows and columns of 8 x 8 changed over.
__forceinline void turned(const __m256 (&a)[8], float* out) noexcept {
  __m256 t[8], u[8];
  for (uint32_t i = 0; i < 4; ++i) t[2 * i] = _mm256_unpacklo_ps(a[2 * i], a[2 * i + 1]), t[2 * i + 1] = _mm256_unpackhi_ps(a[2 * i], a[2 * i + 1]);
  for (uint32_t i = 0; i < 2; ++i) {
    const __m256* const v = t + 4 * i;
    u[4 * i] = _mm256_shuffle_ps(v[0], v[2], 0x44), u[4 * i + 1] = _mm256_shuffle_ps(v[0], v[2], 0xEE);
    u[4 * i + 2] = _mm256_shuffle_ps(v[1], v[3], 0x44), u[4 * i + 3] = _mm256_shuffle_ps(v[1], v[3], 0xEE);
  }
  for (uint32_t i = 0; i < 4; ++i) {
    _mm256_store_ps(out + 8 * i, _mm256_permute2f128_ps(u[i], u[4 + i], 0x20));
    _mm256_store_ps(out + 8 * (4 + i), _mm256_permute2f128_ps(u[i], u[4 + i], 0x31));
  }
}

// The first pass: interleaved input, radix 8. `w`: per eight p the seven factors of theirs.
void firstPass(const float* z, uint32_t m, const float* w, float* re, float* im) noexcept {
  for (uint32_t p = 0; p < m; p += 8, w += 7 * 16) {
    V2 a[8];
    for (uint32_t j = 0; j < 8; ++j) {
      const float* const at = z + 2 * (size_t{p} + size_t{m} * j);
      const __m256 x = _mm256_loadu_ps(at), y = _mm256_loadu_ps(at + 8);
      const __m256 lo = _mm256_permute2f128_ps(x, y, 0x20), hi = _mm256_permute2f128_ps(x, y, 0x31);
      a[j] = {_mm256_shuffle_ps(lo, hi, 0x88), _mm256_shuffle_ps(lo, hi, 0xDD)};
    }
    butterfly<8>(a);
    __m256 r[8] = {a[0].re}, i[8] = {a[0].im};
    for (uint32_t k = 1; k < 8; ++k) {
      const V2 v = a[k] * V2{_mm256_load_ps(w + 16 * (k - 1)), _mm256_load_ps(w + 16 * (k - 1) + 8)};
      r[k] = v.re, i[k] = v.im;
    }
    turned(r, re + 8 * size_t{p}), turned(i, im + 8 * size_t{p});
  }
}

// One of the others. `w`: per p the R - 1 factors (re, im); null: they are 1 (the last pass, m = 1).
template <uint32_t R>
void pass(const float* re, const float* im, uint32_t m, uint32_t s, const float* w, float* outRe, float* outIm) noexcept {
  const size_t in = size_t{s} * m;
  for (uint32_t p = 0; p < m; ++p) {
    V2 f[R];
    if (w != nullptr)
      for (uint32_t k = 1; k < R; ++k, w += 2) f[k] = {_mm256_broadcast_ss(w), _mm256_broadcast_ss(w + 1)};
    const float *const xr = re + size_t{s} * p, *const xi = im + size_t{s} * p;
    float *const yr = outRe + size_t{s} * R * p, *const yi = outIm + size_t{s} * R * p;
    for (uint32_t q = 0; q < s; q += 8) {
      V2 a[R];
      for (uint32_t j = 0; j < R; ++j) a[j] = {_mm256_load_ps(xr + in * j + q), _mm256_load_ps(xi + in * j + q)};
      butterfly<R>(a);
      if (w != nullptr)
        for (uint32_t k = 1; k < R; ++k) a[k] = a[k] * f[k];
      for (uint32_t k = 0; k < R; ++k) _mm256_store_ps(yr + size_t{s} * k + q, a[k].re), _mm256_store_ps(yi + size_t{s} * k + q, a[k].im);
    }
  }
}

constexpr size_t kApart = 144;  // floats between the two halves of the scratch: not at the same place of a page (4K aliasing)

}  // namespace

bool ComplexFft::validSize(uint32_t n) noexcept { return n == 2048 || n == 768; }

ComplexFft::ComplexFft(uint32_t n) : n_(n), work_(size_t{2} * n + kApart) {
  assert(validSize(n));
  const uint32_t m = n / 8, m2 = m / 8, third = n == 2048 ? 8 : 4, m3 = m2 / third;
  first_ = AlignedBuffer<float>(size_t{2} * 7 * m);
  later_ = AlignedBuffer<float>(size_t{2} * (7 * m2 + (third - 1) * m3));
  const auto factor = [](uint32_t p, uint32_t k, uint32_t of) { return -2.0 * 3.14159265358979323846 * static_cast<double>(p) * k / of; };
  for (uint32_t p = 0; p < m; ++p)
    for (uint32_t k = 1; k < 8; ++k) {
      float* const at = first_.data() + 7 * 16 * size_t{p / 8} + 16 * size_t{k - 1} + p % 8;
      at[0] = static_cast<float>(std::cos(factor(p, k, n))), at[8] = static_cast<float>(std::sin(factor(p, k, n)));
    }
  float* w = later_.data();
  const auto put = [&](uint32_t left, uint32_t radix) {
    for (uint32_t p = 0; p < left / radix; ++p)
      for (uint32_t k = 1; k < radix; ++k, w += 2) w[0] = static_cast<float>(std::cos(factor(p, k, left))), w[1] = static_cast<float>(std::sin(factor(p, k, left)));
  };
  put(m, 8), put(m2, third);
}

void ComplexFft::forward(const float* z, float* re, float* im) noexcept {
  assert(((reinterpret_cast<uintptr_t>(re) | reinterpret_cast<uintptr_t>(im)) & 31u) == 0);
  // To and fro between the scratch and the output: with the factors all of it stays in the first level cache.
  float *const a = work_.data(), *const b = a + n_ + kApart;
  const uint32_t m = n_ / 8, m2 = m / 8;
  const float *const w = later_.data(), *const w3 = w + size_t{2} * 7 * m2;
  firstPass(z, m, first_.data(), a, b);
  pass<8>(a, b, m2, 8, w, re, im);
  if (n_ == 2048) {
    pass<8>(re, im, 4, 64, w3, a, b);
    pass<4>(a, b, 1, 512, nullptr, re, im);
  } else {
    pass<4>(re, im, 3, 64, w3, a, b);
    pass<3>(a, b, 1, 256, nullptr, re, im);
  }
}

}  // namespace pq::dsp
