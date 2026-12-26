// CV.1: the `convolve` atom (pq/dsp/atoms.h "Tables"): a call of the slot's convolution engine (pq/dsp/convolve.h).

#include <algorithm>
#include <cmath>
#include <cstring>

#include "kernels_common.h"
#include "pq/dsp/atom_state.h"
#include "pq/dsp/convolve.h"
#include "pq/dsp/sample_slot.h"

namespace pq::dsp::detail {

namespace {

// True if any of x[0 … n) is above kConvQuiet, or no number. RT-safe.
bool anySound(const float* x, uint32_t n) noexcept {
  const __m256 sign = _mm256_set1_ps(-0.0f), most = _mm256_set1_ps(kConvQuiet);
  __m256 acc = _mm256_setzero_ps();
  uint32_t i = 0;
  for (; i + 8 <= n; i += 8) acc = _mm256_or_ps(acc, _mm256_cmp_ps(_mm256_andnot_ps(sign, _mm256_loadu_ps(x + i)), most, _CMP_NLE_UQ));
  bool any = _mm256_movemask_ps(acc) != 0;
  for (; i < n; ++i) any |= !(std::fabs(x[i]) <= kConvQuiet);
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
  const bool sound = anySound(a.in[0], kSplL ? 1u : n) || anySound(a.in[1], kSplR ? 1u : n);
  if (e == nullptr) {
    std::memset(a.out[0], 0, n * sizeof(float));
    std::memset(a.out[1], 0, n * sizeof(float));
    st.silent = sound ? 0 : st.silent + n;
    st.tail = 0;
    return;
  }
  // BR22.M: one caller at a time, and the engine once per block (ConvBlockCache). Without a known block (a bare
  // harness) every call runs it.
  ConvBlockCache& cache = *slot->convolverCache();
  const int64_t block = tConvBlock;
  const bool second = cache.busy.exchange(true, std::memory_order_acquire);
  if (second || (block != -1 && cache.block == block && cache.owner != a.state)) {
    uint32_t m = 0;
    if (!second) {
      if (cache.reader != a.state) {
        cache.reader = a.state;
        cache.read = 0;
      }
      m = std::min(n, cache.written - cache.read);
      for (uint32_t c = 0; c < 2; ++c) std::memcpy(a.out[c], cache.out[c] + cache.read, m * sizeof(float));
      cache.read += m;
      st.tail = cache.tail;
      cache.busy.store(false, std::memory_order_release);
    }
    for (uint32_t c = 0; c < 2; ++c) std::memset(a.out[c] + m, 0, (n - m) * sizeof(float));
    st.silent = 0;  // (awake: it has not seen its input)
    return;
  }
  // BR.X: after the tail of silent input every history is empty (the old engine's output would stay 0): a fade has
  // nothing to cross, so it ends now (and a swap waiting for it — a unit that slept through it — goes in next sweep).
  if (st.tail != 0 && st.silent >= st.tail && e->fading()) e->skipFade();  // (tail 0: unknown, a reset)
  cache.quiet = sound ? 0 : cache.quiet + n;
  st.silent = cache.quiet;
  bool flatL = !sound, flatR = !sound;  // one value for the whole call
  if constexpr (kSplL) flatL = true;
  if constexpr (kSplR) flatR = true;
  if (!flatL && !flatR) {
    st.tail = e->run(a.in[0], a.in[1], a.out[0], a.out[1], n, a.in[2], kPosStride);
  } else {
    // AU1225: what is not sound goes in as exact zeros, so the history is empty after the tail.
    constexpr uint32_t kChunk = 256;
    float l[kChunk], r[kChunk];
    if (flatL) std::fill(l, l + kChunk, sound ? a.in[0][0] : 0.0f);
    if (flatR) std::fill(r, r + kChunk, sound ? a.in[1][0] : 0.0f);
    for (uint32_t done = 0; done < n;) {
      const uint32_t m = std::min(kChunk, n - done);
      const float* xl = flatL ? l : a.in[0] + done;
      const float* xr = flatR ? r : a.in[1] + done;
      st.tail = e->run(xl, xr, a.out[0] + done, a.out[1] + done, m, a.in[2] + static_cast<size_t>(done) * kPosStride, kPosStride);
      done += m;
    }
  }
  if (cache.block != block || cache.owner != a.state) {
    cache.block = block;
    cache.owner = a.state;
    cache.reader = nullptr;
    cache.written = 0;
  }
  const uint32_t keep = std::min(n, ConvBlockCache::kFrames - cache.written);
  for (uint32_t c = 0; c < 2; ++c) std::memcpy(cache.out[c] + cache.written, a.out[c], keep * sizeof(float));
  cache.written += keep;
  cache.tail = st.tail;
  cache.busy.store(false, std::memory_order_release);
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
