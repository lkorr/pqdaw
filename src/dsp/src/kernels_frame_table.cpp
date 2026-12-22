// wavetable_pos and voice_tap (TMM.2): the frame-table read of a live table slot with its swap crossfade, and the
// generic voice-tap sink. Semantics: pq/dsp/atoms.h; slots: pq/dsp/frame_table_slot.h; taps: pq/core/voice_tap.h.
//
// CPU: the steady path is one acquire load (the slot entry), a 64-byte state copy, the TMM.1 reader, and one relaxed
// load (the tap's reader count). AQ.18: a voice group's few occupied lanes are read one by one (frame_table.h). The crossfade (AU.fold: kFrameTableFadeSeconds per swap) is its own loop in chunks of
// 64 frames, so the steady loop carries no fade branch or second read. Tap writes cost frames / stride sample copies, only while a face watches.

#include <immintrin.h>

#include <cmath>
#include <cstddef>
#include <cstring>

#include "kernels_common.h"
#include "pq/core/cpu.h"
#include "pq/core/voice_tap.h"
#include "pq/dsp/frame_table.h"
#include "pq/dsp/frame_table_slot.h"

namespace pq::dsp::detail {
namespace {

constexpr uint32_t kChunk = 64;  // frames per expansion of a Spl phase
constexpr uint32_t kFadeChunk = kFrameTableFadeChunk;

static_assert(sizeof(FrameReadState) == offsetof(WavetablePosState, generation));

template <uint32_t L, bool kPosSpl, bool kWide>
inline void readSpan(const FrameTableView& t, FrameReadState& st, const float* phase, const float* pos, uint32_t n,
                     float* out, uint32_t lanes) noexcept {  // RT-safe
  if constexpr (L == 1) readFrameTableL1(t, st, phase, pos, !kPosSpl, n, out, kWide);
  else readFrameTableL8(t, st, phase, pos, !kPosSpl, n, out, kWide, lanes);
}

// n frames, crossfaded while the state's fade runs (AU.fold: from the table it played to the newest, chunk by chunk;
// a fade that ends inside the call is followed by the next one if a newer table waits).
template <uint32_t L, bool kPosSpl, bool kWide>
void readFading(const FrameTableSlot::Entry& newest, WavetablePosState& s, FrameReadState& rs, const float* phase,
                const float* pos, uint32_t n, float* out, uint32_t lanes) noexcept {  // RT-safe
  const uint32_t fadeFrames = frameTableFadeFrames(newest.view.sampleRate);
  uint32_t f0 = 0;
  while (f0 < n) {
    const FrameTableFade fd = frameTableFade(&newest, s, fadeFrames);
    const float* ph = phase + static_cast<size_t>(f0) * L;
    const float* ps = kPosSpl ? pos : pos + static_cast<size_t>(f0) * L;
    float* o = out + static_cast<size_t>(f0) * L;
    if (fd.from == nullptr) {
      readSpan<L, kPosSpl, kWide>(fd.to->view, rs, ph, ps, n - f0, o, lanes);
      return;
    }
    uint32_t m = n - f0 < kFadeChunk ? n - f0 : kFadeChunk;
    if (s.fadeLeft < m) m = s.fadeLeft;
    alignas(32) float old[kFadeChunk * L];
    FrameReadState ro = rs;  // the reader state depends only on the phases: both reads see the same history
    readSpan<L, kPosSpl, kWide>(fd.from->view, ro, ph, ps, m, old, lanes);
    readSpan<L, kPosSpl, kWide>(fd.to->view, rs, ph, ps, m, o, lanes);
    frameTableFadeMix(o, old, m, L, fadeFrames, s.fadeLeft);
    s.fadeLeft -= m;
    f0 += m;
  }
}

template <uint32_t L, bool kPhaseSpl, bool kPosSpl, bool kWide>
void wavetablePosK(const KernelArgs& a) noexcept {  // RT-safe
  if (a.frames == 0) return;
  auto& s = *static_cast<WavetablePosState*>(a.state);
  const auto& slot = *static_cast<const FrameTableSlot*>(a.resource);
  const FrameTableSlot::Entry& e = *slot.acquire();
  FrameReadState rs;
  std::memcpy(&rs, &s, sizeof(rs));
  const float* phase = a.in[0];
  const float* pos = a.in[1];
  float* out = a.out[0];
  if constexpr (kPhaseSpl) {
    // A constant phase pattern: expanded chunk by chunk (the readers take a phase per sample).
    alignas(32) float buf[kChunk * L];
    for (uint32_t f = 0; f < kChunk; ++f)
      for (uint32_t l = 0; l < L; ++l) buf[f * L + l] = phase[l];
    for (uint32_t done = 0; done < a.frames;) {
      const uint32_t n = a.frames - done < kChunk ? a.frames - done : kChunk;
      readFading<L, kPosSpl, kWide>(e, s, rs, buf, kPosSpl ? pos : pos + static_cast<size_t>(done) * L, n,
                             out + static_cast<size_t>(done) * L, a.laneMask);
      done += n;
    }
  } else {
    readFading<L, kPosSpl, kWide>(e, s, rs, phase, pos, a.frames, out, a.laneMask);
  }
  std::memcpy(&s, &rs, sizeof(rs));
  VoiceTap* tap = slot.tap();
  const bool watched = tap->wanted();
  // TMM.12-fix1: which of this block's next frames the JIT may compute inline (atom_state.h WavetablePosState).
  const bool sine = s.fadeLeft == 0 && s.generation == e.generation &&
                    frameTableSineCoefs(e.view, kPosSpl ? pos : nullptr, L, s.sineDc, s.sineAmp, s.sineTh);
  s.sineMask = !sine ? 0u : watched ? kSineTapped : 0xFFFFFFFFu;
  if (sine)  // PX.6: the inline frames take 2θ (half turns: fastSinPi's argument)
    for (float& th : s.sineTh) th += th;
  const bool every8 = s.sineCall != 0 && sine;  // (the generated loop's call: the next 7 frames are inline)
  s.sineCall = 0;
  if (!watched) return;
  float position[8];
  const float* lastPos = kPosSpl ? pos : pos + static_cast<size_t>(a.frames - 1) * L;
  for (uint32_t l = 0; l < L; ++l) position[l] = lastPos[l];
  tap->write(s.group, L, phase, kPhaseSpl || every8 ? 0u : L, every8 ? kSineTapped + 1 : a.frames, true, position, rs.prevDelta);
}

template <uint32_t L, bool kSpl>
void voiceTapK(const KernelArgs& a) noexcept {  // RT-safe
  if (a.frames == 0 || a.resource == nullptr) return;
  auto* tap = const_cast<VoiceTap*>(static_cast<const VoiceTap*>(a.resource));
  if (!tap->wanted()) return;
  auto& s = *static_cast<VoiceTapState*>(a.state);
  const float* x = a.in[0];
  const float* last = kSpl ? x : x + static_cast<size_t>(a.frames - 1) * L;
  const float* before = !kSpl && a.frames >= 2 ? x + static_cast<size_t>(a.frames - 2) * L : s.prev;
  float inc[8];
  for (uint32_t l = 0; l < L; ++l) inc[l] = last[l] - before[l];
  for (uint32_t l = 0; l < L; ++l) s.prev[l] = last[l];
  tap->write(s.group, L, x, kSpl ? 0u : L, a.frames, false, nullptr, inc);
}

template <uint32_t L, bool kWide>
KernelFn wavetablePosOf(uint32_t m) noexcept {
  switch (m & 3u) {
    case 0: return &wavetablePosK<L, false, false, kWide>;
    case 1: return &wavetablePosK<L, true, false, kWide>;
    case 2: return &wavetablePosK<L, false, true, kWide>;
    default: return &wavetablePosK<L, true, true, kWide>;
  }
}
// PX.6: the readers' AVX-512 sine path where the host has it (F + DQ: _mm512_broadcast_f32x8; the lookup runs off the\n// audio thread).
template <uint32_t L>
KernelFn wavetablePosFor(uint32_t m) noexcept {
  return cpuFeatures().avx512f && cpuFeatures().avx512dq ? wavetablePosOf<L, true>(m) : wavetablePosOf<L, false>(m);
}

}  // namespace

KernelFn findFrameTableKernel(Atom a, uint32_t lanes, uint32_t m) noexcept {
  if (lanes != 1 && lanes != 8) return nullptr;
  switch (a) {
    case Atom::WavetablePos: return lanes == 1 ? wavetablePosFor<1>(m) : wavetablePosFor<8>(m);
    case Atom::VoiceTap:
      if (lanes == 1) return (m & 1u) ? &voiceTapK<1, true> : &voiceTapK<1, false>;
      return (m & 1u) ? &voiceTapK<8, true> : &voiceTapK<8, false>;
    default: return nullptr;
  }
}

}  // namespace pq::dsp::detail
