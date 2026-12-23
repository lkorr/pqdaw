#pragma once

// AQ.5: the design of a filter whose inputs move, eight at once in float: the eight lanes of a voice group at one frame, or
// eight frames of a one-lane filter. A design in double (svf_design.cpp) takes 60 … 540 ns, and a filter whose cutoff an LFO
// or an envelope moves needs one per lane and frame: an Auto Filter inside an x8 instrument cost 23 % of a core for two
// notes. A plain float port of those formulas is useless (a bell at 100 Hz: the error is as large as the signal), because
// their numerators are differences of nearly equal numbers. This is the same filter in variables where nothing cancels.
//
// w = 2π·fc / sr, ζ = 1 / 2Q; the pole pair is e^(−a ± jθ), a = ζ·w, θ = w·√(1 − ζ²) (ζ > 1: θ imaginary, the same
// formulas). With
//   c = cosh a − 1,  d = 1 − cos θ,  κ = 1 − cos w,  δ = c + d − κ,  S = sinh a,  E = e^a = 1 + c + S
// matched()'s polynomials, divided by 2·e^(−a) (its P, M) and 4·e^(−2a) (its squares), are
//   P = c + d,  M = 2 + c − d,  R = √(P·M) (= g·M),  |A(e^jw)|² = δ² + 2κ·c·(2 − d)
// and svfKernelCoefs of its result:
//   d1 = −(P + 2S) / E,  b1 = R / E,  b2 = P / E,  m0 = cHp,  h1 = ½cBp − S·cHp / R,  h2 = ½(cLp − cHp)
//   allpass   cHp = 1, ½cBp = −S / R
//   notch     cHp = (P / M)·(2 − κ) / κ
//   highpass  cHp = 2Q·√(δ² + 2κ·c·(2 − d)) / (κ·M)
//   lowpass   cHp = r / M, ½cBp = ½(P + r) / R, r² = 8Q²·Φ(−a²) + 2Φ(w²) − 4Q²·c·d − 4δ + 2(Q² − 1)·δ² / κ + P²
//   bandpass  cHp = 2·√N / M, ½cBp = √(c·(2 − d) + δ·ρ) / R, where ρ = P / κ, N = c·(2 − d) − δ − (1 − κ)·(ρ² − 1)
//   bell, boost G: cHp = r / M, ½cBp = X / R, r² = ρ²·(2 − κ)² + 4G²·N,
//             X = G·√(N·(r + ρ·(2 + κ)) / (r + ρ·(2 − κ)) + ρ² − 1); a cut is the inverse filter: (M, S) and (r, X) trade
// c, d, κ and δ are values of one entire function, Φ(t) = cos √t − 1 + t/2 (t < 0: cosh √−t − 1 − |t|/2): nine terms of its
// series, no exp, sin or cos. δ ≈ w²a²/12 is Φ(−a²) + (Φ(w²) − Φ(θ²)); from Q ≈ 3 on the bracket is a small difference and
// is taken as a²/2·(1 − s(x1)·s(x2)), s(x) = sin x / x, x1,2 = (w ± θ) / 2 (cos θ − cos w = 2·sin x1·sin x2).
//
// Largest error of the response against the double design, relative to its peak (cutoffs 10 Hz ... 0.49 sr at 48 and 384 kHz,
// Q 0.3 ... 30, a bell's gain within 24 dB, 40000 designs each): median -125 dB, 99 % below -95, worst -81 (all in the last
// percent before the Nyquist frequency); no unstable one. tests/dsp/test_svf_moving.cpp has the bounds on the sound.
// Not here: the shelves (a 16-point fit per section), and the points the series or a float's digits do not reach, which the
// kernel designs in double (kernels_svf.cpp): a² > kMaxA2 (a heavily overdamped section: Q < 0.31 at the Nyquist frequency,
// < 0.1 at 7 kHz) and a bell beyond kMaxGain.
//
// Every operation is per lane: a design depends on its own inputs only, never on what else is in the vector.

#include <immintrin.h>

#include <cstdint>

#include "pq/dsp/svf_design.h"

namespace pq::dsp::detail::svfmoving {

using V = __m256;
__forceinline V all(float x) noexcept { return _mm256_set1_ps(x); }
__forceinline V add(V a, V b) noexcept { return _mm256_add_ps(a, b); }
__forceinline V sub(V a, V b) noexcept { return _mm256_sub_ps(a, b); }
__forceinline V mul(V a, V b) noexcept { return _mm256_mul_ps(a, b); }
__forceinline V dvd(V a, V b) noexcept { return _mm256_div_ps(a, b); }
__forceinline V root(V a) noexcept { return _mm256_sqrt_ps(_mm256_max_ps(a, _mm256_setzero_ps())); }
__forceinline V fma(V a, V b, V c) noexcept { return _mm256_fmadd_ps(a, b, c); }    // a·b + c
__forceinline V fms(V a, V b, V c) noexcept { return _mm256_fmsub_ps(a, b, c); }    // a·b − c
__forceinline V fnma(V a, V b, V c) noexcept { return _mm256_fnmadd_ps(a, b, c); }  // c − a·b
__forceinline V neg(V a) noexcept { return _mm256_xor_ps(a, all(-0.0f)); }
__forceinline V pick(V m, V a, V b) noexcept { return _mm256_blendv_ps(b, a, m); }  // m ? a : b
__forceinline V less(V a, V b) noexcept { return _mm256_cmp_ps(a, b, _CMP_LT_OQ); }
__forceinline uint32_t bits(V m) noexcept { return static_cast<uint32_t>(_mm256_movemask_ps(m)); }
// NaN → `nan`, else clamped (svf_design.cpp sanitise).
__forceinline V sane(V x, float lo, V hi, float nan) noexcept {
  return pick(_mm256_cmp_ps(x, x, _CMP_UNORD_Q), all(nan), _mm256_min_ps(_mm256_max_ps(x, all(lo)), hi));
}

inline constexpr float kMaxA2 = 25.0f;      // the largest a² (= −t) the series below is good for
inline constexpr float kLinearBelow = 0.01f;  // svf_design.cpp kMatchedMin: below this w a design is bilinear
inline constexpr float kHighQ = 0.03f;      // ζ² below which δ takes the product form
inline constexpr float kMaxGain = 251.0f;   // a bell's G, 48 dB

// Φ(t) = cos √t − 1 + t/2 for −kMaxA2 ≤ t ≤ π²: 1/4! − t/6! + t²/8! − …
__forceinline V phi(V t) noexcept {
  V r = all(4.1103176e-19f);
  r = fma(r, t, all(-1.5619207e-16f));
  r = fma(r, t, all(4.7794773e-14f));
  r = fma(r, t, all(-1.1470746e-11f));
  r = fma(r, t, all(2.0876757e-9f));
  r = fma(r, t, all(-2.7557319e-7f));
  r = fma(r, t, all(2.4801587e-5f));
  r = fma(r, t, all(-1.3888889e-3f));
  r = fma(r, t, all(4.1666668e-2f));
  return mul(mul(r, t), t);
}
// 1 − sin x / x at x² = t, 0 ≤ t ≤ π².
__forceinline V oneMinusSinc(V t) noexcept {
  V r = all(-2.8114573e-15f);
  r = fma(r, t, all(7.6471637e-13f));
  r = fma(r, t, all(-1.6059044e-10f));
  r = fma(r, t, all(2.5052108e-8f));
  r = fma(r, t, all(-2.7557319e-6f));
  r = fma(r, t, all(1.9841270e-4f));
  r = fma(r, t, all(-8.3333333e-3f));
  r = fma(r, t, all(1.6666667e-1f));
  return mul(r, t);
}

// What one Q gives: once per call while it stands still.
struct Damp {
  V q, q2, z2, b2;  // Q, Q², ζ², 1 − ζ²
  V u1, u2, high;   // (x1 / w)², (x2 / w)² and the lanes that use them (δ's product form)
  uint32_t anyHigh;
};
__forceinline Damp damp(V q) noexcept {
  Damp r;
  r.q = q;
  r.q2 = mul(q, q);
  r.z2 = dvd(all(0.25f), r.q2);
  r.b2 = sub(all(1.0f), r.z2);
  r.high = less(r.z2, all(kHighQ));
  r.anyHigh = bits(r.high);
  r.u1 = r.u2 = _mm256_setzero_ps();
  if (r.anyHigh != 0) {
    const V s = add(all(1.0f), root(r.b2));
    const V x1 = mul(all(0.5f), s), x2 = dvd(mul(all(0.5f), r.z2), s);
    r.u1 = mul(x1, x1);
    r.u2 = mul(x2, x2);
  }
  return r;
}

// What one cutoff gives, shared by the sections.
struct Rate {
  V wPerHz, maxHz;  // SvfState's (initState)
  bool bilinear;
};
struct Freq {
  V t, pw, kap, iKap, lin;  // w², Φ(w²), κ, 1 / κ, the bilinear lanes
  uint32_t anyLin;
};
__forceinline Freq freq(V hz, const Rate& rate) noexcept {
  Freq f;
  const V w = mul(sane(hz, 1e-3f, rate.maxHz, 1000.0f), rate.wPerHz);
  f.t = mul(w, w);
  f.pw = phi(f.t);
  f.kap = fms(all(0.5f), f.t, f.pw);
  f.iKap = dvd(all(1.0f), f.kap);
  f.lin = rate.bilinear ? _mm256_castsi256_ps(_mm256_set1_epi32(-1)) : less(w, all(kLinearBelow));
  f.anyLin = bits(f.lin);
  return f;
}

// The bell's gain: the boost (≥ 1) and the lanes that cut. Its poles are those of Q·√G.
struct Gain {
  V G, cut;
};
__forceinline Gain gainOf(V amplitude) noexcept {
  const V g = sane(amplitude, 1e-6f, all(1e6f), 1.0f);
  Gain r;
  r.cut = less(g, all(1.0f));
  r.G = pick(r.cut, dvd(all(1.0f), g), g);
  return r;
}

struct Coefs8 {
  V d1, b1, b2, m0, h1, h2;  // SvfKernelCoefs
};

template <SvfMode kMode>
__forceinline Coefs8 section(const Freq& f, const Damp& q, const Gain& gain) noexcept {
  const V one = all(1.0f), two = all(2.0f), half = all(0.5f);
  const V a2 = mul(q.z2, f.t), th2 = mul(q.b2, f.t);
  const V pa = phi(neg(a2)), pt = phi(th2);
  const V c = fma(half, a2, pa), d = fms(half, th2, pt);
  V dl = add(pa, sub(f.pw, pt));
  if (q.anyHigh != 0) {
    const V e1 = oneMinusSinc(mul(q.u1, f.t)), x = mul(q.u2, f.t);
    const V e2 = mul(x, fnma(x, all(8.3333333e-3f), all(1.6666667e-1f)));  // (x2 < 0.03: two terms)
    dl = pick(q.high, fma(mul(half, a2), fnma(e1, e2, add(e1, e2)), pa), dl);
  }
  const V P = add(c, d), M = add(two, sub(c, d));
  const V S = root(mul(c, add(c, two))), R = root(mul(P, M));
  Coefs8 o;
  if constexpr (kMode != SvfMode::Bell) {
    // 1 / E, 1 / R and 1 / M from one division.
    const V E = add(add(one, c), S), RM = mul(R, M), inv = dvd(one, mul(E, RM));
    const V iE = mul(inv, RM), iR = mul(inv, mul(E, M)), iM = mul(inv, mul(E, R));
    o.d1 = neg(mul(fma(two, S, P), iE));
    o.b1 = mul(R, iE);
    o.b2 = mul(P, iE);
    if constexpr (kMode == SvfMode::Allpass) {
      o.m0 = one;
      o.h1 = mul(mul(all(-2.0f), S), iR);
      o.h2 = _mm256_setzero_ps();
    } else if constexpr (kMode == SvfMode::Notch) {
      o.m0 = mul(mul(P, iM), mul(sub(two, f.kap), f.iKap));
      o.h1 = neg(mul(mul(S, o.m0), iR));
      o.h2 = mul(half, sub(one, o.m0));
    } else if constexpr (kMode == SvfMode::Highpass) {
      const V T = fma(dl, dl, mul(mul(two, f.kap), mul(c, sub(two, d))));
      o.m0 = mul(mul(mul(two, q.q), root(T)), mul(f.iKap, iM));
      o.h1 = neg(mul(mul(S, o.m0), iR));
      o.h2 = mul(all(-0.5f), o.m0);
    } else if constexpr (kMode == SvfMode::Lowpass) {
      const V x = mul(dl, f.iKap);
      V r2 = fma(all(8.0f), mul(q.q2, pa), mul(two, f.pw));
      r2 = fnma(mul(all(4.0f), mul(q.q2, c)), d, r2);
      r2 = fnma(all(4.0f), dl, r2);
      r2 = fma(mul(two, sub(q.q2, one)), mul(dl, x), r2);
      const V r = root(fma(P, P, r2));
      o.m0 = mul(r, iM);
      o.h1 = mul(iR, fnma(S, o.m0, mul(half, add(P, r))));
      o.h2 = mul(half, sub(one, o.m0));
    } else {  // Bandpass
      const V x = mul(dl, f.iKap), cd = mul(c, sub(two, d));
      const V N = fnma(sub(one, f.kap), mul(x, add(two, x)), sub(cd, dl));
      o.m0 = mul(mul(two, root(N)), iM);
      o.h1 = mul(iR, fnma(S, o.m0, root(fma(dl, mul(P, f.iKap), cd))));
      o.h2 = mul(all(-0.5f), o.m0);
    }
  } else {
    const V x = mul(dl, f.iKap), rho = mul(P, f.iKap), r21 = mul(x, add(two, x)), cd = mul(c, sub(two, d));
    const V N = _mm256_max_ps(fnma(sub(one, f.kap), r21, sub(cd, dl)), _mm256_setzero_ps());
    const V A = mul(rho, sub(two, f.kap)), G2 = mul(gain.G, gain.G);
    const V r = root(fma(A, A, mul(mul(all(4.0f), G2), N)));
    const V X = mul(gain.G, root(fma(N, dvd(fma(rho, add(two, f.kap), r), add(r, A)), r21)));
    // The filter's own (M, S), and the other one's: the boost has the poles' and (r, X), a cut the reverse.
    const V pM = pick(gain.cut, r, M), pS = pick(gain.cut, X, S), zM = pick(gain.cut, M, r), zS = pick(gain.cut, S, X);
    const V num = fma(two, pS, P), den = add(pM, num);
    const V inv = dvd(two, mul(mul(den, pM), R));  // 2 / (den · pM · R)
    const V iDen2 = mul(inv, mul(pM, R)), iR = mul(mul(half, inv), mul(den, pM)), iPm = mul(mul(half, inv), mul(den, R));
    o.m0 = mul(zM, iPm);  // r / M, a cut M / r
    o.d1 = neg(mul(num, iDen2));
    o.b1 = mul(R, iDen2);
    o.b2 = mul(P, iDen2);
    o.h1 = mul(iR, fnma(pS, o.m0, zS));
    if (bits(gain.cut) != 0) {  // a cut's g is the boost's times √(M / r)
      const V s = root(o.m0);
      o.b1 = pick(gain.cut, dvd(o.b1, s), o.b1);
      o.h1 = pick(gain.cut, mul(o.h1, s), o.h1);
    }
    o.h2 = mul(half, sub(one, o.m0));
  }
  if (f.anyLin != 0) {  // bilinear lanes: g = tan(w / 2), the prototype's mix
    const V g2 = dvd(f.kap, sub(two, f.kap)), g = root(g2), iQ = dvd(one, q.q);
    V k = iQ;
    Coefs8 b;
    if constexpr (kMode == SvfMode::Bell) {
      const V wide = mul(gain.G, iQ);
      k = pick(gain.cut, wide, iQ);
      b.m0 = one;
      b.h1 = mul(half, sub(pick(gain.cut, iQ, wide), k));
      b.h2 = _mm256_setzero_ps();
    } else {
      constexpr bool kHp = kMode != SvfMode::Lowpass && kMode != SvfMode::Bandpass;
      constexpr bool kLp = kMode != SvfMode::Highpass && kMode != SvfMode::Bandpass;
      b.m0 = kHp ? one : _mm256_setzero_ps();
      b.h2 = all(kHp == kLp ? 0.0f : kLp ? 0.5f : -0.5f);
      b.h1 = kMode == SvfMode::Lowpass ? _mm256_setzero_ps() : mul(all(kMode == SvfMode::Allpass ? -1.0f : kHp ? -0.5f : 0.5f), iQ);
    }
    const V gk = fma(g, k, g2), i2 = dvd(two, add(one, gk));
    o.d1 = pick(f.lin, neg(mul(gk, i2)), o.d1);
    o.b1 = pick(f.lin, mul(g, i2), o.b1);
    o.b2 = pick(f.lin, mul(g2, i2), o.b2);
    o.m0 = pick(f.lin, b.m0, o.m0);
    o.h1 = pick(f.lin, b.h1, o.h1);
    o.h2 = pick(f.lin, b.h2, o.h2);
  }
  return o;
}

// The sections of a low pass or high pass cascade of n (svf_design.cpp spreadQ at Q = √½, interleaved): each at a fraction
// of the filter's Q that stands still but for the highest, topSection, which is topScale(n) times the Q input. The table
// holds damp(q) of the others.
constexpr uint32_t topSection(uint32_t n) noexcept { return n == 1 ? 0u : 1u; }
inline constexpr uint32_t kMaxSections = 16;  // (from 17 on the cascade runs in double)
struct FixedDamps {
  float q[kMaxSections], q2[kMaxSections], z2[kMaxSections], b2[kMaxSections], u1[kMaxSections], u2[kMaxSections];
};
struct FixedDampTable {
  FixedDamps d[kMaxSections + 1];
};
constexpr FixedDampTable makeFixedDamps() noexcept {
  FixedDampTable r{};
  for (uint32_t n = 1; n <= kMaxSections; ++n)
    for (uint32_t s = 0; s < n; ++s) {
      const uint32_t k = s % 2 == 0 ? s / 2 : n - 1 - s / 2;
      const double x = (2.0 * k + 1.0) * 3.14159265358979323846 / (4.0 * n);  // < π / 2
      double term = 1.0, cosx = 1.0;
      for (int i = 1; i < 16; ++i) {
        term *= -x * x / ((2.0 * i - 1.0) * (2.0 * i));
        cosx += term;
      }
      const double q = 1.0 / (2.0 * cosx), z2 = 0.25 / (q * q);
      FixedDamps& f = r.d[n];
      f.q[s] = static_cast<float>(q);
      f.q2[s] = static_cast<float>(q * q);
      f.z2[s] = static_cast<float>(z2);
      f.b2[s] = static_cast<float>(1.0 - z2);
      if (f.z2[s] < kHighQ) {
        double root = 1.0;
        for (int i = 0; i < 8; ++i) root = 0.5 * (root + (1.0 - z2) / root);
        const double x1 = 0.5 * (1.0 + root), x2 = 0.5 * z2 / (1.0 + root);
        f.u1[s] = static_cast<float>(x1 * x1);
        f.u2[s] = static_cast<float>(x2 * x2);
      }
    }
  return r;
}
inline constexpr FixedDampTable kFixedDamps = makeFixedDamps();
constexpr float topScale(uint32_t n) noexcept { return n == 1 ? 1.0f : kFixedDamps.d[n].q[topSection(n)] * 1.41421356f; }
__forceinline Damp fixedDamp(uint32_t n, uint32_t s) noexcept {
  const FixedDamps& f = kFixedDamps.d[n];
  Damp r{all(f.q[s]), all(f.q2[s]), all(f.z2[s]), all(f.b2[s]), all(f.u1[s]), all(f.u2[s]), V{}, 0};
  r.high = less(r.z2, all(kHighQ));
  r.anyHigh = bits(r.high);
  return r;
}

}  // namespace pq::dsp::detail::svfmoving
