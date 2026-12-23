// VS.11: the `band_dynamics` atom (pq/dsp/atoms.h "Dynamics", pq/dsp/band_dynamics.h: the level, the law, the share): what a
// dynamic EQ band hears and how much of its filter it applies.
//
// CPU: one two-pole recursion per frame, both channels of a lane in one vector (1 lane: L and R in an SSE vector; 8 lanes: a
// vector per channel), its level read from the states (no root, no logarithm), the louder channel's largest of 8 frames kept.
// Then a control step per 8 frames: a logarithm, the knee, the one-pole follower, an exponential; the share runs on a line in
// between. With one lane whose inputs hold still (the usual case) the steps of a call are done together, everything but the
// follower itself 8 steps to a vector; while the band rests under its knee they are left out. Coefficients are made (a
// tangent, two exponentials) only when an input changes.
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

// The coefficients of lane v for the inputs in the state.
void design(BandDynamicsState& st, uint32_t v, BandHears band) noexcept {  // RT-safe
  const Hears h = hearsOf(band, st.cutoff[v], st.q[v], st.sampleRate[v]);
  const double a1 = 1.0 / (1.0 + h.g * (h.g + h.k)), a2 = h.g * a1, a3 = h.g * a2;
  st.d1[v] = static_cast<float>(2.0 * a1 - 2.0);
  st.b1[v] = static_cast<float>(2.0 * a2);
  st.b2[v] = static_cast<float>(2.0 * a3);
  st.k[v] = static_cast<float>(h.k);
  const double steps = bandDynamicsHoldSeconds(band, st.cutoff[v]) * st.sampleRate[v] / (kBandDynamicsHolds * kStep);
  st.holdSteps[v] = static_cast<float>(std::ceil(steps));
}

void gainOf(BandDynamicsState& st, uint32_t v) noexcept {  // RT-safe
  const double g = static_cast<double>(st.gain[v]);  // (the svf's reading: ≤ 0 is −120 dB, NaN 0 dB)
  const double db = std::isnan(g) ? 0.0 : g <= 1e-6 ? -120.0 : std::min(20.0 * std::log10(g), 120.0);
  const bool acts = std::fabs(db) >= kBandDynamicsMinGainDb;
  st.most[v] = acts ? static_cast<float>(std::fabs(db)) : 0.0f;
  st.toLog2[v] = static_cast<float>(db < 0.0 ? -0.16609640474436812 : 0.16609640474436812);  // ± log2(10) / 20
  st.norm[v] = acts ? static_cast<float>(1.0 / (std::pow(10.0, db / 20.0) - 1.0)) : 0.0f;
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
  if (f || q)
    for (uint32_t v = 0; v < L; ++v) design(st, v, band);
  const bool g = moved<S>(st.gain, at[kGain]), a = moved<S>(st.attack, at[kAttack]), r = moved<S>(st.release, at[kRelease]);
  if (g)
    for (uint32_t v = 0; v < L; ++v) gainOf(st, v);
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

// n steps of one lane whose inputs hold still, peak[0 .. n) -> share[0 .. n) (room for a multiple of 8). The same
// arithmetic as control<S1> step by step. RT-safe.
void controls(BandDynamicsState& st, const float* const (&at)[kInputs], float* peak, float* share, uint32_t n) noexcept {
  using V = simd::S8;
  using S = simd::S1;
  for (uint32_t i = 0; i < n; ++i) S::store(peak + i, held<S>(st, S::load(peak + i)));
  alignas(32) float want[kBatch];
  const __m256 threshold = V::set(at[kThreshold][0]), slope = slopeOf<V>(V::set(at[kRatio][0])), most = V::set(st.most[0]);
  __m256 any = V::zero();
  for (uint32_t i = n; i % 8 != 0; ++i) peak[i] = 0.0f;
  for (uint32_t i = 0; i < n; i += 8) {
    const __m256 over = overOf<V>(V::load(peak + i), threshold);
    any = V::bor(any, V::gt(over, V::zero()));
    V::store(want + i, wantOf<V>(over, slope, most));
  }
  __m128 env = S::load(st.env);
  if (!V::any(any) && !S::any(S::gt(env, S::zero()))) {  // at rest
    std::memset(share, 0, n * sizeof(float));
    return;
  }
  const __m128 up = S::load(st.up), down = S::load(st.down), most1 = S::load(st.most);
  for (uint32_t i = 0; i < n; ++i) {
    env = follow<S>(env, S::load(want + i), up, down, most1);
    S::store(want + i, env);
  }
  S::store(st.env, env);
  for (uint32_t i = n; i % 8 != 0; ++i) want[i] = 0.0f;
  for (uint32_t i = 0; i < n; i += 8)
    V::store(share + i, shareOf<V>(V::load(want + i), V::set(st.toLog2[0]), V::set(st.norm[0]), most));
}

// The frames [0, n) heard, from `phase` frames into a step on: the largest level (power) of every step that ends in them, per
// lane, into `peaks`; the running one's stays in the state. RT-safe.
template <class S, BandHears B>
void listen(BandDynamicsState& st, const float* x, const float* xr, uint32_t n, uint32_t phase, float* peaks) noexcept {
  using F = typename S::F;
  constexpr uint32_t L = S::kW;
  constexpr uint32_t C = L == 1 ? 1 : 2;  // vectors for the two channels
  F c1[C], c2[C];
  const F d1 = L == 1 ? S::set(st.d1[0]) : S::load(st.d1), b1 = L == 1 ? S::set(st.b1[0]) : S::load(st.b1),
          b2 = L == 1 ? S::set(st.b2[0]) : S::load(st.b2), k = L == 1 ? S::set(st.k[0]) : S::load(st.k);
  if constexpr (L == 1) {
    c1[0] = _mm_unpacklo_ps(_mm_load_ss(st.ic1[0]), _mm_load_ss(st.ic1[1]));
    c2[0] = _mm_unpacklo_ps(_mm_load_ss(st.ic2[0]), _mm_load_ss(st.ic2[1]));
  } else {
    for (uint32_t c = 0; c < C; ++c) c1[c] = S::load(st.ic1[c]), c2[c] = S::load(st.ic2[c]);
  }
  const F quarter = S::set(0.25f), kk = S::mul(S::mul(k, k), quarter), two = S::set(2.0f);
  F peak = S::load(st.peak);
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
  // through the filter for the inputs it starts with.
  uint32_t phase = 0;
  for (uint32_t v = 0; v < L; ++v) phase = std::max(phase, st.phase[v]);
  for (uint32_t v = 0; v < L; ++v) {
    if (st.started[v] != 0) continue;
    st.started[v] = 1;
    st.cutoff[v] = at[kCutoff][v], st.q[v] = at[kQ][v];
    design(st, v, band);
  }
  constexpr uint32_t kPatterns = ((1u << kMode) - 1u) & ~3u;
  bool still = false;
  if constexpr (L == 1)
    still = (a.splMask & kPatterns) == kPatterns && st.cutoff[0] == at[kCutoff][0] && st.q[0] == at[kQ][0] && st.gain[0] == at[kGain][0] &&
            st.attack[0] == at[kAttack][0] && st.release[0] == at[kRelease][0];
  F s0 = S::load(st.share), d = S::load(st.slope);
  alignas(32) float peaks[L == 1 ? kBatch : L], share[L == 1 ? kBatch : L];
  // A sound that holds still (an input nothing is plugged into) is spread out once, and then heard in short stretches.
  constexpr uint32_t kSpread = 64 / L;  // frames
  alignas(32) float spread[2][kSpread * L];
  const bool flat = (a.splMask & 3u) != 0;
  for (uint32_t c = 0; flat && c < 2; ++c)
    if (((a.splMask >> c) & 1u) != 0)
      for (uint32_t f = 0; f < kSpread; ++f) S::store(spread[c] + static_cast<size_t>(f) * L, S::load(a.in[c]));
  const uint32_t most = !still ? kStep : flat ? kSpread : kBatch * kStep;
  const auto sound = [&](uint32_t c, uint32_t f) noexcept { return ((a.splMask >> c) & 1u) != 0 ? spread[c] : a.in[c] + static_cast<size_t>(f) * L; };
  for (uint32_t f = 0; f < frames;) {
    const uint32_t n = std::min(most - phase, frames - f), steps = (phase + n) / kStep;
    const float *x = sound(kX, f), *xr = sound(kXr, f);
    if (band == BandHears::Bell) listen<S, BandHears::Bell>(st, x, xr, n, phase, peaks);
    else if (band == BandHears::Low) listen<S, BandHears::Low>(st, x, xr, n, phase, peaks);
    else listen<S, BandHears::High>(st, x, xr, n, phase, peaks);
    if (steps != 0) {
      if (still) {
        controls(st, at, peaks, share, steps);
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
