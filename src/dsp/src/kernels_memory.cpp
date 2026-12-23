// Memory atoms (SPEC §7.2): z1, delay lines (linear / cubic Hermite / allpass reads; delay_fade's gliding and
// crossfading read heads), sample&hold, latch.
// Semantics are documented in pq/dsp/atoms.h.

#include <cstring>

#include "kernels_common.h"

namespace pq::dsp::detail {
namespace {

// z1: a one-frame shift, so it is a copy for both lane counts (vectorised by memcpy).
struct Z1 {
  static constexpr uint32_t kSpec = 1;
  template <class S, uint32_t SM>
  static void run(const KernelArgs& a) noexcept {  // RT-safe
    if (a.frames == 0) return;
    auto& st = *static_cast<Z1State*>(a.state);
    constexpr uint32_t L = S::kW;
    float* out = a.out[0];
    const float* x = a.in[0];
    std::memcpy(out, st.last, L * sizeof(float));
    if constexpr (splBit(SM, 0)) {
      for (uint32_t f = 1; f < a.frames; ++f) std::memcpy(out + f * L, x, L * sizeof(float));
      std::memcpy(st.last, x, L * sizeof(float));
    } else {
      std::memcpy(out + L, x, (a.frames - 1) * L * sizeof(float));
      std::memcpy(st.last, x + (a.frames - 1) * L, L * sizeof(float));
    }
  }
};

// z1 split for feedback loops scheduled per sample: read (emit the stored value) at the start of the sample,
// write (store the input) at the end.
struct Z1Read {
  static constexpr uint32_t kSpec = 0;
  template <class S, uint32_t SM>
  static void run(const KernelArgs& a) noexcept {  // RT-safe
    const auto& st = *static_cast<const Z1State*>(a.state);
    for (uint32_t f = 0; f < a.frames; ++f) std::memcpy(a.out[0] + f * S::kW, st.last, S::kW * sizeof(float));
  }
};
struct Z1Write {
  static constexpr uint32_t kSpec = 1;
  template <class S, uint32_t SM>
  static void run(const KernelArgs& a) noexcept {  // RT-safe
    if (a.frames == 0) return;
    auto& st = *static_cast<Z1State*>(a.state);
    const float* x = splBit(SM, 0) ? a.in[0] : a.in[0] + static_cast<size_t>(a.frames - 1) * S::kW;
    std::memcpy(st.last, x, S::kW * sizeof(float));
  }
};

enum class Interp { Linear, Cubic, Allpass, Whole };

// Minimum delay per read type: every tap must be at least one sample old (so `x` is a delayed input and a
// feedback loop through a delay line is legal): linear ≥ 1, cubic ≥ 1 (DT.2: in [1, 2) it reads linearly between
// the taps 1 and 2 samples old, since its 4-point read's newest tap is one sample newer than the interpolated pair;
// at 2 both give x[n − 2]), allpass ≥ 1.5 (fraction kept in [0.5, 1.5) with the newest tap ≥ 1 sample old).
template <Interp K>
constexpr float kMinDelay = K == Interp::Allpass ? 1.5f : 1.0f;

// Ring-buffer offsets: frame `pos` (wrapped by mask) of this lane. The ring is frame-major with L lanes.
template <class S>
inline typename S::I ringIndex(typename S::I pos, typename S::I mask, typename S::I lane) noexcept {  // RT-safe
  if constexpr (S::kW == 8) return S::addi(S::template slli<3>(S::andi(pos, mask)), lane);
  else return S::andi(pos, mask);
}

// 4-point, 3rd-order Hermite (Catmull-Rom) between x0 (t = 0) and x1 (t = 1): simd.h's.
using simd::cubic4;

// One delayed read. `pos` = ring frame of the sample being produced (its own input is never read); `rix`
// maps a frame position to a ring float index (lane-interleaved for voice groups, plain for mono).
// kAge (8-lane rings with a lane younger than the longest tap, DelayState::start): a tap `k` frames old reads 0
// where k > age (frames of the lane's valid history), bit for bit what a zeroed ring would give.
template <class S, Interp K, bool kAge = false, class RingIndex>
inline typename S::F delayTap(const float* ring, typename S::I pos, typename S::F dIn, float maxDelay,
                              RingIndex rix, typename S::F& y1, typename S::I age = {}) noexcept {  // RT-safe
  const auto one = S::seti(1);
  // Tap `k` frames old (k as a vector of distances): valid iff k ≤ age.
  auto tap = [&](typename S::I k) noexcept {
    const auto x = S::gather(ring, rix(S::subi(pos, k)));
    if constexpr (kAge) return S::andnot(S::asF(S::gti(k, age)), x);
    else return x;
  };
  // max(d, min) returns min for NaN.
  const auto d = S::min(S::max(dIn, S::set(kMinDelay<K>)), S::set(maxDelay));
  // FD.6 delay_whole: the nearest whole sample (⌊d + 0.5⌋ ≥ 1; at most ⌊max⌋ + 1, the linear read's older tap), one tap.
  if constexpr (K == Interp::Whole) {
    return tap(S::truncToInt(S::floor(S::add(d, S::set(0.5f)))));
  } else {
  const auto fl = S::floor(d);
  auto fr = S::sub(d, fl);
  auto n = S::truncToInt(fl);
  if constexpr (K == Interp::Linear) {
    const auto x0 = tap(n);
    const auto x1 = tap(S::addi(n, one));
    return S::fma(fr, S::sub(x1, x0), x0);
  } else if constexpr (K == Interp::Cubic) {
    // Below 2 samples (n = 1) xm1 is the frame being produced (written by the atom, stale for a split read): its
    // Hermite result is discarded for the linear read between x0 and x1 (one compare and a blend per sample).
    const auto xm1 = tap(S::subi(n, one));
    const auto x0 = tap(n);
    const auto x1 = tap(S::addi(n, one));
    const auto x2 = tap(S::addi(n, S::seti(2)));
    return S::select(S::lt(d, S::set(2.0f)), S::fma(fr, S::sub(x1, x0), x0), cubic4<S>(xm1, x0, x1, x2, fr));
  } else {
    // First-order allpass y = c·(x0 − y1) + x1, c = (1 − Δ)/(1 + Δ), with Δ kept in [0.5, 1.5): if fr < 0.5,
    // borrow one sample from the integer part.
    const auto low = S::lt(fr, S::set(0.5f));
    fr = S::add(fr, S::band(low, S::set(1.0f)));
    n = S::addi(n, S::asI(low));  // −1 where low
    const auto x0 = tap(n);
    const auto x1 = tap(S::addi(n, one));
    const auto c = S::div(S::sub(S::set(1.0f), fr), S::add(S::set(1.0f), fr));
    const auto y = S::fma(c, S::sub(x0, y1), x1);
    y1 = y;
    return y;
  }
  }
}

// 8-lane rings (DelayState::start): the smallest writePos − start over the lanes, and the clamp that keeps every
// lane's history ≤ capacity frames (so the uint32 difference never wraps; history beyond the ring is gone anyway).
inline uint32_t youngestAge(const DelayState& st, uint32_t w) noexcept {  // RT-safe
  const __m256i age = _mm256_sub_epi32(_mm256_set1_epi32(static_cast<int32_t>(w)),
                                       _mm256_loadu_si256(reinterpret_cast<const __m256i*>(st.start)));
  __m128i m = _mm_min_epu32(_mm256_castsi256_si128(age), _mm256_extracti128_si256(age, 1));
  m = _mm_min_epu32(m, _mm_shuffle_epi32(m, _MM_SHUFFLE(1, 0, 3, 2)));
  m = _mm_min_epu32(m, _mm_shuffle_epi32(m, _MM_SHUFFLE(2, 3, 0, 1)));
  return static_cast<uint32_t>(_mm_cvtsi128_si32(m));
}
inline void clampStart(DelayState& st) noexcept {  // RT-safe
  const __m256i w = _mm256_set1_epi32(static_cast<int32_t>(st.writePos));
  __m256i* sp = reinterpret_cast<__m256i*>(st.start);
  const __m256i age = _mm256_min_epu32(_mm256_sub_epi32(w, _mm256_loadu_si256(sp)),
                                       _mm256_set1_epi32(static_cast<int32_t>(st.capacity)));
  _mm256_storeu_si256(sp, _mm256_sub_epi32(w, age));
}

// Delay line kernels. The atom (kRead && kWrite) writes then reads each frame; the split kernels, for feedback
// loops scheduled per sample (atoms.h), do one each. Inputs: atom (x, delay); read (delay); write (x).
template <Interp K, bool kRead, bool kWrite>
struct Delay {
  static constexpr uint32_t kSpec = kRead && kWrite ? 2 : 1;
  // A mono chunk of 8 frames whose times share their whole part: every tap of consecutive frames is one run of ring
  // floats. `r` = the oldest tap of the first frame (kBack frames beyond the whole part), kSpan the floats all taps
  // cover; `linear` = the cubic's read below 2 samples. delayTap's arithmetic, so its bits.
  static constexpr uint32_t kBack = K == Interp::Whole ? 0 : K == Interp::Linear ? 1 : 2;
  static constexpr uint32_t kSpan = 8 + kBack + (K == Interp::Cubic ? 1 : 0);
  static void chunk8(const float* r, S8::F fr, bool linear, float* out) noexcept {  // RT-safe
    if constexpr (K == Interp::Whole) {
      S8::store(out, S8::load(r));
    } else if constexpr (K == Interp::Linear) {
      const auto x1 = S8::load(r), x0 = S8::load(r + 1);
      S8::store(out, S8::fma(fr, S8::sub(x1, x0), x0));
    } else {
      const auto x2 = S8::load(r), x1 = S8::load(r + 1), x0 = S8::load(r + 2);
      S8::store(out, linear ? S8::fma(fr, S8::sub(x1, x0), x0) : cubic4<S8>(S8::load(r + 3), x0, x1, x2, fr));
    }
  }
  // AQ.24: a mono chunk of 8 frames whose whole parts are n or n + 1 (`far`: a mask of the latter): two runs of ring
  // floats one apart, blended per frame. `r` = the ring float n + kBack + 1 frames older than the first one.
  static void moving8(const float* r, S8::F far, S8::F d, S8::F fr, float* out) noexcept {  // RT-safe
    const auto l0 = S8::load(r), l1 = S8::load(r + 1);
    if constexpr (K == Interp::Whole) {
      S8::store(out, S8::select(far, l0, l1));
    } else {
      const auto l2 = S8::load(r + 2);
      const auto a = S8::select(far, l0, l1), b = S8::select(far, l1, l2);
      if constexpr (K == Interp::Linear) {
        S8::store(out, S8::fma(fr, S8::sub(a, b), b));
      } else {
        const auto l3 = S8::load(r + 3), l4 = S8::load(r + 4);
        const auto x0 = S8::select(far, l2, l3), xm1 = S8::select(far, l3, l4);
        S8::store(out, S8::select(S8::lt(d, S8::set(2.0f)), S8::fma(fr, S8::sub(b, x0), x0), cubic4<S8>(xm1, x0, b, a, fr)));
      }
    }
  }
  template <class S, uint32_t SM>
  static void run(const KernelArgs& a) noexcept {  // RT-safe
    auto& st = *static_cast<DelayState*>(a.state);
    constexpr uint32_t L = S::kW;
    constexpr uint32_t kD = kWrite ? 1 : 0;  // input index of the delay time
    if (st.lanes != L) {  // state initialised for the other lane count: never touch the ring
      if constexpr (kRead) std::memset(a.out[0], 0, static_cast<size_t>(a.frames) * L * sizeof(float));
      return;
    }
    float* ring = st.ring();
    uint32_t w = st.writePos;
    uint32_t f = 0;
    if constexpr (!kRead) {
      const In<S, splBit(SM, 0)> x(a.in[0]);
      if constexpr (L == 1) {  // AQ.24: 8 frames per store (a chunk that reaches the ring's end: frame by frame)
        for (; f + 8 <= a.frames; f += 8, w += 8) {
          const uint32_t wpos = w & st.mask;
          if (wpos + 8 <= st.capacity) S8::store(ring + wpos, splBit(SM, 0) ? S8::set(a.in[0][0]) : S8::load(a.in[0] + f));
          else for (uint32_t k = 0; k < 8; ++k) S::store(ring + ((w + k) & st.mask), x.at(f + k));
        }
      }
      for (; f < a.frames; ++f, ++w) S::store(ring + static_cast<size_t>(w & st.mask) * L, x.at(f));
      st.writePos = w;
      if constexpr (L == 8) clampStart(st);
    } else {
      float* out = a.out[0];
      auto y1 = S::load(st.apY1);
      if constexpr (S::kW == 1 && K != Interp::Allpass) {
        // Mono linear/cubic/whole reads have no recurrence and every tap is ≥ 1 sample old, so a chunk of 8 inputs
        // can be written first and the 8 outputs read with gathers, one frame per AVX2 lane (the ring has 10
        // frames of headroom for the samples written ahead). Allpass keeps its per-sample recurrence (y1). SW.2: a
        // split read (no write; a sub-blocked feedback loop's taps are at least its sub-block old) reads the same way.
        const auto mask8 = S8::seti(static_cast<int32_t>(st.mask));
        const auto rix8 = [mask8](S8::I p) noexcept { return S8::andi(p, mask8); };
        S8::F unusedY1 = S8::zero();
        // SW.2 (SW-B-13): a Spl time is block-invariant: its clamp, whole part and fraction once per call, and the
        // taps of 8 consecutive frames are consecutive ring floats, so each is one plain load instead of a gather
        // (a chunk whose taps straddle the ring's end gathers). The same arithmetic as delayTap, so the same bits.
        [[maybe_unused]] uint32_t nTap = 0;
        [[maybe_unused]] S8::F frV = S8::zero();
        [[maybe_unused]] bool linearOnly = false;
        if constexpr (splBit(SM, kD)) {
          const auto d = S8::min(S8::max(S8::set(a.in[kD][0]), S8::set(kMinDelay<K>)), S8::set(st.maxDelay));
          if constexpr (K == Interp::Whole) {
            nTap = static_cast<uint32_t>(_mm256_cvtsi256_si32(S8::truncToInt(S8::floor(S8::add(d, S8::set(0.5f))))));
          } else {
            const auto fl = S8::floor(d);
            frV = S8::sub(d, fl);
            nTap = static_cast<uint32_t>(_mm256_cvtsi256_si32(S8::truncToInt(fl)));
            linearOnly = K == Interp::Cubic && _mm256_cvtss_f32(d) < 2.0f;
          }
        }
        for (; f + 8 <= a.frames; f += 8, w += 8) {
          if constexpr (splBit(SM, kD)) {
            // AQ.24: the chunks up to the next end of the ring (either head's), without a wrap test each.
            const uint32_t wpos = w & st.mask, s0 = (w - nTap - kBack) & st.mask;
            uint32_t n = std::min(a.frames - f, s0 + kSpan <= st.capacity ? st.capacity - s0 - (kSpan - 8) : 0u);
            if constexpr (kWrite) n = std::min(n, st.capacity - wpos);
            n &= ~7u;
            if (n > 8) {
              const float* r = ring + s0;
              [[maybe_unused]] float* to = ring + wpos;
              for (uint32_t k = 0; k < n; k += 8) {
                if constexpr (kWrite) S8::store(to + k, splBit(SM, 0) ? S8::set(a.in[0][0]) : S8::load(a.in[0] + f + k));
                chunk8(r + k, frV, linearOnly, out + f + k);
              }
              f += n - 8, w += n - 8;  // (the loop's own step adds the last 8)
              continue;
            }
          }
          if constexpr (kWrite) {
            const uint32_t wpos = w & st.mask;
            if constexpr (splBit(SM, 0)) {
              if (wpos + 8 <= st.capacity) S8::store(ring + wpos, S8::set(a.in[0][0]));
              else for (uint32_t k = 0; k < 8; ++k) ring[(w + k) & st.mask] = a.in[0][0];
            } else {
              if (wpos + 8 <= st.capacity) S8::store(ring + wpos, S8::load(a.in[0] + f));
              else for (uint32_t k = 0; k < 8; ++k) ring[(w + k) & st.mask] = a.in[0][f + k];
            }
          }
          if constexpr (splBit(SM, kD)) {
            const uint32_t s0 = (w - nTap - kBack) & st.mask;  // the oldest tap of the chunk's first frame
            if (s0 + kSpan <= st.capacity) {
              chunk8(ring + s0, frV, linearOnly, out + f);
              continue;
            }
          } else {
            // AQ.24: a time that moves slowly (an LFO's, a glide's, nearly any time inside an oversampled loop) keeps its
            // whole part over most chunks, which then read like a Spl one; one that moves by less than a sample over 8
            // frames has two neighbouring whole parts at most (moving8). A faster one gathers, as does a chunk that
            // straddles the ring's end.
            const auto d = S8::min(S8::max(S8::load(a.in[kD] + f), S8::set(kMinDelay<K>)), S8::set(st.maxDelay));
            const auto fl = S8::floor(K == Interp::Whole ? S8::add(d, S8::set(0.5f)) : d);
            const auto n = S8::truncToInt(fl);
            const int32_t n0 = _mm256_cvtsi256_si32(n);
            if (_mm256_movemask_epi8(S8::eqi(n, _mm256_broadcastd_epi32(_mm256_castsi256_si128(n)))) == -1) {
              const uint32_t s0 = (w - static_cast<uint32_t>(n0) - kBack) & st.mask;
              if (s0 + kSpan <= st.capacity) {
                chunk8(ring + s0, S8::sub(d, fl), n0 < 2, out + f);
                continue;
              }
            }
            const int32_t lo = std::min(n0, _mm256_extract_epi32(n, 7));
            const auto step = S8::subi(n, S8::seti(lo));
            if (_mm256_testz_si256(step, S8::seti(~1)) != 0) {
              const uint32_t s0 = (w - static_cast<uint32_t>(lo) - kBack - 1) & st.mask;
              if (s0 + kSpan + 1 <= st.capacity) {
                moving8(ring + s0, S8::asF(S8::template slli<31>(step)), d, S8::sub(d, fl), out + f);
                continue;
              }
            }
          }
          const auto dIn = splBit(SM, kD) ? S8::set(a.in[kD][0]) : S8::load(a.in[kD] + f);
          const auto pos = S8::addi(S8::seti(static_cast<int32_t>(w)), S8::laneIndex());
          S8::store(out + f, delayTap<S8, K>(ring, pos, dIn, st.maxDelay, rix8, unusedY1));
        }
      }
      const auto mask = S::seti(static_cast<int32_t>(st.mask));
      const auto lane = S::laneIndex();
      const auto rix = [mask, lane](typename S::I p) noexcept { return ringIndex<S>(p, mask, lane); };
      const In<S, splBit(SM, kD)> delay(a.in[kD]);
      if constexpr (L == 8) {
        // A lane younger than the longest tap (floor(maxDelay) + 2 frames; after its O(1) reset): taps older than
        // its history read 0 (age = w − start per lane, see delayTap). Only the first frames after a note-on.
        if (youngestAge(st, w) < static_cast<uint32_t>(st.maxDelay) + 2u) {
          const auto start = S::loadi(reinterpret_cast<const int32_t*>(st.start));
          for (; f < a.frames; ++f, ++w) {
            if constexpr (kWrite) {
              const In<S, splBit(SM, 0)> x(a.in[0]);
              S::store(ring + static_cast<size_t>(w & st.mask) * L, x.at(f));
            }
            const auto pos = S::seti(static_cast<int32_t>(w));
            S::store(out + f * L, delayTap<S, K, true>(ring, pos, delay.at(f), st.maxDelay, rix, y1, S::subi(pos, start)));
          }
        }
      }
      // Steady state (and mono rings): every tap is inside the history.
      for (; f < a.frames; ++f, ++w) {
        if constexpr (kWrite) {
          const In<S, splBit(SM, 0)> x(a.in[0]);
          S::store(ring + static_cast<size_t>(w & st.mask) * L, x.at(f));
        }
        const auto pos = S::seti(static_cast<int32_t>(w));
        S::store(out + f * L, delayTap<S, K>(ring, pos, delay.at(f), st.maxDelay, rix, y1));
      }
      if constexpr (kWrite) {
        st.writePos = w;
        if constexpr (L == 8) clampStart(st);
      }
      S::store(st.apY1, y1);
    }
  }
};

// ---- delay_fade (DT.2): a cubic delay line whose read head never jumps ------------------------------------------
// Semantics in pq/dsp/atoms.h. Per lane: a step of the time glides the head there over G frames (G = the fade length
// for a param-rate time, 1 for an audio-rate one) when that keeps the pitch within an octave (a glide of Δ samples
// over G frames reads at rate 1 − Δ/G: −G ≤ Δ ≤ G/2); a larger step crossfades a second head (frozen at the old
// time) out and the main head, at the new time, in (equal power, `fade` frames). A step that arrives during a fade
// and cannot glide waits for the fade's end.
// DT.4 Repitch (the `crossfade` input < 0.5, per lane): no step crossfades; every change glides the head from where it
// is, with the velocity it has, to the new time along a cubic Hermite that arrives at rest (pitch continuous, a tape
// bend), over N = |Δ|·2 frames for a longer time (the read rate dips to 1/4 at most: two octaves down) or |Δ|/2 for a
// shorter one (4×: two octaves up), at least G and at most kMaxGlideFades fades (1 s at 30 ms: a longer jump bends
// further). The carried velocity is clamped to [0, 3Δ] (the Hermite's monotone range): the head never passes the
// time nor turns back first. A switch between the modes converts a running glide (crossfade → repitch: the linear glide
// becomes a Hermite to the same end; repitch → crossfade: the head stops where it is, and the crossfade rule moves it).
//
// Cost: at rest (every lane's head at its time, no fade) one compare per lane and block, then the plain cubic delay
// kernel (Delay<Cubic>) with the heads as a Spl time; an audio-rate time whose every per-sample step stays inside
// the octave bound is the plain kernel after one vector pass over the time. Only while a head glides or fades does a
// per-frame loop run, and the second read only while a fade runs.

// sin(π/2 · p) on [0, 1] (the equal-power gain): an odd polynomial fitted with f(0) = 0 and f(1) = 1 exact, max error
// 7e-7 (cos(π/2 · p) = f(1 − p)).
template <class S>
inline typename S::F fadeGain(typename S::F p) noexcept {  // RT-safe
  const auto p2 = S::mul(p, p);
  auto r = S::fma(p2, S::set(-0.004322588169388242f), S::set(0.07941835328081738f));
  r = S::fma(p2, r, S::set(-0.6458860910721176f));
  r = S::fma(p2, r, S::set(1.5707903259606883f));
  return S::mul(p, r);
}

// The read kernels' clamp (delayTap): [1, maxDelay], NaN → 1.
template <class S>
inline typename S::F clampFadeDelay(typename S::F v, float maxDelay) noexcept {  // RT-safe
  return S::min(S::max(v, S::set(kMinDelay<Interp::Cubic>)), S::set(maxDelay));
}

// DT.4: a Repitch glide lasts at most this many fades (1 s at the Delay Tap's 30 ms).
constexpr float kMaxGlideFades = 100.0f / 3.0f;

// Inputs: atom (x, time, fade, crossfade); read (time, fade, crossfade). `fade` (frames) and `crossfade` are Spl.
template <bool kWrite>
struct DelayFade {
  static constexpr uint32_t kSpec = kWrite ? 2 : 1;
  template <class S, uint32_t SM>
  static void run(const KernelArgs& a) noexcept {  // RT-safe
    using F = typename S::F;
    using Plain = Delay<Interp::Cubic, true, kWrite>;
    constexpr uint32_t L = S::kW;
    constexpr uint32_t kT = kWrite ? 1 : 0;  // input index of the time
    constexpr bool kSplT = splBit(SM, kT);
    auto& st = *static_cast<DelayState*>(a.state);
    if (st.lanes != L || a.frames == 0) {  // the other lane count's state (Plain writes zeros), or nothing to do
      Plain::template run<S, SM>(a);
      return;
    }
    const float maxD = st.maxDelay;
    const F zero = S::zero(), one = S::set(1.0f);
    const In<S, kSplT> time(a.in[kT]);
    // The fade's length in whole frames, at least 1 (NaN → 1).
    const F fadeLen = S::floor(S::min(S::max(S::load(a.in[kT + 1]), one), S::set(16777216.0f)));
    const F glideLen = kSplT ? fadeLen : one;
    F tgt = S::load(st.fdTarget), end = S::load(st.fdEnd), inc = S::load(st.fdInc), rem = S::load(st.fdRem);
    F old = S::load(st.fdOld), frem = S::load(st.fdFadeRem), flen = S::load(st.fdFadeLen);
    F d2 = S::load(st.fdD2), d3 = S::load(st.fdD3), il = S::load(st.fdInvLen);
    // DT.4: the Repitch lanes (crossfade < 0.5; NaN → Crossfade), and a mode change's conversion of a running glide.
    const F rp = S::lt(S::load(a.in[kT + 2]), S::set(0.5f));
    {
      const F wasRp = S::ne(S::load(st.fdRepitch), zero);
      const F gliding = S::gt(rem, zero);
      const F toR = S::band(S::andnot(wasRp, rp), gliding), toX = S::band(S::andnot(rp, wasRp), gliding);
      if (S::any(S::bor(toR, toX))) {
        // → Repitch: the linear glide (velocity inc, Δ = inc·rem left) becomes the Hermite with m0 = Δ: d2 = −2Δ, d3 = Δ.
        const F dl = S::mul(inc, rem);
        d2 = S::select(toR, S::mul(dl, S::set(-2.0f)), d2);
        d3 = S::select(toR, dl, d3);
        il = S::select(toR, S::div(one, S::max(rem, one)), il);
        // → Crossfade: the head stops where it is (the crossfade rule then moves it to the time).
        const F u = S::mul(rem, il);
        const F here = S::fma(S::mul(u, u), S::fma(u, d3, d2), end);
        end = S::select(toX, here, end);
        rem = S::select(toX, zero, rem);
        inc = S::andnot(S::bor(toR, toX), inc);
      }
      S::store(st.fdRepitch, S::band(rp, one));
    }
    // A lane's first frame: its head starts at its time.
    const F first = clampFadeDelay<S>(time.at(0), maxD);
    const F fresh = S::eq(S::load(st.fdStarted), zero);
    if (S::any(fresh)) {
      tgt = S::select(fresh, first, tgt);
      end = S::select(fresh, first, end);
      S::store(st.fdStarted, S::select(fresh, one, S::load(st.fdStarted)));
    }
    auto storeHeads = [&]() noexcept {
      S::store(st.fdTarget, tgt), S::store(st.fdEnd, end), S::store(st.fdInc, inc), S::store(st.fdRem, rem);
      S::store(st.fdOld, old), S::store(st.fdFadeRem, frem), S::store(st.fdFadeLen, flen);
      S::store(st.fdD2, d2), S::store(st.fdD3, d3), S::store(st.fdInvLen, il);
    };
    // At rest: every lane's head at its time and no fade.
    const F rest = S::band(S::band(S::eq(rem, zero), S::eq(frem, zero)), S::eq(end, tgt));
    if (!S::any(S::bnot(rest))) {
      if constexpr (kSplT) {
        if (!S::any(S::ne(first, tgt))) {  // the time did not move: the plain read at the heads
          alignas(32) float heads[8];
          S::store(heads, end);
          const float* ins[4] = {a.in[0], a.in[1], a.in[2], kWrite ? a.in[3] : nullptr};
          ins[kT] = heads;
          KernelArgs b = a;
          b.in = ins;
          Plain::template run<S, SM>(b);
          storeHeads();
          return;
        }
      } else {  // audio rate: the plain read when every step stays inside the octave bound (a glide of one frame)
        F prev = tgt, bad = zero;
        for (uint32_t f = 0; f < a.frames; ++f) {
          const F v = clampFadeDelay<S>(time.at(f), maxD);
          const F d = S::sub(v, prev);
          bad = S::bor(bad, S::bor(S::gt(d, S::set(0.5f)), S::lt(d, S::set(-1.0f))));
          prev = v;
        }
        if (!S::any(bad)) {
          Plain::template run<S, SM>(a);
          tgt = end = prev;
          storeHeads();
          return;
        }
      }
    }
    // Moving: per frame (as Delay's general path; an 8-lane ring honours every lane's age).
    float* ring = st.ring();
    uint32_t w = st.writePos;
    const auto mask = S::seti(static_cast<int32_t>(st.mask));
    const auto lane = S::laneIndex();
    const auto rix = [mask, lane](typename S::I p) noexcept { return ringIndex<S>(p, mask, lane); };
    typename S::I start{};
    if constexpr (L == 8) start = S::loadi(reinterpret_cast<const int32_t*>(st.start));
    F unusedY1 = zero;
    auto read = [&](F d, typename S::I pos) noexcept {
      if constexpr (L == 8) return delayTap<S, Interp::Cubic, true>(ring, pos, d, maxD, rix, unusedY1, S::subi(pos, start));
      else return delayTap<S, Interp::Cubic>(ring, pos, d, maxD, rix, unusedY1);
    };
    const F halfGlide = S::mul(glideLen, S::set(0.5f)), negGlide = S::neg(glideLen);
    const F maxLen = S::floor(S::mul(fadeLen, S::set(kMaxGlideFades)));
    float* out = a.out[0];
    // The lanes' modes (modes 0: all Crossfade — DT.2's work only, no Hermite; 1: all Repitch — no glide-or-fade test; 2:
    // mixed, both and a select).
    const int modes = !S::any(rp) ? 0 : !S::any(S::bnot(rp)) ? 1 : 2;  // (loop-invariant: the branches below predict)
    for (uint32_t f = 0; f < a.frames; ++f, ++w) {
      if constexpr (kWrite) {
        const In<S, splBit(SM, 0)> x(a.in[0]);
        S::store(ring + static_cast<size_t>(w & st.mask) * L, x.at(f));
      }
      const F v = clampFadeDelay<S>(time.at(f), maxD);
      const F changed = S::ne(v, tgt);
      tgt = v;
      const F fadeIdle = S::eq(frem, zero);
      const F moved = S::ne(end, tgt);
      // Crossfade lanes: a new time, or one that waited for a fade to end.
      const F want = modes == 1 ? zero : S::andnot(rp, S::band(moved, S::bor(changed, fadeIdle)));
      // Repitch lanes: a new time glides from where the head is, with its velocity (u = rem / len: 1 → 0).
      const F wantR = modes == 0 ? zero : S::band(rp, moved);
      if (modes != 0 && S::any(wantR)) {
        const F u = S::mul(rem, il);
        const F cur = S::fma(S::mul(u, u), S::fma(u, d3, d2), end);
        const F vel = S::mul(S::neg(S::mul(il, u)), S::fma(S::mul(u, S::set(3.0f)), d3, S::add(d2, d2)));  // per frame
        const F delta = S::sub(tgt, cur);
        const F up = S::gt(delta, zero);
        const F n = S::floor(S::min(S::max(S::mul(S::abs(delta), S::select(up, S::set(2.0f), S::set(0.5f))), glideLen), maxLen));
        const F lim = S::mul(delta, S::set(3.0f));
        const F m0 = S::min(S::max(S::mul(vel, n), S::min(lim, zero)), S::max(lim, zero));
        d2 = S::select(wantR, S::fma(delta, S::set(-3.0f), m0), d2);
        d3 = S::select(wantR, S::fnma(one, m0, S::add(delta, delta)), d3);
        il = S::select(wantR, S::div(one, n), il);
        rem = S::select(wantR, n, rem);
        end = S::select(wantR, tgt, end);
      }
      if (modes != 1 && S::any(want)) {
        const F cur = S::fnma(inc, rem, end);  // the head's last position
        const F delta = S::sub(tgt, cur);
        const F glide = S::band(want, S::band(S::le(delta, halfGlide), S::ge(delta, negGlide)));
        const F fade = S::andnot(glide, S::band(want, fadeIdle));
        end = S::select(S::bor(glide, fade), tgt, end);
        inc = S::select(glide, S::div(delta, glideLen), S::andnot(fade, inc));
        rem = S::select(glide, glideLen, S::andnot(fade, rem));
        old = S::select(fade, cur, old);
        frem = S::select(fade, fadeLen, frem);
        flen = S::select(fade, fadeLen, flen);
      }
      rem = S::max(S::sub(rem, one), zero);
      const auto pos = S::seti(static_cast<int32_t>(w));
      F head = S::fnma(inc, rem, end);
      if (modes != 0) {
        const F ur = S::mul(rem, il);
        head = S::select(rp, S::fma(S::mul(ur, ur), S::fma(ur, d3, d2), end), head);
      }
      F y = read(head, pos);
      const F fading = S::gt(frem, zero);
      if (S::any(fading)) {
        frem = S::max(S::sub(frem, one), zero);
        const F p = S::div(S::sub(flen, frem), S::max(flen, one));  // 1/len … 1
        const F yo = read(old, pos);
        y = S::select(fading, S::fma(fadeGain<S>(p), y, S::mul(fadeGain<S>(S::sub(one, p)), yo)), y);
      }
      S::store(out + static_cast<size_t>(f) * L, y);
    }
    if constexpr (kWrite) {
      st.writePos = w;
      if constexpr (L == 8) clampStart(st);
    }
    storeHeads();
  }
};

// ---- FD.1b: the run-time tap age of a split delay read (pq/dsp/atoms.h findDelayAge has the contract) -------------
// The smallest and largest delay a 1-lane read kernel would take from `frames` values of its time input (one value for
// a Spl), clamped exactly as delayTap clamps them (NaN → the minimum delay).
struct TimeSpan {
  float lo, hi;
};
template <Interp K>
inline TimeSpan timeSpan(const float* p, bool spl, uint32_t frames, float maxDelay) noexcept {  // RT-safe
  const __m256 lo8 = _mm256_set1_ps(kMinDelay<K>), hi8 = _mm256_set1_ps(maxDelay);
  auto clamp1 = [&](float v) noexcept {
    return S1::f0(S1::min(S1::max(S1::set(v), S1::set(kMinDelay<K>)), S1::set(maxDelay)));
  };
  TimeSpan r{clamp1(p[0]), clamp1(p[0])};
  if (spl) return r;
  uint32_t f = 1;
  if (frames >= 9) {
    __m256 mn = _mm256_set1_ps(r.lo), mx = mn;
    for (; f + 8 <= frames; f += 8) {
      const __m256 d = _mm256_min_ps(_mm256_max_ps(_mm256_loadu_ps(p + f), lo8), hi8);
      mn = _mm256_min_ps(mn, d);
      mx = _mm256_max_ps(mx, d);
    }
    alignas(32) float a[8], b[8];
    _mm256_store_ps(a, mn);
    _mm256_store_ps(b, mx);
    for (uint32_t k = 0; k < 8; ++k) r.lo = std::min(r.lo, a[k]), r.hi = std::max(r.hi, b[k]);
  }
  for (; f < frames; ++f) {
    const float d = clamp1(p[f]);
    r.lo = std::min(r.lo, d), r.hi = std::max(r.hi, d);
  }
  return r;
}

// The age, in frames, of the newest tap delayTap<K> reads at the (clamped) delay d: linear ⌊d⌋; cubic ⌊d⌋ − 1 from 2
// samples and ⌊d⌋ = 1 below (its linear read); allpass ⌊d⌋ − 1 when the fraction is below 0.5, else ⌊d⌋; whole ⌊d + 0.5⌋. Each is
// non-decreasing in d, so the age at the smallest delay bounds every read. At least 1 (d below 1 after a margin).
template <Interp K>
inline uint32_t newestTapAge(float d) noexcept {  // RT-safe
  if constexpr (K == Interp::Whole) {  // FD.6: its one tap, the nearest whole sample (as delayTap computes it)
    const float n = S1::f0(S1::floor(S1::add(S1::set(d), S1::set(0.5f))));
    return !(n >= 1.0f) ? 1u : n >= 1073741824.0f ? (1u << 30) : static_cast<uint32_t>(n);
  } else {
    const float fl = S1::f0(S1::floor(S1::set(d)));
    const float age = K == Interp::Linear  ? fl
                      : K == Interp::Cubic ? (d < 2.0f ? fl : fl - 1.0f)
                                           : (S1::f0(S1::sub(S1::set(d), S1::set(fl))) < 0.5f ? fl - 1.0f : fl);
    return !(age >= 1.0f) ? 1u : age >= 1073741824.0f ? (1u << 30) : static_cast<uint32_t>(age);
  }
}

template <Interp K>
uint32_t delayAge(const KernelArgs& a) noexcept {  // RT-safe
  const auto& st = *static_cast<const DelayState*>(a.state);
  if (st.lanes != 1 || a.frames == 0) return 1;  // (an 8-lane state: the 1-lane kernel never touches the ring)
  return newestTapAge<K>(timeSpan<K>(a.in[0], (a.splMask & 1u) != 0, a.frames, st.maxDelay).lo);
}

// delay_fade's read (inputs: time, fade, crossfade). Every head the kernel reads in the coming frames lies in the hull
// of where its heads are now and of the times it will be given:
//   - Crossfade lanes: a glide's head is end − inc·rem, between the head's position when the glide started and its
//     target, exactly (inc = Δ / G with rem < G frames left: the exact value lies between them and the fma's one rounding
//     is monotonic); a fade's old head is where the main head was; a new target is a value of the time input. So the
//     smallest of {the main head now, the glide's end, the fading head, the smallest coming time} bounds every read,
//     with no allowance.
//   - Repitch lanes: the Hermite's head is monotonic between its start and its target in exact arithmetic; computed, it
//     may leave that span by its rounding (below 17 · 2^−24 · maxDelay per glide: the coefficients, the two fmas and
//     the square). A block starts at most one conversion and one new glide on top of the running one for a Spl time,
//     so 2^−17 · maxDelay is subtracted while anything moves. With an audio-rate time every frame may start a glide
//     from a computed head: no bound (1).
uint32_t delayFadeAge(const KernelArgs& a) noexcept {  // RT-safe
  using S = S1;
  const auto& st = *static_cast<const DelayState*>(a.state);
  if (st.lanes != 1 || a.frames == 0) return 1;
  const bool splT = (a.splMask & 1u) != 0;
  const float maxD = st.maxDelay;
  const TimeSpan t = timeSpan<Interp::Cubic>(a.in[0], splT, a.frames, maxD);
  const bool rp = a.in[2][0] < 0.5f, wasRp = st.fdRepitch[0] != 0.0f;  // as the kernel: NaN → Crossfade
  if (st.fdStarted[0] == 0.0f) {
    // The lane's first frame puts its head at its time; nothing glides or fades yet (a zeroed state).
    if (st.fdRem[0] != 0.0f || st.fdFadeRem[0] != 0.0f) return 1;
    if (!splT && (rp || wasRp)) return 1;
    const bool still = t.lo == t.hi;
    return newestTapAge<Interp::Cubic>(still || !rp ? t.lo : t.lo - maxD * 0x1p-17f);
  }
  const auto end = S::load(st.fdEnd), rem = S::load(st.fdRem);
  // Where the main head is (the kernel's `cur`, the same operations): the Hermite's position in Repitch, else the
  // linear glide's.
  const auto u = S::mul(rem, S::load(st.fdInvLen));
  const float hermite = S::f0(S::fma(S::mul(u, u), S::fma(u, S::load(st.fdD3), S::load(st.fdD2)), end));
  const float linear = S::f0(S::fnma(S::load(st.fdInc), rem, end));
  float h = std::min(std::min(wasRp ? hermite : linear, st.fdEnd[0]), t.lo);
  if (st.fdFadeRem[0] > 0.0f) h = std::min(h, st.fdOld[0]);
  if (!(h == h)) return 1;  // a NaN head (a broken state): no bound
  const bool rest = st.fdRem[0] == 0.0f && st.fdFadeRem[0] == 0.0f && st.fdEnd[0] == st.fdTarget[0] &&
                    t.lo == st.fdTarget[0] && t.hi == st.fdTarget[0];
  if (rp || wasRp) {
    if (!rest && !splT) return 1;
    if (!rest) h -= maxD * 0x1p-17f;
  }
  return newestTapAge<Interp::Cubic>(h);
}

struct SampleHold {
  static constexpr uint32_t kSpec = 2;  // x, trig
  template <class S, uint32_t SM>
  static void run(const KernelArgs& a) noexcept {  // RT-safe
    auto& st = *static_cast<SampleHoldState*>(a.state);
    const In<S, splBit(SM, 0)> x(a.in[0]);
    const In<S, splBit(SM, 1)> trig(a.in[1]);
    float* out = a.out[0];
    auto held = S::load(st.held);
    auto prev = S::load(st.prevTrig);
    for (uint32_t f = 0; f < a.frames; ++f) {
      const auto t = trig.at(f);
      held = S::select(S::andnot(prev, t), x.at(f), held);
      prev = t;
      S::store(out + f * S::kW, held);
    }
    S::store(st.held, held);
    S::store(st.prevTrig, prev);
  }
};

struct Latch {
  static constexpr uint32_t kSpec = 2;  // x, enable
  template <class S, uint32_t SM>
  static void run(const KernelArgs& a) noexcept {  // RT-safe
    auto& st = *static_cast<LatchState*>(a.state);
    const In<S, splBit(SM, 0)> x(a.in[0]);
    const In<S, splBit(SM, 1)> en(a.in[1]);
    float* out = a.out[0];
    auto held = S::load(st.held);
    for (uint32_t f = 0; f < a.frames; ++f) {
      held = S::select(en.at(f), x.at(f), held);
      S::store(out + f * S::kW, held);
    }
    S::store(st.held, held);
  }
};

}  // namespace

KernelFn findMemoryKernel(Atom a, uint32_t lanes, uint32_t m) noexcept {
  switch (a) {
    case Atom::Z1: return pick<Z1>(lanes, m);
    case Atom::Z1Read: return pick<Z1Read>(lanes, m);
    case Atom::Z1Write: return pick<Z1Write>(lanes, m);
    case Atom::DelayLinear: return pick<Delay<Interp::Linear, true, true>>(lanes, m);
    case Atom::DelayCubic: return pick<Delay<Interp::Cubic, true, true>>(lanes, m);
    case Atom::DelayAllpass: return pick<Delay<Interp::Allpass, true, true>>(lanes, m);
    case Atom::DelayWhole: return pick<Delay<Interp::Whole, true, true>>(lanes, m);
    case Atom::DelayReadWhole: return pick<Delay<Interp::Whole, true, false>>(lanes, m);
    case Atom::DelayReadLinear: return pick<Delay<Interp::Linear, true, false>>(lanes, m);
    case Atom::DelayReadCubic: return pick<Delay<Interp::Cubic, true, false>>(lanes, m);
    case Atom::DelayReadAllpass: return pick<Delay<Interp::Allpass, true, false>>(lanes, m);
    case Atom::DelayWrite: return pick<Delay<Interp::Linear, false, true>>(lanes, m);
    case Atom::DelayFade: return pick<DelayFade<true>>(lanes, m);
    case Atom::DelayReadFade: return pick<DelayFade<false>>(lanes, m);
    case Atom::SampleHold: return pick<SampleHold>(lanes, m);
    case Atom::Latch: return pick<Latch>(lanes, m);
    default: return nullptr;
  }
}

DelayAgeFn findMemoryDelayAge(Atom readKernel) noexcept {
  switch (readKernel) {
    case Atom::DelayReadLinear: return &delayAge<Interp::Linear>;
    case Atom::DelayReadCubic: return &delayAge<Interp::Cubic>;
    case Atom::DelayReadAllpass: return &delayAge<Interp::Allpass>;
    case Atom::DelayReadWhole: return &delayAge<Interp::Whole>;
    case Atom::DelayReadFade: return &delayFadeAge;
    default: return nullptr;
  }
}

}  // namespace pq::dsp::detail
