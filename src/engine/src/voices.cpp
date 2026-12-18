// Voices (T1.8): pq/engine/voices.h says what the engine does. Per block:
//   1. allocate()   events in time order → lane decisions (logical state) + LaneOps {frame, lane, kind, event}
//   2. LaneOps bucketed per lane (stable counting sort); lanes that start this block get their state reset
//   3. renderGroup()  only for groups whose signals change: a vector fill of every lane's start-of-block values,
//                     then per lane with ops / glides / gain ramps / fades a scalar walk of its segments between op frames; OP.9:
//                     a group without ops this block walks its glides and gain ramps as rows (8 lanes per frame)
//   4. image->process with the voice table (groups with no voice are skipped by the image)
//   5. mixOutputs() / measure()  Σ select(gain ≠ 0, out) · gain per voice `out` slot; per-lane peaks of the
//                     monitored outs (lanes with gain ≠ 0)
//   6. endVoices()    done slot / silence / timeout / end of a steal fade → lanes free from the next block
#include "pq/engine/voices.h"

#include <immintrin.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <numbers>

#include "pq/core/tap_ring.h"
#include "pq/dsp/atoms.h"
#include "pq/dsp/kernel.h"

namespace pq::engine {

namespace {

constexpr uint32_t kAudioSignals = 4;  // hz, cents, gate, trigger
// velocity, release, ratio, harmonic, unisonCount, index, degree, equave, tuning, noteHz, noteDegree (T4.17), key (SM.1),
// pressure, timbre (VP.10b)
constexpr uint32_t kParamSignals = 14;

uint32_t roundUp(uint32_t n, uint32_t a) noexcept { return (n + a - 1) / a * a; }

// A note's velocity as voice.velocity / voice.release see it: clamped to [0, 1], NaN → 0 (M1 review L9: a producer's
// NaN or out-of-range value must not reach every patch that multiplies by it).
inline float unitVelocity(float v) noexcept {  // RT-safe
  return v >= 0.0f ? (v <= 1.0f ? v : 1.0f) : 0.0f;
}

// VP.10b: an expression value as voice.pressure / voice.timbre see it: clamped to [0, 1], NaN → 0.
inline float unitExpr(float v) noexcept {  // RT-safe
  return v >= 0.0f ? (v <= 1.0f ? v : 1.0f) : 0.0f;
}

// A note gain as the lane sees it (T7.1): linear, finite and ≥ 0; anything else → 0.
inline float cleanGain(float v) noexcept {  // RT-safe
  return v > 0.0f && v <= std::numeric_limits<float>::max() ? v : 0.0f;
}

// ---- OP.9: glides ---------------------------------------------------------------------------------------------------
// 2^x for the shaped glides (hz = hz0 · 2^(k · s)), four doubles at a time, inline: no table, no call, no branch,
// each lane's arithmetic independent of the others. Finite |x| < 1000 (glideK bounds k; s is within −1 … 2).
//   t = x + 1.5·2^52 rounds x to the nearest integer n (in t's low mantissa bits);  f = x − n, |f| ≤ 0.5
//   2^f = Taylor series of e^(f ln 2) to degree 10, as an Estrin tree (depth 4 FMAs: the frames of a glide are
//         independent, so the length of this chain is what bounds how many of them the CPU overlaps)
//   · 2^n: n added to the exponent field.
// Error: truncation < 3.1e-13 relative (at f = −0.5; ≈ 1e-16 at |f| = 0.25) + rounding ≈ 1e-15. A float32 Hz has
// 6e-8 … 1.2e-7 relative per ulp, so against a correctly rounded 2^x the float lands on the neighbouring value in
// fewer than 1 of 10^5 samples and never further (measured against the std::exp2 walk this replaced: 5 of
// 3.4 · 10^7 shaped glide points, tests/engine/test_voices.cpp "OP.9"). Exact for integer x (f = 0: every FMA returns 1).
// The scalar form is the vector's lane 0, so the per-lane walk (renderShaped) and the rows give the same bits.
inline __m256d glideExp2(__m256d x) noexcept {  // RT-safe
  static constexpr double kC[11] = {1.0,  // ln2^i / i!
                                    0.69314718055994530942,
                                    0.24022650695910071233,
                                    0.05550410866482157995,
                                    0.00961812910762847716,
                                    0.00133335581464284434,
                                    0.00015403530393381609,
                                    0.00001525273380405984,
                                    0.00000132154867901443,
                                    0.00000010178086009240,
                                    0.00000000705491162080};
  const __m256d magic = _mm256_set1_pd(6755399441055744.0);  // 1.5 · 2^52
  const __m256d t = _mm256_add_pd(x, magic);
  const __m256d f = _mm256_sub_pd(x, _mm256_sub_pd(t, magic));
  const __m256d f2 = _mm256_mul_pd(f, f), f4 = _mm256_mul_pd(f2, f2), f8 = _mm256_mul_pd(f4, f4);
  auto pair = [f](int i) noexcept { return _mm256_fmadd_pd(_mm256_set1_pd(kC[i + 1]), f, _mm256_set1_pd(kC[i])); };
  const __m256d b0 = _mm256_fmadd_pd(pair(2), f2, pair(0));                      // c0 … c3
  const __m256d b1 = _mm256_fmadd_pd(pair(6), f2, pair(4));                      // c4 … c7
  const __m256d b2 = _mm256_fmadd_pd(_mm256_set1_pd(kC[10]), f2, pair(8));       // c8 … c10
  const __m256d p = _mm256_fmadd_pd(b2, f8, _mm256_fmadd_pd(b1, f4, b0));
  const __m256i e = _mm256_slli_epi64(_mm256_castpd_si256(t), 52);  // n (mod 2^12) at the exponent field
  return _mm256_castsi256_pd(_mm256_add_epi64(_mm256_castpd_si256(p), e));
}
inline double glideExp2(double x) noexcept { return _mm256_cvtsd_f64(glideExp2(_mm256_set1_pd(x))); }  // RT-safe

// The octaves of a shaped glide, dc / 1200, kept finite and within ±512 (a target of 0 Hz, inf or NaN would make
// it −inf / NaN: glideExp2 wants a finite argument). Every glide between two float32 Hz values is inside.
inline double glideK(double dc) noexcept {  // RT-safe
  const double k = dc / 1200.0;
  return k >= -512.0 && k <= 512.0 ? k : (k > 512.0 ? 512.0 : (k < -512.0 ? -512.0 : 0.0));
}

// Eight lanes (one voice group) of glide state and constants for a run of frames, as two halves of four doubles.
// A lane without a glide holds: its constants are chosen so that every formula returns its value unchanged
// (m = 1, step = 0; hz0 = its Hz with k = 0, c0 = its cents with dc = 0, inv = 0, e = em = 1, a = 0), bit for bit —
// h · 1 and h · 2^0 are exact, and c + 0 is exact because a lane's cents are never −0 (a log2, sums and c0 + dc · s
// of such values: none gives −0).
struct alignas(32) GlideLanes {
  double h[8], c[8];            // state: the values of the next frame
  double m[8], st[8];           // Linear: hz · m, cents + st per frame
  double c0[8], dc[8], hz0[8], k[8], a[8], inv[8], j[8], ex[8], em[8];  // shaped (renderShaped's names; inv = 1 / len)
  double isLin[8], isExp[8], isOver[8], isShaped[8];  // all-ones where the lane has that shape (mixed groups)
};

inline void storeRow(float* p, __m256d lo, __m256d hi) noexcept {  // RT-safe; eight doubles → one row of floats
  _mm256_store_ps(p, _mm256_set_m128(_mm256_cvtpd_ps(hi), _mm256_cvtpd_ps(lo)));
}

// s of the next frame for four lanes of shape S (j, and Exponential's e, advance): renderShaped's operations.
template <RampShape S>
__forceinline __m256d glideS(const GlideLanes& L, int q, __m256d& j, __m256d& ex) noexcept {  // RT-safe
  const __m256d one = _mm256_set1_pd(1.0);
  if constexpr (S == RampShape::Exponential) {
    ex = _mm256_mul_pd(ex, _mm256_load_pd(L.em + q));
    return _mm256_mul_pd(_mm256_sub_pd(one, ex), _mm256_load_pd(L.a + q));
  } else {
    j = _mm256_add_pd(j, one);
    const __m256d u = _mm256_mul_pd(j, _mm256_load_pd(L.inv + q));
    if constexpr (S == RampShape::SCurve) {  // rampSCurve: u · u · (3 − 2u)
      return _mm256_mul_pd(_mm256_mul_pd(u, u), _mm256_sub_pd(_mm256_set1_pd(3.0), _mm256_mul_pd(_mm256_set1_pd(2.0), u)));
    } else {  // rampOvershoot: 1 + (a + 1) · x · x · x + a · x · x
      const __m256d a = _mm256_load_pd(L.a + q), x = _mm256_sub_pd(u, one);
      const __m256d x3 = _mm256_mul_pd(_mm256_mul_pd(_mm256_mul_pd(_mm256_add_pd(a, one), x), x), x);
      return _mm256_add_pd(_mm256_add_pd(one, x3), _mm256_mul_pd(_mm256_mul_pd(a, x), x));
    }
  }
}

// n frames of rows for a group whose gliding lanes all have shape S. The row of a frame is the state before
// advancing (as renderSegment writes it).
template <RampShape S>
void glideRows(GlideLanes& L, float* hz, float* cents, uint32_t n) noexcept {  // RT-safe
  __m256d h0 = _mm256_load_pd(L.h), h1 = _mm256_load_pd(L.h + 4), c0 = _mm256_load_pd(L.c), c1 = _mm256_load_pd(L.c + 4);
  if constexpr (S == RampShape::Linear) {
    const __m256d m0 = _mm256_load_pd(L.m), m1 = _mm256_load_pd(L.m + 4);
    const __m256d s0 = _mm256_load_pd(L.st), s1 = _mm256_load_pd(L.st + 4);
    for (uint32_t i = 0; i < n; ++i, hz += 8, cents += 8) {
      storeRow(hz, h0, h1);
      storeRow(cents, c0, c1);
      h0 = _mm256_mul_pd(h0, m0);
      h1 = _mm256_mul_pd(h1, m1);
      c0 = _mm256_add_pd(c0, s0);
      c1 = _mm256_add_pd(c1, s1);
    }
  } else {
    __m256d j0 = _mm256_load_pd(L.j), j1 = _mm256_load_pd(L.j + 4), e0 = _mm256_load_pd(L.ex), e1 = _mm256_load_pd(L.ex + 4);
    for (uint32_t i = 0; i < n; ++i, hz += 8, cents += 8) {
      storeRow(hz, h0, h1);
      storeRow(cents, c0, c1);
      const __m256d sa = glideS<S>(L, 0, j0, e0), sb = glideS<S>(L, 4, j1, e1);
      c0 = _mm256_add_pd(_mm256_load_pd(L.c0), _mm256_mul_pd(_mm256_load_pd(L.dc), sa));
      c1 = _mm256_add_pd(_mm256_load_pd(L.c0 + 4), _mm256_mul_pd(_mm256_load_pd(L.dc + 4), sb));
      h0 = _mm256_mul_pd(_mm256_load_pd(L.hz0), glideExp2(_mm256_mul_pd(_mm256_load_pd(L.k), sa)));
      h1 = _mm256_mul_pd(_mm256_load_pd(L.hz0 + 4), glideExp2(_mm256_mul_pd(_mm256_load_pd(L.k + 4), sb)));
    }
    _mm256_store_pd(L.j, j0);
    _mm256_store_pd(L.j + 4, j1);
    _mm256_store_pd(L.ex, e0);
    _mm256_store_pd(L.ex + 4, e1);
  }
  _mm256_store_pd(L.h, h0);
  _mm256_store_pd(L.h + 4, h1);
  _mm256_store_pd(L.c, c0);
  _mm256_store_pd(L.c + 4, c1);
}

// The same for a group whose lanes glide with different shapes: every shape's formula over all eight lanes, each
// lane taking its own (the others' results are finite and dropped).
void glideRowsMixed(GlideLanes& L, float* hz, float* cents, uint32_t n) noexcept {  // RT-safe
  __m256d h[2] = {_mm256_load_pd(L.h), _mm256_load_pd(L.h + 4)}, c[2] = {_mm256_load_pd(L.c), _mm256_load_pd(L.c + 4)};
  __m256d j[2] = {_mm256_load_pd(L.j), _mm256_load_pd(L.j + 4)}, ex[2] = {_mm256_load_pd(L.ex), _mm256_load_pd(L.ex + 4)};
  for (uint32_t i = 0; i < n; ++i, hz += 8, cents += 8) {
    storeRow(hz, h[0], h[1]);
    storeRow(cents, c[0], c[1]);
    for (int q = 0; q < 2; ++q) {
      const int o = q * 4;
      const __m256d lin = _mm256_load_pd(L.isLin + o), shaped = _mm256_load_pd(L.isShaped + o);
      __m256d jS = j[q], unused = ex[q];
      __m256d s = glideS<RampShape::SCurve>(L, o, jS, unused);
      s = _mm256_blendv_pd(s, glideS<RampShape::Overshoot>(L, o, j[q], unused), _mm256_load_pd(L.isOver + o));
      s = _mm256_blendv_pd(s, glideS<RampShape::Exponential>(L, o, unused, ex[q]), _mm256_load_pd(L.isExp + o));
      const __m256d cs = _mm256_add_pd(_mm256_load_pd(L.c0 + o), _mm256_mul_pd(_mm256_load_pd(L.dc + o), s));
      const __m256d hs = _mm256_mul_pd(_mm256_load_pd(L.hz0 + o), glideExp2(_mm256_mul_pd(_mm256_load_pd(L.k + o), s)));
      const __m256d cl = _mm256_add_pd(c[q], _mm256_load_pd(L.st + o)), hl = _mm256_mul_pd(h[q], _mm256_load_pd(L.m + o));
      c[q] = _mm256_blendv_pd(_mm256_blendv_pd(c[q], cl, lin), cs, shaped);
      h[q] = _mm256_blendv_pd(_mm256_blendv_pd(h[q], hl, lin), hs, shaped);
    }
  }
  for (int q = 0; q < 2; ++q) {
    _mm256_store_pd(L.h + q * 4, h[q]);
    _mm256_store_pd(L.c + q * 4, c[q]);
    _mm256_store_pd(L.j + q * 4, j[q]);
    _mm256_store_pd(L.ex + q * 4, ex[q]);
  }
}

inline float horizontalSum(__m256 v) noexcept {  // RT-safe
  __m128 s = _mm_add_ps(_mm256_castps256_ps128(v), _mm256_extractf128_ps(v, 1));
  s = _mm_add_ps(s, _mm_movehl_ps(s, s));
  s = _mm_add_ss(s, _mm_movehdup_ps(s));
  return _mm_cvtss_f32(s);
}

const float kTrueMask = dsp::boolMask(true);

// DelayState word offsets (pq/dsp/atom_state.h).
constexpr uint32_t kDlWritePos = offsetof(dsp::DelayState, writePos) / 4;
constexpr uint32_t kDlLane = offsetof(dsp::DelayState, fdTarget) / 4;  // the first per-lane [8] array (DT.2)
constexpr uint32_t kDlApY1 = offsetof(dsp::DelayState, apY1) / 4;
constexpr uint32_t kDlStart = offsetof(dsp::DelayState, start) / 4;
constexpr uint32_t kDlRing = sizeof(dsp::DelayState) / 4;
// [kDlLane, kDlStart): per-lane [8] float arrays (delay_fade's heads, apY1), reset and moved per lane.
static_assert(kDlLane + 96 == kDlApY1 && kDlApY1 + 8 == kDlStart && kDlStart + 8 == kDlRing);

}  // namespace

uint32_t findVoiceSlot(const ImageInterface& io, const graph::Patch& patch, std::string_view name) {
  for (uint32_t s = 0; s < io.voiceOut.size(); ++s) {
    const graph::NodeIndex n = io.voiceOut[s].node;
    if (n < patch.nodeCount() && patch.nodeName(n) == name) return s;
  }
  return kNoSlot;
}

namespace {
Error voiceError(const char* m) { return Error{ErrorCode::InvalidArgument, std::string("voices: ") + m, {}}; }
}  // namespace

Status VoiceEngine::prepare(ProgramImage* image, const VoiceConfig& config) {
  if (image == nullptr) return voiceError("no image");
  if (Status st = prepareLanes(image->io(), config); !st.ok()) return st;
  auto b = makeBinding(image, config.doneSlot, config.monitorMask);
  if (!b.ok()) return b.error();
  own_ = std::move(b.value());
  attach(own_.get(), nullptr);
  return Ok{};
}

Result<std::unique_ptr<VoiceBinding>> VoiceEngine::makeBinding(ProgramImage* image, uint32_t doneSlot,
                                                               uint32_t monitorMask) const {
  auto bad = voiceError;
  if (image == nullptr) return bad("no image");
  if (lanes_ == 0) return bad("prepareLanes first");
  const ImageInterface& io = image->io();
  if (!io.hasVoiceStages) return bad("the patch has no voice stages");
  if (io.maxVoiceGroups != groups_ || io.maxBlockFrames != maxBlock_ ||
      (io.sampleRate > 0.0 ? io.sampleRate : 48000.0) != sampleRate_)
    return bad("the image's voice groups / block size / sample rate differ from the prepared lanes");
  if (doneSlot != kNoSlot && doneSlot >= io.voiceOut.size()) return bad("doneSlot out of range");
  auto bp = std::make_unique<VoiceBinding>();
  VoiceBinding& B = *bp;
  B.image = image;
  B.doneSlot = doneSlot;
  B.tailFrames = io.voiceTailFrames;

  // Voice out slots: `out`s are mixed and monitored; the done slot is read; other exports are not requested.
  const uint32_t numOutSlots = static_cast<uint32_t>(io.voiceOut.size());
  B.numOutSlots = numOutSlots;
  std::vector<uint8_t> requested(numOutSlots, 0);
  for (uint32_t s = 0; s < numOutSlots; ++s)
    if (!io.voiceOut[s].isExport && s != doneSlot) {
      B.mixSlots.push_back(s);
      requested[s] = 1;
    }
  if (monitorMask == 0) {
    B.monitorSlots = B.mixSlots;
  } else {
    for (uint32_t s = 0; s < numOutSlots && s < 32; ++s)
      if ((monitorMask >> s) & 1u) {
        B.monitorSlots.push_back(s);
        requested[s] = 1;
      }
    if (B.monitorSlots.empty()) return bad("monitorMask names no voice output slot");
  }
  if (doneSlot != kNoSlot) requested[doneSlot] = 1;
  uint32_t numRequested = 0;
  std::vector<uint32_t> outIndex(numOutSlots, 0);
  for (uint32_t s = 0; s < numOutSlots; ++s)
    if (requested[s]) outIndex[s] = numRequested++;
  B.outBuf = AlignedBuffer<float>(std::max<size_t>(1, static_cast<size_t>(groups_) * numRequested * groupStride_));
  B.mixBuf = AlignedBuffer<float>(std::max<size_t>(1, B.mixSlots.size() * stride_));
  B.outPtr.assign(std::max<size_t>(1, static_cast<size_t>(groups_) * numOutSlots), nullptr);
  B.gio.assign(groups_, VoiceGroupIO{});
  for (uint32_t g = 0; g < groups_; ++g) {
    for (uint32_t s = 0; s < numOutSlots; ++s)
      if (requested[s])
        B.outPtr[static_cast<size_t>(g) * numOutSlots + s] =
            B.outBuf.data() + (static_cast<size_t>(g) * numRequested + outIndex[s]) * groupStride_;
    VoiceGroupIO& gi = B.gio[g];
    gi.signals = sigPtr_.data() + static_cast<size_t>(g) * kVoiceSignalCount;
    gi.out = numOutSlots ? B.outPtr.data() + static_cast<size_t>(g) * numOutSlots : nullptr;
    gi.numOut = numOutSlots;
    gi.gain = gainBuf_.data() + static_cast<size_t>(g) * groupStride_;
  }
  B.table = VoiceTable{};
  B.table.groups = B.gio.data();

  // Lane reset: per voice state entry, the words that belong to one lane (word index ≡ lane mod 8 inside the
  // 32-byte-aligned entry), minus shared mutable words (noise counter, delay-line header). Template = StateInit.
  const graph::StateLayout& layout = image->stateLayout();
  const StateArena arena = image->stateArena();
  B.stateTemplate = AlignedBuffer<uint32_t>(std::max<size_t>(8, arena.voiceStride / 4));
  B.voiceState = arena.voice;  // fixed for the image's lifetime (allocated when it was built)
  B.voiceStateStride = arena.voiceStride;
  B.sideTemplate = AlignedBuffer<uint32_t>(std::max<size_t>(8, arena.sideVoiceStride / 4));
  B.sideState = arena.sideVoice;
  B.sideStride = arena.sideVoiceStride;
  for (const graph::StateEntry& e : layout.entries) {
    if (e.arena != graph::Poly::Voice || e.size == 0 || e.tag.lanes != 8) continue;
    if (e.side) {  // TX.smooth-fix1: a param_ramp state in the side table
      if (arena.sideVoice == nullptr || e.offset + e.size > arena.sideVoiceStride) return bad("side state outside its block");
      const auto atom = static_cast<dsp::Atom>(e.tag.kernel);
      dsp::initState(atom, reinterpret_cast<std::byte*>(B.sideTemplate.data()) + e.offset, e.init);
      const dsp::LaneStateInfo lane = dsp::laneStateInfo(atom);
      if (lane.kind == dsp::LaneState::None || lane.kind == dsp::LaneState::DelayLine || lane.perLaneBytes > e.size)
        return bad("unexpected side state lane layout");
      const uint32_t laneBytes = lane.kind == dsp::LaneState::Whole ? e.size : lane.perLaneBytes;
      if (laneBytes == 0) continue;
      const VoiceBinding::Span sp{e.offset / 4, laneBytes / 4};
      if (!B.sideSpans.empty() && B.sideSpans.back().firstWord + B.sideSpans.back().numWords == sp.firstWord)
        B.sideSpans.back().numWords += sp.numWords;
      else
        B.sideSpans.push_back(sp);
      continue;
    }
    if (e.offset + e.size > arena.voiceStride) return bad("state entry outside the voice block");
    // Which words are per lane: dsp::laneStateInfo (M1 review L7; declared per atom next to the state structs).
    uint32_t size = e.size;
    auto addSpan = [](std::vector<VoiceBinding::Span>& v, VoiceBinding::Span sp) {
      if (!v.empty() && v.back().firstWord + v.back().numWords == sp.firstWord)
        v.back().numWords += sp.numWords;
      else
        v.push_back(sp);
    };
    if (e.tag.kernel != graph::StateTag::kSolveGuess) {
      const auto atom = static_cast<dsp::Atom>(e.tag.kernel);
      dsp::initState(atom, reinterpret_cast<std::byte*>(B.stateTemplate.data()) + e.offset, e.init);
      const dsp::LaneStateInfo lane = dsp::laneStateInfo(atom);
      if (lane.kind == dsp::LaneState::None) return bad("voice state of an atom without a lane layout (laneStateInfo)");
      if (lane.kind == dsp::LaneState::DelayLine) {
        // Header shared; the per-lane arrays (delay_fade's heads, apY1) reset per lane; the ring is reset in O(1)
        // through start[lane] (resetLaneState) and moved re-aligned to the destination group's write position
        // (moveLane).
        const uint32_t* h = B.stateTemplate.data() + e.offset / 4;
        const float maxDelay = std::bit_cast<float>(h[4]);
        if (h[3] != 8 || h[0] == 0 || (h[0] & (h[0] - 1)) != 0 || e.size < kDlRing * 4 + h[0] * 32 ||
            !(maxDelay >= 0.0f) || maxDelay + 2.0f > static_cast<float>(h[0]))
          return bad("unexpected voice delay-line state layout");
        addSpan(B.resetSpans, {e.offset / 4 + kDlLane, kDlStart - kDlLane});
        B.delays.push_back({e.offset / 4, h[0], static_cast<uint32_t>(maxDelay) + 2u});
        continue;
      }
      if (lane.kind != dsp::LaneState::Whole) {
        if (lane.perLaneBytes > e.size) return bad("lane layout larger than the state entry");
        size = lane.perLaneBytes;  // the rest of the entry is shared by the group's lanes
      }
      if (size == 0) continue;   // e.g. noise: per-lane seeds are constant, the counter is shared
    }
    addSpan(B.resetSpans, {e.offset / 4, size / 4});
    addSpan(B.moveSpans, {e.offset / 4, size / 4});
  }
  return bp;
}

void VoiceEngine::attach(VoiceBinding* current, VoiceBinding* fadingOut) noexcept {  // RT-safe
  b_ = current;
  fade_ = fadingOut;
}

Status VoiceEngine::prepareLanes(const ImageInterface& io, const VoiceConfig& config) {
  auto bad = voiceError;
  if (!io.hasVoiceStages) return bad("the patch has no voice stages");
  if (io.maxVoiceGroups == 0 || io.maxBlockFrames == 0) return bad("the image has no voice groups");
  const uint32_t lanes = io.maxVoiceGroups * 8;
  if (config.maxVoices == 0 || config.maxVoices > lanes) return bad("maxVoices must be in [1, maxVoiceGroups · 8]");
  if (config.doneSlot != kNoSlot && config.doneSlot >= io.voiceOut.size()) return bad("doneSlot out of range");
  if (!(config.referenceHz > 0.0) || config.maxEventsPerBlock == 0) return bad("invalid referenceHz / maxEventsPerBlock");

  b_ = nullptr;
  fade_ = nullptr;
  own_.reset();
  cfg_ = config;
  groups_ = io.maxVoiceGroups;
  lanes_ = lanes;
  maxBlock_ = io.maxBlockFrames;
  stride_ = roundUp(maxBlock_, 16);
  groupStride_ = roundUp(maxBlock_ * 8, 16);
  sampleRate_ = io.sampleRate > 0.0 ? io.sampleRate : 48000.0;
  fadeFrames_ = std::max<uint32_t>(1, static_cast<uint32_t>(std::lround(cfg_.stealFadeMs * 0.001 * sampleRate_)));
  silenceFrames_ = std::max<uint32_t>(1, static_cast<uint32_t>(std::lround(cfg_.silenceMs * 0.001 * sampleRate_)));
  releaseTimeoutFrames_ = std::max<int64_t>(0, std::llround(cfg_.releaseTimeoutMs * 0.001 * sampleRate_));
  quietestMinAgeFrames_ =
      std::isfinite(cfg_.quietestMinAgeMs) ? std::max<int64_t>(0, std::llround(cfg_.quietestMinAgeMs * 0.001 * sampleRate_)) : 0;
  silenceLevel_ = static_cast<float>(std::pow(10.0, cfg_.silenceDb / 20.0));
  idleHz_ = static_cast<float>(cfg_.referenceHz);
  fadeTable_.assign(fadeFrames_ + 1, 0.0f);
  for (uint32_t k = 0; k <= fadeFrames_; ++k)
    fadeTable_[k] = static_cast<float>(0.5 + 0.5 * std::cos(std::numbers::pi * k / fadeFrames_));
  fadeTable_[fadeFrames_] = 0.0f;

  audioSig_ = AlignedBuffer<float>(static_cast<size_t>(groups_) * kAudioSignals * groupStride_);
  paramSig_ = AlignedBuffer<float>(static_cast<size_t>(groups_) * kParamSignals * 8);
  gainBuf_ = AlignedBuffer<float>(static_cast<size_t>(groups_) * groupStride_);
  sigPtr_.assign(static_cast<size_t>(groups_) * kVoiceSignalCount, nullptr);
  for (uint32_t g = 0; g < groups_; ++g) {
    float* a = audioSig_.data() + static_cast<size_t>(g) * kAudioSignals * groupStride_;
    float* p = paramSig_.data() + static_cast<size_t>(g) * kParamSignals * 8;
    const float** sp = sigPtr_.data() + static_cast<size_t>(g) * kVoiceSignalCount;
    sp[static_cast<uint32_t>(VoiceSignal::Hz)] = a;
    sp[static_cast<uint32_t>(VoiceSignal::Cents)] = a + groupStride_;
    sp[static_cast<uint32_t>(VoiceSignal::Gate)] = a + 2 * groupStride_;
    sp[static_cast<uint32_t>(VoiceSignal::Trigger)] = a + 3 * groupStride_;
    sp[static_cast<uint32_t>(VoiceSignal::Velocity)] = p;
    sp[static_cast<uint32_t>(VoiceSignal::Release)] = p + 8;
    sp[static_cast<uint32_t>(VoiceSignal::Ratio)] = p + 16;
    sp[static_cast<uint32_t>(VoiceSignal::Harmonic)] = p + 24;
    sp[static_cast<uint32_t>(VoiceSignal::UnisonCount)] = p + 32;
    sp[static_cast<uint32_t>(VoiceSignal::Index)] = p + 40;
    sp[static_cast<uint32_t>(VoiceSignal::Degree)] = p + 48;
    sp[static_cast<uint32_t>(VoiceSignal::Equave)] = p + 56;
    sp[static_cast<uint32_t>(VoiceSignal::Tuning)] = p + 64;
    sp[static_cast<uint32_t>(VoiceSignal::NoteHz)] = p + 72;
    sp[static_cast<uint32_t>(VoiceSignal::NoteDegree)] = p + 80;
    sp[static_cast<uint32_t>(VoiceSignal::Key)] = p + 88;
    sp[static_cast<uint32_t>(VoiceSignal::Pressure)] = p + 96;
    sp[static_cast<uint32_t>(VoiceSignal::Timbre)] = p + 104;
  }

  // Per lane and group state.
  status_.assign(lanes_, LaneStatus::Free);
  noteId_.assign(lanes_, 0);
  startTime_.assign(lanes_, 0);
  releaseTime_.assign(lanes_, 0);
  fadeEnd_.assign(lanes_, 0);
  noteHz_.assign(lanes_, 0.0f);
  choke_.assign(lanes_, 0);
  anyChoke_ = std::any_of(cfg_.choke.begin(), cfg_.choke.end(), [](uint8_t g) { return g != 0; });
  level_.assign(lanes_, 0.0f);
  silentFrames_.assign(lanes_, 0);
  doneTail_.assign(lanes_, 0);
  hasPending_.assign(lanes_, 0);
  pending_.assign(lanes_, NoteEvent{});
  hz_.assign(lanes_, static_cast<double>(idleHz_));
  cents_.assign(lanes_, 0.0);
  hzMul_.assign(lanes_, 1.0);
  centsStep_.assign(lanes_, 0.0);
  hzTarget_.assign(lanes_, 0.0f);
  centsTarget_.assign(lanes_, 0.0);
  rampLeft_.assign(lanes_, 0);
  shaped_.assign(lanes_, ShapedRamp{});
  gateMask_.assign(lanes_, 0.0f);
  laneGain_.assign(lanes_, 0.0f);
  fadeLeft_.assign(lanes_, 0);
  noteGain_.assign(lanes_, 0.0);
  gainStep_.assign(lanes_, 0.0);
  gainTarget_.assign(lanes_, 0.0f);
  gainRampLeft_.assign(lanes_, 0);
  velocity_.assign(lanes_, 0.0f);
  release_.assign(lanes_, 0.0f);
  ratio_.assign(lanes_, 1.0f);
  harmonic_.assign(lanes_, 0.0f);
  unison_.assign(lanes_, 1.0f);
  index_.assign(lanes_, 0.0f);
  degree_.assign(lanes_, std::numeric_limits<float>::quiet_NaN());
  equave_.assign(lanes_, std::numeric_limits<float>::quiet_NaN());
  tuning_.assign(lanes_, 0.0f);
  onsetHz_.assign(lanes_, idleHz_);
  onsetDegree_.assign(lanes_, std::numeric_limits<float>::quiet_NaN());
  onsetKey_.assign(lanes_, -1.0f);
  exprFrom_.assign(2 * static_cast<size_t>(lanes_), 0.0f);
  for (size_t i = 1; i < exprFrom_.size(); i += 2) exprFrom_[i] = kDefaultTimbre;
  exprTo_ = exprFrom_;
  pendExpr_ = exprFrom_;
  exprT0_.assign(2 * static_cast<size_t>(lanes_), 0);
  exprLen_.assign(2 * static_cast<size_t>(lanes_), 0);
  exprDirty_.assign(groups_, 0);
  exprRamp_.assign(groups_, 0);
  exprActive_ = false;
  validFrames_.assign(groups_, 0);
  levelFrames_.assign(groups_, 0);
  levelFill_.assign(static_cast<size_t>(groups_) * 16, 0.0f);
  groupDirty_.assign(groups_, 0);
  carryDirty_.assign(groups_, 1);
  groupCount_.assign(groups_, 0);
  laneMask_.assign(groups_, 0);
  startMask_.assign(groups_, 0);
  retrigRampFrames_.assign(groups_, 0);
  retrigRampLanes_.assign(groups_, 0);
  activeList_.assign(groups_, 0);
  mixOut_.assign(groups_, nullptr);
  mixGain_.assign(groups_, nullptr);
  // Ops per block: ≤ 4 per lane besides Pitch (Release, Retrigger, Release, Fade for a lane held at the block start;
  // Start, Release, Fade for a free or pending one) plus ≤ 3 carried from the last block (Retrigger, Release, Fade),
  // plus one per Pitch / Gain event (≤ maxEventsPerBlock this block and as many carried).
  const size_t opCap = 2 * static_cast<size_t>(cfg_.maxEventsPerBlock) + 8 * static_cast<size_t>(lanes_);
  ops_.assign(opCap, LaneOp{});
  sortedOps_.assign(opCap, LaneOp{});
  carry_.assign(opCap, LaneOp{});
  numCarry_ = 0;
  syncs_.assign(cfg_.maxEventsPerBlock, PendingSync{});
  numSyncs_ = 0;
  conditional_ = false;
  moveUsed_ = 0;
  curFrames_ = maxBlock_;
  floor_.assign(lanes_, 0);
  hasCarry_.assign(lanes_, 0);
  opBegin_.assign(lanes_ + 1, 0);
  numOps_ = 0;
  clock_ = 0;
  live_ = 0;
  lastLane_ = kNoVoice;
  numReady_ = 0;
  opsLastBlock_ = true;  // opBegin_ starts zeroed below anyway
  groupsRun_ = 0;
  stats_ = VoiceStats{};
  return Ok{};
}

uint32_t VoiceEngine::laneOf(uint32_t noteId) const noexcept {  // RT-safe
  const uint32_t l = findNote(noteId, true);
  if (l != kNoSlot) return l;
  uint32_t best = kNoSlot;
  for (uint32_t k = 0; k < lanes_; ++k)
    if (status_[k] == LaneStatus::Fading && noteId_[k] == noteId && (best == kNoSlot || startTime_[k] > startTime_[best]))
      best = k;
  return best;
}

// The newest held lane playing noteId; with `released`, else the newest released one; or kNoSlot.
uint32_t VoiceEngine::findNote(uint32_t noteId, bool released) const noexcept {  // RT-safe
  uint32_t held = kNoSlot, rel = kNoSlot;
  for (uint32_t l = 0; l < lanes_; ++l) {
    if (noteId_[l] != noteId) continue;
    if (status_[l] == LaneStatus::Held) {
      if (held == kNoSlot || startTime_[l] > startTime_[held]) held = l;
    } else if (released && status_[l] == LaneStatus::Released) {
      if (rel == kNoSlot || startTime_[l] > startTime_[rel]) rel = l;
    }
  }
  return held != kNoSlot ? held : rel;
}

// voice_last after its lane freed or was stolen: the newest held or released lane, or kNoVoice.
uint32_t VoiceEngine::newestLive() const noexcept {  // RT-safe
  uint32_t best = kNoVoice;
  for (uint32_t l = 0; l < lanes_; ++l)
    if ((status_[l] == LaneStatus::Held || status_[l] == LaneStatus::Released) &&
        (best == kNoVoice || startTime_[l] >= startTime_[best]))
      best = l;
  return best;
}

// Ring frames moveLane copies for this lane (both images while a crossfade runs): per delay line
// min(history, reach).
uint32_t VoiceEngine::moveCost(uint32_t lane) const noexcept {  // RT-safe
  uint32_t cost = 0;
  const VoiceBinding* const bs[2] = {b_, fade_};
  for (const VoiceBinding* b : bs) {
    if (b == nullptr || b->voiceState == nullptr) continue;
    const uint32_t* block = reinterpret_cast<const uint32_t*>(b->voiceState + static_cast<size_t>(lane >> 3) * b->voiceStateStride);
    for (const VoiceBinding::DelaySpan& d : b->delays) {
      const uint32_t* h = block + d.firstWord;
      cost += std::min(h[kDlWritePos] - h[kDlStart + (lane & 7u)], d.reach);
    }
  }
  return cost;
}

uint32_t VoiceEngine::activeGroups() const noexcept {  // RT-safe
  uint32_t n = 0;
  for (uint32_t g = 0; g < groups_; ++g) n += laneMask_[g] != 0 ? 1u : 0u;
  return n;
}

void VoiceEngine::setStatus(uint32_t lane, LaneStatus s) noexcept {  // RT-safe
  const uint32_t g = lane >> 3, bit = 1u << (lane & 7u);
  const bool wasFree = status_[lane] == LaneStatus::Free, isFree = s == LaneStatus::Free;
  status_[lane] = s;
  if (wasFree && !isFree) {
    ++groupCount_[g];
    laneMask_[g] |= bit;
  } else if (!wasFree && isFree) {
    --groupCount_[g];
    laneMask_[g] &= ~bit;
  }
}

// A lane's ops stay in time order: an op never lands before the lane's floor (an abutting retrigger moved to the
// frame after its note-off). Ops at or past the block end are carried to frame 0 of the next block.
void VoiceEngine::addOp(uint32_t frame, uint32_t lane, OpKind kind, const NoteEvent& e) noexcept {  // RT-safe
  frame = std::max(frame, floor_[lane]);
  const bool carry = frame >= curFrames_;
  LaneOp& op = carry ? carry_[numCarry_++] : ops_[numOps_++];  // capacity: opCap (prepareLanes)
  op.frame = carry ? 0u : frame;
  op.lane = static_cast<uint16_t>(lane);
  op.kind = kind;
  op.ev = e;
  if (carry) {
    hasCarry_[lane] = 1;
    carryDirty_[lane >> 3] = 1;
  } else {
    groupDirty_[lane >> 3] = 1;
  }
}

// Best fit: the fullest occupied group with a free lane, else the lowest empty group.
uint32_t VoiceEngine::findFreeLane() const noexcept {  // RT-safe
  uint32_t best = kNoSlot, bestCount = 0;
  for (uint32_t g = 0; g < groups_; ++g) {
    const uint32_t c = groupCount_[g];
    if (c > 0 && c < 8 && c > bestCount) {
      best = g;
      bestCount = c;
    }
  }
  if (best == kNoSlot)
    for (uint32_t g = 0; g < groups_; ++g)
      if (groupCount_[g] == 0) {
        best = g;
        break;
      }
  if (best == kNoSlot) return kNoSlot;
  const uint32_t freeBits = ~laneMask_[best] & 0xFFu;
  return best * 8 + static_cast<uint32_t>(std::countr_zero(freeBits));
}

uint32_t VoiceEngine::pickVictim() const noexcept {  // RT-safe
  bool anyReleased = false;
  for (uint32_t l = 0; l < lanes_ && !anyReleased; ++l) anyReleased = status_[l] == LaneStatus::Released;
  const LaneStatus want = anyReleased ? LaneStatus::Released : LaneStatus::Held;
  uint32_t best = kNoSlot;
  for (uint32_t l = 0; l < lanes_; ++l) {
    if (status_[l] != want) continue;
    if (best == kNoSlot) {
      best = l;
      continue;
    }
    if (cfg_.steal == StealPolicy::Quietest) {
      // Mature voices (at least quietestMinAgeMs old) first: a voice still in its attack reads quiet but is not.
      const bool lm = clock_ - startTime_[l] >= quietestMinAgeFrames_, bm = clock_ - startTime_[best] >= quietestMinAgeFrames_;
      if (lm != bm) {
        if (lm) best = l;
      } else if (level_[l] < level_[best] || (level_[l] == level_[best] && startTime_[l] < startTime_[best])) {
        best = l;
      }
    } else if (startTime_[l] < startTime_[best]) {
      best = l;
    }
  }
  return best;
}

void VoiceEngine::onNoteOn(const NoteEvent& e, uint32_t frame) noexcept {  // RT-safe
  ++stats_.noteOns;
  if (!(e.hz > 0.0f) || !std::isfinite(e.hz)) {
    ++stats_.droppedNotes;
    return;
  }
  const int64_t t = clock_ + frame;
  // DR.1: the note's choke group cuts what sounds of it (before the same-note retrigger: a faded lane is not retaken).
  const uint8_t choke = anyChoke_ && e.key >= 0 && e.key < 128 ? cfg_.choke[static_cast<size_t>(e.key)] : uint8_t{0};
  if (choke != 0) {
    for (uint32_t l = 0; l < lanes_; ++l) {
      if (hasPending_[l] && pending_[l].key >= 0 && pending_[l].key < 128 &&
          cfg_.choke[static_cast<size_t>(pending_[l].key)] == choke) {  // a deferred note of the group never starts
        hasPending_[l] = 0;
        --live_;
        ++stats_.droppedNotes;
      }
      if (choke_[l] != choke || (status_[l] != LaneStatus::Held && status_[l] != LaneStatus::Released)) continue;
      addOp(frame, l, OpKind::Fade, e);
      setStatus(l, LaneStatus::Fading);
      fadeEnd_[l] = t + fadeFrames_;
      --live_;
      ++stats_.chokes;
    }
    if (lastLane_ != kNoSlot && status_[lastLane_] == LaneStatus::Fading) lastLane_ = newestLive();
  }
  if (cfg_.retriggerSameNote) {
    // Only a released voice that started before this block, never a held one (unison notes are separate voices,
    // H5). The gate must be low for ≥ 1 frame so that the retrigger is a visible low → high edge (H4): a voice
    // released at this very frame (abutting notes) re-attacks one frame later (carried into the next block when
    // this is the block's last frame, so the result does not depend on block boundaries).
    const uint32_t bits = std::bit_cast<uint32_t>(e.hz);
    uint32_t match = kNoSlot;
    for (uint32_t l = 0; l < lanes_; ++l) {
      if (status_[l] != LaneStatus::Released || std::bit_cast<uint32_t>(noteHz_[l]) != bits || startTime_[l] >= clock_ ||
          releaseTime_[l] > t)
        continue;
      if (match == kNoSlot || startTime_[l] > startTime_[match]) match = l;
    }
    if (match != kNoSlot) {
      const uint32_t l = match;
      if (releaseTime_[l] == t) floor_[l] = frame + 1;  // gate low at `frame`, rise at frame + 1
      addOp(frame, l, OpKind::Retrigger, e);
      // BR17.I: the group runs its ramps from this block for a ramp's length (the lane's values move while it sounds).
      retrigRampFrames_[l >> 3] = static_cast<uint32_t>(std::ceil(dsp::kParamRampSeconds * sampleRate_)) + 1u;
      retrigRampLanes_[l >> 3] |= 1u << (l & 7u);
      resetExpr(l);  // VP.10b: a new note
      setStatus(l, LaneStatus::Held);
      noteId_[l] = e.noteId;
      choke_[l] = choke;
      startTime_[l] = t;
      silentFrames_[l] = 0;
      doneTail_[l] = 0;
      lastLane_ = l;
      ++stats_.retriggers;
      return;
    }
  }
  uint32_t victim = kNoSlot;
  if (live_ >= cfg_.maxVoices) {
    if (cfg_.steal == StealPolicy::None) {
      ++stats_.droppedNotes;
      return;
    }
    victim = pickVictim();
    if (victim != kNoSlot) {
      addOp(frame, victim, OpKind::Fade, e);
      setStatus(victim, LaneStatus::Fading);
      fadeEnd_[victim] = t + fadeFrames_;
      --live_;
      ++stats_.steals;
      if (lastLane_ == victim) lastLane_ = newestLive();
    }
  }
  const uint32_t lane = findFreeLane();
  if (lane == kNoSlot) {
    // No free lane: the note waits in a fading lane (the victim, else the one whose fade ends first, preferring
    // lanes without a waiting note). A waiting note counts as live (it holds its place in the polyphony).
    uint32_t target = victim;
    for (int pass = 0; pass < 2 && target == kNoSlot; ++pass)
      for (uint32_t l = 0; l < lanes_; ++l)
        if (status_[l] == LaneStatus::Fading && (pass == 1 || !hasPending_[l]) &&
            (target == kNoSlot || fadeEnd_[l] < fadeEnd_[target]))
          target = l;
    if (target == kNoSlot) {
      ++stats_.droppedNotes;
      return;
    }
    if (hasPending_[target]) {  // replaced
      ++stats_.droppedNotes;
      --live_;
    }
    pending_[target] = e;
    pendExpr_[2 * static_cast<size_t>(target)] = 0.0f;  // VP.10b
    pendExpr_[2 * static_cast<size_t>(target) + 1] = kDefaultTimbre;
    hasPending_[target] = 1;
    ++live_;
    ++stats_.deferredStarts;
    return;
  }
  addOp(frame, lane, OpKind::Start, e);
  resetExpr(lane);  // VP.10b
  setStatus(lane, LaneStatus::Held);
  noteId_[lane] = e.noteId;
  noteHz_[lane] = e.hz;
  choke_[lane] = choke;
  startTime_[lane] = t;
  silentFrames_[lane] = 0;
  doneTail_[lane] = 0;
  level_[lane] = 0.0f;
  if (cfg_.resetOnNoteOn) {
    resetLaneState(lane);  // before this block's image run
    // The lane was free (hz = referenceHz) at the block start: hz 0 before the onset, so its reset oscillators do
    // not advance before frame k (block-boundary independence). Those frames have gain 0 (masked everywhere).
    hz_[lane] = 0.0;
    cents_[lane] = kIdleCents;
  }
  lastLane_ = lane;
  ++live_;
}

void VoiceEngine::allocate(const EventList* events, uint32_t frames) noexcept {  // RT-safe
  curFrames_ = frames;
  std::fill(floor_.begin(), floor_.end(), 0u);
  // Ops carried from the last block (an abutting retrigger at its last frame, and the lane's later ops): frame 0.
  const uint32_t carried = numCarry_;
  numCarry_ = 0;
  for (uint32_t i = 0; i < carried; ++i) {
    ops_[numOps_++] = carry_[i];
    hasCarry_[carry_[i].lane] = 0;
    groupDirty_[carry_[i].lane >> 3u] = 1;
  }
  // Deferred notes whose lane's fade ended last block start at frame 0.
  for (uint32_t l = 0; l < lanes_ && numReady_ > 0; ++l) {
    if (status_[l] != LaneStatus::Pending) continue;
    --numReady_;
    const NoteEvent e = pending_[l];
    hasPending_[l] = 0;
    addOp(0, l, OpKind::Start, e);
    resetExpr(l, pendExpr_[2 * static_cast<size_t>(l)], pendExpr_[2 * static_cast<size_t>(l) + 1]);  // VP.10b
    setStatus(l, LaneStatus::Held);
    noteId_[l] = e.noteId;
    noteHz_[l] = e.hz;
    choke_[l] = anyChoke_ && e.key >= 0 && e.key < 128 ? cfg_.choke[static_cast<size_t>(e.key)] : uint8_t{0};
    startTime_[l] = clock_;
    silentFrames_[l] = 0;
    doneTail_[l] = 0;
    level_[l] = 0.0f;
    if (cfg_.resetOnNoteOn) resetLaneState(l);
    lastLane_ = l;  // already counted in live_ while it waited
  }
  if (events == nullptr || events->events == nullptr) return;
  const uint32_t n = events->count;
  uint32_t budget = cfg_.maxEventsPerBlock;  // NoteOn + Pitch + Gain events; offs are always applied (M7)
  for (uint32_t i = 0; i < n; ++i) {
    const NoteEvent& e = events->events[i];
    const bool all = e.kind == NoteEventKind::AllNotesOff || e.kind == NoteEventKind::AllSoundOff;
    if (e.kind == NoteEventKind::NoteOn || e.kind == NoteEventKind::Pitch || e.kind == NoteEventKind::Gain ||
        e.kind == NoteEventKind::Sync || e.kind == NoteEventKind::Pressure || e.kind == NoteEventKind::Timbre) {
      if (budget == 0) {
        ++stats_.droppedEvents;
        continue;
      }
      --budget;
    }
    // Cannot trigger (opCap in prepareLanes bounds the ops of a block); kept so a miscount cannot overrun ops_.
    // (DR.1: a note-on with choke groups may fade every lane.)
    if (numOps_ + numCarry_ + (all || (anyChoke_ && e.kind == NoteEventKind::NoteOn) ? lanes_ + 2u : 2u) > ops_.size()) {
      ++stats_.droppedEvents;
      continue;
    }
    uint32_t frame = e.frame;
    if (frame >= frames) {
      frame = frames - 1;
      ++stats_.lateEvents;
    }
    switch (e.kind) {
      case NoteEventKind::NoteOn: onNoteOn(e, frame); break;
      case NoteEventKind::NoteOff: {
        ++stats_.noteOffs;
        const uint32_t lane = findNote(e.noteId, false);
        if (lane != kNoSlot) {
          addOp(frame, lane, OpKind::Release, e);
          setStatus(lane, LaneStatus::Released);
          releaseTime_[lane] = clock_ + frame;
          silentFrames_[lane] = 0;
          break;
        }
        bool found = false;
        for (uint32_t l = 0; l < lanes_ && !found; ++l)
          if (hasPending_[l] && pending_[l].noteId == e.noteId) {  // released before it could start
            hasPending_[l] = 0;
            --live_;
            ++stats_.droppedNotes;
            found = true;
          }
        if (!found) ++stats_.unmatchedEvents;
        break;
      }
      case NoteEventKind::Pitch: {
        ++stats_.pitchEvents;
        if (!(e.hz > 0.0f) || !std::isfinite(e.hz)) {
          ++stats_.unmatchedEvents;
          break;
        }
        const uint32_t lane = findNote(e.noteId, true);
        if (lane != kNoSlot) {
          addOp(frame, lane, OpKind::Pitch, e);
          noteHz_[lane] = e.hz;
          break;
        }
        bool found = false;
        for (uint32_t l = 0; l < lanes_ && !found; ++l)
          if (hasPending_[l] && pending_[l].noteId == e.noteId) {
            pending_[l].hz = e.hz;
            if (e.flags & kNoteEventRetune) {
              pending_[l].ratio = e.ratio;
              pending_[l].harmonic = e.harmonic;
              pending_[l].degree = e.degree;
              pending_[l].equave = e.equave;
              pending_[l].tuning = e.tuning;
            }
            found = true;
          }
        if (!found) ++stats_.unmatchedEvents;
        break;
      }
      case NoteEventKind::Gain: {  // T7.1
        ++stats_.gainEvents;
        const uint32_t lane = findNote(e.noteId, true);
        if (lane != kNoSlot) {
          if (e.flags & kNoteEventIfSynced) {  // T7.7: decided at the block's end; the lane's later ops wait with it
            floor_[lane] = curFrames_;
            conditional_ = true;
          }
          addOp(frame, lane, OpKind::Gain, e);
          break;
        }
        if (e.flags & kNoteEventIfSynced) {  // a deferred note is no party to a Sync
          ++stats_.skippedGains;
          break;
        }
        bool found = false;
        for (uint32_t l = 0; l < lanes_ && !found; ++l)
          if (hasPending_[l] && pending_[l].noteId == e.noteId) {  // a deferred note starts at the target
            pending_[l].gain = e.gain;
            found = true;
          }
        if (!found) ++stats_.unmatchedEvents;
        break;
      }
      case NoteEventKind::Pressure:  // VP.10b: no lane op (see voices.h "voice.pressure")
      case NoteEventKind::Timbre: {
        ++stats_.expressionEvents;
        const uint32_t d = e.kind == NoteEventKind::Timbre ? 1u : 0u;
        const float v = unitExpr(e.gain);
        const uint32_t lane = findNote(e.noteId, true);
        if (lane != kNoSlot) {
          setExpr(lane, d, v, clock_ + frame, e.rampFrames);
          break;
        }
        bool found = false;
        for (uint32_t l = 0; l < lanes_ && !found; ++l)
          if (hasPending_[l] && pending_[l].noteId == e.noteId) {  // a deferred note starts at the target
            pendExpr_[2 * static_cast<size_t>(l) + d] = v;
            found = true;
          }
        if (!found) ++stats_.unmatchedEvents;
        break;
      }
      case NoteEventKind::Sync:  // T7.7: done at the end of the block (resolveSyncs); budget ≤ the list's capacity
        syncs_[numSyncs_++] = {e.noteId, e.sourceNoteId, false};
        break;
      case NoteEventKind::AllNotesOff:
        for (uint32_t l = 0; l < lanes_; ++l) {
          if (hasPending_[l]) {  // a deferred note released before it could start
            hasPending_[l] = 0;
            --live_;
            ++stats_.droppedNotes;
          }
          if (status_[l] != LaneStatus::Held) continue;
          addOp(frame, l, OpKind::Release, e);
          setStatus(l, LaneStatus::Released);
          releaseTime_[l] = clock_ + frame;
          silentFrames_[l] = 0;
        }
        break;
      case NoteEventKind::AllSoundOff:
        for (uint32_t l = 0; l < lanes_; ++l) {
          if (hasPending_[l]) {
            hasPending_[l] = 0;
            --live_;
          }
          if (status_[l] != LaneStatus::Held && status_[l] != LaneStatus::Released) continue;
          addOp(frame, l, OpKind::Fade, e);
          setStatus(l, LaneStatus::Fading);
          fadeEnd_[l] = clock_ + frame + fadeFrames_;
          --live_;
        }
        break;
    }
  }
}

void VoiceEngine::resetLaneState(uint32_t lane) noexcept {  // RT-safe
  VoiceBinding* const bs[2] = {b_, fade_};  // both images while a hot-swap crossfade runs
  for (VoiceBinding* b : bs) {
    if (b == nullptr || b->voiceState == nullptr) continue;
    uint32_t* block = reinterpret_cast<uint32_t*>(b->voiceState + static_cast<size_t>(lane >> 3) * b->voiceStateStride);
    const uint32_t* tmpl = b->stateTemplate.data();
    const uint32_t l = lane & 7u;
    for (const VoiceBinding::Span& sp : b->resetSpans)
      for (uint32_t w = sp.firstWord + l; w < sp.firstWord + sp.numWords; w += 8) block[w] = tmpl[w];
    for (const VoiceBinding::DelaySpan& d : b->delays)  // the ring reads 0 before the current write position
      block[d.firstWord + kDlStart + l] = block[d.firstWord + kDlWritePos];
    if (b->sideState != nullptr) {  // TX.smooth-fix1: the lane's param ramps start afresh (at their new values)
      uint32_t* side = reinterpret_cast<uint32_t*>(b->sideState + static_cast<size_t>(lane >> 3) * b->sideStride);
      const uint32_t* st = b->sideTemplate.data();
      for (const VoiceBinding::Span& sp : b->sideSpans)
        for (uint32_t w = sp.firstWord + l; w < sp.firstWord + sp.numWords; w += 8) side[w] = st[w];
    }
  }
  startMask_[lane >> 3] |= 1u << (lane & 7u);  // the image runs this group's ramps this block (VoiceGroupIO)
}

// The gate and gain part of renderSegment (from < to); inlined into it (and into renderGroup).
__forceinline void VoiceEngine::renderLevel(uint32_t lane, uint32_t from, uint32_t to, const uint32_t* fill) noexcept {  // RT-safe
  auto same = [&](float v, int k) { return std::bit_cast<uint32_t>(v) == fill[k]; };
  const uint32_t g = lane >> 3, l = lane & 7u;
  float* gate = audioSig_.data() + (static_cast<size_t>(g) * kAudioSignals + 2) * groupStride_;
  float* gain = gainBuf_.data() + static_cast<size_t>(g) * groupStride_;
  const float gm = gateMask_[lane];
  if (!same(gm, 2))
    for (uint32_t f = from; f < to; ++f) gate[f * 8 + l] = gm;
  // Lane gain = steal fade × note gain (T7.1). The common lane has neither a fade nor a gain ramp: constant.
  if (fadeLeft_[lane] > 0) {
    uint32_t left = fadeLeft_[lane];
    const float* tab = fadeTable_.data() + fadeFrames_;  // tab[-left]: the fade `left` frames before the end
    if (gainRampLeft_[lane] == 0) {
      const float from0 = static_cast<float>(noteGain_[lane]);
      for (uint32_t f = from; f < to; ++f) {
        gain[f * 8 + l] = from0 * tab[-static_cast<int32_t>(left)];
        if (left > 0) --left;
      }
      laneGain_[lane] = from0 * tab[-static_cast<int32_t>(left)];
    } else {
      double ng = noteGain_[lane];
      uint32_t gl = gainRampLeft_[lane];
      for (uint32_t f = from; f < to; ++f) {
        gain[f * 8 + l] = static_cast<float>(ng) * tab[-static_cast<int32_t>(left)];
        if (left > 0) --left;
        if (gl > 0) ng = --gl == 0 ? static_cast<double>(gainTarget_[lane]) : ng + gainStep_[lane];
      }
      noteGain_[lane] = ng;
      gainRampLeft_[lane] = gl;
      laneGain_[lane] = static_cast<float>(ng) * tab[-static_cast<int32_t>(left)];
    }
    fadeLeft_[lane] = left;
    if (left == 0) {  // faded out: the lane stays at 0 until it is freed (at the end of this block)
      noteGain_[lane] = 0.0;
      gainRampLeft_[lane] = 0;
    }
  } else if (gainRampLeft_[lane] > 0) {
    double ng = noteGain_[lane];
    uint32_t gl = gainRampLeft_[lane];
    for (uint32_t f = from; f < to; ++f) {
      gain[f * 8 + l] = static_cast<float>(ng);
      if (gl > 0) ng = --gl == 0 ? static_cast<double>(gainTarget_[lane]) : ng + gainStep_[lane];
    }
    noteGain_[lane] = ng;
    gainRampLeft_[lane] = gl;
    laneGain_[lane] = static_cast<float>(ng);
  } else if (const float v = laneGain_[lane]; !same(v, 3)) {
    for (uint32_t f = from; f < to; ++f) gain[f * 8 + l] = v;
  }
}

// Writes lane `lane`'s hz, cents, gate and gain for frames [from, to), advancing glides, gain ramps and fades. A constant
// field equal (bit for bit) to the block's vector fill (`fill`: hz, cents, gate, gain) is already in place.
void VoiceEngine::renderSegment(uint32_t lane, uint32_t from, uint32_t to, const uint32_t* fill) noexcept {  // RT-safe
  if (from >= to) return;
  auto same = [&](float v, int k) { return std::bit_cast<uint32_t>(v) == fill[k]; };
  const uint32_t g = lane >> 3, l = lane & 7u;
  float* a = audioSig_.data() + static_cast<size_t>(g) * kAudioSignals * groupStride_;
  float* hz = a;
  float* cents = a + groupStride_;
  if (rampLeft_[lane] == 0) {
    const float h = static_cast<float>(hz_[lane]), c = static_cast<float>(cents_[lane]);
    if (!same(h, 0))
      for (uint32_t f = from; f < to; ++f) hz[f * 8 + l] = h;
    if (!same(c, 1))
      for (uint32_t f = from; f < to; ++f) cents[f * 8 + l] = c;
  } else if (const RampShape shape = shaped_[lane].shape; shape != RampShape::Linear) {  // AP.3: one loop per shape
    switch (shape) {
      case RampShape::Exponential: renderShaped<RampShape::Exponential>(lane, from, to, hz + l, cents + l); break;
      case RampShape::SCurve: renderShaped<RampShape::SCurve>(lane, from, to, hz + l, cents + l); break;
      default: renderShaped<RampShape::Overshoot>(lane, from, to, hz + l, cents + l); break;
    }
  } else {
    double h = hz_[lane], c = cents_[lane];
    uint32_t left = rampLeft_[lane];
    for (uint32_t f = from; f < to; ++f) {
      hz[f * 8 + l] = static_cast<float>(h);
      cents[f * 8 + l] = static_cast<float>(c);
      if (left > 0) {
        if (--left == 0) {
          h = hzTarget_[lane];
          c = centsTarget_[lane];
        } else {
          h *= hzMul_[lane];
          c += centsStep_[lane];
        }
      }
    }
    hz_[lane] = h;
    cents_[lane] = c;
    rampLeft_[lane] = left;
  }
  renderLevel(lane, from, to, fill);
}

// AP.3: a shaped glide (not Linear) over frames [from, to) of lane `lane` (hz / cents point at its lane column).
// The value written at a frame is the one before advancing, as in the linear walk: frame `frame` of the Pitch event
// reads c0, frame + len the target exactly. OP.9: this per-lane walk renders the blocks in which the group has ops;
// the others go through renderGlideRows, the same operations on eight lanes (2^x: glideExp2 in both, so a frame
// has the same bits whichever walk renders it).
template <RampShape S>
void VoiceEngine::renderShaped(uint32_t lane, uint32_t from, uint32_t to, float* hz, float* cents) noexcept {  // RT-safe
  ShapedRamp& r = shaped_[lane];
  // Locals: MSVC assumes the float stores may alias every member, so nothing it reads per sample lives in memory.
  const double c0 = r.c0, dc = r.dc, hz0 = r.hz0, a = r.a, em = r.em, k1200 = glideK(r.dc);
  const double invLen = 1.0 / static_cast<double>(r.len);
  const uint32_t len = r.len;
  double h = hz_[lane], c = cents_[lane], ex = r.e;
  uint32_t left = rampLeft_[lane];
  uint32_t f = from;
  for (; f < to && left > 1; ++f) {  // inside the glide
    hz[f * 8] = static_cast<float>(h);
    cents[f * 8] = static_cast<float>(c);
    --left;
    double s;
    if constexpr (S == RampShape::Exponential) {
      ex *= em;
      s = (1.0 - ex) * a;
    } else {
      const double u = static_cast<double>(len - left) * invLen;
      if constexpr (S == RampShape::SCurve) s = rampSCurve(u);  // AP.10: the shared kernels (note_events.h)
      else s = rampOvershoot(u, a);
    }
    c = c0 + dc * s;
    h = hz0 * glideExp2(k1200 * s);
  }
  if (f < to && left == 1) {  // the last glide frame; the target exactly from the next one on
    hz[f * 8] = static_cast<float>(h);
    cents[f * 8] = static_cast<float>(c);
    ++f;
    left = 0;
    h = hzTarget_[lane];
    c = centsTarget_[lane];
  }
  const float hf = static_cast<float>(h), cf = static_cast<float>(c);
  for (; f < to; ++f) {
    hz[f * 8] = hf;
    cents[f * 8] = cf;
  }
  r.e = ex;
  hz_[lane] = h;
  cents_[lane] = c;
  rampLeft_[lane] = left;
}

// OP.9: the glides of group g over the whole block as rows: 8 lanes per frame (two vectors of doubles) and one
// aligned store per signal and frame, instead of a walk and a strided store per lane. For a group WITHOUT ops this
// block (renderGroup); the lanes that hold are constants in the same rows. Each lane's arithmetic is
// renderSegment's / renderShaped's, operation for operation, so a frame has the same bits whichever walk renders
// it, at any block size; the target exactly after a glide's last frame.
void VoiceEngine::renderGlideRows(uint32_t g, uint32_t frames, float* hz, float* cents) noexcept {  // RT-safe
  const uint32_t l0 = g * 8;
  const double on = std::bit_cast<double>(~uint64_t{0});
  for (uint32_t f = 0; f < frames;) {
    // A run: up to the first glide end in the group (then that lane holds its target and the rest go on).
    GlideLanes L;
    uint32_t n = frames - f, shapes = 0;
    for (uint32_t l = 0; l < 8; ++l) {
      const uint32_t lane = l0 + l, left = rampLeft_[lane];
      const ShapedRamp& r = shaped_[lane];
      const bool lin = left != 0 && r.shape == RampShape::Linear, shaped = left != 0 && !lin;
      const bool expo = shaped && r.shape == RampShape::Exponential;
      L.h[l] = hz_[lane];
      L.c[l] = cents_[lane];
      L.m[l] = lin ? hzMul_[lane] : 1.0;
      L.st[l] = lin ? centsStep_[lane] : 0.0;
      L.c0[l] = shaped ? r.c0 : cents_[lane];
      L.dc[l] = shaped ? r.dc : 0.0;
      L.hz0[l] = shaped ? r.hz0 : hz_[lane];
      L.k[l] = shaped ? glideK(r.dc) : 0.0;
      L.a[l] = shaped ? r.a : 0.0;
      L.inv[l] = shaped ? 1.0 / static_cast<double>(r.len) : 0.0;
      L.j[l] = shaped ? static_cast<double>(r.len - left) : 0.0;
      L.ex[l] = expo ? r.e : 1.0;
      L.em[l] = expo ? r.em : 1.0;
      L.isLin[l] = lin ? on : 0.0;
      L.isExp[l] = expo ? on : 0.0;
      L.isOver[l] = shaped && r.shape == RampShape::Overshoot ? on : 0.0;
      L.isShaped[l] = shaped ? on : 0.0;
      if (left != 0) {
        n = std::min(n, left);
        shapes |= 1u << static_cast<uint32_t>(r.shape);
      }
    }
    float* ph = hz + static_cast<size_t>(f) * 8;
    float* pc = cents + static_cast<size_t>(f) * 8;
    switch (shapes) {  // one loop per shape (no per-sample switch); a holding group: the Linear loop with m = 1
      case 0:
      case 1u << static_cast<uint32_t>(RampShape::Linear): glideRows<RampShape::Linear>(L, ph, pc, n); break;
      case 1u << static_cast<uint32_t>(RampShape::Exponential): glideRows<RampShape::Exponential>(L, ph, pc, n); break;
      case 1u << static_cast<uint32_t>(RampShape::SCurve): glideRows<RampShape::SCurve>(L, ph, pc, n); break;
      case 1u << static_cast<uint32_t>(RampShape::Overshoot): glideRows<RampShape::Overshoot>(L, ph, pc, n); break;
      default: glideRowsMixed(L, ph, pc, n); break;
    }
    for (uint32_t l = 0; l < 8; ++l) {
      const uint32_t lane = l0 + l, left = rampLeft_[lane];
      if (left == 0) continue;
      if (left == n) {  // its last glide frame is written: the target from the next one on
        hz_[lane] = hzTarget_[lane];
        cents_[lane] = centsTarget_[lane];
      } else {
        hz_[lane] = L.h[l];
        cents_[lane] = L.c[l];
        if (shaped_[lane].shape == RampShape::Exponential) shaped_[lane].e = L.ex[l];
      }
      rampLeft_[lane] = left - n;
    }
    f += n;
  }
}

// OP.9: likewise the note-gain ramps of a group without ops and without a steal fade (renderLevel's walk
// `ng += step`, the target at the end; a lane that holds reads its lane gain: + 0 is exact, a gain is never −0).
void VoiceEngine::renderGainRows(uint32_t g, uint32_t frames, float* gain) noexcept {  // RT-safe
  const uint32_t l0 = g * 8;
  for (uint32_t f = 0; f < frames;) {
    alignas(32) double ng[8], step[8];
    uint32_t n = frames - f;
    for (uint32_t l = 0; l < 8; ++l) {
      const uint32_t lane = l0 + l, left = gainRampLeft_[lane];
      ng[l] = left != 0 ? noteGain_[lane] : static_cast<double>(laneGain_[lane]);
      step[l] = left != 0 ? gainStep_[lane] : 0.0;
      if (left != 0) n = std::min(n, left);
    }
    __m256d v0 = _mm256_load_pd(ng), v1 = _mm256_load_pd(ng + 4);
    const __m256d s0 = _mm256_load_pd(step), s1 = _mm256_load_pd(step + 4);
    float* p = gain + static_cast<size_t>(f) * 8;
    for (uint32_t i = 0; i < n; ++i, p += 8) {
      storeRow(p, v0, v1);
      v0 = _mm256_add_pd(v0, s0);
      v1 = _mm256_add_pd(v1, s1);
    }
    _mm256_store_pd(ng, v0);
    _mm256_store_pd(ng + 4, v1);
    for (uint32_t l = 0; l < 8; ++l) {
      const uint32_t lane = l0 + l, left = gainRampLeft_[lane];
      if (left == 0) continue;
      noteGain_[lane] = left == n ? static_cast<double>(gainTarget_[lane]) : ng[l];
      gainRampLeft_[lane] = left - n;
      laneGain_[lane] = static_cast<float>(noteGain_[lane]);
    }
    f += n;
  }
}

void VoiceEngine::applyOp(const LaneOp& op, bool writeTrigger) noexcept {  // RT-safe
  const uint32_t lane = op.lane;
  const NoteEvent& e = op.ev;
  switch (op.kind) {
    case OpKind::Start:
    case OpKind::Retrigger: {
      hz_[lane] = e.hz;
      cents_[lane] = 1200.0 * std::log2(static_cast<double>(e.hz) / cfg_.referenceHz);
      rampLeft_[lane] = 0;
      gateMask_[lane] = kTrueMask;
      laneGain_[lane] = cleanGain(e.gain);
      noteGain_[lane] = laneGain_[lane];
      gainRampLeft_[lane] = 0;
      fadeLeft_[lane] = 0;
      velocity_[lane] = unitVelocity(e.velocity);
      release_[lane] = 0.0f;
      ratio_[lane] = e.ratio;
      harmonic_[lane] = e.harmonic;
      unison_[lane] = static_cast<float>(e.unisonCount);
      index_[lane] = static_cast<float>(e.unisonIndex);
      degree_[lane] = e.degree;
      equave_[lane] = e.equave;
      tuning_[lane] = e.tuning;
      onsetHz_[lane] = e.hz;
      onsetDegree_[lane] = e.noteDegree;
      onsetKey_[lane] = static_cast<float>(e.key);
      if (writeTrigger) {
        float* trig = audioSig_.data() + (static_cast<size_t>(lane >> 3) * kAudioSignals + 3) * groupStride_;
        trig[op.frame * 8 + (lane & 7u)] = kTrueMask;
      }
      break;
    }
    case OpKind::Release:
      gateMask_[lane] = 0.0f;
      release_[lane] = unitVelocity(e.velocity);
      break;
    case OpKind::Pitch: {
      const double target = e.hz;
      const double tc = 1200.0 * std::log2(target / cfg_.referenceHz);
      if (e.rampFrames == 0 || !(hz_[lane] > 0.0)) {
        hz_[lane] = target;
        cents_[lane] = tc;
        rampLeft_[lane] = 0;
      } else {
        const double r = static_cast<double>(e.rampFrames);
        ShapedRamp& sr = shaped_[lane];
        sr.shape = e.rampShape < static_cast<uint8_t>(RampShape::Count) ? static_cast<RampShape>(e.rampShape)
                                                                          : RampShape::Linear;
        const double bend = static_cast<double>(static_cast<int8_t>(e.rampBend));
        if (sr.shape == RampShape::Exponential && bend == 0.0) sr.shape = RampShape::Linear;  // k = 0
        if (sr.shape == RampShape::Linear) {
          hzMul_[lane] = std::pow(target / hz_[lane], 1.0 / r);
          centsStep_[lane] = (tc - cents_[lane]) / r;
        } else {
          sr.c0 = cents_[lane];
          sr.dc = tc - sr.c0;
          sr.hz0 = hz_[lane];
          sr.len = e.rampFrames;
          if (sr.shape == RampShape::Exponential) {
            const double k = bend / 16.0;
            sr.a = 1.0 / (1.0 - std::exp(-k));
            sr.em = std::exp(-k / r);
            sr.e = 1.0;
          } else {
            sr.a = rampOvershootA(static_cast<int8_t>(e.rampBend));
          }
        }
        hzTarget_[lane] = e.hz;
        centsTarget_[lane] = tc;
        rampLeft_[lane] = e.rampFrames;
      }
      if (e.flags & kNoteEventRetune) {  // T2.6-fix3: the note's pitch identity changed too (a re-resolved note)
        ratio_[lane] = e.ratio;
        harmonic_[lane] = e.harmonic;
        degree_[lane] = e.degree;
        equave_[lane] = e.equave;
        tuning_[lane] = e.tuning;
        unison_[lane] = static_cast<float>(e.unisonCount);  // T7.3: a JI object's unison classes at its start
        index_[lane] = static_cast<float>(e.unisonIndex);
      }
      break;
    }
    case OpKind::Gain: {  // T7.1: the note gain steps, or ramps linearly from its current value
      const float target = cleanGain(e.gain);
      if (e.rampFrames == 0) {
        noteGain_[lane] = target;
        gainRampLeft_[lane] = 0;
        if (fadeLeft_[lane] == 0) laneGain_[lane] = target;
      } else {
        gainStep_[lane] = (static_cast<double>(target) - noteGain_[lane]) / static_cast<double>(e.rampFrames);
        gainTarget_[lane] = target;
        gainRampLeft_[lane] = e.rampFrames;
      }
      break;
    }
    case OpKind::Fade:  // the note gain × a raised cosine from 1 to 0 over fadeFrames_ (tab[0] = 1 at this frame)
      fadeLeft_[lane] = laneGain_[lane] > 0.0f || gainRampLeft_[lane] > 0 ? fadeFrames_ : 0u;
      if (fadeLeft_[lane] == 0) noteGain_[lane] = 0.0;  // a parked voice: nothing to fade
      break;
    case OpKind::Nop: break;  // T7.7: a conditional Gain step whose Syncs did not all succeed
  }
}

// VP.10b: per-note expression (voices.h "voice.pressure").
void VoiceEngine::setExpr(uint32_t lane, uint32_t d, float value, int64_t t, uint32_t rampFrames) noexcept {  // RT-safe
  const size_t i = static_cast<size_t>(lane) * 2 + d;
  exprFrom_[i] = rampFrames != 0 ? exprAt(lane, d, t) : value;
  exprTo_[i] = value;
  exprT0_[i] = t;
  exprLen_[i] = rampFrames;
  exprDirty_[lane >> 3] = 1;
  exprActive_ = true;
}

void VoiceEngine::resetExpr(uint32_t lane, float pressure, float timbre) noexcept {  // RT-safe
  const size_t i = static_cast<size_t>(lane) * 2;
  const bool same = exprLen_[i] == 0 && exprLen_[i + 1] == 0 && exprTo_[i] == pressure && exprTo_[i + 1] == timbre;
  exprFrom_[i] = exprTo_[i] = pressure;
  exprFrom_[i + 1] = exprTo_[i + 1] = timbre;
  exprLen_[i] = exprLen_[i + 1] = 0;
  if (same) return;  // already there: no row to write
  exprDirty_[lane >> 3] = 1;
  exprActive_ = true;
}

void VoiceEngine::copyExpr(uint32_t from, uint32_t to) noexcept {  // RT-safe
  for (uint32_t d = 0; d < 2; ++d) {
    const size_t a = static_cast<size_t>(from) * 2 + d, b = static_cast<size_t>(to) * 2 + d;
    exprFrom_[b] = exprFrom_[a];
    exprTo_[b] = exprTo_[a];
    exprT0_[b] = exprT0_[a];
    exprLen_[b] = exprLen_[a];
  }
  exprDirty_[to >> 3] = 1;
  exprActive_ = true;
}

// The group's voice.pressure / voice.timbre rows at engine time t (the block's end); notes whether a ramp runs on.
void VoiceEngine::writeExprParams(uint32_t g, int64_t t) noexcept {  // RT-safe
  float* p = paramSig_.data() + static_cast<size_t>(g) * kParamSignals * 8;
  bool ramp = false;
  for (uint32_t l = 0; l < 8; ++l) {
    const uint32_t lane = g * 8 + l;
    const size_t i = static_cast<size_t>(lane) * 2;
    p[96 + l] = exprAt(lane, 0, t);
    p[104 + l] = exprAt(lane, 1, t);
    ramp = ramp || t < exprT0_[i] + static_cast<int64_t>(exprLen_[i]) ||
           t < exprT0_[i + 1] + static_cast<int64_t>(exprLen_[i + 1]);
  }
  exprDirty_[g] = 0;
  exprRamp_[g] = ramp ? 1 : 0;
}

void VoiceEngine::renderGroup(uint32_t g, uint32_t frames) noexcept {  // RT-safe
  float* a = audioSig_.data() + static_cast<size_t>(g) * kAudioSignals * groupStride_;
  float* gain = gainBuf_.data() + static_cast<size_t>(g) * groupStride_;
  const uint32_t l0 = g * 8;
  // 1. Every lane's start-of-block values over the whole block (final for lanes without changes).
  alignas(32) float hv[8], cv[8], gv[8], av[8];
  for (uint32_t l = 0; l < 8; ++l) {
    hv[l] = static_cast<float>(hz_[l0 + l]);
    cv[l] = static_cast<float>(cents_[l0 + l]);
    gv[l] = gateMask_[l0 + l];
    av[l] = laneGain_[l0 + l];
  }
  const __m256 h = _mm256_load_ps(hv), c = _mm256_load_ps(cv), gt = _mm256_load_ps(gv), gn = _mm256_load_ps(av);
  const __m256 z = _mm256_setzero_ps();
  // OP.9: without ops in the block, the group's glides and note-gain ramps are walked as rows (8 lanes per frame)
  // and write every frame of their signals themselves. (A steal fade keeps the gain per lane: its table.)
  uint32_t glides = 0, gainRamps = 0, fades = 0;
  for (uint32_t l = 0; l < 8; ++l) {
    glides |= rampLeft_[l0 + l];
    gainRamps |= gainRampLeft_[l0 + l];
    fades |= fadeLeft_[l0 + l];
  }
  const bool noOps = opBegin_[l0] == opBegin_[l0 + 8];
  const bool pitchRows = noOps && glides != 0, gainRows = noOps && gainRamps != 0 && fades == 0;
  // The gate, trigger and gain rows are constants (gate and gain the lanes' values, trigger 0) over a block without
  // ops, gain ramps and fades. A group that only glides keeps them from block to block: they are written again only
  // when one of them was not such a constant last block, or holds other values (levelFrames_ / levelFill_).
  const bool levelConst = noOps && (gainRamps | fades) == 0;
  float* lf = levelFill_.data() + static_cast<size_t>(g) * 16;
  auto sameBits = [](const float* p, __m256 v) noexcept {
    return _mm256_movemask_epi8(_mm256_cmpeq_epi32(_mm256_castps_si256(_mm256_loadu_ps(p)), _mm256_castps_si256(v))) == -1;
  };
  const bool levelKept = levelConst && levelFrames_[g] >= frames && sameBits(lf, gt) && sameBits(lf + 8, gn);
  if (!levelKept) {
    for (uint32_t f = 0; f < frames; ++f) {
      _mm256_store_ps(a + 2 * groupStride_ + f * 8, gt);
      _mm256_store_ps(a + 3 * groupStride_ + f * 8, z);
    }
    if (!gainRows)
      for (uint32_t f = 0; f < frames; ++f) _mm256_store_ps(gain + f * 8, gn);
    levelFrames_[g] = 0;
    if (levelConst) {
      _mm256_storeu_ps(lf, gt);
      _mm256_storeu_ps(lf + 8, gn);
      levelFrames_[g] = frames;
    }
  }
  if (pitchRows) {
    renderGlideRows(g, frames, a, a + groupStride_);
  } else {
    for (uint32_t f = 0; f < frames; ++f) {
      _mm256_store_ps(a + f * 8, h);
      _mm256_store_ps(a + groupStride_ + f * 8, c);
    }
  }
  if (gainRows) renderGainRows(g, frames, gain);
  // 2. Lanes with ops, glides, gain ramps or fades: segments between their op frames.
  bool changing = pitchRows || gainRows;
  for (uint32_t l = 0; l < 8; ++l) {
    const uint32_t lane = l0 + l;
    const uint32_t b = opBegin_[lane], e = opBegin_[lane + 1];
    const bool still = (rampLeft_[lane] | fadeLeft_[lane] | gainRampLeft_[lane]) == 0;
    if (b == e && still) continue;
    changing = true;
    if (noOps) {  // its glide and (without a fade in the group) its gain ramp were walked in the rows above
      if (!gainRows && (fadeLeft_[lane] | gainRampLeft_[lane]) != 0) {
        const uint32_t fl[4] = {std::bit_cast<uint32_t>(hv[l]), std::bit_cast<uint32_t>(cv[l]),
                                std::bit_cast<uint32_t>(gv[l]), std::bit_cast<uint32_t>(av[l])};
        renderLevel(lane, 0, frames, fl);
      }
      continue;
    }
    // Before its first op a lane without a glide, gain ramp or fade holds its start-of-block values: already written.
    uint32_t cursor = b < e && still ? sortedOps_[b].frame : 0u;
    const uint32_t fill[4] = {std::bit_cast<uint32_t>(hv[l]), std::bit_cast<uint32_t>(cv[l]),
                              std::bit_cast<uint32_t>(gv[l]), std::bit_cast<uint32_t>(av[l])};
    for (uint32_t i = b; i < e; ++i) {
      const LaneOp& op = sortedOps_[i];
      renderSegment(lane, cursor, op.frame, fill);
      applyOp(op);
      cursor = op.frame;
    }
    renderSegment(lane, cursor, frames, fill);
  }
  // 3. Param-rate signals: the lanes' latest values.
  float* p = paramSig_.data() + static_cast<size_t>(g) * kParamSignals * 8;
  for (uint32_t l = 0; l < 8; ++l) {
    p[l] = velocity_[l0 + l];
    p[8 + l] = release_[l0 + l];
    p[16 + l] = ratio_[l0 + l];
    p[24 + l] = harmonic_[l0 + l];
    p[32 + l] = unison_[l0 + l];
    p[40 + l] = index_[l0 + l];
    p[48 + l] = degree_[l0 + l];
    p[56 + l] = equave_[l0 + l];
    p[64 + l] = tuning_[l0 + l];
    p[72 + l] = onsetHz_[l0 + l];
    p[80 + l] = onsetDegree_[l0 + l];
    p[88 + l] = onsetKey_[l0 + l];
  }
  writeExprParams(g, clock_ + frames);  // VP.10b
  // Constant over time only if nothing changed in this block and nothing keeps changing.
  bool moving = false;
  for (uint32_t l = 0; l < 8; ++l) moving = moving || (rampLeft_[l0 + l] | fadeLeft_[l0 + l] | gainRampLeft_[l0 + l]) != 0;
  validFrames_[g] = changing ? 0u : frames;
  if (changing || moving) carryDirty_[g] = 1;
}

// Copies lane a's state words into lane b, in both images while a hot-swap crossfade runs (moveLane, resolveSyncs).
// Noise state stays with the group (the voice continues with the destination group's noise stream).
void VoiceEngine::copyLaneState(uint32_t a, uint32_t b) noexcept {  // RT-safe
  const uint32_t la = a & 7u, lb = b & 7u;
  VoiceBinding* const bs[2] = {b_, fade_};  // both images while a hot-swap crossfade runs
  for (VoiceBinding* bd : bs) {
    if (bd == nullptr || bd->voiceState == nullptr) continue;
    const uint32_t* src = reinterpret_cast<const uint32_t*>(bd->voiceState + static_cast<size_t>(a >> 3) * bd->voiceStateStride);
    uint32_t* dst = reinterpret_cast<uint32_t*>(bd->voiceState + static_cast<size_t>(b >> 3) * bd->voiceStateStride);
    for (const VoiceBinding::Span& sp : bd->moveSpans)
      for (uint32_t w = sp.firstWord; w < sp.firstWord + sp.numWords; w += 8) dst[w + lb] = src[w + la];
    if (bd->sideState != nullptr) {  // TX.smooth-fix1: its param ramps go with it
      const uint32_t* ss = reinterpret_cast<const uint32_t*>(bd->sideState + static_cast<size_t>(a >> 3) * bd->sideStride);
      uint32_t* sd = reinterpret_cast<uint32_t*>(bd->sideState + static_cast<size_t>(b >> 3) * bd->sideStride);
      for (const VoiceBinding::Span& sp : bd->sideSpans)
        for (uint32_t w = sp.firstWord; w < sp.firstWord + sp.numWords; w += 8) sd[w + lb] = ss[w + la];
    }
    for (const VoiceBinding::DelaySpan& d : bd->delays) {  // DelayState: header, [8] arrays, start[8], ring[capacity][8]
      const uint32_t* s = src + d.firstWord;
      uint32_t* t = dst + d.firstWord;
      for (uint32_t w = kDlLane; w < kDlStart; w += 8) t[w + lb] = s[w + la];
      // Only the frames a read can still reach: the last min(history, reach) written ones, re-aligned to the
      // destination's write position; older ones read 0 through start (as they did in the source).
      const uint32_t sw = s[kDlWritePos], tw = t[kDlWritePos], mask = d.capacity - 1;
      const uint32_t n = std::min(sw - s[kDlStart + la], d.reach);
      t[kDlStart + lb] = tw - n;
      for (uint32_t i = 0; i < n; ++i) t[kDlRing + ((tw - n + i) & mask) * 8 + lb] = s[kDlRing + ((sw - n + i) & mask) * 8 + la];
    }
  }
}

// Moves the voice in lane a to the free lane b (other group): its state words, then the engine's per-lane state.
void VoiceEngine::moveLane(uint32_t a, uint32_t b) noexcept {  // RT-safe
  copyLaneState(a, b);
  noteId_[b] = noteId_[a];
  startTime_[b] = startTime_[a];
  releaseTime_[b] = releaseTime_[a];
  fadeEnd_[b] = fadeEnd_[a];
  noteHz_[b] = noteHz_[a];
  choke_[b] = choke_[a];
  level_[b] = level_[a];
  silentFrames_[b] = silentFrames_[a];
  doneTail_[b] = doneTail_[a];
  hasPending_[b] = hasPending_[a];
  pending_[b] = pending_[a];
  hz_[b] = hz_[a];
  cents_[b] = cents_[a];
  hzMul_[b] = hzMul_[a];
  centsStep_[b] = centsStep_[a];
  hzTarget_[b] = hzTarget_[a];
  centsTarget_[b] = centsTarget_[a];
  rampLeft_[b] = rampLeft_[a];
  shaped_[b] = shaped_[a];
  gateMask_[b] = gateMask_[a];
  laneGain_[b] = laneGain_[a];
  fadeLeft_[b] = fadeLeft_[a];
  noteGain_[b] = noteGain_[a];
  gainStep_[b] = gainStep_[a];
  gainTarget_[b] = gainTarget_[a];
  gainRampLeft_[b] = gainRampLeft_[a];
  velocity_[b] = velocity_[a];
  release_[b] = release_[a];
  ratio_[b] = ratio_[a];
  harmonic_[b] = harmonic_[a];
  unison_[b] = unison_[a];
  index_[b] = index_[a];
  degree_[b] = degree_[a];
  equave_[b] = equave_[a];
  tuning_[b] = tuning_[a];
  onsetHz_[b] = onsetHz_[a];
  onsetDegree_[b] = onsetDegree_[a];
  onsetKey_[b] = onsetKey_[a];
  copyExpr(a, b);  // VP.10b
  for (uint32_t d = 0; d < 2; ++d) pendExpr_[2 * static_cast<size_t>(b) + d] = pendExpr_[2 * static_cast<size_t>(a) + d];
  resetExpr(a);
  setStatus(b, status_[a]);
  setStatus(a, LaneStatus::Free);
  hasPending_[a] = 0;
  hz_[a] = idleHz_;
  cents_[a] = 0.0;
  rampLeft_[a] = 0;
  gateMask_[a] = 0.0f;
  laneGain_[a] = 0.0f;
  fadeLeft_[a] = 0;
  noteGain_[a] = 0.0;
  gainRampLeft_[a] = 0;
  level_[a] = 0.0f;
  if (lastLane_ == a) lastLane_ = b;
  carryDirty_[a >> 3] = 1;
  carryDirty_[b >> 3] = 1;
  ++stats_.voiceMoves;
}

// When the occupied groups exceed ceil(occupied lanes / 8), empties the least occupied group into free lanes of the
// fullest other groups (they always have room then). At most one group per block.
void VoiceEngine::compact() noexcept {  // RT-safe
  uint32_t occupied = 0, used = 0, src = kNoSlot;
  for (uint32_t g = 0; g < groups_; ++g) {
    if (laneMask_[g] == 0) continue;
    ++occupied;
    used += groupCount_[g];
    if (src == kNoSlot || groupCount_[g] <= groupCount_[src]) src = g;
  }
  if (occupied <= (used + 7) / 8 || numCarry_ > 0) return;
  const uint32_t budget = cfg_.moveBudgetFrames - std::min(moveUsed_, cfg_.moveBudgetFrames);  // T7.7: after the Syncs
  // Ring budget (M9): the source group's moves must fit moveBudgetFrames; else try the next least occupied group
  // that fits (moving it still frees a group), else skip this block.
  auto groupCost = [&](uint32_t g) {
    uint64_t c = 0;
    for (uint32_t m = laneMask_[g]; m != 0; m &= m - 1) c += moveCost(g * 8 + static_cast<uint32_t>(std::countr_zero(m)));
    return c;
  };
  if (!(b_ != nullptr && b_->delays.empty() && (fade_ == nullptr || fade_->delays.empty())) &&
      groupCost(src) > budget) {
    src = kNoSlot;
    for (uint32_t g = 0; g < groups_; ++g)
      if (laneMask_[g] != 0 && (src == kNoSlot || groupCount_[g] < groupCount_[src]) && groupCost(g) <= budget)
        src = g;
    if (src == kNoSlot) {
      ++stats_.skippedMoves;
      return;
    }
  }
  for (uint32_t m = laneMask_[src]; m != 0; m &= m - 1) {
    uint32_t dst = kNoSlot;
    for (uint32_t g = 0; g < groups_; ++g)
      if (g != src && laneMask_[g] != 0 && groupCount_[g] < 8 && (dst == kNoSlot || groupCount_[g] > groupCount_[dst])) dst = g;
    if (dst == kNoSlot) return;  // cannot happen (see above); stay consistent if it does
    moveLane(src * 8 + static_cast<uint32_t>(std::countr_zero(m)),
             dst * 8 + static_cast<uint32_t>(std::countr_zero(~laneMask_[dst] & 0xFFu)));
  }
}

// T7.7 (note_events.h "Sync"), at the end of a block: every Sync of the block copies its source's lane into the
// note's lane, within the ring budget; then the conditional Gain steps waiting in the carry list are kept if a Sync
// from their source succeeded and none was refused, else turned into no-ops.
void VoiceEngine::resolveSyncs() noexcept {  // RT-safe
  for (uint32_t i = 0; i < numSyncs_; ++i) {
    PendingSync& s = syncs_[i];
    const uint32_t lane = findNote(s.noteId, true), src = findNote(s.source, true);
    s.ok = lane != kNoSlot && src != kNoSlot && lane != src;
    if (s.ok) {
      const uint32_t cost = moveCost(src);
      s.ok = cost <= cfg_.moveBudgetFrames - std::min(moveUsed_, cfg_.moveBudgetFrames);
      if (s.ok) moveUsed_ += cost;
    }
    if (!s.ok) {
      ++stats_.refusedSyncs;
      continue;
    }
    copyLaneState(src, lane);
    // The pitch (a running glide included) and the note-on signals: the lanes get the same inputs from here on.
    noteHz_[lane] = noteHz_[src];
    hz_[lane] = hz_[src];
    cents_[lane] = cents_[src];
    hzMul_[lane] = hzMul_[src];
    centsStep_[lane] = centsStep_[src];
    hzTarget_[lane] = hzTarget_[src];
    centsTarget_[lane] = centsTarget_[src];
    rampLeft_[lane] = rampLeft_[src];
    shaped_[lane] = shaped_[src];
    velocity_[lane] = velocity_[src];
    ratio_[lane] = ratio_[src];
    harmonic_[lane] = harmonic_[src];
    degree_[lane] = degree_[src];
    equave_[lane] = equave_[src];
    tuning_[lane] = tuning_[src];
    onsetHz_[lane] = onsetHz_[src];
    onsetDegree_[lane] = onsetDegree_[src];
    onsetKey_[lane] = onsetKey_[src];
    copyExpr(src, lane);  // VP.10b
    carryDirty_[lane >> 3] = 1;
    ++stats_.syncs;
  }
  if (conditional_) {
    for (uint32_t i = 0; i < numCarry_; ++i) {
      LaneOp& op = carry_[i];
      if (op.kind != OpKind::Gain || (op.ev.flags & kNoteEventIfSynced) == 0) continue;
      bool ok = false, refused = false;
      for (uint32_t k = 0; k < numSyncs_; ++k)
        if (syncs_[k].source == op.ev.sourceNoteId) (syncs_[k].ok ? ok : refused) = true;
      op.ev.flags = 0;
      op.ev.rampFrames = 0;  // a step
      if (ok && !refused) continue;
      op.kind = OpKind::Nop;
      ++stats_.skippedGains;
    }
  }
  numSyncs_ = 0;
  conditional_ = false;
}

void VoiceEngine::freeLane(uint32_t lane) noexcept {  // RT-safe
  const LaneStatus s = status_[lane];
  if (s == LaneStatus::Held || s == LaneStatus::Released) --live_;
  ++stats_.voicesEnded;
  if (s == LaneStatus::Fading && hasPending_[lane]) {
    setStatus(lane, LaneStatus::Pending);  // starts at frame 0 of the next block
    ++numReady_;
  } else {
    hasPending_[lane] = 0;
    setStatus(lane, LaneStatus::Free);
  }
  hz_[lane] = idleHz_;
  cents_[lane] = 0.0;
  rampLeft_[lane] = 0;
  gateMask_[lane] = 0.0f;
  laneGain_[lane] = 0.0f;
  fadeLeft_[lane] = 0;
  noteGain_[lane] = 0.0;
  gainRampLeft_[lane] = 0;
  level_[lane] = 0.0f;
  resetExpr(lane);  // VP.10b
  carryDirty_[lane >> 3] = 1;
  if (lastLane_ == lane) lastLane_ = newestLive();  // M6: voice_last moves to the newest sounding voice
}

// Σ lanes gain · out for every mixed slot of binding b, over the occupied groups (activeList_, groupsRun_).
void VoiceEngine::mixOutputs(VoiceBinding& b, uint32_t frames) noexcept {  // RT-safe
  const uint32_t* act = activeList_.data();
  const uint32_t na = groupsRun_;
  for (uint32_t i = 0; i < b.mixSlots.size(); ++i) {
    float* dst = b.mixBuf.data() + static_cast<size_t>(i) * stride_;
    const uint32_t slot = b.mixSlots[i];
    if (na == 0) {
      std::memset(dst, 0, sizeof(float) * frames);
      continue;
    }
    for (uint32_t k = 0; k < na; ++k) {
      mixOut_[k] = b.outPtr[static_cast<size_t>(act[k]) * b.numOutSlots + slot];
      mixGain_[k] = gainBuf_.data() + static_cast<size_t>(act[k]) * groupStride_;
    }
    // select(gain ≠ 0, out, 0) · gain: an idle or pre-onset lane's NaN / inf never reaches the mix (H1).
    const __m256 z = _mm256_setzero_ps();
    auto term = [z](const float* o, const float* gn, __m256 acc) noexcept {
      const __m256 g = _mm256_load_ps(gn);
      return _mm256_fmadd_ps(_mm256_and_ps(_mm256_load_ps(o), _mm256_cmp_ps(g, z, _CMP_NEQ_OQ)), g, acc);
    };
    uint32_t f = 0;
    for (; f + 8 <= frames; f += 8) {  // 8 frames: Σ over groups per frame, then one transposed horizontal sum
      __m256 acc[8];
      for (uint32_t j = 0; j < 8; ++j) acc[j] = _mm256_setzero_ps();
      for (uint32_t k = 0; k < na; ++k) {
        const float* o = mixOut_[k] + f * 8;
        const float* gn = mixGain_[k] + f * 8;
        for (uint32_t j = 0; j < 8; ++j) acc[j] = term(o + j * 8, gn + j * 8, acc[j]);
      }
      const __m256 t0 = _mm256_hadd_ps(acc[0], acc[1]), t1 = _mm256_hadd_ps(acc[2], acc[3]);
      const __m256 t2 = _mm256_hadd_ps(acc[4], acc[5]), t3 = _mm256_hadd_ps(acc[6], acc[7]);
      const __m256 u0 = _mm256_hadd_ps(t0, t1), u1 = _mm256_hadd_ps(t2, t3);
      _mm256_storeu_ps(dst + f, _mm256_add_ps(_mm256_permute2f128_ps(u0, u1, 0x20), _mm256_permute2f128_ps(u0, u1, 0x31)));
    }
    for (; f < frames; ++f) {
      __m256 acc = _mm256_setzero_ps();
      for (uint32_t k = 0; k < na; ++k) acc = term(mixOut_[k] + f * 8, mixGain_[k] + f * 8, acc);
      dst[f] = horizontalSum(acc);
    }
  }
}

// Per-lane peaks of the current binding's monitored outputs: for silence detection (groups with a released voice)
// and quietest stealing (every group).
void VoiceEngine::measure(uint32_t frames) noexcept {  // RT-safe
  const VoiceBinding& b = *b_;
  if (b.monitorSlots.empty()) return;
  const uint32_t* act = activeList_.data();
  const uint32_t na = groupsRun_;
  const __m256 absMask = _mm256_castsi256_ps(_mm256_set1_epi32(0x7FFFFFFF));
  const bool all = cfg_.steal == StealPolicy::Quietest;
  for (uint32_t k = 0; k < na; ++k) {
    const uint32_t g = act[k];
    bool released = all;
    for (uint32_t l = 0; l < 8 && !released; ++l)
      released = status_[g * 8 + l] == LaneStatus::Released || doneTail_[g * 8 + l] != 0;
    if (!released) continue;
    __m256 peak = _mm256_setzero_ps();
    const float* gn = gainBuf_.data() + static_cast<size_t>(g) * groupStride_;
    const __m256 z = _mm256_setzero_ps();
    for (uint32_t slot : b.monitorSlots) {
      const float* o = b.outPtr[static_cast<size_t>(g) * b.numOutSlots + slot];
      for (uint32_t f = 0; f < frames; ++f) {  // lanes with gain ≠ 0 only (pre-onset frames do not count)
        const __m256 m = _mm256_and_ps(absMask, _mm256_cmp_ps(_mm256_load_ps(gn + f * 8), z, _CMP_NEQ_OQ));
        peak = _mm256_max_ps(peak, _mm256_and_ps(_mm256_load_ps(o + f * 8), m));
      }
    }
    _mm256_storeu_ps(level_.data() + g * 8, peak);
  }
}

void VoiceEngine::endVoices(uint32_t frames, bool imageRan) noexcept {  // RT-safe
  const int64_t end = clock_ + frames;
  const VoiceBinding& b = *b_;
  const bool monitored = !b.monitorSlots.empty();
  const uint32_t window = std::max(silenceFrames_, b.tailFrames);  // the voice's tail rings out first (T1.x-silence)
  for (uint32_t g = 0; g < groups_; ++g) {
    if (laneMask_[g] == 0) continue;
    const float* done = imageRan && b.doneSlot != kNoSlot ? b.outPtr[static_cast<size_t>(g) * b.numOutSlots + b.doneSlot] : nullptr;
    for (uint32_t l = 0; l < 8; ++l) {
      const uint32_t lane = g * 8 + l;
      const LaneStatus s = status_[lane];
      if (s == LaneStatus::Free || s == LaneStatus::Pending || hasCarry_[lane]) continue;
      bool finished = false;
      bool doneNow = false;
      if (done != nullptr) {
        const float v = done[(frames - 1) * 8 + l];
        doneNow = std::bit_cast<uint32_t>(v) == 0xFFFFFFFFu || v > 0.5f;
      }
      if (s == LaneStatus::Fading) {
        finished = doneNow || fadeEnd_[lane] <= end;
      } else {
        if (doneNow && !doneTail_[lane]) {  // the envelope is done: end now, or let the tail ring out
          if (b.tailFrames == 0) {
            finished = true;
          } else {
            doneTail_[lane] = 1;
            silentFrames_[lane] = 0;
          }
        }
        if (!finished && (s == LaneStatus::Released || doneTail_[lane])) {
          if (monitored) {
            if (level_[lane] < silenceLevel_) {
              silentFrames_[lane] += frames;
              finished = silentFrames_[lane] >= window;
            } else {
              silentFrames_[lane] = 0;
            }
          } else if (doneTail_[lane]) {
            silentFrames_[lane] += frames;
            finished = silentFrames_[lane] >= b.tailFrames;
          } else if (b.doneSlot == kNoSlot) {
            finished = end - releaseTime_[lane] >= releaseTimeoutFrames_;
          }
        }
      }
      if (finished) freeLane(lane);
    }
  }
}

void VoiceEngine::process(ProcessContext& ctx, ProcessContext* fadeCtx) noexcept {  // RT-safe
  const uint32_t frames = ctx.frames;
  if (b_ == nullptr || frames == 0) return;
  VoiceBinding* const fade = fadeCtx != nullptr ? fade_ : nullptr;
  if (frames > maxBlock_) {  // the image refuses it (zeroed outputs, rejectedBlocks); events and voice ends still apply
    ctx.voices = nullptr;
    b_->image->process(ctx);
    for (uint32_t i = 0; i < b_->mixSlots.size(); ++i) std::memset(b_->mixBuf.data() + static_cast<size_t>(i) * stride_, 0, sizeof(float) * maxBlock_);
    if (fade != nullptr)
      for (uint32_t i = 0; i < fade->mixSlots.size(); ++i) std::memset(fade->mixBuf.data() + static_cast<size_t>(i) * stride_, 0, sizeof(float) * maxBlock_);
    skipBlock(ctx.events, frames);
    return;
  }
  numOps_ = 0;
  for (uint32_t g = 0; g < groups_; ++g) {
    groupDirty_[g] = carryDirty_[g];
    carryDirty_[g] = 0;
  }
  allocate(ctx.events, frames);
  // Bucket the ops per lane (stable: per-lane time order is kept). opBegin_ stays all zero while there are none.
  if (numOps_ > 0 || opsLastBlock_) {
    std::fill(opBegin_.begin(), opBegin_.end(), 0u);
    for (uint32_t i = 0; i < numOps_; ++i) ++opBegin_[ops_[i].lane + 1u];
    for (uint32_t l = 0; l < lanes_; ++l) opBegin_[l + 1] += opBegin_[l];
    for (uint32_t i = 0; i < numOps_; ++i) sortedOps_[opBegin_[ops_[i].lane]++] = ops_[i];
    for (uint32_t l = lanes_; l > 0; --l) opBegin_[l] = opBegin_[l - 1];
    opBegin_[0] = 0;
    opsLastBlock_ = numOps_ > 0;
  }
  uint32_t numGroups = 0, na = 0;
  for (uint32_t g = 0; g < groups_; ++g) {
    if (laneMask_[g] == 0 && !groupDirty_[g]) {
      validFrames_[g] = 0;  // not run: its buffers are irrelevant until a voice starts (which makes it dirty)
      levelFrames_[g] = 0;
    } else if (groupDirty_[g] || validFrames_[g] < frames) {
      renderGroup(g, frames);
    }
    // (BR17.I: a group still gliding after a retrigger runs its ramps as a group that started a note does.)
    const uint32_t ramps = startMask_[g] | (retrigRampFrames_[g] != 0 ? retrigRampLanes_[g] : 0u);
    b_->gio[g].laneMask = laneMask_[g];
    b_->gio[g].startMask = ramps;
    if (fade != nullptr) {
      fade->gio[g].laneMask = laneMask_[g];
      fade->gio[g].startMask = ramps;
    }
    if (laneMask_[g] != 0) {
      numGroups = g + 1;
      activeList_[na++] = g;
    }
  }
  groupsRun_ = na;
  if (exprActive_) {  // VP.10b: groups whose expression moved without a re-render
    const int64_t t = clock_ + frames;
    exprActive_ = false;
    for (uint32_t g = 0; g < groups_; ++g) {
      if ((exprDirty_[g] | exprRamp_[g]) != 0) writeExprParams(g, t);
      exprActive_ = exprActive_ || exprRamp_[g] != 0;
    }
  }
  VoiceTable& table = b_->table;
  table.numGroups = numGroups;
  table.lastGroup = lastLane_ != kNoVoice ? lastLane_ >> 3 : kNoVoice;
  table.lastLane = lastLane_ != kNoVoice ? lastLane_ & 7u : 0u;
  table.freeLanesReset = cfg_.resetOnNoteOn;  // DQ.1a
  ctx.voices = &table;
  b_->image->process(ctx);
  mixOutputs(*b_, frames);
  if (fade != nullptr) {  // hot-swap crossfade: the old image on the same voice table
    fade->table.numGroups = table.numGroups;
    fade->table.lastGroup = table.lastGroup;
    fade->table.lastLane = table.lastLane;
    fade->table.freeLanesReset = table.freeLanesReset;
    fadeCtx->frames = frames;
    fadeCtx->events = ctx.events;
    fadeCtx->voices = &fade->table;
    {
      TapWriteMute mute;  // TMM.13-fix1 L3: only the incoming image writes analysis taps during the fade
      fade->image->process(*fadeCtx);
    }
    mixOutputs(*fade, frames);
  }
  std::fill(startMask_.begin(), startMask_.end(), 0u);  // TX.smooth-fix1: the images ran their ramps for them
  for (uint32_t g = 0; g < groups_; ++g)  // BR17.I
    if (retrigRampFrames_[g] != 0) {
      retrigRampFrames_[g] = retrigRampFrames_[g] > frames ? retrigRampFrames_[g] - frames : 0u;
      if (retrigRampFrames_[g] == 0) retrigRampLanes_[g] = 0;
    }
  measure(frames);
  endVoices(frames);
  moveUsed_ = 0;
  if (numSyncs_ != 0 || conditional_) resolveSyncs();  // T7.7
  if (cfg_.compact) compact();
  clock_ += frames;
  ++stats_.blocks;
}

// An oversize block (M7): the allocator and the render state advance as if the block had played silence, so its
// note-offs are not lost (no stuck notes) and fades, glides and timeouts move on. No buffer is written; every
// group re-renders next block.
void VoiceEngine::skipBlock(const EventList* events, uint32_t frames) noexcept {  // RT-safe
  numOps_ = 0;
  allocate(events, frames);
  for (uint32_t i = 0; i < numOps_; ++i) applyOp(ops_[i], false);  // event order: time order per lane
  for (uint32_t l = 0; l < lanes_; ++l) {
    if (rampLeft_[l] > 0) {  // glides and fades end within the skipped block (its frames are not rendered)
      hz_[l] = hzTarget_[l];
      cents_[l] = centsTarget_[l];
      rampLeft_[l] = 0;
    }
    if (gainRampLeft_[l] > 0) {  // T7.1: so do gain ramps
      noteGain_[l] = gainTarget_[l];
      gainRampLeft_[l] = 0;
      laneGain_[l] = gainTarget_[l];
    }
    if (fadeLeft_[l] > 0) {
      fadeLeft_[l] = 0;
      noteGain_[l] = 0.0;
      laneGain_[l] = 0.0f;
    }
    level_[l] = 0.0f;  // the image played silence
  }
  for (uint32_t g = 0; g < groups_; ++g) {
    carryDirty_[g] = 1;
    validFrames_[g] = 0;
    levelFrames_[g] = 0;
  }
  endVoices(frames, false);
  moveUsed_ = 0;
  if (numSyncs_ != 0 || conditional_) resolveSyncs();  // T7.7
  if (cfg_.compact) compact();
  clock_ += frames;
  ++stats_.blocks;
  ++stats_.oversizeBlocks;
}

}  // namespace pq::engine
