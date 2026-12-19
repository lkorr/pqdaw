#pragma once

// Real FFT for the analysers (T4.6: the spectrum of SPEC §11.1). PX.4: PFFFT's real transform (SSE, ordered output)
// for n ≥ 32 — 3.5 … 5× faster than the radix-2 split-array transform it replaced (CV.1's measurement, bench/RESULTS.md);
// n = 8 / 16 is a direct DFT (its tables made once). Float32 throughout.
//
// Not for the audio thread (the analysis and UI threads run it), but forward() / power() never allocate once
// constructed: the plan, the aligned input / output and PFFFT's work buffer are made by the constructor.

#include <cstdint>
#include <memory>
#include <vector>

struct PFFFT_Setup;

namespace pq::dsp {

class RealFft {
public:
  // n: a power of two, 8 … 65536. Allocates the plan and scratch.
  explicit RealFft(uint32_t n);
  ~RealFft();
  RealFft(RealFft&&) noexcept;
  RealFft& operator=(RealFft&&) noexcept;
  RealFft(const RealFft&) = delete;
  RealFft& operator=(const RealFft&) = delete;
  uint32_t size() const noexcept { return n_; }

  // Spectrum of n real samples: re[k], im[k] for k = 0 … n/2 (n/2 + 1 bins each). Unnormalised (X[0] = Σ x).
  void forward(const float* x, float* re, float* im) noexcept;
  // |X[k]|² for k = 0 … n/2 (n/2 + 1 values).
  void power(const float* x, float* out) noexcept;
  // SW.P4: the inverse of a Hermitian spectrum given as forward() returns it (re[k], im[k], k = 0 … n/2; im[0] and
  // im[n/2] ignored) into n real samples, unnormalised (x_i = Σ_k X_k e^(2πiki/n): n × the original). Off-thread
  // callers only when n >= 32 (PFFFT's scratch); RT-safe otherwise as forward().
  void inverse(const float* re, const float* im, float* x) noexcept;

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

}  // namespace pq::dsp
