// wavetable_live and wavetable_shape (TMM.8): the Wavetable's live warp / fold / sync path and Shape mode with ADAA.
// Semantics: pq/dsp/wave_live.h; slots and swaps: pq/dsp/frame_table_slot.h (as kernels_frame_table.cpp).
//
// CPU: one acquire load of the slot per call, then per frame of 8 lanes (S8; the 1-lane form runs the same steps on
// lane 0 of an SSE register, S1, bit-identical per lane): the controls (a param-rate one ramps: one FMA), the sync
// product, the warp, the level pair (4 gathers), two reads per tap (Mirror: two taps), the fold (two sines, only
// when fold can be non-zero). With corrections, one vector add / load / store on the ring per frame and a scalar
// pass only on the frames where a lane has an event (a few per cycle). Shape: four antiderivative reads and the
// ADAA division per frame, a value read only when a lane falls back to the midpoint; WS.1 over exact curves no reads: a
// piece count (one compare per breakpoint), the closed-form mean (broadcast coefficients for a one-piece one-frame
// table), a second piece only where a step crosses a breakpoint.

#include <immintrin.h>

#include <bit>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <numbers>
#include <type_traits>

#include "frame_table_ops.h"
#include "frame_table_simd.h"
#include "kaiser.h"
#include "kernels_common.h"
#include "pq/core/voice_tap.h"
#include "pq/dsp/frame_table.h"
#include "pq/dsp/frame_table_slot.h"
#include "pq/dsp/wave_live.h"
#include "pq/dsp/wave_live_ir.h"

namespace pq::dsp {

namespace {

using detail::besselI0;

constexpr uint32_t kD = kLiveCorrHalf;
constexpr uint32_t kRing = 2 * kD;
constexpr uint32_t kP = kLiveResidualSteps;
constexpr double kPi = std::numbers::pi;
static_assert(kRing == 8, "the ring is 8 slots");

// ---- Residual tables (static initialisation, never on the audio thread) ----------------------------------------
struct Residuals {
  float r1[kRing][kP + 1];  // [k + kD][m]: offset k + m/kP
  float r2[kRing][kP + 1];
};

Residuals makeResiduals() noexcept {
  Residuals r{};
  constexpr double kBeta = 9.5, kFc = 0.495;
  constexpr uint32_t kSub = 16;                // integration steps per table step
  constexpr uint32_t kN = 2 * kD * kP * kSub;  // fine steps over [−D, D]
  const double h = 1.0 / (kP * kSub);
  const double i0b = besselI0(kBeta);
  auto kern = [&](double t) {
    const double q = t / kD;
    const double w = q * q < 1.0 ? besselI0(kBeta * std::sqrt(1.0 - q * q)) / i0b : 0.0;
    const double a = 2.0 * kPi * kFc * t;
    return 2.0 * kFc * (t == 0.0 ? 1.0 : std::sin(a) / a) * w;
  };
  // Simpson over each fine step (midpoint included): K(t) = ∫_{−D}^{t} k, then normalised so K(D) = 1.
  static double K[kN + 1];  // static storage: built once, before main. lint-static-ok: makeResiduals runs once, before main
  K[0] = 0.0;
  double prev = kern(-static_cast<double>(kD));
  for (uint32_t i = 1; i <= kN; ++i) {
    const double t1 = -static_cast<double>(kD) + i * h;
    const double cur = kern(t1);
    K[i] = K[i - 1] + h / 6.0 * (prev + 4.0 * kern(t1 - 0.5 * h) + cur);
    prev = cur;
  }
  const double total = K[kN];
  for (uint32_t i = 0; i <= kN; ++i) K[i] /= total;
  // r1 = K − H (H(0) = 1: a sample at the event is after it); r2 = ∫ r1 (trapezoid; r1 is smooth on each side).
  static double R2[kN + 1];  // lint-static-ok: as K
  R2[0] = 0.0;
  const uint32_t zero = kD * kP * kSub;  // index of t = 0
  for (uint32_t i = 1; i <= kN; ++i) {
    const double a = K[i - 1] - (i - 1 >= zero ? 1.0 : 0.0);
    const double b = K[i] - (i > zero ? 1.0 : 0.0);  // left limit at i == zero
    R2[i] = R2[i - 1] + 0.5 * h * (a + b);
  }
  for (uint32_t k = 0; k < kRing; ++k)
    for (uint32_t m = 0; m <= kP; ++m) {
      const uint32_t i = (k * kP + m) * kSub;
      const bool right = static_cast<int32_t>(k) - static_cast<int32_t>(kD) >= 0;  // offsets ≥ 0: after the event
      r.r1[k][m] = static_cast<float>(K[i] - (right ? 1.0 : 0.0));
      r.r2[k][m] = static_cast<float>(R2[i]);
    }
  return r;
}

const Residuals kResiduals = makeResiduals();

// ---- Shared steps -----------------------------------------------------------------------------------------------
using simd::S1;
using simd::S8;

template <class S>
__forceinline typename S::I gatherU(const uint32_t* base, typename S::I idx) noexcept {
  return S::asI(S::gather(reinterpret_cast<const float*>(base), idx));
}

template <class S>
struct Lv {
  typename S::I info, rich;
  typename S::F w;  // weight of the richer level
};

// The level pair for a speed (≥ 0; NaN reads as 0). RT-safe.
template <class S>
__forceinline Lv<S> levelsFor(const FrameTableView& t, typename S::F speed) noexcept {
  const auto b = detail::ft::levelBucket<S>(speed);
  const auto sp = S::max(speed, S::zero());
  const auto top = S::gather(t.bucketTop, b);
  const auto inv = S::gather(t.bucketInvSpan, b);
  const auto w = S::min(S::max(S::mul(S::sub(top, sp), inv), S::zero()), S::set(1.0f));
  return {gatherU<S>(t.bucketInfo, b), gatherU<S>(t.bucketRich, b), w};
}

// SW.J3: the time-vectorised run (liveRunT: 8 consecutive frames of one voice) — the speed moves slowly, so its 8
// frames almost always fall in one bucket: one compare, then 4 scalar loads broadcast instead of 4 gathers (a gather
// costs ~12 cycles here, 22 % of the run's samples sat behind these). The same values either way (bit for bit).
__forceinline bool sameBucket(__m256i b, int32_t& b0) noexcept {
  b0 = _mm256_cvtsi256_si32(b);
  return _mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpeq_epi32(b, _mm256_set1_epi32(b0)))) == 0xFF;
}
__forceinline Lv<S8> levelsForT(const FrameTableView& t, __m256 speed) noexcept {
  const __m256i b = detail::ft::levelBucket<S8>(speed);
  int32_t b0;
  if (!sameBucket(b, b0)) return levelsFor<S8>(t, speed);
  const __m256 sp = S8::max(speed, S8::zero());
  const __m256 w = S8::min(S8::max(S8::mul(S8::sub(S8::set(t.bucketTop[b0]), sp), S8::set(t.bucketInvSpan[b0])), S8::zero()),
                           S8::set(1.0f));
  return {_mm256_set1_epi32(static_cast<int32_t>(t.bucketInfo[b0])), _mm256_set1_epi32(static_cast<int32_t>(t.bucketRich[b0])), w};
}
// bucketTop at the bucket of x (levelBucket), as S8::gather(t.bucketTop, levelBucket(x)).
__forceinline __m256 bucketTopT(const FrameTableView& t, __m256 x) noexcept {
  const __m256i b = detail::ft::levelBucket<S8>(x);
  int32_t b0;
  return sameBucket(b, b0) ? _mm256_set1_ps(t.bucketTop[b0]) : S8::gather(t.bucketTop, b);
}

template <class S>
struct Pick {
  typename S::I off, step;
  typename S::F w;
  bool blend;
};

template <class S>
__forceinline Pick<S> pickFrames(const FrameTableView& t, typename S::F u) noexcept {
  if (t.frames <= 1) return {S::seti(0), S::seti(0), S::zero(), false};
  typename S::I k;
  typename S::F w;
  detail::ft::framePosition<S>(t, u, k, w);
  const auto stride = S::seti(static_cast<int32_t>(t.frameStride));
  const auto moving = S::ne(w, S::zero());
  return {S::muli(k, stride), S::andi(S::asI(moving), stride), w, S::any(moving)};
}
// SW.J1: the same written member by member into `pk` (liveRun: MSVC copied a returned / selected Pick through the
// stack as 16-byte stores read back by 32-byte loads, a store-forwarding stall on every call, per frame in a loop).
template <class S>
__forceinline void pickFramesInto(const FrameTableView& t, typename S::F u, Pick<S>& pk) noexcept {
  if (t.frames <= 1) {
    pk.off = S::seti(0);
    pk.step = S::seti(0);
    pk.w = S::zero();
    pk.blend = false;
    return;
  }
  typename S::I k;
  typename S::F w;
  detail::ft::framePosition<S>(t, u, k, w);
  const auto stride = S::seti(static_cast<int32_t>(t.frameStride));
  const auto moving = S::ne(w, S::zero());
  pk.off = S::muli(k, stride);
  pk.step = S::andi(S::asI(moving), stride);
  pk.w = w;
  pk.blend = S::any(moving);
}

// One read at one level (blended between frames when the pick blends). RT-safe.
template <class S>
__forceinline typename S::F readAt(const float* data, typename S::I info, typename S::F phase,
                                   const Pick<S>& pk) noexcept {
  typename S::I idx;
  typename S::F x;
  detail::ft::splitPhase<S>(info, phase, pk.off, idx, x);
  typename S::F r[6];
  detail::ft::rows6(data, idx, r);
  if (pk.blend) {
    typename S::F q[6];
    detail::ft::rows6(data, S::addi(idx, pk.step), q);
    for (int i = 0; i < 6; ++i) r[i] = S::fma(pk.w, S::sub(q[i], r[i]), r[i]);
  }
  return detail::ft::poly6(r, x);
}

// A read crossfaded over the level pair. RT-safe.
template <class S>
__forceinline typename S::F readPair(const float* data, const Lv<S>& lv, typename S::F phase, const Pick<S>& pk) noexcept {
  const auto v = readAt<S>(data, lv.info, phase, pk);
  if (!S::any(S::gt(lv.w, S::zero()))) return v;
  const auto vr = readAt<S>(data, lv.rich, phase, pk);
  return S::fma(lv.w, S::sub(vr, v), v);
}

// SW.J3: the time-vectorised run's reads (liveRunT). Its 8 lanes are 8 consecutive frames of one voice, so at the
// rates a live region runs (an oversampled phase moves ~1 – 2 samples a frame in the level it reads) their 6-tap rows
// almost always lie in one 16-float window of the level: two vector loads, and each row picked from them by a lane
// permute (row q of lane j = window[d_j + q], d_j = idx_j − idx_0 ≤ 10), instead of 8 scattered pairs of loads and a
// 4×4 transpose per row set. A frame blend with one weight for the 8 frames (a held position) blends the two frames'
// windows once (the same per-element FMA the rows would get), so it costs 2 loads and 2 FMAs instead of a second row
// set. Anything else (a wrap inside the 8 frames, lanes on different levels, a per-frame position) reads as readAt.
// The same values bit for bit (tests/dsp/test_wave_live.cpp CP.2: the time-vectorised run == the 8-lane run).
constexpr int32_t kWinSpread = 10;  // the largest d: d + 5 ≤ 15 (two vectors)
constexpr int32_t kWinSpread1 = 2;  // d + 5 ≤ 7: one vector (the usual case at ×8 / ×16: d ≤ 1)
__forceinline void rowsWin(__m256 w0, __m256 w1, __m256i d, __m256 (&r)[6]) noexcept {
  for (int q = 0; q < 6; ++q) {
    const __m256i dq = _mm256_add_epi32(d, _mm256_set1_epi32(q));
    const __m256 lo = _mm256_permutevar8x32_ps(w0, dq), hi = _mm256_permutevar8x32_ps(w1, dq);
    r[q] = _mm256_blendv_ps(lo, hi, _mm256_castsi256_ps(_mm256_slli_epi32(dq, 28)));  // bit 3 of dq: from w1
  }
}
__forceinline void rowsWin1(__m256 w0, __m256i d, __m256 (&r)[6]) noexcept {
  for (int q = 0; q < 6; ++q) r[q] = _mm256_permutevar8x32_ps(w0, _mm256_add_epi32(d, _mm256_set1_epi32(q)));
}
__forceinline bool allAtMost(__m256i d, int32_t m) noexcept {  // every lane in [0, m] (unsigned)
  const __m256i mv = _mm256_set1_epi32(m);
  return _mm256_movemask_epi8(_mm256_cmpeq_epi32(_mm256_max_epu32(d, mv), mv)) == -1;
}
__forceinline __m256 readAtT(const float* data, uint32_t limit, __m256i info, __m256 phase, const Pick<S8>& pk) noexcept {
  __m256i idx;
  __m256 x;
  detail::ft::splitPhase<S8>(info, phase, pk.off, idx, x);
  const int32_t b = _mm256_cvtsi256_si32(idx);
  const __m256i d = _mm256_sub_epi32(idx, _mm256_set1_epi32(b));
  bool win = allAtMost(d, kWinSpread);
  int32_t step = 0;
  if (win && pk.blend) {
    step = _mm256_cvtsi256_si32(pk.step);
    win = _mm256_movemask_epi8(_mm256_cmpeq_epi32(pk.step, _mm256_set1_epi32(step))) == -1;
  }
  if (!win || static_cast<uint32_t>(b) + static_cast<uint32_t>(step) + 16u > limit) {
    typename S8::F r[6];
    detail::ft::rows6(data, idx, r);
    if (pk.blend) {
      typename S8::F q[6];
      detail::ft::rows6(data, S8::addi(idx, pk.step), q);
      for (int i = 0; i < 6; ++i) r[i] = S8::fma(pk.w, S8::sub(q[i], r[i]), r[i]);
    }
    return detail::ft::poly6(r, x);
  }
  const float* p = data + b;
  const bool one = allAtMost(d, kWinSpread1);
  __m256 r[6];
  __m256 w0 = _mm256_loadu_ps(p);
  if (!pk.blend) {
    if (one) rowsWin1(w0, d, r);
    else rowsWin(w0, _mm256_loadu_ps(p + 8), d, r);
    return detail::ft::poly6(r, x);
  }
  const float wl = _mm256_cvtss_f32(pk.w);
  const bool oneW = _mm256_movemask_ps(_mm256_cmp_ps(pk.w, _mm256_set1_ps(wl), _CMP_EQ_OQ)) == 0xFF;
  const __m256 q0 = _mm256_loadu_ps(p + step);
  if (oneW) {  // one weight for the 8 frames: blend the windows (the same per-element FMA the rows would get)
    const __m256 w = _mm256_set1_ps(wl);
    w0 = _mm256_fmadd_ps(w, _mm256_sub_ps(q0, w0), w0);
    if (one) {
      rowsWin1(w0, d, r);
    } else {
      const __m256 w1 = _mm256_loadu_ps(p + 8);
      rowsWin(w0, _mm256_fmadd_ps(w, _mm256_sub_ps(_mm256_loadu_ps(p + step + 8), w1), w1), d, r);
    }
    return detail::ft::poly6(r, x);
  }
  __m256 q[6];
  if (one) {
    rowsWin1(w0, d, r);
    rowsWin1(q0, d, q);
  } else {
    rowsWin(w0, _mm256_loadu_ps(p + 8), d, r);
    rowsWin(q0, _mm256_loadu_ps(p + step + 8), d, q);
  }
  for (int i = 0; i < 6; ++i) r[i] = S8::fma(pk.w, S8::sub(q[i], r[i]), r[i]);
  return detail::ft::poly6(r, x);
}
__forceinline __m256 readPairT(const float* data, uint32_t limit, const Lv<S8>& lv, __m256 phase, const Pick<S8>& pk) noexcept {
  const __m256 v = readAtT(data, limit, lv.info, phase, pk);
  if (!S8::any(S8::gt(lv.w, S8::zero()))) return v;
  const __m256 vr = readAtT(data, limit, lv.rich, phase, pk);
  return S8::fma(lv.w, S8::sub(vr, v), v);
}

// AQ.1: the time-vectorised run at a held position (a param: one pick for the 8 frames; `off`, `step`, `w` its lane 0).
// The rows of 8 consecutive frames span few floats, so row q is ONE unaligned load at q and the lanes one permute by d
// (the same for the six rows); between two frames each row is blended as it is loaded. The same values as readAtT.
struct Held {
  __m256i off;
  uint32_t step;  // to the next frame's row (0: on a frame)
  __m256 w;
};
__forceinline __m256 readAtH(const float* data, uint32_t limit, __m256i info, __m256 phase, const Held& h) noexcept {
  __m256i idx;
  __m256 x;
  detail::ft::splitPhase<S8>(info, phase, h.off, idx, x);
  const uint32_t b = static_cast<uint32_t>(_mm256_cvtsi256_si32(idx));
  const __m256i d = _mm256_sub_epi32(idx, _mm256_set1_epi32(static_cast<int32_t>(b)));
  __m256 r[6];
  const float *p = data + b, *p1 = p + h.step;
  if (_mm256_testz_si256(d, _mm256_set1_epi32(~7)) != 0 && b + h.step + 13u <= limit) {
    if (h.step == 0) {
      for (uint32_t q = 0; q < 6; ++q) r[q] = _mm256_permutevar8x32_ps(_mm256_loadu_ps(p + q), d);
    } else {
      for (uint32_t q = 0; q < 6; ++q) {
        const __m256 v = _mm256_loadu_ps(p + q);
        r[q] = _mm256_permutevar8x32_ps(_mm256_fmadd_ps(h.w, _mm256_sub_ps(_mm256_loadu_ps(p1 + q), v), v), d);
      }
    }
    return detail::ft::poly6(r, x);
  }
  if (_mm256_testz_si256(d, _mm256_set1_epi32(~15)) != 0 && b + h.step + 21u <= limit) {  // (d's bit 3: 8 floats on)
    const __m256 hi = _mm256_castsi256_ps(_mm256_slli_epi32(d, 28));
    for (uint32_t q = 0; q < 6; ++q) {
      __m256 v = _mm256_loadu_ps(p + q), u = _mm256_loadu_ps(p + q + 8);
      if (h.step != 0) {
        v = _mm256_fmadd_ps(h.w, _mm256_sub_ps(_mm256_loadu_ps(p1 + q), v), v);
        u = _mm256_fmadd_ps(h.w, _mm256_sub_ps(_mm256_loadu_ps(p1 + q + 8), u), u);
      }
      r[q] = _mm256_blendv_ps(_mm256_permutevar8x32_ps(v, d), _mm256_permutevar8x32_ps(u, d), hi);
    }
    return detail::ft::poly6(r, x);
  }
  detail::ft::rows6(data, idx, r);
  if (h.step != 0) {
    __m256 q[6];
    detail::ft::rows6(data, _mm256_add_epi32(idx, _mm256_set1_epi32(static_cast<int32_t>(h.step))), q);
    for (int i = 0; i < 6; ++i) r[i] = S8::fma(h.w, S8::sub(q[i], r[i]), r[i]);
  }
  return detail::ft::poly6(r, x);
}
__forceinline __m256 readPairH(const float* data, uint32_t limit, const Lv<S8>& lv, __m256 phase, const Held& h) noexcept {
  const __m256 v = readAtH(data, limit, lv.info, phase, h);
  if (!S8::any(S8::gt(lv.w, S8::zero()))) return v;
  const __m256 vr = readAtH(data, limit, lv.rich, phase, h);
  return S8::fma(lv.w, S8::sub(vr, v), v);
}

// A control's value at frame f: audio rate as it is; param rate ramped from the previous block's value (a fresh
// lane: the value). Clamped to [lo, hi] (NaN → lo).
template <class S>
__forceinline typename S::F control(const float* p, bool spl, const float* prev, typename S::F primed, uint32_t f,
                                    float rampT, float lo, float hi) noexcept {
  typename S::F v;
  if (spl) {
    const auto tgt = S::load(p);
    const auto pv = S::load(prev);
    v = S::select(primed, S::fma(S::sub(tgt, pv), S::set(rampT), pv), tgt);
  } else {
    v = S::load(p + static_cast<size_t>(f) * S::kW);
  }
  return S::min(S::max(v, S::set(lo)), S::set(hi));
}

// ---- Double evaluation (the corrections and the tests' reference) ---------------------------------------------
struct PickD {
  std::size_t off = 0, step = 0;
  double w = 0;
};

PickD pickD(const FrameTableView& t, float position) noexcept {
  PickD p;
  if (t.frames <= 1) return p;
  __m128i ki;
  __m128 wf;
  detail::ft::framePosition<S1>(t, _mm_set_ss(position), ki, wf);
  p.off = static_cast<std::size_t>(_mm_cvtsi128_si32(ki)) * t.frameStride;
  p.w = _mm_cvtss_f32(wf);
  p.step = p.w != 0.0 ? t.frameStride : 0;
  return p;
}

// Value and d/dphase (per cycle) of one level in double.
double readLevelD(const float* data, const PickD& pk, uint32_t info, double phase, double* slope) noexcept {
  const std::size_t off = info & detail::ft::kInfoOffsetMask;
  const double len = static_cast<double>(info >> 17);
  double ph = phase - std::floor(phase);
  if (!(ph >= 0.0) || ph >= 1.0) ph = 0.0;
  const double pos = ph * len;
  const double fi = std::floor(pos);
  const double z = pos - fi - 0.5;
  const float* a = data + pk.off + off + static_cast<std::ptrdiff_t>(fi);
  double y[6];
  for (int q = 0; q < 6; ++q) {
    const double va = a[q - 2];
    y[q] = pk.step != 0 ? va + pk.w * (static_cast<double>(a[q - 2 + pk.step]) - va) : va;
  }
  const double e[3] = {y[2] + y[3], y[1] + y[4], y[0] + y[5]};
  const double o[3] = {y[2] - y[3], y[1] - y[4], y[0] - y[5]};
  double c[6];
  for (int n = 0; n < 6; ++n) {
    c[n] = 0;
    for (int d = 0; d < 3; ++d) c[n] += static_cast<double>(detail::ft::kInterp[d][n]) * (n % 2 ? o[d] : e[d]);
  }
  double v = 0, dv = 0;
  for (int n = 5; n >= 0; --n) {
    dv = dv * z + v;
    v = v * z + c[n];
  }
  if (slope) *slope = dv * len;
  return v;
}

double readPairD(const float* data, const PickD& pk, const LiveLevels& lv, double phase, double* slope) noexcept {
  double s0 = 0, s1 = 0;
  const double v0 = readLevelD(data, pk, lv.info, phase, &s0);
  if (lv.wRich <= 0.0f) {
    if (slope) *slope = s0;
    return v0;
  }
  const double v1 = readLevelD(data, pk, lv.rich, phase, &s1);
  const double w = lv.wRich;
  if (slope) *slope = s0 + w * (s1 - s0);
  return v0 + w * (v1 - v0);
}

using Taps = LiveTaps;

// The warp's taps at ψ ∈ [0, 1] with their slopes; side −1 / +1 picks the left / right branch at a breakpoint.
Taps warpTapsAt(WarpMode mode, double psi, double warp, int side) noexcept {
  Taps t;
  t.a = t.b = psi;
  if (warp == 0.0) return t;
  switch (mode) {
    case WarpMode::Bend: {
      const double c = bendCurve(warp);
      const double den = c + (1.0 - c) * psi;
      t.a = psi / den;
      t.da = c / (den * den);
      t.dadw = 2.0 * std::numbers::ln2 * c * psi * (1.0 - psi) / (den * den);
      break;
    }
    case WarpMode::Mirror: {
      const bool lo = side < 0 ? psi <= 0.5 : psi < 0.5;
      const bool fwd = lo == (warp > 0.0);
      t.b = fwd ? psi : 1.0 - psi;
      t.db = fwd ? 1.0 : -1.0;
      t.m = std::fabs(warp);
      break;
    }
    case WarpMode::PulseWidth: {
      const double pw = pulseWidth(warp);
      const bool lo = side < 0 ? psi <= pw : psi < pw;
      t.da = lo ? 0.5 / pw : 0.5 / (1.0 - pw);
      t.a = lo ? psi * t.da : 0.5 + (psi - pw) * t.da;
      const double dadpw = lo ? -psi / (2.0 * pw * pw) : (psi - 1.0) / (2.0 * (1.0 - pw) * (1.0 - pw));
      t.dadw = dadpw * -(0.5 - kPulseMinWidth);
      break;
    }
  }
  return t;
}
// WT.3: then phase distortion on each tap (its slope multiplies the tap's slopes).
Taps tapsAt(WarpMode mode, double psi, double warp, int side, double pd = 0.0) noexcept {
  Taps t = warpTapsAt(mode, psi, warp, side);
  if (pd == 0.0) return t;
  constexpr double k2Pi = 2.0 * std::numbers::pi;
  const double ga = 1.0 + pd * std::cos(k2Pi * t.a), gb = 1.0 + pd * std::cos(k2Pi * t.b);
  t.dadp = std::sin(k2Pi * t.a) / k2Pi;
  t.a = pdPhase(t.a, pd);
  t.b = pdPhase(t.b, pd);
  t.da *= ga;
  t.dadw *= ga;
  t.db *= gb;
  return t;
}

// WT.3: the value stage (wave_warp.h shapeValue) with its derivative dy/dv.
double valueStageD(const ValueShape& vs, double v, double* dydv) noexcept {
  if (vs.identity()) {
    if (dydv) *dydv = 1.0;
    return v;
  }
  double u = v, d = 1.0;
  if (vs.bias != 0.0) {  // WT.6: the bias's own asymmetry
    d = (1.0 + 2.0 * vs.bias * v) * vs.biasNorm;
    u = (v + vs.bias * (v * v - 0.5)) * vs.biasNorm;
  }
  if (vs.fold.theta != 0.0) {
    const double x = vs.fold.theta * (u + vs.bias);
    d *= vs.fold.theta * std::cos(x) * vs.fold.norm;
    u = std::sin(x) * vs.fold.norm;
  }
  if (vs.gain != 0.0) {
    const double t = std::tanh(vs.gain * (u - vs.centre));
    if (dydv) *dydv = d * vs.gain * (1.0 - t * t) * vs.gainNorm;
    return t * vs.gainNorm + vs.rest;
  }
  if (dydv) *dydv = d;
  return u - vs.offset;
}

double clampD(double v, double lo, double hi) noexcept { return v >= lo ? (v <= hi ? v : hi) : lo; }

}  // namespace

float liveHeadroom(uint32_t factor) noexcept {
  return factor >= 16 ? 4.0f : factor >= 8 ? 3.0f : factor >= 4 ? 2.0f : 1.0f;
}

uint32_t liveFactor(float stateRate, const FrameTableView& t) noexcept {
  if (!(t.sampleRate > 0.0f) || !(stateRate > 0.0f)) return 1;
  const float r = stateRate / t.sampleRate;
  return r >= 12.0f ? 16u : r >= 6.0f ? 8u : r >= 3.0f ? 4u : r >= 1.5f ? 2u : 1u;
}

LiveLevels liveLevels(const FrameTableView& t, float speed) noexcept {  // RT-safe
  const Lv<S1> lv = levelsFor<S1>(t, _mm_set_ss(speed));
  return {static_cast<uint32_t>(_mm_cvtsi128_si32(lv.info)), static_cast<uint32_t>(_mm_cvtsi128_si32(lv.rich)),
          _mm_cvtss_f32(lv.w)};
}

double liveRead(const FrameTableView& t, float position, const LiveLevels& lv, double phase, double* slope) noexcept {
  return readPairD(t.data, pickD(t, position), lv, phase, slope);
}

LiveTaps liveTaps(WarpMode mode, double psi, double warp, int side, double pd) noexcept {
  return tapsAt(mode, psi, clampD(warp, -1.0, 1.0), side, clampD(pd, -1.0, 1.0));
}

double liveSpeedScale(double fold, double drive, double bias) noexcept {
  const double f = clampD(fold, 0.0, 1.0), g = kDriveMaxGain * clampD(drive, 0.0, 1.0);
  const double b = std::fabs(clampD(bias, -1.0, 1.0));
  return kLiveBandScale * (1.0 + kFoldMaxTheta * f * (1.0 + b)) * (1.0 + g) * (1.0 + b);  // WT.6: × the bias's 1 + |b|
}

float liveRepIncrement(const FrameTableView& t, float baseInc) noexcept {
  return _mm_cvtss_f32(S1::gather(t.bucketTop, detail::ft::levelBucket<S1>(_mm_set_ss(baseInc))));
}

double liveValueAtPsi(const FrameTableView& t, float position, const LiveControls& c, double psi, double inc,
                      int side, double* dydpsi, double speedA, double speedB) noexcept {
  const double warp = clampD(c.warp, -1.0, 1.0), fold = clampD(c.fold, 0.0, 1.0), sync = clampD(c.sync, 0.0, 1.0);
  const double s = 1.0 + (kSyncMaxRatio - 1.0) * sync;
  const Taps tp = tapsAt(c.mode, psi, warp, side, clampD(c.pd, -1.0, 1.0));
  const PickD pk = pickD(t, position);
  double xa = 0, xb = 0;
  const double lvInc = liveRepIncrement(t, static_cast<float>(inc)) * liveSpeedScale(c);
  if (speedA < 0.0) speedA = lvInc * s * std::fabs(tp.da);
  if (speedB < 0.0) speedB = lvInc * s * std::fabs(tp.db);  // (|db| = 1 without phase distortion)
  const double va = readPairD(t.data, pk, liveLevels(t, static_cast<float>(speedA)), tp.a, &xa);
  double v = va, dv = xa * tp.da;
  if (tp.m != 0.0) {
    const double vb = readPairD(t.data, pk, liveLevels(t, static_cast<float>(speedB)), tp.b, &xb);
    v = (1.0 - tp.m) * va + tp.m * vb;
    dv = (1.0 - tp.m) * xa * tp.da + tp.m * xb * tp.db;
  }
  double g = 1.0;
  const double y = valueStageD(valueShape(fold, clampD(c.drive, 0.0, 1.0), clampD(c.bias, -1.0, 1.0)), v, &g);
  if (dydpsi) *dydpsi = g * dv;
  return y;
}

double liveValue(const FrameTableView& t, float position, const LiveControls& c, double phase, double inc, int side,
                 double* dydphi) noexcept {
  const double s = 1.0 + (kSyncMaxRatio - 1.0) * clampD(c.sync, 0.0, 1.0);
  const double p = phase * s;
  double psi = p - std::floor(p);
  if (side < 0 && psi == 0.0 && p > 0.0) psi = 1.0;  // the left limit at a sub-period boundary
  double g = 0;
  const double y = liveValueAtPsi(t, position, c, psi, inc, side, &g);
  if (dydphi) *dydphi = g * s;
  return y;
}

double liveMirrorCrossing(const FrameTableView& t, float position, const LiveControls& c, double psi, bool toPositive,
                          double speedA, double speedB) noexcept {
  const PickD pk = pickD(t, position);
  const double pd = clampD(c.pd, -1.0, 1.0);  // WT.3: the taps through phase distortion
  const double xa = readPairD(t.data, pk, liveLevels(t, static_cast<float>(speedA)), pdPhase(psi, pd), nullptr);
  const LiveLevels lb = liveLevels(t, static_cast<float>(speedB));
  const double bPos = pdPhase(0.5 - std::fabs(psi - 0.5), pd), bNeg = pdPhase(0.5 + std::fabs(psi - 0.5), pd);
  const double xbp = readPairD(t.data, pk, lb, bPos, nullptr), xbn = readPairD(t.data, pk, lb, bNeg, nullptr);
  double fp = 1.0;  // the value stage's slope at v = x(a) (the mix is 0 at the crossing)
  (void)valueStageD(valueShape(clampD(c.fold, 0.0, 1.0), clampD(c.drive, 0.0, 1.0), clampD(c.bias, -1.0, 1.0)), xa, &fp);
  return (toPositive ? 1.0 : -1.0) * (xbp + xbn - 2.0 * xa) * fp;
}

void liveResidual(int32_t k, double d, double* r1, double* r2) noexcept {
  if (k < -static_cast<int32_t>(kD) || k >= static_cast<int32_t>(kD) || !(d >= 0.0)) {
    *r1 = *r2 = 0.0;
    return;
  }
  const double x = (d > 1.0 ? 1.0 : d) * kP;
  uint32_t m = static_cast<uint32_t>(x);
  if (m >= kP) m = kP - 1;
  const double fr = x - m;
  const uint32_t row = static_cast<uint32_t>(k + static_cast<int32_t>(kD));
  *r1 = kResiduals.r1[row][m] + fr * (kResiduals.r1[row][m + 1] - kResiduals.r1[row][m]);
  *r2 = kResiduals.r2[row][m] + fr * (kResiduals.r2[row][m + 1] - kResiduals.r2[row][m]);
}

double shapeCurve(const FrameTableView& t, float position, const LiveLevels& lv, double u) noexcept {
  return readPairD(t.data, pickD(t, position), lv, clampD(u, 0.0, 1.0), nullptr);
}

namespace {

// WT.3 (wave_warp.h shapeValue): the value stage per lane — WT.6 the bias's asymmetry w = (v + b·(v² − ½))/(1 + |b|/2)
// (with biasOn), p = fold(w + b) (θ = 0: w + b, the same less its offset b), then without drive (g = 0) p − fold(b),
// with it k(g)·tanh(g·(p − c)) + (c − fold(b))/√(1 + g²), c = p at v = 0 (BR22.E). One tanh and at most three half-turn
// sines a frame (CP.2: fastSinPi of x/π: relative error ~1e-7 near 0, so sin(θu)/sin θ keeps its precision at a small
// θ; 1.44e-7 absolute at most).
template <class S>
__forceinline typename S::F valueStageS(typename S::F v, typename S::F theta, typename S::F g, typename S::F bias,
                                        bool foldOn, bool driveOn, bool biasOn) noexcept {
  using F = typename S::F;
  const F one = S::set(1.0f), half = S::set(0.5f);
  F p = v, silent = S::zero();
  if (biasOn) {
    const F norm = S::div(one, S::fma(S::abs(bias), half, one));
    p = S::mul(S::fma(bias, S::fma(v, v, S::set(-0.5f)), v), norm);
    silent = S::mul(S::mul(bias, S::set(-0.5f)), norm);
  }
  F offset = S::zero(), centre = silent;
  if (foldOn) {
    const F invPi = S::set(static_cast<float>(1.0 / std::numbers::pi));
    const F soft = S::lt(theta, S::set(static_cast<float>(0.5 * std::numbers::pi)));
    // (AQ.1: its gain is a sine and a division: 1, and no lane unfolded, unless a lane's θ is below π/2)
    const bool gained = S::any(soft);
    F off = S::zero(), norm = one;
    if (gained) {
      off = S::eq(theta, S::zero());
      norm = S::select(soft, S::div(one, S::fastSinPi(S::mul(theta, invPi))), one);
    }
    auto fold = [&](F u) {
      const F y = S::fastSinPi(S::mul(S::mul(theta, u), invPi));
      return gained ? S::select(off, u, S::mul(y, norm)) : y;
    };
    if (biasOn) {
      p = S::add(p, bias);
      offset = fold(bias);
      if (driveOn) centre = fold(S::add(silent, bias));
    }
    p = fold(p);
  }
  const F plain = foldOn && biasOn ? S::sub(p, offset) : p;
  if (!driveOn) return plain;
  const F off = S::eq(g, S::zero()), gs = S::select(off, one, g), g2 = S::mul(gs, gs);
  const F k = S::div(S::sqrt(S::fma(g2, half, one)), gs);  // driveNorm
  if (!biasOn) return S::select(off, p, S::mul(S::exactTanh(S::mul(g, p)), k));
  const F rest = S::div(S::sub(centre, offset), S::sqrt(S::add(g2, one)));  // driveRest
  return S::select(off, plain, S::fma(S::exactTanh(S::mul(g, S::sub(p, centre))), k, rest));
}
// The value stage's band spread (wave_live.h liveSpeedScale without kLiveBandScale):
// (1 + θ·(1 + |bias|))·(1 + g)·(1 + |bias|) (WT.6: the bias's quadratic).
template <class S>
__forceinline typename S::F valueSpreadS(typename S::F theta, typename S::F g, typename S::F bias) noexcept {
  const auto b1 = S::add(S::set(1.0f), S::abs(bias));
  return S::mul(S::mul(S::fma(theta, b1, S::set(1.0f)), S::add(S::set(1.0f), g)), b1);
}
// Phase distortion of a tap: a + pd·sin(2πa)/(2π); *slope = 1 + pd·cos(2πa); *dadp = sin(2πa)/(2π).
template <class S>
__forceinline typename S::F pdTapS(typename S::F a, typename S::F pd, typename S::F* slope,
                                   typename S::F* dadp) noexcept {
  using F = typename S::F;
  constexpr float k2Pi = static_cast<float>(2.0 * std::numbers::pi);
  // CP.2: sin(2πa) = sin(π·2a) and cos(2πa) = sin(π·(2a + ½)) by the half-turn polynomial (fastSinPi: abs. error
  // 1.44e-7, a phase error of pd·2e-8 cycles; lane-count independent) instead of two SVML sines (16 % of a held note).
  const F h = S::add(a, a);
  const F sn = S::fastSinPi(h);
  const F cs = S::fastSinPi(S::add(h, S::set(0.5f)));
  *slope = S::fma(pd, cs, S::set(1.0f));
  const F d = S::mul(sn, S::set(1.0f / k2Pi));
  if (dadp != nullptr) *dadp = d;
  return S::fma(pd, d, a);
}


}  // namespace


namespace detail {
namespace {

// ---- wavetable_live ---------------------------------------------------------------------------------------------
constexpr uint32_t kFadeChunk = kFrameTableFadeChunk;

// The kernel's inputs: phase 0, position 1, warp 2, fold 3, sync 4, pd 5, drive 6, bias 7 (WT.3), mode 8, corr 9 (the
// Spl-specialisable inputs a prefix, the consts last: dsp/atoms.cpp).
// The controls and their slots in WavetableLiveState::prevCtl:
enum : uint32_t { kCtlWarp, kCtlFold, kCtlSync, kCtlPd, kCtlDrive, kCtlBias, kCtlCount };
constexpr uint32_t kCtlIn[kCtlCount] = {2, 3, 4, 5, 6, 7};
constexpr uint32_t kLiveInputs = 10;
constexpr bool isConstInput(uint32_t i) noexcept { return i == 8 || i == 9; }

struct LiveArgs {
  const float* in[kLiveInputs];  // at the run's first frame (the consts as given)
  uint32_t spl;        // Spl bits of in[]
  uint32_t f0;         // the run's first frame in the block
  uint32_t total;      // the block's frames (the param ramps' length)
  bool last;           // the run ends the block: the controls' block values become the previous ones
  bool foldOn;         // fold may be non-zero this block
  bool pdOn, driveOn, biasOn;  // WT.3: likewise (each costs its sines / tanh only then)
  float os;            // the region's factor (the base increment = os × the increment here)
};

// Where an event's residuals go: the slot k samples from the current one (k ∈ [−kD, kD)).
// The ring of the state (a lane of it), as the 8-lane and 1-lane runs keep it.
struct RingSink {
  WavetableLiveState& st;
  uint32_t lane;
  float& at(int32_t k) const noexcept {
    return st.ring[(st.ringPos + static_cast<uint32_t>(k + static_cast<int32_t>(kRing))) & (kRing - 1)][lane];
  }
};
// CP.2: the time-vectorised run's linear output buffer: the slot read at frame j is lin[j], so the current slot of the
// event's frame fe (read kD frames later) is lin[fe + kD].
struct LinSink {
  float* lin;
  uint32_t fe;
  float& at(int32_t k) const noexcept { return lin[static_cast<int32_t>(fe + kD) + k]; }
};

// Stamps one event's residuals around the current slot. RT-safe.
template <class Sink>
inline void stampEvent(const Sink& sk, double d, double jump, double kink) noexcept {
  if (!(d >= 0.0)) return;
  if (d > 1.0) d = 1.0;
  for (int32_t k = -static_cast<int32_t>(kD); k < static_cast<int32_t>(kD); ++k) {
    double r1, r2;
    liveResidual(k, d, &r1, &r2);
    sk.at(k) += static_cast<float>(jump * r1 + kink * r2);
  }
}

// The events of one lane between its previous and its current sample (wave_live.h "Corrections"). RT-safe.
template <class Sink>
void laneEvents(const FrameTableView& t, const Sink& sink, WarpMode mode, float phi,
                float prevPhi, float psi, float prevPsi, bool wrapped, float s, float warp, float fold, float inc,
                float position, float psiRate, float speedA, float speedB, float prevSpeedA,
                float prevSpeedB, float dW, float psiRate0, float pd, float drive, float bias) noexcept {
  const LiveControls c{mode, warp, fold, (static_cast<double>(s) - 1.0) / (kSyncMaxRatio - 1.0), pd, drive, bias};
  const double sd = s;
  const double psiRateIn = psiRate;  // ψ per sample
  if (mode == WarpMode::Mirror && dW != 0.0f && (warp > 0.0f) != (warp - dW > 0.0f)) {
    // The warp crossed 0 (between the previous sample and this one): a corner in the mix.
    const double d = static_cast<double>(warp) / static_cast<double>(dW);
    stampEvent(sink, d, 0.0, static_cast<double>(dW) * liveMirrorCrossing(t, position, c, psi, warp > 0.0f, speedA, speedB));
  }
  // TMM.18: φ moves forwards or backwards (a negative frequency): the sign of psiRate0 = ±inc·s, ψ's rate at φ = 0.
  // ψ is handled in φ's direction and, as before for a forward φ, a sample where ψ moves against it (a sync falling
  // faster than φ·s rises) has no events. An event at a breakpoint is the step from the value just BEFORE it in time
  // (read at the previous sample's levels) to the value just AFTER it (this sample's levels): forwards from the left
  // limit to the right one, backwards from the right limit to the left one. The slope jump is per sample of time,
  // (g_after − g_before)·rate with the signed rate; the times since the events are distances in ψ over |rate|.
  // Backwards is the forward case mirrored in time: at φ's wrap the forward case takes ψ's rate on the φ ≈ 0 side
  // (after the reset), so the backward one takes it there too (before the reset: psiRate0, without φ·Δs).
  // tests/dsp/test_wave_live.cpp: a reversed phase at static controls gives the forward spectrum within −130 dB.
  if (!(inc > 0.0f) || psiRate0 == 0.0f) return;
  const bool fwd = psiRate0 > 0.0f;
  const bool backWrap = wrapped && !fwd;
  const double rate = backWrap ? static_cast<double>(psiRate0) : psiRateIn;  // ψ per sample
  if (!(fwd ? rate > 0.0 : rate < 0.0)) return;
  const double ar = std::fabs(rate);
  auto stepAt = [&](double before, int sideBefore, double after, int sideAfter, double& jump) {
    double gb = 0, ga = 0;
    const double yb = liveValueAtPsi(t, position, c, before, inc, sideBefore, &gb, prevSpeedA, prevSpeedB);
    const double ya = liveValueAtPsi(t, position, c, after, inc, sideAfter, &ga, speedA, speedB);
    jump = ya - yb;
    return (ga - gb) * rate;
  };
  // A kink at k crossed in the direction of motion.
  auto kinkStep = [&](double k, double& jump) { return fwd ? stepAt(k, -1, k, +1, jump) : stepAt(k, +1, k, -1, jump); };
  // The kink inside a sub-period (Mirror: ½, while the second tap is in; Pulse width: w).
  double kinkAt = -1.0;
  if (mode == WarpMode::Mirror && warp != 0.0f) kinkAt = 0.5;
  if (mode == WarpMode::PulseWidth && warp != 0.0f) kinkAt = pulseWidth(warp);
  const double dp = static_cast<double>(psi), dpp = static_cast<double>(prevPsi);
  if (wrapped) {
    // A sync reset at φ's wrap (also the plain cycle wrap when s = 1): d = time since it, in samples.
    double end = sd - std::floor(sd);  // ψ as φ → 1 (its left limit)
    if (end == 0.0) end = 1.0;
    double jump = 0, j2 = 0;
    if (phi < prevPhi) {  // forwards: ψ ran dpp → end, reset to 0, ran on to dp
      const double dphi = static_cast<double>(phi) + 1.0 - static_cast<double>(prevPhi);
      const double d = dphi > 0.0 ? static_cast<double>(phi) / dphi : 0.0;
      const double kink = stepAt(end, -1, 0.0, +1, jump);
      stampEvent(sink, d, jump, kink);
      if (kinkAt > 0.0) {
        if (dp >= kinkAt) {
          const double kk = kinkStep(kinkAt, j2);
          stampEvent(sink, (dp - kinkAt) / ar, j2, kk);
        }
        if (dpp < kinkAt && kinkAt <= end) {
          const double kk = kinkStep(kinkAt, j2);
          stampEvent(sink, d + (end - kinkAt) / ar, j2, kk);
        }
      }
    } else {  // backwards: ψ ran dpp → 0, jumped to end, ran down to dp
      const double dphi = static_cast<double>(prevPhi) + 1.0 - static_cast<double>(phi);
      const double d = dphi > 0.0 ? (1.0 - static_cast<double>(phi)) / dphi : 0.0;
      const double kink = stepAt(0.0, +1, end, -1, jump);
      stampEvent(sink, d, jump, kink);
      if (kinkAt > 0.0) {
        if (dp < kinkAt && kinkAt < end) {
          const double kk = kinkStep(kinkAt, j2);
          stampEvent(sink, (kinkAt - dp) / ar, j2, kk);
        }
        if (dpp >= kinkAt) {
          const double kk = kinkStep(kinkAt, j2);
          stampEvent(sink, d + kinkAt / ar, j2, kk);
        }
      }
    }
    return;
  }
  if (fwd ? dp < dpp : dp > dpp) {
    // ψ wrapped (a sub-period boundary): its two ends' slopes.
    double j = 0;
    if (fwd) {
      const double span = dp + 1.0 - dpp;
      const double kw = stepAt(1.0, -1, 0.0, +1, j);
      stampEvent(sink, span > 0.0 ? dp / span : 0.0, j, kw);
      if (kinkAt > 0.0) {
        if (dp >= kinkAt) {
          const double kk = kinkStep(kinkAt, j);
          stampEvent(sink, (dp - kinkAt) / ar, j, kk);
        }
        if (dpp < kinkAt) {
          const double kk = kinkStep(kinkAt, j);
          stampEvent(sink, (dp + 1.0 - kinkAt) / ar, j, kk);
        }
      }
    } else {
      const double span = dpp + 1.0 - dp;
      const double kw = stepAt(0.0, +1, 1.0, -1, j);
      stampEvent(sink, span > 0.0 ? (1.0 - dp) / span : 0.0, j, kw);
      if (kinkAt > 0.0) {
        if (dp < kinkAt) {
          const double kk = kinkStep(kinkAt, j);
          stampEvent(sink, (kinkAt - dp) / ar, j, kk);
        }
        if (dpp >= kinkAt) {
          const double kk = kinkStep(kinkAt, j);
          stampEvent(sink, (kinkAt + 1.0 - dp) / ar, j, kk);
        }
      }
    }
    return;
  }
  if (kinkAt > 0.0 && (fwd ? (dpp < kinkAt && dp >= kinkAt) : (dpp >= kinkAt && dp < kinkAt))) {
    double j = 0;
    const double kk = kinkStep(kinkAt, j);
    stampEvent(sink, (dp - kinkAt) / (dp - dpp), j, kk);
  }
}

// kN (SW.J1): a frame count known at compile time (1: the per-frame pair's step, a loop's one frame a call), else 0
// (n at run time). With kN = 1 the frame loop and the controls' block-end copy fold to straight-line code.
template <class S, WarpMode M, bool kCorr, uint32_t kN = 0>
void liveRun(const FrameTableView& t, WavetableLiveState& st, const LiveArgs& a, uint32_t nRun, float* out) noexcept {
  using F = typename S::F;
  constexpr uint32_t W = S::kW;
  const uint32_t n = kN != 0 ? kN : nRun;
  const bool posSpl = splBit(a.spl, 1);
  // (SW.J1: one Pick written in place: pickFramesInto)
  Pick<S> pk;
  if (posSpl) pickFramesInto<S>(t, S::load(a.in[1]), pk);
  const F half = S::set(0.5f);
  {
    // A lane without a previous sample ramps from its first value (its previous-block values are not its own).
    const F primed0 = S::load(st.primed);
    for (uint32_t c = 0; c < kCtlCount; ++c)
      if (splBit(a.spl, kCtlIn[c]))
        S::store(st.prevCtl[c], S::select(primed0, S::load(st.prevCtl[c]), S::load(a.in[kCtlIn[c]])));
  }
  // CP.2: c only when the warp moved; CP.3: kept in the state across calls (a loop runs this a frame a call), NaN where
  // none is kept yet (exactExp is elementwise: the same c whether computed now or kept).
  [[maybe_unused]] F bendC = S::load(st.bendC);
  [[maybe_unused]] F bendWarp = S::select(S::ne(bendC, S::zero()), S::load(st.bendW), S::set(std::numeric_limits<float>::quiet_NaN()));
  for (uint32_t f = 0; f < n; ++f) {
    const size_t o = static_cast<size_t>(f) * W;
    const F primed = S::load(st.primed);
    const F phi = S::load(a.in[0] + (splBit(a.spl, 0) ? 0 : o));
    const F prevPhi = S::load(st.prevPhase);
    const float rampT = static_cast<float>(a.f0 + f + 1) / static_cast<float>(a.total);
    const F warp = control<S>(a.in[2], splBit(a.spl, 2), st.prevCtl[kCtlWarp], primed, f, rampT, -1.0f, 1.0f);
    const F sync = control<S>(a.in[4], splBit(a.spl, 4), st.prevCtl[kCtlSync], primed, f, rampT, 0.0f, 1.0f);
    // The increment estimate (as the readers): the smaller of the last two wrapped |Δφ|.
    const F dl = detail::ft::phaseDelta<S>(phi, prevPhi);
    const F inc = S::min(dl, S::load(st.prevDelta));
    S::store(st.prevDelta, dl);
    // TMM.18: the direction φ moves in (a negative frequency runs it backwards): the sign of this sample's wrapped Δφ.
    // The speeds below are signed with it, so ψ′'s two parts (e·s and φ·Δs) add with their true signs.
    const F d0 = S::sub(phi, prevPhi);
    const F dir = S::select(S::lt(S::sub(d0, S::round(d0)), S::zero()), S::set(-1.0f), S::set(1.0f));
    const F incDir = S::mul(inc, dir);
    // ψ = frac(φ·s) with the product's rounding error kept.
    const F s = S::fma(sync, S::set(static_cast<float>(kSyncMaxRatio - 1.0)), S::set(1.0f));
    const F prod = S::mul(phi, s);
    const F err = S::fma(phi, s, S::neg(prod));
    F sub = S::floor(prod);
    F psi = S::add(S::sub(prod, sub), err);
    const F fl = S::floor(psi);
    sub = S::add(sub, fl);
    psi = S::sub(psi, fl);
    // The warp's taps, their slope a′ = ∂a/∂ψ and ∂a/∂warp.
    F ta = psi, tb = psi, mix = S::zero(), slopeA = S::set(1.0f), dadw = S::zero();
    if constexpr (M == WarpMode::Bend) {
      // CP.2: c = 2^(−2·warp) only when the warp moved (a held or param-rate warp: once per run).
      if (S::any(S::ne(warp, bendWarp))) {
        bendWarp = warp;
        bendC = S::exactExp(S::mul(warp, S::set(static_cast<float>(-2.0 * std::numbers::ln2))));
      }
      const F c = bendC;
      const F den = S::fma(S::sub(S::set(1.0f), c), psi, c);
      ta = S::div(psi, den);  // (a division: ψ·(1/den) rounds twice, 2.5e-5 off at a steep table)
      slopeA = S::div(c, S::mul(den, den));
      dadw = S::mul(S::mul(S::set(static_cast<float>(2.0 * std::numbers::ln2)), slopeA),
                    S::mul(psi, S::sub(S::set(1.0f), psi)));
    } else if constexpr (M == WarpMode::Mirror) {
      const F lo = S::lt(psi, half);
      const F fwd = S::bnot(S::bxor(lo, S::gt(warp, S::zero())));
      tb = S::select(fwd, psi, S::sub(S::set(1.0f), psi));
      mix = S::abs(warp);
    } else {
      const F pw = S::fma(warp, S::set(static_cast<float>(-(0.5 - kPulseMinWidth))), half);
      const F lo = S::lt(psi, pw);
      slopeA = S::select(lo, S::div(half, pw), S::div(half, S::sub(S::set(1.0f), pw)));
      ta = S::select(lo, S::mul(psi, slopeA), S::fma(S::sub(psi, pw), slopeA, half));
      // ∂a/∂pw = −ψ/(2pw²) below w, (ψ − 1)/(2(1 − pw)²) above; ∂pw/∂warp = −15/32.
      const F dadpw = S::select(lo, S::neg(S::mul(S::mul(psi, slopeA), S::mul(slopeA, S::set(2.0f)))),
                                S::mul(S::sub(psi, S::set(1.0f)), S::mul(S::mul(slopeA, slopeA), S::set(2.0f))));
      dadw = S::mul(dadpw, S::set(static_cast<float>(-(0.5 - kPulseMinWidth))));
    }
    // WT.3: phase distortion on each tap: a → a + pd·sin(2πa)/(2π); its slope multiplies a′ and ∂a/∂w, and a moving pd
    // moves the read by ∂a/∂pd·Δpd.
    F pd = S::zero(), dadp = S::zero(), slopeB = S::set(1.0f), dP = S::zero();
    if (a.pdOn) {
      pd = control<S>(a.in[5], splBit(a.spl, 5), st.prevCtl[kCtlPd], primed, f, rampT, -1.0f, 1.0f);
      F g = S::zero();
      ta = pdTapS<S>(ta, pd, &g, &dadp);
      slopeA = S::mul(slopeA, g);
      dadw = S::mul(dadw, g);
      if constexpr (M == WarpMode::Mirror) tb = pdTapS<S>(tb, pd, &slopeB, nullptr);
      dP = S::select(primed, S::sub(pd, S::load(st.prevP)), S::zero());
      S::store(st.prevP, pd);
    } else {
      S::store(st.prevP, S::zero());  // (pd is 0 while off: a later block starts from there)
    }
    // ψ per sample: φ's increment times s, plus what a moving s adds (φ·Δs), and the warp's own motion (∂a/∂w·Δw).
    const F dS = S::select(primed, S::sub(s, S::load(st.prevS)), S::zero());
    const F dW = S::select(primed, S::sub(warp, S::load(st.prevW)), S::zero());
    S::store(st.prevS, s);
    S::store(st.prevW, warp);
    const F rate = S::fma(phi, dS, S::mul(incDir, s));  // signed: ψ per sample
    F fold = S::zero(), theta = S::zero(), drive = S::zero(), gain = S::zero(), bias = S::zero();
    // The read's band (wave_live.h "Level choice"): base-rate speeds from the representative increment of the base
    // level, scaled by kLiveBandScale and the value stage's spread ((1 + θ·(1 + |bias|))·(1 + g); WT.3).
    F lvScale = S::set(static_cast<float>(kLiveBandScale));
    if (a.foldOn) {
      fold = control<S>(a.in[3], splBit(a.spl, 3), st.prevCtl[kCtlFold], primed, f, rampT, 0.0f, 1.0f);
      theta = S::mul(fold, S::set(static_cast<float>(kFoldMaxTheta)));
    }
    if (a.driveOn) {
      drive = control<S>(a.in[6], splBit(a.spl, 6), st.prevCtl[kCtlDrive], primed, f, rampT, 0.0f, 1.0f);
      gain = S::mul(drive, S::set(static_cast<float>(kDriveMaxGain)));
    }
    if (a.biasOn) bias = control<S>(a.in[7], splBit(a.spl, 7), st.prevCtl[kCtlBias], primed, f, rampT, -1.0f, 1.0f);
    if (a.foldOn || a.driveOn || a.biasOn) lvScale = S::mul(lvScale, valueSpreadS<S>(theta, gain, bias));
    const F osF = S::set(a.os);
    const F incRep = S::gather(t.bucketTop, detail::ft::levelBucket<S>(S::mul(inc, osF)));
    const F rateRep = S::fma(S::mul(phi, dS), osF, S::mul(S::mul(incRep, dir), s));  // base-rate ψ per sample (signed)
    // A tap's level speed: |a′·ψ′ + ∂a/∂w·Δw| (analytic: smooth except where a′ jumps, which the corrections
    // handle), scaled by the band headroom and the fold's spread.
    const F speedA =
        S::mul(S::abs(S::fma(S::fma(dadw, dW, S::mul(dadp, dP)), osF, S::mul(rateRep, slopeA))), lvScale);
    const Lv<S> lvA = levelsFor<S>(t, speedA);
    if (!posSpl) pickFramesInto<S>(t, S::load(a.in[1] + o), pk);
    F v = readPair<S>(t.data, lvA, ta, pk);
    F speedB = S::zero();
    if constexpr (M == WarpMode::Mirror) {
      speedB = S::mul(S::abs(S::mul(rateRep, slopeB)), lvScale);
      if (S::any(S::ne(mix, S::zero()))) {
        const F vb = readPair<S>(t.data, levelsFor<S>(t, speedB), tb, pk);
        v = S::fma(mix, S::sub(vb, v), v);
      }
    }
    const F y = valueStageS<S>(v, theta, gain, bias, a.foldOn, a.driveOn, a.biasOn);
    if constexpr (kCorr) {
      float* slot = st.ring[st.ringPos];
      S::store(slot, S::add(S::load(slot), y));
      // Events: φ wrapped, ψ wrapped (sub-period count changed), or a kink crossed (the lane handler decides).
      // TMM.18: either way (a backward φ wraps from near 0 to near 1).
      const F wrapped = S::band(primed, S::gt(S::abs(d0), S::set(0.5f)));
      const F prevSub = S::load(st.prevSub);
      F ev = S::bor(wrapped, S::band(primed, S::ne(sub, prevSub)));
      if constexpr (M != WarpMode::Bend) {
        const F prevPsi = S::load(st.prevPsi);
        const F k = M == WarpMode::Mirror ? half : S::fma(warp, S::set(static_cast<float>(-(0.5 - kPulseMinWidth))), half);
        const F on = M == WarpMode::Mirror ? S::ne(mix, S::zero()) : S::ne(warp, S::zero());
        // Crossed upwards (forward) or downwards (TMM.18: backward).
        ev = S::bor(ev, S::band(S::band(primed, on), S::bor(S::band(S::lt(prevPsi, k), S::ge(psi, k)),
                                                             S::band(S::ge(prevPsi, k), S::lt(psi, k)))));
        if constexpr (M == WarpMode::Mirror)  // the warp crossed 0
          ev = S::bor(ev, S::band(primed, S::bxor(S::gt(warp, S::zero()), S::gt(S::sub(warp, dW), S::zero()))));
      }
      if (S::any(ev)) {
        alignas(32) float m[8], vPhi[8], vPrevPhi[8], vPsi[8], vPrevPsi[8], vWrap[8], vS[8], vWarp[8], vFold[8], vInc[8],
            vPos[8], vSa[8], vSb[8];
        alignas(32) float vRate[8], vPsa[8], vPsb[8], vDw[8], vDir[8], vPd[8], vDrive[8], vBias[8];
        S::store(vPd, pd);
        S::store(vDrive, drive);
        S::store(vBias, bias);
        S::store(vDw, dW);
        S::store(vDir, S::mul(incDir, s));  // ψ's rate at φ = 0 (its sign: φ's direction)
        S::store(vSa, speedA);
        S::store(vSb, speedB);
        S::store(vRate, rate);
        S::store(vPsa, S::load(st.prevSpA));
        S::store(vPsb, S::load(st.prevSpB));
        S::store(m, ev);
        S::store(vPhi, phi);
        S::store(vPrevPhi, prevPhi);
        S::store(vPsi, psi);
        S::store(vPrevPsi, S::load(st.prevPsi));
        S::store(vWrap, wrapped);
        S::store(vS, s);
        S::store(vWarp, warp);
        S::store(vFold, fold);
        S::store(vInc, inc);
        S::store(vPos, S::load(a.in[1] + (posSpl ? 0 : o)));
        for (uint32_t l = 0; l < W; ++l)
          if (std::bit_cast<uint32_t>(m[l]) != 0)
            laneEvents(t, RingSink{st, l}, M, vPhi[l], vPrevPhi[l], vPsi[l], vPrevPsi[l], std::bit_cast<uint32_t>(vWrap[l]) != 0,
                       vS[l], vWarp[l], vFold[l], vInc[l], vPos[l], vRate[l], vSa[l], vSb[l], vPsa[l], vPsb[l], vDw[l],
                       vDir[l], vPd[l], vDrive[l], vBias[l]);
      }
      float* outSlot = st.ring[(st.ringPos + kD) & (kRing - 1)];
      S::store(out + o, S::load(outSlot));
      S::store(outSlot, S::zero());
      st.ringPos = (st.ringPos + 1) & (kRing - 1);
      S::store(st.prevSub, sub);
      S::store(st.prevSpA, speedA);
      S::store(st.prevSpB, speedB);
    } else {
      S::store(out + o, y);
    }
    S::store(st.prevPsi, psi);
    S::store(st.prevPhase, phi);
    S::store(st.primed, S::ones());
  }
  if constexpr (M == WarpMode::Bend) {
    S::store(st.bendW, bendWarp);
    S::store(st.bendC, bendC);
  }
  if (a.last && n > 0) {
    // The value a param-rate control ramps from next block. AU.fold: also after an audio-rate block (the compiler's
    // param ramp, TX.smooth, feeds a moving param per sample, then the param itself again once it rests): the last
    // frame's value, so the next param-rate block continues from where the ramp ended instead of jumping back to the
    // value before it (a click at the end of every knob move or lane step on a live control).
    for (uint32_t c = 0; c < kCtlCount; ++c)
      S::store(st.prevCtl[c], S::load(a.in[kCtlIn[c]] + (splBit(a.spl, kCtlIn[c]) ? 0 : static_cast<size_t>(n - 1) * W)));
  }
}

// CP.2: one lane, 8 consecutive frames per vector (time-vectorised). The 8-lane run costs the same at any occupancy
// and the 1-lane run (SSE lane 0) costs about as much per frame as the 8-lane one (both are bound by the length of a
// frame's work, not by its width), so a group with a few voices runs each one here, 8 frames a step: the same S8
// operations element by element, so a frame's output and the lane's state are bit for bit what liveRun<S8> gives that
// lane (tests/dsp/test_wave_live.cpp CP.2). What liveRun reads as "the previous sample" (phase, |Δφ|, ψ, its
// sub-period, warp, sync ratio, pd, the level speeds, primed) is the vector shifted by one frame with the carry from
// the step before. The correction ring is unrolled into lin[] (LinSink): the slot read at frame j is lin[j], its first
// kRing entries the ring as it stands; y of frame f lands in lin[f + kD], in frame order with the events' stamps.
// st: this lane's state in lane 0; a.in: the 1-lane layout (a Spl input: the lane's value at [0]); n % 8 == 0,
// n ≤ kTimeChunk. RT-safe.
constexpr uint32_t kTimeChunk = 128;

__forceinline __m256 shiftIn(__m256 v, float carry) noexcept {  // [carry, v0 … v6]
  const __m256 r = _mm256_permutevar8x32_ps(v, _mm256_setr_epi32(7, 0, 1, 2, 3, 4, 5, 6));
  return _mm256_blend_ps(r, _mm256_set1_ps(carry), 1);
}
__forceinline float lastOf(__m256 v) noexcept {
  return _mm256_cvtss_f32(_mm256_permutevar8x32_ps(v, _mm256_set1_epi32(7)));
}

// liveRunT's control at frames f … f + 7 (SW.J3: a function forced inline — as a lambda MSVC's link-time inliner
// left it a call once the run grew, and each call spilled the loop's live vectors).
// `ramps`: a param-rate control differs from its value of the last block (AQ.1: at rest they are their values, and the
// run needs no rampT; a lane without a previous sample has its first values as the previous ones: no ramp either).
__forceinline __m256 controlT(const LiveArgs& a, const WavetableLiveState& st, uint32_t c, bool ramps, uint32_t f,
                              __m256 rampT, float lo, float hi) noexcept {
  const uint32_t i = kCtlIn[c];
  __m256 v;
  if (splBit(a.spl, i)) {
    v = S8::set(a.in[i][0]);
    if (ramps) {
      const __m256 pv = S8::set(st.prevCtl[c][0]);
      v = S8::fma(S8::sub(v, pv), rampT, pv);
    }
  } else {
    v = _mm256_loadu_ps(a.in[i] + f);
  }
  return S8::min(S8::max(v, S8::set(lo)), S8::set(hi));
}

// AQ.1: a lane whose warp and sync are params that rest at 0 (now, over the last block and in its state): the warp map
// and the sync are the identity (s = 1, ψ = φ − ⌊φ⌋, slope 1) and nothing of them moves. The usual live Wavetable: an
// envelope on the fold or the phase distortion alone.
bool restsT(const WavetableLiveState& st, const LiveArgs& a) noexcept {
  if (!splBit(a.spl, 2) || !splBit(a.spl, 4) || a.in[2][0] != 0.0f || a.in[4][0] != 0.0f) return false;
  if (std::bit_cast<uint32_t>(st.primed[0]) == 0) return true;
  return st.prevCtl[kCtlWarp][0] == 0.0f && st.prevCtl[kCtlSync][0] == 0.0f && st.prevW[0] == 0.0f && st.prevS[0] == 1.0f;
}

// kRest (Bend only): restsT's lane, the same values with the identities left out. n ≤ kTimeChunk, a multiple of 8.
template <WarpMode M, bool kCorr, bool kRest>
void liveRunT(const FrameTableView& t, WavetableLiveState& st, const LiveArgs& a, uint32_t n, float* out) noexcept {
  static_assert(!kRest || M == WarpMode::Bend);
  using S = S8;
  using F = S::F;
  const bool posSpl = splBit(a.spl, 1);
  const bool phSpl = splBit(a.spl, 0);
  const Pick<S> pkSpl = posSpl ? pickFrames<S>(t, S::set(a.in[1][0])) : Pick<S>{};
  const Held held{pkSpl.off, posSpl ? static_cast<uint32_t>(_mm256_cvtsi256_si32(pkSpl.step)) : 0u, pkSpl.w};
  const F half = S::set(0.5f);
  const uint32_t limit = t.frames * t.frameStride + 8;  // SW.J3: the readable floats (frame_table.h)
  // A lane without a previous sample ramps from its first value (its previous-block values are not its own).
  if (std::bit_cast<uint32_t>(st.primed[0]) == 0)
    for (uint32_t c = 0; c < kCtlCount; ++c)
      if (splBit(a.spl, kCtlIn[c])) st.prevCtl[c][0] = a.in[kCtlIn[c]][0];
  bool ramps = false;
  for (uint32_t c = 0; c < kCtlCount; ++c)
    ramps = ramps || (splBit(a.spl, kCtlIn[c]) && a.in[kCtlIn[c]][0] != st.prevCtl[c][0]);
  alignas(32) float lin[kTimeChunk + kRing];
  if constexpr (kCorr) {
    for (uint32_t j = 0; j < kRing; ++j) lin[j] = st.ring[(st.ringPos + kD + j) & (kRing - 1)][0];
    for (uint32_t j = kRing; j < n + kRing; ++j) lin[j] = 0.0f;
  }
  float cPhi = st.prevPhase[0], cDelta = st.prevDelta[0], cPsi = st.prevPsi[0], cSub = st.prevSub[0];
  float cW = st.prevW[0], cS = st.prevS[0], cP = st.prevP[0], cSpA = st.prevSpA[0], cSpB = st.prevSpB[0];
  float cPrimed = st.primed[0];
  const F iota = _mm256_setr_ps(1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f);
  const F totalF = S::set(static_cast<float>(a.total));
  // CP.3: the lane's kept (warp, c) pair, broadcast (NaN: none yet); stored back from the last frame.
  [[maybe_unused]] F bendC = S::set(st.bendC[0]);
  [[maybe_unused]] F bendWarp = st.bendC[0] != 0.0f ? S::set(st.bendW[0]) : S::set(std::numeric_limits<float>::quiet_NaN());
  for (uint32_t f = 0; f < n; f += 8) {
    const F primed = _mm256_blend_ps(S::ones(), S::set(cPrimed), 1);
    const F phi = phSpl ? S::set(a.in[0][0]) : _mm256_loadu_ps(a.in[0] + f);
    const F prevPhi = shiftIn(phi, cPhi);
    // (liveRun's float(f0 + f + 1) / float(total): the integers are exact in float)
    F rampT = S::zero();
    if (ramps) rampT = S::div(S::add(S::set(static_cast<float>(a.f0 + f)), iota), totalF);
    const F warp = kRest ? S::zero() : controlT(a, st, kCtlWarp, ramps, f, rampT, -1.0f, 1.0f);
    const F sync = kRest ? S::zero() : controlT(a, st, kCtlSync, ramps, f, rampT, 0.0f, 1.0f);
    const F dl = detail::ft::phaseDelta<S>(phi, prevPhi);
    const F inc = S::min(dl, shiftIn(dl, cDelta));
    const F d0 = S::sub(phi, prevPhi);
    const F dir = S::select(S::lt(S::sub(d0, S::round(d0)), S::zero()), S::set(-1.0f), S::set(1.0f));
    const F incDir = S::mul(inc, dir);
    F s = S::set(1.0f), sub, psi;
    if constexpr (kRest) {
      sub = S::floor(phi);
      psi = S::sub(phi, sub);
    } else {
      s = S::fma(sync, S::set(static_cast<float>(kSyncMaxRatio - 1.0)), S::set(1.0f));
      const F prod = S::mul(phi, s);
      const F err = S::fma(phi, s, S::neg(prod));
      sub = S::floor(prod);
      psi = S::add(S::sub(prod, sub), err);
    }
    const F fl = S::floor(psi);
    sub = S::add(sub, fl);
    psi = S::sub(psi, fl);
    F ta = psi, tb = psi, mix = S::zero(), slopeA = S::set(1.0f), dadw = S::zero();
    if constexpr (kRest) {
    } else if constexpr (M == WarpMode::Bend) {
      if (S::any(S::ne(warp, bendWarp))) {
        bendWarp = warp;
        bendC = S::exactExp(S::mul(warp, S::set(static_cast<float>(-2.0 * std::numbers::ln2))));
      }
      const F c = bendC;
      const F den = S::fma(S::sub(S::set(1.0f), c), psi, c);
      ta = S::div(psi, den);
      slopeA = S::div(c, S::mul(den, den));
      dadw = S::mul(S::mul(S::set(static_cast<float>(2.0 * std::numbers::ln2)), slopeA),
                    S::mul(psi, S::sub(S::set(1.0f), psi)));
    } else if constexpr (M == WarpMode::Mirror) {
      const F lo = S::lt(psi, half);
      const F fwd = S::bnot(S::bxor(lo, S::gt(warp, S::zero())));
      tb = S::select(fwd, psi, S::sub(S::set(1.0f), psi));
      mix = S::abs(warp);
    } else {
      const F pw = S::fma(warp, S::set(static_cast<float>(-(0.5 - kPulseMinWidth))), half);
      const F lo = S::lt(psi, pw);
      slopeA = S::select(lo, S::div(half, pw), S::div(half, S::sub(S::set(1.0f), pw)));
      ta = S::select(lo, S::mul(psi, slopeA), S::fma(S::sub(psi, pw), slopeA, half));
      const F dadpw = S::select(lo, S::neg(S::mul(S::mul(psi, slopeA), S::mul(slopeA, S::set(2.0f)))),
                                S::mul(S::sub(psi, S::set(1.0f)), S::mul(S::mul(slopeA, slopeA), S::set(2.0f))));
      dadw = S::mul(dadpw, S::set(static_cast<float>(-(0.5 - kPulseMinWidth))));
    }
    F pd = S::zero(), dadp = S::zero(), slopeB = S::set(1.0f), dP = S::zero();
    if (a.pdOn) {
      pd = controlT(a, st, kCtlPd, ramps, f, rampT, -1.0f, 1.0f);
      F g = S::zero();
      ta = pdTapS<S>(ta, pd, &g, &dadp);
      slopeA = kRest ? g : S::mul(slopeA, g);
      if constexpr (!kRest) dadw = S::mul(dadw, g);
      if constexpr (M == WarpMode::Mirror) tb = pdTapS<S>(tb, pd, &slopeB, nullptr);
      dP = S::select(primed, S::sub(pd, shiftIn(pd, cP)), S::zero());
    }
    F dS = S::zero(), dW = S::zero(), rate = incDir;
    if constexpr (!kRest) {
      dS = S::select(primed, S::sub(s, shiftIn(s, cS)), S::zero());
      dW = S::select(primed, S::sub(warp, shiftIn(warp, cW)), S::zero());
      rate = S::fma(phi, dS, S::mul(incDir, s));
    }
    F fold = S::zero(), theta = S::zero(), drive = S::zero(), gain = S::zero(), bias = S::zero();
    F lvScale = S::set(static_cast<float>(kLiveBandScale));
    if (a.foldOn) {
      fold = controlT(a, st, kCtlFold, ramps, f, rampT, 0.0f, 1.0f);
      theta = S::mul(fold, S::set(static_cast<float>(kFoldMaxTheta)));
    }
    if (a.driveOn) {
      drive = controlT(a, st, kCtlDrive, ramps, f, rampT, 0.0f, 1.0f);
      gain = S::mul(drive, S::set(static_cast<float>(kDriveMaxGain)));
    }
    if (a.biasOn) bias = controlT(a, st, kCtlBias, ramps, f, rampT, -1.0f, 1.0f);
    if (a.foldOn || a.driveOn || a.biasOn) lvScale = S::mul(lvScale, valueSpreadS<S>(theta, gain, bias));
    const F osF = S::set(a.os);
    const F incRep = bucketTopT(t, S::mul(inc, osF));
    F rateRep = incRep, speedA;
    if constexpr (kRest) {
      speedA = a.pdOn ? S::mul(S::abs(S::fma(S::mul(dadp, dP), osF, S::mul(S::mul(incRep, dir), slopeA))), lvScale)
                      : S::mul(incRep, lvScale);
    } else {
      rateRep = S::fma(S::mul(phi, dS), osF, S::mul(S::mul(incRep, dir), s));
      speedA = S::mul(S::abs(S::fma(S::fma(dadw, dW, S::mul(dadp, dP)), osF, S::mul(rateRep, slopeA))), lvScale);
    }
    const Lv<S> lvA = levelsForT(t, speedA);
    const F posV = posSpl ? S::set(a.in[1][0]) : _mm256_loadu_ps(a.in[1] + f);
    F v = posSpl ? readPairH(t.data, limit, lvA, ta, held) : readPairT(t.data, limit, lvA, ta, pickFrames<S>(t, posV));
    F speedB = S::zero();
    if constexpr (M == WarpMode::Mirror) {
      speedB = S::mul(S::abs(S::mul(rateRep, slopeB)), lvScale);
      if (S::any(S::ne(mix, S::zero()))) {
        const Lv<S> lvB = levelsForT(t, speedB);
        const F vb = posSpl ? readPairH(t.data, limit, lvB, tb, held) : readPairT(t.data, limit, lvB, tb, pickFrames<S>(t, posV));
        v = S::fma(mix, S::sub(vb, v), v);
      }
    }
    const F y = valueStageS<S>(v, theta, gain, bias, a.foldOn, a.driveOn, a.biasOn);
    if constexpr (kCorr) {
      const F wrapped = S::band(primed, S::gt(S::abs(d0), S::set(0.5f)));
      F ev = S::bor(wrapped, S::band(primed, S::ne(sub, shiftIn(sub, cSub))));
      const F prevPsi = shiftIn(psi, cPsi);
      if constexpr (M != WarpMode::Bend) {
        const F k = M == WarpMode::Mirror ? half : S::fma(warp, S::set(static_cast<float>(-(0.5 - kPulseMinWidth))), half);
        const F on = M == WarpMode::Mirror ? S::ne(mix, S::zero()) : S::ne(warp, S::zero());
        ev = S::bor(ev, S::band(S::band(primed, on), S::bor(S::band(S::lt(prevPsi, k), S::ge(psi, k)),
                                                             S::band(S::ge(prevPsi, k), S::lt(psi, k)))));
        if constexpr (M == WarpMode::Mirror)
          ev = S::bor(ev, S::band(primed, S::bxor(S::gt(warp, S::zero()), S::gt(S::sub(warp, dW), S::zero()))));
      }
      if (!S::any(ev)) {
        _mm256_storeu_ps(lin + f + kD, S::add(_mm256_loadu_ps(lin + f + kD), y));
      } else {
        alignas(32) float m[8], vY[8], vPhi[8], vPrevPhi[8], vPsi[8], vPrevPsi[8], vWrap[8], vS[8], vWarp[8], vFold[8],
            vInc[8], vPos[8], vSa[8], vSb[8];
        alignas(32) float vRate[8], vPsa[8], vPsb[8], vDw[8], vDir[8], vPd[8], vDrive[8], vBias[8];
        S::store(vY, y);
        S::store(vPd, pd);
        S::store(vDrive, drive);
        S::store(vBias, bias);
        S::store(vDw, dW);
        S::store(vDir, S::mul(incDir, s));
        S::store(vSa, speedA);
        S::store(vSb, speedB);
        S::store(vRate, rate);
        S::store(vPsa, shiftIn(speedA, cSpA));
        S::store(vPsb, shiftIn(speedB, cSpB));
        S::store(m, ev);
        S::store(vPhi, phi);
        S::store(vPrevPhi, prevPhi);
        S::store(vPsi, psi);
        S::store(vPrevPsi, prevPsi);
        S::store(vWrap, wrapped);
        S::store(vS, s);
        S::store(vWarp, warp);
        S::store(vFold, fold);
        S::store(vInc, inc);
        S::store(vPos, posV);
        // In frame order, as liveRun: this frame's y into its slot, then its events' stamps.
        for (uint32_t j = 0; j < 8; ++j) {
          lin[f + j + kD] += vY[j];
          if (std::bit_cast<uint32_t>(m[j]) != 0)
            laneEvents(t, LinSink{lin, f + j}, M, vPhi[j], vPrevPhi[j], vPsi[j], vPrevPsi[j],
                       std::bit_cast<uint32_t>(vWrap[j]) != 0, vS[j], vWarp[j], vFold[j], vInc[j], vPos[j], vRate[j],
                       vSa[j], vSb[j], vPsa[j], vPsb[j], vDw[j], vDir[j], vPd[j], vDrive[j], vBias[j]);
        }
      }
      cSub = lastOf(sub);
      cSpA = lastOf(speedA);
      cSpB = lastOf(speedB);
    } else {
      _mm256_storeu_ps(out + f, y);
    }
    cPhi = lastOf(phi);
    cDelta = lastOf(dl);
    cPsi = lastOf(psi);
    cW = lastOf(warp);
    cS = lastOf(s);
    cP = a.pdOn ? lastOf(pd) : 0.0f;
    cPrimed = std::bit_cast<float>(0xFFFFFFFFu);
  }
  if (n == 0) return;
  if constexpr (kCorr) {
    std::memcpy(out, lin, n * sizeof(float));
    for (uint32_t j = 0; j < kRing; ++j) st.ring[(st.ringPos + n + kD + j) & (kRing - 1)][0] = lin[n + j];
    st.ringPos = (st.ringPos + n) & (kRing - 1);
    st.prevSub[0] = cSub;
    st.prevSpA[0] = cSpA;
    st.prevSpB[0] = cSpB;
  }
  st.prevPhase[0] = cPhi;
  st.prevDelta[0] = cDelta;
  st.prevPsi[0] = cPsi;
  st.prevW[0] = cW;
  st.prevS[0] = cS;
  st.prevP[0] = cP;
  st.primed[0] = cPrimed;
  if constexpr (kRest) {
    st.bendW[0] = 0.0f;
    st.bendC[0] = 1.0f;
  } else if constexpr (M == WarpMode::Bend) {
    st.bendW[0] = lastOf(bendWarp);
    st.bendC[0] = lastOf(bendC);
  }
  if (a.last)
    for (uint32_t c = 0; c < kCtlCount; ++c)
      st.prevCtl[c][0] = a.in[kCtlIn[c]][splBit(a.spl, kCtlIn[c]) ? 0 : n - 1];
}

// One lane in the 1-lane layout: 8 frames a step, the rest (n % 8) by the 1-lane run (the same state). RT-safe.
template <WarpMode M, bool kCorr>
void liveRunLane(const FrameTableView& t, WavetableLiveState& st, const LiveArgs& a, uint32_t n, float* out) noexcept {
  const uint32_t n8 = n & ~7u;
  if (n8 > 0) {
    LiveArgs at = a;
    at.last = a.last && n8 == n;
    if constexpr (M == WarpMode::Bend) {
      if (restsT(st, a)) liveRunT<M, kCorr, true>(t, st, at, n8, out);
      else liveRunT<M, kCorr, false>(t, st, at, n8, out);
    } else {
      liveRunT<M, kCorr, false>(t, st, at, n8, out);
    }
  }
  if (n8 < n) {
    LiveArgs ar = a;
    for (uint32_t i = 0; i < kLiveInputs; ++i)
      if (!isConstInput(i) && !splBit(ar.spl, i)) ar.in[i] += n8;
    ar.f0 += n8;
    liveRun<S1, M, kCorr>(t, st, ar, n - n8, out + n8);
  }
}

// n frames, crossfaded while the state's fade runs (AU.fold: frame_table_slot.h "Publication", chunk by chunk).
template <class S, WarpMode M, bool kCorr, bool kTime = false>
void liveSpan(const FrameTableSlot::Entry& newest, WavetableLiveState& s, const LiveArgs& a0, uint32_t n,
              float* out) noexcept {  // RT-safe
  constexpr uint32_t W = S::kW;
  // CP.2: kTime (S1 layout): one lane of a sparse group, 8 frames a step.
  auto runOne = [](const FrameTableView& t, WavetableLiveState& st, const LiveArgs& a, uint32_t m, float* o) noexcept {
    if constexpr (kTime) liveRunLane<M, kCorr>(t, st, a, m, o);
    else liveRun<S, M, kCorr>(t, st, a, m, o);
  };
  const uint32_t fadeFrames = frameTableFadeFrames(s.sampleRate > 0.0f ? s.sampleRate : newest.view.sampleRate);
  uint32_t f0 = 0;
  while (f0 < n) {
    const FrameTableFade fd = frameTableFade(&newest, s, fadeFrames);
    LiveArgs a = a0;
    for (uint32_t i = 0; i < kLiveInputs; ++i)
      if (!isConstInput(i) && !splBit(a.spl, i)) a.in[i] += static_cast<size_t>(f0) * W;
    a.f0 += f0;
    float* o = out + static_cast<size_t>(f0) * W;
    if (fd.from == nullptr) {
      runOne(fd.to->view, s, a, n - f0, o);
      return;
    }
    uint32_t m = n - f0 < kFadeChunk ? n - f0 : kFadeChunk;
    if (s.fadeLeft < m) m = s.fadeLeft;
    alignas(32) float old[kFadeChunk * 8];
    WavetableLiveState so = s;  // the old table's run on a copy (its history is discarded, its held-back outputs are not)
    LiveArgs ao = a;
    ao.last = false;
    a.last = a0.last && f0 + m == n;
    runOne(fd.from->view, so, ao, m, old);
    runOne(fd.to->view, s, a, m, o);
    frameTableFadeMix(o, old, m, W, fadeFrames, s.fadeLeft);
    s.fadeLeft -= m;
    // What the corrections hold back leaves the ring in later frames, each at that frame's weight: without the old
    // table's part there the first kD frames of every chunk were the new table alone, and in a feedback loop (one frame
    // a call) all of them: a table swap was a step.
    if constexpr (kCorr)
      for (uint32_t j = 0; j < kRing && j < s.fadeLeft; ++j) {
        const uint32_t r = (s.ringPos + kD + j) & (kRing - 1);  // (both runs moved the position alike)
        frameTableFadeMix(s.ring[r], so.ring[r], 1, W, fadeFrames, s.fadeLeft - j);
      }
    f0 += m;
  }
}

template <class S, bool kTime = false>
void liveDispatch(const FrameTableSlot::Entry& e, WavetableLiveState& s, const LiveArgs& a, uint32_t n, float* out,
                  uint32_t variant) noexcept {  // RT-safe
  switch (variant) {
    case 0: liveSpan<S, WarpMode::Bend, false, kTime>(e, s, a, n, out); break;
    case 1: liveSpan<S, WarpMode::Bend, true, kTime>(e, s, a, n, out); break;
    case 2: liveSpan<S, WarpMode::Mirror, false, kTime>(e, s, a, n, out); break;
    case 3: liveSpan<S, WarpMode::Mirror, true, kTime>(e, s, a, n, out); break;
    case 4: liveSpan<S, WarpMode::PulseWidth, false, kTime>(e, s, a, n, out); break;
    default: liveSpan<S, WarpMode::PulseWidth, true, kTime>(e, s, a, n, out); break;
  }
}

// CP.2 / AQ.1 (KernelInfo::readsLanes, kernel.h "Occupied lanes"): a voice group's call of 8+ frames runs each occupied
// lane by itself, 8 frames a step (liveRunT; its inputs de-interleaved kLaneChunk frames at a time), instead of the
// 8-lane form, whose cost is 8 lanes' at any occupancy — and at 8 of 8 too: 8 frames of one voice read their rows from
// one window of its table and share its levels, 8 voices never do. An occupied lane's output and state are what the
// 8-lane call gives it, bit for bit. A free lane outputs 0 and its state returns to the initial one (zeros: no
// previous sample, an empty correction ring), so the voice that next takes it starts as on a fresh state.
constexpr uint32_t kLiveSparseLanes = kWaveLiveSparseLanes;  // calls of < 8 frames (the 8-lane form above it)
constexpr uint32_t kLaneChunk = kTimeChunk;  // frames per de-interleaved chunk (the region's n·block frames in pieces)
constexpr uint32_t kTransposeLanes = 3;      // from here on 8×8 transposes beat a gather per lane (and a store per value)
// The per-lane rows of the state: kLaneRows without a stride (what the per-frame forms copy), kAllRows with its rows.
constexpr uint32_t kLaneRows = static_cast<uint32_t>(offsetof(WavetableLiveState, wait) / (8 * sizeof(float)));
constexpr uint32_t kAllRows = static_cast<uint32_t>(offsetof(WavetableLiveState, generation) / (8 * sizeof(float)));
static_assert(offsetof(WavetableLiveState, wait) == kLaneRows * 8 * sizeof(float) &&
                  offsetof(WavetableLiveState, generation) == kAllRows * 8 * sizeof(float),
              "the per-lane part is [8] rows");

__forceinline void transpose8(__m256 (&r)[8]) noexcept {
  const __m256 t0 = _mm256_unpacklo_ps(r[0], r[1]), t1 = _mm256_unpackhi_ps(r[0], r[1]);
  const __m256 t2 = _mm256_unpacklo_ps(r[2], r[3]), t3 = _mm256_unpackhi_ps(r[2], r[3]);
  const __m256 t4 = _mm256_unpacklo_ps(r[4], r[5]), t5 = _mm256_unpackhi_ps(r[4], r[5]);
  const __m256 t6 = _mm256_unpacklo_ps(r[6], r[7]), t7 = _mm256_unpackhi_ps(r[6], r[7]);
  const __m256 u0 = _mm256_shuffle_ps(t0, t2, _MM_SHUFFLE(1, 0, 1, 0)), u1 = _mm256_shuffle_ps(t0, t2, _MM_SHUFFLE(3, 2, 3, 2));
  const __m256 u2 = _mm256_shuffle_ps(t1, t3, _MM_SHUFFLE(1, 0, 1, 0)), u3 = _mm256_shuffle_ps(t1, t3, _MM_SHUFFLE(3, 2, 3, 2));
  const __m256 u4 = _mm256_shuffle_ps(t4, t6, _MM_SHUFFLE(1, 0, 1, 0)), u5 = _mm256_shuffle_ps(t4, t6, _MM_SHUFFLE(3, 2, 3, 2));
  const __m256 u6 = _mm256_shuffle_ps(t5, t7, _MM_SHUFFLE(1, 0, 1, 0)), u7 = _mm256_shuffle_ps(t5, t7, _MM_SHUFFLE(3, 2, 3, 2));
  r[0] = _mm256_permute2f128_ps(u0, u4, 0x20);
  r[1] = _mm256_permute2f128_ps(u1, u5, 0x20);
  r[2] = _mm256_permute2f128_ps(u2, u6, 0x20);
  r[3] = _mm256_permute2f128_ps(u3, u7, 0x20);
  r[4] = _mm256_permute2f128_ps(u0, u4, 0x31);
  r[5] = _mm256_permute2f128_ps(u1, u5, 0x31);
  r[6] = _mm256_permute2f128_ps(u2, u6, 0x31);
  r[7] = _mm256_permute2f128_ps(u3, u7, 0x31);
}
// c frames of 8 interleaved lanes, `step` floats apart (8: every frame) ↔ 8 runs of c frames.
void splitLanes(const float* src, size_t step, uint32_t c, float (*dst)[kLaneChunk]) noexcept {
  uint32_t f = 0;
  for (; f + 8 <= c; f += 8) {
    __m256 r[8];
    for (uint32_t j = 0; j < 8; ++j) r[j] = _mm256_loadu_ps(src + (f + j) * step);
    transpose8(r);
    for (uint32_t l = 0; l < 8; ++l) _mm256_storeu_ps(dst[l] + f, r[l]);
  }
  for (; f < c; ++f)
    for (uint32_t l = 0; l < 8; ++l) dst[l][f] = src[f * step + l];
}
void joinLanes(const float* const (&src)[8], uint32_t c, float* dst, size_t step) noexcept {
  uint32_t f = 0;
  for (; f + 8 <= c; f += 8) {
    __m256 r[8];
    for (uint32_t l = 0; l < 8; ++l) r[l] = _mm256_loadu_ps(src[l] + f);
    transpose8(r);
    for (uint32_t j = 0; j < 8; ++j) _mm256_storeu_ps(dst + (f + j) * step, r[j]);
  }
  for (; f < c; ++f)
    for (uint32_t l = 0; l < 8; ++l) dst[f * step + l] = src[l][f];
}

// ---- WV.1: strides (wave_live.h "Stride") -----------------------------------------------------------------------------
constexpr uint32_t kStrideRate = kLiveStrideRate;
constexpr uint32_t kMaxStride = 4;   // (×16 at a quarter)
constexpr uint32_t kWaitRows = kD * (kMaxStride - 1);
static_assert(sizeof(WavetableLiveState::wait) == kWaitRows * 8 * sizeof(float));
constexpr uint32_t kWaitPad = 16;    // room before a run's outputs for the ones that waited
constexpr uint32_t kSwitchSkip = 32;    // region frames a new stride's run needs before its output is whole: its delay and
                                        // its events' reach before it, 4·kD + kD·stride at most
constexpr uint32_t kSwitchFrames = 512;  // ... and the region frames both strides run at a change (fewer in a shorter call)
constexpr uint32_t kSwitchMin = 64;      // the shortest call that changes a stride

// The lanes of a call that run alike, each on its own copy of the state (lane 0 = its lane).
struct LaneSet {
  WavetableLiveState* st[8];
  uint32_t lane[8];
  uint32_t count = 0;
  void add(WavetableLiveState& s, uint32_t l) noexcept {
    st[count] = &s;
    lane[count++] = l;
  }
};
enum class Ramp : uint8_t { None, In, Out };
struct SpanMode {
  uint32_t stride = 1;  // every stride-th frame is computed, the others are 0 (its outputs × stride: one level)
  uint32_t wait = 0;    // outputs held back beyond the corrections' delay (in strides)
  bool add = false;     // add to `out` instead of writing its frames
  Ramp ramp = Ramp::None;
  uint32_t rampEnd = 0;  // region frame where the ramp is done
};

// Runs the set's lanes over the call's first n region frames (`total`: all of them, what a param ramps over), chunk by
// chunk, so what a chunk writes stays in L1. L 8: the group's layout, a lane that is not in the set 0. A stride reads the
// LAST frame of each group of `stride`, so all strides share the frames at the ends of calls. RT-safe.
template <uint32_t L>
void laneSpan(const FrameTableSlot::Entry& e, const LiveArgs& a0, uint32_t n, uint32_t total, float* out,
              const LaneSet& set, uint32_t variant, const SpanMode& sp) noexcept {
  const uint32_t S = sp.stride, m = n / S;
  const size_t step = static_cast<size_t>(S) * L, first = static_cast<size_t>(S - 1) * L;
  alignas(32) float buf[kLiveInputs][L][kLaneChunk];  // (touched: the per-sample inputs' rows only)
  alignas(32) float y[L][kWaitPad + kLaneChunk];
  const float* rows[8] = {};
  bool split = false;  // the inputs as 8×8 transposes
  if constexpr (L == 8) split = set.count >= kTransposeLanes;
  const bool whole = split && !sp.add;  // ... and the output
  if (whole) {
    uint32_t in = 0;
    for (uint32_t k = 0; k < set.count; ++k) in |= 1u << set.lane[k];
    for (uint32_t l = 0; l < L; ++l) {
      rows[l] = y[l] + kWaitPad - sp.wait;
      if (((in >> l) & 1u) == 0) std::memset(y[l], 0, sizeof y[l]);
    }
  }
  const int32_t s8 = static_cast<int32_t>(step);
  const __m256i far8 = _mm256_setr_epi32(0, s8, 2 * s8, 3 * s8, 4 * s8, 5 * s8, 6 * s8, 7 * s8);
  for (uint32_t j0 = 0; j0 < m; j0 += kLaneChunk) {
    const uint32_t c = m - j0 < kLaneChunk ? m - j0 : kLaneChunk;
    const size_t at = first + j0 * step;
    if constexpr (L == 8)
      if (split)
        for (uint32_t i = 0; i < kLiveInputs; ++i)
          if (!isConstInput(i) && !splBit(a0.spl, i)) splitLanes(a0.in[i] + at, step, c, buf[i]);
    float* chunk = out + j0 * step;
    if (!sp.add && !whole && (S > 1 || set.count != 1)) std::memset(chunk, 0, c * step * sizeof(float));
    for (uint32_t k = 0; k < set.count; ++k) {
      const uint32_t l = set.lane[k];
      WavetableLiveState& st = *set.st[k];
      LiveArgs a = a0;
      a.f0 = j0;
      a.total = total / S;
      a.last = a0.last && j0 + c == m;
      for (uint32_t i = 0; i < kLiveInputs; ++i) {
        if (isConstInput(i)) continue;
        if (splBit(a.spl, i)) {
          a.in[i] = a0.in[i] + l;  // a pattern: the lane's value
          continue;
        }
        const float* src = a0.in[i] + at + l;
        if (step == 1) {
          a.in[i] = src;
          continue;
        }
        float* b = buf[i][l];
        a.in[i] = b;
        if (split) continue;
        uint32_t f = 0;
        for (; f + 8 <= c; f += 8) _mm256_store_ps(b + f, _mm256_i32gather_ps(src + f * step, far8, 4));
        for (; f < c; ++f) b[f] = src[f * step];
      }
      float* o1 = y[l] + kWaitPad - sp.wait;
      for (uint32_t w = 0; w < sp.wait; ++w) o1[w] = st.wait[w][0];
      liveDispatch<S1, true>(e, st, a, c, y[l] + kWaitPad, variant);
      for (uint32_t w = 0; w < sp.wait; ++w) st.wait[w][0] = o1[c + w];
      if (S > 1) {
        const __m256 g = _mm256_set1_ps(static_cast<float>(S));
        for (uint32_t f = 0; f < c; f += 8) _mm256_storeu_ps(o1 + f, _mm256_mul_ps(_mm256_loadu_ps(o1 + f), g));
      }
      if (sp.ramp != Ramp::None)  // (smoothstep: no corner a decimator would let through)
        for (uint32_t f = 0; f < c; ++f) {
          const float r = static_cast<float>((j0 + f + 1) * S);
          float x = (r - kSwitchSkip) / static_cast<float>(sp.rampEnd - kSwitchSkip);
          x = x > 0.0f ? (x < 1.0f ? x : 1.0f) : 0.0f;
          const float w = x * x * (3.0f - 2.0f * x);
          o1[f] *= sp.ramp == Ramp::In ? w : 1.0f - w;
        }
      if (whole) continue;
      if (sp.add) {
        for (uint32_t f = 0; f < c; ++f) chunk[first + f * step + l] += o1[f];
        continue;
      }
      if constexpr (L == 8) {
        if (set.count == 1) {
          // SW.J1: a lone voice's frames are written as whole vectors (its value in its lane, 0 elsewhere).
          alignas(32) uint32_t keep[8] = {};
          keep[l] = 0xFFFFFFFFu;
          const __m256 mk = _mm256_load_ps(reinterpret_cast<const float*>(keep));
          for (uint32_t f = 0; f < c; ++f)
            _mm256_storeu_ps(chunk + first + f * step, _mm256_and_ps(_mm256_broadcast_ss(o1 + f), mk));
          continue;
        }
      }
      for (uint32_t f = 0; f < c; ++f) chunk[first + f * step + l] = o1[f];
    }
    if (whole) {
      if (S > 1) std::memset(chunk, 0, c * step * sizeof(float));
      joinLanes(rows, c, chunk + first, step);
    }
  }
}

void liveLanes(const FrameTableSlot::Entry& e, WavetableLiveState& s, const LiveArgs& a0, uint32_t n, float* out,
               uint32_t active, uint32_t variant) noexcept {  // RT-safe
  auto rows = [](WavetableLiveState& st) { return reinterpret_cast<float(*)[8]>(&st); };
  float(*sr)[8] = rows(s);
  for (uint32_t l = 0; l < 8; ++l)
    if (((active >> l) & 1u) == 0)
      for (uint32_t r = 0; r < kLaneRows; ++r) sr[r][l] = 0.0f;
  // Each occupied lane on its own copy of the state (lane 0 = its lane; the group's words as the call starts).
  constexpr size_t kWords = offsetof(WavetableLiveState, generation);
  WavetableLiveState ls[8];
  LaneSet set;
  for (uint32_t m = active & 0xFFu; m != 0; m &= m - 1) {
    const uint32_t l = static_cast<uint32_t>(std::countr_zero(m));
    WavetableLiveState& st = ls[set.count];
    std::memcpy(reinterpret_cast<char*>(&st) + kWords, reinterpret_cast<const char*>(&s) + kWords, sizeof s - kWords);
    float(*lr)[8] = rows(st);
    for (uint32_t r = 0; r < kLaneRows; ++r) lr[r][0] = sr[r][l];
    set.add(st, l);
  }
  if (set.count == 0) {
    std::memset(out, 0, static_cast<size_t>(n) * 8 * sizeof(float));
    return;
  }
  laneSpan<8>(e, a0, n, n, out, set, variant, {});
  for (uint32_t k = 0; k < set.count; ++k) {
    const float(*lr)[8] = rows(ls[k]);
    for (uint32_t r = 0; r < kLaneRows; ++r) sr[r][set.lane[k]] = lr[r][0];
  }
  // The group's words after the call: every lane's run steps them alike (the table's fade, the ring position).
  std::memcpy(reinterpret_cast<char*>(&s) + kWords, reinterpret_cast<const char*>(&ls[0]) + kWords, sizeof s - kWords);
}

// WV.1: the highest |value| of an input over a call and its largest step per base frame, read once per base frame (what
// enters the region is the base rate's signal). A pattern: over its ramp from the block before. RT-safe.
template <class S>
struct Reach {
  typename S::F top, step;
};
template <class S>
__forceinline Reach<S> reachOf(const LiveArgs& a, const WavetableLiveState& s, uint32_t c, uint32_t n, uint32_t os) noexcept {
  using F = typename S::F;
  const uint32_t i = kCtlIn[c];
  F prev = S::load(a.in[i]);
  F top = S::abs(prev), step = S::zero();
  if (splBit(a.spl, i)) {
    const F was = S::select(S::load(s.primed), S::load(s.prevCtl[c]), prev);
    return {S::max(top, S::abs(was)), S::mul(S::abs(S::sub(prev, was)), S::set(static_cast<float>(os) / static_cast<float>(n)))};
  }
  for (uint32_t f = os - 1; f < n; f += os) {
    const F v = S::load(a.in[i] + static_cast<size_t>(f) * S::kW);
    top = S::max(top, S::abs(v));
    step = S::max(step, S::abs(S::sub(v, prev)));
    prev = v;
  }
  return {top, step};
}

// The rates a call's lanes may run at: bit masks of the lanes that need no more than ×4 / ×8, and of those that are
// clear of the limits (a lane goes to a longer stride only there, so one near a limit does not go to and fro).
struct StrideMasks {
  uint32_t x4 = 0, x8 = 0, x4Clear = 0, x8Clear = 0;
};
// The limits (wave_live.h "Stride"), per base frame: the read's speed in cycles, the same times the value stage's
// spread, the motion of sync's ratio, of warp and pd (`pulse`: the warp of
// Pulse width, whose kink moves with it), of the value stage's angle, and of the position in table frames
// (its blend has a corner at every frame it passes, uncorrected: p frames a base frame alias at 2p² / (2π·(n − 0.4))²).
struct StrideLimit {
  float speed, band, sync, warp, pulse, value, frame;
};
constexpr StrideLimit kLimitX4{0.028f, 0.25f, 0.003f, 0.003f, 1e-6f, 0.003f, 0.04f};
constexpr StrideLimit kLimitX8{0.15f, 0.35f, 0.004f, 0.004f, 0.001f, 0.003f, 0.1f};
constexpr float kLimitClear = 0.75f;

template <class S>
StrideMasks strideMasks(const LiveArgs& a, const WavetableLiveState& s, uint32_t n, uint32_t os, uint32_t variant,
                        uint32_t frames) noexcept {  // RT-safe
  using F = typename S::F;
  const F one = S::set(1.0f);
  auto k = [](double v) { return S::set(static_cast<float>(v)); };
  F inc = S::zero();
  if (!splBit(a.spl, 0)) {
    F prev = S::load(a.in[0]);
    prev = S::select(S::load(s.primed), S::load(s.prevPhase), prev);
    for (uint32_t f = os - 1; f < n; f += os) {
      const F phi = S::load(a.in[0] + static_cast<size_t>(f) * S::kW);
      const F d = S::sub(phi, prev);
      inc = S::max(inc, S::abs(S::sub(d, S::round(d))));
      prev = phi;
    }
  }
  const uint32_t mode = variant / 2;
  F warpStep = S::zero(), syncStep = S::zero(), pdStep = S::zero(), valueStep = S::zero();
  F speed = inc, spread = one;
  if ((variant & 1u) != 0) {  // (without corrections warp, sync and pd are 0)
    const Reach<S> w = reachOf<S>(a, s, kCtlWarp, n, os), sy = reachOf<S>(a, s, kCtlSync, n, os);
    warpStep = w.step;
    syncStep = S::mul(sy.step, k(kSyncMaxRatio - 1.0));
    speed = S::fma(speed, S::fma(S::min(sy.top, one), k(kSyncMaxRatio - 1.0), one), syncStep);
    const F top = S::min(w.top, one);
    if (mode == 0) {  // a Bend's slope is 4^|w| at most (≤ 1 + 3|w|), its motion ∂a/∂w ≤ ln 2 / 2
      speed = S::fma(speed, S::fma(top, k(3.0), one), S::mul(warpStep, k(0.5 * std::numbers::ln2)));
    } else if (mode == 2) {  // Pulse width's ½ / w at its narrow side
      const F slope = S::div(k(0.5), S::fma(top, k(-(0.5 - kPulseMinWidth)), k(0.5)));
      speed = S::mul(S::fma(warpStep, k(0.5 - kPulseMinWidth), speed), slope);
    }
    if (a.pdOn) {
      const Reach<S> p = reachOf<S>(a, s, kCtlPd, n, os);
      pdStep = p.step;
      speed = S::fma(speed, S::add(one, S::min(p.top, one)), S::mul(pdStep, k(0.5 / std::numbers::pi)));
    }
  }
  if (a.foldOn || a.driveOn || a.biasOn) {
    const Reach<S> none{S::zero(), S::zero()};
    const Reach<S> f = a.foldOn ? reachOf<S>(a, s, kCtlFold, n, os) : none;
    const Reach<S> d = a.driveOn ? reachOf<S>(a, s, kCtlDrive, n, os) : none;
    const Reach<S> b = a.biasOn ? reachOf<S>(a, s, kCtlBias, n, os) : none;
    const F theta = S::mul(S::min(f.top, one), k(kFoldMaxTheta)), gain = S::mul(S::min(d.top, one), k(kDriveMaxGain));
    const F bias = S::min(b.top, one);
    spread = valueSpreadS<S>(theta, gain, bias);
    // The angle's motion in cycles: θ·(u + bias) through the drive's gain, the gain's own, the bias's bend.
    const F turn = S::mul(S::fma(theta, b.step, S::mul(S::mul(f.step, k(kFoldMaxTheta)), S::add(one, bias))), k(0.5 / std::numbers::pi));
    valueStep = S::add(S::fma(turn, S::add(one, gain), b.step), S::mul(d.step, k(0.5 * kDriveMaxGain / std::numbers::pi)));
  }
  F frameStep = S::zero();
  if (frames > 1 && !splBit(a.spl, 1)) {  // (a held position does not move inside a call)
    F prev = S::load(a.in[1]);
    for (uint32_t f = os - 1; f < n; f += os) {
      const F v = S::load(a.in[1] + static_cast<size_t>(f) * S::kW);
      frameStep = S::max(frameStep, S::abs(S::sub(v, prev)));
      prev = v;
    }
    frameStep = S::mul(frameStep, S::set(static_cast<float>(frames - 1)));
  }
  const F band = S::mul(speed, spread);
  auto within = [&](const StrideLimit& l, float by) {
    const float warp = by * (mode == 2 ? l.pulse : l.warp);
    F ok = S::band(S::lt(speed, S::set(by * l.speed)), S::lt(band, S::set(by * l.band)));
    ok = S::band(ok, S::band(S::lt(syncStep, S::set(by * l.sync)), S::lt(warpStep, S::set(warp))));
    ok = S::band(ok, S::band(S::lt(pdStep, S::set(by * l.warp)), S::lt(valueStep, S::set(by * l.value))));
    ok = S::band(ok, S::lt(frameStep, S::set(by * l.frame)));
    alignas(32) float m[8] = {};
    S::store(m, ok);
    uint32_t bits = 0;
    for (uint32_t j = 0; j < S::kW; ++j) bits |= (std::bit_cast<uint32_t>(m[j]) >> 31) << j;
    return bits;
  };
  return {within(kLimitX4, 1.0f), within(kLimitX8, 1.0f), within(kLimitX4, kLimitClear), within(kLimitX8, kLimitClear)};
}

// Back to no stride (a loop's frames, fixed-rate forms): what a lane held back is dropped. RT-safe.
void leaveStrides(WavetableLiveState& s) noexcept {
  const __m256 v = _mm256_load_ps(s.stride);
  if (_mm256_testz_ps(_mm256_cmp_ps(v, _mm256_setzero_ps(), _CMP_NEQ_UQ), _mm256_castsi256_ps(_mm256_set1_epi32(-1))) != 0) return;
  std::memset(s.wait, 0, sizeof s.wait);
  std::memset(s.stride, 0, sizeof s.stride);
}

// WV.1: a call of whole base frames (n = base · os) in an automatic factor's region: each lane at the stride its call
// needs. The outputs come out kD·(os / kStrideRate) region frames late at every stride (1 base frame at ×16), with the
// corrections; without, at once. A lane that changes its stride runs both for up to kSwitchFrames and crossfades. RT-safe.
template <uint32_t L>
void liveStrided(const FrameTableSlot::Entry& e, WavetableLiveState& s, const LiveArgs& a0, uint32_t n, float* out,
                 uint32_t active, uint32_t variant, uint32_t os) noexcept {
  using S = std::conditional_t<L == 8, S8, S1>;
  constexpr size_t kWords = offsetof(WavetableLiveState, generation);
  auto rows = [](WavetableLiveState& st) { return reinterpret_cast<float(*)[8]>(&st); };
  float(*sr)[8] = rows(s);
  if constexpr (L == 8) {
    const uint32_t ran = static_cast<uint32_t>(_mm256_movemask_ps(_mm256_load_ps(s.primed)));
    if ((ran & ~active & 0xFFu) != 0) {  // freed lanes: back to the initial zeros
      alignas(32) uint32_t keep[8];
      for (uint32_t l = 0; l < 8; ++l) keep[l] = ((active >> l) & 1u) != 0 ? 0xFFFFFFFFu : 0u;
      const __m256 m = _mm256_load_ps(reinterpret_cast<const float*>(keep));
      for (uint32_t r = 0; r < kAllRows; ++r) _mm256_store_ps(sr[r], _mm256_and_ps(_mm256_load_ps(sr[r]), m));
    }
  }
  if (active == 0) {
    std::memset(out, 0, static_cast<size_t>(n) * L * sizeof(float));
    return;
  }
  const uint32_t longest = os / kStrideRate < kMaxStride ? os / kStrideRate : kMaxStride;
  const bool corr = (variant & 1u) != 0;
  const StrideMasks can = strideMasks<S>(a0, s, n, os, variant, e.view.frames);
  // A longer stride waits for the end of a table's crossfade; a shorter one does not (tables published without a pause
  // would hold it off for as long): both runs of the change then crossfade the tables alike, each on its own state.
  const bool mayChange = n >= kSwitchMin, mayGrow = s.fadeLeft == 0 && s.generation == e.generation;
  WavetableLiveState ls[8], was[8];
  LaneSet now[3], before[3];  // by stride: 1, 2, 4
  auto strideOf = [&](uint32_t l, uint32_t x4, uint32_t x8) {
    return ((x4 >> l) & 1u) != 0 ? longest : ((x8 >> l) & 1u) != 0 ? longest / 2 : 1u;
  };
  uint32_t count = 0;
  for (uint32_t m = active; m != 0; m &= m - 1, ++count) {
    const uint32_t l = static_cast<uint32_t>(std::countr_zero(m));
    WavetableLiveState& st = ls[count];
    std::memcpy(reinterpret_cast<char*>(&st) + kWords, reinterpret_cast<const char*>(&s) + kWords, sizeof s - kWords);
    float(*lr)[8] = rows(st);
    for (uint32_t r = 0; r < kAllRows; ++r) lr[r][0] = sr[r][l];
    if (s.ringPos != 0) {  // (after a loop's frames: the slots from the start)
      for (uint32_t j = 0; j < kRing; ++j) st.ring[j][0] = sr[offsetof(WavetableLiveState, ring) / 32 + ((j + s.ringPos) & (kRing - 1))][l];
      st.ringPos = 0;
    }
    const uint32_t cur = static_cast<uint32_t>(st.stride[0]);
    const uint32_t need = std::max(strideOf(l, can.x4, can.x8), 1u), clear = std::max(strideOf(l, can.x4Clear, can.x8Clear), 1u);
    uint32_t to = cur == 0 ? need : need < cur ? need : clear > cur && mayGrow ? clear : cur;
    if (cur != 0 && !mayChange) to = cur;
    auto at = [&](WavetableLiveState& x, uint32_t stride) {
      x.sampleRate = s.sampleRate / static_cast<float>(stride);
      x.fadeLeft = s.fadeLeft / stride;
    };
    if (cur != 0 && to != cur) {
      was[count] = st;
      at(was[count], cur);
      before[std::countr_zero(cur)].add(was[count], l);
      // The new stride starts from the lane's last frame (one the strides share), its corrections from nothing.
      st.prevDelta[0] *= static_cast<float>(to) / static_cast<float>(cur);
      for (auto& r : st.ring) r[0] = 0.0f;
      for (auto& r : st.wait) r[0] = 0.0f;
    }
    st.stride[0] = static_cast<float>(to);
    at(st, to);
    now[std::countr_zero(to)].add(st, l);
  }
  // First the lanes that keep their stride, then the changing ones' two halves of the crossfade.
  SpanMode sp;
  const uint32_t rampEnd = n < kSwitchFrames ? n : kSwitchFrames;
  auto run = [&](const LaneSet& set, uint32_t i, Ramp ramp, uint32_t frames, bool last) {
    if (set.count == 0) return;
    sp.stride = 1u << i;
    sp.wait = corr ? kD * (longest / sp.stride - 1) : 0;
    sp.ramp = ramp;
    sp.rampEnd = rampEnd;
    LiveArgs a = a0;
    a.last = last;
    a.os = static_cast<float>(os / sp.stride);
    laneSpan<L>(e, a, frames, n, out, set, variant, sp);
    sp.add = true;
  };
  for (uint32_t i = 0; i < 3; ++i) {
    LaneSet still, moved;
    for (uint32_t k = 0; k < now[i].count; ++k) {
      const uint32_t l = now[i].lane[k];
      const bool changes = s.stride[l] != 0.0f && static_cast<uint32_t>(s.stride[l]) != (1u << i);
      (changes ? moved : still).add(*now[i].st[k], l);
    }
    run(still, i, Ramp::None, n, true);
    run(moved, i, Ramp::In, n, true);
  }
  for (uint32_t i = 0; i < 3; ++i) run(before[i], i, Ramp::Out, rampEnd, false);
  uint32_t k = 0;
  for (uint32_t m = active; m != 0; m &= m - 1, ++k) {
    const uint32_t l = static_cast<uint32_t>(std::countr_zero(m));
    if (ls[k].ringPos != 0) {  // (a call of an odd number of base frames)
      float ring[kRing];
      for (uint32_t j = 0; j < kRing; ++j) ring[j] = ls[k].ring[(j + ls[k].ringPos) & (kRing - 1)][0];
      for (uint32_t j = 0; j < kRing; ++j) ls[k].ring[j][0] = ring[j];
      ls[k].ringPos = 0;
    }
    const float(*lr)[8] = rows(ls[k]);
    for (uint32_t r = 0; r < kAllRows; ++r) sr[r][l] = lr[r][0];
  }
  // The group's words: the table's fade in region frames.
  const WavetableLiveState& g = ls[0];
  s.generation = g.generation;
  s.fromGen = g.fromGen;
  s.fadeLeft = g.fadeLeft * static_cast<uint32_t>(g.stride[0]);
  s.ringPos = 0;
}

// AQ.1: a 1-lane op is one voice: 8 of its frames a step as well, kTimeChunk of them a run (liveRunT's buffer).
void liveOne(const FrameTableSlot::Entry& e, WavetableLiveState& s, const LiveArgs& a0, uint32_t n, float* out,
             uint32_t variant) noexcept {  // RT-safe
  for (uint32_t f0 = 0; f0 < n; f0 += kTimeChunk) {
    const uint32_t c = n - f0 < kTimeChunk ? n - f0 : kTimeChunk;
    LiveArgs a = a0;
    for (uint32_t i = 0; i < kLiveInputs; ++i)
      if (!isConstInput(i) && !splBit(a.spl, i)) a.in[i] += f0;
    a.f0 = f0;
    a.last = a0.last && f0 + c == n;
    liveDispatch<S1, true>(e, s, a, c, out + f0, variant);
  }
}

// CP.3: liveLanes for a call of n < 8 frames — what it gives, bit for bit (each occupied lane by the 1-lane run, S1:
// the same steps as the 8-lane form per lane; free lanes output 0 with their per-lane rows back to the initial zeros),
// without its per-call copies: each lane's rows moved into lane 0 of ONE scratch state whose group words are the
// state's (every lane's run steps them alike: the last lane's are kept), the inputs read in place a frame at a time.
void liveSmall(const FrameTableSlot::Entry& e, WavetableLiveState& s, const LiveArgs& a0, uint32_t n, float* out,
               uint32_t active, uint32_t variant) noexcept {  // RT-safe
  float(*sr)[8] = reinterpret_cast<float(*)[8]>(&s);
  // A free lane's rows go back to zeros — only where it ran since (a lane's run sets its `primed`; one that has not run
  // since it was cleared is zeros already), so a call of the same voices clears nothing.
  const uint32_t ran = static_cast<uint32_t>(_mm256_movemask_ps(_mm256_load_ps(s.primed)));
  if ((ran & ~active & 0xFFu) != 0) {
    alignas(32) uint32_t keep[8];
    for (uint32_t l = 0; l < 8; ++l) keep[l] = ((active >> l) & 1u) != 0 ? 0xFFFFFFFFu : 0u;
    const __m256 m = _mm256_load_ps(reinterpret_cast<const float*>(keep));
    for (uint32_t r = 0; r < kLaneRows; ++r) _mm256_store_ps(sr[r], _mm256_and_ps(_mm256_load_ps(sr[r]), m));
  }
  for (uint32_t f = 0; f < n; ++f) _mm256_storeu_ps(out + static_cast<size_t>(f) * 8, _mm256_setzero_ps());
  WavetableLiveState ls;
  float(*lr)[8] = reinterpret_cast<float(*)[8]>(&ls);
  constexpr size_t kWords = offsetof(WavetableLiveState, generation);
  uint32_t count = 0;
  alignas(32) float buf[kLiveInputs][8];
  alignas(32) float o1[8];
  for (uint32_t mk = active; mk != 0 && count < kLiveSparseLanes; mk &= mk - 1, ++count) {
    const uint32_t l = static_cast<uint32_t>(std::countr_zero(mk));
    // Lane 0 of a single-lane call runs on the state in place (the 1-lane run reads and writes lane 0 of each row and
    // the group words, nothing else); another lane through the scratch copy.
    const bool inPlace = l == 0 && count == 0 && (active & (active - 1)) == 0;
    if (!inPlace) {
      std::memcpy(reinterpret_cast<char*>(&ls) + kWords, reinterpret_cast<const char*>(&s) + kWords, sizeof(WavetableLiveState) - kWords);
      for (uint32_t r = 0; r < kLaneRows; ++r) lr[r][0] = sr[r][l];
    }
    LiveArgs a = a0;
    for (uint32_t i = 0; i < kLiveInputs; ++i) {
      if (isConstInput(i)) continue;
      if (splBit(a.spl, i) || n == 1) {
        a.in[i] = a0.in[i] + l;  // a pattern, or the one frame: the lane's value in place
        continue;
      }
      for (uint32_t f = 0; f < n; ++f) buf[i][f] = a0.in[i][static_cast<size_t>(f) * 8 + l];
      a.in[i] = buf[i];
    }
    liveDispatch<S1>(e, inPlace ? s : ls, a, n, o1, variant);
    for (uint32_t f = 0; f < n; ++f) out[static_cast<size_t>(f) * 8 + l] = o1[f];
    if (inPlace) return;
    for (uint32_t r = 0; r < kLaneRows; ++r) sr[r][l] = lr[r][0];
  }
  if (count == 0) return;
  std::memcpy(reinterpret_cast<char*>(&s) + kWords, reinterpret_cast<const char*>(&ls) + kWords, sizeof(WavetableLiveState) - kWords);
}

// CP.3: after an 8-lane run of a sparse group (calls of < 8 frames, 2+ lanes): the free lanes as liveLanes leaves
// them — output 0, per-lane rows zeros (Bend's kept c aside: a cache, the same c whatever it holds). RT-safe.
void clearFreeLanes(WavetableLiveState& s, float* out, uint32_t n, uint32_t active) noexcept {
  alignas(32) uint32_t keep[8];
  for (uint32_t l = 0; l < 8; ++l) keep[l] = ((active >> l) & 1u) != 0 ? 0xFFFFFFFFu : 0u;
  const __m256 m = _mm256_load_ps(reinterpret_cast<const float*>(keep));
  float(*sr)[8] = reinterpret_cast<float(*)[8]>(&s);
  constexpr uint32_t kBendRow = static_cast<uint32_t>(offsetof(WavetableLiveState, bendW) / (8 * sizeof(float)));
  for (uint32_t r = 0; r < kLaneRows; ++r)
    if (r != kBendRow && r != kBendRow + 1) _mm256_store_ps(sr[r], _mm256_and_ps(_mm256_load_ps(sr[r]), m));
  for (uint32_t f = 0; f < n; ++f) {
    float* o = out + static_cast<size_t>(f) * 8;
    _mm256_storeu_ps(o, _mm256_and_ps(_mm256_loadu_ps(o), m));
  }
}

bool allZero(const float* p, uint32_t n) noexcept {
  if (n == 8)  // CP.4: one compare (a per-frame call asks this eight times a frame): != 0 as below, NaN included
    return _mm256_movemask_ps(_mm256_cmp_ps(_mm256_loadu_ps(p), _mm256_setzero_ps(), _CMP_NEQ_UQ)) == 0;
  for (uint32_t i = 0; i < n; ++i)
    if (p[i] != 0.0f) return false;
  return true;
}


// The kernel without its voice tap (frames ≥ 1): returns the oversampling factor. kLanesForm: the form of calls of < 8
// frames at any length (wavetableLiveLanesForm, the tests' reference).
template <uint32_t L, bool kLanesForm = false>
uint32_t wavetableLiveRun(const KernelArgs& k) noexcept {  // RT-safe
  using S = std::conditional_t<L == 8, S8, S1>;
  auto& s = *static_cast<WavetableLiveState*>(k.state);
  const auto& slot = *static_cast<const FrameTableSlot*>(k.resource);
  const FrameTableSlot::Entry& e = *slot.acquire();
  LiveArgs a;
  for (uint32_t i = 0; i < kLiveInputs; ++i) a.in[i] = k.in[i];
  a.spl = k.splMask;
  a.f0 = 0;
  a.total = k.frames;
  a.last = true;
  // Fold costs two sines per sample: skipped while it is a param that is 0 now and was 0 before.
  a.foldOn = !(splBit(k.splMask, 3) && allZero(k.in[3], L) && allZero(s.prevCtl[kCtlFold], L));
  // WT.3: phase distortion, drive and bias likewise: a shaper at 0 (a const 0 when it is not live) costs nothing.
  a.pdOn = !(splBit(k.splMask, 5) && allZero(k.in[5], L) && allZero(s.prevCtl[kCtlPd], L));
  a.driveOn = !(splBit(k.splMask, 6) && allZero(k.in[6], L) && allZero(s.prevCtl[kCtlDrive], L));
  a.biasOn = !(splBit(k.splMask, 7) && allZero(k.in[7], L) && allZero(s.prevCtl[kCtlBias], L));
  const uint32_t os = liveFactor(s.sampleRate, e.view);
  a.os = static_cast<float>(os);
  const float modeF = k.in[8][0];
  const uint32_t mode = modeF >= 1.5f ? 2u : modeF >= 0.5f ? 1u : 0u;
  const bool corr = k.in[9][0] != 0.0f;
  const uint32_t variant = mode * 2 + (corr ? 1u : 0u);
  // WV.1: an automatic factor's region (whole base frames a call: not a loop's inner frames): a stride per lane.
  if constexpr (!kLanesForm) {
    if (modeF != std::floor(modeF) && os >= 2 * kStrideRate && k.frames % os == 0) {
      liveStrided<L>(e, s, a, k.frames, k.out[0], L == 8 ? k.laneMask & 0xFFu : 1u, variant, os);
      return os;
    }
    leaveStrides(s);  // (also a state that comes from an automatic factor to a set one)
  }
  // CP.3 (ticket 2026-12-17_23-52-58): a call of fewer than 8 frames (a feedback loop run inside the region: one frame
  // a call) has no 8 frames to run a lane by: one occupied lane runs by the 1-lane form on a lane-sized copy
  // (liveSmall: the sparse form's per-call copies were most of such a call); two or more by the 8-lane form (a frame of
  // 8 lanes costs about one lane's), its free lanes then cleared as the sparse form leaves them.
  if constexpr (kLanesForm) {
    liveDispatch<S>(e, s, a, k.frames, k.out[0], variant);
    if constexpr (L == 8) clearFreeLanes(s, k.out[0], k.frames, k.laneMask & 0xFFu);
  } else if constexpr (L == 8) {
    const uint32_t active = k.laneMask & 0xFFu, occupied = static_cast<uint32_t>(std::popcount(active));
    if (k.frames >= 8) {
      liveLanes(e, s, a, k.frames, k.out[0], active, variant);
    } else if (occupied <= 1) {
      liveSmall(e, s, a, k.frames, k.out[0], active, variant);
    } else {
      liveDispatch<S>(e, s, a, k.frames, k.out[0], variant);
      if (occupied <= kLiveSparseLanes) clearFreeLanes(s, k.out[0], k.frames, active);
    }
  } else {
    if (k.frames >= 8) liveOne(e, s, a, k.frames, k.out[0], variant);
    else liveDispatch<S>(e, s, a, k.frames, k.out[0], variant);
  }
  return os;
}

template <uint32_t L, bool kLanesForm = false>
void wavetableLiveK(const KernelArgs& k) noexcept {  // RT-safe
  if (k.frames == 0) return;
  const uint32_t os = wavetableLiveRun<L, kLanesForm>(k);
  VoiceTap* tap = static_cast<const FrameTableSlot*>(k.resource)->tap();
  if (!tap->wanted()) return;
  const auto& s = *static_cast<const WavetableLiveState*>(k.state);
  // The tap samples at the base rate: inside an oversample(n) region, every n-th frame.
  float position[8];
  const bool posSpl = splBit(k.splMask, 1);
  const float* lastPos = posSpl ? k.in[1] : k.in[1] + static_cast<size_t>(k.frames - 1) * L;
  for (uint32_t l = 0; l < L; ++l) position[l] = lastPos[l];
  float inc[8];
  for (uint32_t l = 0; l < L; ++l) inc[l] = s.prevDelta[l] * static_cast<float>(os) / (s.stride[l] > 1.0f ? s.stride[l] : 1.0f);
  const bool phSpl = splBit(k.splMask, 0);
  tap->write(s.group, L, k.in[0], phSpl ? 0u : L * os, phSpl ? k.frames : k.frames / os, true, position, inc);
}

// ---- CP.4: the per-frame pair (atoms.h "KernelFramePair") ------------------------------------------------------
// A feedback loop through the live Wavetable inside its ×16 region calls it one inner frame a call (BR.B); per call
// wavetableLiveK then pays its layers (liveSmall's per-lane copies and zero fills, liveDispatch, liveSpan's fade
// bookkeeping and argument copies) around one frame of liveRun. The pair runs that frame with the layers flattened:
// `prepare` (each block, before the loop's first frame) reads the warp mode and the corrections (const inputs) into
// the state; `step` runs liveRun directly on the state in place — the 1-lane form for a lone voice on lane 0 (what
// liveSmall does then), the group form otherwise (2 + voices: liveDispatch<S8> and the sparse form's free-lane
// clearing; a 1-lane op) — and falls back to the kernel (wavetableLiveRun) where a frame needs more: a table crossfade
// or a new table (frameTableFade would act), the lone voice on another lane, a lane that ran before and is free now. The
// same operations on the same values as the kernel's frames == 1 call, so the same bits (tests/dsp/test_wave_live.cpp
// CP.4). AQ.2: the voice tap is `prepare`'s alone.
uint32_t liveVariant(const KernelArgs& k) noexcept {
  const float modeF = k.in[8][0];
  const uint32_t mode = modeF >= 1.5f ? 2u : modeF >= 0.5f ? 1u : 0u;
  return mode * 2 + (k.in[9][0] != 0.0f ? 1u : 0u);
}

template <uint32_t L>
void wavetableLivePrepare(const KernelArgs& k) noexcept {  // RT-safe (no allocation; any block)
  auto& s = *static_cast<WavetableLiveState*>(k.state);
  leaveStrides(s);  // WV.1: a loop's frames run at the region's rate
  s.stepVariant = liveVariant(k) + 1;
  // The oversampling factor the table and the state's rate give, for the table generation it was worked out for.
  const FrameTableSlot::Entry& e = *static_cast<const FrameTableSlot*>(k.resource)->acquire();
  s.stepOs = liveFactor(s.sampleRate, e.view);
  s.stepOsGen = e.generation;
  // SW.J2 (pq/dsp/wave_live_ir.h): the view the generated frame reads (the same entry's arrays the step would read) —
  // none while the kernel's own call is due (a crossfade runs or the state has not seen this table: frameTableFade
  // would act; only kernel calls change either, and a publish after this changes the slot's entry).
  s.irEntry = s.fadeLeft == 0 && s.generation == e.generation ? &e : nullptr;
  s.irData = e.view.data;
  s.irBucketTop = e.view.bucketTop;
  s.irBucketInv = e.view.bucketInvSpan;
  s.irBucketInfo = e.view.bucketInfo;
  s.irBucketRich = e.view.bucketRich;
  s.irFramesMinus1 = e.view.frames <= 1 ? 0.0f : e.view.framesMinus1;  // (≤ 1 frame: no pick, liveRun's pickFrames)
  s.irFrameStride = static_cast<int32_t>(e.view.frameStride);
  s.irFrames = e.view.frames;
  s.irOs = static_cast<float>(s.stepOs);
  // AQ.2: the loop's tap samples are taken here, this frame's phase and position for the kFramePairPrepareFrames frames
  // to the next prepare. The step and the generated frame do not look at the tap, so a reader (a Wavetable face that was
  // shown once keeps one) costs a feedback loop nothing per frame.
  VoiceTap* tap = static_cast<const FrameTableSlot*>(k.resource)->tap();
  if (!tap->wanted()) return;
  float inc[8] = {};
  for (uint32_t l = 0; l < L; ++l) inc[l] = s.prevDelta[l] * s.irOs;
  tap->write(s.group, L, k.in[0], 0u, kFramePairPrepareFrames, true, k.in[1], inc);
}

// SW.J2: the event pass of a generated frame (wave_live_ir.h): liveRun's, from the stored rows.
void liveIrEvents(WavetableLiveState& st, const float* r, uint32_t lanes, uint32_t mode) noexcept {  // RT-safe
  const FrameTableView& t = static_cast<const FrameTableSlot::Entry*>(st.irEntry)->view;
  const WarpMode m = mode == 0 ? WarpMode::Bend : mode == 1 ? WarpMode::Mirror : WarpMode::PulseWidth;
  auto at = [&](uint32_t row, uint32_t l) { return r[row * 8 + l]; };
  for (uint32_t mk = lanes & 0xFFu; mk != 0; mk &= mk - 1) {
    const uint32_t l = static_cast<uint32_t>(std::countr_zero(mk));
    laneEvents(t, RingSink{st, l}, m, at(kEvPhi, l), at(kEvPrevPhi, l), at(kEvPsi, l), at(kEvPrevPsi, l),
               std::bit_cast<uint32_t>(at(kEvWrapped, l)) != 0, at(kEvS, l), at(kEvWarp, l), at(kEvFold, l), at(kEvInc, l),
               at(kEvPos, l), at(kEvRate, l), at(kEvSpeedA, l), at(kEvSpeedB, l), at(kEvPrevSpeedA, l),
               at(kEvPrevSpeedB, l), at(kEvDw, l), at(kEvPsiRate0, l), at(kEvPd, l), at(kEvDrive, l), at(kEvBias, l));
  }
}

template <class S, WarpMode M, bool kCorr>
void liveRunVariant(const FrameTableView& t, WavetableLiveState& s, const LiveArgs& a, float* out) noexcept {  // RT-safe
  liveRun<S, M, kCorr, 1>(t, s, a, 1, out);
}
template <class S>
void liveRunOne(uint32_t variant, const FrameTableView& t, WavetableLiveState& s, const LiveArgs& a, float* out) noexcept {
  switch (variant) {
    case 0: return liveRunVariant<S, WarpMode::Bend, false>(t, s, a, out);
    case 1: return liveRunVariant<S, WarpMode::Bend, true>(t, s, a, out);
    case 2: return liveRunVariant<S, WarpMode::Mirror, false>(t, s, a, out);
    case 3: return liveRunVariant<S, WarpMode::Mirror, true>(t, s, a, out);
    case 4: return liveRunVariant<S, WarpMode::PulseWidth, false>(t, s, a, out);
    default: return liveRunVariant<S, WarpMode::PulseWidth, true>(t, s, a, out);
  }
}

template <uint32_t L>
void wavetableLiveStep(const KernelArgs& k) noexcept {  // RT-safe; frames == 1
  auto& s = *static_cast<WavetableLiveState*>(k.state);
  const auto& slot = *static_cast<const FrameTableSlot*>(k.resource);
  const FrameTableSlot::Entry& e = *slot.acquire();
  const uint32_t active = L == 8 ? k.laneMask & 0xFFu : 1u;
  const uint32_t occupied = static_cast<uint32_t>(std::popcount(active));
  const bool sparse = L == 8 && occupied <= kLiveSparseLanes;
  const uint32_t ran = L == 8 ? static_cast<uint32_t>(_mm256_movemask_ps(_mm256_load_ps(s.primed))) : 0u;
  // (frameTableFade would act; liveSmall's scratch lane or its clearing: the kernel's own call)
  if (k.frames != 1 || s.fadeLeft != 0 || s.generation != e.generation ||
      (sparse && occupied == 1 && (active != 1u || (ran & ~active & 0xFFu) != 0)) || (L == 8 && occupied == 0)) {
    (void)wavetableLiveRun<L>(k);
    return;
  }
  LiveArgs a;
  for (uint32_t i = 0; i < kLiveInputs; ++i) a.in[i] = k.in[i];
  a.spl = k.splMask;
  a.f0 = 0;
  a.total = 1;
  a.last = true;
  a.foldOn = !(splBit(k.splMask, 3) && allZero(k.in[3], L) && allZero(s.prevCtl[kCtlFold], L));
  a.pdOn = !(splBit(k.splMask, 5) && allZero(k.in[5], L) && allZero(s.prevCtl[kCtlPd], L));
  a.driveOn = !(splBit(k.splMask, 6) && allZero(k.in[6], L) && allZero(s.prevCtl[kCtlDrive], L));
  a.biasOn = !(splBit(k.splMask, 7) && allZero(k.in[7], L) && allZero(s.prevCtl[kCtlBias], L));
  a.os = static_cast<float>(s.stepVariant != 0 && s.stepOsGen == e.generation ? s.stepOs : liveFactor(s.sampleRate, e.view));
  const uint32_t variant = s.stepVariant != 0 ? s.stepVariant - 1 : liveVariant(k);
  if constexpr (L == 8) {
    if (sparse && occupied == 1) {  // liveSmall's in-place lane 0: the 1-lane run, the other lanes' outputs 0
      // SW.J1: the frame (lane 0's value, the other lanes 0) as ONE 32-byte store: the caller (a JIT loop) loads it
      // as a vector right away, and a 32-byte store followed by a 4-byte one into it cannot be forwarded to that load
      // (a ~15-cycle stall every frame, 18 % of the ticket loop's own code).
      alignas(32) float o1[8];
      liveRunOne<S1>(variant, e.view, s, a, o1);
      _mm256_storeu_ps(k.out[0], _mm256_zextps128_ps256(_mm_load_ss(o1)));
      return;
    }
    liveRunOne<S8>(variant, e.view, s, a, k.out[0]);
    if (sparse) clearFreeLanes(s, k.out[0], 1, active);
  } else {
    liveRunOne<S1>(variant, e.view, s, a, k.out[0]);
  }
}

// ---- wavetable_shape --------------------------------------------------------------------------------------------
struct ShapeArgs {
  const float* x;
  const float* pos;
  bool xSpl, posSpl;
  float decay;
  float headroom;
};

// G's difference parts at the level pair: c₀·Δcu + ΔP + T(0)·(Δu − Δcu), from the frame's DC and edge.
template <class S>
__forceinline typename S::F edgeValue(const FrameTableView& t, typename S::I level, const Pick<S>& pk,
                                      typename S::I frameK) noexcept {
  const auto idx = S::addi(S::muli(frameK, S::seti(static_cast<int32_t>(t.levels))), level);
  auto e = S::gather(t.levelEdge, idx);
  if (pk.blend) {  // only lanes that blend step to frame k + 1 (a lane at k = F − 1 has none)
    const auto moving = S::asI(S::ne(pk.w, S::zero()));
    const auto e1 = S::gather(t.levelEdge, S::addi(idx, S::andi(moving, S::seti(static_cast<int32_t>(t.levels)))));
    e = S::fma(pk.w, S::sub(e1, e), e);
  }
  return e;
}

// ---- WS.1: exact curves (frame_table.h "Exact curves") ------------------------------------------------------------
// The mean of c0 + c1·x + c2·x² + c3·x³ over x ∈ [a, b] (or its value at a = b), cancellation-free:
// c0 + c1·(a + b)/2 + c2·(a² + ab + b²)/3 + c3·(a + b)(a² + b²)/4.
template <class S>
__forceinline typename S::F polyMean(const typename S::F (&c)[4], typename S::F a, typename S::F b) noexcept {
  const auto sab = S::add(a, b);
  const auto q = S::fma(a, a, S::mul(b, b));
  auto m = S::fma(S::mul(c[3], S::set(0.25f)), S::mul(sab, q), c[0]);
  m = S::fma(S::mul(c[2], S::set(1.0f / 3.0f)), S::fma(a, b, q), m);
  return S::fma(S::mul(c[1], S::set(0.5f)), sab, m);
}

template <class S>
__forceinline void coefsAt(const float* e, typename S::I idx, typename S::F (&c)[4]) noexcept {
  c[0] = S::gather(e + kExC0, idx);
  c[1] = S::gather(e + kExC1, idx);
  c[2] = S::gather(e + kExC2, idx);
  c[3] = S::gather(e + kExC3, idx);
}

// sin(πw)/(πw) for w ∈ [0, 1] (1 at 0; the series below 2^−10, where the quotient would lose digits).
template <class S>
__forceinline typename S::F sincPi(typename S::F w) noexcept {
  const auto x = S::mul(w, S::set(3.14159265358979f));
  const auto series = S::fnma(S::mul(x, x), S::set(1.0f / 6.0f), S::set(1.0f));
  const auto q = S::div(S::fastSinPi(w), S::max(S::set(1e-30f), x));
  return S::select(S::lt(w, S::set(0x1p-10f)), series, q);
}

// The ADAA output of one exact frame (base fb = frame·kExactStride) over [lo, hi] (sorted; clo / chi clamped to
// [0, 1]): the mean of the curve extended by its limits g(0⁺) below 0 and g(1⁻) above 1. The pieces under clo and
// chi are found by counting the frame's breakpoints ≤ them; the same piece gives the mean directly, different pieces
// the integral as (part of the first) + (the whole pieces between, from the stored running integrals) + (part of the
// last), divided by the width: no difference of two large antiderivative values, so a tiny step keeps its precision.
template <class S>
__forceinline typename S::F exactMean(const FrameTableView& t, typename S::I fb, bool oneFrame, typename S::F lo,
                                      typename S::F hi, typename S::F clo, typename S::F chi) noexcept {
  using F = typename S::F;
  using I = typename S::I;
  const float* e = t.exact;
  I k0 = S::seti(0), k1 = S::seti(0);
  for (uint32_t j = 0; j < t.exactBreaks; ++j) {
    const F b = oneFrame ? S::set(e[kExBreak + j]) : S::gather(e + kExBreak + j, fb);
    k0 = S::subi(k0, S::asI(S::le(b, clo)));
    k1 = S::subi(k1, S::asI(S::le(b, chi)));
  }
  const I i0 = S::addi(fb, k0);
  F c[4], s0;
  if (oneFrame && t.exactBreaks == 0) {  // one piece of one frame (a saw, a sine): broadcasts, no gathers
    c[0] = S::set(e[kExC0]);
    c[1] = S::set(e[kExC1]);
    c[2] = S::set(e[kExC2]);
    c[3] = S::set(e[kExC3]);
    s0 = S::set(e[kExStart]);
  } else {
    coefsAt<S>(e, i0, c);
    s0 = S::gather(e + kExStart, i0);
  }
  const F w = S::sub(chi, clo);
  F y = polyMean<S>(c, S::sub(clo, s0), S::sub(chi, s0));
  const F cross = S::asF(S::xori(S::eqi(k0, k1), S::seti(-1)));
  if (S::any(cross)) {
    const I i1 = S::addi(fb, k1);
    const F end0 = S::gather(e + kExEnd, i0);
    const F left = S::mul(S::sub(end0, clo), polyMean<S>(c, S::sub(clo, s0), S::sub(end0, s0)));
    F d[4];
    coefsAt<S>(e, i1, d);
    const F s1 = S::gather(e + kExStart, i1);
    const F x1 = S::sub(chi, s1);
    const F right = S::mul(x1, polyMean<S>(d, S::zero(), x1));
    const F mid = S::sub(S::gather(e + kExCum, i1), S::gather(e + kExCumEnd, i0));
    const F yc = S::div(S::add(S::add(left, right), mid), S::select(cross, w, S::set(1.0f)));
    y = S::select(cross, yc, y);
  }
  if (t.exactSine) {  // + a·sin(2π(m + θ))·sinc(πw), m = (clo + chi)/2: the sine's mean over [clo, chi]
    const F amp = oneFrame ? S::set(e[kExSineAmp]) : S::gather(e + kExSineAmp, fb);
    const F th2 = oneFrame ? S::set(e[kExSineTh2]) : S::gather(e + kExSineTh2, fb);
    y = S::fma(S::mul(amp, S::fastSinPi(S::add(S::add(clo, chi), th2))), sincPi<S>(w), y);
  }
  // Outside [0, 1]: the lengths below 0 and above 1 at the limits there.
  const F below = S::sub(S::min(hi, S::zero()), S::min(lo, S::zero()));
  const F above = S::sub(S::max(hi, S::set(1.0f)), S::max(lo, S::set(1.0f)));
  const F outside = S::bor(S::gt(below, S::zero()), S::gt(above, S::zero()));
  if (S::any(outside)) {
    const F e0 = oneFrame ? S::set(e[kExEdge0]) : S::gather(e + kExEdge0, fb);
    const F e1 = oneFrame ? S::set(e[kExEdge1]) : S::gather(e + kExEdge1, fb);
    const F total = S::fma(e1, above, S::fma(e0, below, S::mul(y, w)));
    const F yo = S::div(total, S::select(outside, S::sub(hi, lo), S::set(1.0f)));
    y = S::select(outside, yo, y);
  }
  return y;
}

// Shape mode over exact frames: per sample the ADAA mean over [u₀, u₁] in closed form (the value at u₁ for a fresh
// lane), frames blended by their weight (both evaluated: the blend of exact curves is exact). The held speed is kept
// for the voice tap's increment only.
template <class S>
void shapeRunExact(const FrameTableView& t, WavetableShapeState& st, const ShapeArgs& a, uint32_t n,
                   float* out) noexcept {
  using F = typename S::F;
  using I = typename S::I;
  constexpr uint32_t W = S::kW;
  const F half = S::set(0.5f), one = S::set(1.0f), zero = S::zero(), big = S::set(1e6f);
  const bool oneFrame = t.frames <= 1;
  const I stride = S::seti(static_cast<int32_t>(kExactStride));
  for (uint32_t f = 0; f < n; ++f) {
    const size_t o = static_cast<size_t>(f) * W;
    const F primed = S::load(st.primed);
    const F x = S::load(a.x + (a.xSpl ? 0 : o));
    const F u1 = S::fma(x, half, half);
    const F u0 = S::select(primed, S::load(st.prevU), u1);
    // NaN input: read as u = 0.5 (x = 0); ±inf held to ±1e6 (the mean stays finite).
    const F u1s = S::min(S::max(S::select(S::eq(u1, u1), u1, half), S::neg(big)), big);
    const F u0s = S::min(S::max(S::select(S::eq(u0, u0), u0, half), S::neg(big)), big);
    const F cu1 = S::min(S::max(u1s, zero), one);
    const F cu0 = S::min(S::max(u0s, zero), one);
    S::store(st.hold, S::max(S::abs(S::sub(cu1, cu0)), S::mul(S::load(st.hold), S::set(a.decay))));
    const F lo = S::min(u0s, u1s), hi = S::max(u0s, u1s);
    const F clo = S::min(cu0, cu1), chi = S::max(cu0, cu1);
    I fb = S::seti(0);
    F wf = zero;
    bool blend = false;
    if (!oneFrame) {
      I k;
      detail::ft::framePosition<S>(t, S::load(a.pos + (a.posSpl ? 0 : o)), k, wf);
      fb = S::muli(k, stride);
      blend = S::any(S::ne(wf, zero));
    }
    F y = exactMean<S>(t, fb, oneFrame, lo, hi, clo, chi);
    if (blend) {  // lanes at w = 0 (also a lane on the last frame) evaluate their own frame again: weight 0
      const I fb1 = S::addi(fb, S::andi(S::asI(S::ne(wf, zero)), stride));
      y = S::fma(wf, S::sub(exactMean<S>(t, fb1, false, lo, hi, clo, chi), y), y);
    }
    S::store(out + o, y);
    S::store(st.prevU, u1s);
    S::store(st.primed, S::ones());
  }
}

template <class S>
void shapeRun(const FrameTableView& t, WavetableShapeState& st, const ShapeArgs& a, uint32_t n, float* out) noexcept {
  if (t.exact != nullptr) {
    shapeRunExact<S>(t, st, a, n, out);
    return;
  }
  using F = typename S::F;
  using I = typename S::I;
  constexpr uint32_t W = S::kW;
  const F half = S::set(0.5f), one = S::set(1.0f), zero = S::zero();
  auto pickAt = [&](uint32_t f, I& frameK) {
    const F u = S::load(a.pos + (a.posSpl ? 0 : static_cast<size_t>(f) * W));
    if (t.frames <= 1) {
      frameK = S::seti(0);
      return Pick<S>{S::seti(0), S::seti(0), S::zero(), false};
    }
    F w;
    detail::ft::framePosition<S>(t, u, frameK, w);
    const auto stride = S::seti(static_cast<int32_t>(t.frameStride));
    const auto moving = S::ne(w, S::zero());
    // A lane resting on the last frame has k = F − 1 and no k + 1 (w = 0): the edge gather must not step past it.
    return Pick<S>{S::muli(frameK, stride), S::andi(S::asI(moving), stride), w, S::any(moving)};
  };
  for (uint32_t f = 0; f < n; ++f) {
    const size_t o = static_cast<size_t>(f) * W;
    const F primed = S::load(st.primed);
    const F x = S::load(a.x + (a.xSpl ? 0 : o));
    const F u1 = S::fma(x, half, half);
    const F u0 = S::select(primed, S::load(st.prevU), u1);
    // NaN input: read as u = 0.5 (x = 0), never through a gather index.
    const F u1s = S::select(S::eq(u1, u1), u1, half);
    const F u0s = S::select(S::eq(u0, u0), u0, half);
    const F cu1 = S::min(S::max(u1s, zero), one);
    const F cu0 = S::min(S::max(u0s, zero), one);
    const F dcu = S::sub(cu1, cu0);
    const F hold = S::max(S::abs(dcu), S::mul(S::load(st.hold), S::set(a.decay)));
    S::store(st.hold, hold);
    const F lvSpeed = S::mul(hold, S::set(a.headroom));  // the band headroom, as wavetable_live
    const Lv<S> lv = levelsFor<S>(t, lvSpeed);
    I frameK;
    const Pick<S> pk = pickAt(f, frameK);
    const F du = S::sub(u1s, u0s);
    const F useAdaa = S::band(primed, S::ge(S::abs(du), S::set(kShapeAdaaMin)));
    F y = zero;
    if (S::any(useAdaa)) {
      // ΔP at both levels, the frame's DC, T(0) at both levels.
      const F p1 = readAt<S>(t.adData, lv.info, cu1, pk), p0 = readAt<S>(t.adData, lv.info, cu0, pk);
      F dP = S::sub(p1, p0);
      const I lvl = gatherU<S>(t.bucketLevelIndex, detail::ft::levelBucket<S>(lvSpeed));
      F e0 = edgeValue<S>(t, lvl, pk, frameK);
      if (S::any(S::gt(lv.w, zero))) {
        const F q1 = readAt<S>(t.adData, lv.rich, cu1, pk), q0 = readAt<S>(t.adData, lv.rich, cu0, pk);
        dP = S::fma(lv.w, S::sub(S::sub(q1, q0), dP), dP);
        const I rl = S::maxi(S::subi(lvl, S::seti(1)), S::seti(0));
        const F er = edgeValue<S>(t, rl, pk, frameK);
        e0 = S::fma(lv.w, S::sub(er, e0), e0);
      }
      F c0 = S::gather(t.frameDc, frameK);
      if (pk.blend) {
        const F c1 = S::gather(t.frameDc, S::addi(frameK, S::andi(S::asI(S::ne(pk.w, zero)), S::seti(1))));
        c0 = S::fma(pk.w, S::sub(c1, c0), c0);
      }
      const F dG = S::fma(c0, dcu, S::fma(e0, S::sub(du, dcu), dP));
      y = S::div(dG, S::select(useAdaa, du, one));
    }
    if (S::any(S::bnot(useAdaa))) {
      const F mid = S::min(S::max(S::mul(S::add(u0s, u1s), half), zero), one);
      const F ym = readPair<S>(t.data, lv, mid, pk);
      y = S::select(useAdaa, y, ym);
    }
    S::store(out + o, y);
    S::store(st.prevU, u1s);
    S::store(st.primed, S::ones());
  }
}

// n frames, crossfaded while the state's fade runs (AU.fold: frame_table_slot.h "Publication", chunk by chunk). A
// table built without the antiderivative (not Shape mode's: the engine's default, one still being built for the mode)
// is not read: silence rather than what is not there; a fade from one is skipped.
template <class S>
void shapeSpan(const FrameTableSlot::Entry& newest, WavetableShapeState& s, const ShapeArgs& a0, uint32_t n,
               float* out) noexcept {  // RT-safe
  constexpr uint32_t W = S::kW;
  const uint32_t fadeFrames = frameTableFadeFrames(s.sampleRate > 0.0f ? s.sampleRate : newest.view.sampleRate);
  uint32_t f0 = 0;
  while (f0 < n) {
    FrameTableFade fd = frameTableFade(&newest, s, fadeFrames);
    if (fd.from != nullptr && (fd.from->view.adData == nullptr || fd.to->view.adData == nullptr)) {
      s.fadeLeft = 0;
      continue;
    }
    ShapeArgs a = a0;
    if (!a.xSpl) a.x += static_cast<size_t>(f0) * W;
    if (!a.posSpl) a.pos += static_cast<size_t>(f0) * W;
    float* o = out + static_cast<size_t>(f0) * W;
    if (fd.from == nullptr) {
      if (fd.to->view.adData == nullptr) std::memset(o, 0, sizeof(float) * (n - f0) * W);
      else shapeRun<S>(fd.to->view, s, a, n - f0, o);
      return;
    }
    uint32_t m = n - f0 < kFadeChunk ? n - f0 : kFadeChunk;
    if (s.fadeLeft < m) m = s.fadeLeft;
    alignas(32) float old[kFadeChunk * 8];
    WavetableShapeState so = s;
    shapeRun<S>(fd.from->view, so, a, m, old);
    shapeRun<S>(fd.to->view, s, a, m, o);
    frameTableFadeMix(o, old, m, W, fadeFrames, s.fadeLeft);
    s.fadeLeft -= m;
    f0 += m;
  }
}

template <uint32_t L>
void wavetableShapeK(const KernelArgs& k) noexcept {  // RT-safe
  using S = std::conditional_t<L == 8, S8, S1>;
  if (k.frames == 0) return;
  auto& s = *static_cast<WavetableShapeState*>(k.state);
  const auto& slot = *static_cast<const FrameTableSlot*>(k.resource);
  const FrameTableSlot::Entry& e = *slot.acquire();
  float* out = k.out[0];
  ShapeArgs a;
  a.x = k.in[0];
  a.pos = k.in[1];
  a.xSpl = splBit(k.splMask, 0);
  a.posSpl = splBit(k.splMask, 1);
  a.decay = s.sampleRate > 0.0f ? static_cast<float>(std::exp(-1.0 / (kShapeHoldSeconds * s.sampleRate))) : 0.999f;
  const uint32_t os = liveFactor(s.sampleRate, e.view);
  a.headroom = liveHeadroom(os);
  shapeSpan<S>(e, s, a, k.frames, out);
  VoiceTap* tap = slot.tap();
  if (!tap->wanted()) return;
  float position[8];
  const float* lastPos = a.posSpl ? k.in[1] : k.in[1] + static_cast<size_t>(k.frames - 1) * L;
  for (uint32_t l = 0; l < L; ++l) position[l] = lastPos[l];
  // The dots sit at the input's table position u = shapeTablePosition(x) (no wrap), sampled at the base rate.
  float inc[8];
  for (uint32_t l = 0; l < L; ++l) inc[l] = s.hold[l] * static_cast<float>(os);
  if (a.xSpl) {
    float u[8];
    for (uint32_t l = 0; l < L; ++l) u[l] = shapeTablePosition(a.x[l]);
    tap->write(s.group, L, u, 0u, k.frames / os, false, position, inc);
    return;
  }
  constexpr uint32_t kChunk = 64;
  alignas(32) float u[kChunk * L];
  const uint32_t base = k.frames / os;
  for (uint32_t done = 0; done < base;) {
    const uint32_t m = base - done < kChunk ? base - done : kChunk;
    for (uint32_t f = 0; f < m; ++f)
      for (uint32_t l = 0; l < L; ++l) {
        u[f * L + l] = shapeTablePosition(a.x[(static_cast<size_t>(done + f) * os) * L + l]);
      }
    tap->write(s.group, L, u, L, m, false, position, inc);
    done += m;
  }
}

}  // namespace

KernelFn findWaveLiveKernel(Atom a, uint32_t lanes, uint32_t) noexcept {
  if (lanes != 1 && lanes != 8) return nullptr;
  switch (a) {
    case Atom::WavetableLive: return lanes == 1 ? &wavetableLiveK<1> : &wavetableLiveK<8>;
    case Atom::WavetableShape: return lanes == 1 ? &wavetableShapeK<1> : &wavetableShapeK<8>;
    default: return nullptr;
  }
}

KernelFramePair findWaveLiveFramePair(Atom a, uint32_t lanes) noexcept {  // CP.4
  if (a != Atom::WavetableLive || (lanes != 1 && lanes != 8)) return {};
  return lanes == 1 ? KernelFramePair{&wavetableLivePrepare<1>, &wavetableLiveStep<1>}
                    : KernelFramePair{&wavetableLivePrepare<8>, &wavetableLiveStep<8>};
}

}  // namespace detail

void wavetableLiveLanesForm(const KernelArgs& k, uint32_t lanes) noexcept {
  if (lanes == 1) detail::wavetableLiveK<1, true>(k);
  else detail::wavetableLiveK<8, true>(k);
}

void wavetableLiveIrEvents(WavetableLiveState& st, const float* rows, uint32_t lanes, uint32_t mode) noexcept {
  detail::liveIrEvents(st, rows, lanes, mode);
}

}  // namespace pq::dsp
