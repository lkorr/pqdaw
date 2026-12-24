// svf (EQ.1): N cascaded TPT state-variable sections with an output mix (pq/dsp/svf_design.h; semantics in atoms.h).
//
// Coefficients, per lane (svfDesign in double; the inputs a design sees are its own, so every design is EXACT):
//   - param rate (cutoff / q / gain Spl, or a Blk call whose inputs are constant and were constant the frame before):
//     designed when the lane's inputs differ bitwise from the ones its coefficients are the exact design of; nothing
//     per block at rest. Lanes whose inputs agree share one design (copied lane to lane).
//   - audio rate (a Blk input: modulation, or the compiler's 20 ms param ramp while a knob moves), AQ.5: a design per
//     frame in float, eight at once (svf_moving.h: the lanes of a group, or eight frames of a 1-lane filter), when every
//     lane has the same mode, stages and prewarp, the mode is no shelf and the cascade runs in float. Within -90 dB of a
//     design in double per frame on ramps, LFOs and a new cutoff every frame (tests/dsp/test_svf_moving.cpp); the few
//     points its floats do not reach are designed in double (`patchExact`). The design is not kept: a filter that comes
//     to rest gets its exact one.
//   - VS.40: a 1-lane call whose cutoff, q and gain are each ONE LINE from the frame before it to its last frame (a param
//     ramp: what automation gives a filter): eight designs over up to 256 frames and the coefficients in a line between
//     them (svf_glide.h). The state keeps the coefficients it ended on (primed = kGliding): the next line goes on there.
//   - VS.40: a 1-lane filter that does nothing in every frame of a call rests: a bell or a shelf at 0 dB, a low pass from 20 kHz on, a high
//     pass at 0 Hz: its input copied, its states 0 (Svf::Rest; the passes fade in and out of it).
//   - any other audio-rate call (shelves, a cascade in double, lanes of different modes), EQ.1b: a lane whose
//     inputs move ON A LINE (each input's second difference ≤ kSegTol of its value: a param ramp, a linear sweep) runs
//     a RAMP SEGMENT: designs at the inputs kSegLen / 2 and kSegLen frames ahead on that line, and the six kernel
//     coefficients of every section follow the quadratic through (now, middle, end) by forward differences (two adds
//     each per frame) while each frame's inputs stay on the predicted line within kSegTol (else: an exact design at
//     once). The length is ≤ 32 frames and bounded by the relative step of what the design depends on (cutoff:
//     tan(π·fc/sr); q; gain) so that the segment moves it by ≤ kSegStep, ends before an input clamp and a frame before a
//     gain reaches 0 dB (where a bell / shelf is the identity, a form without recursion that the designs on either side
//     do not approach; none starts there either); a segment that completes chains the next one from
//     where it is (one design pair per segment). Measured against a design per frame (tests/dsp/test_svf.cpp): ≤ −90 dB
//     on 20 ms ramps of cutoff (20 Hz ↔ 20 kHz included), q and gain, every mode, 1 and 8 stages. When the inputs stop,
//     the lane is designed exactly again (`exact`), so a filter at rest always runs its exact design (svfResponse).
//     Inputs that are not on a line (a curved modulation) design per frame, exactly: the costly case (bench/RESULTS.md
//     "matched audio cutoff"; the bilinear prewarp is cheaper).
//   Gain is ignored (held at 1) by the modes without one, so a gain ramp never redesigns a lowpass.
//
// Per sample and section (svf_fast.pqp's shallow form: each new state two multiply-adds deep):
//   v = x − ic2;  n1 = b1·v + (d1·ic1 + ic1);  n2 = b2·v + (b1·ic1 + ic2);  y = h1·(ic1 + n1) + (h2·(ic2 + n2) + m0·x)
// Param rate: sections outer in passes of two (their states in registers over the block; the two recursions
// interleave), frames inner. Audio rate: frames outer (each frame's coefficients first), sections inner. 8 lanes: one
// AVX2 vector per section and frame for the whole voice group.
// Wavefront (SW.J4): a 1-lane float cascade at param rate where waveWins() runs its sections in the lanes of AVX2
// vectors (passes of up to 32: four vectors), lane i one iteration behind lane i − 1 (iteration T: section i at frame
// T − i), so one vector step advances eight sections; each lane reads what the lane before it wrote the iteration
// before (a lane rotation per step). The pipeline fills and drains within the call (lanes outside their frames keep
// their states), so no latency and the call's state is the scalar one's: every lane runs step<S1>'s arithmetic on its
// section's frames in order, the same bits (tests: SW.J4, 1 lane == 8 lanes). A pass shorter than 8·G sections puts
// identities (y = x, zero states) in its first lanes. Measured: 8 sections 13.0 → 7.4 ns/sample, 64 allpasses 100 → 31.
//
// Precision: up to kDoubleFrom − 1 sections run in float. A deep cascade amplifies its float rounding noise by the gain
// of the sections after it (a 64-section Butterworth lowpass: the float output is noise near the cutoff; svf_design.h
// orders the sections to keep partial gains low, which leaves 16 sections accurate to ~1e−6), so from kDoubleFrom
// sections on the whole cascade runs in double (states kept as exact doubles, each split into its 32-bit halves: the
// float state's field holds lo, the next field hi, so that every state word stays per lane): 8 lanes as two __m256d
// halves, so about twice the float cost.
// CX.1: except a call whose lanes are all allpasses, which runs in float at any depth: every section has |H| = 1, so
// none amplifies what the ones before it rounded (64 stages, q 0.5 … 10, 20 Hz … 15 kHz, cutoff held or new every frame:
// ≤ −123 dB from the same coefficients in double; tests/dsp/test_svf.cpp "CX.1"). A deep audio-rate allpass is a
// phaser, designed every frame per voice: the double cascade was the largest cost of a patch with six of them. (Not
// bandpass: 64 bandpasses at 20 Hz, q 2, are −74 dB from double in float, relative to their small output.) An allpass
// lane in a double group (a ≥ kDoubleFrom-section other mode in another lane) runs in double there, so it is not
// bit-identical to its 1-lane run (within that bound of it).
//
// State: sized by the sections its consts give (StateInit::svfSections; atom_state.h SvfState), every word per lane.
//
// One frame a call (a filter in a feedback loop, AQ.5): generated code calls the per-frame pair (`prepare`, `frame`; atoms.h
// "KernelFramePair") instead of `run`, which spends ~130 ns on the lanes' keys and history around a few ns of filter.
//
// Any split of a block into calls gives the same bits: designs and segments depend only on each frame's inputs and the
// ones before it (kept in the state), states are kept exactly between calls, and the per-call guard below only
// touches non-finite or runaway states. (Except VS.40's: the frames a line is designed at depend on where the call starts and,
// in svfChain, on the section's place in its row. The sound is the same within svf_glide.h's bound.)
//
// Denormals: FTZ / DAZ on the audio threads flush the decaying states to 0; a state that became NaN or ±inf (a NaN
// input) or exceeds 1e30 is reset to 0 at the end of the call, so one bad sample does not silence the filter forever.

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <type_traits>

#include "kernels_common.h"
#include "pq/core/tap_ring.h"
#include "pq/dsp/svf_design.h"
#include "svf_glide.h"
#include "svf_moving.h"

namespace pq::dsp::detail {
namespace {

static_assert(kSvfStateSections == kSvfMaxStages);

// Per section (atom_state.h SvfState): the states (in double: lo = the float field, hi = the next), the six
// coefficients the kernel runs, and their first / second forward differences along a ramp segment.
enum Field : uint32_t { kIc1, kIc1Hi, kIc2, kIc2Hi, kD1, kB1, kB2, kM0, kH1, kH2, kF1, kF2 = kF1 + 6, kFieldEnd = kF2 + 6 };
static_assert(kFieldEnd == kSvfFields);
constexpr uint32_t kDoubleFrom = 17;  // sections from which the cascade runs in double
// SW.J4: whether the wavefront beats passes of two for n sections over `frames` (header "Wavefront"). Measured (release,
// pinned, 64-frame calls): passes ≈ 1.7 ns per section and frame; a wavefront step ≈ 5.5 + 1.1·G ns for G vectors, and
// a call takes frames + 8·G steps. At 64 frames: from 5 sections on (4: +5 %, 5: −19 %, 8: −42 %, 29: −67 %).
constexpr bool waveWins(uint32_t n, uint32_t frames) noexcept {
  const uint32_t g = (n < 32 ? n + 7 : 39) / 8;
  return 17ull * n * frames > (frames + 8ull * g) * (55 + 11 * g);
}

// Ramp segments (header): the longest, the largest relative step of a designed quantity over one, and the relative
// deviation from the predicted line an input may have (a param ramp's values are within a few ulp of their line).
constexpr uint32_t kSegLen = 32;
constexpr float kSegStep = 0.1f;
constexpr float kSegTol = 2e-6f;

template <uint32_t L>
struct Layout {
  static constexpr uint32_t kSec = L == 1 ? kSvfFields : kSvfFields * 8;  // floats per section
  static constexpr uint32_t kFld = L == 1 ? 1 : 8;                         // floats per field
  static float* at(SvfState& st, uint32_t s, uint32_t f, uint32_t lane) noexcept {
    return st.sec + s * kSec + f * kFld + lane;
  }
};

struct LaneKey {
  SvfMode mode;
  SvfPrewarp prewarp;
  uint32_t stages;
  uint32_t key;
  uint32_t count;  // ≤ the state's sections
  bool gainMode;   // bell / shelves (the others ignore the gain input: held at 1)
};
// Per call and lane (OP.3: a few compares and a truncation; not the design conversion, which costs a log10 and two
// lround).
inline LaneKey laneKey(float mode, float stages, float prewarp, uint32_t cap) noexcept {
  LaneKey k;
  k.mode = svfModeFromInput(mode);
  k.prewarp = svfPrewarpFromInput(prewarp);
  k.stages = svfStagesFromInput(stages);
  const uint32_t c = svfSectionCount(k.mode, k.stages);
  k.count = c < cap ? c : cap;
  k.key = 1u | static_cast<uint32_t>(k.mode) << 1 | static_cast<uint32_t>(k.prewarp) << 4 | k.stages << 8;
  k.gainMode = k.mode == SvfMode::Bell || k.mode == SvfMode::LowShelf || k.mode == SvfMode::HighShelf;
  return k;
}

bool same(float a, float b) noexcept { return std::bit_cast<uint32_t>(a) == std::bit_cast<uint32_t>(b); }

// The inputs of one lane and frame (gain 1 for the modes without one).
struct Inputs {
  float v[3];
};
bool sameInputs(const SvfState& st, uint32_t l, const Inputs& v) noexcept {
  return same(st.cutoff[l], v.v[0]) && same(st.q[l], v.v[1]) && same(st.gain[l], v.v[2]);
}

template <uint32_t L>
void writeCoefs(SvfState& st, uint32_t s, uint32_t lane, const SvfKernelCoefs& c) noexcept {
  using Ly = Layout<L>;
  *Ly::at(st, s, kD1, lane) = c.d1;
  *Ly::at(st, s, kB1, lane) = c.b1;
  *Ly::at(st, s, kB2, lane) = c.b2;
  *Ly::at(st, s, kM0, lane) = c.m0;
  *Ly::at(st, s, kH1, lane) = c.h1;
  *Ly::at(st, s, kH2, lane) = c.h2;
}

// CP.1: a bandpass / allpass cascade repeats one section (svfDesign): only out[0] is designed, every section is it.
constexpr bool uniformMode(SvfMode m) noexcept { return m == SvfMode::Bandpass || m == SvfMode::Notch || m == SvfMode::Allpass; }
inline const SvfSection& sectionAt(const SvfSection* secs, const LaneKey& k, uint32_t s) noexcept {
  return secs[uniformMode(k.mode) ? 0 : s];
}

uint32_t designSections(const SvfState& st, const LaneKey& k, const Inputs& v, SvfSection* out) noexcept {
  if (uniformMode(k.mode)) {  // CX.2: the one section (svfDesign's, the vector design frameCoefs batches)
    const double fc = v.v[0], q = v.v[1];
    svfUniformSections(k.mode, k.prewarp, &fc, &q, 1, st.sampleRate[0], out);
    const uint32_t n = svfSectionCount(k.mode, k.stages);
    return n < k.count ? n : k.count;
  }
  const SvfParams p = svfParamsFromInputs(v.v[0], v.v[1], v.v[2], static_cast<float>(k.mode), static_cast<float>(k.stages),
                                          k.prewarp == SvfPrewarp::Bilinear ? 1.0f : 0.0f, st.sampleRate[0]);
  const uint32_t n = svfDesign(p, out);
  return n < k.count ? n : k.count;
}

// Makes lane l's coefficients the exact design of (k, v): a copy of lane l − 1's when that lane holds the exact design
// of the same key and inputs, else a design. A new key also writes the identity (and no ramp) into the sections past
// its count, up to the state's capacity. Ends any ramp segment.
// CP.1: `nc` the coefficient sections the call keeps current: 1 in a call whose lanes all run uniform cascades (every
// section is section 0: the cascade reads section 0's coefficients for all of them), else all. A new key writes all.
template <uint32_t L>
// CX.2: `pre` (a uniform key): its section's coefficients, designed already (frameCoefs designs a frame's lanes at once).
__declspec(noinline) void designExact(SvfState& st, uint32_t l, const LaneKey& k, const Inputs& v, uint32_t nc,
                                     const SvfKernelCoefs* pre = nullptr) noexcept {
  using Ly = Layout<L>;
  const bool newKey = st.key[l] != k.key;
  const uint32_t upto = newKey ? st.sections[0] : std::min(k.count, nc);
  bool copied = false;
  if constexpr (L > 1) {
    if (l > 0 && st.key[l - 1] == k.key && st.exact[l - 1] != 0 && sameInputs(st, l - 1, v)) {
      for (uint32_t s = 0; s < upto; ++s)
        for (uint32_t f = kD1; f <= kH2; ++f) *Ly::at(st, s, f, l) = *Ly::at(st, s, f, l - 1);
      copied = true;
    }
  }
  if (!copied) {
    SvfSection secs[kSvfMaxStages];
    if (uniformMode(k.mode)) {  // CP.1: one section, converted once
      uint32_t n = svfSectionCount(k.mode, k.stages);
      n = n < k.count ? n : k.count;
      SvfKernelCoefs c;
      if (pre != nullptr) {
        c = *pre;
      } else {
        const double fc = v.v[0], q = v.v[1];
        svfUniformCoefs(k.mode, k.prewarp, &fc, &q, 1, st.sampleRate[0], &c);
      }
      for (uint32_t s = 0, m = newKey ? n : std::min(n, nc); s < m; ++s) writeCoefs<L>(st, s, l, c);
      for (uint32_t s = n; s < upto; ++s) writeCoefs<L>(st, s, l, SvfKernelCoefs{});
    } else {
      const uint32_t n = designSections(st, k, v, secs);
      for (uint32_t s = 0; s < n; ++s) writeCoefs<L>(st, s, l, svfKernelCoefs(secs[s]));
      for (uint32_t s = n; s < upto; ++s) writeCoefs<L>(st, s, l, SvfKernelCoefs{});
    }
  }
  if (newKey) {
    for (uint32_t s = 0; s < upto; ++s)
      for (uint32_t f = kF1; f < kFieldEnd; ++f) *Ly::at(st, s, f, l) = 0.0f;
    // The identity sections hold their states (no recursion): zero, so that they never keep the group from decaying
    // (decayStateSmall) and a later key that uses them starts them at rest.
    for (uint32_t s = k.count; s < upto; ++s)
      for (uint32_t f = kIc1; f <= kIc2Hi; ++f) *Ly::at(st, s, f, l) = 0.0f;
  }
  st.key[l] = k.key;
  st.count[l] = k.count;
  st.cutoff[l] = v.v[0];
  st.q[l] = v.v[1];
  st.gain[l] = v.v[2];
  st.exact[l] = 1;
  st.rem[l] = 0;
}

// Lane l takes key k without a design (AQ.5, `moving` below): what designExact does for a new key, but for the
// coefficients of the key's own sections.
template <uint32_t L>
void takeKey(SvfState& st, uint32_t l, const LaneKey& k) noexcept {
  using Ly = Layout<L>;
  for (uint32_t s = 0; s < st.sections[0]; ++s)
    for (uint32_t f = kF1; f < kFieldEnd; ++f) *Ly::at(st, s, f, l) = 0.0f;
  for (uint32_t s = k.count; s < st.sections[0]; ++s) {
    writeCoefs<L>(st, s, l, SvfKernelCoefs{});
    for (uint32_t f = kIc1; f <= kIc2Hi; ++f) *Ly::at(st, s, f, l) = 0.0f;
  }
  st.key[l] = k.key;
  st.count[l] = k.count;
}

template <uint32_t L>
void startSegment(SvfState& st, uint32_t l, const LaneKey& k, const Inputs& v, const float* sl, uint32_t n, uint32_t nc) noexcept;

// Tries to start a ramp segment for lane l at inputs v (its coefficients are those of v now): `chained` continues a
// segment that just completed on its line (the step from its whole length), else the line is the last three frames'.
// Sets the forward differences of every section and the segment, or leaves the lane without one.
template <uint32_t L>
void openSegment(SvfState& st, uint32_t l, const LaneKey& k, const Inputs& v, bool chained, uint32_t nc) noexcept {
  st.rem[l] = 0;
  if (!chained && st.primed[l] == 0) return;
  float sl[3];
  bool moving = false;
  for (uint32_t i = 0; i < 3; ++i) {
    float d;
    if (chained) {
      d = (v.v[i] - st.base[i][l]) / static_cast<float>(st.len[l]);
    } else {
      d = v.v[i] - st.prev[i][l];
      const float d2 = v.v[i] - 2.0f * st.prev[i][l] + st.prev2[i][l];
      if (!(std::fabs(d2) <= kSegTol * std::fabs(v.v[i]))) return;  // not on a line (NaN too)
    }
    if (!std::isfinite(d)) return;
    moving = moving || d != 0.0f;
    sl[i] = d;
  }
  if (!moving) return;
  // At exactly 0 dB a bell / shelf is the identity (no recursion: its states hold), a form the designs on either side do
  // not approach: no segment starts there or reaches it (the frames around it are designed exactly).
  if (k.gainMode && v.v[2] == 1.0f) return;
  // The length: the step bound and the room before a clamp (svf_design.h's sanitising) or a 0 dB crossing.
  const float sr = st.sampleRate[0];
  float len = static_cast<float>(kSegLen);
  auto room = [&](float x, float d, float lo, float hi) {  // frames until x + d·n leaves (lo, hi); false: outside
    if (!(x > lo && x < hi)) return false;
    if (d != 0.0f) len = std::min(len, d > 0.0f ? (hi - x) / d : (x - lo) / -d);
    return true;
  };
  constexpr float kPi = 3.14159265f;
  if (sl[0] != 0.0f) {  // cutoff: the relative step of tan(π·fc / sr)
    if (!room(v.v[0], sl[0], 1e-3f, 0.49f * sr)) return;
    const float w = kPi * v.v[0] / sr;
    len = std::min(len, kSegStep * sr * std::sin(2.0f * w) / (2.0f * kPi * std::fabs(sl[0])));
  }
  if (sl[1] != 0.0f) {
    if (!room(v.v[1], sl[1], 0.01f, 100.0f)) return;
    len = std::min(len, kSegStep * v.v[1] / std::fabs(sl[1]));
  }
  if (sl[2] != 0.0f) {  // gain modes only (the others hold it at 1)
    if (!room(v.v[2], sl[2], 1e-6f, 1e6f)) return;
    len = std::min(len, kSegStep * v.v[2] / std::fabs(sl[2]));
    if ((v.v[2] - 1.0f) * sl[2] < 0.0f) len = std::min(len, (1.0f - v.v[2]) / sl[2] - 1.0f);  // end a frame before 0 dB
  }
  const uint32_t n = !(len >= 2.0f) ? 0u : static_cast<uint32_t>(len) & ~1u;
  if (n < 2) return;
  startSegment<L>(st, l, k, v, sl, n, nc);
}

// The segment's designs and forward differences (out of line: its 6 KiB of designs are not on the stack of the cheap
// checks above, which a curved input runs every frame).
template <uint32_t L>
__declspec(noinline) void startSegment(SvfState& st, uint32_t l, const LaneKey& k, const Inputs& v, const float* sl,
                                       uint32_t n, uint32_t nc) noexcept {
  using Ly = Layout<L>;
  Inputs mid, end;
  for (uint32_t i = 0; i < 3; ++i) {
    mid.v[i] = v.v[i] + sl[i] * static_cast<float>(n / 2);
    end.v[i] = v.v[i] + sl[i] * static_cast<float>(n);
  }
  SvfSection sm[kSvfMaxStages], se[kSvfMaxStages];
  const uint32_t cm = designSections(st, k, mid, sm);
  const uint32_t ce = designSections(st, k, end, se);
  if (cm != k.count || ce != k.count) return;
  // c(j) = a + B·j + C·j² through (0, a), (n/2, m), (n, b): first difference B + C, second 2·C.
  const double inv = 1.0 / n, inv2 = inv * inv;
  for (uint32_t s = 0, sn = std::min(k.count, nc); s < sn; ++s) {  // (CP.1: section 0 only in a uniform call)
    const SvfKernelCoefs m = svfKernelCoefs(sectionAt(sm, k, s)), b = svfKernelCoefs(sectionAt(se, k, s));
    const float mv[6] = {m.d1, m.b1, m.b2, m.m0, m.h1, m.h2};
    const float bv[6] = {b.d1, b.b1, b.b2, b.m0, b.h1, b.h2};
    for (uint32_t f = 0; f < 6; ++f) {
      const double a = *Ly::at(st, s, kD1 + f, l);
      const double B = (4.0 * mv[f] - 3.0 * a - bv[f]) * inv;
      const double C = (2.0 * a - 4.0 * mv[f] + 2.0 * bv[f]) * inv2;
      *Ly::at(st, s, kF1 + f, l) = static_cast<float>(B + C);
      *Ly::at(st, s, kF2 + f, l) = static_cast<float>(2.0 * C);
    }
  }
  for (uint32_t i = 0; i < 3; ++i) {
    st.base[i][l] = v.v[i];
    st.slope[i][l] = sl[i];
  }
  st.len[l] = n;
  st.rem[l] = n;
}

// Following: lane l takes lane l − 1's everything but the signal states (lane l's logic state and inputs equalled
// l − 1's: it would have done the same). CP.1: every lane of `follow` (8 lanes) at once, each from the nearest lane
// below it that does not follow (the lanes in between copied it too), one permute per vector of the coefficients, their
// differences and the header, instead of a strided scalar copy per lane (a voice group whose lanes share a modulated
// cutoff runs this every frame).
inline void followLanes(SvfState& st, uint32_t follow, uint32_t sections) noexcept {
  alignas(32) int32_t idx[8];
  idx[0] = 0;
  for (uint32_t l = 1; l < 8; ++l) idx[l] = (follow & (1u << l)) != 0 ? idx[l - 1] : static_cast<int32_t>(l);
  const __m256i p = _mm256_load_si256(reinterpret_cast<const __m256i*>(idx));
  auto copy = [&](float* v) { _mm256_storeu_ps(v, _mm256_permutevar8x32_ps(_mm256_loadu_ps(v), p)); };
  using Ly = Layout<8>;
  for (uint32_t s = 0; s < sections; ++s)
    for (uint32_t f = kD1; f < kFieldEnd; ++f) copy(Ly::at(st, s, f, 0));
  auto* w = reinterpret_cast<float*>(&st);
  for (uint32_t a = 0; a < kSvfHeaderBytes / 32; ++a) copy(w + a * 8);
}

// Whether lanes l − 1 and l are in the same logic state (everything a frame's decisions read) with the same inputs.
bool sameLogic(const SvfState& st, uint32_t l, const Inputs& v, const Inputs& vPrev) noexcept {
  for (uint32_t i = 0; i < 3; ++i)
    if (!same(v.v[i], vPrev.v[i])) return false;
  const auto* w = reinterpret_cast<const uint32_t*>(&st);
  for (uint32_t a = 0; a < kSvfHeaderBytes / 32; ++a)
    if (w[a * 8 + l] != w[a * 8 + l - 1]) return false;
  return true;
}

template <class S>
struct Coefs {
  typename S::F d1, b1, b2, m0, h1, h2;
};
template <class S, uint32_t L>
Coefs<S> loadCoefs(SvfState& st, uint32_t s) noexcept {
  using Ly = Layout<L>;
  return {S::load(Ly::at(st, s, kD1, 0)), S::load(Ly::at(st, s, kB1, 0)), S::load(Ly::at(st, s, kB2, 0)),
          S::load(Ly::at(st, s, kM0, 0)), S::load(Ly::at(st, s, kH1, 0)), S::load(Ly::at(st, s, kH2, 0))};
}

// One section, one frame (the header's recursion).
template <class S>
inline typename S::F step(typename S::F x, typename S::F& ic1, typename S::F& ic2, const Coefs<S>& c) noexcept {
  const auto v = S::sub(x, ic2);
  const auto n1 = S::fma(c.b1, v, S::fma(c.d1, ic1, ic1));
  const auto n2 = S::fma(c.b2, v, S::fma(c.b1, ic1, ic2));
  const auto y = S::fma(c.h1, S::add(ic1, n1), S::fma(c.h2, S::add(ic2, n2), S::mul(c.m0, x)));
  ic1 = n1;
  ic2 = n2;
  return y;
}

// Double arithmetic for the deep cascades: 4 lanes of an 8-lane group (two halves) or the 1-lane scalar.
struct D4 {
  using F = __m256d;
  static constexpr uint32_t kW = 4;
  static F cvt(const float* p) noexcept { return _mm256_cvtps_pd(_mm_loadu_ps(p)); }
  static void put(float* p, F v) noexcept { _mm_storeu_ps(p, _mm256_cvtpd_ps(v)); }
  static F ld(const double* p) noexcept { return _mm256_loadu_pd(p); }
  static void st(double* p, F v) noexcept { _mm256_storeu_pd(p, v); }
  // A double per lane from its two 32-bit halves in two [8] arrays (lo, hi), and back.
  static F state(const float* lo, const float* hi) noexcept {
    const __m128i l = _mm_loadu_si128(reinterpret_cast<const __m128i*>(lo));
    const __m128i h = _mm_loadu_si128(reinterpret_cast<const __m128i*>(hi));
    return _mm256_castsi256_pd(_mm256_set_m128i(_mm_unpackhi_epi32(l, h), _mm_unpacklo_epi32(l, h)));
  }
  static void setState(float* lo, float* hi, F v) noexcept {
    const __m256 f = _mm256_castpd_ps(v);
    const __m128 a = _mm256_castps256_ps128(f), b = _mm256_extractf128_ps(f, 1);
    _mm_storeu_ps(lo, _mm_shuffle_ps(a, b, _MM_SHUFFLE(2, 0, 2, 0)));
    _mm_storeu_ps(hi, _mm_shuffle_ps(a, b, _MM_SHUFFLE(3, 1, 3, 1)));
  }
  static F add(F a, F b) noexcept { return _mm256_add_pd(a, b); }
  static F sub(F a, F b) noexcept { return _mm256_sub_pd(a, b); }
  static F mul(F a, F b) noexcept { return _mm256_mul_pd(a, b); }
  static F fma(F a, F b, F c) noexcept { return _mm256_fmadd_pd(a, b, c); }
  static F zero() noexcept { return _mm256_setzero_pd(); }
  static F keepSane(F v) noexcept {  // NaN, ±inf, |v| > 1e30 → 0
    const F a = _mm256_andnot_pd(_mm256_set1_pd(-0.0), v);
    return _mm256_and_pd(v, _mm256_cmp_pd(a, _mm256_set1_pd(1e30), _CMP_LE_OQ));
  }
};
struct D1 {
  using F = __m128d;
  static constexpr uint32_t kW = 1;
  static F cvt(const float* p) noexcept { return _mm_cvtss_sd(_mm_setzero_pd(), _mm_load_ss(p)); }
  static void put(float* p, F v) noexcept { _mm_store_ss(p, _mm_cvtsd_ss(_mm_setzero_ps(), v)); }
  static F ld(const double* p) noexcept { return _mm_load_sd(p); }
  static void st(double* p, F v) noexcept { _mm_store_sd(p, v); }
  // 1 lane: lo and hi are adjacent (Layout<1>), one little-endian double.
  static F state(const float* lo, const float*) noexcept { return _mm_load_sd(reinterpret_cast<const double*>(lo)); }
  static void setState(float* lo, float*, F v) noexcept { _mm_store_sd(reinterpret_cast<double*>(lo), v); }
  static F add(F a, F b) noexcept { return _mm_add_sd(a, b); }
  static F sub(F a, F b) noexcept { return _mm_sub_sd(a, b); }
  static F mul(F a, F b) noexcept { return _mm_mul_sd(a, b); }
  static F fma(F a, F b, F c) noexcept { return _mm_fmadd_sd(a, b, c); }
  static F zero() noexcept { return _mm_setzero_pd(); }
  static F keepSane(F v) noexcept {
    const F a = _mm_andnot_pd(_mm_set1_pd(-0.0), v);
    return _mm_and_pd(v, _mm_cmp_sd(a, _mm_set1_pd(1e30), _CMP_LE_OQ));
  }
};

template <class D, uint32_t L>
Coefs<D> loadCoefsD(SvfState& st, uint32_t s, uint32_t lane0) noexcept {
  using Ly = Layout<L>;
  return {D::cvt(Ly::at(st, s, kD1, lane0)), D::cvt(Ly::at(st, s, kB1, lane0)), D::cvt(Ly::at(st, s, kB2, lane0)),
          D::cvt(Ly::at(st, s, kM0, lane0)), D::cvt(Ly::at(st, s, kH1, lane0)), D::cvt(Ly::at(st, s, kH2, lane0))};
}

// ---- SW.J4: the 1-lane float cascade as a wavefront (header "Wavefront") ---------------------------------------------
// The lanes of a pass, 8·G of them: lane i runs section s0 + i − i0 (i0 = 8·G − m: the first i0 lanes are identities,
// y = x with zero coefficients and states), lane i at iteration T at frame T − i.
struct alignas(32) WaveLanes {
  float c[6][32];  // d1, b1, b2, m0, h1, h2
  float ic1[32], ic2[32];
  int32_t idx[32];
};

// Group K of G (lanes 8K … 8K + 7), a recursive struct of named members so that MSVC keeps each in a register (as
// PairUnits below). advance(): one iteration; `carry`'s lane 0 is the input of this group's lane 0 (frame T's x for group
// 0, else the previous group's lane 7 output of the iteration before); the rotated old outputs are the next group's
// carry. kEdge: lanes outside their frames [0, frames) keep their states (their outputs only reach lanes that are
// outside too).
template <uint32_t K, uint32_t G>
struct Wave {
  __m256 ic1, ic2, y;
  Coefs<S8> c;
  __m256i idx;
  Wave<K + 1, G> next;

  __forceinline void load(const WaveLanes& w) noexcept {
    constexpr uint32_t o = 8 * K;
    ic1 = _mm256_load_ps(w.ic1 + o);
    ic2 = _mm256_load_ps(w.ic2 + o);
    c = {_mm256_load_ps(w.c[0] + o), _mm256_load_ps(w.c[1] + o), _mm256_load_ps(w.c[2] + o),
         _mm256_load_ps(w.c[3] + o), _mm256_load_ps(w.c[4] + o), _mm256_load_ps(w.c[5] + o)};
    idx = _mm256_load_si256(reinterpret_cast<const __m256i*>(w.idx + o));
    y = _mm256_setzero_ps();
    next.load(w);
  }
  __forceinline void save(WaveLanes& w) const noexcept {
    _mm256_store_ps(w.ic1 + 8 * K, ic1);
    _mm256_store_ps(w.ic2 + 8 * K, ic2);
    next.save(w);
  }
  template <bool kEdge>
  __forceinline void advance(__m256 carry, __m256i T, __m256i frames, float* out, ptrdiff_t t, uint32_t nf) noexcept {
    const __m256 p = _mm256_permutevar8x32_ps(y, _mm256_setr_epi32(7, 0, 1, 2, 3, 4, 5, 6));
    const __m256 in = _mm256_blend_ps(p, carry, 1);
    next.template advance<kEdge>(p, T, frames, out, t, nf);
    if constexpr (kEdge) {
      // A group with no lane in its frames (filling: T < 8K; draining: T − (8K + 7) ≥ frames) is left as it is: its
      // outputs reach only lanes outside their frames too.
      const ptrdiff_t Ts = t + 8 * G;
      if (Ts < ptrdiff_t(8 * K) || Ts - ptrdiff_t(8 * K + 7) >= ptrdiff_t(nf)) return;
      __m256 n1 = ic1, n2 = ic2;
      y = step<S8>(in, n1, n2, c);
      const __m256i d = _mm256_sub_epi32(T, idx);
      const __m256 on = _mm256_castsi256_ps(
          _mm256_andnot_si256(_mm256_cmpgt_epi32(_mm256_setzero_si256(), d), _mm256_cmpgt_epi32(frames, d)));
      ic1 = _mm256_blendv_ps(ic1, n1, on);
      ic2 = _mm256_blendv_ps(ic2, n2, on);
    } else {
      y = step<S8>(in, ic1, ic2, c);
    }
  }
};
template <uint32_t G>
struct Wave<G, G> {
  __forceinline void load(const WaveLanes&) noexcept {}
  __forceinline void save(WaveLanes&) const noexcept {}
  // The last lane's output of the iteration before: frame t (none before the pipeline is full).
  template <bool kEdge>
  __forceinline void advance(__m256 carry, __m256i, __m256i, float* out, ptrdiff_t t, uint32_t) noexcept {
    if (t >= 0) out[t] = _mm256_cvtss_f32(carry);
  }
};

// Sections [s0, s0 + m) (m ≤ 8·G) over the call: src (x, or `out` in place for a later pass; a pattern when spl) → out.
// Each lane runs step<S1>'s arithmetic on its section's frames in order: the bits of pass<S1>.
template <uint32_t G>
void wavePass(SvfState& st, uint32_t s0, uint32_t m, const float* src, bool spl, float* out, uint32_t frames,
              uint32_t cs) noexcept {
  using Ly = Layout<1>;
  constexpr uint32_t W = 8 * G;
  constexpr uint32_t kFld[6] = {kD1, kB1, kB2, kM0, kH1, kH2};
  WaveLanes w;
  const uint32_t i0 = W - m;
  for (uint32_t i = 0; i < W; ++i) {
    w.idx[i] = static_cast<int32_t>(i);
    if (i < i0) {
      for (uint32_t f = 0; f < 6; ++f) w.c[f][i] = f == 3 ? 1.0f : 0.0f;  // m0 = 1: y = x
      w.ic1[i] = w.ic2[i] = 0.0f;
    } else {
      const uint32_t s = s0 + i - i0;
      for (uint32_t f = 0; f < 6; ++f) w.c[f][i] = *Ly::at(st, s * cs, kFld[f], 0);
      w.ic1[i] = *Ly::at(st, s, kIc1, 0);
      w.ic2[i] = *Ly::at(st, s, kIc2, 0);
    }
  }
  Wave<0, G> wv;
  wv.load(w);
  const __m256i fr = _mm256_set1_epi32(static_cast<int32_t>(frames));
  // Iterations: frame f leaves the last lane at T = f + W − 1 and is written at the next; all lanes are in their frames
  // for T in [W − 1, frames).
  const uint32_t steps = frames + W, a = std::min(W - 1, steps), b = std::max(a, frames);
  auto x = [&](uint32_t T) { return _mm256_set1_ps(spl ? src[0] : T < frames ? src[T] : 0.0f); };
  uint32_t T = 0;
  for (; T < a; ++T) wv.template advance<true>(x(T), _mm256_set1_epi32(static_cast<int32_t>(T)), fr, out, ptrdiff_t(T) - W, frames);
  for (; T < b; ++T) wv.template advance<false>(x(T), _mm256_set1_epi32(static_cast<int32_t>(T)), fr, out, ptrdiff_t(T) - W, frames);
  for (; T < steps; ++T) wv.template advance<true>(x(T), _mm256_set1_epi32(static_cast<int32_t>(T)), fr, out, ptrdiff_t(T) - W, frames);
  wv.save(w);
  for (uint32_t i = i0; i < W; ++i) {
    *Ly::at(st, s0 + i - i0, kIc1, 0) = w.ic1[i];
    *Ly::at(st, s0 + i - i0, kIc2, 0) = w.ic2[i];
  }
}

struct Svf {
  static constexpr uint32_t kSpec = 4;  // x, cutoff, q, gain: Blk or Spl; mode, stages, prewarp: Spl (consts)

  // ---- float ------------------------------------------------------------------------------------------------------
  // Sections [s0, s0 + P) over the whole call, states in registers; the first pass reads x, later ones `out` in place.
  // CP.1: `cs` the coefficient section stride: 0 in a uniform call (every section runs section 0's coefficients), else 1.
  template <class S, uint32_t P, bool kFirst, bool kXSpl>
  static void pass(SvfState& st, uint32_t s0, const float* x, float* out, uint32_t frames, uint32_t cs) noexcept {
    constexpr uint32_t L = S::kW;
    using Ly = Layout<L>;
    using F = typename S::F;
    F ic1[P], ic2[P];
    Coefs<S> c[P];
    for (uint32_t p = 0; p < P; ++p) {
      ic1[p] = S::load(Ly::at(st, s0 + p, kIc1, 0));
      ic2[p] = S::load(Ly::at(st, s0 + p, kIc2, 0));
      c[p] = loadCoefs<S, L>(st, (s0 + p) * cs);
    }
    const F xs = kFirst && kXSpl ? S::load(x) : S::zero();
    for (uint32_t t = 0; t < frames; ++t) {
      F v = kFirst ? (kXSpl ? xs : S::load(x + static_cast<size_t>(t) * L)) : S::load(out + static_cast<size_t>(t) * L);
      for (uint32_t p = 0; p < P; ++p) v = step<S>(v, ic1[p], ic2[p], c[p]);
      S::store(out + static_cast<size_t>(t) * L, v);
    }
    for (uint32_t p = 0; p < P; ++p) {
      S::store(Ly::at(st, s0 + p, kIc1, 0), ic1[p]);
      S::store(Ly::at(st, s0 + p, kIc2, 0), ic2[p]);
    }
  }

  template <class S, bool kXSpl>
  static void cascade(SvfState& st, uint32_t n, const float* x, float* out, uint32_t frames, uint32_t cs) noexcept {
    if constexpr (S::kW == 1) {
      if (waveWins(n, frames)) {  // SW.J4: passes of up to 32 sections as a wavefront
        for (uint32_t s = 0; s < n; s += 32) {
          const uint32_t m = n - s < 32 ? n - s : 32;
          const float* src = s == 0 ? x : out;
          const bool spl = s == 0 && kXSpl;
          switch ((m + 7) / 8) {
            case 1: wavePass<1>(st, s, m, src, spl, out, frames, cs); break;
            case 2: wavePass<2>(st, s, m, src, spl, out, frames, cs); break;
            case 3: wavePass<3>(st, s, m, src, spl, out, frames, cs); break;
            default: wavePass<4>(st, s, m, src, spl, out, frames, cs); break;
          }
        }
        return;
      }
    }
    uint32_t s = 0;
    if (n >= 2) {
      pass<S, 2, true, kXSpl>(st, 0, x, out, frames, cs);
      s = 2;
    } else {
      pass<S, 1, true, kXSpl>(st, 0, x, out, frames, cs);
      s = 1;
    }
    for (; s + 2 <= n; s += 2) pass<S, 2, false, kXSpl>(st, s, x, out, frames, cs);
    if (s < n) pass<S, 1, false, kXSpl>(st, s, x, out, frames, cs);
  }

  // ---- double (lanes [lane0, lane0 + D::kW)) ------------------------------------------------------------------------
  template <class D, uint32_t L, uint32_t P>
  static void passD(SvfState& st, uint32_t s0, uint32_t lane0, double* buf, uint32_t frames, uint32_t cs) noexcept {
    using Ly = Layout<L>;
    using F = typename D::F;
    F ic1[P], ic2[P];
    Coefs<D> c[P];
    for (uint32_t p = 0; p < P; ++p) {
      ic1[p] = D::state(Ly::at(st, s0 + p, kIc1, lane0), Ly::at(st, s0 + p, kIc1Hi, lane0));
      ic2[p] = D::state(Ly::at(st, s0 + p, kIc2, lane0), Ly::at(st, s0 + p, kIc2Hi, lane0));
      c[p] = loadCoefsD<D, L>(st, (s0 + p) * cs, lane0);
    }
    for (uint32_t t = 0; t < frames; ++t) {
      F v = D::ld(buf + t * D::kW);
      for (uint32_t p = 0; p < P; ++p) v = step<D>(v, ic1[p], ic2[p], c[p]);
      D::st(buf + t * D::kW, v);
    }
    for (uint32_t p = 0; p < P; ++p) {
      D::setState(Ly::at(st, s0 + p, kIc1, lane0), Ly::at(st, s0 + p, kIc1Hi, lane0), ic1[p]);
      D::setState(Ly::at(st, s0 + p, kIc2, lane0), Ly::at(st, s0 + p, kIc2Hi, lane0), ic2[p]);
    }
  }

  // The whole call in chunks of 64 frames through a double buffer (x in, out at the end).
  template <class D, uint32_t L, bool kXSpl>
  static void cascadeD(SvfState& st, uint32_t n, uint32_t lane0, const float* x, float* out, uint32_t frames,
                       uint32_t cs) noexcept {
    constexpr uint32_t kChunk = 64;
    alignas(32) double buf[kChunk * D::kW];
    for (uint32_t c0 = 0; c0 < frames; c0 += kChunk) {
      const uint32_t m = frames - c0 < kChunk ? frames - c0 : kChunk;
      for (uint32_t t = 0; t < m; ++t)
        D::st(buf + t * D::kW, D::cvt(x + (kXSpl ? 0 : static_cast<size_t>(c0 + t) * L) + lane0));
      uint32_t s = 0;
      for (; s + 2 <= n; s += 2) passD<D, L, 2>(st, s, lane0, buf, m, cs);
      if (s < n) passD<D, L, 1>(st, s, lane0, buf, m, cs);
      for (uint32_t t = 0; t < m; ++t) D::put(out + static_cast<size_t>(c0 + t) * L + lane0, D::ld(buf + t * D::kW));
    }
  }

  // One frame through every section, states in memory (the audio-rate path).
  template <class D, uint32_t L>
  static void frameD(SvfState& st, uint32_t n, uint32_t lane0, const float* x, float* out, uint32_t cs) noexcept {
    using Ly = Layout<L>;
    typename D::F v = D::cvt(x + lane0);
    auto run = [&](auto coefsOf) {
      for (uint32_t s = 0; s < n; ++s) {
        auto ic1 = D::state(Ly::at(st, s, kIc1, lane0), Ly::at(st, s, kIc1Hi, lane0));
        auto ic2 = D::state(Ly::at(st, s, kIc2, lane0), Ly::at(st, s, kIc2Hi, lane0));
        v = step<D>(v, ic1, ic2, coefsOf(s));
        D::setState(Ly::at(st, s, kIc1, lane0), Ly::at(st, s, kIc1Hi, lane0), ic1);
        D::setState(Ly::at(st, s, kIc2, lane0), Ly::at(st, s, kIc2Hi, lane0), ic2);
      }
    };
    if (cs == 0) {  // CP.1: a uniform call: section 0's coefficients, converted once
      const Coefs<D> c0 = loadCoefsD<D, L>(st, 0, lane0);
      run([&](uint32_t) { return c0; });
    } else {
      run([&](uint32_t s) { return loadCoefsD<D, L>(st, s, lane0); });
    }
    D::put(out + lane0, v);
  }

  // ---- precision switches and the guard ------------------------------------------------------------------------------
  // A group whose section count crosses kDoubleFrom carries its states over (float <-> double) for sections [0, n),
  // in place (the float field becomes the double's lo half and back).
  template <uint32_t L>
  static void switchPrecision(SvfState& st, uint32_t n, bool toDouble) noexcept {
    using Ly = Layout<L>;
    for (uint32_t s = 0; s < n; ++s)
      for (uint32_t l = 0; l < L; ++l)
        for (uint32_t f : {kIc1, kIc2}) {
          float* lo = Ly::at(st, s, f, l);
          float* hi = Ly::at(st, s, f + 1, l);
          uint32_t w0, w1;
          if (toDouble) {
            const uint64_t b = std::bit_cast<uint64_t>(static_cast<double>(*lo));
            w0 = static_cast<uint32_t>(b);
            w1 = static_cast<uint32_t>(b >> 32);
            std::memcpy(lo, &w0, 4);
            std::memcpy(hi, &w1, 4);
          } else {
            std::memcpy(&w0, lo, 4);
            std::memcpy(&w1, hi, 4);
            *lo = static_cast<float>(std::bit_cast<double>(static_cast<uint64_t>(w1) << 32 | w0));
          }
        }
  }

  // Non-finite or runaway states (> 1e30) back to 0 (header).
  template <class S>
  static void guard(SvfState& st, uint32_t n) noexcept {
    constexpr uint32_t L = S::kW;
    using Ly = Layout<L>;
    const auto lim = S::set(1e30f);
    for (uint32_t s = 0; s < n; ++s)
      for (uint32_t f : {kIc1, kIc2}) {
        float* p = Ly::at(st, s, f, 0);
        const auto v = S::load(p);
        S::store(p, S::band(v, S::le(S::abs(v), lim)));
      }
  }
  template <class D, uint32_t L>
  static void guardD(SvfState& st, uint32_t n, uint32_t lane0) noexcept {
    using Ly = Layout<L>;
    for (uint32_t s = 0; s < n; ++s)
      for (uint32_t f : {kIc1, kIc2}) {
        float* lo = Ly::at(st, s, f, lane0);
        float* hi = Ly::at(st, s, f + 1, lane0);
        D::setState(lo, hi, D::keepSane(D::state(lo, hi)));
      }
  }

  // ---- coefficients ----------------------------------------------------------------------------------------------
  // The lane's inputs at frame offset o (gain 1 for the modes without one).
  template <bool kCSpl, bool kQSpl, bool kGSpl>
  static Inputs inputsAt(const KernelArgs& a, const LaneKey& k, size_t o, uint32_t l) noexcept {
    return {{a.in[1][(kCSpl ? 0 : o) + l], a.in[2][(kQSpl ? 0 : o) + l], k.gainMode ? a.in[3][(kGSpl ? 0 : o) + l] : 1.0f}};
  }

  // A frame's history (the line a segment starts on is the last three frames').
  static void pushHistory(SvfState& st, uint32_t l, const Inputs& v) noexcept {
    for (uint32_t i = 0; i < 3; ++i) {
      st.prev2[i][l] = st.prev[i][l];
      st.prev[i][l] = v.v[i];
    }
    st.primed[l] = 1;
  }

  // Param rate: lane l at inputs v for the whole call (`frames` frames): its exact design, no segment.
  template <uint32_t L>
  static void settle(SvfState& st, uint32_t l, const LaneKey& k, const Inputs& v, uint32_t frames, uint32_t nc) noexcept {
    if (st.key[l] != k.key || st.exact[l] == 0 || st.rem[l] != 0 || !sameInputs(st, l, v)) designExact<L>(st, l, k, v, nc);
    pushHistory(st, l, v);
    if (frames >= 2) pushHistory(st, l, v);
  }

  // Per call: each lane's key word and whether its mode has a gain (all ones / 0), as [8] arrays.
  struct CallKeys {
    alignas(32) uint32_t key[8];
    alignas(32) uint32_t gainMode[8];
  };

  template <class S>
  static uint32_t bits(typename S::F m) noexcept {
    if constexpr (S::kW == 1) return static_cast<uint32_t>(_mm_movemask_ps(m)) & 1u;
    else return static_cast<uint32_t>(_mm256_movemask_ps(m));
  }

  // Audio rate, one frame: each lane's coefficients for the frame at offset o (see the header). The per-lane decisions
  // are made for all lanes at once (one vector each); designs, segment starts and follows are per lane.
  template <class S, bool kCSpl, bool kQSpl, bool kGSpl>
  static void frameCoefs(SvfState& st, const KernelArgs& a, const LaneKey* keys, const CallKeys& ck,
                         size_t o, uint32_t active, uint32_t nc) noexcept {
    constexpr uint32_t L = S::kW;
    using Ly = Layout<L>;
    using F = typename S::F;
    const F one = S::set(1.0f);
    const F tol = S::set(kSegTol);
    // The inputs (gain 1 for the modes without one), and the decisions (header): on the predicted line, needs a design.
    F v[3] = {S::load(a.in[1] + (kCSpl ? 0 : o)), S::load(a.in[2] + (kQSpl ? 0 : o)),
              S::select(S::asF(S::loadu32(ck.gainMode)), S::load(a.in[3] + (kGSpl ? 0 : o)), one)};
    const float* designed[3] = {st.cutoff, st.q, st.gain};
    // On the line: |v − (base + slope·j)| ≤ tol·|base + slope·j| for each input, in the same operations for any lane
    // count (no contraction), so 1 and 8 lanes decide alike.
    auto onLine = [&](F j) {
      F on = S::ones();
      for (uint32_t i = 0; i < 3; ++i) {
        const F pred = S::add(S::load(st.base[i]), S::mul(S::load(st.slope[i]), j));
        on = S::band(on, S::le(S::abs(S::sub(v[i], pred)), S::mul(tol, S::abs(pred))));
      }
      return on;
    };
    uint32_t adv = 0, evt = 0, done = 0;
    F advM;
    if constexpr (L == 1) {  // branches: one lane's case is known early
      if (st.key[0] != ck.key[0]) {
        evt = 1;
      } else if (st.rem[0] != 0) {
        if (bits<S>(onLine(S::set(static_cast<float>(st.len[0] - st.rem[0] + 1)))) != 0) {
          adv = 1;
          done = st.rem[0] == 1 ? 1u : 0u;
        } else {
          evt = 1;
        }
      } else if (st.exact[0] == 0 || !sameInputs(st, 0, Inputs{{_mm_cvtss_f32(v[0]), _mm_cvtss_f32(v[1]), _mm_cvtss_f32(v[2])}})) {
        evt = 1;
      }
      advM = adv != 0 ? S::ones() : S::zero();
    } else {
      const auto rem = S::loadu32(st.rem);
      const F inSeg = S::bnot(S::asF(S::eqi(rem, S::seti(0))));
      const F keyOk = S::asF(S::eqi(S::loadu32(st.key), S::loadu32(ck.key)));
      const F on = onLine(S::add(S::toFloat(S::subi(S::loadu32(st.len), rem)), one));
      F same = S::ones();
      for (uint32_t i = 0; i < 3; ++i) same = S::band(same, S::asF(S::eqi(S::asI(v[i]), S::asI(S::load(designed[i])))));
      const F exact = S::bnot(S::asF(S::eqi(S::loadu32(st.exact), S::seti(0))));
      advM = S::band(keyOk, S::band(inSeg, on));
      const F evtM = S::bor(S::bnot(keyOk), S::bor(S::band(inSeg, S::bnot(on)), S::andnot(inSeg, S::bnot(S::band(same, exact)))));
      adv = bits<S>(advM);
      evt = bits<S>(evtM);
      done = adv & bits<S>(S::asF(S::eqi(rem, S::seti(1))));
    }
    alignas(32) float vv[3][8];
    for (uint32_t i = 0; i < 3; ++i) S::store(vv[i], v[i]);
    auto inputs = [&](uint32_t l) { return Inputs{{vv[0][l], vv[1][l], vv[2][l]}}; };
    // CP.1: the per-lane work (designs, segment starts, follows) only for the occupied lanes (KernelArgs::laneMask): a
    // free lane keeps its coefficients with the inputs they are the design of, or an unfinished segment, so the
    // decisions above redesign it when a voice that was not reset takes it (a reset one starts from key 0).
    evt &= active;
    done &= active;
    uint32_t follow = 0;
    if constexpr (L > 1) {  // a lane in lane l − 1's state with its inputs follows it (one design for a voice group)
      // OP.3: only while its key stands and is lane l − 1's this call. A lane whose key changed designs (designExact:
      // the identity and zeroed states past its count, which a follow, copying the sections the group runs, leaves
      // stale: a later call that ran more sections read them, NaN after a double cascade), and two lanes that were alike
      // but get different keys now do not copy each other. Lane l − 1 must be occupied (a free one skipped its work).
      for (uint32_t m = (evt | done) & ~1u & (active << 1); m != 0; m &= m - 1) {
        const uint32_t l = static_cast<uint32_t>(std::countr_zero(m));
        if (st.key[l] == ck.key[l] && ck.key[l - 1] == ck.key[l] && sameLogic(st, l, inputs(l), inputs(l - 1))) follow |= 1u << l;
      }
    }
    if (adv != 0) {
      // c += Δ1, Δ1 += Δ2 for the lanes on their line.
      for (uint32_t s = 0; s < nc; ++s)
        for (uint32_t f = 0; f < 6; ++f) {
          float* c = Ly::at(st, s, kD1 + f, 0);
          float* d1 = Ly::at(st, s, kF1 + f, 0);
          const F dv = S::load(d1);
          S::store(c, S::add(S::load(c), S::band(dv, advM)));
          S::store(d1, S::add(dv, S::band(S::load(Ly::at(st, s, kF2 + f, 0)), advM)));
        }
      // One frame further along: the inputs are those of the (interpolated) coefficients now.
      S::storeu32(st.rem, S::subi(S::loadu32(st.rem), S::andi(S::asI(advM), S::seti(1))));
      for (uint32_t i = 0; i < 3; ++i) S::store(const_cast<float*>(designed[i]), S::select(advM, v[i], S::load(designed[i])));
      S::storeu32(st.exact, S::andi(S::loadu32(st.exact), S::asI(S::bnot(advM))));
    }
    // CX.2: a uniform call (nc = 1) designs the section of every lane about to design exactly at once (AVX2 doubles,
    // four lanes a vector, those with the first one's mode and prewarp; each lane's bits as if alone): a phaser whose
    // voices each move their own cutoff designs every voice every frame.
    alignas(32) SvfKernelCoefs pre[L];
    uint32_t preMask = 0;
    if constexpr (L > 1) {
      const uint32_t need = evt & ~done & ~follow;
      if (nc == 1 && (need & (need - 1)) != 0) {
        const uint32_t l0 = static_cast<uint32_t>(std::countr_zero(need));
        alignas(32) double fc[8], q[8];
        uint32_t idx[8], n = 0;
        for (uint32_t m = need; m != 0; m &= m - 1) {
          const uint32_t l = static_cast<uint32_t>(std::countr_zero(m));
          if (keys[l].mode != keys[l0].mode || keys[l].prewarp != keys[l0].prewarp) continue;
          fc[n] = vv[0][l];
          q[n] = vv[1][l];
          idx[n++] = l;
        }
        SvfKernelCoefs c[8];
        svfUniformCoefs(keys[l0].mode, keys[l0].prewarp, fc, q, n, st.sampleRate[0], c);
        for (uint32_t i = 0; i < n; ++i) {
          pre[idx[i]] = c[i];
          preMask |= 1u << idx[i];
        }
      }
    }
    // The lanes that do not follow first (in lane order, as before: a design may copy lane l − 1's exact design, which
    // a lane about to follow still holds consistently with its recorded inputs), then every follow at once.
    for (uint32_t m = (evt | done) & ~follow; m != 0; m &= m - 1) {
      const uint32_t l = static_cast<uint32_t>(std::countr_zero(m));
      if ((done & (1u << l)) != 0) {
        openSegment<L>(st, l, keys[l], inputs(l), true, nc);
      } else {
        designExact<L>(st, l, keys[l], inputs(l), nc, (preMask >> l) & 1u ? &pre[l] : nullptr);
        openSegment<L>(st, l, keys[l], inputs(l), false, nc);
      }
    }
    if constexpr (L > 1) {
      if (follow != 0) followLanes(st, follow, nc);
    }
    // The history, after the follows (they copy lane l − 1's from before it).
    for (uint32_t i = 0; i < 3; ++i) {
      S::store(st.prev2[i], S::load(st.prev[i]));
      S::store(st.prev[i], v[i]);
    }
    S::storeu32(st.primed, S::seti(1));
  }

  // ---- AQ.5: inputs that move, designed in float eight at once (svf_moving.h) ------------------------------------------
  // Puts the exact designs of section s at the points of `mask` (inputs fc, q, g) into c: the sections beyond the float
  // designs' range (kMaxA2, kMaxGain). A bell at exactly 0 dB is designed as the identity without poles, which would hold
  // the state for that one frame of a moving gain (a step in the sound): it takes the poles of the next float's gain.
  static __declspec(noinline) void patchExact(svfmoving::Coefs8& c, uint32_t mask, uint32_t s, const LaneKey& k, __m256 fc,
                                              __m256 q, __m256 g, double sampleRate) noexcept {
    alignas(32) float in[3][8], v[6][8];
    _mm256_store_ps(in[0], fc);
    _mm256_store_ps(in[1], q);
    _mm256_store_ps(in[2], g);
    __m256* const field[6] = {&c.d1, &c.b1, &c.b2, &c.m0, &c.h1, &c.h2};
    for (uint32_t f = 0; f < 6; ++f) _mm256_store_ps(v[f], *field[f]);
    for (; mask != 0; mask &= mask - 1) {
      const uint32_t i = static_cast<uint32_t>(std::countr_zero(mask));
      SvfSection secs[kSvfMaxStages];
      const float gain = in[2][i] == 1.0f || in[2][i] != in[2][i] ? 1.0000001f : in[2][i];
      svfDesign(svfParamsFromInputs(in[0][i], in[1][i], gain, static_cast<float>(k.mode), static_cast<float>(k.stages),
                                    k.prewarp == SvfPrewarp::Bilinear ? 1.0f : 0.0f, sampleRate),
                secs);
      const SvfKernelCoefs e = svfKernelCoefs(secs[s]);
      const float w[6] = {e.d1, e.b1, e.b2, e.m0, e.h1, e.h2};
      for (uint32_t f = 0; f < 6; ++f) v[f][i] = w[f];
    }
    for (uint32_t f = 0; f < 6; ++f) *field[f] = _mm256_load_ps(v[f]);
  }

  // Audio rate, every lane of key k, the cascade in float, any mode but the shelves. A design is a function of its frame's
  // inputs alone, so the call's split does not matter and nothing of it is kept: a call at rest designs exactly (`exact`).
  // 8 lanes: each frame's lanes at once. 1 lane: the next eight frames at once, then two sections per pass over them; so do
  // the voices of a group with few (AQ.27, movingVoices).
  struct MovingCall {
    SvfState* st;
    const float* in[4];  // x, cutoff, q, gain
    uint32_t by[4];      // floats per frame of each (0: Spl)
    float* out;
  };
  static MovingCall movingCall(const KernelArgs& a, uint32_t lanes, uint32_t splMask) noexcept {
    MovingCall c;
    c.st = static_cast<SvfState*>(a.state);
    for (uint32_t i = 0; i < 4; ++i) c.in[i] = a.in[i], c.by[i] = splBit(splMask, i) ? 0u : lanes;
    c.out = a.out[0];
    return c;
  }
  static svfmoving::Rate rateOf(const SvfState& st, SvfPrewarp prewarp) noexcept {
    return {_mm256_load_ps(st.wPerHz), _mm256_load_ps(st.maxHz), prewarp == SvfPrewarp::Bilinear};
  }
  // What the next call goes on from, whichever path it takes: the last two frames' inputs, no design, no segment. (Before
  // the frames run: a twin's output may take a buffer that only the first call still reads.)
  template <class S>
  static void remember(const MovingCall& c, uint32_t frames, bool gainMode) noexcept {
    SvfState& st = *c.st;
    float* const designed[3] = {st.cutoff, st.q, st.gain};
    for (uint32_t i = 0; i < 3; ++i) {
      const auto at = [&](uint32_t t) {
        return i == 2 && !gainMode ? S::set(1.0f) : S::load(c.in[1 + i] + static_cast<size_t>(t) * c.by[1 + i]);
      };
      const auto last = at(frames - 1);
      S::store(st.prev2[i], frames >= 2 ? at(frames - 2) : S::load(st.prev[i]));
      S::store(st.prev[i], last);
      S::store(designed[i], last);
    }
    S::storeu32(st.exact, S::seti(0));
    S::storeu32(st.rem, S::seti(0));
    S::storeu32(st.primed, S::seti(1));
  }
  // What the frames of a call at a moving cutoff share: the sections' Qs (one takes the Q input, the others, of a low pass
  // or a high pass, stand still) and the gain, set again per frame where they move.
  template <SvfMode kMode>
  struct MovingDesign {
    static constexpr bool kBell = kMode == SvfMode::Bell;
    static constexpr bool kRepeats = uniformMode(kMode) || kBell;  // one section's design is the cascade's
    const LaneKey& k;
    svfmoving::Rate rate;
    double sampleRate;
    uint32_t top;
    float topScale;
    svfmoving::Damp damps[kRepeats ? 1 : svfmoving::kMaxSections];  // (not top's)
    // What a Q and a gain per point give.
    struct Own {
      __m256 q, g;
      svfmoving::Gain gain;
      svfmoving::Damp damp;  // section top's
    };

    MovingDesign(const SvfState& st, const LaneKey& key) noexcept : k(key), rate(rateOf(st, key.prewarp)), sampleRate(st.sampleRate[0]) {
      namespace mv = svfmoving;
      top = kRepeats ? 0u : mv::topSection(k.count);
      topScale = kRepeats ? 1.0f : mv::topScale(k.count);
      if constexpr (!kRepeats)
        for (uint32_t s = 0; s < k.count; ++s)
          if (s != top) damps[s] = mv::fixedDamp(k.count, s);
    }
    __forceinline Own own(__m256 q, __m256 g) const noexcept {
      namespace mv = svfmoving;
      const mv::Gain gain = mv::gainOf(g);
      const __m256 v = mv::sane(q, 0.01f, mv::all(100.0f), 0.70710678f);
      return {q, g, gain, mv::damp(kBell ? mv::mul(v, mv::root(gain.G)) : mv::mul(v, mv::all(topScale)))};
    }
    // A cutoff per lane, of which the points `on` count.
    struct At {
      __m256 fc;
      svfmoving::Freq f;
      uint32_t beyond;  // the points out of the float designs' reach (header of svf_moving.h): that section in double
    };
    __forceinline At at(const Own& o, __m256 fc, uint32_t on) const noexcept {
      namespace mv = svfmoving;
      At p{fc, mv::freq(fc, rate), 0};
      __m256 far = mv::less(mv::all(mv::kMaxA2), mv::mul(o.damp.z2, p.f.t));
      if constexpr (kBell) far = _mm256_or_ps(far, mv::less(mv::all(mv::kMaxGain), o.gain.G));
      p.beyond = mv::bits(_mm256_andnot_ps(p.f.lin, far)) & on;
      return p;
    }
    __forceinline svfmoving::Coefs8 section(const Own& o, const At& p, uint32_t s) const noexcept {
      svfmoving::Coefs8 c = svfmoving::section<kMode>(p.f, kRepeats || s == top ? o.damp : damps[s], o.gain);
      if (p.beyond != 0 && s == top) patchExact(c, p.beyond, s, k, p.fc, o.q, o.g, sampleRate);
      return c;
    }
  };
  // Frame t of 8-lane calls that share the design at the cutoffs fc.
  template <SvfMode kMode, class... Call>
  static __forceinline void frame8(const MovingDesign<kMode>& d, const typename MovingDesign<kMode>::Own& o, __m256 fc, uint32_t t,
                                   uint32_t active, const Call&... call) noexcept {
    using Ly = Layout<8>;
    const typename MovingDesign<kMode>::At p = d.at(o, fc, active);
    __m256 v[sizeof...(Call)] = {_mm256_loadu_ps(call.in[0] + static_cast<size_t>(t) * call.by[0])...};
    svfmoving::Coefs8 c;
    if constexpr (MovingDesign<kMode>::kRepeats) c = d.section(o, p, 0);
    const auto one = [&](SvfState& st, uint32_t s, __m256& y) {
      __m256 ic1 = S8::load(Ly::at(st, s, kIc1, 0)), ic2 = S8::load(Ly::at(st, s, kIc2, 0));
      y = step<S8>(y, ic1, ic2, Coefs<S8>{c.d1, c.b1, c.b2, c.m0, c.h1, c.h2});
      S8::store(Ly::at(st, s, kIc1, 0), ic1);
      S8::store(Ly::at(st, s, kIc2, 0), ic2);
    };
    for (uint32_t s = 0; s < d.k.count; ++s) {
      if constexpr (!MovingDesign<kMode>::kRepeats) c = d.section(o, p, s);
      uint32_t i = 0;
      (one(*call.st, s, v[i++]), ...);
    }
    uint32_t i = 0;
    (_mm256_storeu_ps(call.out + static_cast<size_t>(t) * 8, v[i++]), ...);
  }
  // Whether two cutoffs are the same but for a rounding, lane for lane (`lanes`: those that count): within 4 ulps (0.0005
  // cents). A stereo filter whose right cutoff is worked out from the left one ((f + 10) · 1 − 10) is never equal bit for bit.
  static __forceinline bool sameCutoffs(__m256 a, __m256 b, uint32_t lanes = 0xFFu) noexcept {
    const __m256i apart = _mm256_abs_epi32(_mm256_sub_epi32(_mm256_castps_si256(a), _mm256_castps_si256(b)));
    const __m256i close = _mm256_cmpeq_epi32(_mm256_min_epu32(apart, _mm256_set1_epi32(4)), apart);
    return (static_cast<uint32_t>(_mm256_movemask_ps(_mm256_castsi256_ps(close))) | ~lanes & 0xFFu) == 0xFFu;
  }
  // ---- AQ.27: a voice group with few voices -----------------------------------------------------------------------------
  // A design costs the same for eight frames of one voice as for one frame of eight voices. With up to kFewVoices lanes
  // occupied (KernelInfo::readsLanes) each voice's next eight frames are designed at once, then the recursion runs over them
  // with the voices side by side, two sections a pass. Free lanes give 0 and their states hold (a note-on resets them).
  static constexpr uint32_t kFewVoices = 4;
  // Two voices or four (kFour) in a vector; with kTwin those of two filters on the same designs, b's behind a's.
  template <bool kFour, bool kTwin>
  struct Voices {
    using S = std::conditional_t<kFour && kTwin, S8, S1>;  // (S1's operations are those of all four elements)
    using F = typename S::F;
    static constexpr uint32_t kEach = kFour ? 4 : 2;
    uint32_t count = 0, lane[4] = {};
    __m256i pick, ofA, ofB;  // the voices' lanes; where a lane of a, of b stands in the vector
    __m256 on;               // the occupied lanes
    explicit Voices(uint32_t active) noexcept {
      alignas(32) int32_t p[8] = {}, q[8] = {}, m[8] = {};
      for (uint32_t l = 0; l < 8; ++l) {
        if ((active >> l & 1u) == 0) continue;
        p[count] = static_cast<int32_t>(l), q[l] = static_cast<int32_t>(count), m[l] = -1;
        lane[count++] = l;
      }
      pick = _mm256_load_si256(reinterpret_cast<const __m256i*>(p));
      ofA = _mm256_load_si256(reinterpret_cast<const __m256i*>(q));
      ofB = _mm256_add_epi32(ofA, _mm256_set1_epi32(static_cast<int>(kEach)));
      on = _mm256_castsi256_ps(_mm256_load_si256(reinterpret_cast<const __m256i*>(m)));
    }
    __forceinline F load(const float* a, const float* b) const noexcept {  // eight lanes each
      const auto of = [this](const float* v) { return _mm256_castps256_ps128(_mm256_permutevar8x32_ps(_mm256_loadu_ps(v), pick)); };
      if constexpr (!kTwin) return of(a);
      else if constexpr (kFour) return _mm256_insertf128_ps(_mm256_castps128_ps256(of(a)), of(b), 1);
      else return _mm_movelh_ps(of(a), of(b));
    }
    __forceinline __m256 lanes(F v, __m256i of) const noexcept {
      if constexpr (kFour && kTwin) return _mm256_permutevar8x32_ps(v, of);
      else return _mm256_permutevar8x32_ps(_mm256_castps128_ps256(v), of);
    }
    __forceinline void out(float* a, float* b, F v) const noexcept {
      _mm256_storeu_ps(a, _mm256_and_ps(lanes(v, ofA), on));
      if constexpr (kTwin) _mm256_storeu_ps(b, _mm256_and_ps(lanes(v, ofB), on));
    }
    __forceinline void keep(float* a, float* b, F v) const noexcept {
      _mm256_store_ps(a, _mm256_blendv_ps(_mm256_load_ps(a), lanes(v, ofA), on));
      if constexpr (kTwin) _mm256_store_ps(b, _mm256_blendv_ps(_mm256_load_ps(b), lanes(v, ofB), on));
    }
    // A coefficient of the voices v, eight frames each → frame by frame; then frame i of it.
    using Frames = float[8 * kEach];
    static __forceinline void frames(const __m256 (&v)[4], Frames& c) noexcept {
      const __m256 lo = _mm256_unpacklo_ps(v[0], v[1]), hi = _mm256_unpackhi_ps(v[0], v[1]);
      if constexpr (kFour) {
        const __m256 lo2 = _mm256_unpacklo_ps(v[2], v[3]), hi2 = _mm256_unpackhi_ps(v[2], v[3]);
        const __m256 r[4] = {_mm256_shuffle_ps(lo, lo2, 0x44), _mm256_shuffle_ps(lo, lo2, 0xEE), _mm256_shuffle_ps(hi, hi2, 0x44),
                             _mm256_shuffle_ps(hi, hi2, 0xEE)};
        for (uint32_t i = 0; i < 4; ++i) {
          _mm_store_ps(c + 4 * i, _mm256_castps256_ps128(r[i]));
          _mm_store_ps(c + 16 + 4 * i, _mm256_extractf128_ps(r[i], 1));
        }
      } else {
        _mm_store_ps(c, _mm256_castps256_ps128(lo));
        _mm_store_ps(c + 4, _mm256_castps256_ps128(hi));
        _mm_store_ps(c + 8, _mm256_extractf128_ps(lo, 1));
        _mm_store_ps(c + 12, _mm256_extractf128_ps(hi, 1));
      }
    }
    static __forceinline F frame(const Frames& c, uint32_t i) noexcept {
      const float* const p = c + static_cast<size_t>(i) * kEach;
      if constexpr (kFour && kTwin) return _mm256_broadcast_ps(reinterpret_cast<const __m128*>(p));
      else if constexpr (kFour) return _mm_load_ps(p);
      else if constexpr (kTwin) return _mm_castpd_ps(_mm_loaddup_pd(reinterpret_cast<const double*>(p)));
      else return _mm_castsi128_ps(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(p)));
    }
  };
  // Frames t … t + m − 1 (m ≤ 8; past them, copies of the last) of lane l.
  static __forceinline __m256 laneFrames(const float* p, uint32_t stride, uint32_t l, uint32_t t, uint32_t m) noexcept {
    if (stride == 0) return _mm256_broadcast_ss(p + l);
    p += static_cast<size_t>(t) * 8 + l;
    const auto four = [p, m](uint32_t i) {
      const auto at = [p, m](uint32_t j) { return _mm_load_ss(p + static_cast<size_t>(j < m ? j : m - 1) * 8); };
      return _mm_movelh_ps(_mm_unpacklo_ps(at(i), at(i + 1)), _mm_unpacklo_ps(at(i + 2), at(i + 3)));
    };
    return _mm256_insertf128_ps(_mm256_castps128_ps256(four(0)), four(4), 1);
  }
  template <SvfMode kMode, bool kFour, bool kTwin>
  static __declspec(noinline) void movingVoices(const MovingCall& a, const MovingCall& b, const LaneKey& k, uint32_t active,
                                                uint32_t frames) noexcept {
    using D = MovingDesign<kMode>;
    using Vs = Voices<kFour, kTwin>;
    using S = typename Vs::S;
    using F = typename S::F;
    using Ly = Layout<8>;
    const D d(*a.st, k);
    const Vs vs(active);
    const uint32_t n = k.count, qs = a.by[2], gs = D::kBell ? a.by[3] : 0u;
    const size_t xa = a.by[0], xb = b.by[0];
    typename D::Own own[4];
    typename D::At at[4];
    alignas(32) typename Vs::Frames c[2][6];
    const auto design = [&](uint32_t s, typename Vs::Frames (&to)[6]) {
      __m256 v[6][4];
      for (uint32_t i = 0; i < Vs::kEach; ++i) {
        const svfmoving::Coefs8 e = i < vs.count ? d.section(own[i], at[i], s) : svfmoving::Coefs8{};  // (0: a voice that is not)
        v[0][i] = e.d1, v[1][i] = e.b1, v[2][i] = e.b2, v[3][i] = e.m0, v[4][i] = e.h1, v[5][i] = e.h2;
      }
      for (uint32_t f = 0; f < 6; ++f) Vs::frames(v[f], to[f]);
    };
    const auto coefs = [](const typename Vs::Frames (&v)[6], uint32_t i) {
      return Coefs<S>{Vs::frame(v[0], i), Vs::frame(v[1], i), Vs::frame(v[2], i), Vs::frame(v[3], i), Vs::frame(v[4], i), Vs::frame(v[5], i)};
    };
    const auto state = [&](uint32_t s, uint32_t f) { return vs.load(Ly::at(*a.st, s, f, 0), Ly::at(*b.st, s, f, 0)); };
    const auto hold = [&](uint32_t s, uint32_t f, F v) { vs.keep(Ly::at(*a.st, s, f, 0), Ly::at(*b.st, s, f, 0), v); };
    for (uint32_t t = 0; t < frames; t += 8) {
      const uint32_t m = std::min(8u, frames - t);
      for (uint32_t i = 0; i < vs.count; ++i) {
        const uint32_t l = vs.lane[i];
        if (t == 0 || (qs | gs) != 0)
          own[i] = d.own(laneFrames(a.in[2], qs, l, t, m), D::kBell ? laneFrames(a.in[3], gs, l, t, m) : svfmoving::all(1.0f));
        at[i] = d.at(own[i], laneFrames(a.in[1], a.by[1], l, t, m), (1u << m) - 1u);
      }
      F y[8];
      for (uint32_t i = 0; i < m; ++i) y[i] = vs.load(a.in[0] + (t + i) * xa, b.in[0] + (t + i) * xb);
      if constexpr (D::kRepeats) design(0, c[0]);
      for (uint32_t s = 0; s < n; s += 2) {
        if constexpr (!D::kRepeats) design(s, c[0]);
        F a1 = state(s, kIc1), a2 = state(s, kIc2);
        if (s + 1 < n) {
          if constexpr (!D::kRepeats) design(s + 1, c[1]);
          const auto& c1 = c[D::kRepeats ? 0 : 1];
          F b1 = state(s + 1, kIc1), b2 = state(s + 1, kIc2);
          for (uint32_t i = 0; i < m; ++i) y[i] = step<S>(step<S>(y[i], a1, a2, coefs(c[0], i)), b1, b2, coefs(c1, i));
          hold(s + 1, kIc1, b1);
          hold(s + 1, kIc2, b2);
        } else {
          for (uint32_t i = 0; i < m; ++i) y[i] = step<S>(y[i], a1, a2, coefs(c[0], i));
        }
        hold(s, kIc1, a1);
        hold(s, kIc2, a2);
      }
      for (uint32_t i = 0; i < m; ++i) vs.out(a.out + static_cast<size_t>(t + i) * 8, b.out + static_cast<size_t>(t + i) * 8, y[i]);
    }
  }
  // Whether movingVoices ran the group's call (with kTwin: both calls, on one design where all their cutoffs are the same).
  template <SvfMode kMode, bool kTwin>
  static __forceinline bool ranVoices(const MovingCall& a, const MovingCall& b, const LaneKey& k, uint32_t active, uint32_t frames) noexcept {
    const auto voices = static_cast<uint32_t>(std::popcount(active));
    if (voices == 0 || voices > kFewVoices || frames < 8) return false;
    const auto run = [&](auto twin, const MovingCall& x, const MovingCall& y) {
      if (voices <= 2) movingVoices<kMode, false, decltype(twin)::value>(x, y, k, active, frames);
      else movingVoices<kMode, true, decltype(twin)::value>(x, y, k, active, frames);
    };
    if constexpr (kTwin) {
      bool shared = true;
      for (uint32_t t = 0; t < frames && shared; ++t)
        shared = sameCutoffs(_mm256_loadu_ps(a.in[1] + static_cast<size_t>(t) * a.by[1]),
                             _mm256_loadu_ps(b.in[1] + static_cast<size_t>(t) * b.by[1]), active);
      if (shared) {
        run(std::true_type{}, a, b);
        return true;
      }
      run(std::false_type{}, a, a);
      run(std::false_type{}, b, b);
    } else {
      run(std::false_type{}, a, a);
    }
    return true;
  }

  // kTwin (8 lanes): the frames of call b too, which has a's modes, Q and gain and does not read a's output. Where its
  // cutoffs are a's (sameCutoffs) a frame's design serves both; another frame has two.
  template <class S, SvfMode kMode, bool kTwin = false>
  static __declspec(noinline) void moving(const MovingCall& a, [[maybe_unused]] const MovingCall& b, const LaneKey& k,
                                          uint32_t active, uint32_t frames) noexcept {
    namespace mv = svfmoving;
    constexpr uint32_t L = S::kW;
    static_assert(!kTwin || L == 8);
    using Ly = Layout<L>;
    using D = MovingDesign<kMode>;
    constexpr bool kBell = D::kBell, kRepeats = D::kRepeats;
    if constexpr (L == 8)
      if (ranVoices<kMode, kTwin>(a, b, k, active, frames)) return;
    SvfState& st = *a.st;
    const uint32_t n = k.count;
    const D d(st, k);
    const uint32_t cs = a.by[1], qs = a.by[2], gs = kBell ? a.by[3] : 0u;
    const bool dampMoves = (qs | gs) != 0;
    const __m256 one = mv::all(1.0f);
    // The points of frame t (8 lanes) or of the m frames from t on (1 lane; past them, copies of the last).
    const auto points = [&](const float* p, uint32_t stride, uint32_t t, [[maybe_unused]] uint32_t m) -> __m256 {
      if constexpr (L == 8) {
        return _mm256_loadu_ps(p + static_cast<size_t>(t) * stride);
      } else {
        if (stride == 0) return _mm256_broadcast_ss(p);
        if (m == 8) return _mm256_loadu_ps(p + t);
        const __m256i in = _mm256_cmpgt_epi32(_mm256_set1_epi32(static_cast<int>(m)), _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7));
        return _mm256_blendv_ps(_mm256_broadcast_ss(p + t + m - 1), _mm256_maskload_ps(p + t, in), _mm256_castsi256_ps(in));
      }
    };
    typename D::Own o = d.own(points(a.in[2], qs, 0, 1), kBell ? points(a.in[3], gs, 0, 1) : one);
    constexpr uint32_t kStep = L == 8 ? 1 : 8;
    for (uint32_t t = 0; t < frames; t += kStep) {
      const uint32_t m = frames - t < kStep ? frames - t : kStep;
      const __m256 fc = points(a.in[1], cs, t, m);
      if (dampMoves) o = d.own(points(a.in[2], qs, t, m), kBell ? points(a.in[3], gs, t, m) : one);
      if constexpr (kTwin) {
        const __m256 fb = points(b.in[1], b.by[1], t, m);
        if (sameCutoffs(fc, fb)) {
          frame8<kMode>(d, o, fc, t, active, a, b);
        } else {
          for (const MovingCall* c : {&a, &b}) frame8<kMode>(d, o, c == &a ? fc : fb, t, active, *c);
        }
      } else if constexpr (L == 8) {
        frame8<kMode>(d, o, fc, t, active, a);
      } else {
        const typename D::At p = d.at(o, fc, (1u << m) - 1u);
        alignas(32) float y[8], c[2][6][8];
        for (uint32_t i = 0; i < m; ++i) y[i] = a.in[0][(static_cast<size_t>(t) + i) * a.by[0]];
        const auto put = [](float (&d)[6][8], const mv::Coefs8& e) {
          _mm256_store_ps(d[0], e.d1);
          _mm256_store_ps(d[1], e.b1);
          _mm256_store_ps(d[2], e.b2);
          _mm256_store_ps(d[3], e.m0);
          _mm256_store_ps(d[4], e.h1);
          _mm256_store_ps(d[5], e.h2);
        };
        const auto at = [](const float (&d)[6][8], uint32_t i) {
          return Coefs<S>{S::load(d[0] + i), S::load(d[1] + i), S::load(d[2] + i), S::load(d[3] + i), S::load(d[4] + i), S::load(d[5] + i)};
        };
        if constexpr (kRepeats) put(c[0], d.section(o, p, 0));
        for (uint32_t s = 0; s < n; s += 2) {
          if constexpr (!kRepeats) put(c[0], d.section(o, p, s));
          auto a1 = S::load(Ly::at(st, s, kIc1, 0)), a2 = S::load(Ly::at(st, s, kIc2, 0));
          if (s + 1 < n) {
            if constexpr (!kRepeats) put(c[1], d.section(o, p, s + 1));
            const auto& c1 = c[kRepeats ? 0 : 1];
            auto b1 = S::load(Ly::at(st, s + 1, kIc1, 0)), b2 = S::load(Ly::at(st, s + 1, kIc2, 0));
            for (uint32_t i = 0; i < m; ++i) S::store(y + i, step<S>(step<S>(S::load(y + i), a1, a2, at(c[0], i)), b1, b2, at(c1, i)));
            S::store(Ly::at(st, s + 1, kIc1, 0), b1);
            S::store(Ly::at(st, s + 1, kIc2, 0), b2);
          } else {
            for (uint32_t i = 0; i < m; ++i) S::store(y + i, step<S>(S::load(y + i), a1, a2, at(c[0], i)));
          }
          S::store(Ly::at(st, s, kIc1, 0), a1);
          S::store(Ly::at(st, s, kIc2, 0), a2);
        }
        for (uint32_t i = 0; i < m; ++i) a.out[t + i] = y[i];
      }
    }
  }

  // `moving` for a call of one frame (a feedback loop's): the same operations, without the loops around them, `guard` in it.
  template <class S, SvfMode kMode>
  static __declspec(noinline) void movingFrame(SvfState& st, const KernelArgs& a, const LaneKey& k, uint32_t active) noexcept {
    constexpr uint32_t L = S::kW;
    using F = typename S::F;
    using D = MovingDesign<kMode>;
    const auto point = [](const float* p) -> __m256 {
      if constexpr (L == 8) return _mm256_loadu_ps(p);
      else return _mm256_broadcast_ss(p);
    };
    const D d(st, k);
    const typename D::Own o = d.own(point(a.in[2]), D::kBell ? point(a.in[3]) : svfmoving::all(1.0f));
    const typename D::At p = d.at(o, point(a.in[1]), L == 8 ? active : 1u);
    const auto design = [&](uint32_t s) {
      const svfmoving::Coefs8 c = d.section(o, p, s);
      if constexpr (L == 8) return Coefs<S>{c.d1, c.b1, c.b2, c.m0, c.h1, c.h2};
      else return Coefs<S>{_mm256_castps256_ps128(c.d1), _mm256_castps256_ps128(c.b1), _mm256_castps256_ps128(c.b2),
                           _mm256_castps256_ps128(c.m0), _mm256_castps256_ps128(c.h1), _mm256_castps256_ps128(c.h2)};
    };
    Coefs<S> c = design(0);
    F v = S::load(a.in[0]);
    for (uint32_t s = 0; s < k.count; ++s) {
      if constexpr (!D::kRepeats)
        if (s != 0) c = design(s);
      v = sectionFrame<S>(st, s, v, c);
    }
    S::store(a.out[0], v);
    remember<S>(movingCall(a, L, 0), 1, D::kBell);
  }

  // One frame of section s, states in memory and guarded.
  template <class S>
  static __forceinline typename S::F sectionFrame(SvfState& st, uint32_t s, typename S::F x, const Coefs<S>& c) noexcept {
    using Ly = Layout<S::kW>;
    const auto lim = S::set(1e30f);
    auto ic1 = S::load(Ly::at(st, s, kIc1, 0)), ic2 = S::load(Ly::at(st, s, kIc2, 0));
    const auto y = step<S>(x, ic1, ic2, c);
    S::store(Ly::at(st, s, kIc1, 0), S::band(ic1, S::le(S::abs(ic1), lim)));
    S::store(Ly::at(st, s, kIc2, 0), S::band(ic2, S::le(S::abs(ic2), lim)));
    return y;
  }

  template <class S, SvfMode kMode>
  static void runMoving(SvfState& st, const KernelArgs& a, const LaneKey& k, uint32_t active, uint32_t splMask) noexcept {
    if (a.frames == 1) return movingFrame<S, kMode>(st, a, k, active);
    const MovingCall c = movingCall(a, S::kW, splMask);
    remember<S>(c, a.frames, k.gainMode);
    moving<S, kMode>(c, c, k, active, a.frames);
    guard<S>(st, k.count);
  }

  // ---- VS.40: one-lane calls whose coefficients glide, side by side (svf_glide.h) ----------------------------------------------
  // SvfState::primed of a lane whose coefficients are those of its last frame although they are no exact design (what a glide
  // leaves): the next one goes on from them. Every other path sets 1.
  static constexpr uint32_t kGliding = 2;
  // ... and of a lane that rests (Rest): its states are 0 and it has no coefficients.
  static constexpr uint32_t kResting = 3;

  // What a call of one lane does over its frames.
  enum class Part : uint8_t {
    Alone,   // its kernel's business: the row can't run it (a shelf that moves, inputs too fast for designs frames apart, ...)
    Still,   // its cutoff, Q and gain stand
    Glides,  // each of them stands or goes in a line, and designs a few frames apart, the coefficients in a line between them,
             // are the same filter to an ear
    Rests,   // its output is its input (Rest::Yes)
  };
  struct RowCall {
    MovingCall call;
    LaneKey key;
    Part part;
    float was[3], slope[3];  // Glides: cutoff, Q and gain in the frame before the call, and what they gain per frame
    uint32_t chunk;          // ... the frames eight designs reach over
  };
  static bool isShelf(SvfMode m) noexcept { return m == SvfMode::LowShelf || m == SvfMode::HighShelf; }

  // Whether the frames of a control (`spl`: one value for all) all hold.
  template <class Holds>
  static bool always(const float* p, bool spl, uint32_t frames, const Holds& holds) noexcept {
    if (spl) return holds(_mm256_broadcast_ss(p)) == 0xFF;
    uint32_t i = 0;
    for (; i + 8 <= frames; i += 8)
      if (holds(_mm256_loadu_ps(p + i)) != 0xFF) return false;
    for (; i < frames; ++i)
      if (holds(_mm256_broadcast_ss(p + i)) != 0xFF) return false;
    return true;
  }
  // A filter that does nothing rests: a bell or a shelf at exactly 0 dB, and one that is open, a low pass from 20 kHz on or a high pass at
  // 0 Hz, in every frame of a call. Its output is its input and its states are 0. At 0 dB a bell is its input too, so it comes and goes by
  // itself; an open pass is not quite (a low pass at 20 kHz takes 1.2 dB off 15 kHz; a high pass keeps the offset it had when its cutoff
  // reached 0): between its rest and its work it fades for 10 ms, over as many calls as that takes (fadeOf). A feedback loop's filter, one
  // frame a call, never rests.
  enum class Rest : uint8_t { No, Yes, Fades };
  static constexpr float kOpenHz = 19999.0f;  // (20 kHz but for the rounding of the curve that gives it; VS.42's svfOpen says the same)
  // How far a pass is on its way to rest, in frames: 0 it works, fadeFrames() it rests. (1 lane: a word no other lane needs.)
  static uint32_t& fadeOf(SvfState& st) noexcept { return st.len[1]; }
  static uint32_t fadeFrames(const SvfState& st) noexcept { return static_cast<uint32_t>(std::max(64.0f, 0.01f * st.sampleRate[0])); }
  static bool isOpen(const KernelArgs& a, const LaneKey& k, uint32_t splMask) noexcept {  // (a kernel knows its mask, the args may not)
    const auto all = [&](uint32_t in, const auto& holds) { return always(a.in[in], splBit(splMask, in), a.frames, holds); };
    if (k.gainMode) return all(3, [](__m256 v) { return _mm256_movemask_ps(_mm256_cmp_ps(v, _mm256_set1_ps(1.0f), _CMP_EQ_OQ)); });
    if (k.mode == SvfMode::Lowpass) return all(1, [](__m256 v) { return _mm256_movemask_ps(_mm256_cmp_ps(v, _mm256_set1_ps(kOpenHz), _CMP_GE_OQ)); });
    return k.mode == SvfMode::Highpass && all(1, [](__m256 v) { return _mm256_movemask_ps(_mm256_cmp_ps(v, _mm256_setzero_ps(), _CMP_LE_OQ)); });
  }
  static Rest restOf(const KernelArgs& a, const LaneKey& k, uint32_t splMask) noexcept {
    const SvfState& st = *static_cast<const SvfState*>(a.state);
    const bool rested = st.primed[0] == kResting, fading = st.len[1] != 0;
    if (a.frames < svfglide::kPoints && !rested && !fading) return Rest::No;
    const bool open = isOpen(a, k, splMask), pass = k.mode == SvfMode::Lowpass || k.mode == SvfMode::Highpass;
    if (!pass) return open ? Rest::Yes : Rest::No;
    if (open) return rested || st.primed[0] == 0 ? Rest::Yes : Rest::Fades;
    return fading ? Rest::Fades : Rest::No;
  }

  // How many frames of a call eight designs may reach over, 0: a design per frame. Between two designs r apart (relative) the coefficients
  // are r² / 8 from their curve. For Q and gain that is the error itself; for the cutoff it detunes the filter, which its poles' Q turns into
  // an error of its sound: the reach falls with √Q, the sections' summed for a cascade, a boosting bell's times √gain (its poles').
  // The sound stays within -90 dB of a design per frame (tests/dsp/test_svf_glide.cpp).
  static uint32_t chunkOf(const RowCall& r, uint32_t frames) noexcept {
    float step[3], high[3];
    for (uint32_t i = 0; i < 3; ++i) {
      const float a = std::fabs(r.was[i]), b = std::fabs(r.was[i] + r.slope[i] * static_cast<float>(frames));
      high[i] = std::max(a, b);
      step[i] = r.slope[i] == 0.0f ? 0.0f : std::fabs(r.slope[i]) / std::min(a, b);
    }
    const float n = static_cast<float>(r.key.count), q = std::min(high[1], 100.0f);
    const float poles = r.key.mode == SvfMode::Bell ? q * std::sqrt(std::max(high[2], 1.0f))
                        : uniformMode(r.key.mode)   ? q * n
                                                    : q * svfmoving::topScale(r.key.count) + 0.7f * (n - 1.0f);
    const float reach = std::min(svfglide::kStep, svfglide::kDetune / std::sqrt(std::max(poles, 0.5f)));
    for (uint32_t chunk = svfglide::kChunk; chunk >= svfglide::kLeastChunk; chunk /= 2) {
      const float apart = static_cast<float>(std::min(frames, chunk)) / static_cast<float>(svfglide::kPoints);
      if (step[0] * apart <= reach && step[1] * apart <= svfglide::kStep && step[2] * apart <= svfglide::kStep) return chunk;
    }
    return 0;
  }

  // Whether a 1-lane call that neither rests nor stands glides; fills in how.
  static bool glides(const KernelArgs& a, RowCall& r) noexcept {
    const SvfState& st = *r.call.st;
    if (isShelf(r.key.mode) || r.key.count > svfglide::kSlots || a.frames < svfglide::kPoints) return false;
    for (uint32_t i = 0; i < 3; ++i) {
      r.slope[i] = 0.0f;
      if (i == 2 && !r.key.gainMode) {
        r.was[2] = 1.0f;
        continue;
      }
      const float* const p = r.call.in[1 + i];
      r.was[i] = st.primed[0] != 0 ? st.prev[i][0] : p[0];
      if (r.call.by[1 + i] == 0) {
        if (!same(p[0], r.was[i])) return false;  // (a jump between two blocks)
        continue;
      }
      if (!svfglide::lineOf(p, r.was[i], a.frames, r.slope[i])) return false;
    }
    r.chunk = chunkOf(r, a.frames);
    return r.chunk != 0;
  }

  // Whether call `a` glides or rests just as r (call b, whose x is a Blk) does: a band's other channel, which reads the same lanes.
  static bool alsoPart(const KernelArgs& a, const KernelArgs& b, const RowCall& r) noexcept {
    if ((r.part != Part::Glides && r.part != Part::Rests) || ((a.splMask ^ b.splMask) & 0x7Fu) != 0) return false;
    for (uint32_t i = 1; i < 7; ++i)
      if (a.in[i] != b.in[i]) return false;
    const SvfState &sa = *static_cast<const SvfState*>(a.state), &sb = *r.call.st;
    if (sa.sections[0] != sb.sections[0] || !same(sa.sampleRate[0], sb.sampleRate[0]) || sa.primed[0] != sb.primed[0] || sa.len[1] != sb.len[1]) return false;
    return sa.primed[0] == 0 || (same(sa.prev[0][0], sb.prev[0][0]) && same(sa.prev[1][0], sb.prev[1][0]) && same(sa.prev[2][0], sb.prev[2][0]));
  }

  // What call `a` (its state one lane) does, without changing its state.
  static void partOf(const KernelArgs& a, RowCall& r) noexcept {
    const SvfState& st = *static_cast<const SvfState*>(a.state);
    const uint32_t cap = st.sections[0] < 1 ? 1u : st.sections[0] > kSvfStateSections ? kSvfStateSections : st.sections[0];
    r.call = movingCall(a, 1, a.splMask);
    r.key = laneKey(a.in[4][0], a.in[5][0], a.in[6][0], cap);
    r.part = Part::Alone;
    const Rest rest = restOf(a, r.key, a.splMask);
    if (rest != Rest::No) {
      if (rest == Rest::Yes && r.call.by[0] != 0) r.part = Part::Rests;
    } else if ((a.splMask & 0xEu) == 0xEu || atRest<S1>(st, a, r.key.gainMode ? 1u : 0u, a.splMask)) {
      if (r.key.count == 1) r.part = Part::Still;
    } else if (r.call.by[0] != 0 && glides(a, r)) {
      r.part = Part::Glides;
    }
  }

  // The state of a filter that rests. It starts from silence when it wakes: what a bell or a shelf adds to its input begins at nothing at
  // 0 dB, so what the states lack fades in with the gain. (Left as they were, they would play the last sound the filter heard.)
  static void rest(SvfState& st, const LaneKey& k) noexcept {
    for (uint32_t s = 0; s < k.count; ++s) _mm_storeu_ps(Layout<1>::at(st, s, kIc1, 0), _mm_setzero_ps());  // (both, in either precision)
    st.exact[0] = st.rem[0] = 0;
    st.primed[0] = kResting;
    fadeOf(st) = k.gainMode ? 0u : fadeFrames(st);
  }
  // The state after a call that rested. (Before anything is written: the call's output may take the buffer of an input.)
  static void restState(const MovingCall& c, const LaneKey& k, uint32_t frames) noexcept {
    if (c.st->key[0] != k.key) takeKey<1>(*c.st, 0, k);
    remember<S1>(c, frames, k.gainMode);
    rest(*c.st, k);
  }
  // A pass's call between its rest and its work: the filter runs, and its output is blended with its input, along s·s·(3 − 2s): no corner.
  static __declspec(noinline) void crossfade(const KernelArgs& a, const LaneKey& k, KernelFn filter, uint32_t splMask) noexcept {
    constexpr uint32_t kPiece = 256;
    SvfState& st = *static_cast<SvfState*>(a.state);
    const bool open = isOpen(a, k, splMask), spl = splBit(splMask, 0);
    if (st.primed[0] == kResting) st.primed[0] = 1;
    const uint32_t length = fadeFrames(st);
    const float inv = 1.0f / static_cast<float>(length);
    alignas(32) float x[kPiece];
    for (uint32_t t0 = 0; t0 < a.frames; t0 += kPiece) {
      const uint32_t n = std::min(kPiece, a.frames - t0);
      const float* in[7];
      for (uint32_t i = 0; i < 7; ++i) in[i] = a.in[i] + (i > 3 || splBit(splMask, i) ? 0u : t0);  // (mode, stages, prewarp: one for all frames)
      float* const out[1] = {a.out[0] + t0};
      KernelArgs piece = a;
      piece.in = in, piece.out = out, piece.frames = n;
      for (uint32_t t = 0; t < n; ++t) x[t] = in[0][spl ? 0u : t];
      filter(piece);
      uint32_t at = std::min(fadeOf(st), length);
      for (uint32_t t = 0; t < n; ++t) {
        at = open ? std::min(at + 1, length) : at - (at != 0 ? 1u : 0u);
        const float s = static_cast<float>(at) * inv;
        out[0][t] = at == length ? x[t] : out[0][t] + s * s * (3.0f - 2.0f * s) * (x[t] - out[0][t]);
      }
      fadeOf(st) = at;
    }
    if (fadeOf(st) == length) rest(st, k);
  }

  // The coefficients of section s at eight points (cutoffs, Qs, gains).
  template <SvfMode kMode>
  static __declspec(noinline) svfmoving::Coefs8 designSection(const SvfState& st, const LaneKey& k, uint32_t s, const __m256 (&v)[3]) noexcept {
    const MovingDesign<kMode> d(st, k);
    const auto o = d.own(v[1], v[2]);
    return d.section(o, d.at(o, v[0], 0xFFu), MovingDesign<kMode>::kRepeats ? 0 : s);
  }
  static void designPoints(const SvfState& st, const LaneKey& k, uint32_t s, const __m256 (&v)[3], __m256 (&to)[6]) noexcept {
    svfmoving::Coefs8 c{};
    switch (k.mode) {
      case SvfMode::Lowpass: c = designSection<SvfMode::Lowpass>(st, k, s, v); break;
      case SvfMode::Highpass: c = designSection<SvfMode::Highpass>(st, k, s, v); break;
      case SvfMode::Bandpass: c = designSection<SvfMode::Bandpass>(st, k, s, v); break;
      case SvfMode::Notch: c = designSection<SvfMode::Notch>(st, k, s, v); break;
      case SvfMode::Bell: c = designSection<SvfMode::Bell>(st, k, s, v); break;
      case SvfMode::Allpass: c = designSection<SvfMode::Allpass>(st, k, s, v); break;
      case SvfMode::LowShelf:
      case SvfMode::HighShelf: break;  // (they do not glide)
    }
    to[0] = c.d1, to[1] = c.b1, to[2] = c.b2, to[3] = c.m0, to[4] = c.h1, to[5] = c.h2;
  }

  // A call's place in a row: its first section and its channel. `mono`: both channels.
  struct RowPlace {
    const RowCall* call;
    uint32_t slot, channel;
    bool mono;
  };

  // Whether b's designs are a's: the channels of a band, which read the same lanes.
  static bool sameDesigns(const RowCall& a, const RowCall& b) noexcept {
    if (a.part != Part::Glides || b.part != Part::Glides || a.key.key != b.key.key || a.key.count != b.key.count) return false;
    for (uint32_t i = 0; i < 3; ++i)
      if (!same(a.was[i], b.was[i]) || !same(a.slope[i], b.slope[i])) return false;
    return same(a.call.st->sampleRate[0], b.call.st->sampleRate[0]);
  }

  // The calls of `at` (in the order of their slots, a slot's channels next to each other), each Still or Glides, over the row r, whose
  // slots, x and taps are set.
  static void runRow(svfglide::Row& r, const RowPlace* at, uint32_t n, uint32_t frames) noexcept {
    using Ly = Layout<1>;
    const uint32_t vecs = r.vecs();
    for (uint32_t v = 0; v < vecs; ++v) {
      _mm256_store_ps(r.ic1[v], _mm256_setzero_ps());
      _mm256_store_ps(r.ic2[v], _mm256_setzero_ps());
      for (uint32_t f = 0; f < 6; ++f) _mm256_store_ps(r.c[0][v][f], _mm256_setzero_ps());
    }
    bool moves = false;
    uint32_t chunk = svfglide::kChunk;
    for (uint32_t i = 0; i < n; ++i) {
      const RowCall& c = *at[i].call;
      const LaneKey& k = c.key;
      SvfState& st = *c.call.st;
      if (st.precision[0] != 0) switchPrecision<1>(st, k.count, false);
      st.precision[0] = 0;
      const uint32_t apart = uniformMode(k.mode) ? 0u : 1u;  // (CP.1: a uniform cascade keeps section 0's)
      bool kept = true;                                      // the state holds the coefficients of the frame before
      if (c.part == Part::Still) {
        settle<1>(st, 0, k, {{c.call.in[1][0], c.call.in[2][0], k.gainMode ? c.call.in[3][0] : 1.0f}}, frames, apart != 0 ? k.count : 1u);
      } else {
        moves = true, chunk = std::min(chunk, c.chunk);
        if (st.key[0] != k.key) {
          takeKey<1>(st, 0, k);
          kept = false;
        } else {  // (at exactly 0 dB an exact design is the identity, which has no poles to go on from)
          kept = st.primed[0] == kGliding || (st.primed[0] != 0 && st.exact[0] != 0 && st.rem[0] == 0 && !(k.gainMode && st.gain[0] == 1.0f));
        }
      }
      for (uint32_t s = 0; s < k.count; ++s) {
        const uint32_t slot = at[i].slot + s;
        alignas(32) float d[6][8];
        if (!kept) {
          const __m256 v[3] = {_mm256_set1_ps(c.was[0]), _mm256_set1_ps(c.was[1]), _mm256_set1_ps(c.was[2])};
          __m256 e[6];
          designPoints(st, k, s, v, e);
          for (uint32_t f = 0; f < 6; ++f) _mm256_store_ps(d[f], e[f]);
        }
        for (uint32_t ch = at[i].channel; ch < (at[i].mono ? 2u : at[i].channel + 1); ++ch) {
          for (uint32_t f = 0; f < 6; ++f) r.first(slot, ch, f) = kept ? *Ly::at(st, s * apart, kD1 + f, 0) : d[f][0];
          r.ic1[slot / 4][2 * (slot % 4) + ch] = *Ly::at(st, s, kIc1, 0);
          r.ic2[slot / 4][2 * (slot % 4) + ch] = *Ly::at(st, s, kIc2, 0);
        }
      }
      if (c.part == Part::Glides) remember<S1>(c.call, frames, k.gainMode);  // (before a call writes where another's inputs were)
    }
    if (!moves) {
      svfglide::run(r, svfglide::Grid(frames, r.slots), 0, false);
    } else {
      __m256 p[svfglide::kVecs][4][2][6];
      for (uint32_t v = 0; v < vecs; ++v)
        for (auto& s : p[v])
          for (auto& ch : s)
            for (__m256& f : ch) f = _mm256_setzero_ps();
      for (uint32_t t0 = 0; t0 < frames; t0 += chunk) {
        const svfglide::Grid g(std::min(chunk, frames - t0), r.slots);
        for (uint32_t i = 0; i < n; ++i) {
          const RowCall& c = *at[i].call;
          const uint32_t ch = at[i].channel;
          if (c.part == Part::Still && t0 != 0) continue;
          const bool twin = ch == 1 && sameDesigns(*at[i - 1].call, c);
          for (uint32_t s = 0; s < c.key.count; ++s) {
            const uint32_t slot = at[i].slot + s;
            __m256(&to)[2][6] = p[slot / 4][slot % 4];
            if (c.part == Part::Still) {
              for (uint32_t f = 0; f < 6; ++f) to[ch][f] = _mm256_set1_ps(r.first(slot, ch, f));
            } else if (twin) {
              for (uint32_t f = 0; f < 6; ++f) to[1][f] = to[0][f];
            } else {
              __m256 v[3];
              const __m256 frame = _mm256_cvtepi32_ps(_mm256_add_epi32(g.framesOf(slot), _mm256_set1_epi32(static_cast<int>(t0) + 1)));
              for (uint32_t in = 0; in < 3; ++in) v[in] = _mm256_fmadd_ps(_mm256_set1_ps(c.slope[in]), frame, _mm256_set1_ps(c.was[in]));
              designPoints(*c.call.st, c.key, s, v, to[ch]);
            }
            if (at[i].mono)
              for (uint32_t f = 0; f < 6; ++f) to[1][f] = to[0][f];
          }
        }
        if (t0 != 0)
          for (uint32_t v = 0; v < vecs; ++v)
            for (uint32_t f = 0; f < 6; ++f) _mm256_store_ps(r.c[0][v][f], _mm256_load_ps(r.c[svfglide::kPoints][v][f]));
        for (uint32_t v = 0; v < vecs; ++v) r.put(v, p[v]);
        svfglide::run(r, g, t0, true);
      }
    }
    // What the calls leave: their states (guarded), and of those that glided the coefficients they ended on.
    const __m256 sign = _mm256_set1_ps(-0.0f), lim = _mm256_set1_ps(1e30f);
    for (uint32_t v = 0; v < vecs; ++v)
      for (float* const w : {r.ic1[v], r.ic2[v]}) {
        const __m256 x = _mm256_load_ps(w);
        _mm256_store_ps(w, _mm256_and_ps(x, _mm256_cmp_ps(_mm256_andnot_ps(sign, x), lim, _CMP_LE_OQ)));
      }
    for (uint32_t i = 0; i < n; ++i) {
      const RowCall& c = *at[i].call;
      SvfState& st = *c.call.st;
      const bool uniform = uniformMode(c.key.mode);
      for (uint32_t s = 0; s < c.key.count; ++s) {
        const uint32_t slot = at[i].slot + s, lane = 2 * (slot % 4) + at[i].channel;
        *Ly::at(st, s, kIc1, 0) = r.ic1[slot / 4][lane];
        *Ly::at(st, s, kIc2, 0) = r.ic2[slot / 4][lane];
        if (c.part == Part::Glides && !(uniform && s != 0))
          for (uint32_t f = 0; f < 6; ++f) *Ly::at(st, s, kD1 + f, 0) = r.c[svfglide::kPoints][slot / 4][f][lane];
      }
      if (c.part == Part::Glides) st.primed[0] = kGliding;
    }
  }
  // A call that glides, by itself.
  static void glideAlone(const RowCall& c, uint32_t frames) noexcept {
    svfglide::Row r;
    r.slots = c.key.count;
    r.x[0] = r.x[1] = c.call.in[0];
    r.taps[0] = {c.call.out, 2 * (r.slots - 1)};
    r.numTaps = 1;
    const RowPlace at{&c, 0, 0, true};
    runRow(r, &at, 1, frames);
  }

  // Whether `moving` ran the call (it does unless the lanes' keys differ or the mode is a shelf).
  template <class S, uint32_t SM>
  static bool ranMoving(SvfState& st, const KernelArgs& a, const LaneKey* keys, uint32_t active) noexcept {
    for (uint32_t l = 1; l < S::kW; ++l)
      if (keys[l].key != keys[0].key) return false;
    const LaneKey& k = keys[0];
    if (k.mode == SvfMode::LowShelf || k.mode == SvfMode::HighShelf) return false;
    constexpr uint32_t L = S::kW;
    if constexpr (L == 1) {  // VS.40
      RowCall r;
      r.call = movingCall(a, 1, SM);
      r.key = k;
      r.part = Part::Glides;
      if (!splBit(SM, 0) && glides(a, r)) {
        glideAlone(r, a.frames);
        return true;
      }
    }
    for (uint32_t l = 0; l < L; ++l)
      if (st.key[l] != k.key) takeKey<L>(st, l, k);
    switch (k.mode) {
      case SvfMode::Lowpass: runMoving<S, SvfMode::Lowpass>(st, a, k, active, SM); return true;
      case SvfMode::Highpass: runMoving<S, SvfMode::Highpass>(st, a, k, active, SM); return true;
      case SvfMode::Bandpass: runMoving<S, SvfMode::Bandpass>(st, a, k, active, SM); return true;
      case SvfMode::Notch: runMoving<S, SvfMode::Notch>(st, a, k, active, SM); return true;
      case SvfMode::Bell: runMoving<S, SvfMode::Bell>(st, a, k, active, SM); return true;
      case SvfMode::Allpass: runMoving<S, SvfMode::Allpass>(st, a, k, active, SM); return true;
      case SvfMode::LowShelf:
      case SvfMode::HighShelf: break;
    }
    return false;
  }

  // Two calls of a voice group in one slice, a before b: a stereo filter's channels. With the same modes, Q and gain and a
  // moving cutoff that is the same for both, one design per lane and frame serves them. True: both ran, with their
  // kernels' results (exactly, or b at a's cutoff where they differ by a rounding: sameCutoffs); false: nothing was done
  // (other inputs, at rest, a lane that takes a new key, a shelf, a double cascade). b's output may be a buffer a reads.
  static bool twin(const KernelArgs& a, const KernelArgs& b) noexcept {  // RT-safe
    constexpr uint32_t kControl = 0x0Eu, kInputs = 0x7Eu;
    const uint32_t spl = a.splMask & kInputs;
    if (a.frames < 2 || a.frames != b.frames || spl != (b.splMask & kInputs) || (spl & kControl) == kControl) return false;
    SvfState &sa = *static_cast<SvfState*>(a.state), &sb = *static_cast<SvfState*>(b.state);
    if (sa.lanes[0] != 8 || sb.lanes[0] != 8 || sa.sections[0] != sb.sections[0] || sa.sampleRate[0] != sb.sampleRate[0]) return false;
    if (((a.laneMask ^ b.laneMask) & 0xFFu) != 0) return false;
    const auto word = [](const void* p) { return _mm256_loadu_si256(static_cast<const __m256i*>(p)); };
    const auto none = [](__m256i x) { return _mm256_testz_si256(x, x) != 0; };
    for (uint32_t i = 0; i < 7; ++i) {
      if (b.in[i] == a.out[0]) return false;
      if (i >= 2 && a.in[i] != b.in[i] && (!splBit(spl, i) || !none(_mm256_xor_si256(word(a.in[i]), word(b.in[i]))))) return false;
    }
    // Two cutoffs that differ in the first and in the last frame will hardly meet between them.
    const auto apart = [&](size_t t) { return !sameCutoffs(_mm256_loadu_ps(a.in[1] + t * 8), _mm256_loadu_ps(b.in[1] + t * 8)); };
    if (a.in[1] != b.in[1] && apart(0) && (splBit(spl, 1) || apart(a.frames - 1))) return false;
    const uint32_t cap = sa.sections[0] < 1 ? 1u : sa.sections[0] > kSvfStateSections ? kSvfStateSections : sa.sections[0];
    const LaneKey k = laneKey(a.in[4][0], a.in[5][0], a.in[6][0], cap);
    if (k.mode == SvfMode::LowShelf || k.mode == SvfMode::HighShelf || (k.count >= kDoubleFrom && k.mode != SvfMode::Allpass)) return false;
    __m256i other = _mm256_or_si256(word(sa.precision), word(sb.precision));
    for (uint32_t i = 4; i < 7; ++i)
      other = _mm256_or_si256(other, _mm256_xor_si256(word(a.in[i]), _mm256_castps_si256(_mm256_broadcast_ss(a.in[i]))));
    const __m256i key = _mm256_set1_epi32(static_cast<int>(k.key));
    other = _mm256_or_si256(other, _mm256_or_si256(_mm256_xor_si256(word(sa.key), key), _mm256_xor_si256(word(sb.key), key)));
    if (!none(other)) return false;
    const uint32_t gains = k.gainMode ? 0xFFu : 0u;
    if (atRest<S8>(sa, a, gains, spl) || atRest<S8>(sb, b, gains, spl)) return false;
    const MovingCall ca = movingCall(a, 8, a.splMask), cb = movingCall(b, 8, b.splMask);
    remember<S8>(ca, a.frames, k.gainMode);
    remember<S8>(cb, a.frames, k.gainMode);
    const uint32_t active = a.laneMask & 0xFFu;
    switch (k.mode) {
      case SvfMode::Lowpass: moving<S8, SvfMode::Lowpass, true>(ca, cb, k, active, a.frames); break;
      case SvfMode::Highpass: moving<S8, SvfMode::Highpass, true>(ca, cb, k, active, a.frames); break;
      case SvfMode::Bandpass: moving<S8, SvfMode::Bandpass, true>(ca, cb, k, active, a.frames); break;
      case SvfMode::Notch: moving<S8, SvfMode::Notch, true>(ca, cb, k, active, a.frames); break;
      case SvfMode::Bell: moving<S8, SvfMode::Bell, true>(ca, cb, k, active, a.frames); break;
      case SvfMode::Allpass: moving<S8, SvfMode::Allpass, true>(ca, cb, k, active, a.frames); break;
      case SvfMode::LowShelf:
      case SvfMode::HighShelf: break;
    }
    guard<S8>(sa, k.count);
    guard<S8>(sb, k.count);
    return true;
  }

  // Whether a call's cutoff, q and gain stand still: each what it was in the frame before (a lane that has not run yet:
  // whatever it is) and the same over the call, no lane in a segment. `gains`: the lanes whose mode has a gain.
  template <class S>
  static bool atRest(const SvfState& st, const KernelArgs& a, uint32_t gains, uint32_t splMask) noexcept {
    constexpr uint32_t L = S::kW;
    if constexpr (L == 1) {
      if (st.rem[0] != 0) return false;
      if (st.primed[0] != 0 && !(same(a.in[1][0], st.prev[0][0]) && same(a.in[2][0], st.prev[1][0]) &&
                                 same(gains != 0 ? a.in[3][0] : 1.0f, st.prev[2][0])))
        return false;
    } else {
      const auto word = [](const void* p) { return _mm256_loadu_si256(static_cast<const __m256i*>(p)); };
      const __m256i bit = _mm256_setr_epi32(1, 2, 4, 8, 16, 32, 64, 128);
      const __m256i hasGain = _mm256_cmpeq_epi32(_mm256_and_si256(_mm256_set1_epi32(static_cast<int>(gains)), bit), bit);
      const __m256i gain = _mm256_blendv_epi8(_mm256_castps_si256(_mm256_set1_ps(1.0f)), word(a.in[3]), hasGain);
      __m256i moved = _mm256_or_si256(_mm256_or_si256(_mm256_xor_si256(word(a.in[1]), word(st.prev[0])), _mm256_xor_si256(word(a.in[2]), word(st.prev[1]))),
                                      _mm256_xor_si256(gain, word(st.prev[2])));
      moved = _mm256_andnot_si256(_mm256_cmpeq_epi32(word(st.primed), _mm256_setzero_si256()), moved);
      moved = _mm256_or_si256(moved, word(st.rem));
      if (_mm256_testz_si256(moved, moved) == 0) return false;
    }
    const auto constant = [&](const float* p) {
      const __m256i first = L == 1 ? _mm256_castps_si256(_mm256_broadcast_ss(p)) : _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
      const size_t n = static_cast<size_t>(a.frames) * L;
      size_t i = 0;
      while (i + 8 <= n) {
        __m256i d = _mm256_setzero_si256();
        for (const size_t end = std::min(i + 64, n); i + 8 <= end; i += 8)
          d = _mm256_or_si256(d, _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(p + i)), first));
        if (_mm256_testz_si256(d, d) == 0) return false;
      }
      for (; i < n; ++i)
        if (!same(p[i], p[0])) return false;  // (1 lane)
      return true;
    };
    return (splBit(splMask, 1) || constant(a.in[1])) && (splBit(splMask, 2) || constant(a.in[2])) &&
           (gains == 0 || splBit(splMask, 3) || constant(a.in[3]));
  }

  // AQ.5, the per-frame pair (atoms.h "KernelFramePair") of a filter in a feedback loop, called for one frame at a time:
  // `run` works out keys, precision and history lane by lane (~130 ns for 8 lanes) around a few ns of filter. `prepare`
  // leaves in the state what a block's frames share (SvfState::call: every lane has one key and the cascade runs in
  // float; else 0 and each frame is run's); `frame` then does what `run` would for a filter at rest on its exact design,
  // or for one whose inputs move (`movingFrame`), and leaves any other frame (a design, a shelf that moves, a lane that
  // was reset) to it.
  template <class S>
  static void prepare(const KernelArgs& a) noexcept {  // RT-safe
    SvfState& st = *static_cast<SvfState*>(a.state);
    const uint32_t cap = st.sections[0] < 1 ? 1u : st.sections[0] > kSvfStateSections ? kSvfStateSections : st.sections[0];
    const LaneKey k = laneKey(a.in[4][0], a.in[5][0], a.in[6][0], cap);
    bool one = k.count < kDoubleFrom || k.mode == SvfMode::Allpass;
    for (uint32_t i = 4; i < 7; ++i)
      for (uint32_t l = 1; l < S::kW; ++l) one = one && same(a.in[i][l], a.in[i][0]);
    const uint32_t w = one ? k.key | k.count << 16 : 0u;
    for (uint32_t& c : st.call) c = w;
  }
  template <class S, uint32_t SM>
  static void frame(const KernelArgs& a) noexcept {  // RT-safe
    constexpr uint32_t L = S::kW;
    constexpr bool kAllSpl = splBit(SM, 1) && splBit(SM, 2) && splBit(SM, 3);
    using F = typename S::F;
    SvfState& st = *static_cast<SvfState*>(a.state);
    const uint32_t w = st.call[0];
    if (w == 0 || a.frames != 1) return run<S, SM>(a);
    LaneKey k;
    k.key = w & 0xFFFFu;
    k.count = w >> 16;
    k.mode = static_cast<SvfMode>((k.key >> 1) & 7u);
    k.prewarp = static_cast<SvfPrewarp>((k.key >> 4) & 1u);
    k.stages = k.key >> 8;
    const bool shelf = k.mode == SvfMode::LowShelf || k.mode == SvfMode::HighShelf;
    k.gainMode = shelf || k.mode == SvfMode::Bell;
    const F v[3] = {S::load(a.in[1]), S::load(a.in[2]), k.gainMode ? S::load(a.in[3]) : S::set(1.0f)};
    // Over the lanes: each on key k with float states; its inputs those of the last frame and no segment open; on the
    // exact design of its inputs.
    bool known, held, designed;
    if constexpr (L == 1) {
      const Inputs in{{_mm_cvtss_f32(v[0]), _mm_cvtss_f32(v[1]), _mm_cvtss_f32(v[2])}};
      known = st.key[0] == k.key && st.precision[0] == 0;
      held = st.rem[0] == 0 && same(in.v[0], st.prev[0][0]) && same(in.v[1], st.prev[1][0]) && same(in.v[2], st.prev[2][0]);
      designed = st.rem[0] == 0 && st.exact[0] != 0 && sameInputs(st, 0, in);
    } else {
      const auto word = [](const auto* p) { return _mm256_load_si256(reinterpret_cast<const __m256i*>(p)); };
      const auto differs = [&](uint32_t i, const float* p) { return _mm256_xor_si256(_mm256_castps_si256(v[i]), word(p)); };
      const auto none = [](__m256i x) { return _mm256_testz_si256(x, x) != 0; };
      const auto either = [](__m256i x, __m256i y) { return _mm256_or_si256(x, y); };
      const __m256i rem = word(st.rem);
      known = none(either(_mm256_xor_si256(word(st.key), _mm256_set1_epi32(static_cast<int>(k.key))), word(st.precision)));
      held = none(either(either(rem, differs(0, st.prev[0])), either(differs(1, st.prev[1]), differs(2, st.prev[2]))));
      designed = none(either(either(rem, _mm256_cmpeq_epi32(word(st.exact), _mm256_setzero_si256())),
                             either(differs(0, st.cutoff), either(differs(1, st.q), differs(2, st.gain)))));
    }
    if (known && designed && (kAllSpl || held)) {
      for (uint32_t i = 0; i < 3; ++i) {
        S::store(st.prev2[i], S::load(st.prev[i]));
        S::store(st.prev[i], v[i]);
      }
      const bool uniform = uniformMode(k.mode);
      Coefs<S> c = loadCoefs<S, L>(st, 0);
      F y = sectionFrame<S>(st, 0, S::load(a.in[0]), c);
      for (uint32_t s = 1; s < k.count; ++s) {
        if (!uniform) c = loadCoefs<S, L>(st, s);
        y = sectionFrame<S>(st, s, y, c);
      }
      S::store(a.out[0], y);
      return;
    }
    if constexpr (!kAllSpl) {
      if (known && !held && !shelf) {
        const uint32_t active = L == 1 ? 1u : a.laneMask & 0xFFu;
        switch (k.mode) {
          case SvfMode::Lowpass: return movingFrame<S, SvfMode::Lowpass>(st, a, k, active);
          case SvfMode::Highpass: return movingFrame<S, SvfMode::Highpass>(st, a, k, active);
          case SvfMode::Bandpass: return movingFrame<S, SvfMode::Bandpass>(st, a, k, active);
          case SvfMode::Notch: return movingFrame<S, SvfMode::Notch>(st, a, k, active);
          case SvfMode::Bell: return movingFrame<S, SvfMode::Bell>(st, a, k, active);
          case SvfMode::Allpass: return movingFrame<S, SvfMode::Allpass>(st, a, k, active);
          case SvfMode::LowShelf:
          case SvfMode::HighShelf: break;
        }
      }
    }
    run<S, SM>(a);
  }

  template <class S, uint32_t SM>
  static void run(const KernelArgs& a) noexcept {  // RT-safe
    if constexpr (S::kW == 1) {  // VS.40
      if (a.frames == 0) return;
      const SvfState& st = *static_cast<const SvfState*>(a.state);
      const uint32_t cap = st.sections[0] < 1 ? 1u : st.sections[0] > kSvfStateSections ? kSvfStateSections : st.sections[0];
      const LaneKey k = laneKey(a.in[4][0], a.in[5][0], a.in[6][0], cap);
      const Rest r = restOf(a, k, SM);
      if (r == Rest::Yes) {
        restState(movingCall(a, 1, SM), k, a.frames);
        const float* const x = a.in[0];
        if (splBit(SM, 0)) std::fill_n(a.out[0], a.frames, x[0]);
        else if (x != a.out[0]) std::memcpy(a.out[0], x, static_cast<size_t>(a.frames) * sizeof(float));
        return;
      }
      if (r == Rest::Fades) return crossfade(a, k, &filter<S, SM>, SM);
    }
    filter<S, SM>(a);
  }

  template <class S, uint32_t SM>
  static void filter(const KernelArgs& a) noexcept {  // RT-safe
    constexpr uint32_t L = S::kW;
    constexpr bool kXSpl = splBit(SM, 0);
    constexpr bool kCSpl = splBit(SM, 1), kQSpl = splBit(SM, 2), kGSpl = splBit(SM, 3);
    constexpr bool kAllSpl = kCSpl && kQSpl && kGSpl;
    using D = std::conditional_t<L == 1, D1, D4>;
    constexpr uint32_t kHalves = L == 1 ? 1 : 2;
    if (a.frames == 0) return;
    SvfState& st = *static_cast<SvfState*>(a.state);
    const uint32_t cap = st.sections[0] < 1 ? 1u : st.sections[0] > kSvfStateSections ? kSvfStateSections : st.sections[0];
    LaneKey keys[L];
    uint32_t n = 1, precision = 0;
    for (uint32_t l = 0; l < L; ++l) {
      keys[l] = laneKey(a.in[4][l], a.in[5][l], a.in[6][l], cap);
      n = keys[l].count > n ? keys[l].count : n;
      precision |= st.precision[l];  // a lane reset to the initial state holds zeros: valid in either precision
    }
    // CX.1: a call whose lanes are all allpasses stays in float at any depth (header "Precision").
    bool uniform = true, allpass = true;
    for (uint32_t l = 0; l < L; ++l) {
      uniform = uniform && uniformMode(keys[l].mode);
      allpass = allpass && keys[l].mode == SvfMode::Allpass;
    }
    const bool dbl = n >= kDoubleFrom && !allpass;
    if ((dbl ? 1u : 0u) != precision) switchPrecision<L>(st, n, dbl);
    for (uint32_t l = 0; l < L; ++l) st.precision[l] = dbl ? 1u : 0u;
    // Sections past a lane's count are the identity once that lane's key is designed; a lane whose key is new gets
    // them written by its design below, before any section runs.
    const float* x = a.in[0];
    float* out = a.out[0];
    // CP.1 (KernelInfo::readsLanes): the occupied lanes. A double cascade skips a half (4 lanes) without a voice: its
    // states hold (a lane is reset when a voice takes it), its output is 0.
    const uint32_t active = L == 1 ? 1u : a.laneMask & 0xFFu;
    auto halfOn = [&](uint32_t h) { return L == 1 || ((active >> (h * 4)) & 0xFu) != 0; };
    auto zeroHalf = [&](uint32_t h, uint32_t t0, uint32_t t1) {
      for (uint32_t t = t0; t < t1; ++t) _mm_storeu_ps(out + static_cast<size_t>(t) * L + h * 4, _mm_setzero_ps());
    };
    // CP.1: a call whose lanes all run uniform cascades (bandpass, notch, allpass: every section is section 0) keeps
    // and reads only section 0's coefficients and ramp differences (nc = 1, cs = 0): a deep allpass whose cutoff moves at
    // audio rate writes 6 coefficients a design instead of 6 per section, and converts them once per frame. A call with
    // any other lane keeps every section (nc = n), so a uniform lane designed in a uniform call first gets its section 0
    // copied into its other sections (the same values: idempotent; only a group whose lanes differ in mode does it).
    const uint32_t nc = uniform ? 1u : n, cs = uniform ? 0u : 1u;
    if (!uniform) {
      using Ly = Layout<L>;
      for (uint32_t l = 0; l < L; ++l) {
        const uint32_t k = st.key[l];
        if (k == 0 || !uniformMode(static_cast<SvfMode>((k >> 1) & 7u))) continue;
        for (uint32_t s = 1; s < st.count[l] && s < cap; ++s)
          for (uint32_t f = kD1; f < kFieldEnd; ++f) *Ly::at(st, s, f, l) = *Ly::at(st, 0, f, l);
      }
    }
    // A Blk call whose inputs are constant over it and equal to the frame before, no lane in a segment: param rate
    // (exactly what the frame loop would do, without it).
    bool param = kAllSpl;
    if constexpr (!kAllSpl) {
      uint32_t gains = 0;
      for (uint32_t l = 0; l < L; ++l) gains |= keys[l].gainMode ? 1u << l : 0u;
      param = atRest<S>(st, a, gains, SM);
    }
    if (param) {
      for (uint32_t l = 0; l < L; ++l)
        settle<L>(st, l, keys[l], inputsAt<kCSpl, kQSpl, kGSpl>(a, keys[l], 0, l), a.frames, nc);
      if (!dbl) {
        cascade<S, kXSpl>(st, n, x, out, a.frames, cs);
      } else {
        for (uint32_t h = 0; h < kHalves; ++h) {
          if (halfOn(h)) cascadeD<D, L, kXSpl>(st, n, h * D::kW, x, out, a.frames, cs);
          else zeroHalf(h, 0, a.frames);
        }
      }
    } else if constexpr (!kAllSpl) {
      if (!dbl && ranMoving<S, SM>(st, a, keys, active)) return;
      using Ly = Layout<L>;
      using F = typename S::F;
      CallKeys ck;
      for (uint32_t l = 0; l < 8; ++l) {
        ck.key[l] = keys[l < L ? l : 0].key;
        ck.gainMode[l] = keys[l < L ? l : 0].gainMode ? 0xFFFFFFFFu : 0u;
      }
      for (uint32_t t = 0; t < a.frames; ++t) {
        const size_t o = static_cast<size_t>(t) * L;
        frameCoefs<S, kCSpl, kQSpl, kGSpl>(st, a, keys, ck, o, active, nc);
        const float* xt = x + (kXSpl ? 0 : o);
        if (dbl) {
          for (uint32_t h = 0; h < kHalves; ++h) {
            if (halfOn(h)) frameD<D, L>(st, n, h * D::kW, xt, out + o, cs);
            else zeroHalf(h, t, t + 1);
          }
          continue;
        }
        F v = S::load(xt);
        auto sections = [&](auto coefsOf) {
          for (uint32_t s = 0; s < n; ++s) {
            F ic1 = S::load(Ly::at(st, s, kIc1, 0)), ic2 = S::load(Ly::at(st, s, kIc2, 0));
            v = step<S>(v, ic1, ic2, coefsOf(s));
            S::store(Ly::at(st, s, kIc1, 0), ic1);
            S::store(Ly::at(st, s, kIc2, 0), ic2);
          }
        };
        if (uniform) {
          const Coefs<S> c0 = loadCoefs<S, L>(st, 0);
          sections([&](uint32_t) { return c0; });
        } else {
          sections([&](uint32_t s) { return loadCoefs<S, L>(st, s); });
        }
        S::store(out + o, v);
      }
    }
    if (!dbl) {
      guard<S>(st, n);
    } else {
      for (uint32_t h = 0; h < kHalves; ++h)
        if (halfOn(h)) guardD<D, L>(st, n, h * D::kW);
    }
  }
};

// Every lane's states of every section (in the precision they are in).
template <uint32_t L>
bool stateSmall(SvfState& st, float eps) noexcept {
  using Ly = Layout<L>;
  const uint32_t n = st.sections[0] < kSvfStateSections ? st.sections[0] : kSvfStateSections;
  const bool dbl = st.precision[0] != 0;
  for (uint32_t s = 0; s < n; ++s)
    for (uint32_t l = 0; l < L; ++l)
      for (uint32_t f : {kIc1, kIc2}) {
        double v;
        if (dbl) {
          uint32_t w0, w1;
          std::memcpy(&w0, Ly::at(st, s, f, l), 4);
          std::memcpy(&w1, Ly::at(st, s, f + 1, l), 4);
          v = std::bit_cast<double>(static_cast<uint64_t>(w1) << 32 | w0);
        } else {
          v = *Ly::at(st, s, f, l);
        }
        if (!(std::fabs(v) <= eps)) return false;
      }
  return true;
}
template <uint32_t L>
bool stateFlush(SvfState& st) noexcept {
  using Ly = Layout<L>;
  const uint32_t n = st.sections[0] < kSvfStateSections ? st.sections[0] : kSvfStateSections;
  uint32_t any = 0;
  for (uint32_t s = 0; s < n; ++s)
    for (uint32_t f : {kIc1, kIc1Hi, kIc2, kIc2Hi})
      for (uint32_t l = 0; l < L; ++l) {
        float* p = Ly::at(st, s, f, l);
        any |= std::bit_cast<uint32_t>(*p);
        *p = 0.0f;
      }
  return any != 0;
}

// ---- SW.2 (SW-B-04): consecutive param-rate calls in one frame loop (atoms.h svfChain) ------------------------------
// A unit: one call, or two independent neighbours as lanes 0 and 1 of an SSE vector (lane 1 of a single call is zero
// input, zero coefficients and zero states: it stays zero). step<S1> is element-wise, so each lane computes what the
// call's own kernel computes.
struct ChainUnit {
  const float* x[2];
  uint32_t xs[2];  // floats per frame of x: 1 (Blk) or 0 (Spl)
  float* out[2];
  SvfState* st[2];
  bool pair;
};

// The units skewed: in iteration T unit k runs frame T − k, so a unit reads what the unit before it wrote one iteration
// earlier and the units of an iteration are independent (their recursions and forward paths overlap). Every access is
// to its own frame (x, out: Blk at frame t, or a Spl pattern no unit writes), and a frame is still visited by the
// units in their order, so this computes what the calls in order compute.
template <uint32_t U>
void chainLoop(const ChainUnit* units, uint32_t frames) noexcept {
  using Ly = Layout<1>;
  __m128 ic1[U], ic2[U];
  Coefs<S1> c[U];
  const float* xa[U];
  const float* xb[U];
  float* oa[U];
  float* ob[U];
  uint32_t sa[U], sb[U];
  bool pair[U];
  for (uint32_t k = 0; k < U; ++k) {
    const ChainUnit& u = units[k];
    auto ld = [&](uint32_t f) noexcept {
      return _mm_setr_ps(*Ly::at(*u.st[0], 0, f, 0), u.pair ? *Ly::at(*u.st[1], 0, f, 0) : 0.0f, 0.0f, 0.0f);
    };
    ic1[k] = ld(kIc1);
    ic2[k] = ld(kIc2);
    c[k] = {ld(kD1), ld(kB1), ld(kB2), ld(kM0), ld(kH1), ld(kH2)};
    pair[k] = u.pair;
    xa[k] = u.x[0], sa[k] = u.xs[0], oa[k] = u.out[0];
    xb[k] = u.pair ? u.x[1] : u.x[0], sb[k] = u.pair ? u.xs[1] : 0u, ob[k] = u.pair ? u.out[1] : u.out[0];
  }
#define PQ_CHAIN_UNIT(k, t)                                                                                             {                                                                                                                       __m128 x = _mm_load_ss(xa[k] + static_cast<size_t>(t) * sa[k]);                                                      if (pair[k]) x = _mm_unpacklo_ps(x, _mm_load_ss(xb[k] + static_cast<size_t>(t) * sb[k]));                             const __m128 y = step<S1>(x, ic1[k], ic2[k], c[k]);                                                                   _mm_store_ss(oa[k] + (t), y);                                                                                         if (pair[k]) _mm_store_ss(ob[k] + (t), _mm_movehdup_ps(y));                                                         }
  // T: the iteration; unit k runs frame T − k when that is in [0, frames).
  const uint32_t last = frames + U - 1;
  uint32_t T = 0;
  for (; T < last && (T < U - 1 || T >= frames); ++T)
    for (uint32_t k = 0; k < U; ++k)
      if (T >= k && T - k < frames) PQ_CHAIN_UNIT(k, T - k)
  for (; T < frames; ++T)  // every unit in range (T ≥ U − 1)
    for (uint32_t k = 0; k < U; ++k) PQ_CHAIN_UNIT(k, T - k)
  for (; T < last; ++T)
    for (uint32_t k = 0; k < U; ++k)
      if (T >= k && T - k < frames) PQ_CHAIN_UNIT(k, T - k)
#undef PQ_CHAIN_UNIT
  for (uint32_t k = 0; k < U; ++k) {
    const ChainUnit& u = units[k];
    _mm_store_ss(Ly::at(*u.st[0], 0, kIc1, 0), ic1[k]);
    _mm_store_ss(Ly::at(*u.st[0], 0, kIc2, 0), ic2[k]);
    if (u.pair) {
      _mm_store_ss(Ly::at(*u.st[1], 0, kIc1, 0), _mm_movehdup_ps(ic1[k]));
      _mm_store_ss(Ly::at(*u.st[1], 0, kIc2, 0), _mm_movehdup_ps(ic2[k]));
    }
  }
}

// The common case (a stereo EQ): every unit a pair reading Blk x, no branch in the frame loop (a unit's x written by
// the unit before it was written an iteration earlier, so the load does not wait on it). The units are a recursive
// struct of named members, not arrays indexed in a loop, so that MSVC keeps each state in a register (it neither
// unrolls the unit loop fully nor promotes the arrays).
template <uint32_t K, uint32_t U>
struct PairUnits {
  __m128 ic1, ic2;
  Coefs<S1> c;
  const float *xa, *xb;
  float *oa, *ob;
  PairUnits<K + 1, U> next;

  __forceinline void load(const ChainUnit* units) noexcept {
    using Ly = Layout<1>;
    const ChainUnit& u = units[K];
    auto ld = [&](uint32_t f) noexcept {
      return _mm_setr_ps(*Ly::at(*u.st[0], 0, f, 0), *Ly::at(*u.st[1], 0, f, 0), 0.0f, 0.0f);
    };
    ic1 = ld(kIc1);
    ic2 = ld(kIc2);
    c = {ld(kD1), ld(kB1), ld(kB2), ld(kM0), ld(kH1), ld(kH2)};
    xa = u.x[0] + (U - 1 - K), xb = u.x[1] + (U - 1 - K);  // (rebased: at offset j of iteration T unit K runs frame T − K)
    oa = u.out[0] + (U - 1 - K), ob = u.out[1] + (U - 1 - K);
    next.load(units);
  }
  __forceinline void store(const ChainUnit* units) const noexcept {
    using Ly = Layout<1>;
    const ChainUnit& u = units[K];
    _mm_store_ss(Ly::at(*u.st[0], 0, kIc1, 0), ic1);
    _mm_store_ss(Ly::at(*u.st[0], 0, kIc2, 0), ic2);
    _mm_store_ss(Ly::at(*u.st[1], 0, kIc1, 0), _mm_movehdup_ps(ic1));
    _mm_store_ss(Ly::at(*u.st[1], 0, kIc2, 0), _mm_movehdup_ps(ic2));
    next.store(units);
  }
  __forceinline void one(ptrdiff_t j) noexcept {
    const __m128 x = _mm_unpacklo_ps(_mm_load_ss(xa + j), _mm_load_ss(xb + j));
    const __m128 y = step<S1>(x, ic1, ic2, c);
    _mm_store_ss(oa + j, y);
    _mm_store_ss(ob + j, _mm_movehdup_ps(y));
  }
  // Iteration T (offset j = T − (U − 1)): every unit, or (`edge`) those whose frame T − K is in [0, frames).
  template <bool kEdge>
  __forceinline void iter(uint32_t T, uint32_t frames) noexcept {
    const ptrdiff_t j = static_cast<ptrdiff_t>(T) - static_cast<ptrdiff_t>(U - 1);
    if constexpr (kEdge) {
      if (T >= K && T - K < frames) one(j);
    } else {
      one(j);
    }
    next.template iter<kEdge>(T, frames);
  }
};
template <uint32_t U>
struct PairUnits<U, U> {
  __forceinline void load(const ChainUnit*) noexcept {}
  __forceinline void store(const ChainUnit*) const noexcept {}
  template <bool kEdge>
  __forceinline void iter(uint32_t, uint32_t) noexcept {}
};

// PX.6: the same for a chain of single units reading Blk x (a mono EQ: each band reads the one before, so no two calls
// pair): lane 0 only. The generic chainLoop keeps its per-unit arrays in memory and branches on `pair` per unit and
// frame (its share of the session was 4× the pairs' per section).
template <uint32_t K, uint32_t U>
struct SingleUnits {
  __m128 ic1, ic2;
  Coefs<S1> c;
  const float* x;
  float* o;
  SingleUnits<K + 1, U> next;

  __forceinline void load(const ChainUnit* units) noexcept {
    using Ly = Layout<1>;
    const ChainUnit& u = units[K];
    auto ld = [&](uint32_t f) noexcept { return _mm_load_ss(Ly::at(*u.st[0], 0, f, 0)); };
    ic1 = ld(kIc1);
    ic2 = ld(kIc2);
    c = {ld(kD1), ld(kB1), ld(kB2), ld(kM0), ld(kH1), ld(kH2)};
    x = u.x[0] + (U - 1 - K);
    o = u.out[0] + (U - 1 - K);
    next.load(units);
  }
  __forceinline void store(const ChainUnit* units) const noexcept {
    using Ly = Layout<1>;
    const ChainUnit& u = units[K];
    _mm_store_ss(Ly::at(*u.st[0], 0, kIc1, 0), ic1);
    _mm_store_ss(Ly::at(*u.st[0], 0, kIc2, 0), ic2);
    next.store(units);
  }
  template <bool kEdge>
  __forceinline void iter(uint32_t T, uint32_t frames) noexcept {
    const ptrdiff_t j = static_cast<ptrdiff_t>(T) - static_cast<ptrdiff_t>(U - 1);
    if constexpr (kEdge) {
      if (T >= K && T - K < frames) _mm_store_ss(o + j, step<S1>(_mm_load_ss(x + j), ic1, ic2, c));
    } else {
      _mm_store_ss(o + j, step<S1>(_mm_load_ss(x + j), ic1, ic2, c));
    }
    next.template iter<kEdge>(T, frames);
  }
};
template <uint32_t U>
struct SingleUnits<U, U> {
  __forceinline void load(const ChainUnit*) noexcept {}
  __forceinline void store(const ChainUnit*) const noexcept {}
  template <bool kEdge>
  __forceinline void iter(uint32_t, uint32_t) noexcept {}
};

template <class Units, uint32_t U>
void chainLoopUniform(const ChainUnit* units, uint32_t frames) noexcept {
  Units p;
  p.load(units);
  const uint32_t last = frames + U - 1;
  uint32_t T = 0;
  for (; T < last && (T < U - 1 || T >= frames); ++T) p.template iter<true>(T, frames);
  for (; T < frames; ++T) p.template iter<false>(T, frames);
  for (; T < last; ++T) p.template iter<true>(T, frames);
  p.store(units);
}

template <uint32_t U>
void chainLoopPairs(const ChainUnit* units, uint32_t frames) noexcept {
  chainLoopUniform<PairUnits<0, U>, U>(units, frames);
}
template <uint32_t U>
void chainLoopSingles(const ChainUnit* units, uint32_t frames) noexcept {
  chainLoopUniform<SingleUnits<0, U>, U>(units, frames);
}

using ChainLoopFn = void (*)(const ChainUnit*, uint32_t) noexcept;
constexpr ChainLoopFn kChainLoops[] = {&chainLoop<1>, &chainLoop<2>, &chainLoop<3>, &chainLoop<4>,
                                       &chainLoop<5>, &chainLoop<6>, &chainLoop<7>, &chainLoop<8>};
constexpr ChainLoopFn kChainLoopsPairs[] = {&chainLoopPairs<1>, &chainLoopPairs<2>, &chainLoopPairs<3>, &chainLoopPairs<4>,
                                            &chainLoopPairs<5>, &chainLoopPairs<6>, &chainLoopPairs<7>, &chainLoopPairs<8>};
constexpr ChainLoopFn kChainLoopsSingles[] = {&chainLoopSingles<1>, &chainLoopSingles<2>, &chainLoopSingles<3>,
                                              &chainLoopSingles<4>, &chainLoopSingles<5>, &chainLoopSingles<6>,
                                              &chainLoopSingles<7>, &chainLoopSingles<8>};
constexpr uint32_t kChainUnitsMax = 8;

// Svf::run's param-rate prologue for one float section (1 lane, cutoff / q / gain at rest): precision, the design.
void chainPrologue(const KernelArgs& a, const LaneKey& k) noexcept {
  SvfState& st = *static_cast<SvfState*>(a.state);
  if (st.precision[0] != 0) Svf::switchPrecision<1>(st, 1, false);
  st.precision[0] = 0;
  Svf::settle<1>(st, 0, k, Svf::inputsAt<true, true, true>(a, k, 0, 0), a.frames, kSvfStateSections);  // (one section)
}

}  // namespace

KernelFn findSvfKernel(Atom a, uint32_t lanes, uint32_t specMask) noexcept {
  return a == Atom::Svf ? pick<Svf>(lanes, specMask) : nullptr;
}

namespace {
struct SvfFrame {
  static constexpr uint32_t kSpec = Svf::kSpec;
  template <class S, uint32_t SM>
  static void run(const KernelArgs& a) noexcept {
    Svf::frame<S, SM>(a);
  }
};
}  // namespace

KernelFramePair findSvfFramePair(Atom a, uint32_t lanes, uint32_t specMask) noexcept {  // AQ.5
  if (a != Atom::Svf) return {};
  const KernelFn step = pick<SvfFrame>(lanes, specMask);
  return step == nullptr ? KernelFramePair{} : KernelFramePair{lanes == 1 ? &Svf::prepare<S1> : &Svf::prepare<S8>, step};
}

bool svfTwin(const KernelArgs& a, const KernelArgs& b) noexcept { return Svf::twin(a, b); }  // RT-safe

bool svfStateSmall(const void* state, float eps) noexcept {  // RT-safe
  auto& st = *static_cast<SvfState*>(const_cast<void*>(state));
  return st.lanes[0] == 8 ? stateSmall<8>(st, eps) : stateSmall<1>(st, eps);
}

bool svfStateFlush(void* state) noexcept {  // RT-safe
  auto& st = *static_cast<SvfState*>(state);
  return st.lanes[0] == 8 ? stateFlush<8>(st) : stateFlush<1>(st);
}

}  // namespace pq::dsp::detail

namespace pq::dsp {

namespace {

// The kernel a call would run (findKernel's lookup, for the two atoms a chain holds).
KernelFn chainKernel(bool sink, uint32_t splMask, uint32_t lanes = 1) noexcept {
  const Atom a = sink ? Atom::SignalTap : Atom::Svf;
  const uint32_t spec = splMask & kernelInfo(a).splSpecMask;
  return sink ? detail::findSignalTapKernel(a, lanes, spec) : detail::findSvfKernel(a, lanes, spec);
}

// AQ.5: a voice slice's calls (8 lanes): two svf calls next to each other, but for the taps between them, as one where
// svfTwin takes them (a stereo filter whose cutoff moves); those taps then run after both, so the second call must not
// write what a watched one reads. Every other call runs its kernel, in order.
void voiceChain(const KernelArgs* const* calls, uint32_t n, uint32_t sinks) noexcept {
  const auto sink = [&](uint32_t k) { return ((sinks >> k) & 1u) != 0; };
  const auto run = [&](uint32_t k) { chainKernel(sink(k), calls[k]->splMask, 8)(*calls[k]); };
  const auto reads = [&](uint32_t k, const float* p) {
    const auto* tap = static_cast<const TapRing*>(calls[k]->resource);
    if (tap == nullptr || !tap->wanted()) return false;
    for (uint32_t i = 0; i < kSignalTapChannels; ++i)
      if (calls[k]->in[i] == p) return true;
    return false;
  };
  for (uint32_t k = 0; k < n; ++k) {
    uint32_t next = k + 1;
    while (next < n && sink(next)) ++next;
    bool join = !sink(k) && next < n;
    for (uint32_t s = k + 1; join && s < next; ++s) join = !reads(s, calls[next]->out[0]);
    if (join && detail::svfTwin(*calls[k], *calls[next])) {
      for (++k; k < next; ++k) run(k);
    } else {
      run(k);
    }
  }
}

// What svfChain holds back to run side by side: calls that stand, glide or rest (Svf::Part).
struct ChainRun {
  const KernelArgs* args[kSvfChainMax];
  detail::Svf::RowCall calls[kSvfChainMax];
  uint32_t n = 0;

  bool writes(const float* p) const noexcept {
    for (uint32_t k = 0; k < n; ++k)
      if (args[k]->out[0] == p) return true;
    return false;
  }
};

// Calls that stand (n ≥ 2) in one frame loop: their prologues, the units, the loops, their guards.
void runStill(const ChainRun& r) noexcept {
  using namespace detail;
  ChainUnit units[kSvfChainMax];
  uint32_t u = 0;
  bool pairs = true;
  for (uint32_t k = 0; k < r.n; ++k) {
    const KernelArgs& a = *r.args[k];
    chainPrologue(a, r.calls[k].key);
    const float* x = a.in[0];
    const uint32_t xs = (a.splMask & 1u) != 0 ? 0u : 1u;
    pairs = pairs && xs == 1;
    // The call before, alone in its unit, takes this one as its lane 1 unless this one reads its output.
    if (u != 0 && !units[u - 1].pair && x != units[u - 1].out[0]) {
      ChainUnit& q = units[u - 1];
      q.x[1] = x, q.xs[1] = xs, q.out[1] = a.out[0], q.st[1] = static_cast<SvfState*>(a.state), q.pair = true;
      continue;
    }
    units[u++] = ChainUnit{{x, nullptr}, {xs, 0u}, {a.out[0], nullptr}, {static_cast<SvfState*>(a.state), nullptr}, false};
  }
  bool singles = pairs;  // every x Blk so far
  for (uint32_t i = 0; i < u; ++i) pairs = pairs && units[i].pair, singles = singles && !units[i].pair;
  const uint32_t frames = r.args[0]->frames;
  for (uint32_t u0 = 0; u0 < u; u0 += kChainUnitsMax) {
    const uint32_t m = u - u0 < kChainUnitsMax ? u - u0 : kChainUnitsMax;
    (pairs ? kChainLoopsPairs : singles ? kChainLoopsSingles : kChainLoops)[m - 1](units + u0, frames);
  }
  for (uint32_t k = 0; k < r.n; ++k) Svf::guard<S1>(*static_cast<SvfState*>(r.args[k]->state), 1);
}

// VS.40: the calls of a run in rows (svf_glide.h): the bands of an EQ one after the other, each with its two channels or its one. What a
// band gives goes to the next one inside the row; a buffer gets only what stands in it after the row's last call, and a band that
// rests is no more than another name for its input. A call that does not go on where the one before ended starts a new row.
class ChainRows {
 public:
  explicit ChainRows(uint32_t frames) noexcept : frames_(frames) {}

  void rest(const detail::Svf::RowCall& c) noexcept {
    float* const out = c.call.out;
    Source s = sourceOf(c.call.in[0]);
    // Its input would replace one that is still to be read.
    if (s.from != kOutside ? lateFrom(out) : s.outside != out && (reads(out) || (designs(out) && writes(s.outside)))) {
      flush();
      s = {c.call.in[0], kOutside};
    }
    detail::Svf::restState(c.call, c.key, frames_);
    hold(out, s);
  }
  void filter(const detail::Svf::RowCall& c) noexcept {
    const uint32_t count = c.key.count;
    if (lateFrom(c.call.out)) flush();
    Source s = sourceOf(c.call.in[0]);
    detail::Svf::RowPlace* const last = n_ != 0 ? &at_[n_ - 1] : nullptr;
    const auto from = [&](uint32_t channel, uint32_t slot) {  // whether x is what the row has before `slot`
      return slot == 0 ? s.from == kOutside : s.from == 2 * (slot - 1) + channel;
    };
    if (last != nullptr && last->mono && (last->slot == 0 || pairs_) && last->call->key.count == count && from(1, last->slot)) {
      if (last->slot == 0) row_.x[1] = s.outside, pairs_ = true;
      last->mono = false;
      at_[n_++] = {&c, last->slot, 1, false};
      hold(c.call.out, {nullptr, 2 * (last->slot + count - 1) + 1});
      return;
    }
    if (row_.slots + count > detail::svfglide::kSlots || !from(0, row_.slots) || (last != nullptr && last->mono == pairs_)) {
      flush();
      s = {c.call.in[0], kOutside};
    }
    if (row_.slots == 0) row_.x[0] = row_.x[1] = s.outside, pairs_ = false;
    at_[n_++] = {&c, row_.slots, 0, true};  // (until its other channel comes)
    row_.slots += count;
    hold(c.call.out, {nullptr, 2 * (row_.slots - 1)});
  }
  void flush() noexcept {
    // What a resting band passes on is copied before the row, which may write where it stands; or after it, into a buffer the row's
    // designs are read from (`rest` and `filter` see to it that no copy needs both).
    row_.numTaps = 0;
    const auto copy = [&](const Held& h) { std::memcpy(h.to, h.s.outside, static_cast<size_t>(frames_) * sizeof(float)); };
    for (uint32_t i = 0; i < held_; ++i) {
      const Held& h = hold_[i];
      if (h.s.from != kOutside) row_.taps[row_.numTaps++] = {h.to, h.s.from};
      else if (h.to != h.s.outside && !designs(h.to)) copy(h);
    }
    if (n_ != 0) {
      detail::Svf::runRow(row_, at_, n_, frames_);
      for (uint32_t i = 0; i < held_; ++i)
        if (hold_[i].s.from == kOutside && hold_[i].to != hold_[i].s.outside && designs(hold_[i].to)) copy(hold_[i]);
    }
    n_ = held_ = row_.slots = 0;
    pairs_ = false;
  }

 private:
  static constexpr uint32_t kOutside = ~0u;
  struct Source {  // what a buffer stands for: a block from before the row, or what the row gives at `from` (svfglide::Tap)
    const float* outside;
    uint32_t from;
  };
  struct Held {
    float* to;
    Source s;
  };

  Source sourceOf(const float* x) const noexcept {
    for (uint32_t i = 0; i < held_; ++i)
      if (hold_[i].to == x) return hold_[i].s;
    return {x, kOutside};
  }
  void hold(float* to, Source s) noexcept {  // (what stood there is gone)
    uint32_t i = 0;
    while (i < held_ && hold_[i].to != to) ++i;
    if (i == held_) ++held_;
    hold_[i] = {to, s};
  }
  bool reads(const float* p) const noexcept {
    if (n_ != 0 && (row_.x[0] == p || row_.x[1] == p)) return true;
    for (uint32_t i = 0; i < held_; ++i)
      if (hold_[i].s.from == kOutside && hold_[i].s.outside == p) return true;
    return false;
  }

  // Whether the row's designs are read from p; whether it writes p; whether p is copied only after it.
  bool designs(const float* p) const noexcept {
    for (uint32_t i = 0; i < n_; ++i)
      for (uint32_t in = 1; in < 4; ++in)
        if (at_[i].call->call.in[in] == p) return true;
    return false;
  }
  bool writes(const float* p) const noexcept {
    for (uint32_t i = 0; i < held_; ++i)
      if (hold_[i].to == p && hold_[i].s.from != kOutside) return true;
    return false;
  }
  bool lateFrom(const float* p) const noexcept {
    for (uint32_t i = 0; i < held_; ++i)
      if (hold_[i].s.from == kOutside && hold_[i].s.outside == p && hold_[i].to != p && designs(hold_[i].to)) return true;
    return false;
  }

  uint32_t frames_;
  bool pairs_ = false;  // the row's calls come in pairs (else each band reads the one before: one channel)
  uint32_t n_ = 0, held_ = 0;
  detail::Svf::RowPlace at_[kSvfChainMax];
  Held hold_[kSvfChainMax];
  detail::svfglide::Row row_;
};

// From this many stereo bands on that all stand, a row beats runStill's pairs.
constexpr uint32_t kStillRow = 6;

// The calls of a run, in the way that suits them; the same results as their kernels in order.
void runChain(const ChainRun& r) noexcept {
  using Part = detail::Svf::Part;
  if (r.n == 0) return;
  bool still = true;
  for (uint32_t k = 0; k < r.n; ++k) still = still && r.calls[k].part == Part::Still;
  if (still) {
    if (r.n == 1) return chainKernel(false, r.args[0]->splMask)(*r.args[0]);
    bool row = r.n >= 2 * kStillRow && r.n % 2 == 0 && r.args[1]->in[0] != r.args[0]->out[0];
    for (uint32_t k = 0; row && k < r.n; ++k)
      row = (r.args[k]->splMask & 1u) == 0 && (k < 2 || r.args[k]->in[0] == r.args[k - 2]->out[0]);
    if (!row) return runStill(r);
  }
  ChainRows rows(r.args[0]->frames);
  for (uint32_t k = 0; k < r.n; ++k) {
    if (r.calls[k].part == Part::Rests) {
      rows.rest(r.calls[k]);
    } else if (r.calls[k].call.by[0] != 0) {
      rows.filter(r.calls[k]);
    } else {  // (a pattern as x, a call that stands)
      rows.flush();
      chainKernel(false, r.args[k]->splMask)(*r.args[k]);
    }
  }
  rows.flush();
}

}  // namespace

void svfChain(const KernelArgs* const* calls, uint32_t n, uint32_t sinks) noexcept {  // RT-safe
  using namespace detail;
  if (n == 0 || n > kSvfChainMax) return;
  for (uint32_t k = 0; k < n; ++k) {
    if (((sinks >> k) & 1u) != 0) continue;
    if (static_cast<const SvfState*>(calls[k]->state)->lanes[0] == 8) return voiceChain(calls, n, sinks);
    break;
  }
  const uint32_t frames = calls[0]->frames;
  // A watched tap (one that would copy the block) and an svf call the rows can't take (Svf::Part::Alone) run where they are, between
  // runs; an unwatched tap does nothing (its kernel's own test).
  ChainRun run;
  const auto flush = [&]() noexcept {
    runChain(run);
    run.n = 0;
  };
  for (uint32_t k = 0; k < n; ++k) {
    const KernelArgs& a = *calls[k];
    if (((sinks >> k) & 1u) != 0) {
      const auto* tap = static_cast<const TapRing*>(a.resource);
      if (a.frames == 0 || tap == nullptr || !tap->wanted()) continue;
      flush();
      chainKernel(true, a.splMask)(a);
      continue;
    }
    if (frames == 0 || a.frames != frames || static_cast<const SvfState*>(a.state)->lanes[0] != 1) {
      flush();
      chainKernel(false, a.splMask)(a);
      continue;
    }
    // (A cutoff, Q or gain that a call of the run writes must be there before it is looked at.)
    for (uint32_t i = 1; i < 4; ++i)
      if (!splBit(a.splMask, i) && run.writes(a.in[i])) {
        flush();
        break;
      }
    Svf::RowCall& c = run.calls[run.n];
    if (run.n != 0 && Svf::alsoPart(a, *run.args[run.n - 1], run.calls[run.n - 1])) {
      c = run.calls[run.n - 1];
      c.call.st = static_cast<SvfState*>(a.state), c.call.in[0] = a.in[0], c.call.out = a.out[0];
    } else {
      Svf::partOf(a, c);
    }
    if (c.part == Svf::Part::Alone) {
      flush();
      chainKernel(false, a.splMask)(a);
      continue;
    }
    run.args[run.n++] = &a;
  }
  flush();
}

}  // namespace pq::dsp
