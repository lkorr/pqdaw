// The oversample region's rate converters (TMM.6): oversample_up / _down (polyphase IIR half-band cascades),
// oversample_phase (unwrapped linear interpolation), oversample_hold / _any (bool up / down). Filters, conventions
// and the measured numbers: pq/dsp/oversample.h.
//
// One kernel per (atom, lane count); the factor is read from the Spl input once per call and picks a template
// instantiation, so the per-sample code is fully unrolled for its factor (every stage, every allpass) with the
// allpass memories in registers for the whole block. 8 lanes: one __m256 per voice group frame; 1 lane: the low
// float of an __m128 (scalar FMAs). Up and down process one base frame at a time through every stage: the stages'
// recursions are independent, so the core overlaps them (the cost per frame tends to the issue width, not to the
// recursion latencies).

#include <immintrin.h>

#include <bit>
#include <cstring>
#include <utility>

#include "kernels_common.h"
#include "pq/dsp/oversample.h"

namespace pq::dsp::detail {
namespace {

struct Lane8 {
  using V = __m256;
  static constexpr uint32_t W = 8;
  static V load(const float* p) noexcept { return _mm256_loadu_ps(p); }
  static void store(float* p, V v) noexcept { _mm256_storeu_ps(p, v); }
  static V set(float c) noexcept { return _mm256_set1_ps(c); }
  static V add(V a, V b) noexcept { return _mm256_add_ps(a, b); }
  static V sub(V a, V b) noexcept { return _mm256_sub_ps(a, b); }
  static V mul(V a, V b) noexcept { return _mm256_mul_ps(a, b); }
  static V fma(V a, V b, V c) noexcept { return _mm256_fmadd_ps(a, b, c); }
  static V fnma(V a, V b, V c) noexcept { return _mm256_fnmadd_ps(a, b, c); }  // c − a·b
  static V bor(V a, V b) noexcept { return _mm256_or_ps(a, b); }
  static V roundNearest(V a) noexcept { return _mm256_round_ps(a, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC); }
  static V floor(V a) noexcept { return _mm256_floor_ps(a); }
  static V min(V a, V b) noexcept { return _mm256_min_ps(a, b); }
  static V blend(V a, V b, V mask) noexcept { return _mm256_blendv_ps(a, b, mask); }  // mask ? b : a
  static V sane(V a) noexcept {  // NaN, ±inf, |a| > 1e30 → 0
    const V mag = _mm256_andnot_ps(_mm256_set1_ps(-0.0f), a);
    return _mm256_and_ps(a, _mm256_cmp_ps(mag, _mm256_set1_ps(1e30f), _CMP_LE_OQ));
  }
};

struct Lane1 {
  using V = __m128;
  static constexpr uint32_t W = 1;
  static V load(const float* p) noexcept { return _mm_load_ss(p); }
  static void store(float* p, V v) noexcept { _mm_store_ss(p, v); }
  static V set(float c) noexcept { return _mm_set_ss(c); }
  static V add(V a, V b) noexcept { return _mm_add_ss(a, b); }
  static V sub(V a, V b) noexcept { return _mm_sub_ss(a, b); }
  static V mul(V a, V b) noexcept { return _mm_mul_ss(a, b); }
  static V fma(V a, V b, V c) noexcept { return _mm_fmadd_ss(a, b, c); }
  static V fnma(V a, V b, V c) noexcept { return _mm_fnmadd_ss(a, b, c); }
  static V bor(V a, V b) noexcept { return _mm_or_ps(a, b); }
  static V roundNearest(V a) noexcept { return _mm_round_ss(a, a, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC); }
  static V floor(V a) noexcept { return _mm_floor_ss(a, a); }
  static V min(V a, V b) noexcept { return _mm_min_ss(a, b); }
  static V blend(V a, V b, V mask) noexcept { return _mm_blendv_ps(a, b, mask); }
  static V sane(V a) noexcept {
    const V mag = _mm_andnot_ps(_mm_set1_ps(-0.0f), a);
    return _mm_and_ps(a, _mm_cmp_ps(mag, _mm_set1_ps(1e30f), _CMP_LE_OQ));
  }
};

// Everything per sample is unrolled at compile time through __forceinline templates over integer sequences (a lambda
// in a fold expression is not reliably inlined by MSVC: called per allpass, the memories went through the stack and
// the cascade ran 2-3x slower). The memories are locals of the run function, so they live in registers.
#define PQ_OS_INLINE __forceinline

template <uint32_t... I>
using Seq = std::integer_sequence<uint32_t, I...>;

constexpr uint32_t factorStages(uint32_t n) noexcept { return os::stagesOf(n); }

// The allpass memories of one call (loaded at the start of the block, stored at its end).
template <class L, uint32_t S>
struct Chains {
  using V = typename L::V;
  static constexpr uint32_t kSlots = S == 0 ? 1 : os::kStageFirst[S - 1] + os::kStageSize[S - 1];
  V y1[kSlots];
  V xin[2 * (S == 0 ? 1 : S)];
};

template <class L, uint32_t S>
PQ_OS_INLINE void loadChains(Chains<L, S>& c, const OversampleState& st) noexcept {
  for (uint32_t k = 0; k < Chains<L, S>::kSlots; ++k) c.y1[k] = L::load(st.y1[k]);
  for (uint32_t k = 0; k < 2 * S; ++k) c.xin[k] = L::load(st.xin[k]);
}
template <class L, uint32_t S>
PQ_OS_INLINE void storeChains(const Chains<L, S>& c, OversampleState& st) noexcept {
  // AU.1: a NaN / inf input does not latch the allpass recursions (the SVF's rule: back to 0 at the end of the call).
  for (uint32_t k = 0; k < Chains<L, S>::kSlots; ++k) L::store(st.y1[k], L::sane(c.y1[k]));
  for (uint32_t k = 0; k < 2 * S; ++k) L::store(st.xin[k], L::sane(c.xin[k]));
}

// One allpass (c + z⁻¹)/(1 + c·z⁻¹): c·x + x[n−1] − c·y[n−1]; prevIn carries x[n−1] down the chain (an allpass's
// previous input is the previous allpass's previous output).
template <class L, uint32_t I, uint32_t S>
PQ_OS_INLINE typename L::V allpass(Chains<L, S>& c, typename L::V x, typename L::V& prevIn) noexcept {
  const typename L::V cf = L::set(static_cast<float>(os::kCoefs[I]));
  const typename L::V y = L::fnma(cf, c.y1[I], L::fma(cf, x, prevIn));
  prevIn = c.y1[I];
  c.y1[I] = y;
  return y;
}

// Path P (0: A0 = even coefficients, 1: A1 = odd) of stage Sg (0-based) on one low-rate sample.
template <class L, uint32_t Sg, uint32_t P, uint32_t S, uint32_t... K>
PQ_OS_INLINE typename L::V pathK(Chains<L, S>& c, typename L::V x, Seq<K...>) noexcept {
  typename L::V prevIn = c.xin[2 * Sg + P];
  c.xin[2 * Sg + P] = x;
  ((x = allpass<L, os::kStageFirst[Sg] + P + 2 * K>(c, x, prevIn)), ...);
  return x;
}
template <class L, uint32_t Sg, uint32_t P, uint32_t S>
PQ_OS_INLINE typename L::V path(Chains<L, S>& c, typename L::V x) noexcept {
  return pathK<L, Sg, P>(c, x, std::make_integer_sequence<uint32_t, (os::kStageSize[Sg] + 1 - P) / 2>{});
}

// ---- up ------------------------------------------------------------------------------------------------------------
// Stage Sg turns buf[0 … 2^Sg) into buf[0 … 2^(Sg+1)), in time order.
template <class L, uint32_t Sg, uint32_t S, uint32_t... J>
PQ_OS_INLINE void upStage(Chains<L, S>& c, typename L::V* buf, Seq<J...>) noexcept {
  typename L::V next[2 * sizeof...(J)];
  ((next[2 * J] = path<L, Sg, 0>(c, buf[J]), next[2 * J + 1] = path<L, Sg, 1>(c, buf[J])), ...);
  ((buf[2 * J] = next[2 * J], buf[2 * J + 1] = next[2 * J + 1]), ...);
}
template <class L, uint32_t S, uint32_t... Sg>
PQ_OS_INLINE void upAll(Chains<L, S>& c, typename L::V* buf, Seq<Sg...>) noexcept {
  (upStage<L, Sg>(c, buf, std::make_integer_sequence<uint32_t, (1u << Sg)>{}), ...);
}
template <class L, uint32_t... J>
PQ_OS_INLINE void storeAll(float* o, const typename L::V* buf, Seq<J...>) noexcept {
  (L::store(o + J * L::W, buf[J]), ...);
}

template <class L, uint32_t N>
void upRun(const KernelArgs& a, uint32_t base) noexcept {  // RT-safe
  using V = typename L::V;
  constexpr uint32_t S = factorStages(N);
  constexpr uint32_t W = L::W;
  auto& st = *static_cast<OversampleState*>(a.state);
  Chains<L, S> ch;
  loadChains(ch, st);
  const float* x = a.in[0];
  float* out = a.out[0];
  for (uint32_t k = 0; k < base; ++k) {
    V buf[N];
    buf[0] = L::load(x + static_cast<size_t>(k) * W);
    upAll<L>(ch, buf, std::make_integer_sequence<uint32_t, S>{});
    storeAll<L>(out + static_cast<size_t>(k) * N * W, buf, std::make_integer_sequence<uint32_t, N>{});
  }
  storeChains(ch, st);
}

// ---- down ----------------------------------------------------------------------------------------------------------
// Stage Sg halves buf[0 … 2^(Sg+1)) into buf[0 … 2^Sg): (e, o) → ½·(A0(o) + A1(e)).
template <class L, uint32_t Sg, uint32_t S, uint32_t... J>
PQ_OS_INLINE void downStage(Chains<L, S>& c, typename L::V* buf, typename L::V half, Seq<J...>) noexcept {
  ((buf[J] = L::mul(L::add(path<L, Sg, 0>(c, buf[2 * J + 1]), path<L, Sg, 1>(c, buf[2 * J])), half)), ...);
}
template <class L, uint32_t S, uint32_t... R>
PQ_OS_INLINE void downAll(Chains<L, S>& c, typename L::V* buf, typename L::V half, Seq<R...>) noexcept {
  // From the highest rate down (R = 0 is stage S − 1).
  (downStage<L, S - 1 - R>(c, buf, half, std::make_integer_sequence<uint32_t, (1u << (S - 1 - R))>{}), ...);
}
template <class L, uint32_t... J>
PQ_OS_INLINE void loadAll(typename L::V* buf, const float* in, Seq<J...>) noexcept {
  ((buf[J] = L::load(in + J * L::W)), ...);
}

template <class L, uint32_t N>
void downRun(const KernelArgs& a, uint32_t base) noexcept {  // RT-safe
  using V = typename L::V;
  constexpr uint32_t S = factorStages(N);
  constexpr uint32_t W = L::W;
  auto& st = *static_cast<OversampleState*>(a.state);
  Chains<L, S> ch;
  loadChains(ch, st);
  const float* x = a.in[0];
  float* out = a.out[0];
  const V half = L::set(0.5f);
  for (uint32_t k = 0; k < base; ++k) {
    V buf[N];
    loadAll<L>(buf, x + static_cast<size_t>(k) * N * W, std::make_integer_sequence<uint32_t, N>{});
    downAll<L>(ch, buf, half, std::make_integer_sequence<uint32_t, S>{});
    L::store(out + static_cast<size_t>(k) * W, buf[0]);
  }
  storeChains(ch, st);
}

// ---- CP.3: up / down for a voice group whose voices are all in lanes 0 … 3 ----------------------------------------
// The 8-lane form costs 8 lanes at any occupancy, and a 1-lane form as much per frame (the same instruction count).
// With lanes 4 … 7 free (KernelArgs::laneMask, KernelInfo::readsLanes), a stage's two polyphase paths share one vector
// instead: the low half runs path A0 (even coefficients) for lanes 0 … 3, the high half path A1 (odd) for the same
// lanes. A stage then costs ⌈size/2⌉ allpasses per sample instead of `size` (×16: 25 instead of 45 per base frame),
// plus a 128-bit lane move per sample between stages. Each lane computes exactly what the 8-lane form computes for it
// (the same operations in the same order: bit for bit, tests/dsp/test_oversample.cpp); A1's missing last allpass in an
// odd-sized stage is a blend that keeps its input. Lanes 4 … 7 output 0 and their state is left as it is (a voice that
// takes a lane starts from its reset state: VoiceEngine::resetLaneState).
struct Packed {
  using V = __m256;
  static V lo2(const float* lo, const float* hi) noexcept { return _mm256_loadu2_m128(hi, lo); }
  static V dupLo(V a) noexcept { return _mm256_permute2f128_ps(a, a, 0x00); }
  static V dupHi(V a) noexcept { return _mm256_permute2f128_ps(a, a, 0x11); }
  // Stores lanes 0 … 3 of one output frame (its lanes 4 … 7: 0).
  static void storeFrame(float* o, __m128 v) noexcept {
    _mm_storeu_ps(o, v);
    _mm_storeu_ps(o + 4, _mm_setzero_ps());
  }
};

// The packed memories of a call: per stage, pair k = (A0's allpass k | A1's allpass k), and the paths' last inputs.
template <uint32_t S>
struct PackedChains {
  static constexpr uint32_t kPairs = S == 0 ? 1 : os::kStageFirst[S - 1] + os::kStageSize[S - 1];  // (indexed by A0's slot)
  __m256 y1[kPairs];
  __m256 xin[S == 0 ? 1 : S];
};
constexpr bool hasA1(uint32_t slot, uint32_t sg) noexcept { return slot + 1 < os::kStageFirst[sg] + os::kStageSize[sg]; }

template <uint32_t S, uint32_t Sg, uint32_t... K>
PQ_OS_INLINE void loadStage(PackedChains<S>& c, const OversampleState& st, Seq<K...>) noexcept {
  ((c.y1[os::kStageFirst[Sg] + 2 * K] =
        hasA1(os::kStageFirst[Sg] + 2 * K, Sg)
            ? Packed::lo2(st.y1[os::kStageFirst[Sg] + 2 * K], st.y1[os::kStageFirst[Sg] + 2 * K + 1])
            : _mm256_insertf128_ps(_mm256_setzero_ps(), _mm_loadu_ps(st.y1[os::kStageFirst[Sg] + 2 * K]), 0)),
   ...);
  c.xin[Sg] = Packed::lo2(st.xin[2 * Sg], st.xin[2 * Sg + 1]);
}
template <uint32_t S, uint32_t Sg, uint32_t... K>
PQ_OS_INLINE void storeStage(const PackedChains<S>& c, OversampleState& st, Seq<K...>) noexcept {
  // AU.1 (storeChains): a NaN / inf does not latch the recursions.
  auto put = [&](uint32_t slot, bool a1, __m256 v) {
    const __m256 s = Lane8::sane(v);
    _mm_storeu_ps(st.y1[slot], _mm256_castps256_ps128(s));
    if (a1) _mm_storeu_ps(st.y1[slot + 1], _mm256_extractf128_ps(s, 1));
  };
  (put(os::kStageFirst[Sg] + 2 * K, hasA1(os::kStageFirst[Sg] + 2 * K, Sg), c.y1[os::kStageFirst[Sg] + 2 * K]), ...);
  const __m256 x = Lane8::sane(c.xin[Sg]);
  _mm_storeu_ps(st.xin[2 * Sg], _mm256_castps256_ps128(x));
  _mm_storeu_ps(st.xin[2 * Sg + 1], _mm256_extractf128_ps(x, 1));
}
template <uint32_t S, uint32_t... Sg>
PQ_OS_INLINE void loadPacked(PackedChains<S>& c, const OversampleState& st, Seq<Sg...>) noexcept {
  (loadStage<S, Sg>(c, st, std::make_integer_sequence<uint32_t, (os::kStageSize[Sg] + 1) / 2>{}), ...);
}
template <uint32_t S, uint32_t... Sg>
PQ_OS_INLINE void storePacked(const PackedChains<S>& c, OversampleState& st, Seq<Sg...>) noexcept {
  (storeStage<S, Sg>(c, st, std::make_integer_sequence<uint32_t, (os::kStageSize[Sg] + 1) / 2>{}), ...);
}

// One packed allpass pair (allpass() on both halves).
template <uint32_t Slot, uint32_t Sg, uint32_t S>
PQ_OS_INLINE __m256 allpassPair(PackedChains<S>& c, __m256 x, __m256& prevIn) noexcept {
  constexpr float c0 = static_cast<float>(os::kCoefs[Slot]);
  constexpr float c1 = hasA1(Slot, Sg) ? static_cast<float>(os::kCoefs[Slot + 1]) : 0.0f;
  const __m256 cf = _mm256_setr_ps(c0, c0, c0, c0, c1, c1, c1, c1);
  const __m256 y = _mm256_fnmadd_ps(cf, c.y1[Slot], _mm256_fmadd_ps(cf, x, prevIn));
  prevIn = c.y1[Slot];
  c.y1[Slot] = y;
  if constexpr (!hasA1(Slot, Sg)) return _mm256_blend_ps(y, x, 0xF0);  // A1 has no allpass here: it keeps its input
  else return y;
}
// Both paths of stage Sg on one packed sample: x = (A0's input | A1's input) → (A0(·) | A1(·)).
template <uint32_t Sg, uint32_t S, uint32_t... K>
PQ_OS_INLINE __m256 pathsK(PackedChains<S>& c, __m256 x, Seq<K...>) noexcept {
  __m256 prevIn = c.xin[Sg];
  c.xin[Sg] = x;
  ((x = allpassPair<os::kStageFirst[Sg] + 2 * K, Sg>(c, x, prevIn)), ...);
  return x;
}
template <uint32_t Sg, uint32_t S>
PQ_OS_INLINE __m256 paths(PackedChains<S>& c, __m256 x) noexcept {
  return pathsK<Sg>(c, x, std::make_integer_sequence<uint32_t, (os::kStageSize[Sg] + 1) / 2>{});
}

// up: stage Sg takes buf[0 … 2^Sg) (each sample in both halves) to 2^(Sg+1) samples; the last stage stores them.
template <uint32_t Sg, uint32_t S, uint32_t... J>
PQ_OS_INLINE void upStageP(PackedChains<S>& c, __m256* buf, float* o, Seq<J...>) noexcept {
  __m256 r[sizeof...(J)];
  ((r[J] = paths<Sg>(c, buf[J])), ...);
  if constexpr (Sg + 1 == S) {
    ((Packed::storeFrame(o + 16 * J, _mm256_castps256_ps128(r[J])), Packed::storeFrame(o + 16 * J + 8, _mm256_extractf128_ps(r[J], 1))), ...);
  } else {
    ((buf[2 * J] = Packed::dupLo(r[J]), buf[2 * J + 1] = Packed::dupHi(r[J])), ...);
  }
}
template <uint32_t S, uint32_t... Sg>
PQ_OS_INLINE void upAllP(PackedChains<S>& c, __m256* buf, float* o, Seq<Sg...>) noexcept {
  (upStageP<Sg>(c, buf, o, std::make_integer_sequence<uint32_t, (1u << Sg)>{}), ...);
}
template <uint32_t N>
void upRunPacked(const KernelArgs& a, uint32_t base) noexcept {  // RT-safe
  constexpr uint32_t S = factorStages(N);
  auto& st = *static_cast<OversampleState*>(a.state);
  PackedChains<S> ch;
  loadPacked<S>(ch, st, std::make_integer_sequence<uint32_t, S>{});
  const float* x = a.in[0];
  float* out = a.out[0];
  for (uint32_t k = 0; k < base; ++k) {
    __m256 buf[N];
    buf[0] = _mm256_broadcast_ps(reinterpret_cast<const __m128*>(x + static_cast<size_t>(k) * 8));
    upAllP<S>(ch, buf, out + static_cast<size_t>(k) * N * 8, std::make_integer_sequence<uint32_t, S>{});
  }
  storePacked<S>(ch, st, std::make_integer_sequence<uint32_t, S>{});
}

// down: stage Sg takes 2^Sg packed pairs (o | e) to 2^(Sg−1) pairs for the next stage (or, at stage 0, one output);
// each pair's result is ½·(A0(o) + A1(e)), as downStage.
template <uint32_t Sg, uint32_t S, uint32_t... J>
PQ_OS_INLINE void downStageP(PackedChains<S>& c, __m256* buf, __m256 half, float* o, Seq<J...>) noexcept {
  constexpr uint32_t n = sizeof...(J);  // pairs in
  __m256 r[n];
  ((r[J] = paths<Sg>(c, buf[J])), ...);
  if constexpr (Sg == 0) {
    const __m256 s = _mm256_mul_ps(_mm256_add_ps(r[0], _mm256_permute2f128_ps(r[0], r[0], 0x01)), half);
    Packed::storeFrame(o, _mm256_castps256_ps128(s));
  } else {
    // pair q of the next stage: (b[2q + 1] | b[2q]), b[j] = ½·(r[j].lo + r[j].hi)
    for (uint32_t q = 0; q < n / 2; ++q) {
      const __m256 lo = _mm256_permute2f128_ps(r[2 * q + 1], r[2 * q], 0x20), hi = _mm256_permute2f128_ps(r[2 * q + 1], r[2 * q], 0x31);
      buf[q] = _mm256_mul_ps(_mm256_add_ps(lo, hi), half);
    }
  }
}
template <uint32_t S, uint32_t... R>
PQ_OS_INLINE void downAllP(PackedChains<S>& c, __m256* buf, __m256 half, float* o, Seq<R...>) noexcept {
  (downStageP<S - 1 - R>(c, buf, half, o, std::make_integer_sequence<uint32_t, (1u << (S - 1 - R))>{}), ...);
}
template <uint32_t N>
void downRunPacked(const KernelArgs& a, uint32_t base) noexcept {  // RT-safe
  constexpr uint32_t S = factorStages(N);
  auto& st = *static_cast<OversampleState*>(a.state);
  PackedChains<S> ch;
  loadPacked<S>(ch, st, std::make_integer_sequence<uint32_t, S>{});
  const float* x = a.in[0];
  float* out = a.out[0];
  const __m256 half = _mm256_set1_ps(0.5f);
  for (uint32_t k = 0; k < base; ++k) {
    __m256 buf[N / 2];
    const float* in = x + static_cast<size_t>(k) * N * 8;
    for (uint32_t j = 0; j < N / 2; ++j) buf[j] = Packed::lo2(in + (2 * j + 1) * 8, in + 2 * j * 8);  // (o | e)
    downAllP<S>(ch, buf, half, out + static_cast<size_t>(k) * 8, std::make_integer_sequence<uint32_t, S>{});
  }
  storePacked<S>(ch, st, std::make_integer_sequence<uint32_t, S>{});
}

// ---- SW.J3: the 1-lane form packed (a global region: one voice, one lane) --------------------------------------
// As CP.3's Packed, with A0 in lane 0 and A1 in lane 1 of one SSE register: a stage costs ⌈size/2⌉ allpass pairs per
// sample instead of `size` scalar allpasses (×16 up: 25 instead of 45 per base frame), and up stores a stage's two
// outputs with one 64-bit store. Each path runs exactly the scalar form's operations (bit for bit,
// tests/dsp/test_oversample.cpp); lanes 2 … 3 carry zeros.
template <uint32_t S>
struct Packed1Chains {
  static constexpr uint32_t kPairs = S == 0 ? 1 : os::kStageFirst[S - 1] + os::kStageSize[S - 1];  // (indexed by A0's slot)
  __m128 y1[kPairs];
  __m128 xin[S == 0 ? 1 : S];
};
template <uint32_t S, uint32_t Sg, uint32_t... K>
PQ_OS_INLINE void loadStage1(Packed1Chains<S>& c, const OversampleState& st, Seq<K...>) noexcept {
  ((c.y1[os::kStageFirst[Sg] + 2 * K] =
        _mm_setr_ps(st.y1[os::kStageFirst[Sg] + 2 * K][0],
                    hasA1(os::kStageFirst[Sg] + 2 * K, Sg) ? st.y1[os::kStageFirst[Sg] + 2 * K + 1][0] : 0.0f, 0.0f, 0.0f)),
   ...);
  c.xin[Sg] = _mm_setr_ps(st.xin[2 * Sg][0], st.xin[2 * Sg + 1][0], 0.0f, 0.0f);
}
template <uint32_t S, uint32_t Sg, uint32_t... K>
PQ_OS_INLINE void storeStage1(const Packed1Chains<S>& c, OversampleState& st, Seq<K...>) noexcept {
  // AU.1 (storeChains): a NaN / inf does not latch the recursions.
  auto put = [&](uint32_t slot, bool a1, __m128 v) {
    _mm_store_ss(st.y1[slot], Lane1::sane(v));
    if (a1) _mm_store_ss(st.y1[slot + 1], Lane1::sane(_mm_shuffle_ps(v, v, 0x55)));
  };
  (put(os::kStageFirst[Sg] + 2 * K, hasA1(os::kStageFirst[Sg] + 2 * K, Sg), c.y1[os::kStageFirst[Sg] + 2 * K]), ...);
  _mm_store_ss(st.xin[2 * Sg], Lane1::sane(c.xin[Sg]));
  _mm_store_ss(st.xin[2 * Sg + 1], Lane1::sane(_mm_shuffle_ps(c.xin[Sg], c.xin[Sg], 0x55)));
}
template <uint32_t S, uint32_t... Sg>
PQ_OS_INLINE void loadPacked1(Packed1Chains<S>& c, const OversampleState& st, Seq<Sg...>) noexcept {
  (loadStage1<S, Sg>(c, st, std::make_integer_sequence<uint32_t, (os::kStageSize[Sg] + 1) / 2>{}), ...);
}
template <uint32_t S, uint32_t... Sg>
PQ_OS_INLINE void storePacked1(const Packed1Chains<S>& c, OversampleState& st, Seq<Sg...>) noexcept {
  (storeStage1<S, Sg>(c, st, std::make_integer_sequence<uint32_t, (os::kStageSize[Sg] + 1) / 2>{}), ...);
}
template <uint32_t Slot, uint32_t Sg, uint32_t S>
PQ_OS_INLINE __m128 allpassPair1(Packed1Chains<S>& c, __m128 x, __m128& prevIn) noexcept {
  constexpr float c0 = static_cast<float>(os::kCoefs[Slot]);
  constexpr float c1 = hasA1(Slot, Sg) ? static_cast<float>(os::kCoefs[Slot + 1]) : 0.0f;
  const __m128 cf = _mm_setr_ps(c0, c1, 0.0f, 0.0f);
  const __m128 y = _mm_fnmadd_ps(cf, c.y1[Slot], _mm_fmadd_ps(cf, x, prevIn));
  prevIn = c.y1[Slot];
  c.y1[Slot] = y;
  if constexpr (!hasA1(Slot, Sg)) return _mm_blend_ps(y, x, 0x2);  // A1 has no allpass here: it keeps its input
  else return y;
}
template <uint32_t Sg, uint32_t S, uint32_t... K>
PQ_OS_INLINE __m128 paths1K(Packed1Chains<S>& c, __m128 x, Seq<K...>) noexcept {
  __m128 prevIn = c.xin[Sg];
  c.xin[Sg] = x;
  ((x = allpassPair1<os::kStageFirst[Sg] + 2 * K, Sg>(c, x, prevIn)), ...);
  return x;
}
template <uint32_t Sg, uint32_t S>
PQ_OS_INLINE __m128 paths1(Packed1Chains<S>& c, __m128 x) noexcept {
  return paths1K<Sg>(c, x, std::make_integer_sequence<uint32_t, (os::kStageSize[Sg] + 1) / 2>{});
}
// up: stage Sg takes buf[0 … 2^Sg) (each sample in lanes 0 and 1) to 2^(Sg+1) samples; the last stage stores them.
template <uint32_t Sg, uint32_t S, uint32_t... J>
PQ_OS_INLINE void upStageP1(Packed1Chains<S>& c, __m128* buf, float* o, Seq<J...>) noexcept {
  __m128 r[sizeof...(J)];
  ((r[J] = paths1<Sg>(c, buf[J])), ...);
  if constexpr (Sg + 1 == S) {
    (_mm_storel_pi(reinterpret_cast<__m64*>(o + 2 * J), r[J]), ...);
  } else {
    ((buf[2 * J] = _mm_shuffle_ps(r[J], r[J], 0x00), buf[2 * J + 1] = _mm_shuffle_ps(r[J], r[J], 0x55)), ...);
  }
}
template <uint32_t S, uint32_t... Sg>
PQ_OS_INLINE void upAllP1(Packed1Chains<S>& c, __m128* buf, float* o, Seq<Sg...>) noexcept {
  (upStageP1<Sg>(c, buf, o, std::make_integer_sequence<uint32_t, (1u << Sg)>{}), ...);
}
template <uint32_t N>
void upRunPacked1(const KernelArgs& a, uint32_t base) noexcept {  // RT-safe
  constexpr uint32_t S = factorStages(N);
  auto& st = *static_cast<OversampleState*>(a.state);
  Packed1Chains<S> ch;
  loadPacked1<S>(ch, st, std::make_integer_sequence<uint32_t, S>{});
  const float* x = a.in[0];
  float* out = a.out[0];
  for (uint32_t k = 0; k < base; ++k) {
    __m128 buf[N];
    buf[0] = _mm_set1_ps(x[k]);
    upAllP1<S>(ch, buf, out + static_cast<size_t>(k) * N, std::make_integer_sequence<uint32_t, S>{});
  }
  storePacked1<S>(ch, st, std::make_integer_sequence<uint32_t, S>{});
}
// down: stage Sg takes 2^Sg packed pairs (o | e) to 2^(Sg−1) pairs for the next stage (or, at stage 0, one output);
// each pair's result is ½·(A0(o) + A1(e)), as downStage.
template <uint32_t Sg, uint32_t S, uint32_t... J>
PQ_OS_INLINE void downStageP1(Packed1Chains<S>& c, __m128* buf, __m128 half, float* o, Seq<J...>) noexcept {
  constexpr uint32_t n = sizeof...(J);  // pairs in
  __m128 b[n];
  ((b[J] = paths1<Sg>(c, buf[J])), ...);
  for (uint32_t j = 0; j < n; ++j) b[j] = _mm_mul_ps(_mm_add_ps(b[j], _mm_shuffle_ps(b[j], b[j], 0x55)), half);
  if constexpr (Sg == 0) {
    _mm_store_ss(o, b[0]);
  } else {
    for (uint32_t q = 0; q < n / 2; ++q) buf[q] = _mm_unpacklo_ps(b[2 * q + 1], b[2 * q]);  // (b[2q + 1] | b[2q])
  }
}
template <uint32_t S, uint32_t... R>
PQ_OS_INLINE void downAllP1(Packed1Chains<S>& c, __m128* buf, __m128 half, float* o, Seq<R...>) noexcept {
  (downStageP1<S - 1 - R>(c, buf, half, o, std::make_integer_sequence<uint32_t, (1u << (S - 1 - R))>{}), ...);
}
template <uint32_t N>
void downRunPacked1(const KernelArgs& a, uint32_t base) noexcept {  // RT-safe
  constexpr uint32_t S = factorStages(N);
  auto& st = *static_cast<OversampleState*>(a.state);
  Packed1Chains<S> ch;
  loadPacked1<S>(ch, st, std::make_integer_sequence<uint32_t, S>{});
  const float* x = a.in[0];
  float* out = a.out[0];
  const __m128 half = _mm_set1_ps(0.5f);
  for (uint32_t k = 0; k < base; ++k) {
    __m128 buf[N / 2];
    const float* in = x + static_cast<size_t>(k) * N;
    for (uint32_t j = 0; j < N / 2; ++j) {  // (o | e) = (in[2j + 1] | in[2j])
      const __m128 v = _mm_castpd_ps(_mm_load_sd(reinterpret_cast<const double*>(in + 2 * j)));
      buf[j] = _mm_shuffle_ps(v, v, 0xE1);
    }
    downAllP1<S>(ch, buf, half, out + k, std::make_integer_sequence<uint32_t, S>{});
  }
  storePacked1<S>(ch, st, std::make_integer_sequence<uint32_t, S>{});
}

template <class L, bool kUp>
void halfBandKernel(const KernelArgs& a) noexcept {  // RT-safe
  const uint32_t n = os::sanitizeFactor(a.in[1][0]);
  const uint32_t base = a.frames / n;
  constexpr uint32_t W = L::W;
  if (n == 1) {
    if (a.frames) std::memcpy(a.out[0], a.in[0], sizeof(float) * a.frames * W);
    return;
  }
  if constexpr (W == 8) {
    if ((a.laneMask & 0xF0u) == 0) {  // CP.3: every voice in lanes 0 … 3
      switch (n) {
        case 2: kUp ? upRunPacked<2>(a, base) : downRunPacked<2>(a, base); break;
        case 4: kUp ? upRunPacked<4>(a, base) : downRunPacked<4>(a, base); break;
        case 8: kUp ? upRunPacked<8>(a, base) : downRunPacked<8>(a, base); break;
        default: kUp ? upRunPacked<16>(a, base) : downRunPacked<16>(a, base); break;
      }
      if constexpr (kUp) {
        const uint32_t done = base * n;
        if (done < a.frames) std::memset(a.out[0] + static_cast<size_t>(done) * W, 0, sizeof(float) * (a.frames - done) * W);
      }
      return;
    }
  }
  if constexpr (W == 1) {  // SW.J3: the two polyphase paths in one SSE register
    switch (n) {
      case 2: kUp ? upRunPacked1<2>(a, base) : downRunPacked1<2>(a, base); break;
      case 4: kUp ? upRunPacked1<4>(a, base) : downRunPacked1<4>(a, base); break;
      case 8: kUp ? upRunPacked1<8>(a, base) : downRunPacked1<8>(a, base); break;
      default: kUp ? upRunPacked1<16>(a, base) : downRunPacked1<16>(a, base); break;
    }
    if constexpr (kUp) {
      const uint32_t done = base * n;
      if (done < a.frames) std::memset(a.out[0] + done, 0, sizeof(float) * (a.frames - done));
    }
  } else {
    switch (n) {
      case 2: kUp ? upRun<L, 2>(a, base) : downRun<L, 2>(a, base); break;
      case 4: kUp ? upRun<L, 4>(a, base) : downRun<L, 4>(a, base); break;
      case 8: kUp ? upRun<L, 8>(a, base) : downRun<L, 8>(a, base); break;
      default: kUp ? upRun<L, 16>(a, base) : downRun<L, 16>(a, base); break;
    }
    if constexpr (kUp) {
      // A frame count that is not a multiple of n (never from the scheduler): the rest is silence.
      const uint32_t done = base * n;
      if (done < a.frames) std::memset(a.out[0] + static_cast<size_t>(done) * W, 0, sizeof(float) * (a.frames - done) * W);
    }
  }
}

// ---- phase ---------------------------------------------------------------------------------------------------------
// Sub-sample j of a frame: floor(x) + frac(x − d·(N − 1 − j)/N).
template <class L, uint32_t N, uint32_t... J>
PQ_OS_INLINE void phaseSubs(float* o, typename L::V v, typename L::V d, typename L::V fl, typename L::V belowOne,
                            Seq<J...>) noexcept {
  ((L::store(o + J * L::W,
             L::add(fl, L::min(L::sub(L::fnma(d, L::set(static_cast<float>(N - 1 - J) / static_cast<float>(N)), v),
                                      L::floor(L::fnma(d, L::set(static_cast<float>(N - 1 - J) / static_cast<float>(N)), v))),
                               belowOne)))),
   ...);
}
template <class L, uint32_t N>
void phaseRun(const KernelArgs& a, uint32_t base) noexcept {  // RT-safe
  using V = typename L::V;
  constexpr uint32_t W = L::W;
  auto& st = *static_cast<OversamplePhaseState*>(a.state);
  V prev = L::load(st.prev), primed = L::load(st.primed);
  const float* x = a.in[0];
  float* out = a.out[0];
  const V belowOne = L::set(0.99999994f);
  const V allOnes = L::set(std::bit_cast<float>(0xFFFFFFFFu));
  for (uint32_t k = 0; k < base; ++k) {
    const V v = L::load(x + static_cast<size_t>(k) * W);
    const V p = L::blend(v, prev, primed);
    V d = L::sub(v, p);
    d = L::sub(d, L::roundNearest(d));  // the shortest way round: [−½, ½]
    const V fl = L::floor(v);
    float* o = out + static_cast<size_t>(k) * N * W;
    phaseSubs<L, N>(o, v, d, fl, belowOne, std::make_integer_sequence<uint32_t, N>{});
    prev = v;
    primed = allOnes;
  }
  if (base) {
    L::store(st.prev, prev);
    L::store(st.primed, L::set(std::bit_cast<float>(0xFFFFFFFFu)));
  }
}

// CP.3: every voice in lanes 0 … 3: two sub-samples per vector (2P in the low half, 2P + 1 in the high), the same
// operations per lane as phaseSubs; lanes 4 … 7 output 0, their state is left as it is.
template <uint32_t N, uint32_t P>
PQ_OS_INLINE void phasePairPacked(float* o, __m256 v, __m256 d, __m256 fl, __m256 belowOne) noexcept {
  constexpr float c0 = static_cast<float>(N - 1 - 2 * P) / static_cast<float>(N);
  constexpr float c1 = static_cast<float>(N - 2 - 2 * P) / static_cast<float>(N);
  const __m256 w = _mm256_fnmadd_ps(d, _mm256_setr_ps(c0, c0, c0, c0, c1, c1, c1, c1), v);
  const __m256 r = _mm256_add_ps(fl, _mm256_min_ps(_mm256_sub_ps(w, _mm256_floor_ps(w)), belowOne));
  Packed::storeFrame(o + 2 * P * 8, _mm256_castps256_ps128(r));
  Packed::storeFrame(o + (2 * P + 1) * 8, _mm256_extractf128_ps(r, 1));
}
template <uint32_t N, uint32_t... P>
PQ_OS_INLINE void phaseSubsPacked(float* o, __m256 v, __m256 d, __m256 fl, __m256 belowOne, Seq<P...>) noexcept {
  (phasePairPacked<N, P>(o, v, d, fl, belowOne), ...);
}
template <uint32_t N>
void phaseRunPacked(const KernelArgs& a, uint32_t base) noexcept {  // RT-safe
  auto& st = *static_cast<OversamplePhaseState*>(a.state);
  __m256 prev = _mm256_broadcast_ps(reinterpret_cast<const __m128*>(st.prev));
  __m256 primed = _mm256_broadcast_ps(reinterpret_cast<const __m128*>(st.primed));
  const float* x = a.in[0];
  float* out = a.out[0];
  const __m256 belowOne = _mm256_set1_ps(0.99999994f);
  const __m256 allOnes = _mm256_castsi256_ps(_mm256_set1_epi32(-1));
  for (uint32_t k = 0; k < base; ++k) {
    const __m256 v = _mm256_broadcast_ps(reinterpret_cast<const __m128*>(x + static_cast<size_t>(k) * 8));
    const __m256 p = _mm256_blendv_ps(v, prev, primed);
    __m256 d = _mm256_sub_ps(v, p);
    d = _mm256_sub_ps(d, _mm256_round_ps(d, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC));
    phaseSubsPacked<N>(out + static_cast<size_t>(k) * N * 8, v, d, _mm256_floor_ps(v), belowOne,
                       std::make_integer_sequence<uint32_t, N / 2>{});
    prev = v;
    primed = allOnes;
  }
  if (base) {
    _mm_storeu_ps(st.prev, _mm256_castps256_ps128(prev));
    _mm_storeu_ps(st.primed, _mm256_castps256_ps128(allOnes));
  }
}

template <class L>
void phaseKernel(const KernelArgs& a) noexcept {  // RT-safe
  const uint32_t n = os::sanitizeFactor(a.in[1][0]);
  const uint32_t base = a.frames / n;
  constexpr uint32_t W = L::W;
  if constexpr (W == 8) {
    if ((a.laneMask & 0xF0u) == 0 && n > 1) {  // CP.3: every voice in lanes 0 … 3
      switch (n) {
        case 2: phaseRunPacked<2>(a, base); break;
        case 4: phaseRunPacked<4>(a, base); break;
        case 8: phaseRunPacked<8>(a, base); break;
        default: phaseRunPacked<16>(a, base); break;
      }
      const uint32_t done = base * n;
      if (done < a.frames) std::memset(a.out[0] + static_cast<size_t>(done) * W, 0, sizeof(float) * (a.frames - done) * W);
      return;
    }
  }
  switch (n) {
    case 1: phaseRun<L, 1>(a, base); break;
    case 2: phaseRun<L, 2>(a, base); break;
    case 4: phaseRun<L, 4>(a, base); break;
    case 8: phaseRun<L, 8>(a, base); break;
    default: phaseRun<L, 16>(a, base); break;
  }
  const uint32_t done = base * n;
  if (done < a.frames) std::memset(a.out[0] + static_cast<size_t>(done) * W, 0, sizeof(float) * (a.frames - done) * W);
}

// ---- bool: hold / any ----------------------------------------------------------------------------------------------
template <uint32_t W>
void holdKernel(const KernelArgs& a) noexcept {  // RT-safe
  const uint32_t n = os::sanitizeFactor(a.in[1][0]);
  const uint32_t base = a.frames / n;
  const float* x = a.in[0];
  float* out = a.out[0];
  for (uint32_t k = 0; k < base; ++k)
    for (uint32_t j = 0; j < n; ++j) std::memcpy(out + (static_cast<size_t>(k) * n + j) * W, x + static_cast<size_t>(k) * W, W * sizeof(float));
  const uint32_t done = base * n;
  if (done < a.frames) std::memset(out + static_cast<size_t>(done) * W, 0, sizeof(float) * (a.frames - done) * W);
}

template <uint32_t W>
void anyKernel(const KernelArgs& a) noexcept {  // RT-safe
  const uint32_t n = os::sanitizeFactor(a.in[1][0]);
  const uint32_t base = a.frames / n;
  const uint32_t* x = reinterpret_cast<const uint32_t*>(a.in[0]);
  uint32_t* out = reinterpret_cast<uint32_t*>(a.out[0]);
  for (uint32_t k = 0; k < base; ++k)
    for (uint32_t l = 0; l < W; ++l) {
      uint32_t m = 0;
      for (uint32_t j = 0; j < n; ++j) m |= x[(static_cast<size_t>(k) * n + j) * W + l];
      out[static_cast<size_t>(k) * W + l] = (m & 0x7FFFFFFFu) != 0 ? 0xFFFFFFFFu : 0u;  // canonical masks (-0: silence, AQ.23)
    }
}

}  // namespace

// AQ.23: the half-band cascades' words (every lane; a 1-lane block leaves the others 0), a row of lanes at a time. While
// sound rings through, the first row ends the look.
bool oversampleStateSmall(const void* state, float eps) noexcept {  // RT-safe
  const float* p = static_cast<const float*>(state);
  const __m256 sign = _mm256_set1_ps(-0.0f), e = _mm256_set1_ps(eps);
  for (size_t i = 0; i < sizeof(OversampleState) / sizeof(float); i += 8)
    if (_mm256_movemask_ps(_mm256_cmp_ps(_mm256_andnot_ps(sign, _mm256_load_ps(p + i)), e, _CMP_NLE_UQ)) != 0) return false;  // NaN: false
  return true;
}
bool oversampleStateFlush(void* state) noexcept {  // RT-safe
  float* p = static_cast<float*>(state);
  uint32_t any = 0;
  for (size_t i = 0; i < sizeof(OversampleState) / sizeof(float); ++i) any |= std::bit_cast<uint32_t>(p[i]) & 0x7FFFFFFFu;
  std::memset(state, 0, sizeof(OversampleState));
  return any != 0;
}

KernelFn findOversampleKernel(Atom a, uint32_t lanes) noexcept {
  const bool eight = lanes == 8;
  if (lanes != 1 && lanes != 8) return nullptr;
  switch (a) {
    case Atom::OversampleUp: return eight ? &halfBandKernel<Lane8, true> : &halfBandKernel<Lane1, true>;
    case Atom::OversampleDown: return eight ? &halfBandKernel<Lane8, false> : &halfBandKernel<Lane1, false>;
    case Atom::OversamplePhase: return eight ? &phaseKernel<Lane8> : &phaseKernel<Lane1>;
    case Atom::OversampleHold: return eight ? &holdKernel<8> : &holdKernel<1>;
    case Atom::OversampleAny: return eight ? &anyKernel<8> : &anyKernel<1>;
    default: return nullptr;
  }
}

}  // namespace pq::dsp::detail
