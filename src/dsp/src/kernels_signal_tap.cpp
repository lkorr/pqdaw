// signal_tap (TX.spectrum): the analysis-tap sink. Semantics: pq/dsp/atoms.h; the ring: pq/core/tap_ring.h.
//
// Cost: unwatched, one relaxed load per call (TapRing::wanted); watched, a copy of the block per channel (8 lanes: the
// lanes summed first, in chunks on the stack, 8 frames per transposed sum).
//
// trace_tap (MX.7a): the same for n channels (n = KernelArgs::numIn, the Spl bits from KernelArgs::splMask — one
// function per lane count, whatever n: the work is a memcpy per channel per call, so a specialisation per mask would
// save a shift and a test per channel per block). All n channels go in one TapRing::write (one count publish), which is
// what keeps them sample-aligned for the reader. The 8-lane sums take n × 64 floats of stack (≤ 8 KB).

#include <algorithm>

#include "kernels_common.h"
#include "pq/core/tap_ring.h"

namespace pq::dsp::detail {
namespace {

template <uint32_t M>
void signalTap1(const KernelArgs& a) noexcept {  // RT-safe
  if (a.frames == 0 || a.resource == nullptr) return;
  auto* tap = const_cast<TapRing*>(static_cast<const TapRing*>(a.resource));
  if (!tap->wanted()) return;
  tap->write(a.in, kSignalTapChannels, a.frames, M);
}

// Frames [0, n) of a voice group's signal x (n × 8 floats; spl: one pattern of 8), summed over its 8 lanes into `sum`
// (32-byte aligned; silent lanes are 0).
__forceinline void sumLanes(const float* x, bool spl, uint32_t n, float* sum) noexcept {  // RT-safe
  uint32_t i = 0;
  if (!spl)  // SW.2: 8 frames at a time, one transposed horizontal sum (VoiceEngine::mixOutputs' form)
    for (; i + 8 <= n; i += 8) {
      const float* f = x + static_cast<size_t>(i) * kGroupLanes;
      __m256 v[8];
      for (uint32_t j = 0; j < 8; ++j) v[j] = _mm256_loadu_ps(f + j * kGroupLanes);
      const __m256 t0 = _mm256_hadd_ps(v[0], v[1]), t1 = _mm256_hadd_ps(v[2], v[3]);
      const __m256 t2 = _mm256_hadd_ps(v[4], v[5]), t3 = _mm256_hadd_ps(v[6], v[7]);
      const __m256 u0 = _mm256_hadd_ps(t0, t1), u1 = _mm256_hadd_ps(t2, t3);
      _mm256_store_ps(sum + i, _mm256_add_ps(_mm256_permute2f128_ps(u0, u1, 0x20), _mm256_permute2f128_ps(u0, u1, 0x31)));
    }
  for (; i < n; ++i) {
    const float* f = x + (spl ? 0u : static_cast<size_t>(i) * kGroupLanes);
    float s = 0.0f;
    for (uint32_t l = 0; l < kGroupLanes; ++l) s += f[l];
    sum[i] = s;
  }
}

// A voice group's signal: the sum over its 8 lanes.
template <uint32_t M>
void signalTap8(const KernelArgs& a) noexcept {  // RT-safe
  if (a.frames == 0 || a.resource == nullptr) return;
  auto* tap = const_cast<TapRing*>(static_cast<const TapRing*>(a.resource));
  if (!tap->wanted()) return;
  constexpr uint32_t kChunk = 128;
  alignas(32) float sum[kSignalTapChannels][kChunk];
  const float* ptr[kSignalTapChannels];
  for (uint32_t c = 0; c < kSignalTapChannels; ++c) ptr[c] = sum[c];
  for (uint32_t done = 0; done < a.frames; done += kChunk) {
    const uint32_t n = std::min(kChunk, a.frames - done);
    for (uint32_t c = 0; c < kSignalTapChannels; ++c) {
      const bool spl = (M >> c) & 1u;
      sumLanes(a.in[c] + (spl ? 0u : static_cast<size_t>(done) * kGroupLanes), spl, n, sum[c]);
    }
    tap->write(ptr, kSignalTapChannels, n);
  }
}

// ---- trace_tap (MX.7a): n channels, n and the Spl bits read from the call ----

void traceTap1(const KernelArgs& a) noexcept {  // RT-safe
  if (a.frames == 0 || a.resource == nullptr) return;
  auto* tap = const_cast<TapRing*>(static_cast<const TapRing*>(a.resource));
  if (!tap->wanted()) return;
  tap->write(a.in, std::min<uint32_t>(a.numIn, kTraceTapMaxChannels), a.frames, a.splMask);
}

void traceTap8(const KernelArgs& a) noexcept {  // RT-safe
  if (a.frames == 0 || a.resource == nullptr) return;
  auto* tap = const_cast<TapRing*>(static_cast<const TapRing*>(a.resource));
  if (!tap->wanted()) return;
  // (Channels the ring does not hold are not summed.)
  const uint32_t nch = std::min({static_cast<uint32_t>(a.numIn), kTraceTapMaxChannels, tap->channels()});
  if (nch == 0) return;
  constexpr uint32_t kChunk = 64;
  alignas(32) float sum[kTraceTapMaxChannels][kChunk];
  const float* ptr[kTraceTapMaxChannels];
  for (uint32_t c = 0; c < nch; ++c) ptr[c] = sum[c];
  for (uint32_t done = 0; done < a.frames; done += kChunk) {
    const uint32_t n = std::min(kChunk, a.frames - done);
    for (uint32_t c = 0; c < nch; ++c) {
      const bool spl = (a.splMask >> c) & 1u;
      sumLanes(a.in[c] + (spl ? 0u : static_cast<size_t>(done) * kGroupLanes), spl, n, sum[c]);
    }
    tap->write(ptr, nch, n);
  }
}

template <uint32_t... M>
constexpr std::array<KernelFn, 2 * sizeof...(M)> signalTapTable(std::integer_sequence<uint32_t, M...>) noexcept {
  return {&signalTap1<M>..., &signalTap8<M>...};
}
constexpr uint32_t kMasks = 1u << kSignalTapChannels;
constexpr auto kSignalTap = signalTapTable(std::make_integer_sequence<uint32_t, kMasks>{});

}  // namespace

KernelFn findSignalTapKernel(Atom a, uint32_t lanes, uint32_t specMask) noexcept {
  if (a == Atom::TraceTap) return lanes == 1 ? &traceTap1 : lanes == kGroupLanes ? &traceTap8 : nullptr;
  if (a != Atom::SignalTap || specMask >= kMasks) return nullptr;
  if (lanes == 1) return kSignalTap[specMask];
  if (lanes == kGroupLanes) return kSignalTap[kMasks + specMask];
  return nullptr;
}

}  // namespace pq::dsp::detail
