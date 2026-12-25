// SI.7: the `side_band` atom (pq/dsp/atoms.h "Stereo"): the side of a stereo pair, S = (L − R) / 2, kept only between two
// frequencies, the mid M = (L + R) / 2 turned in phase with it. out L = M' + S', out R = M' − S'.
//
// Linkwitz-Riley, 24 dB / octave: the side goes through the high-pass at `lo` and the low-pass at `hi` (each two equal
// 2nd-order Butterworth sections), the mid through the all-pass the pair sums to, LP4 + HP4 = (s² − √2 s + 1) / (s² + √2 s + 1):
// one section per cutoff. HP4 / (LP4 + HP4) = s⁴ / (s⁴ + 1) is real and positive, so S' stays in phase with M' and a
// panned sound never changes sides. The sections are Simper TPT SVFs in double; a cutoff's three have the same g and k and
// so one set of coefficients, which keeps that exact up to Nyquist.
//
// Only the engaged cutoff's sections run (three ticks, the mid's independent of the side's); with both off the call is a
// copy. The cutoffs are looked at once per kChunk frames: at rest that is two compares, on the move one tan per cutoff, and
// the coefficients (and the fades) go in a straight line over the chunk.

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

#include "kernels_common.h"
#include "pq/dsp/atom_state.h"

namespace pq::dsp::detail {

namespace {

constexpr uint32_t kChunk = 32;
constexpr double kDamping = std::numbers::sqrt2;  // 1 / Q of every section: 2nd-order Butterworth
constexpr double kLoEdge = 4.321928094887363, kHiEdge = 14.28771237954945;  // log2 of 20 Hz, 20 kHz: where a cutoff is off
constexpr double kNearHome = 1e-3;                                          // octaves: a glide this close is there
// A cutoff that is on glides (two one-poles, in octaves); a filter comes on AT its cutoff and fades, s-shaped. The mid's
// phase turns with both, so both are slow enough for the bass. In a model, what a jump of `lo` from off to 200 Hz puts an
// octave and more beside a 100 Hz tone is −51 dB of the tone; at 5 ms each it was −15 dB, and −1 dB swept up from 20 Hz. From
// off to 21 Hz it is −23 dB at 40 Hz and −28 dB at 100 Hz (a mute over 5 ms: −13 and −18; over 20 ms: −24 and −41).
constexpr double kGlideSeconds = 0.010, kFadeSeconds = 0.060;

// The sections' coefficients (a1, a2, a3) of a cutoff at log2 Hz.
void design(double* coef, double logHz, double rate) noexcept {  // RT-safe
  const double g = std::tan(std::numbers::pi * std::min(std::exp2(logHz), 0.49 * rate) / rate);
  coef[0] = 1.0 / (1.0 + g * (g + kDamping));
  coef[1] = g * coef[0];
  coef[2] = g * coef[1];
}

// One tick of an SVF: v1 the band output, v2 the low-pass.
__forceinline void tick(double* ic, const double* a, double x, double& v1, double& v2) noexcept {
  const double v3 = x - ic[1];
  v1 = a[0] * ic[0] + a[1] * v3;
  v2 = ic[1] + a[1] * ic[0] + a[2] * v3;
  ic[0] = 2.0 * v1 - ic[0];
  ic[1] = 2.0 * v2 - ic[1];
}
__forceinline double highPass4(double* ic, const double* a, double x) noexcept {
  double v1, v2;
  tick(ic, a, x, v1, v2);
  x = x - kDamping * v1 - v2;
  tick(ic + 2, a, x, v1, v2);
  return x - kDamping * v1 - v2;
}
__forceinline double lowPass4(double* ic, const double* a, double x) noexcept {
  double v1, v2;
  tick(ic, a, x, v1, v2);
  tick(ic + 2, a, v2, v1, v2);
  return v2;
}
// What the all-pass takes from its input: x − AP(x) = 2 k v1.
__forceinline double turned(double* ic, const double* a, double x) noexcept {
  double v1, v2;
  tick(ic, a, x, v1, v2);
  return 2.0 * kDamping * v1;
}

// What a chunk starts from and what is added per frame (0 where nothing moves).
struct Move {
  double coef[2][3], dCoef[2][3];
  double mixLo, dMixLo, mixHi, dMixHi, width, dWidth;
};

// m frames. kLow, kHigh: the sides that run (a side at mix 0 throughout does not); kMoving: something changes over the
// chunk, or a side is not fully faded in.
template <bool kLow, bool kHigh, bool kMoving>
void frames(SideBandState& st, Move& mv, const float* L, uint32_t sL, const float* R, uint32_t sR, float* oL, float* oR,
            uint32_t m) noexcept {  // RT-safe
  double ic[12];
  std::memcpy(ic, st.ic, sizeof ic);
  double width = mv.width;
  for (uint32_t i = 0; i < m; ++i) {
    const double l = L[i * sL], r = R[i * sR];
    if constexpr (kMoving) {
      for (uint32_t s = kLow ? 0u : 1u; s < (kHigh ? 2u : 1u); ++s)
        for (uint32_t c = 0; c < 3; ++c) mv.coef[s][c] += mv.dCoef[s][c];
      mv.mixLo += mv.dMixLo;
      mv.mixHi += mv.dMixHi;
      width += mv.dWidth;
    }
    double mid = 0.5 * (l + r), side = 0.5 * (l - r);
    if constexpr (kLow) {  // (mid and side fade by one factor: they stay a pair)
      const double y = highPass4(ic, mv.coef[0], side), d = turned(ic + 4, mv.coef[0], mid);
      side = kMoving ? side + mv.mixLo * (y - side) : y;
      mid -= kMoving ? mv.mixLo * d : d;
    }
    if constexpr (kHigh) {
      const double y = lowPass4(ic + 6, mv.coef[1], side), d = turned(ic + 10, mv.coef[1], mid);
      side = kMoving ? side + mv.mixHi * (y - side) : y;
      mid -= kMoving ? mv.mixHi * d : d;
    }
    side *= width;
    oL[i] = static_cast<float>(mid + side);
    oR[i] = static_cast<float>(mid - side);
  }
  std::memcpy(st.ic, ic, sizeof ic);
}

double fadeShape(double p) noexcept { return p * p * (3.0 - 2.0 * p); }

// The side's level by how far apart the cutoffs are, each from its edge as far as its filter has faded in. (Met to a
// logarithm's rounding is met: exactly 0, so the two outputs are the same floats.)
double widthOf(const SideBandState& st) noexcept {
  const double lo = kLoEdge + fadeShape(st.mixLo) * (st.lo - kLoEdge), hi = kHiEdge - fadeShape(st.mixHi) * (kHiEdge - st.hi);
  const double apart = hi - lo;
  return apart <= 1e-6 ? 0.0 : std::min(apart / kSideBandMeetOctaves, 1.0);
}

// Where the cutoffs go: the values at a chunk's last frame. At or past its edge a cutoff is off, and so is a NaN.
void aim(SideBandState& st, float lo, float hi) noexcept {  // RT-safe
  if (std::bit_cast<uint32_t>(lo) != std::bit_cast<uint32_t>(st.loHz)) {
    st.loHz = lo;
    st.aimLo = lo > kSideBandLoOffHz ? std::log2(std::min(static_cast<double>(lo), 20000.0)) : kLoEdge;
  }
  if (std::bit_cast<uint32_t>(hi) != std::bit_cast<uint32_t>(st.hiHz)) {
    st.hiHz = hi;
    st.aimHi = hi < kSideBandHiOffHz ? std::log2(std::max(static_cast<double>(hi), 20.0)) : kHiEdge;
  }
}

// One chunk of a cutoff's glide: the first pole after the aim, the cutoff after it.
void glide(double& at, double& pole, double aim, double c) noexcept {
  pole += (aim - pole) * c;
  at += (pole - at) * c;
  if (std::fabs(aim - at) < kNearHome && std::fabs(aim - pole) < kNearHome) at = pole = aim;
}

void copy(float* out, const float* in, uint32_t stride, uint32_t n) noexcept {
  if (stride == 0) std::fill(out, out + n, in[0]);
  else if (out != in) std::memcpy(out, in, n * sizeof(float));
}

// Every input a block or a Spl value (one value for the call, read at index 0: KernelArgs::splMask). A settled param
// arrives as a Spl value, a moving one as the compiler's ramp block.
void sideBandKernel(const KernelArgs& a) noexcept {  // RT-safe
  auto& st = *static_cast<SideBandState*>(a.state);
  const float *L = a.in[0], *R = a.in[1], *lo = a.in[2], *hi = a.in[3];
  float *oL = a.out[0], *oR = a.out[1];
  const uint32_t n = a.frames;
  const uint32_t sL = splBit(a.splMask, 0) ? 0u : 1u, sR = splBit(a.splMask, 1) ? 0u : 1u;
  const uint32_t sLo = splBit(a.splMask, 2) ? 0u : 1u, sHi = splBit(a.splMask, 3) ? 0u : 1u;
  bool ran = false;
  for (uint32_t i = 0, m = 0; i < n; i += m) {
    m = std::min(kChunk, n - i);
    aim(st, lo[(i + m - 1) * sLo], hi[(i + m - 1) * sHi]);
    const bool wantLo = st.aimLo > kLoEdge, wantHi = st.aimHi < kHiEdge;
    if (!wantLo && !wantHi && st.mixLo == 0.0 && st.mixHi == 0.0) {  // off: the input, bit for bit, and nothing computed
      st.fresh = 0;
      if (sLo == 0 && sHi == 0) m = n - i;  // (for the rest of the call)
      copy(oL + i, L + i * sL, sL, m);
      copy(oR + i, R + i * sR, sR, m);
      continue;
    }
    ran = true;
    // From off a filter starts at its cutoff (its sections are empty: it comes in from silence).
    if (wantLo && st.mixLo == 0.0) st.lo = st.poleLo = st.aimLo, design(st.coef[0], st.lo, st.rate);
    if (wantHi && st.mixHi == 0.0) st.hi = st.poleHi = st.aimHi, design(st.coef[1], st.hi, st.rate);
    if (st.fresh != 0) {  // the first frames of its life: on is on, nothing to fade from
      st.fresh = 0;
      st.mixLo = wantLo ? 1.0 : 0.0, st.mixHi = wantHi ? 1.0 : 0.0;
      st.width = widthOf(st);
    }
    const bool goLo = wantLo && st.lo != st.aimLo, goHi = wantHi && st.hi != st.aimHi;
    const bool fading = st.mixLo != (wantLo ? 1.0 : 0.0) || st.mixHi != (wantHi ? 1.0 : 0.0), moving = goLo || goHi || fading;
    Move mv;
    std::memcpy(mv.coef, st.coef, sizeof mv.coef);
    mv.mixLo = fadeShape(st.mixLo), mv.mixHi = fadeShape(st.mixHi), mv.width = st.width;
    bool low = wantLo, high = wantHi;
    if (moving) {
      if (goLo || goHi) {
        const double c = m == kChunk ? st.glide : 1.0 - std::exp(-static_cast<double>(m) / (st.rate * kGlideSeconds));
        if (goLo) glide(st.lo, st.poleLo, st.aimLo, c), design(st.coef[0], st.lo, st.rate);
        if (goHi) glide(st.hi, st.poleHi, st.aimHi, c), design(st.coef[1], st.hi, st.rate);
      }
      low = low || st.mixLo != 0.0, high = high || st.mixHi != 0.0;  // (or still fading out)
      const double fade = static_cast<double>(m) / (st.rate * kFadeSeconds), perFrame = 1.0 / m;
      st.mixLo = wantLo ? std::min(1.0, st.mixLo + fade) : std::max(0.0, st.mixLo - fade);
      st.mixHi = wantHi ? std::min(1.0, st.mixHi + fade) : std::max(0.0, st.mixHi - fade);
      st.width = widthOf(st);
      for (uint32_t s = 0; s < 2; ++s)
        for (uint32_t c = 0; c < 3; ++c) mv.dCoef[s][c] = (st.coef[s][c] - mv.coef[s][c]) * perFrame;
      mv.dMixLo = (fadeShape(st.mixLo) - mv.mixLo) * perFrame, mv.dMixHi = (fadeShape(st.mixHi) - mv.mixHi) * perFrame;
      mv.dWidth = (st.width - mv.width) * perFrame;
    }
    using Fn = void (*)(SideBandState&, Move&, const float*, uint32_t, const float*, uint32_t, float*, float*, uint32_t) noexcept;
    static constexpr Fn kFrames[2][2][2] = {{{&frames<false, false, false>, &frames<false, false, true>},
                                             {&frames<false, true, false>, &frames<false, true, true>}},
                                            {{&frames<true, false, false>, &frames<true, false, true>},
                                             {&frames<true, true, false>, &frames<true, true, true>}}};
    kFrames[low][high][moving](st, mv, L + i * sL, sL, R + i * sR, sR, oL + i, oR + i, m);
    // Faded out: it comes back from silence, not from what it held.
    if (!wantLo && st.mixLo == 0.0) std::fill(st.ic, st.ic + 6, 0.0);
    if (!wantHi && st.mixHi == 0.0) std::fill(st.ic + 6, st.ic + 12, 0.0);
  }
  if (ran) keepSane(st.ic, 12);  // AU.1
}

}  // namespace

KernelFn findSideBandKernel(Atom a, uint32_t lanes) noexcept { return a == Atom::SideBand && lanes == 1 ? &sideBandKernel : nullptr; }

void sideBandStateInit(void* state, double sampleRate) noexcept {  // RT-safe (the block is already zeroed)
  auto& st = *static_cast<SideBandState*>(state);
  st.rate = std::max(sampleRate, 8000.0);
  st.glide = 1.0 - std::exp(-static_cast<double>(kChunk) / (st.rate * kGlideSeconds));
  st.lo = st.poleLo = st.aimLo = kLoEdge;
  st.hi = st.poleHi = st.aimHi = kHiEdge;
  st.width = 1.0;
  st.fresh = 1;  // (loHz, hiHz are 0: `aim` reads the first call's values; a lo of 0 Hz is off already, hi is set below)
  st.hiHz = 20000.0f;
}

bool sideBandStateSmall(const void* state, float eps) noexcept {  // RT-safe
  const auto& st = *static_cast<const SideBandState*>(state);
  bool small = true;
  for (const double v : st.ic) small = small && std::fabs(v) <= eps;  // (≤ is false for a NaN)
  return small;
}

bool sideBandStateFlush(void* state) noexcept {  // RT-safe
  auto& st = *static_cast<SideBandState*>(state);
  bool any = false;
  for (double& v : st.ic) any = any || v != 0.0, v = 0.0;
  return any;
}

}  // namespace pq::dsp::detail
