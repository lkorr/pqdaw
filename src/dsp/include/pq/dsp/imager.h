#pragma once

// The Stereo Imager's L / R EQ design (SI.1; docs/plans/SI.md, ARCHITECTURE "Stereo Imager"): a drawn PAN CURVE — a
// pan position p(f) ∈ [−1, +1] over log frequency — turned into a pair of FIR filters, one per channel, that the
// `convolve` atom's engine runs (pq/dsp/convolve.h ConvEngine: a stereo IR, left with left, right with right; NOT
// energy-normalised: the gains below are the IR's).
//
// ---- The curve ---------------------------------------------------------------------------------------------------------
// NODES {freq (Hz, kImagerMinHz … kImagerMaxHz), pan (−1 left … +1 right)}, at most kImagerMaxNodes, strictly ascending
// in freq (sanitiseImagerNodes). p(f) is the monotone cubic (Fritsch–Carlson: no overshoot between nodes) through them
// over x = ln f, flat beyond the end nodes; no nodes: p = 0; one node: its pan everywhere.
//   p_eff(f) = clamp(scale · p(f), −1, 1)                    scale −2 … +2 (the face's −200 … +200 %; negative mirrors)
//   boost on  (constant power, cut + boost): gL = √2·cos((p_eff + 1)·π/4), gR = √2·sin((p_eff + 1)·π/4)
//             (centre: 0 dB both; full pan: +3.01 dB / the floor; gL² + gR² = 2 above the floor)
//   boost off (cut only): the same ratio gL : gR, the louder side exactly 1 (0 dB), the other min / max
//   either way a gain below kImagerFloorDb (−48 dB) is the floor.
//
// ---- The filters -------------------------------------------------------------------------------------------------------
// h = imagerLatencyFrames(rate) = round(kImagerLatencySeconds · rate) (1023 at 48 kHz, 940 at 44.1 kHz), N = 2h + 1 taps.
//   Linear   frequency sampling: the gains on a grid of M = bit_ceil(8N) bins, the real inverse transform (a zero-phase
//            response), its taps −h … h under a Hann window: a symmetric (type I) FIR per channel, both delayed by
//            exactly h frames — L and R stay phase-aligned, so a mono sum only changes level. Latency h (what the
//            `imager_eq` engine reports: pq/meta/imager.h).
//   Minimum  the minimum-phase FIR with the Linear design's magnitudes (homomorphic: the real cepstrum of log |H| on
//            the M grid folded onto its causal part, exponentiated), its first N taps with a short fade at the end.
//            Zero latency.
// The window smooths the drawn gains over ≈ 4 · rate / N Hz (≈ 94 Hz at any rate): features narrower than that, and
// everything below ≈ 100 Hz, are approximated (tests/dsp/test_imager.cpp states the measured error).
// A FLAT curve (p_eff = 0 everywhere: no nodes, scale 0, every pan 0) is exact: Minimum the one-tap identity (the
// engine passes its input through bit for bit), Linear a pure delay of h.
//
// ---- Scale (BR.AA) --------------------------------------------------------------------------------------------------------
// Scale is a RUNTIME value (the Imager EQ engine's `scale` input: modulated, automated, no re-design when it moves). The
// link designs a FAMILY once per curve (designImagerFamily): the pair at every scale of a grid s_j = −2 + j·step
// (imagerFamilyStep: 1/4 Linear, 1/8 Minimum), as a pq/dsp/convolve.h ConvFamily the engine blends between: the
// scale's grid position x = (s + 2) / step (imagerFamilyPos) picks entry ⌊x⌋ and the next, weighted by the fraction.
// Exact at the grid scales (100 % among them: one filter runs). Between two, Linear's zero-phase pairs blend their
// gains linearly in s: a band's image position (R² − L²)/(R² + L²) within 0.01 of the exact law's and its level within
// 0.08 dB (tests/dsp/test_imager.cpp). Minimum-phase pairs of different magnitudes differ in PHASE, so a blend of two
// partly cancels: at a 1/4 grid a band could land 0.4 off; at 1/8 the phases are close enough (within 0.013, 0.1 dB) —
// hence the finer grid. Only the scales 0 … 2 are designed: the law is mirror-symmetric (gains(−p) = gains(p) with L
// and R exchanged: boost on and off, the floor too), so −s is the +s pair with its channels swapped (an entry flag, no
// kernel). Scale 0 is the identity (Linear: a unit impulse at h; Minimum: at 0), padded to N taps like every member
// (one layout: a family's kernels must match). A flat curve (every pan 0) is no family: one unit-impulse kernel, the
// pure delay / copy of before, whatever the scale. Design: 8 pairs Linear, 16 Minimum (bench/RESULTS.md BR.AA).
//
// Not RT code (designImager allocates; ≈ a few FFTs of M doubles): the playback link runs it off the audio threads.

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "pq/dsp/convolve.h"

namespace pq::dsp {

inline constexpr uint32_t kImagerMaxNodes = 64;
inline constexpr double kImagerMinHz = 20.0, kImagerMaxHz = 20000.0;
inline constexpr double kImagerFloorDb = -48.0;
inline constexpr double kImagerMinScale = -2.0, kImagerMaxScale = 2.0;
inline constexpr double kImagerLatencySeconds = 1023.0 / 48000.0;  // the Linear mode's delay (≈ 21.3 ms)
// The swap of a re-designed pair (ConvEngine::setSwap): the new engine first runs unheard for its warm-up (Linear: its
// delay + kImagerWarmFrames; Minimum: kImagerWarmFrames), then a LINEAR crossfade (the two outputs are nearly the same
// signal: an equal-power fade would bump) over kImagerFadeFrames.
inline constexpr uint32_t kImagerWarmFrames = 256;
inline constexpr uint32_t kImagerFadeFrames = 1024;

enum class ImagerMode : uint8_t { Linear = 0, Minimum = 1 };

struct ImagerNode {
  double freq = 1000.0;  // Hz
  double pan = 0.0;      // −1 … +1
  friend bool operator==(const ImagerNode&, const ImagerNode&) = default;
};

struct ImagerCurve {
  std::vector<ImagerNode> nodes;  // sanitised (sanitiseImagerNodes)
  bool boost = true;
  friend bool operator==(const ImagerCurve&, const ImagerCurve&) = default;
};

// Clamps every node into range (a non-finite one is dropped), sorts by freq, of nodes less than 0.01 % apart in freq
// keeps the last, and keeps at most kImagerMaxNodes (the lowest). Not RT-safe.
void sanitiseImagerNodes(std::vector<ImagerNode>& nodes);

// p(f) of sanitised nodes. RT-safe (no allocation), O(nodes).
double imagerPan(std::span<const ImagerNode> nodes, double hz) noexcept;
// p_eff(f) at `scale`.
double imagerPanEff(const ImagerCurve& c, double scale, double hz) noexcept;

struct ImagerGains {
  double l = 1.0, r = 1.0;
};
// The channel gains at pan position pEff ∈ [−1, 1] (see "The curve"). RT-safe.
ImagerGains imagerGains(double pEff, bool boost) noexcept;

// SI.7: what Mono Low and Mono High (Hz; the `side_band` atom, pq/dsp/atoms.h) leave of the side at `hz`, 0 … 1: the LR4
// high-pass at `lo` times the LR4 low-pass at `hi` (k⁴ / (1 + k⁴) each; the analogue ones: the atom's fall faster close to
// Nyquist) times the fade where the two meet; 1 with both off. In phase with the mid, so a real gain. For the faces.
double sideBandGain(double hz, double lo, double hi) noexcept;

// True when p is 0 at every frequency (every node's pan 0, or none): flat at any scale.
bool imagerFlat(const ImagerCurve& c) noexcept;

uint32_t imagerLatencyFrames(double rate) noexcept;  // h
uint32_t imagerTaps(double rate) noexcept;           // N = 2h + 1

struct ImagerDesign {
  ConvIr ir;             // 2 channels (L, R), ≤ N taps, at `rate`
  uint32_t latency = 0;  // frames: h (Linear), 0 (Minimum)
  bool flat = false;
};
// The pair at one scale (flat when the curve or the scale is). Not RT-safe. `rate` > 0.
ImagerDesign designImager(const ImagerCurve& curve, double scale, ImagerMode mode, double rate);

// BR.AA: the family over Scale (see "Scale"). Not RT-safe.
inline constexpr double imagerFamilyStep(ImagerMode mode) noexcept { return mode == ImagerMode::Minimum ? 0.125 : 0.25; }
inline constexpr uint32_t imagerFamilyEntries(ImagerMode mode) noexcept {
  return static_cast<uint32_t>((kImagerMaxScale - kImagerMinScale) / imagerFamilyStep(mode)) + 1u;  // 17, 33
}
// The family position of scale `s` (clamped to −2 … 2). RT-safe.
inline float imagerFamilyPos(double s, ImagerMode mode) noexcept {
  const double c = s < kImagerMinScale ? kImagerMinScale : s > kImagerMaxScale ? kImagerMaxScale : s;
  return static_cast<float>((c - kImagerMinScale) / imagerFamilyStep(mode));
}
struct ImagerFamily {
  std::shared_ptr<const ConvFamily> family;  // flat: one entry (the unit impulse); else imagerFamilyEntries(mode)
  uint32_t latency = 0;
  bool flat = false;
};
ImagerFamily designImagerFamily(const ImagerCurve& curve, ImagerMode mode, double rate);

}  // namespace pq::dsp
