#pragma once

// Real FFT for the analysers (T4.6: the spectrum of SPEC §11.1). PX.4: PFFFT's real transform (SSE, ordered output)
// for n ≥ 32 — 3.5 … 5× faster than the radix-2 split-array transform it replaced (CV.1's measurement, bench/RESULTS.md);
// n = 8 / 16 is a direct DFT (its tables made once). Float32 throughout. SW.P8: PFFFT's composite lengths too (n ≥ 32,
// a multiple of 32 of the form 2^a 3^b 5^c: goodSize), and autocorrelate in PFFFT's internal order (no reorders).
//
// Not for the audio thread (the analysis and UI threads run it), but forward() / power() never allocate once
// constructed: the plan, the aligned input / output and PFFFT's work buffer are made by the constructor.

#include <cstdint>
#include <memory>
#include <vector>

#include "pq/core/aligned_buffer.h"

struct PFFFT_Setup;

namespace pq::dsp {

class RealFft {
public:
  // n: a power of two 8 … 65536, or (SW.P8) a PFFFT length 32 … 65536 (validSize). Allocates the plan and scratch.
  explicit RealFft(uint32_t n);
  // Whether n is a length the constructor takes.
  static bool validSize(uint32_t n) noexcept;
  // SW.P8: the shortest valid length ≥ n (n ≤ 65536): a padded transform need not double to the next power of two.
  static uint32_t goodSize(uint32_t n) noexcept;
  ~RealFft();
  RealFft(RealFft&&) noexcept;
  RealFft& operator=(RealFft&&) noexcept;
  RealFft(const RealFft&) = delete;
  RealFft& operator=(const RealFft&) = delete;
  uint32_t size() const noexcept { return n_; }

  // Spectrum of n real samples: re[k], im[k] for k = 0 … n/2 (n/2 + 1 bins each). Unnormalised (X[0] = Σ x).
  void forward(const float* x, float* re, float* im) noexcept;
  // |X[k]|² for k = 0 … n/2 (n/2 + 1 values), or for the first `bins` of them only (the rest of `out` is left as it is).
  void power(const float* x, float* out, uint32_t bins = UINT32_MAX) noexcept;
  // SW.P4: the inverse of a Hermitian spectrum given as forward() returns it (re[k], im[k], k = 0 … n/2; im[0] and
  // im[n/2] ignored) into n real samples, unnormalised (x_i = Σ_k X_k e^(2πiki/n): n × the original). Off-thread
  // callers only when n >= 32 (PFFFT's scratch); RT-safe otherwise as forward().
  void inverse(const float* re, const float* im, float* x) noexcept;
  // SW.P8: n × the circular autocorrelation of x[0 … len) zero-padded to n (len ≤ n): r[lag] = n Σ_i x_i x_(i+lag mod n),
  // lag = 0 … n − 1, as the inverse transform of |X|² — the transforms in PFFFT's internal order, the power taken in
  // place (no reorders, no split arrays). Linear for lag ≤ maxLag when n ≥ len + maxLag. The result is internal
  // storage, valid until the next call on this object. n ≥ 32 only.
  const float* autocorrelate(const float* x, uint32_t len) noexcept;

private:
  // The transform of x into buf_ (PFFFT's ordered layout: [X0, X(n/2), re 1, im 1, re 2, im 2, …]).
  void transform(const float* x) noexcept;

  struct AlignedFree {
    void operator()(float* p) const noexcept;
  };
  struct SetupFree {
    void operator()(PFFFT_Setup* s) const noexcept;
  };
  uint32_t n_ = 0;
  std::unique_ptr<PFFFT_Setup, SetupFree> setup_;      // null for n < 32
  std::unique_ptr<float[], AlignedFree> in_, buf_, work_;  // n floats each, 16-byte aligned
  std::vector<float> cos_, sin_;                       // n < 32: e^(−2πij/n), j < n
};

// The transform of a stereo signal packed as L + iR (pq/dsp/source_analyzer.h): one of these instead of two real ones and the
// interleaving / splitting around them. Eight lanes (AVX2) where PFFFT has four; it takes half its time. Two lengths, those
// that are used.
class ComplexFft {
public:
  explicit ComplexFft(uint32_t n);  // allocates its tables and scratch
  static bool validSize(uint32_t n) noexcept;  // 2048 and 768
  uint32_t size() const noexcept { return n_; }
  // X[k] = Σ z[i] e^(−2πiki/n), k = 0 … n − 1, unnormalised, its real and imaginary parts apart. z: n pairs (re, im). `re` and
  // `im`: n floats each, 32-byte aligned; neither overlaps z. Allocates nothing.
  void forward(const float* z, float* re, float* im) noexcept;

private:
  uint32_t n_ = 0;
  AlignedBuffer<float> work_;           // one transform, its parts apart
  AlignedBuffer<float> first_, later_;  // the factors of the first pass, and of the two after it
};

}  // namespace pq::dsp
