#pragma once

// VS.11 (docs/plans/VS.md): what makes an EQ band DYNAMIC. The band's filter stays the `svf` atom, designed at the band's
// Gain: the most it does. The atom `band_dynamics` (kernels_band_dynamics.cpp) hears a signal and gives the SHARE s of that
// filter which is applied, 0 … 1; the band's output is x + s · (svf(x) − x). Nothing about the filter moves with the level, so no
// coefficient is designed for it, and at s = 0 the band is its input.
//
// Response: H_now = 1 + s · (H − 1), H the full filter's. At a bell's centre and on a shelf's own side H is the real gain G
// (= 10^(Gain / 20)), so there the band's gain is exactly 1 + s · (G − 1): s is chosen so that this is the law's gain. In between
// a bell keeps the full band's width; a shelf keeps its corner.
//
// The law (static; bandDynamicsActionDb): over = level − Threshold, through the Compressor's soft knee of kBandDynamicsKneeDb;
//   action = (1 − 1 / Ratio) · over  dB, at most |Gain|
// towards Gain's sign: a cut deepens, a boost grows. The follower runs on the action (the Compressor's "Log"): one pole, Attack
// while it rises, Release while it falls, 63 % of a step after that time.
//
// The level: the signal through a two-pole filter that fits the band (a bell: the band-pass at its frequency and Q; a shelf: the
// low- or high-pass at its corner, Butterworth, which is its own side), as the PEAK a sine there would have, in dB of full scale;
// the louder of the two channels counts: the largest |k · bp| (|lp|, |hp|) of the last bandDynamicsHoldSeconds, at least half a
// wave, so for a sine it stands still (a fast attack on a 60 Hz bass does not modulate the gain at 120 Hz), and falls that
// much later than the sound. (Not the bell's quadrature reading bp² − hp · lp, which would need no hold: hp passes everything
// above the band and lp everything below it, so a bass and a hi-hat multiply to a level where the band itself is empty.)
//
// Control rate: the level is the largest of kBandDynamicsStep frames; then the law, the follower and s once, and s runs on a
// line over the next kBandDynamicsStep frames. So s follows the sound with a delay of 4 to 12 frames of the node's rate, and the
// audio has none.

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace pq::dsp {

inline constexpr uint32_t kBandDynamicsStep = 8;       // frames per control step (a divisor of a vector of 8 frames)
inline constexpr double kBandDynamicsKneeDb = 6.0;     // the knee's width, centred on Threshold
inline constexpr double kBandDynamicsFloorDb = -120.0;  // the level of silence
inline constexpr double kBandDynamicsLowestHz = 33.0;   // a low shelf's level stands still down to here
inline constexpr double kBandDynamicsMinGainDb = 0.01;  // |Gain| below this: the band is its input, s = 0

// The action in dB (≥ 0) at `levelDb`; NaN anywhere: 0. RT-safe.
inline double bandDynamicsActionDb(double levelDb, double thresholdDb, double ratio, double gainDb) noexcept {
  const double over = levelDb - thresholdDb, w = kBandDynamicsKneeDb;
  if (!(over > -0.5 * w) || !(ratio > 1.0)) return 0.0;
  const double k = std::min(over + 0.5 * w, w);
  const double a = (1.0 - 1.0 / ratio) * (k * k / (2.0 * w) + std::max(0.0, over - 0.5 * w));
  return std::min(a, std::fabs(gainDb));
}
// The share of the full filter that gives `actionDb` (0 … |Gain|) towards `gainDb`. RT-safe.
inline double bandDynamicsShare(double actionDb, double gainDb) noexcept {
  const double g = std::fabs(gainDb);
  if (!(g >= kBandDynamicsMinGainDb) || !(actionDb > 0.0)) return 0.0;
  if (actionDb >= g) return 1.0;
  const double sign = gainDb < 0.0 ? -1.0 : 1.0;
  return (std::pow(10.0, sign * actionDb / 20.0) - 1.0) / (std::pow(10.0, gainDb / 20.0) - 1.0);
}
// The gain in dB a band of `gainDb` applies at `share` (the inverse; what a display writes). RT-safe.
inline double bandDynamicsGainDb(double share, double gainDb) noexcept {
  const double s = std::isfinite(share) ? std::clamp(share, 0.0, 1.0) : 0.0;
  return s == 0.0 ? 0.0 : 20.0 * std::log10(1.0 + s * (std::pow(10.0, gainDb / 20.0) - 1.0));
}

// Which filter the level is heard through, by the band's svf mode (svf_design.h): 4 bell, 5 low shelf, 6 high shelf.
enum class BandHears : uint8_t { Bell, Low, High };
constexpr BandHears bandHears(uint32_t svfMode) noexcept {
  return svfMode == 5 ? BandHears::Low : svfMode == 6 ? BandHears::High : BandHears::Bell;
}
// How long a peak is held (at least; at most 4/3 of it): half a wave of the lowest frequency it is read for, a low shelf's
// fixed, a bell's and a high shelf's an octave under its frequency. RT-safe.
inline double bandDynamicsHoldSeconds(BandHears band, double cutoffHz) noexcept {
  const double hz = std::isfinite(cutoffHz) ? cutoffHz : 1000.0;
  return 0.5 / (band == BandHears::Low ? kBandDynamicsLowestHz : std::max(0.5 * hz, kBandDynamicsLowestHz));
}
// The power of that filter at `hz`, for a detector running at `sampleRate` (what a level measured elsewhere is weighed with:
// a print's rows). The same bilinear filter as the kernel's. RT-safe.
double bandHearsPower(BandHears band, double hz, double cutoffHz, double q, double sampleRate) noexcept;

}  // namespace pq::dsp
