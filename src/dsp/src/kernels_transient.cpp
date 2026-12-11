// TD.1: the `transient` atom (pq/dsp/atoms.h "Dynamics", pq/dsp/transient.h): ST4b's detector on a stereo pair, the
// channels in one SSE2 double pair, linked by max(sL, sR) into the Amount and the one-sample Bang.

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>

#include <immintrin.h>

#include "kernels_common.h"
#include "pq/dsp/atom_state.h"
#include "pq/dsp/transient.h"

namespace pq::dsp::detail {

namespace {

double coefOf(double seconds, double fs) noexcept { return 1.0 - std::exp(-1.0 / (seconds * fs)); }

// The words that decay under silence (everything but the hold counter).
constexpr size_t kDecayWords = 14;  // s1, s2, env1, pk, x, env2, y: [2] each
static_assert(offsetof(TransientState, cnt) == kDecayWords * sizeof(double));

// 1 / v, 0 where v is 0 (the model's guards). RT-safe.
inline __m128d recip0(__m128d v) noexcept {
  return _mm_and_pd(_mm_div_pd(_mm_set1_pd(1.0), v), _mm_cmpneq_pd(v, _mm_setzero_pd()));
}
inline __m128d clamp(__m128d v, __m128d lo, __m128d hi) noexcept { return _mm_min_pd(_mm_max_pd(v, lo), hi); }

// in: xL, xR (blocks), threshold, retrigger (frames), focus (Hz) (Spl: one value per call); out: amount, bang (mask).
void transientKernel(const KernelArgs& a) noexcept {  // RT-safe
  auto& st = *static_cast<TransientState*>(a.state);
  const uint32_t n = a.frames;
  if (n == 0) return;
  const float* L = a.in[0];
  const float* R = a.in[1];
  const float thIn = a.in[2][0], rtIn = a.in[3][0], fcIn = a.in[4][0];
  float* amount = a.out[0];
  float* bang = a.out[1];
  // Per call: the prefilter for Focus (two tan, only when it moved), the bang's threshold and retrigger.
  const double fc = std::isfinite(fcIn) ? static_cast<double>(fcIn) : kTransientFocusHz;
  if (fc != st.focus) {
    const TransientPrefilter f = transientPrefilter(st.fs, fc);
    st.a1 = f.a1, st.a2 = f.a2, st.a3 = f.a3;
    st.focus = fc;
  }
  const float thr = std::isfinite(thIn) ? std::clamp(thIn, 0.0f, 1.0f) : static_cast<float>(kTransientThreshold);
  const float rearm = std::max(thr - static_cast<float>(kTransientHysteresis), 0.5f * thr);
  const double rtMin = kTransientRetriggerMin * st.fs, rtMax = kTransientRetriggerMax * st.fs;
  const double rt = std::isfinite(rtIn) ? std::clamp(static_cast<double>(rtIn), rtMin, rtMax) : kTransientRetrigger * st.fs;
  const auto retrig = static_cast<uint32_t>(rt + 0.5);

  const __m128d a1 = _mm_set1_pd(st.a1), a2 = _mm_set1_pd(st.a2), a3 = _mm_set1_pd(st.a3), k = _mm_set1_pd(kTransientK);
  const __m128d two = _mm_set1_pd(2.0), one = _mm_set1_pd(1.0), zero = _mm_setzero_pd(), half = _mm_set1_pd(0.5);
  const __m128d bias = _mm_set1_pd(kTransientRectBias), c03 = _mm_set1_pd(std::sqrt(kTransientRectBias));
  const __m128d rgain = _mm_set1_pd(kTransientRectGain);
  const __m128d P = _mm_set1_pd(st.p), omP = _mm_set1_pd(1.0 - st.p), pq18 = _mm_set1_pd((1.0 - st.p) * 0.18);
  const __m128d R1 = _mm_set1_pd(st.r1), D = _mm_set1_pd(st.d), A2 = _mm_set1_pd(st.a2c), R2 = _mm_set1_pd(st.r2);
  const __m128d H = _mm_set1_pd(st.hold), mone = _mm_set1_pd(-1.0);
  __m128d s1 = _mm_load_pd(st.s1), s2 = _mm_load_pd(st.s2), env1 = _mm_load_pd(st.env1), pk = _mm_load_pd(st.pk);
  __m128d X = _mm_load_pd(st.x), env2 = _mm_load_pd(st.env2), Y = _mm_load_pd(st.y), cnt = _mm_load_pd(st.cnt);
  uint32_t armed = st.armed, since = st.since;
  for (uint32_t i = 0; i < n; ++i) {
    const __m128d x = _mm_setr_pd(static_cast<double>(L[i]), static_cast<double>(R[i]));
    // The prefilter (the model's order of operations).
    const __m128d v3 = _mm_sub_pd(x, s2);
    const __m128d v1 = _mm_add_pd(_mm_mul_pd(a1, s1), _mm_mul_pd(a2, v3));
    const __m128d v2 = _mm_add_pd(_mm_add_pd(s2, _mm_mul_pd(a2, s1)), _mm_mul_pd(a3, v3));
    s1 = _mm_sub_pd(_mm_mul_pd(two, v1), s1);
    s2 = _mm_sub_pd(_mm_mul_pd(two, v2), s2);
    const __m128d hp = _mm_sub_pd(_mm_sub_pd(x, v2), _mm_mul_pd(k, v1));
    const __m128d r = _mm_mul_pd(_mm_sub_pd(_mm_sqrt_pd(_mm_add_pd(_mm_mul_pd(hp, hp), bias)), c03), rgain);
    // env1: the adaptive attack from the peak hold (PK and env1 of the previous sample).
    __m128d q = _mm_sub_pd(_mm_mul_pd(_mm_sub_pd(r, _mm_mul_pd(_mm_set1_pd(3.2), env1)), recip0(pk)), _mm_set1_pd(0.92));
    q = clamp(q, zero, one);
    const __m128d att = _mm_add_pd(P, _mm_mul_pd(_mm_mul_pd(pq18, q), q));
    __m128d w = _mm_mul_pd(_mm_sub_pd(r, env1), recip0(env1));
    w = _mm_mul_pd(_mm_add_pd(clamp(w, mone, one), one), half);
    const __m128d c = _mm_add_pd(_mm_mul_pd(att, w), _mm_mul_pd(_mm_sub_pd(one, w), R1));
    env1 = _mm_add_pd(_mm_mul_pd(_mm_sub_pd(one, c), env1), _mm_mul_pd(c, r));
    // env2: the program-dependent release (X of the previous sample), Y, mix.
    const __m128d rel = _mm_mul_pd(R2, _mm_sub_pd(one, _mm_mul_pd(_mm_set1_pd(0.35), _mm_sqrt_pd(X))));
    __m128d w2 = _mm_mul_pd(_mm_sub_pd(r, env2), recip0(env2));
    w2 = _mm_mul_pd(_mm_add_pd(clamp(w2, mone, one), one), half);
    const __m128d c2 = _mm_add_pd(_mm_mul_pd(w2, A2), _mm_mul_pd(_mm_sub_pd(one, w2), rel));
    const __m128d omc2 = _mm_sub_pd(one, c2);
    env2 = _mm_add_pd(_mm_mul_pd(omc2, env2), _mm_mul_pd(c2, r));
    Y = _mm_add_pd(_mm_mul_pd(omc2, Y), _mm_mul_pd(c2, env2));
    const __m128d mix = _mm_add_pd(_mm_mul_pd(_mm_set1_pd(0.12), Y), _mm_mul_pd(_mm_set1_pd(0.88), env2));
    // The peak hold: decays by D outside the hold; a new peak (≥ the decayed value) restarts it.
    const __m128d holding = _mm_cmpgt_pd(cnt, zero);
    const __m128d decayed = _mm_mul_pd(_mm_blendv_pd(D, one, holding), pk);
    const __m128d newpk = _mm_cmple_pd(decayed, r);
    pk = _mm_blendv_pd(decayed, r, newpk);
    cnt = _mm_blendv_pd(_mm_sub_pd(cnt, _mm_and_pd(holding, one)), H, newpk);
    X = _mm_blendv_pd(_mm_mul_pd(X, omP), one, _mm_and_pd(newpk, _mm_cmpgt_pd(r, _mm_set1_pd(1e-6))));
    // The amount: s = max(0, 0.5·u / sqrt(1 + u²) + 0.495), 0 where mix is 0.
    const __m128d live = _mm_cmpneq_pd(mix, zero);
    const __m128d ratio = _mm_and_pd(_mm_div_pd(env1, mix), live);
    const __m128d t = _mm_mul_pd(_mm_set1_pd(1.6), _mm_sub_pd(ratio, _mm_set1_pd(1.6)));
    const __m128d tt = _mm_mul_pd(t, t);
    const __m128d poly = _mm_add_pd(_mm_set1_pd(0.16489087), _mm_mul_pd(_mm_mul_pd(_mm_set1_pd(0.00985468), t), t));
    const __m128d u = _mm_add_pd(t, _mm_mul_pd(_mm_mul_pd(tt, t), poly));
    const __m128d sq = _mm_sqrt_pd(_mm_add_pd(one, _mm_mul_pd(u, u)));
    const __m128d s = _mm_and_pd(_mm_max_pd(zero, _mm_add_pd(_mm_div_pd(_mm_mul_pd(half, u), sq), _mm_set1_pd(0.495))), live);
    // Linked by the larger channel; the bang on its rising edge through Threshold while armed.
    const __m128 sf = _mm_cvtpd_ps(s);
    const float sl = std::max(_mm_cvtss_f32(sf), _mm_cvtss_f32(_mm_shuffle_ps(sf, sf, 1)));
    amount[i] = sl;
    bool fire = false;
    if (armed != 0) {
      fire = sl >= thr && sl > 0.0f;  // (s > 0: a silent, flushed detector never fires, whatever the threshold)
      if (fire) armed = 0, since = 0;
    } else if (since >= retrig && sl < rearm) {
      armed = 1;
    }
    bang[i] = fire ? std::bit_cast<float>(0xFFFFFFFFu) : 0.0f;
    since += since < std::numeric_limits<uint32_t>::max() ? 1u : 0u;
  }
  _mm_store_pd(st.s1, s1), _mm_store_pd(st.s2, s2), _mm_store_pd(st.env1, env1), _mm_store_pd(st.pk, pk);
  _mm_store_pd(st.x, X), _mm_store_pd(st.env2, env2), _mm_store_pd(st.y, Y), _mm_store_pd(st.cnt, cnt);
  keepSane(st.s1, kDecayWords);  // AU.1: a NaN / inf input does not latch the detector (it would never bang again)
  st.armed = armed, st.since = since;
}

}  // namespace

KernelFn findTransientKernel(Atom a, uint32_t lanes) noexcept {
  return a == Atom::Transient && lanes == 1 ? &transientKernel : nullptr;
}

void transientStateInit(void* state, double sampleRate) noexcept {  // RT-safe (the block is already zeroed)
  auto& st = *static_cast<TransientState*>(state);
  const double fs = sampleRate >= 1000.0 && std::isfinite(sampleRate) ? sampleRate : 48000.0;
  st.fs = fs;
  const TransientPrefilter f = transientPrefilter(fs, kTransientFocusHz);
  st.a1 = f.a1, st.a2 = f.a2, st.a3 = f.a3;
  st.focus = kTransientFocusHz;
  st.p = coefOf(kTransientPeakSeconds, fs);
  st.r1 = coefOf(kTransientRelease1, fs);
  st.d = std::exp(-1.0 / (kTransientDecaySeconds * fs));
  st.a2c = coefOf(kTransientAttack2, fs);
  st.r2 = coefOf(kTransientRelease2, fs);
  // (the model's int(float32(28) · float32(0.001 · fs)))
  st.hold = static_cast<double>(static_cast<int32_t>(static_cast<float>(kTransientHoldMs) * static_cast<float>(0.001 * fs)));
  st.armed = 1;
  st.since = std::numeric_limits<uint32_t>::max();
}

bool transientStateSmall(const void* state, float eps) noexcept {  // RT-safe
  const auto* w = static_cast<const double*>(state);
  for (size_t i = 0; i < kDecayWords; ++i)
    if (!(std::fabs(w[i]) <= static_cast<double>(eps))) return false;
  return true;
}

bool transientStateFlush(void* state) noexcept {  // RT-safe
  auto* w = static_cast<double*>(state);
  bool any = false;
  for (size_t i = 0; i < kDecayWords; ++i) any |= w[i] != 0.0;
  std::memset(w, 0, kDecayWords * sizeof(double));
  auto& st = *static_cast<TransientState*>(state);
  st.cnt[0] = st.cnt[1] = 0.0;
  st.armed = 1;
  return any;
}

}  // namespace pq::dsp::detail
