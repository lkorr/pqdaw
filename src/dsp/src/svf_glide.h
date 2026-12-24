#pragma once

// VS.40: a row of stereo filter sections whose coefficients glide: the bands of an EQ that automation moves (a painted EQ
// has up to 32 of them, each with a cutoff, a Q and a gain that move all the time).
//
// A design per frame (kernels_svf.cpp `moving`) cost 7 ns a frame, band and channel, and the recursion after it waits for
// itself. A lane reaches a filter as a line (the param ramp's 20 ms), and over a short piece of a line a filter's coefficients are
// nearly one too:
//   - a chunk of the call (up to kChunk frames) has kPoints designs a section, one vector's worth: the filter is designed at
//     the last frame of each of its eight segments;
//   - between two of them the six coefficients go in a line, a multiply-add each per frame. No steps, so no zipper noise;
//   - the row is a wavefront (kernels_svf.cpp "Wavefront"): a vector holds four sections of both channels, section i works a
//     frame behind section i − 1 and reads what that one wrote the iteration before. An iteration takes one frame through every
//     section of the row. All sections change segments in the SAME iteration, so section i's segments end i frames earlier in its own
//     time than section 0's: a design may stand at any frame, so each section is designed at its own.
//
// Stability for any inputs, however fast: with g > 0 and k ≥ 0 a section's state goes (ic1, ic2) → A·(ic1, ic2) + B·x with
//   A = [[1 + d1, −b1], [b1, 1 − b2]] = (I − gM)⁻¹(I + gM),  M = [[−k, −1], [1, 0]],
// the Cayley transform of a matrix whose symmetric part is −diag(k, 0) ≤ 0: it never lengthens the state. The coefficients on
// a line between two designs give the same line between their As, and a mean of two such matrices does not lengthen it
// either. So no path of cutoff, Q and gain, and no length of a segment, can make the row ring up.
//
// Everything here is RT-safe: no allocation, bounded loops; plain floats in and out, nothing of the kernel's state.

#include <immintrin.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace pq::dsp::detail::svfglide {

inline constexpr uint32_t kPoints = 8;                    // designs of a section in a chunk
inline constexpr uint32_t kVecs = 4, kSlots = 4 * kVecs;  // sections in a row
inline constexpr uint32_t kChunk = 256, kLeastChunk = 32;  // frames of a chunk: halved as often as a fast input wants it

// ---- the inputs ----------------------------------------------------------------------------------------------------------
// The largest distance of an input from its line, relative to its value: a param ramp's rounding is within 1e-6. (Not more: a filter of
// Q 12 whose cutoff is 1e-5 off its line is -63 dB from itself.)
inline constexpr float kOff = 2e-6f;
// The largest step of an input from one design to the next, relative to its value; of the cutoff at poles of Q 1 (kernels_svf.cpp chunkOf).
inline constexpr float kStep = 0.012f, kDetune = 0.015f;

// Whether the input p (one value a frame) goes in one line from `was`, its value in the frame before, to its last frame: then its value in
// frame t is was + slope · (t + 1). (A NaN at either end is no line.)
inline bool lineOf(const float* p, float was, uint32_t frames, float& slope) noexcept {
  const float last = p[frames - 1], size = std::min(std::fabs(was), std::fabs(last)), by = (last - was) / static_cast<float>(frames);
  slope = by;
  const __m256 sign = _mm256_set1_ps(-0.0f), from = _mm256_set1_ps(was), line = _mm256_set1_ps(by);
  const auto off = [&](uint32_t t, __m256 n) { return _mm256_andnot_ps(sign, _mm256_sub_ps(_mm256_loadu_ps(p + t), _mm256_fmadd_ps(line, n, from))); };
  __m256 at = _mm256_setr_ps(1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f), a = _mm256_setzero_ps(), b = a, c = a, d = a;
  uint32_t t = 0;
  for (; t + 32 <= frames; t += 32, at = _mm256_add_ps(at, _mm256_set1_ps(32.0f))) {
    a = _mm256_max_ps(off(t, at), a);
    b = _mm256_max_ps(off(t + 8, _mm256_add_ps(at, _mm256_set1_ps(8.0f))), b);
    c = _mm256_max_ps(off(t + 16, _mm256_add_ps(at, _mm256_set1_ps(16.0f))), c);
    d = _mm256_max_ps(off(t + 24, _mm256_add_ps(at, _mm256_set1_ps(24.0f))), d);
  }
  for (; t + 8 <= frames; t += 8, at = _mm256_add_ps(at, _mm256_set1_ps(8.0f))) a = _mm256_max_ps(off(t, at), a);
  alignas(32) float f[8];
  _mm256_store_ps(f, _mm256_max_ps(_mm256_max_ps(a, b), _mm256_max_ps(c, d)));
  float worst = 0.0f;
  for (const float v : f) worst = std::max(worst, v);
  for (; t < frames; ++t) worst = std::max(worst, std::fabs(p[t] - (was + by * static_cast<float>(t + 1))));
  return worst <= kOff * size;
}

// ---- the row -------------------------------------------------------------------------------------------------------------
// Where the segments of a chunk end: kPoints iterations, the last one the row's last. Section i's frame there is that − i, within the
// chunk: before its first frame it has not started (−1), after its last one it is done.
struct Grid {
  int32_t end[kPoints];
  uint32_t frames, slots;

  Grid(uint32_t f, uint32_t s) noexcept : frames(f), slots(s) {
    const uint32_t n = (f + kPoints - 1) / kPoints, last = f + s - 2;  // (the skew half before, half after the segments)
    for (uint32_t k = 0; k + 1 < kPoints; ++k) end[k] = static_cast<int32_t>(std::min((k + 1) * n + s / 2 - 1, last));
    end[kPoints - 1] = static_cast<int32_t>(last);
  }
  // The frames of section `slot`'s designs, −1 … frames − 1.
  __forceinline __m256i framesOf(uint32_t slot) const noexcept {
    const __m256i e = _mm256_sub_epi32(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(end)), _mm256_set1_epi32(static_cast<int>(slot)));
    return _mm256_min_epi32(_mm256_max_epi32(e, _mm256_set1_epi32(-1)), _mm256_set1_epi32(static_cast<int>(frames) - 1));
  }
};

// A place the row writes to: what section `from / 2` gives on channel `from % 2`.
struct Tap {
  float* to;
  uint32_t from;
};

struct Row {
  uint32_t slots = 0;  // sections in the row, 1 … kSlots; a mono row has the same in both channels
  const float* x[2] = {};
  Tap taps[2 * kSlots];
  uint32_t numTaps = 0;
  alignas(32) float ic1[kVecs][8], ic2[kVecs][8];
  alignas(32) float c[kPoints + 1][kVecs][6][8];  // d1 b1 b2 m0 h1 h2 before the chunk, and at its points

  uint32_t vecs() const noexcept { return (slots + 3) / 4; }
  // Section `slot`'s coefficient f of channel ch before the first chunk (a still row: all along).
  float& first(uint32_t slot, uint32_t ch, uint32_t f) noexcept { return c[0][slot / 4][f][2 * (slot % 4) + ch]; }

  // The designs of four sections (vector v) at the points: p[section][channel][coefficient].
  __forceinline void put(uint32_t v, const __m256 (&p)[4][2][6]) noexcept {
    for (uint32_t f = 0; f < 6; ++f) {
      __m256 lo[4], hi[4];
      for (uint32_t s = 0; s < 4; ++s) {
        lo[s] = _mm256_unpacklo_ps(p[s][0][f], p[s][1][f]);  // points 0 1 | 4 5, left and right
        hi[s] = _mm256_unpackhi_ps(p[s][0][f], p[s][1][f]);  // 2 3 | 6 7
      }
      const auto pairs = [&](const __m256 (&q)[4], uint32_t k) {
        const __m256d a = _mm256_castps_pd(q[0]), b = _mm256_castps_pd(q[1]), d = _mm256_castps_pd(q[2]), e = _mm256_castps_pd(q[3]);
        const __m256d ab0 = _mm256_unpacklo_pd(a, b), ab1 = _mm256_unpackhi_pd(a, b), de0 = _mm256_unpacklo_pd(d, e), de1 = _mm256_unpackhi_pd(d, e);
        const auto store = [&](uint32_t at, __m256d two) { _mm256_store_ps(c[1 + at][v][f], _mm256_castpd_ps(two)); };
        store(k, _mm256_permute2f128_pd(ab0, de0, 0x20));
        store(k + 1, _mm256_permute2f128_pd(ab1, de1, 0x20));
        store(k + 4, _mm256_permute2f128_pd(ab0, de0, 0x31));
        store(k + 5, _mm256_permute2f128_pd(ab1, de1, 0x31));
      };
      pairs(lo, 0);
      pairs(hi, 2);
    }
  }
};

// The coefficients of a segment: `at` in its last iteration, `by` a frame.
struct Segment {
  alignas(32) float at[kVecs][6][8], by[kVecs][6][8];
};

__forceinline __m256i slotsOf(uint32_t v) noexcept {
  return _mm256_add_epi32(_mm256_setr_epi32(0, 0, 1, 1, 2, 2, 3, 3), _mm256_set1_epi32(static_cast<int>(4 * v)));
}

// Segment k of the grid. A section that ends before the segment does (the last one: section i is done at frames − 1 + i) reaches its
// design there.
__forceinline void segment(const Row& r, const Grid& g, uint32_t k, uint32_t vecs, Segment& s) noexcept {
  const __m256i none = _mm256_set1_epi32(-1), lastFrame = _mm256_set1_epi32(static_cast<int>(g.frames) - 1);
  const auto inside = [&](__m256i t) { return _mm256_min_epi32(_mm256_max_epi32(t, none), lastFrame); };
  for (uint32_t v = 0; v < vecs; ++v) {
    const __m256i i = slotsOf(v), e = _mm256_sub_epi32(_mm256_set1_epi32(g.end[k]), i), to = inside(e);
    const __m256i from = k == 0 ? none : inside(_mm256_sub_epi32(_mm256_set1_epi32(g.end[k - 1]), i));
    const __m256 len = _mm256_cvtepi32_ps(_mm256_sub_epi32(to, from)), one = _mm256_set1_ps(1.0f);
    const __m256 inv = _mm256_and_ps(_mm256_div_ps(one, _mm256_max_ps(len, one)), _mm256_cmp_ps(len, _mm256_setzero_ps(), _CMP_GT_OQ));
    const __m256 past = _mm256_cvtepi32_ps(_mm256_sub_epi32(e, to));
    for (uint32_t f = 0; f < 6; ++f) {
      const __m256 b = _mm256_load_ps(r.c[k + 1][v][f]), by = _mm256_mul_ps(_mm256_sub_ps(b, _mm256_load_ps(r.c[k][v][f])), inv);
      _mm256_store_ps(s.by[v][f], by);
      _mm256_store_ps(s.at[v][f], _mm256_fmadd_ps(past, by, b));
    }
  }
}

// Vector K of V, a recursive struct of named members so that MSVC keeps what it can in registers (kernels_svf.cpp Wave).
template <uint32_t K, uint32_t V, bool kMoves>
struct Vec {
  __m256 ic1, ic2, y;
  Vec<K + 1, V, kMoves> next;

  __forceinline void load(const Row& r) noexcept {
    ic1 = _mm256_load_ps(r.ic1[K]);
    ic2 = _mm256_load_ps(r.ic2[K]);
    y = _mm256_setzero_ps();
    next.load(r);
  }
  __forceinline void save(Row& r) const noexcept {
    _mm256_store_ps(r.ic1[K], ic1);
    _mm256_store_ps(r.ic2[K], ic2);
    next.save(r);
  }
  // One iteration (T): `carry`'s first pair goes into this vector's first section (frame T of x, or what the section before gave the
  // iteration before). kEdge: sections outside their frames keep their states (what they give reaches only such ones).
  template <bool kEdge>
  __forceinline void step(__m256 carry, const Segment& s, __m256 toEnd, int32_t T, int32_t frames, float (&ys)[kVecs][8]) noexcept {
    const __m256 up = _mm256_castpd_ps(_mm256_permute4x64_pd(_mm256_castps_pd(y), _MM_SHUFFLE(2, 1, 0, 3)));
    const __m256 x = _mm256_blend_ps(up, carry, 3);
    next.template step<kEdge>(up, s, toEnd, T, frames, ys);
    const auto c = [&](uint32_t f) {
      const __m256 at = _mm256_load_ps(s.at[K][f]);
      if constexpr (kMoves) return _mm256_fmadd_ps(toEnd, _mm256_load_ps(s.by[K][f]), at);
      else return at;
    };
    // kernels_svf.cpp step<S8>, operation for operation: a still row gives the bits of its sections' own calls.
    const __m256 b1 = c(1);
    const __m256 v = _mm256_sub_ps(x, ic2);
    const __m256 n1 = _mm256_fmadd_ps(b1, v, _mm256_fmadd_ps(c(0), ic1, ic1));
    const __m256 n2 = _mm256_fmadd_ps(c(2), v, _mm256_fmadd_ps(b1, ic1, ic2));
    y = _mm256_fmadd_ps(c(4), _mm256_add_ps(ic1, n1), _mm256_fmadd_ps(c(5), _mm256_add_ps(ic2, n2), _mm256_mul_ps(c(3), x)));
    _mm256_store_ps(ys[K], y);
    if constexpr (kEdge) {
      const __m256i t = _mm256_sub_epi32(_mm256_set1_epi32(T), slotsOf(K));
      const __m256 on = _mm256_castsi256_ps(_mm256_andnot_si256(_mm256_cmpgt_epi32(_mm256_setzero_si256(), t),
                                                                _mm256_cmpgt_epi32(_mm256_set1_epi32(frames), t)));
      ic1 = _mm256_blendv_ps(ic1, n1, on);
      ic2 = _mm256_blendv_ps(ic2, n2, on);
    } else {
      ic1 = n1;
      ic2 = n2;
    }
  }
};
template <uint32_t V, bool kMoves>
struct Vec<V, V, kMoves> {
  __forceinline void load(const Row&) noexcept {}
  __forceinline void save(Row&) const noexcept {}
  template <bool kEdge>
  __forceinline void step(__m256, const Segment&, __m256, int32_t, int32_t, float (&)[kVecs][8]) noexcept {}
};

// Frames t0 … t0 + g.frames − 1 of the call through the row.
template <uint32_t V, bool kMoves>
__declspec(noinline) void runRow(Row& r, const Grid& g, uint32_t t0) noexcept {
  Vec<0, V, kMoves> vec;
  vec.load(r);
  const float *const xa = r.x[0] + t0, *const xb = r.x[1] + t0;
  const int32_t frames = static_cast<int32_t>(g.frames), fill = static_cast<int32_t>(g.slots) - 1;
  const uint32_t numTaps = r.numTaps;
  Tap taps[2 * kSlots];
  for (uint32_t i = 0; i < numTaps; ++i) taps[i] = {r.taps[i].to + t0, r.taps[i].from};
  alignas(32) float ys[kVecs][8] = {};
  const float* const y = ys[0];
  Segment s;
  if constexpr (!kMoves)
    for (uint32_t v = 0; v < V; ++v)
      for (uint32_t f = 0; f < 6; ++f) _mm256_store_ps(s.at[v][f], _mm256_load_ps(r.c[0][v][f]));
  int32_t T = 0;
  for (uint32_t k = kMoves ? 0 : kPoints - 1; k < kPoints; ++k) {
    const int32_t end = g.end[k];
    if (end < T) continue;
    if constexpr (kMoves) segment(r, g, k, V, s);
    __m256 toEnd = _mm256_set1_ps(static_cast<float>(T - end));  // (counts up to 0: exact)
    const __m256 one = _mm256_set1_ps(1.0f);
    const auto frame = [&](auto edge) {
      constexpr bool kEdge = decltype(edge)::value;
      __m256 x = _mm256_setzero_ps();
      bool plays = !kEdge || T < frames;  // (variables: MSVC's C4127 for a condition that one of the two makes constant)
      if (plays) x = _mm256_castps128_ps256(_mm_unpacklo_ps(_mm_load_ss(xa + T), _mm_load_ss(xb + T)));
      vec.template step<kEdge>(x, s, toEnd, T, frames, ys);
      for (uint32_t i = 0; i < numTaps; ++i) {
        const int32_t t = T - static_cast<int32_t>(taps[i].from / 2);
        plays = !kEdge || (t >= 0 && t < frames);
        if (plays) taps[i].to[t] = y[taps[i].from];
      }
      toEnd = _mm256_add_ps(toEnd, one);
      ++T;
    };
    while (T <= end && T < fill) frame(std::true_type{});
    while (T <= end && T < frames) frame(std::false_type{});
    while (T <= end) frame(std::true_type{});
  }
  vec.save(r);
}

inline void run(Row& r, const Grid& g, uint32_t t0, bool moves) noexcept {
  using Fn = void (*)(Row&, const Grid&, uint32_t) noexcept;
  static constexpr Fn kFns[2][kVecs] = {{&runRow<1, false>, &runRow<2, false>, &runRow<3, false>, &runRow<4, false>},
                                        {&runRow<1, true>, &runRow<2, true>, &runRow<3, true>, &runRow<4, true>}};
  kFns[moves ? 1 : 0][r.vecs() - 1](r, g, t0);
}

}  // namespace pq::dsp::detail::svfglide
