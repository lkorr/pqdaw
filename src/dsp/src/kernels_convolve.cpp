// CV.1: the `convolve` atom (pq/dsp/atoms.h "Tables"): a call of the slot's convolution engine (pq/dsp/convolve.h).

#include <algorithm>
#include <bit>
#include <cstring>

#include "kernels_common.h"
#include "pq/dsp/atom_state.h"
#include "pq/dsp/convolve.h"
#include "pq/dsp/sample_slot.h"

namespace pq::dsp::detail {

namespace {

// True if any of x[0 … n) is not ±0 (OR of the magnitude bits, 8 at a time). RT-safe.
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

// BR.AA: input 2 the family position (pq/dsp/convolve.h "Families"): a Spl value or a block, read per tick. SM: the
// Spl inputs (bit i: input i a pattern, the table's prefix kB0 | kB1 | kB2) — x and right are blocks in every patch
// the lowering makes (global audio); a pattern there is expanded chunk by chunk on the stack.
template <uint32_t SM>
void convolveKernel(const KernelArgs& a) noexcept {  // RT-safe
  auto& st = *static_cast<ConvolveState*>(a.state);
  const auto* slot = static_cast<const SampleSlot*>(a.resource);
  ConvEngine* e = slot != nullptr ? slot->convolver() : nullptr;
  const uint32_t n = a.frames;
  constexpr bool kSplL = (SM & 1u) != 0, kSplR = (SM & 2u) != 0;
  constexpr uint32_t kPosStride = (SM & 4u) != 0 ? 0u : 1u;
  // BR.X: after the tail of silent input every history is empty (the old engine's output would stay 0): a fade has
  // nothing to cross, so it ends now (and a swap waiting for it — a unit that slept through it — goes in next sweep).
  if (e != nullptr && st.tail != 0 && st.silent >= st.tail && e->fading()) e->skipFade();  // (tail 0: unknown, a reset)
  const bool sound = (kSplL ? a.in[0][0] != 0.0f : anyNonZero(a.in[0], n)) || (kSplR ? a.in[1][0] != 0.0f : anyNonZero(a.in[1], n));
  if (sound) st.silent = 0;
  else st.silent += n;
  if (e == nullptr) {
    std::memset(a.out[0], 0, n * sizeof(float));
    std::memset(a.out[1], 0, n * sizeof(float));
    st.tail = 0;
    return;
  }
  if constexpr (!kSplL && !kSplR) {
    st.tail = e->run(a.in[0], a.in[1], a.out[0], a.out[1], n, a.in[2], kPosStride);
  } else {
    constexpr uint32_t kChunk = 256;
    float l[kChunk], r[kChunk];
    if constexpr (kSplL) std::fill(l, l + kChunk, a.in[0][0]);
    if constexpr (kSplR) std::fill(r, r + kChunk, a.in[1][0]);
    for (uint32_t done = 0; done < n;) {
      const uint32_t m = std::min(kChunk, n - done);
      const float* xl = kSplL ? l : a.in[0] + done;
      const float* xr = kSplR ? r : a.in[1] + done;
      st.tail = e->run(xl, xr, a.out[0] + done, a.out[1] + done, m, a.in[2] + static_cast<size_t>(done) * kPosStride, kPosStride);
      done += m;
    }
  }
}

}  // namespace

KernelFn findConvolveKernel(Atom a, uint32_t lanes, uint32_t specMask) noexcept {
  static constexpr KernelFn kTable[8] = {&convolveKernel<0>, &convolveKernel<1>, &convolveKernel<2>, &convolveKernel<3>,
                                         &convolveKernel<4>, &convolveKernel<5>, &convolveKernel<6>, &convolveKernel<7>};
  return a == Atom::Convolve && lanes == 1 ? kTable[specMask & 7u] : nullptr;
}

bool convolveStateSmall(const void* state) noexcept {  // RT-safe
  const auto& st = *static_cast<const ConvolveState*>(state);
  return st.silent >= st.tail;
}

}  // namespace pq::dsp::detail
