#pragma once

// MC.1: the law of the `level_gain` atom (kernels_level_gain.cpp): one band of the Multiband Compressor. Two stages on ONE level:
//
//   level   L, dB: the louder channel's square per frame; Peak: the largest of a control step, RMS: a one-pole mean of
//           kLevelGainRmsSeconds
//   above   aboveSlope · knee(L − above)   dB   (−1 … 0: compressed, −1 a limiter; > 0: expanded)
//   below   belowSlope · knee(below − L)   dB   (0 … 1: UPWARD compression, 1: everything under the threshold comes up to it;
//           < 0: expanded downward, a gate)
//   gain    amount · (above + below)
//
// A slope is what the level's change does to the gain: output slope = 1 + aboveSlope over the upper threshold and 1 − belowSlope
// under the lower one, so the ratio is 1 / (1 − |slope|) for a compressing one.
//
// Upward gain is bounded: a stage gives at most kLevelGainMaxDb, and it fades to 0 dB between kLevelGainFadeDb (whole) and
// kLevelGainFloorDb (none), so noise near silence is not lifted without end, silence stays silence and the state comes to rest.
//
// Each stage has its own follower (one pole on its dB). ATTACK is the way the sound gets louder: above it runs while the stage
// grows, below while it shrinks; RELEASE the other way. So a hit pulls the lift out as fast as it pushes the upper stage in.
//
// Control rate: level, law, followers and gain once per kLevelGainStep frames; the gain runs on a line over the next step.

#include <algorithm>
#include <cstdint>

namespace pq::dsp {

inline constexpr uint32_t kLevelGainStep = 8;          // frames per control step (one vector)
inline constexpr double kLevelGainRmsSeconds = 0.010;  // the mean's time constant
inline constexpr float kLevelGainMaxDb = 36.0f;        // the most a stage lifts
inline constexpr float kLevelGainMinDb = -70.0f;       // the most a stage lowers
inline constexpr float kLevelGainFadeDb = -80.0f;      // the level from which a stage works in full
inline constexpr float kLevelGainFloorDb = -100.0f;    // the level under which it does nothing

// The soft knee: how far `over` (dB past the threshold) counts, `width` dB wide round the threshold. RT-safe.
inline float levelGainKnee(float over, float width) noexcept {
  const float k = std::clamp(over + 0.5f * width, 0.0f, width);
  return k * k * (0.5f / std::max(width, 1e-3f)) + std::max(0.0f, over - 0.5f * width);
}
// How much a stage works at `levelDb`: 0 at the floor and under it, 1 from kLevelGainFadeDb on. RT-safe.
inline float levelGainPresence(float levelDb) noexcept {
  return std::clamp((levelDb - kLevelGainFloorDb) / (kLevelGainFadeDb - kLevelGainFloorDb), 0.0f, 1.0f);
}
// One stage in dB, `over` dB past its threshold. RT-safe.
inline float levelGainStage(float over, float slope, float width, float presence) noexcept {
  return std::clamp(slope * levelGainKnee(over, width), kLevelGainMinDb, kLevelGainMaxDb) * presence;
}

}  // namespace pq::dsp
