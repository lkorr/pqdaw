// SI.1: the `widen` atom (pq/dsp/atoms.h "Stereo"): outL = L + g·D(M), outR = R − g·D(M), M = (L + R) / 2, D a short
// delay through three Schroeder all-passes (a decorrelator: |D| = 1 at every frequency).

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

#include "kernels_common.h"
#include "pq/dsp/atom_state.h"

namespace pq::dsp::detail {

namespace {

// True if any of x[0 … n) is not ±0. RT-safe.
bool anyNonZero(const float* x, uint32_t n) noexcept {
  const __m256 mag = _mm256_castsi256_ps(_mm256_set1_epi32(0x7FFFFFFF));
  __m256 acc = _mm256_setzero_ps();
  uint32_t i = 0;
  for (; i + 8 <= n; i += 8) acc = _mm256_or_ps(acc, _mm256_and_ps(_mm256_loadu_ps(x + i), mag));
  const __m256i bits = _mm256_castps_si256(acc);
  bool any = _mm256_testz_si256(bits, bits) == 0;
  for (; i < n; ++i) any |= (std::bit_cast<uint32_t>(x[i]) & 0x7FFFFFFFu) != 0;
  return any;
}

float* ring(WidenState& st) noexcept { return reinterpret_cast<float*>(&st + 1); }
const float* ring(const WidenState& st) noexcept { return reinterpret_cast<const float*>(&st + 1); }

// SM: the inputs that are Spl patterns (bit 0 xL, 1 xR, 2 g: one value for the call, read at index 0; a settled param
// arrives so, a moving one as the compiler's ramp block).
template <uint32_t SM>
void widenKernel(const KernelArgs& a) noexcept {  // RT-safe
  auto& st = *static_cast<WidenState*>(a.state);
  const float* L = a.in[0];
  const float* R = a.in[1];
  const float* g = a.in[2];
  float* oL = a.out[0];
  float* oR = a.out[1];
  const uint32_t n = a.frames;
  if (n == 0) return;
  constexpr uint32_t sL = (SM & 1u) ? 0u : 1u, sR = (SM & 2u) ? 0u : 1u, sG = (SM & 4u) ? 0u : 1u;  // index strides
  if (!anyNonZero(g, n * sG + (1u - sG))) {  // (a Spl g: its one value)
    // Off for the whole call: the input, bit for bit, and nothing computed. The lines are emptied once (bounded:
    // ≈ 20 ms of floats), so the effect comes back in from silence under g's ramp, never from stale audio.
    if (st.cold == 0) {
      std::memset(ring(st), 0, static_cast<size_t>(st.floats) * sizeof(float));
      st.cold = 1;
    }
    if constexpr (sL == 0) std::fill(oL, oL + n, L[0]);
    else if (oL != L) std::memcpy(oL, L, n * sizeof(float));
    if constexpr (sR == 0) std::fill(oR, oR + n, R[0]);
    else if (oR != R) std::memcpy(oR, R, n * sizeof(float));
    return;
  }
  st.cold = 0;
  float* r0 = ring(st) + st.offset[0];
  float* r1 = ring(st) + st.offset[1];
  float* r2 = ring(st) + st.offset[2];
  float* r3 = ring(st) + st.offset[3];
  const uint32_t d0 = st.delay[0], d1 = st.delay[1], d2 = st.delay[2], d3 = st.delay[3];
  const uint32_t m0 = st.mask[0], m1 = st.mask[1], m2 = st.mask[2], m3 = st.mask[3];
  const float c = kWidenAllpassGain;
  uint32_t pos = st.pos;
  for (uint32_t i = 0; i < n; ++i, ++pos) {
    const float l = L[i * sL], r = R[i * sR];
    float x = r0[(pos - d0) & m0];
    r0[pos & m0] = 0.5f * (l + r);
    // w[n] = x[n] + c·w[n − d], y[n] = w[n − d] − c·w[n]
    float v = r1[(pos - d1) & m1], w = x + c * v;
    r1[pos & m1] = w;
    x = v - c * w;
    v = r2[(pos - d2) & m2], w = x + c * v;
    r2[pos & m2] = w;
    x = v - c * w;
    v = r3[(pos - d3) & m3], w = x + c * v;
    r3[pos & m3] = w;
    x = v - c * w;
    const float t = g[i * sG] * x;  // the same t on both sides: (L + t) + (R − t) is the input's sum
    oL[i] = l + t;
    oR[i] = r - t;
  }
  st.pos = pos;
  // AU.1: a NaN / inf that reached the all-pass rings recirculates for good; empty them once it shows at the outputs
  // (a ring's bad value reaches t within its delay, so a later call clears it).
  if (!allFinite(oL, n) || !allFinite(oR, n)) std::memset(ring(st), 0, static_cast<size_t>(st.floats) * sizeof(float));
}

}  // namespace

KernelFn findWidenKernel(Atom a, uint32_t lanes, uint32_t specMask) noexcept {
  static constexpr KernelFn kTable[8] = {&widenKernel<0>, &widenKernel<1>, &widenKernel<2>, &widenKernel<3>,
                                         &widenKernel<4>, &widenKernel<5>, &widenKernel<6>, &widenKernel<7>};
  return a == Atom::Widen && lanes == 1 ? kTable[specMask & 7u] : nullptr;
}

size_t widenStateBytes(double sampleRate) noexcept {  // RT-safe
  size_t floats = 0;
  for (uint32_t k = 0; k < 4; ++k) floats += std::bit_ceil(widenDelayFrames(k, sampleRate) + 1u);
  return (sizeof(WidenState) + floats * sizeof(float) + kStateAlign - 1) / kStateAlign * kStateAlign;
}

void widenStateInit(void* state, double sampleRate) noexcept {  // RT-safe (the block is already zeroed)
  auto& st = *static_cast<WidenState*>(state);
  uint32_t offset = 0;
  for (uint32_t k = 0; k < 4; ++k) {
    st.delay[k] = widenDelayFrames(k, sampleRate);
    const uint32_t cap = std::bit_ceil(st.delay[k] + 1u);
    st.mask[k] = cap - 1;
    st.offset[k] = offset;
    offset += cap;
  }
  st.floats = offset;
  st.pos = 0;
  st.cold = 1;
}

bool widenStateSmall(const void* state, float eps, bool historySmall) noexcept {  // RT-safe
  const auto& st = *static_cast<const WidenState*>(state);
  if (st.cold != 0 || historySmall) return true;
  const float* r = ring(st);
  const __m256 mag = _mm256_castsi256_ps(_mm256_set1_epi32(0x7FFFFFFF)), lim = _mm256_set1_ps(eps);
  uint32_t i = 0;
  for (; i + 8 <= st.floats; i += 8)  // (≤ is false for a NaN)
    if (_mm256_movemask_ps(_mm256_cmp_ps(_mm256_and_ps(_mm256_loadu_ps(r + i), mag), lim, _CMP_LE_OQ)) != 0xFF) return false;
  for (; i < st.floats; ++i)
    if (!(std::fabs(r[i]) <= eps)) return false;
  return true;
}

bool widenStateFlush(void* state) noexcept {  // RT-safe
  auto& st = *static_cast<WidenState*>(state);
  if (st.cold != 0) return false;
  const bool any = anyNonZero(ring(st), st.floats);
  std::memset(ring(st), 0, static_cast<size_t>(st.floats) * sizeof(float));
  st.cold = 1;
  return any;
}

}  // namespace pq::dsp::detail
