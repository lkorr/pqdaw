// param_ramp (TX.smooth): the compiler's param smoothing. Semantics in pq/dsp/atoms.h; where the compiler puts it
// and how its output is read in pq/graph/schedule.h "Param ramps".
//
// Cost: a call where no lane ramps compares its 1 or 8 inputs with the targets and returns (the consumers keep
// reading the param-rate value); a ramping call writes frames · lanes floats (one multiply and two subtracts each,
// vectorised over time for 1 lane, over the lanes for 8; a compare and a blend more only in the call where a ramp ends
// before the call does).
//
// How long a ramp is (VS.47): `frames` (20 ms) for a change after a rest: a knob's step, a lane's jump, the first value of
// a movement. A change in the call right after one with a change is the next point of a line, and the point after it comes
// with the next call: the ramp is there when this call ends, so a steady lane is heard as the line it is, one call late
// (64 frames, 1.3 ms). (20 ms from where it is at every change, as it was, never arrives: 20 ms behind a steady lane, and
// after a jump of a lane that moves on 46 to 113 ms late.) Two bounds:
//   - no sooner than the ramp under way: a jump keeps its 20 ms while the lane moves on, and is on the lane then;
//   - at most kSteeper times as steep as the lane was lately: the ramp it goes on from, or kKept of what the call before
//     went by (at a lane's corner between two calls the values of both sides may be nearly the same). That tells a jump
//     within a moving lane (a loop's wrap) from its next point without knowing the param's range, and a block cut short (a
//     loop's wrap, a step of another lane) from a steep lane; its corners are as soft as the lane's own.
// What is left of steps, on a gain of 0 … 1 over a tone, all that is above 8 kHz together, dB of the tone: a square lane
// -88 (one 20 ms ramp, as before), sines and saws up to 40 Hz -80 and less, a knob or a controller that moves in uneven
// steps of 5 to 20 ms -88 and less. A lane that has a new random value in every call of 64 frames is a line to this rule,
// and its corners are heard: -57 dB (20 ms ramps: -85). That is accepted: noise belongs at an audio-rate input.
//
// Per lane the state is (target, inc, rem): the value at frame k of a block is target − inc·(rem − k − 1) while
// rem − k − 1 > 0, else target, so it reaches the target exactly and the value where a new ramp starts is the last
// value written (the same two operations). The arithmetic is spelled with intrinsics so that no compiler contracts
// it into an fma differently in the vector and the scalar paths (while the input stands, any split of a block into calls
// gives the same bits).

#include <cmath>
#include <limits>
#include <type_traits>

#include "kernels_common.h"

namespace pq::dsp::detail {
namespace {

inline float mulSub(float target, float inc, float r) noexcept {  // target − inc·r, no contraction
  return _mm_cvtss_f32(_mm_sub_ss(_mm_set_ss(target), _mm_mul_ss(_mm_set_ss(inc), _mm_set_ss(r))));
}

constexpr float kRan = -1.0f;     // ParamRampState::started: the lane stood still in the last call; > 0: how steep it was lately (VS.47)
constexpr float kSteeper = 2.0f;  // the most a ramp may be steeper than that
constexpr float kKept = 0.6f;     // of it, from call to call (more than 1 / kSteeper: round a corner the lane goes on at its own pace)

// Starts / retargets the ramps of the lanes whose input changed; true while a lane ramps. n: the call's frames; `going`: the call before
// this one ramped (when none did, `started` may be an old one: a ramp at rest gets no call, codegen.cpp emitRampOp). A lane that stops is
// seen to stop: its stage runs in ramp mode for a ramp's length after a change (ImageHost::decideRamps), and its image is not skipped before
// (sleepReports). Only one that is put to sleep from outside in the middle of a line (its track muted or flattened) goes on from there.
template <class S>
inline bool prepare(ParamRampState& st, const float* x, float n, float frames, bool going) noexcept {
  using F = typename S::F;
  const F zero = S::zero(), v = S::load(x), target = S::load(st.target), inc = S::load(st.inc), started = S::load(st.started);
  const F ran = S::ne(started, zero), rem = S::band(ran, S::load(st.rem));
  const F changed = S::andnot(S::asF(S::eqi(S::asI(v), S::asI(target))), ran);
  const F cur = S::select(S::gt(rem, zero), S::sub(target, S::mul(inc, rem)), target), way = S::sub(v, cur);
  const F lately = going ? started : zero;
  F len = S::set(frames);
  if (going) {
    F next = S::max(rem, S::set(n));
    const F moving = S::gt(lately, zero), most = S::mul(S::set(kSteeper), lately);
    if (S::any(S::band(moving, S::gt(S::abs(way), S::mul(most, next)))))
      next = S::max(next, S::neg(S::floor(S::neg(S::div(S::abs(way), most)))));  // (rounded up)
    len = S::select(moving, S::min(next, len), len);  // (min: of a NaN, len)
  }
  const F by = S::div(way, len);
  // Else a jump: from or to what is not finite, no length, or no distance (+0 → −0).
  const F ramps = S::band(changed, S::band(S::lt(S::abs(by), S::set(std::numeric_limits<float>::infinity())), S::ne(by, zero)));
  const F left = S::select(changed, S::band(ramps, len), rem);
  S::store(st.target, v);
  S::store(st.inc, S::select(changed, S::band(ramps, by), inc));
  S::store(st.rem, left);
  // (A call as long as a ramp is the last one in ramp mode: none after it would see the lane stop.)
  S::store(st.started, S::select(n < frames ? ramps : zero, S::max(S::abs(by), S::mul(S::set(kKept), lately)), S::set(kRan)));
  return S::any(S::gt(left, zero));
}

template <uint32_t L>
void rampKernel(const KernelArgs& a) noexcept {  // RT-safe
  auto& st = *static_cast<ParamRampState*>(a.state);
  const float* x = a.in[0];
  float frames = a.in[1][0];
  frames = frames >= 1.0f && frames <= 16777216.0f ? std::floor(frames) : 0.0f;
  const uint32_t n = a.frames;
  const bool any = prepare<std::conditional_t<L == 1, S1, S8>>(st, x, static_cast<float>(n), frames, st.active != 0);
  st.active = any ? 1u : 0u;
  if (!any || n == 0) return;
  float* out = a.out[0];
  if constexpr (L == 1) {
    const float target = st.target[0], inc = st.inc[0], rem = st.rem[0];
    const __m256 tv = _mm256_set1_ps(target), iv = _mm256_set1_ps(inc), zero = _mm256_setzero_ps();
    const __m256 k1 = _mm256_setr_ps(1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f);
    const uint32_t vecEnd = n & ~7u;
    const auto left8 = [&](uint32_t k) { return _mm256_sub_ps(_mm256_set1_ps(rem), _mm256_add_ps(_mm256_set1_ps(static_cast<float>(k)), k1)); };
    if (rem >= static_cast<float>(n)) {  // it lasts as long as the call
      for (uint32_t k = 0; k < vecEnd; k += 8) _mm256_storeu_ps(out + k, _mm256_sub_ps(tv, _mm256_mul_ps(iv, left8(k))));
    } else {
      for (uint32_t k = 0; k < vecEnd; k += 8) {
        const __m256 r = left8(k);
        _mm256_storeu_ps(out + k, _mm256_blendv_ps(tv, _mm256_sub_ps(tv, _mm256_mul_ps(iv, r)), _mm256_cmp_ps(r, zero, _CMP_GT_OQ)));
      }
    }
    for (uint32_t k = vecEnd; k < n; ++k) {
      const float r = rem - (static_cast<float>(k) + 1.0f);
      out[k] = r > 0.0f ? mulSub(target, inc, r) : target;
    }
    const float left = rem - static_cast<float>(n);
    st.rem[0] = left > 0.0f ? left : 0.0f;
  } else {
    const __m256 tv = _mm256_load_ps(st.target), iv = _mm256_load_ps(st.inc), rv = _mm256_load_ps(st.rem);
    const __m256 zero = _mm256_setzero_ps(), on = _mm256_cmp_ps(rv, zero, _CMP_GT_OQ);
    const auto left8 = [&](uint32_t k) { return _mm256_sub_ps(rv, _mm256_set1_ps(static_cast<float>(k) + 1.0f)); };
    if (_mm256_movemask_ps(_mm256_and_ps(on, _mm256_cmp_ps(rv, _mm256_set1_ps(static_cast<float>(n)), _CMP_LT_OQ))) == 0) {
      const __m256 by = _mm256_and_ps(on, iv);  // each lane ramps as long as the call lasts, or stands
      for (uint32_t k = 0; k < n; ++k) _mm256_storeu_ps(out + 8 * k, _mm256_sub_ps(tv, _mm256_mul_ps(by, left8(k))));
    } else {
      for (uint32_t k = 0; k < n; ++k) {
        const __m256 r = left8(k);
        _mm256_storeu_ps(out + 8 * k, _mm256_blendv_ps(tv, _mm256_sub_ps(tv, _mm256_mul_ps(iv, r)), _mm256_cmp_ps(r, zero, _CMP_GT_OQ)));
      }
    }
    _mm256_store_ps(st.rem, _mm256_max_ps(_mm256_sub_ps(rv, _mm256_set1_ps(static_cast<float>(n))), zero));
  }
}

}  // namespace

KernelFn findRampKernel(Atom a, uint32_t lanes) noexcept {
  if (a != Atom::ParamRamp) return nullptr;
  if (lanes == 1) return &rampKernel<1>;
  if (lanes == kGroupLanes) return &rampKernel<8>;
  return nullptr;
}

}  // namespace pq::dsp::detail

namespace pq::dsp {

void paramRampHold(const void* state, float* out, uint32_t frames, uint32_t lanes) noexcept {  // RT-safe
  const auto& st = *static_cast<const ParamRampState*>(state);
  if (lanes == 1) {
    const __m256 tv = _mm256_set1_ps(st.target[0]);
    const uint32_t vecEnd = frames & ~7u;
    for (uint32_t k = 0; k < vecEnd; k += 8) _mm256_storeu_ps(out + k, tv);
    for (uint32_t k = vecEnd; k < frames; ++k) out[k] = st.target[0];
    return;
  }
  const __m256 tv = _mm256_load_ps(st.target);
  for (uint32_t k = 0; k < frames; ++k) _mm256_storeu_ps(out + 8 * k, tv);
}

}  // namespace pq::dsp
