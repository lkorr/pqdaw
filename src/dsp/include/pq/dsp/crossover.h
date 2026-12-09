#pragma once

// MB.1: the Multiband Split's crossover tree (the `crossover` atom, kernels_crossover.cpp; docs/plans/TD.md "MB.1").
// A stereo pair splits into 2 … 5 bands at 1 … 4 crossover frequencies with the filters LHI Audio ST4b uses, every
// section a Simper TPT state-variable filter (g = tan(π·f / fs), so the frequencies may move at audio rate):
//   24 dB/oct  Linkwitz-Riley 4: low = two Butterworth (k = √2) low passes, high = two high passes; low + high is the
//              2nd-order allpass x − 2k·bp of one Butterworth section (the "allpass" below). The first section is
//              shared: one SVF gives the first low and high pass, a second SVF each side finishes it.
//   12 dB/oct  Linkwitz-Riley 2: one SVF with k = 2 (critically damped), low = lp, high = −hp (inverted, so low + high
//              = lp − hp is the 1st-order allpass (1 − s) / (1 + s)).
//   6 dB/oct   a one-pole split: low = the TPT one-pole low pass, high = x − low (low + high = x exactly; no allpass).
// The tree is phase compensated: it splits at the middle crossover first, then each half, and each half passes the
// allpass of every crossover in the other half before it splits further (balanced; kCrossoverPlans in the kernel), so
// every band ends having met each crossover once — as its low or high pass or as its allpass — and the bands sum to
// the product of the allpasses (to the input exactly at 6 dB/oct).
//
// The frequencies are sanitised per sample, in the kernel (not only in a UI): a non-finite one reads its default for
// the band count; each is clamped to [20 Hz, min(20 kHz, 0.49·fs)] and the set is kept strictly increasing with at
// least 1/6 octave between neighbours (pushed up from the lowest, then down from the highest).
//
// Every function here is noexcept and allocation-free: RT-safe.

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace pq::dsp {

inline constexpr uint32_t kCrossoverMinBands = 2;
inline constexpr uint32_t kCrossoverMaxBands = 5;
inline constexpr uint32_t kCrossoverMaxSplits = kCrossoverMaxBands - 1;
inline constexpr double kCrossoverMinHz = 20.0;
inline constexpr double kCrossoverMaxHz = 20000.0;
inline constexpr double kCrossoverSpacing = 1.122462048309373;  // 2^(1/6): the least ratio between neighbours

enum class CrossoverSlope : uint8_t { Db6 = 0, Db12 = 1, Db24 = 2 };

// The slope from the atom's `slope` input in dB/oct: below 9 → 6, below 18 → 12, else (and NaN) 24.
inline CrossoverSlope crossoverSlopeOf(float v) noexcept {  // RT-safe
  if (!(v >= 9.0f)) return std::isnan(v) ? CrossoverSlope::Db24 : CrossoverSlope::Db6;
  return v < 18.0f ? CrossoverSlope::Db12 : CrossoverSlope::Db24;
}

// The band count from the atom's `bands` input (rounded, clamped to 2 … 5; NaN: 3).
inline uint32_t crossoverBandsOf(float v) noexcept {  // RT-safe
  if (!std::isfinite(v)) return 3;
  return static_cast<uint32_t>(std::clamp(std::lround(v), static_cast<long>(kCrossoverMinBands), static_cast<long>(kCrossoverMaxBands)));
}

// The default crossovers of a band count (MB.1): 2 bands 500 Hz; 3: 200 / 2 kHz; 4: 125 / 450 / 3.5 kHz (ST4b's);
// 5: 100 / 400 / 1.5 k / 5 kHz.
inline double crossoverDefaultHz(uint32_t bands, uint32_t i) noexcept {  // RT-safe
  static constexpr double kDefaults[4][4] = {
      {500.0, 0.0, 0.0, 0.0}, {200.0, 2000.0, 0.0, 0.0}, {125.0, 450.0, 3500.0, 0.0}, {100.0, 400.0, 1500.0, 5000.0}};
  bands = std::clamp(bands, kCrossoverMinBands, kCrossoverMaxBands);
  return i < bands - 1 ? kDefaults[bands - 2][i] : 1000.0;
}

// Sanitises the first bands − 1 frequencies in place (see above).
inline void crossoverClamp(double* f, uint32_t bands, double fs) noexcept {  // RT-safe
  const uint32_t n = std::clamp(bands, kCrossoverMinBands, kCrossoverMaxBands) - 1;
  const double hi = std::min(kCrossoverMaxHz, 0.49 * fs);
  for (uint32_t i = 0; i < n; ++i) {
    if (!std::isfinite(f[i])) f[i] = crossoverDefaultHz(bands, i);
    f[i] = std::clamp(f[i], kCrossoverMinHz, hi);
    if (i > 0) f[i] = std::max(f[i], f[i - 1] * kCrossoverSpacing);
  }
  f[n - 1] = std::min(f[n - 1], hi);
  for (uint32_t i = n - 1; i-- > 0;) f[i] = std::min(f[i], f[i + 1] / kCrossoverSpacing);
}

}  // namespace pq::dsp
