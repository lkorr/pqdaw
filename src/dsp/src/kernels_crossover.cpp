// MB.1: the `crossover` atom (pq/dsp/atoms.h "Stereo", pq/dsp/crossover.h): the Multiband Split's phase-compensated
// crossover tree on a stereo pair, L and R in one SSE2 double pair, every section a Simper TPT SVF.
//
// The tree runs over chunks of kChunk frames, sample by sample through every op of the band count's plan (a split or an
// allpass), unrolled at compile time per slope and band count, so only the active band count's sections run. The coefficients are the state's while the frequencies hold (one tan per crossover when
// they change); a chunk in which any frequency moves computes them per sample (the clamp couples the crossovers).

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <numbers>
#include <utility>

#include <immintrin.h>

#include "kernels_common.h"
#include "pq/dsp/atom_state.h"
#include "pq/dsp/crossover.h"

namespace pq::dsp::detail {

namespace {

constexpr uint32_t kChunk = 64;
constexpr double kButterK = std::numbers::sqrt2;  // LR4's Butterworth sections
constexpr double kCriticalK = 2.0;                // LR2's critically damped section

// One op of a tree: a split of `src` (−1: the atom's input) at crossover `c` into bands `lo` and `hi` (src may be lo),
// or the allpass of crossover `c` on band `lo` in place.
struct PlanOp {
  bool split;
  uint8_t c;
  int8_t src;
  uint8_t lo, hi;
};
constexpr PlanOp Sp(uint8_t c, int8_t src, uint8_t lo, uint8_t hi) { return {true, c, src, lo, hi}; }
constexpr PlanOp Ap(uint8_t c, uint8_t band) { return {false, c, 0, band, 0}; }

// The balanced trees (pq/dsp/crossover.h): split at the middle crossover, each half through the other half's allpasses.
constexpr PlanOp kPlan2[] = {Sp(0, -1, 0, 1)};
constexpr PlanOp kPlan3[] = {Sp(1, -1, 0, 2), Sp(0, 0, 0, 1), Ap(0, 2)};
constexpr PlanOp kPlan4[] = {Sp(1, -1, 0, 2), Ap(2, 0), Sp(0, 0, 0, 1), Ap(0, 2), Sp(2, 2, 2, 3)};
constexpr PlanOp kPlan5[] = {Sp(2, -1, 0, 3), Ap(3, 0), Sp(1, 0, 0, 2), Sp(0, 0, 0, 1), Ap(0, 2), Ap(0, 3), Ap(1, 3), Sp(3, 3, 3, 4)};
struct Plan {
  const PlanOp* ops;
  uint32_t count;
};
constexpr Plan kPlans[4] = {{kPlan2, 1}, {kPlan3, 3}, {kPlan4, 5}, {kPlan5, 8}};

inline __m128d load2(const float* l, const float* r, uint32_t i) noexcept {
  return _mm_cvtps_pd(_mm_unpacklo_ps(_mm_load_ss(l + i), _mm_load_ss(r + i)));
}
inline void store2(float* l, float* r, uint32_t i, __m128d v) noexcept {
  const __m128 f = _mm_cvtpd_ps(v);
  _mm_store_ss(l + i, f);
  _mm_store_ss(r + i, _mm_shuffle_ps(f, f, 1));
}

// The coefficients of one crossover at frequency `hz` (sanitised) for a slope.
inline void designInto(double* coef, double hz, double fs, CrossoverSlope s) noexcept {  // RT-safe
  const double g = std::tan(std::numbers::pi * hz / fs);
  if (s == CrossoverSlope::Db6) {
    coef[0] = g / (1.0 + g);
    return;
  }
  const double k = s == CrossoverSlope::Db24 ? kButterK : kCriticalK;
  const double a1 = 1.0 / (1.0 + g * (g + k));
  coef[0] = a1;
  coef[1] = g * a1;
  coef[2] = g * coef[1];
}

// Per-sample coefficients of a moving chunk: [crossover][a1, a2, a3][frame].
struct ChunkCoefs {
  alignas(32) double v[kCrossoverMaxSplits][3][kChunk];
};

// The sections one op uses (slots are taken in plan order).
constexpr uint32_t sectionsOf(const PlanOp& op, CrossoverSlope s) noexcept {
  return op.split && s == CrossoverSlope::Db24 ? 3 : op.split || s != CrossoverSlope::Db6 ? 1 : 0;
}

template <uint32_t Bands>
constexpr const PlanOp* planOf() noexcept {
  return kPlans[Bands - 2].ops;
}
template <uint32_t Bands>
constexpr uint32_t planCount() noexcept {
  return kPlans[Bands - 2].count;
}
template <CrossoverSlope S, uint32_t Bands, uint32_t K>
constexpr uint32_t slotOf() noexcept {
  uint32_t n = 0;
  for (uint32_t k = 0; k < K; ++k) n += sectionsOf(planOf<Bands>()[k], S);
  return n;
}

// The chunk sample by sample through the whole tree: every op of the plan is unrolled into one loop body, so the
// independent recursions (the two halves, the allpasses) overlap in the core instead of each op's chain running alone
// (stage-wise loops were latency-bound: bench multiband/*).
template <CrossoverSlope S, uint32_t Bands, bool Moving>
struct Tree {
  static constexpr uint32_t kOps = planCount<Bands>();
  static constexpr uint32_t kSections = slotOf<S, Bands, kOps>();
  static constexpr uint32_t kSlots = kSections > 0 ? kSections : 1;
  __m128d ic1[kSlots], ic2[kSlots];
  // 24 dB: a split's second-stage sections (its low and high pass, j + 1 and j + 2: independent, the same coefficients)
  // run as one AVX pair [low L, low R, high L, high R], kept here at index j + 1 while the chunk runs.
  __m256d q1[kSlots], q2[kSlots];
  __m128d a1c[kCrossoverMaxSplits], a2c[kCrossoverMaxSplits], a3c[kCrossoverMaxSplits];
  const ChunkCoefs* cc;

  Tree(const CrossoverState& st, const ChunkCoefs* c) noexcept : cc(c) {
    for (uint32_t j = 0; j < kSections; ++j) ic1[j] = _mm_load_pd(st.ic[j]), ic2[j] = _mm_load_pd(st.ic[j] + 2);
    if constexpr (S == CrossoverSlope::Db24)
      for (uint32_t k = 0, j = 0; k < kOps; j += sectionsOf(planOf<Bands>()[k], S), ++k)
        if (planOf<Bands>()[k].split)
          q1[j + 1] = _mm256_set_m128d(ic1[j + 2], ic1[j + 1]), q2[j + 1] = _mm256_set_m128d(ic2[j + 2], ic2[j + 1]);
    for (uint32_t j = 0; j + 1 < Bands; ++j)
      a1c[j] = _mm_set1_pd(st.coef[j][0]), a2c[j] = _mm_set1_pd(st.coef[j][1]), a3c[j] = _mm_set1_pd(st.coef[j][2]);
  }
  void save(CrossoverState& st) noexcept {
    if constexpr (S == CrossoverSlope::Db24)
      for (uint32_t k = 0, j = 0; k < kOps; j += sectionsOf(planOf<Bands>()[k], S), ++k)
        if (planOf<Bands>()[k].split) {
          ic1[j + 1] = _mm256_castpd256_pd128(q1[j + 1]), ic1[j + 2] = _mm256_extractf128_pd(q1[j + 1], 1);
          ic2[j + 1] = _mm256_castpd256_pd128(q2[j + 1]), ic2[j + 2] = _mm256_extractf128_pd(q2[j + 1], 1);
        }
    for (uint32_t j = 0; j < kSections; ++j) _mm_store_pd(st.ic[j], ic1[j]), _mm_store_pd(st.ic[j] + 2, ic2[j]);
  }
  __m128d a1(uint32_t c, uint32_t i) const noexcept { return Moving ? _mm_set1_pd(cc->v[c][0][i]) : a1c[c]; }
  __m128d a2(uint32_t c, uint32_t i) const noexcept { return Moving ? _mm_set1_pd(cc->v[c][1][i]) : a2c[c]; }
  __m128d a3(uint32_t c, uint32_t i) const noexcept { return Moving ? _mm_set1_pd(cc->v[c][2][i]) : a3c[c]; }

  // One TPT SVF tick of section j: v1 the band output, v2 the low pass.
  inline void tick(uint32_t j, __m128d x, __m128d a1, __m128d a2, __m128d a3, __m128d& v1, __m128d& v2) noexcept {
    const __m128d v3 = _mm_sub_pd(x, ic2[j]);
    v1 = _mm_add_pd(_mm_mul_pd(a1, ic1[j]), _mm_mul_pd(a2, v3));
    v2 = _mm_add_pd(ic2[j], _mm_add_pd(_mm_mul_pd(a2, ic1[j]), _mm_mul_pd(a3, v3)));
    ic1[j] = _mm_sub_pd(_mm_add_pd(v1, v1), ic1[j]);
    ic2[j] = _mm_sub_pd(_mm_add_pd(v2, v2), ic2[j]);
  }

  template <uint32_t K>
  inline void op(__m128d x, __m128d* band, uint32_t i) noexcept {
    constexpr PlanOp o = planOf<Bands>()[K];
    constexpr uint32_t j = slotOf<S, Bands, K>();
    const __m128d in = !o.split ? band[o.lo] : o.src < 0 ? x : band[o.src < 0 ? 0 : o.src];  // an allpass: its band
    if constexpr (o.split) {
      if constexpr (S == CrossoverSlope::Db6) {  // ic1[j]: the one-pole's state
        const __m128d v = _mm_mul_pd(_mm_sub_pd(in, ic1[j]), a1(o.c, i));
        const __m128d lp = _mm_add_pd(v, ic1[j]);
        ic1[j] = _mm_add_pd(lp, v);
        band[o.hi] = _mm_sub_pd(in, lp);
        band[o.lo] = lp;
      } else if constexpr (S == CrossoverSlope::Db12) {
        __m128d v1, v2;
        tick(j, in, a1(o.c, i), a2(o.c, i), a3(o.c, i), v1, v2);
        const __m128d hp = _mm_sub_pd(_mm_sub_pd(in, _mm_mul_pd(_mm_set1_pd(kCriticalK), v1)), v2);
        band[o.hi] = _mm_sub_pd(_mm_setzero_pd(), hp);  // LR2: the high side inverted
        band[o.lo] = v2;
      } else {
        const __m128d k = _mm_set1_pd(kButterK);
        const __m128d c1 = a1(o.c, i), c2 = a2(o.c, i), c3 = a3(o.c, i);
        __m128d v1, v2;
        tick(j, in, c1, c2, c3, v1, v2);
        const __m128d hp1 = _mm_sub_pd(_mm_sub_pd(in, _mm_mul_pd(k, v1)), v2);
        // The second stage, both sides in one AVX tick: [lp1 → low pass, hp1 → high pass].
        const __m256d x2 = _mm256_set_m128d(hp1, v2);
        const __m256d b1 = _mm256_set_m128d(c1, c1), b2 = _mm256_set_m128d(c2, c2), b3 = _mm256_set_m128d(c3, c3);
        __m256d& s1 = q1[j + 1];
        __m256d& s2 = q2[j + 1];
        const __m256d v3 = _mm256_sub_pd(x2, s2);
        const __m256d w1 = _mm256_add_pd(_mm256_mul_pd(b1, s1), _mm256_mul_pd(b2, v3));
        const __m256d w2 = _mm256_add_pd(s2, _mm256_add_pd(_mm256_mul_pd(b2, s1), _mm256_mul_pd(b3, v3)));
        s1 = _mm256_sub_pd(_mm256_add_pd(w1, w1), s1);
        s2 = _mm256_sub_pd(_mm256_add_pd(w2, w2), s2);
        const __m128d u1 = _mm256_extractf128_pd(w1, 1), u2 = _mm256_extractf128_pd(w2, 1);
        band[o.hi] = _mm_sub_pd(_mm_sub_pd(hp1, _mm_mul_pd(k, u1)), u2);
        band[o.lo] = _mm256_castpd256_pd128(w2);
      }
    } else if constexpr (S == CrossoverSlope::Db12) {  // the allpass lp − hp
      __m128d v1, v2;
      tick(j, in, a1(o.c, i), a2(o.c, i), a3(o.c, i), v1, v2);
      const __m128d hp = _mm_sub_pd(_mm_sub_pd(in, _mm_mul_pd(_mm_set1_pd(kCriticalK), v1)), v2);
      band[o.lo] = _mm_sub_pd(v2, hp);
    } else if constexpr (S == CrossoverSlope::Db24) {  // the allpass x − 2k·bp
      __m128d v1, v2;
      tick(j, in, a1(o.c, i), a2(o.c, i), a3(o.c, i), v1, v2);
      band[o.lo] = _mm_sub_pd(in, _mm_mul_pd(_mm_set1_pd(2.0 * kButterK), v1));
    }  // 6 dB: no allpass (the bands sum to x)
  }

  template <size_t... K>
  inline void ops(__m128d x, __m128d* band, uint32_t i, std::index_sequence<K...>) noexcept {
    (op<static_cast<uint32_t>(K)>(x, band, i), ...);
  }

  void run(const float* inL, const float* inR, float* const* out, uint32_t n) noexcept {
    for (uint32_t i = 0; i < n; ++i) {
      __m128d band[Bands];
      ops(load2(inL, inR, i), band, i, std::make_index_sequence<kOps>{});
      for (uint32_t b = 0; b < Bands; ++b) store2(out[2 * b], out[2 * b + 1], i, band[b]);
    }
  }
};

template <CrossoverSlope S, uint32_t Bands, bool Moving>
void runChunk(CrossoverState& st, const float* inL, const float* inR, float* const* out, uint32_t n,
              const ChunkCoefs* cc) noexcept {  // RT-safe
  Tree<S, Bands, Moving> t(st, cc);
  t.run(inL, inR, out, n);
  t.save(st);
}

template <CrossoverSlope S, bool Moving>
void runChunkOf(uint32_t bands, CrossoverState& st, const float* inL, const float* inR, float* const* out, uint32_t n,
                const ChunkCoefs* cc) noexcept {  // RT-safe
  switch (bands) {
    case 2: runChunk<S, 2, Moving>(st, inL, inR, out, n, cc); break;
    case 3: runChunk<S, 3, Moving>(st, inL, inR, out, n, cc); break;
    case 4: runChunk<S, 4, Moving>(st, inL, inR, out, n, cc); break;
    default: runChunk<S, 5, Moving>(st, inL, inR, out, n, cc); break;
  }
}

template <CrossoverSlope S>
void runSlope(CrossoverState& st, uint32_t bands, const KernelArgs& a) noexcept {  // RT-safe
  const uint32_t splits = bands - 1;
  float* const* out = a.out;
  ChunkCoefs cc;
  for (uint32_t base = 0; base < a.frames; base += kChunk) {
    const uint32_t n = std::min(kChunk, a.frames - base);
    float* o[2 * kCrossoverMaxBands];
    for (uint32_t b = 0; b < 2 * bands; ++b) o[b] = out[b] + base;
    // Do the frequencies hold over the chunk?
    bool moving = false;
    for (uint32_t c = 0; c < splits && !moving; ++c) {
      const float* f = a.in[4 + c] + base;
      const float seen = st.seen[c];
      for (uint32_t i = 0; i < n; ++i) moving |= !(f[i] == seen);  // (NaN never equals: a NaN input designs per sample)
    }
    if (!moving) {
      runChunkOf<S, false>(bands, st, a.in[0] + base, a.in[1] + base, o, n, nullptr);
      continue;
    }
    // Per sample, the set clamped together; a sample equal to the previous one reuses its design.
    double hz[kCrossoverMaxSplits];
    float prev[kCrossoverMaxSplits];
    for (uint32_t c = 0; c < splits; ++c) prev[c] = std::numeric_limits<float>::quiet_NaN();
    for (uint32_t i = 0; i < n; ++i) {
      bool same = i > 0;
      for (uint32_t c = 0; c < splits; ++c) same = same && a.in[4 + c][base + i] == prev[c];
      if (same) {
        for (uint32_t c = 0; c < splits; ++c)
          for (uint32_t j = 0; j < 3; ++j) cc.v[c][j][i] = cc.v[c][j][i - 1];
        continue;
      }
      for (uint32_t c = 0; c < splits; ++c) hz[c] = prev[c] = a.in[4 + c][base + i], hz[c] = static_cast<double>(prev[c]);
      crossoverClamp(hz, bands, st.fs);
      for (uint32_t c = 0; c < splits; ++c) {
        double co[3] = {0.0, 0.0, 0.0};
        designInto(co, hz[c], st.fs, S);
        for (uint32_t j = 0; j < 3; ++j) cc.v[c][j][i] = co[j];
      }
    }
    runChunkOf<S, true>(bands, st, a.in[0] + base, a.in[1] + base, o, n, &cc);
    // The chunk's last frequencies become the state's.
    for (uint32_t c = 0; c < splits; ++c) {
      st.seen[c] = a.in[4 + c][base + n - 1];
      for (uint32_t j = 0; j < 3; ++j) st.coef[c][j] = cc.v[c][j][n - 1];
    }
  }
}

// in: xL, xR (blocks), bands, slope (Spl, structural), f1 … f4 (blocks, Hz); out: per band L, R (10 buffers).
void crossoverKernel(const KernelArgs& a) noexcept {  // RT-safe
  auto& st = *static_cast<CrossoverState*>(a.state);
  const uint32_t bands = crossoverBandsOf(a.in[2][0]);
  const CrossoverSlope slope = crossoverSlopeOf(a.in[3][0]);
  for (uint32_t b = 2 * bands; b < 2 * kCrossoverMaxBands; ++b) std::memset(a.out[b], 0, a.frames * sizeof(float));
  if (a.frames == 0) return;
  if (st.bands != bands || st.slope != static_cast<uint32_t>(slope)) {  // another tree: its sections start at rest
    std::memset(st.ic, 0, sizeof(st.ic));
    for (float& s : st.seen) s = std::numeric_limits<float>::quiet_NaN();
    st.bands = bands;
    st.slope = static_cast<uint32_t>(slope);
  }
  switch (slope) {
    case CrossoverSlope::Db6: runSlope<CrossoverSlope::Db6>(st, bands, a); break;
    case CrossoverSlope::Db12: runSlope<CrossoverSlope::Db12>(st, bands, a); break;
    case CrossoverSlope::Db24: runSlope<CrossoverSlope::Db24>(st, bands, a); break;
  }
  keepSane(&st.ic[0][0], sizeof(st.ic) / sizeof(double));  // AU.1: a NaN / inf input does not latch the tree
}

constexpr size_t kIcWords = sizeof(CrossoverState::ic) / sizeof(double);

}  // namespace

KernelFn findCrossoverKernel(Atom a, uint32_t lanes) noexcept {
  return a == Atom::Crossover && lanes == 1 ? &crossoverKernel : nullptr;
}

void crossoverStateInit(void* state, double sampleRate) noexcept {  // RT-safe (the block is already zeroed)
  auto& st = *static_cast<CrossoverState*>(state);
  st.fs = sampleRate >= 1000.0 && std::isfinite(sampleRate) ? sampleRate : 48000.0;
  for (float& s : st.seen) s = std::numeric_limits<float>::quiet_NaN();
  st.bands = 0;
  st.slope = 0;
}

bool crossoverStateSmall(const void* state, float eps) noexcept {  // RT-safe
  const auto& st = *static_cast<const CrossoverState*>(state);
  const double* w = &st.ic[0][0];
  for (size_t i = 0; i < kIcWords; ++i)
    if (!(std::fabs(w[i]) <= static_cast<double>(eps))) return false;
  return true;
}

bool crossoverStateFlush(void* state) noexcept {  // RT-safe
  auto& st = *static_cast<CrossoverState*>(state);
  std::memset(st.ic, 0, sizeof(st.ic));
  return true;
}

}  // namespace pq::dsp::detail
