// MC.1: the `level_gain` atom (pq/dsp/atoms.h "Dynamics", pq/dsp/level_gain.h: the level, the two stages, the followers): one band
// of the Multiband Compressor.
//
// CPU: the audio path is 8 frames to a vector (gain, both channels, the louder one's square), the law once per 8 frames: one
// logarithm, two knees, two one-pole followers, one exponential. Coefficients are made only when a time changes.
//
// Control steps lie on the frames since the state's start, not on the calls: a frame's place in its step is its place in the
// vector, whole steps and pieces of one do the same arithmetic, so any split of a block into calls gives the same bits.

#include <algorithm>
#include <cmath>
#include <cstring>

#include <immintrin.h>

#include "kernels_common.h"
#include "pq/core/fast_math.h"
#include "pq/dsp/atom_state.h"
#include "pq/dsp/level_gain.h"

namespace pq::dsp::detail {

namespace {

constexpr uint32_t kStep = kLevelGainStep;
static_assert(kStep == 8);
constexpr float kDbToLog2 = 0.166096404744368118f;  // log2(10) / 20
constexpr float kPowerDb = 3.01029995663981195f;    // 10 log10(2)

enum Arg : uint32_t { kXl, kXr, kInput, kAbove, kAboveSlope, kBelow, kBelowSlope, kAttack, kRelease, kAmount, kKnee, kDetector, kIns };

// Input `i` at frame `f`, `def` for a value that is not finite. RT-safe.
inline float at(const KernelArgs& a, Arg i, uint32_t f, float def) noexcept {
  const float v = a.in[i][splBit(a.splMask, i) ? 0 : f];
  return std::isfinite(v) ? v : def;
}

// A follower's step for a time constant of `frames` (≤ 0: at once). RT-safe.
float followStep(float frames) noexcept {
  return frames > 0.0f ? static_cast<float>(-std::expm1(-static_cast<double>(kStep) / static_cast<double>(frames))) : 1.0f;
}

// The end of a control step: its level, the law with the inputs of frame `f` (the step's last), the line to the new gain. RT-safe.
void controlStep(LevelGainState& st, const KernelArgs& a, uint32_t f, bool rms) noexcept {
  // (a NaN, an inf or a runaway frame counts as silence: it does not latch the level)
  __m256 pw = _mm256_load_ps(st.power);
  pw = _mm256_and_ps(pw, _mm256_cmp_ps(pw, _mm256_set1_ps(1e12f), _CMP_LE_OQ));
  const __m128 lo = _mm256_castps256_ps128(pw), hi = _mm256_extractf128_ps(pw, 1);
  if (rms) {
    __m128 s = _mm_add_ps(lo, hi);
    s = _mm_add_ps(s, _mm_movehl_ps(s, s));
    s = _mm_add_ss(s, _mm_shuffle_ps(s, s, 1));
    st.level += st.mean * (0.125f * _mm_cvtss_f32(s) - st.level);
  } else {
    __m128 m = _mm_max_ps(lo, hi);
    m = _mm_max_ps(m, _mm_movehl_ps(m, m));
    m = _mm_max_ss(m, _mm_shuffle_ps(m, m, 1));
    st.level = _mm_cvtss_f32(m);
  }
  const float db = st.level > 1e-20f ? kPowerDb * fastLog2(st.level) : -200.0f;

  const float knee = std::max(at(a, kKnee, f, 0.0f), 0.0f), presence = levelGainPresence(db);
  const float above = levelGainStage(db - at(a, kAbove, f, 0.0f), at(a, kAboveSlope, f, 0.0f), knee, presence);
  const float below = levelGainStage(at(a, kBelow, f, 0.0f) - db, at(a, kBelowSlope, f, 0.0f), knee, presence);
  const float attack = at(a, kAttack, f, 0.0f), release = at(a, kRelease, f, 0.0f);
  if (attack != st.attack) st.attack = attack, st.up = followStep(attack);
  if (release != st.release) st.release = release, st.down = followStep(release);
  // Louder: the upper stage grows, the lower one shrinks.
  st.env[0] += (std::fabs(above) >= std::fabs(st.env[0]) ? st.up : st.down) * (above - st.env[0]);
  st.env[1] += (std::fabs(below) >= std::fabs(st.env[1]) ? st.down : st.up) * (below - st.env[1]);

  st.change = std::clamp(at(a, kAmount, f, 0.0f) * (st.env[0] + st.env[1]), kLevelGainMinDb, kLevelGainMaxDb);
  st.from = st.to;
  st.to = st.change == 0.0f ? 1.0f : fastExp2(st.change * kDbToLog2);
  st.slope = 0.125f * (st.to - st.from);
}

void levelGainKernel(const KernelArgs& a) noexcept {  // RT-safe
  auto& st = *static_cast<LevelGainState*>(a.state);
  const uint32_t n = a.frames;
  const bool rms = a.in[kDetector][0] >= 0.5f;
  // xL, xR and input: 8 frames from frame i; `piece`: m of them, at their place in the vector.
  const bool held[3] = {splBit(a.splMask, kXl), splBit(a.splMask, kXr), splBit(a.splMask, kInput)};
  const auto whole = [&](Arg in, uint32_t i) noexcept { return held[in] ? _mm256_set1_ps(a.in[in][0]) : _mm256_loadu_ps(a.in[in] + i); };
  const auto piece = [&](Arg in, uint32_t i, uint32_t m, uint32_t phase) noexcept {
    alignas(32) float t[8] = {};
    if (held[in]) std::fill_n(t + phase, m, a.in[in][0]);
    else std::memcpy(t + phase, a.in[in] + i, m * sizeof(float));
    return _mm256_load_ps(t);
  };
  const __m256 ramp = _mm256_setr_ps(1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f);
  uint32_t phase = st.phase;
  for (uint32_t i = 0; i < n;) {
    const uint32_t m = std::min(kStep - phase, n - i);
    const bool all = m == kStep;
    __m256 l = all ? whole(kXl, i) : piece(kXl, i, m, phase), r = all ? whole(kXr, i) : piece(kXr, i, m, phase);
    const __m256 in = all ? whole(kInput, i) : piece(kInput, i, m, phase);
    l = _mm256_mul_ps(l, in);
    r = _mm256_mul_ps(r, in);
    const __m256 power = _mm256_max_ps(_mm256_mul_ps(l, l), _mm256_mul_ps(r, r));
    const __m256 g = _mm256_add_ps(_mm256_set1_ps(st.from), _mm256_mul_ps(_mm256_set1_ps(st.slope), ramp));
    l = _mm256_mul_ps(l, g);
    r = _mm256_mul_ps(r, g);
    if (all) {
      _mm256_storeu_ps(a.out[0] + i, l);
      _mm256_storeu_ps(a.out[1] + i, r);
      _mm256_store_ps(st.power, power);
    } else {
      alignas(32) float t[3][8];
      _mm256_store_ps(t[0], l);
      _mm256_store_ps(t[1], r);
      _mm256_store_ps(t[2], power);
      std::memcpy(a.out[0] + i, t[0] + phase, m * sizeof(float));
      std::memcpy(a.out[1] + i, t[1] + phase, m * sizeof(float));
      std::memcpy(st.power + phase, t[2] + phase, m * sizeof(float));
    }
    // What a display reads: the level and the change of the last whole step.
    std::fill_n(a.out[2] + i, m, st.shown);
    std::fill_n(a.out[3] + i, m, st.change);
    i += m;
    phase += m;
    if (phase == kStep) {
      phase = 0;
      controlStep(st, a, i - 1, rms);
      st.shown = std::sqrt(st.level);
    }
  }
  st.phase = phase;
}

}  // namespace

KernelFn findLevelGainKernel(Atom a, uint32_t lanes) noexcept {
  return a == Atom::LevelGain && lanes == 1 ? &levelGainKernel : nullptr;
}

void levelGainStateInit(void* state, double sampleRate) noexcept {  // RT-safe (the block is already zeroed)
  auto& st = *static_cast<LevelGainState*>(state);
  const double fs = sampleRate >= 1000.0 && std::isfinite(sampleRate) ? sampleRate : 48000.0;
  st.mean = followStep(static_cast<float>(kLevelGainRmsSeconds * fs));
  st.up = st.down = 1.0f;  // (attack = release = 0, the inputs seen so far)
  st.from = st.to = 1.0f;
}

bool levelGainStateSmall(const void* state, float eps) noexcept {  // RT-safe
  const auto& st = *static_cast<const LevelGainState*>(state);
  // Powers under −120 dB, and a gain that is within a hundredth of a dB of none (eps = engine::kSleepEpsilon ≈ 9.3e-10).
  const float power = eps * 1e-3f, change = eps * 1e7f;
  bool small = st.level <= power && std::fabs(st.env[0]) <= change && std::fabs(st.env[1]) <= change;
  for (const float p : st.power) small = small && p <= power;  // NaN: false
  return small;
}

bool levelGainStateFlush(void* state) noexcept {  // RT-safe
  auto& st = *static_cast<LevelGainState*>(state);
  const bool any = st.level != 0.0f || st.env[0] != 0.0f || st.env[1] != 0.0f;
  std::fill_n(st.power, kStep, 0.0f);
  st.env[0] = st.env[1] = st.level = st.shown = st.change = st.slope = 0.0f;
  st.from = st.to = 1.0f;
  st.phase = 0;
  return any;
}

}  // namespace pq::dsp::detail
