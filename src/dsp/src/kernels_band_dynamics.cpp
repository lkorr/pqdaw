// VS.11: the `band_dynamics` atom (pq/dsp/atoms.h "Dynamics", pq/dsp/band_dynamics.h: the level, the law, the share): what a
// dynamic EQ band hears and how much of its filter it applies.
//
// CPU: one two-pole recursion per frame, both channels of a lane in one vector (1 lane: L and R in an SSE vector; 8 lanes: a
// vector per channel), its level read from the states (no root, no logarithm), the louder channel's largest of 8 frames kept.
// Then a control step per 8 frames: a logarithm, the knee, the one-pole follower, an exponential; the share runs on a line in
// between. With one lane the steps of a call are done together, everything but the hold and the follower themselves 8 steps
// to a vector; while the band rests under its knee they are left out. Coefficients are made only when an input changes: a
// painted band's at every step, so with the fast tangent and logarithm, 8 steps or 8 lanes to a vector (CP.5).
//
// Control steps lie on the frames since the state's start, not on the calls, and every path does the same arithmetic: any
// split of a block into calls gives the same bits. 8 lanes: every word of the state is per lane; the step's phase is the
// group's, so a lane that was reset (a note-on) takes it over from the others.

#include <algorithm>
#include <cmath>
#include <cstring>

#include "kernels_common.h"
#include "pq/dsp/atom_state.h"
#include "pq/dsp/band_dynamics.h"
#include "pq/dsp/svf_design.h"

namespace pq::dsp {

namespace {
struct Hears {
  double g, k;
};
// The detector's filter for the band's inputs (the svf atom's clamps).
Hears hearsOf(BandHears band, double hz, double q, double fs) noexcept {
  const double f = std::isfinite(hz) ? std::clamp(hz, 1e-3, 0.49 * fs) : 1000.0;
  const double r = band != BandHears::Bell || !std::isfinite(q) ? 0.70710678118654752 : std::clamp(q, 0.01, 100.0);
  return {std::tan(3.14159265358979323846 * f / fs), 1.0 / r};
}
}  // namespace

double bandHearsPower(BandHears band, double hz, double cutoffHz, double q, double sampleRate) noexcept {
  const Hears h = hearsOf(band, cutoffHz, q, sampleRate);
  const double w = std::tan(3.14159265358979323846 * std::clamp(hz, 0.0, 0.4999 * sampleRate) / sampleRate) / h.g;
  const double w2 = w * w, d = (1.0 - w2) * (1.0 - w2) + h.k * h.k * w2;  // |S² + kS + 1|² at S = jw
  return (band == BandHears::Low ? 1.0 : band == BandHears::High ? w2 * w2 : h.k * h.k * w2) / d;
}

namespace detail {
namespace {

constexpr uint32_t kStep = kBandDynamicsStep;
enum In : uint32_t { kX, kXr, kCutoff, kQ, kGain, kThreshold, kRatio, kAttack, kRelease, kMode, kInputs };

template <class S>
inline typename S::F finite(typename S::F v) noexcept {
  return S::le(S::abs(v), S::set(3.40282347e+38f));  // (a NaN is not)
}

// The detector's filter for its inputs (hearsOf's, the svf kernel's form) and how many steps a peak is held at least
// (bandDynamicsHoldSeconds), in float: the tangent within 4e-7 (fast_math.h). The same bits at every width. RT-safe.
template <class S>
struct Filter {
  typename S::F d1, b1, b2, k, holdSteps;
};
template <class S>
inline Filter<S> filterOf(typename S::F cutoff, typename S::F q, typename S::F fs, BandHears band) noexcept {
  using F = typename S::F;
  const F one = S::set(1.0f), two = S::set(2.0f), hz = S::select(finite<S>(cutoff), cutoff, S::set(1000.0f));
  const F f = S::min(S::max(hz, S::set(1e-3f)), S::mul(S::set(0.49f), fs));
  const F r = band != BandHears::Bell ? S::set(0.707106781f)
                                      : S::select(finite<S>(q), S::min(S::max(q, S::set(0.01f)), S::set(100.0f)), S::set(0.707106781f));
  const F g = S::fastTan(S::div(S::mul(S::set(3.14159265f), f), fs)), k = S::div(one, r);
  const F gg = S::mul(g, S::add(g, k)), a1 = S::div(one, S::add(one, gg)), a2 = S::mul(g, a1);
  constexpr auto kLowest = static_cast<float>(kBandDynamicsLowestHz);
  const F lowest = band == BandHears::Low ? S::set(kLowest) : S::max(S::mul(S::set(0.5f), hz), S::set(kLowest));
  const F steps = S::div(S::mul(fs, S::set(0.5f / static_cast<float>(kBandDynamicsHolds * kStep))), lowest);
  // (d1 = 2 a1 - 2, without the difference)
  return {S::mul(S::set(-2.0f), S::mul(gg, a1)), S::mul(two, a2), S::mul(two, S::mul(g, a2)), k, S::neg(S::floor(S::neg(steps)))};
}

// What the law needs of Gain, read as the svf reads it (<= 0 is -120 dB, NaN 0 dB): |dB| (0: it does not act), the sign with
// log2(10) / 20, 1 / (G - 1). RT-safe.
template <class S>
struct Reach {
  typename S::F most, toLog2, norm;
};
template <class S>
inline Reach<S> reachOf(typename S::F gain) noexcept {
  using F = typename S::F;
  const F one = S::set(1.0f), g = S::select(S::ne(gain, gain), one, S::min(S::max(gain, S::set(1e-6f)), S::set(1e6f)));
  const F db = S::mul(S::fastLog2(g), S::set(6.02059991f)), size = S::abs(db);
  const F acts = S::ge(size, S::set(static_cast<float>(kBandDynamicsMinGainDb)));
  constexpr float kLog2 = 0.166096405f;
  return {S::band(acts, size), S::select(S::lt(db, S::zero()), S::set(-kLog2), S::set(kLog2)), S::band(acts, S::div(one, S::sub(g, one)))};
}

// Every lane's for the inputs in the state; a lane whose inputs stand gets the bits it has. RT-safe.
template <class S>
void design(BandDynamicsState& st, BandHears band) noexcept {
  const Filter<S> f = filterOf<S>(S::load(st.cutoff), S::load(st.q), S::load(st.sampleRate), band);
  S::store(st.d1, f.d1), S::store(st.b1, f.b1), S::store(st.b2, f.b2), S::store(st.k, f.k), S::store(st.holdSteps, f.holdSteps);
}
template <class S>
void gainOf(BandDynamicsState& st) noexcept {
  const Reach<S> r = reachOf<S>(S::load(st.gain));
  S::store(st.most, r.most), S::store(st.toLog2, r.toLog2), S::store(st.norm, r.norm);
}

// The follower's step towards its input for a time constant of `t` frames.
float stepOf(float t) noexcept {
  return t > 0.0f ? static_cast<float>(-std::expm1(-static_cast<double>(kStep) / static_cast<double>(t))) : 1.0f;
}

// Whether a lane's input moved since `seen` was taken; takes it.
template <class S>
inline bool moved(float* seen, const float* now) noexcept {  // RT-safe
  const typename S::F v = S::load(now);
  if (!S::any(S::ne(v, S::load(seen)))) return false;  // (a NaN input is "moved" at every step: its design is the default's)
  S::store(seen, v);
  return true;
}

constexpr float kHalfKnee = static_cast<float>(0.5 * kBandDynamicsKneeDb), kKnee = static_cast<float>(kBandDynamicsKneeDb);
constexpr uint32_t kBatch = 64;  // steps done together at most

// dB over (Threshold - half the knee) of a level's power: a NaN or nothing reads as the floor. RT-safe.
template <class S>
inline typename S::F overOf(typename S::F power, typename S::F threshold) noexcept {
  const typename S::F e = S::min(S::max(power, S::set(1e-12f)), S::set(1e30f));
  return S::add(S::sub(S::mul(S::fastLog2(e), S::set(3.01029995663981195f)), threshold), S::set(kHalfKnee));
}
// The law. slope = 1 - 1 / Ratio. RT-safe.
template <class S>
inline typename S::F wantOf(typename S::F over, typename S::F slope, typename S::F most) noexcept {
  const typename S::F k = S::min(S::max(over, S::zero()), S::set(kKnee)), beyond = S::max(S::sub(over, S::set(kKnee)), S::zero());
  return S::min(S::mul(slope, S::fma(S::mul(k, k), S::set(0.5f / kKnee), beyond)), most);
}
template <class S>
inline typename S::F slopeOf(typename S::F ratio) noexcept {
  return S::sub(S::set(1.0f), S::div(S::set(1.0f), S::max(ratio, S::set(1.0f))));
}
// The follower's step; at rest exactly nothing. RT-safe.
template <class S>
inline typename S::F follow(typename S::F env, typename S::F want, typename S::F up, typename S::F down, typename S::F most) noexcept {
  env = S::fma(S::sub(want, env), S::select(S::gt(want, env), up, down), env);
  env = S::min(env, most);
  return S::band(env, S::gt(env, S::set(1e-4f)));
}
template <class S>
inline typename S::F shareOf(typename S::F env, typename S::F toLog2, typename S::F norm, typename S::F most) noexcept {
  const typename S::F one = S::set(1.0f);
  const typename S::F s = S::mul(S::sub(S::fastExp2(S::mul(env, toLog2)), one), norm);
  return S::select(S::ge(env, most), S::band(one, S::gt(most, S::zero())), S::min(S::max(s, S::zero()), one));
}

// The level is the peak of what is heard, so it must be held from one half wave's to the next: the largest of the last
// kBandDynamicsHolds + 1 stretches of st.holdSteps steps, the running one among them. The stretches are counted from the
// loudest: a level as loud as all that is held starts them anew. So it is the sound that says when a level is let go, not the
// moment the state began, and two circuits that hear the same (a track and its render) soon do the same. RT-safe.
template <class S>
inline typename S::F held(BandDynamicsState& st, typename S::F peak) noexcept {
  typename S::F top = S::load(st.hold[0]), from = S::load(st.holdAt);
  for (uint32_t i = 1; i <= kBandDynamicsHolds; ++i) top = S::max(top, S::load(st.hold[i]));
  const typename S::F first = S::ge(peak, top);
  if (S::any(first)) {
    for (uint32_t i = 1; i <= kBandDynamicsHolds; ++i) S::store(st.hold[i], S::select(first, S::zero(), S::load(st.hold[i])));
    from = S::select(first, S::zero(), from);
  }
  S::store(st.hold[0], S::max(peak, S::load(st.hold[0])));
  top = S::max(peak, top);
  // (each lane its own stretches: a high shelf's length follows its corner)
  const typename S::F at = S::add(from, S::set(1.0f)), ends = S::ge(at, S::load(st.holdSteps));
  if (S::any(ends)) {
    for (uint32_t i = kBandDynamicsHolds; i > 0; --i) S::store(st.hold[i], S::select(ends, S::load(st.hold[i - 1]), S::load(st.hold[i])));
    S::store(st.hold[0], S::select(ends, S::zero(), S::load(st.hold[0])));
  }
  S::store(st.holdAt, S::select(ends, S::zero(), at));
  return top;
}

// The inputs as they are at a step, taken over: whether the filter's or any other moved. RT-safe.
template <class S>
bool take(BandDynamicsState& st, const float* const (&at)[kInputs], BandHears band) noexcept {
  constexpr uint32_t L = S::kW;
  const bool f = moved<S>(st.cutoff, at[kCutoff]), q = moved<S>(st.q, at[kQ]);
  if (f || q) design<S>(st, band);
  const bool g = moved<S>(st.gain, at[kGain]), a = moved<S>(st.attack, at[kAttack]), r = moved<S>(st.release, at[kRelease]);
  if (g) gainOf<S>(st);
  if (a)
    for (uint32_t v = 0; v < L; ++v) st.up[v] = stepOf(st.attack[v]);
  if (r)
    for (uint32_t v = 0; v < L; ++v) st.down[v] = stepOf(st.release[v]);
  return f || q || g || a || r;
}

// One control step on the inputs at `at` and the level `peak`: the share where the next line ends. RT-safe.
template <class S>
typename S::F control(BandDynamicsState& st, const float* const (&at)[kInputs], typename S::F peak, BandHears band) noexcept {
  using F = typename S::F;
  take<S>(st, at, band);
  peak = held<S>(st, peak);
  const F over = overOf<S>(peak, S::load(at[kThreshold])), env0 = S::load(st.env), most = S::load(st.most);
  if (!S::any(S::bor(S::gt(over, S::zero()), S::gt(env0, S::zero())))) return S::zero();
  const F env = follow<S>(env0, wantOf<S>(over, slopeOf<S>(S::load(at[kRatio])), most), S::load(st.up), S::load(st.down), most);
  S::store(st.env, env);
  return shareOf<S>(env, S::load(st.toLog2), S::load(st.norm), most);
}

// CP.5: steps in a row of one lane whose inputs move: the inputs at the last frame of each, and what they give.
struct Steps {
  alignas(32) float cutoff[kBatch], q[kBatch], gain[kBatch], threshold[kBatch], ratio[kBatch];
  alignas(32) float d1[kBatch], b1[kBatch], b2[kBatch], k[kBatch], holdSteps[kBatch], most[kBatch], toLog2[kBatch], norm[kBatch];
};
// Takes the inputs of n > 0 steps, the first of which ends at frame `end`. RT-safe.
void takeSteps(Steps& m, const KernelArgs& a, uint32_t end, uint32_t n, float sampleRate, BandHears band) noexcept {
  using V = simd::S8;
  const auto gather = [&](In input, float* to) noexcept {
    const float* from = a.in[input];
    const size_t stride = ((a.splMask >> input) & 1u) != 0 ? 0u : kStep;
    from += stride != 0 ? end : 0u;
    for (uint32_t i = 0; i < n; ++i) to[i] = from[i * stride];
    for (uint32_t i = n; i % 8 != 0; ++i) to[i] = to[n - 1];
  };
  gather(kCutoff, m.cutoff), gather(kQ, m.q), gather(kGain, m.gain), gather(kThreshold, m.threshold), gather(kRatio, m.ratio);
  const __m256 fs = V::set(sampleRate);
  for (uint32_t i = 0; i < n; i += 8) {
    const Filter<V> f = filterOf<V>(V::load(m.cutoff + i), V::load(m.q + i), fs, band);
    V::store(m.d1 + i, f.d1), V::store(m.b1 + i, f.b1), V::store(m.b2 + i, f.b2), V::store(m.k + i, f.k), V::store(m.holdSteps + i, f.holdSteps);
    const Reach<V> r = reachOf<V>(V::load(m.gain + i));
    V::store(m.most + i, r.most), V::store(m.toLog2 + i, r.toLog2), V::store(m.norm + i, r.norm);
  }
}
// The state after the last of n steps. RT-safe.
void leaveSteps(BandDynamicsState& st, const Steps& m, uint32_t n) noexcept {
  const uint32_t i = n - 1;
  st.cutoff[0] = m.cutoff[i], st.q[0] = m.q[i], st.gain[0] = m.gain[i];
  st.d1[0] = m.d1[i], st.b1[0] = m.b1[i], st.b2[0] = m.b2[i], st.k[0] = m.k[i], st.holdSteps[0] = m.holdSteps[i];
  st.most[0] = m.most[i], st.toLog2[0] = m.toLog2[i], st.norm[0] = m.norm[i];
}

// n steps of one lane, peak[0 .. n) -> share[0 .. n) (room for a multiple of 8). Attack and Release hold still; the others too, or
// (Moving) they are `m`'s. The same arithmetic as control<S1> step by step. RT-safe.
template <bool Moving>
void controls(BandDynamicsState& st, const float* const (&at)[kInputs], [[maybe_unused]] const Steps& m, float* peak, float* share,
              uint32_t n) noexcept {
  using V = simd::S8;
  using S = simd::S1;
  for (uint32_t i = 0; i < n; ++i) {
    if constexpr (Moving) st.holdSteps[0] = m.holdSteps[i];
    S::store(peak + i, held<S>(st, S::load(peak + i)));
  }
  alignas(32) float want[kBatch];
  const __m256 threshold1 = V::set(at[kThreshold][0]), slope1 = slopeOf<V>(V::set(at[kRatio][0]));
  [[maybe_unused]] const __m256 most1 = V::set(st.most[0]);
  const auto mostAt = [&]([[maybe_unused]] uint32_t i) noexcept {
    if constexpr (Moving) return V::load(m.most + i);
    else return most1;
  };
  __m256 any = V::zero();
  for (uint32_t i = n; i % 8 != 0; ++i) peak[i] = 0.0f;
  for (uint32_t i = 0; i < n; i += 8) {
    __m256 threshold = threshold1, slope = slope1;
    if constexpr (Moving) threshold = V::load(m.threshold + i), slope = slopeOf<V>(V::load(m.ratio + i));
    const __m256 over = overOf<V>(V::load(peak + i), threshold);
    any = V::bor(any, V::gt(over, V::zero()));
    V::store(want + i, wantOf<V>(over, slope, mostAt(i)));
  }
  __m128 env = S::load(st.env);
  if (!V::any(any) && !S::any(S::gt(env, S::zero()))) {  // at rest
    std::memset(share, 0, n * sizeof(float));
    return;
  }
  const __m128 up = S::load(st.up), down = S::load(st.down);
  __m128 most = S::load(st.most);
  for (uint32_t i = 0; i < n; ++i) {
    if constexpr (Moving) most = S::load(m.most + i);
    env = follow<S>(env, S::load(want + i), up, down, most);
    S::store(want + i, env);
  }
  S::store(st.env, env);
  for (uint32_t i = n; i % 8 != 0; ++i) want[i] = 0.0f;
  [[maybe_unused]] const __m256 toLog2 = V::set(st.toLog2[0]), norm = V::set(st.norm[0]);
  for (uint32_t i = 0; i < n; i += 8) {
    if constexpr (Moving) V::store(share + i, shareOf<V>(V::load(want + i), V::load(m.toLog2 + i), V::load(m.norm + i), mostAt(i)));
    else V::store(share + i, shareOf<V>(V::load(want + i), toLog2, norm, most1));
  }
}

// The frames [0, n) heard, from `phase` frames into a step on: the largest level (power) of every step that ends in them, per
// lane, into `peaks`; the running one's stays in the state. `m` (one lane; null: none moves): the filter after each step. RT-safe.
template <class S, BandHears B>
void listen(BandDynamicsState& st, const float* x, const float* xr, uint32_t n, uint32_t phase, float* peaks,
            [[maybe_unused]] const Steps* m) noexcept {
  using F = typename S::F;
  constexpr uint32_t L = S::kW;
  constexpr uint32_t C = L == 1 ? 1 : 2;  // vectors for the two channels
  F c1[C], c2[C];
  F d1 = L == 1 ? S::set(st.d1[0]) : S::load(st.d1), b1 = L == 1 ? S::set(st.b1[0]) : S::load(st.b1),
    b2 = L == 1 ? S::set(st.b2[0]) : S::load(st.b2), k = L == 1 ? S::set(st.k[0]) : S::load(st.k);
  if constexpr (L == 1) {
    c1[0] = _mm_unpacklo_ps(_mm_load_ss(st.ic1[0]), _mm_load_ss(st.ic1[1]));
    c2[0] = _mm_unpacklo_ps(_mm_load_ss(st.ic2[0]), _mm_load_ss(st.ic2[1]));
  } else {
    for (uint32_t c = 0; c < C; ++c) c1[c] = S::load(st.ic1[c]), c2[c] = S::load(st.ic2[c]);
  }
  const F quarter = S::set(0.25f), two = S::set(2.0f);
  F kk = S::mul(S::mul(k, k), quarter);
  F peak = S::load(st.peak);
  [[maybe_unused]] uint32_t step = 0;
  for (uint32_t f = 0; f < n;) {
    const uint32_t end = std::min(n, f + (kStep - phase));
    phase += end - f;
    for (; f < end; ++f) {
      F e[C];
      for (uint32_t c = 0; c < C; ++c) {
        F in;
        if constexpr (L == 1) in = _mm_unpacklo_ps(_mm_load_ss(x + f), _mm_load_ss(xr + f));
        else in = S::load((c == 0 ? x : xr) + static_cast<size_t>(f) * L);
        const F v = S::sub(in, c2[c]);
        const F n1 = S::fma(b1, v, S::fma(d1, c1[c], c1[c])), n2 = S::fma(b2, v, S::fma(b1, c1[c], c2[c]));
        const F bp = S::add(c1[c], n1), lp = S::add(c2[c], n2);  // twice the outputs
        c1[c] = n1, c2[c] = n2;
        if constexpr (B == BandHears::Low) {
          e[c] = S::mul(S::mul(lp, lp), quarter);
        } else if constexpr (B == BandHears::High) {
          const F hp = S::sub(S::fnma(k, bp, S::mul(two, in)), lp);
          e[c] = S::mul(S::mul(hp, hp), quarter);
        } else {
          e[c] = S::mul(S::mul(bp, bp), kk);
        }
      }
      if constexpr (L == 1) peak = S::max(S::max(e[0], _mm_movehdup_ps(e[0])), peak);  // (a NaN level is passed over)
      else peak = S::max(S::max(e[0], e[1]), peak);
    }
    if (phase == kStep) {
      S::store(peaks, peak);
      peaks += L;
      peak = S::zero();
      phase = 0;
      if constexpr (L == 1)
        if (m != nullptr) {
          d1 = S::set(m->d1[step]), b1 = S::set(m->b1[step]), b2 = S::set(m->b2[step]), k = S::set(m->k[step]);
          kk = S::mul(S::mul(k, k), quarter);
          ++step;
        }
    }
  }
  S::store(st.peak, peak);
  if constexpr (L == 1) {
    _mm_store_ss(st.ic1[0], c1[0]), _mm_store_ss(st.ic1[1], _mm_movehdup_ps(c1[0]));
    _mm_store_ss(st.ic2[0], c2[0]), _mm_store_ss(st.ic2[1], _mm_movehdup_ps(c2[0]));
  } else {
    for (uint32_t c = 0; c < C; ++c) S::store(st.ic1[c], c1[c]), S::store(st.ic2[c], c2[c]);
  }
}

// The share on its line: frames `from` ... from + n - 1 of a step. RT-safe.
template <class S>
inline void line(typename S::F s, typename S::F d, float* out, uint32_t from, uint32_t n) noexcept {
  constexpr uint32_t L = S::kW;
  if constexpr (L == 1) {
    if (n == 8) {
      const __m256 at = _mm256_setr_ps(1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f);
      _mm256_storeu_ps(out, _mm256_fmadd_ps(at, _mm256_broadcastss_ps(d), _mm256_broadcastss_ps(s)));
      return;
    }
  }
  for (uint32_t f = 0; f < n; ++f)
    S::store(out + static_cast<size_t>(f) * L, S::fma(S::set(static_cast<float>(from + f + 1)), d, s));
}

// in: x, xr, cutoff, q, gain, threshold, ratio, attack, release (frames): a block or a pattern each, all but the sound taken at
// the last frame of every step; mode (a pattern: structural). out: the share.
template <class S>
void bandDynamicsKernel(const KernelArgs& a) noexcept {  // RT-safe
  constexpr uint32_t L = S::kW;
  using F = typename S::F;
  auto& st = *static_cast<BandDynamicsState*>(a.state);
  const uint32_t frames = a.frames;
  if (frames == 0) return;
  const BandHears band = bandHears(static_cast<uint32_t>(svfModeFromInput(a.in[kMode][0])));
  const float* at[kInputs] = {};
  auto inputsAt = [&](uint32_t f) noexcept {
    for (uint32_t i = kCutoff; i < kMode; ++i) at[i] = a.in[i] + (((a.splMask >> i) & 1u) != 0 ? 0u : static_cast<size_t>(f) * L);
  };
  inputsAt(0);
  // The phases: the group's (a lane that was reset holds 0, and joins the others' step). A lane's first frames are heard
  // through the filter for the inputs it starts with. The band's type is an edit's, not an input that moves: the state is kept
  // over it, so `started` names the type the filter was designed for.
  uint32_t phase = 0;
  for (uint32_t v = 0; v < L; ++v) phase = std::max(phase, st.phase[v]);
  const uint32_t type = 1u + static_cast<uint32_t>(band);
  bool begins = false;
  for (uint32_t v = 0; v < L; ++v) {
    if (st.started[v] == type) continue;
    st.started[v] = type;
    st.cutoff[v] = at[kCutoff][v], st.q[v] = at[kQ][v];
    begins = true;
  }
  if (begins) design<S>(st, band);
  constexpr uint32_t kTimes = (1u << kAttack) | (1u << kRelease), kPatterns = ((1u << kMode) - 1u) & ~3u;
  bool batch = false, still = false;  // the steps of a call together: nothing moves, or Attack and Release do not
  if constexpr (L == 1) {
    batch = (a.splMask & kTimes) == kTimes && st.attack[0] == at[kAttack][0] && st.release[0] == at[kRelease][0];
    still = batch && (a.splMask & kPatterns) == kPatterns && st.cutoff[0] == at[kCutoff][0] && st.q[0] == at[kQ][0] && st.gain[0] == at[kGain][0];
  }
  Steps moves;  // (filled where it is read)
  F s0 = S::load(st.share), d = S::load(st.slope);
  alignas(32) float peaks[L == 1 ? kBatch : L], share[L == 1 ? kBatch : L];
  // A sound that holds still (an input nothing is plugged into) is spread out once, and then heard in short stretches.
  constexpr uint32_t kSpread = 64 / L;  // frames
  alignas(32) float spread[2][kSpread * L];
  const bool flat = (a.splMask & 3u) != 0;
  for (uint32_t c = 0; flat && c < 2; ++c)
    if (((a.splMask >> c) & 1u) != 0)
      for (uint32_t f = 0; f < kSpread; ++f) S::store(spread[c] + static_cast<size_t>(f) * L, S::load(a.in[c]));
  const uint32_t most = !batch ? kStep : flat ? kSpread : kBatch * kStep;
  const auto sound = [&](uint32_t c, uint32_t f) noexcept { return ((a.splMask >> c) & 1u) != 0 ? spread[c] : a.in[c] + static_cast<size_t>(f) * L; };
  for (uint32_t f = 0; f < frames;) {
    const uint32_t n = std::min(most - phase, frames - f), steps = (phase + n) / kStep;
    const float *x = sound(kX, f), *xr = sound(kXr, f);
    const Steps* moving = nullptr;
    if (batch && !still && steps != 0) {
      takeSteps(moves, a, f + kStep - phase - 1, steps, st.sampleRate[0], band);
      moving = &moves;
    }
    if (band == BandHears::Bell) listen<S, BandHears::Bell>(st, x, xr, n, phase, peaks, moving);
    else if (band == BandHears::Low) listen<S, BandHears::Low>(st, x, xr, n, phase, peaks, moving);
    else listen<S, BandHears::High>(st, x, xr, n, phase, peaks, moving);
    if (steps != 0) {
      if (moving != nullptr) {
        controls<true>(st, at, moves, peaks, share, steps);
        leaveSteps(st, moves, steps);
      } else if (still) {
        controls<false>(st, at, moves, peaks, share, steps);
      } else {
        inputsAt(f + n - 1);
        S::store(share, control<S>(st, at, S::load(peaks), band));
      }
    }
    float* out = a.out[0] + static_cast<size_t>(f) * L;
    f += n;
    for (uint32_t i = 0, left = n; left != 0; ++i) {
      const uint32_t m = std::min(kStep - phase, left);
      line<S>(s0, d, out, phase, m);
      out += static_cast<size_t>(m) * L, left -= m, phase += m;
      if (phase != kStep) break;
      phase = 0;
      s0 = S::fma(d, S::set(static_cast<float>(kStep)), s0);
      d = S::mul(S::sub(S::load(share + static_cast<size_t>(i) * L), s0), S::set(1.0f / static_cast<float>(kStep)));
    }
  }
  S::store(st.share, s0);
  S::store(st.slope, d);
  for (uint32_t v = 0; v < L; ++v) {
    st.phase[v] = phase;
    // AU.1: a state that is not finite, or ran away, starts again.
    for (uint32_t c = 0; c < 2; ++c)
      if (!(std::fabs(st.ic1[c][v]) <= 1e30f && std::fabs(st.ic2[c][v]) <= 1e30f)) st.ic1[c][v] = st.ic2[c][v] = 0.0f;
  }
}

}  // namespace

KernelFn findBandDynamicsKernel(Atom a, uint32_t lanes) noexcept {
  if (a != Atom::BandDynamics) return nullptr;
  return lanes == 1 ? &bandDynamicsKernel<simd::S1> : lanes == kGroupLanes ? &bandDynamicsKernel<simd::S8> : nullptr;
}

void bandDynamicsStateInit(void* state, double sampleRate) noexcept {  // RT-safe (the block is already zeroed)
  auto& st = *static_cast<BandDynamicsState*>(state);
  const float fs = sampleRate >= 1000.0 && std::isfinite(sampleRate) ? static_cast<float>(sampleRate) : 48000.0f;
  for (uint32_t v = 0; v < kGroupLanes; ++v) {
    st.sampleRate[v] = fs;
    st.up[v] = st.down[v] = 1.0f;  // (a time constant of 0 frames, what `attack` and `release` hold)
    st.holdSteps[v] = 1.0f;        // (`design` sets it)
  }
}

bool bandDynamicsStateSmall(const void* state, float eps) noexcept {  // RT-safe
  const auto& st = *static_cast<const BandDynamicsState*>(state);
  for (uint32_t v = 0; v < kGroupLanes; ++v) {
    if (!(std::fabs(st.env[v]) <= eps && std::fabs(st.share[v]) <= eps && std::fabs(st.slope[v]) <= eps)) return false;
    for (uint32_t c = 0; c < 2; ++c)
      if (!(std::fabs(st.ic1[c][v]) <= eps && std::fabs(st.ic2[c][v]) <= eps)) return false;
    for (uint32_t i = 0; i <= kBandDynamicsHolds; ++i)
      if (!(st.hold[i][v] <= eps)) return false;
  }
  return true;
}

bool bandDynamicsStateFlush(void* state) noexcept {  // RT-safe
  auto& st = *static_cast<BandDynamicsState*>(state);
  bool any = false;
  auto clear = [&](float* w, size_t n) noexcept {
    for (size_t i = 0; i < n; ++i) any |= w[i] != 0.0f, w[i] = 0.0f;
  };
  clear(&st.ic1[0][0], 16), clear(&st.ic2[0][0], 16);
  clear(st.peak, 8), clear(&st.hold[0][0], (kBandDynamicsHolds + 1) * 8), clear(st.env, 8), clear(st.share, 8), clear(st.slope, 8);
  return any;
}

}  // namespace detail
}  // namespace pq::dsp
