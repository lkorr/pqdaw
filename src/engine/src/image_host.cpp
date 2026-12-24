// The shared image host (T1.x-arch2): pq/engine/image_host.h says what it does. begin(), run() (header) and the
// special-op kernels are the RT code here; the rest runs when an image is built.

#include "pq/engine/image_host.h"

#include <immintrin.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <string_view>

#include "pq/core/tap_ring.h"
#include "pq/dsp/atom_state.h"
#include "pq/dsp/atoms.h"
#include "pq/dsp/frame_table_build.h"
#include "pq/dsp/oversample.h"
#include "pq/engine/state_transfer.h"
#include "pq/graph/atoms.h"

namespace pq::engine::host {

namespace g = pq::graph;

namespace {

constexpr uint32_t kFloatAlign = 16;  // 64 bytes

uint32_t roundUp(uint32_t n, uint32_t a) noexcept { return (n + a - 1) / a * a; }

inline void splat8(float* p, float v) noexcept { _mm256_store_ps(p, _mm256_set1_ps(v)); }  // RT-safe

inline float horizontalSum(__m256 v) noexcept {  // RT-safe
  __m128 s = _mm_add_ps(_mm256_castps256_ps128(v), _mm256_extractf128_ps(v, 1));
  s = _mm_add_ps(s, _mm_movehl_ps(s, s));
  s = _mm_add_ss(s, _mm_movehdup_ps(s));
  return _mm_cvtss_f32(s);
}

// DQ.1c: horizontalSum of eight vectors at once, sum k in lane k: the same additions in the same order per vector
// (lane j + lane j+4, then pairs 0+2 and 1+3, then those two), so each lane is bit-identical to horizontalSum(v[k]).
// Frames k and k + 4 share a 128-bit half after the first step; the transpose gathers each step's operands.
inline __m256 horizontalSums8(const __m256* v) noexcept {  // RT-safe
  __m256 a[4];
  for (int k = 0; k < 4; ++k)  // [lo k + hi k | lo k+4 + hi k+4]: s_j = x_j + x_{j+4} of frames k and k + 4
    a[k] = _mm256_add_ps(_mm256_permute2f128_ps(v[k], v[k + 4], 0x20), _mm256_permute2f128_ps(v[k], v[k + 4], 0x31));
  const __m256 t0 = _mm256_unpacklo_ps(a[0], a[1]), t1 = _mm256_unpackhi_ps(a[0], a[1]);
  const __m256 t2 = _mm256_unpacklo_ps(a[2], a[3]), t3 = _mm256_unpackhi_ps(a[2], a[3]);
  const __m256 s0 = _mm256_shuffle_ps(t0, t2, 0x44), s1 = _mm256_shuffle_ps(t0, t2, 0xEE);  // s_0, s_1 of each
  const __m256 s2 = _mm256_shuffle_ps(t1, t3, 0x44), s3 = _mm256_shuffle_ps(t1, t3, 0xEE);  // s_2, s_3
  // lanes: frames 0 1 2 3 | 4 5 6 7
  return _mm256_add_ps(_mm256_add_ps(s0, s2), _mm256_add_ps(s1, s3));
}

inline __m256 laneMaskVector(uint32_t mask) noexcept {  // RT-safe: bit v → lane v all ones
  const __m256i bits = _mm256_setr_epi32(1, 2, 4, 8, 16, 32, 64, 128);
  const __m256i m = _mm256_and_si256(_mm256_set1_epi32(static_cast<int32_t>(mask)), bits);
  return _mm256_castsi256_ps(_mm256_cmpeq_epi32(m, bits));
}

inline bool maskTrue(float x) noexcept { return std::bit_cast<uint32_t>(x) != 0u; }  // RT-safe

// One frame of 8 lanes combined into acc (active lanes only).
inline float reduceFrame(const ReduceInfo& ri, const float* x, float acc, uint32_t mask, uint32_t lastLane) noexcept {
  if (ri.mode == ReduceMode::Last) return lastLane < 8 ? x[lastLane] : acc;
  if (ri.isBool) {
    if (ri.mode == ReduceMode::Lowest) {  // all
      bool all = maskTrue(acc);
      for (uint32_t m = mask; m; m &= m - 1) all = all && maskTrue(x[std::countr_zero(m)]);
      return dsp::boolMask(all);
    }
    bool any = maskTrue(acc);  // sum / highest / loudest: any
    for (uint32_t m = mask; m; m &= m - 1) any = any || maskTrue(x[std::countr_zero(m)]);
    return dsp::boolMask(any);
  }
  switch (ri.mode) {
    case ReduceMode::Sum: return acc + horizontalSum(_mm256_and_ps(_mm256_loadu_ps(x), laneMaskVector(mask)));
    case ReduceMode::Highest:
      for (uint32_t m = mask; m; m &= m - 1) {
        const float v = x[std::countr_zero(m)];
        acc = v > acc ? v : acc;
      }
      return acc;
    case ReduceMode::Lowest:
      for (uint32_t m = mask; m; m &= m - 1) {
        const float v = x[std::countr_zero(m)];
        acc = v < acc ? v : acc;
      }
      return acc;
    case ReduceMode::Loudest:
      for (uint32_t m = mask; m; m &= m - 1) {
        const float v = x[std::countr_zero(m)];
        acc = std::fabs(v) > std::fabs(acc) ? v : acc;
      }
      return acc;
    default: return acc;
  }
}

// Built-in default tables: a 2048-point sine wavetable, the identity shaper on [−1, 1], a silent one-frame sample.
// They are reached through resourceFor, which runs when an image is bound, off the audio thread (SW.B5 lint).
const dsp::WavetableView& defaultWavetable() {
  // lint-static-ok: resourceFor runs off the audio thread (above)
  static const dsp::Wavetable table = [] {
    const AlignedBuffer<float> cycle = dsp::Wavetable::basicCycle(dsp::BasicShape::Sine, 2048);
    auto t = dsp::Wavetable::build(cycle.span());
    return t ? std::move(t.value()) : dsp::Wavetable{};
  }();
  return table.view();
}
const dsp::ShaperView& defaultShaper() {
  // lint-static-ok: as defaultWavetable
  static const dsp::ShaperTable table = [] {
    const float pts[2] = {-1.0f, 1.0f};
    auto t = dsp::ShaperTable::build(pts, -1.0f, 1.0f);
    return t ? std::move(t.value()) : dsp::ShaperTable{};
  }();
  return table.view();
}
const dsp::SampleSlot& defaultSample() {  // SM.2: a slot that stays silent (nothing ever publishes into it)
  static const dsp::SampleSlot slot;  // lint-static-ok: as defaultWavetable
  return slot;
}

// TMM.2: the frame-table slot a wavetable_pos without one reads: one frame of a sine, built once per sample rate (the
// mip levels depend on it). Its tap is never read.
const dsp::FrameTableSlot* defaultFrameTableSlot(double sampleRate) {
  // lint-static-ok: (both) resourceFor runs when an image is bound, off the audio thread; a slot is never freed.
  static std::mutex m;
  static std::map<double, std::unique_ptr<dsp::FrameTableSlot>> slots;  // lint-static-ok: as m
  std::lock_guard lock(m);
  auto& slot = slots[sampleRate];
  if (!slot) {
    const AlignedBuffer<float> cycle = dsp::basicCycle(dsp::BasicCycle::Sine);
    const dsp::Keyframe k{0.0f, cycle.span()};
    dsp::FrameTableSpec spec;
    spec.keyframes = std::span<const dsp::Keyframe>(&k, 1);
    spec.denseFrames = 1;
    spec.sampleRate = std::clamp(sampleRate, 8000.0, 768000.0);
    dsp::FrameTableBuilder b;
    auto t = b.build(spec);
    if (!t.ok()) return nullptr;  // cannot happen for a valid rate
    VoiceTapConfig tc;
    tc.groups = 1;
    tc.depth = 2;
    slot = std::make_unique<dsp::FrameTableSlot>(std::make_shared<const dsp::FrameTable>(std::move(t.value())), tc);
  }
  return slot.get();
}

}  // namespace

// ---- special ops ------------------------------------------------------------------------------------------------

void broadcastKernel(const dsp::KernelArgs& a) noexcept {  // RT-safe
  const float* in = a.in[0];
  float* out = a.out[0];
  if (a.splMask & 1u) {
    const __m256 v = _mm256_set1_ps(in[0]);
    for (uint32_t f = 0; f < a.frames; ++f) _mm256_store_ps(out + f * 8, v);
    return;
  }
  for (uint32_t f = 0; f < a.frames; ++f) _mm256_store_ps(out + f * 8, _mm256_broadcast_ss(in + f));
}

void reduceKernel(const dsp::KernelArgs& a) noexcept {  // RT-safe
  const ReduceInfo& ri = *static_cast<const ReduceInfo*>(a.state);
  const uint32_t mask = ri.run->laneMask;
  const uint32_t last = ri.run->lastLane;
  if (mask == 0 && !(ri.mode == ReduceMode::Last && last < 8)) return;
  const float* in = a.in[0];
  float* out = a.out[0];
  const uint32_t inStride = ri.inPattern ? 0u : 8u;
  if (ri.outPattern) {
    const float v = reduceFrame(ri, in, out[0], mask, last);
    for (uint32_t l = 0; l < 8; ++l) out[l] = v;
    return;
  }
  const float* gain = ri.run->gain;  // per-sample lane gain (VoiceGroupIO::gain), or null
  if (ri.mode == ReduceMode::Sum && !ri.isBool) {
    const __m256 m = laneMaskVector(mask);
    if (gain != nullptr) {  // select(gain ≠ 0, x, 0) · gain: a pre-onset / idle lane's NaN never gets in
      const __m256 z = _mm256_setzero_ps();
      uint32_t f0 = 0;
      if (inStride == 8)  // DQ.1c: eight frames' lane sums at once (horizontalSums8: the same additions, the same bits)
        for (; f0 + 8 <= a.frames; f0 += 8) {
          __m256 v[8];
          for (uint32_t k = 0; k < 8; ++k) {
            const __m256 gv = _mm256_load_ps(gain + (f0 + k) * 8);
            const __m256 x = _mm256_and_ps(_mm256_loadu_ps(in + (f0 + k) * 8), _mm256_and_ps(m, _mm256_cmp_ps(gv, z, _CMP_NEQ_OQ)));
            v[k] = _mm256_mul_ps(x, gv);
          }
          _mm256_storeu_ps(out + f0, _mm256_add_ps(_mm256_loadu_ps(out + f0), horizontalSums8(v)));
        }
      for (uint32_t f = f0; f < a.frames; ++f) {
        const __m256 gv = _mm256_load_ps(gain + f * 8);
        const __m256 x = _mm256_and_ps(_mm256_loadu_ps(in + f * inStride), _mm256_and_ps(m, _mm256_cmp_ps(gv, z, _CMP_NEQ_OQ)));
        out[f] += horizontalSum(_mm256_mul_ps(x, gv));
      }
      return;
    }
    uint32_t f0 = 0;
    if (inStride == 8)  // DQ.1c: as above
      for (; f0 + 8 <= a.frames; f0 += 8) {
        __m256 v[8];
        for (uint32_t k = 0; k < 8; ++k) v[k] = _mm256_and_ps(_mm256_loadu_ps(in + (f0 + k) * 8), m);
        _mm256_storeu_ps(out + f0, _mm256_add_ps(_mm256_loadu_ps(out + f0), horizontalSums8(v)));
      }
    for (uint32_t f = f0; f < a.frames; ++f) out[f] += horizontalSum(_mm256_and_ps(_mm256_loadu_ps(in + f * inStride), m));
    return;
  }
  if (gain != nullptr && ri.mode == ReduceMode::Last) {  // the last voice only from its onset (gain ≠ 0)
    if (last >= 8) return;
    for (uint32_t f = 0; f < a.frames; ++f)
      if (gain[f * 8 + last] != 0.0f) out[f] = in[f * inStride + last];
    return;
  }
  // Highest / Lowest / Loudest and bool any / all: per frame over the lanes whose gain is ≠ 0 (PX.8: a lane that starts
  // at frame k counts from k — not from the block's start, a timing that would grow with the block —, a parked voice
  // not at all); a frame without such a lane keeps the block lane mask (the lanes' own values, as before). Their
  // comparisons skip NaN.
  if (gain != nullptr) {
    const __m256 z = _mm256_setzero_ps();
    for (uint32_t f = 0; f < a.frames; ++f) {
      const uint32_t live = mask & static_cast<uint32_t>(_mm256_movemask_ps(_mm256_cmp_ps(_mm256_load_ps(gain + f * 8), z, _CMP_NEQ_OQ)));
      out[f] = reduceFrame(ri, in + f * inStride, out[f], live != 0 ? live : mask, last);
    }
    return;
  }
  for (uint32_t f = 0; f < a.frames; ++f) out[f] = reduceFrame(ri, in + f * inStride, out[f], mask, last);
}

void sendKernel(const dsp::KernelArgs& a) noexcept {  // RT-safe
  const SendInfo& si = *static_cast<const SendInfo*>(a.state);
  const RunCtx& rc = *si.run;
  if (si.bus >= rc.numSends || rc.sends == nullptr) return;
  const SendBus& bus = rc.sends[si.bus];
  if (si.channel >= bus.numChannels || bus.channels == nullptr || bus.channels[si.channel] == nullptr) return;
  float* dst = bus.channels[si.channel];
  const float* in = a.in[0];
  if (si.lanes == 1) {
    if (si.inPattern) {
      for (uint32_t f = 0; f < a.frames; ++f) dst[f] += in[0];
    } else {
      for (uint32_t f = 0; f < a.frames; ++f) dst[f] += in[f];
    }
    return;
  }
  const __m256 m = laneMaskVector(rc.laneMask);
  const uint32_t stride = si.inPattern ? 0u : 8u;
  if (rc.gain != nullptr) {  // as voice_sum: select(gain ≠ 0, x, 0) · gain
    const __m256 z = _mm256_setzero_ps();
    for (uint32_t f = 0; f < a.frames; ++f) {
      const __m256 gv = _mm256_load_ps(rc.gain + f * 8);
      const __m256 x = _mm256_and_ps(_mm256_loadu_ps(in + f * stride), _mm256_and_ps(m, _mm256_cmp_ps(gv, z, _CMP_NEQ_OQ)));
      dst[f] += horizontalSum(_mm256_mul_ps(x, gv));
    }
    return;
  }
  for (uint32_t f = 0; f < a.frames; ++f) dst[f] += horizontalSum(_mm256_and_ps(_mm256_loadu_ps(in + f * stride), m));
}

// VP.4: one plugin call. The audio inputs are passed as they are (a constant one as a block: zeros, or the splat of
// its value), the params that changed since this image's previous block as points at offset 0 (PX.8: a cable-driven
// one also every kPluginParamStride frames).
void pluginKernel(const dsp::KernelArgs& a) noexcept {  // RT-safe
  PluginInfo& pi = *static_cast<PluginInfo*>(a.state);
  PluginCall c;
  c.frames = a.frames;
  c.ctx = pi.run->ctx;
  bool silent = true;
  const float* audio[4];
  for (uint32_t k = 0; k < 4; ++k) {
    const float* x = a.in[k];
    if ((pi.audioPattern >> k) & 1u) {
      const float v = x[0];
      if (v == 0.0f) {
        x = pi.zeros;
      } else {
        float* dst = pi.splat + static_cast<size_t>(k) * (a.frames > 0 ? a.frames : 1);
        for (uint32_t f = 0; f < a.frames; ++f) dst[f] = v;
        x = dst;
        silent = false;
      }
    } else if (silent) {
      for (uint32_t f = 0; f < a.frames; ++f)
        if (x[f] != 0.0f) {
          silent = false;
          break;
        }
    }
    audio[k] = x;
  }
  c.in[0] = audio[0];
  c.in[1] = audio[1];
  c.sc[0] = audio[2];
  c.sc[1] = audio[3];
  c.inSilent = silent;
  c.numOut = pi.numOut;
  for (uint32_t ch = 0; ch < pi.numOut && ch < kPluginChannels; ++ch) c.out[ch] = a.out[ch];
  // PX.8: a per-frame param (a cable) is sampled every kPluginParamStride frames, as calls of that block would see it
  // (a 256-frame engine block would otherwise hold it for 5.3 ms); a block-constant one at frame 0. Points ascend by
  // offset.
  uint32_t n = 0;
  for (uint32_t f0 = 0; f0 < a.frames || f0 == 0; f0 += kPluginParamStride) {
    for (uint32_t k = 0; k < pi.numParams; ++k) {
      if (f0 != 0 && pi.perFrame[k] == 0) continue;
      const float v = a.in[4 + 3 * k + 2][f0];
      if (v == pi.last[k] || v != v) continue;  // unchanged (or NaN: nothing to send)
      pi.last[k] = v;
      pi.points[n++] = PluginParamPoint{pi.paramIds[k], v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v, f0};
    }
  }
  c.params = pi.points;
  c.numParams = n;
  if (pi.slot != nullptr) {
    pi.slot->process(c);
  } else {
    PluginSlot::passThrough(c, true);
  }
}

// ---- operands, resources ----------------------------------------------------------------------------------------

bool isPatternOperand(const g::Schedule& s, const g::Operand& o) noexcept {
  switch (o.kind) {
    case g::Operand::Kind::Buffer: return s.buffers[o.index].cls == g::Buffer::Class::Pattern;
    case g::Operand::Kind::External: return s.externals[o.index].rate != g::Rate::Audio;
    default: return true;
  }
}

uint32_t lanesOfOperand(const g::Schedule& s, const g::Operand& o) noexcept {
  if (o.kind == g::Operand::Kind::Buffer) return s.buffers[o.index].lanes;
  if (o.kind == g::Operand::Kind::External) return s.externals[o.index].poly == g::Poly::Voice ? 8u : 1u;
  return 8u;
}

// TMM.6: samples per frame of a block operand (an oversample region's buffers hold factor; externals the base rate).
uint32_t factorOfOperand(const g::Schedule& s, const g::Operand& o) noexcept {
  if (o.kind == g::Operand::Kind::Buffer && s.buffers[o.index].cls == g::Buffer::Class::Block)
    return s.buffers[o.index].factor;
  return 1u;
}

bool validOperand(const g::Schedule& s, const g::Operand& o) noexcept {
  switch (o.kind) {
    case g::Operand::Kind::Buffer: return o.index < s.buffers.size();
    case g::Operand::Kind::Param: return o.index < s.params.size();
    case g::Operand::Kind::Const: return o.index < s.constants.size();
    case g::Operand::Kind::External: return o.index < s.externals.size();
    default: return false;
  }
}

const void* resourceFor(const Resources* r, dsp::Resource kind, uint32_t index, double sampleRate) {
  switch (kind) {
    case dsp::Resource::Wavetable:
      if (r && index < r->wavetables.size() && r->wavetables[index]) return r->wavetables[index];
      if (index >= dsp::kBuiltinWavetableBase)  // T4.12: Operator's built-in waveforms (pq/dsp/tables.h)
        if (const dsp::WavetableView* b = dsp::builtinWavetable(index - dsp::kBuiltinWavetableBase)) return b;
      return &defaultWavetable();
    case dsp::Resource::Shaper:
      if (r && index < r->shapers.size() && r->shapers[index]) return r->shapers[index];
      return &defaultShaper();
    case dsp::Resource::Sample:
      if (r && index < r->samples.size() && r->samples[index]) return r->samples[index];
      return &defaultSample();
    case dsp::Resource::Tuning:  // T2.6: no default, the kernel passes its fallback through
      return r && index < r->tunings.size() ? r->tunings[index] : nullptr;
    case dsp::Resource::FrameTable:  // TMM.2
      if (r && index < r->frameTables.size() && r->frameTables[index]) return r->frameTables[index];
      return defaultFrameTableSlot(sampleRate);
    case dsp::Resource::VoiceTap:  // TMM.2: no default (the kernel writes nothing)
      return r && index < r->voiceTaps.size() ? r->voiceTaps[index] : nullptr;
    case dsp::Resource::SignalTap:  // TX.spectrum: no default (the kernel writes nothing)
      return r && index < r->signalTaps.size() ? r->signalTaps[index] : nullptr;
    case dsp::Resource::Curve:  // GU.1: no default (the kernel is then the identity on its position)
      return r && index < r->curves.size() ? r->curves[index] : nullptr;
    default: return nullptr;
  }
}

// ---- build ------------------------------------------------------------------------------------------------------

Error ImageHost::error(const std::string& message) const {
  return Error{ErrorCode::Unsupported, who_ + ": " + message, {}};
}

bool ImageHost::fail(std::string msg) {
  err_ = error(msg);
  return false;
}

Status ImageHost::build(const g::Schedule& s, const BuildOptions& o) {
  who_ = o.who != nullptr ? o.who : "image";
  if (o.maxBlockFrames == 0 || o.maxBlockFrames > (1u << 20) || o.maxVoiceGroups == 0 || o.maxVoiceGroups > 1024)
    return Error{ErrorCode::InvalidArgument, who_ + ": maxBlockFrames must be in [1, 2^20], maxVoiceGroups in [1, 1024]", {}};
  L_.maxBlock = o.maxBlockFrames;
  L_.groups = o.maxVoiceGroups;
  extGroups_ = o.maxVoiceGroups;
  resources_ = o.resources;
  stateLayout_ = s.state;
  io_.backend = o.backend;
  io_.sampleRate = s.sampleRate;
  io_.maxBlockFrames = o.maxBlockFrames;
  maxFrames_ = o.maxBlockFrames;
  io_.maxVoiceGroups = o.maxVoiceGroups;
  io_.params = s.params;
  io_.voiceTailFrames = s.sleep.voiceTailFrames;
  if (!validate(s) || !layoutMemory(s, o.extraBufFloats) || !externals(s)) return err_;
  specialOps(s);
  if (!stages(s) || !sleepLayout(s, o.sleep) || !coneLayout(s, o.sleep) || !probeLayout(s)) return err_;
  tapLayout(s);
  // TX.smooth: the image is dormant only once its global param ramps have settled (a moving one changes its state).
  globalRamps_.clear();
  for (const g::Ramp& rp : s.ramps) {
    const g::Op& op = s.ops[rp.op];
    if (op.lanes != 1 || op.state >= s.state.entries.size()) continue;
    globalRamps_.push_back(reinterpret_cast<const dsp::ParamRampState*>(statePtr(s.state.entries[op.state], 0)));
  }
  // TX.smooth-fix1: the per-stage ramp plan (decideRamps).
  const auto K = static_cast<uint32_t>(s.stages.size());
  anyRamps_ = !s.ramps.empty();
  rampStage_.assign(K, 0);
  rampOn_.assign(K, 0);
  rampLeft_.assign(K, 0);
  rampFrames_.assign(K, 0);
  rampFirst_.assign(K, 0);
  rampCount_.assign(K, 0);
  rampParams_.clear();
  rampExtFirst_.assign(K, 0);
  rampExtCount_.assign(K, 0);
  rampExts_.clear();
  rampWatch_.clear();
  extBits_.assign(s.externals.size(), 0);
  extChanged_.assign(s.externals.size(), 0);
  if (anyRamps_) {
    rampParams_.assign(s.rampParams.begin(), s.rampParams.end());
    rampExts_.assign(s.rampExternals.begin(), s.rampExternals.end());
    for (uint32_t k = 0; k < K; ++k) {
      const g::RampStage& rs = s.rampStages[k];
      rampStage_[k] = rs.ramps ? 1 : 0;
      rampFrames_[k] = rs.frames;
      rampFirst_[k] = rs.firstParam;
      rampCount_[k] = rs.numParams;
      rampExtFirst_[k] = rs.firstExt;
      rampExtCount_[k] = rs.numExts;
    }
    rampWatch_ = rampExts_;
    std::sort(rampWatch_.begin(), rampWatch_.end());
    rampWatch_.erase(std::unique(rampWatch_.begin(), rampWatch_.end()), rampWatch_.end());
  }
  meterFlag_ = reinterpret_cast<uint32_t*>(auxMem_ + L_.meterFlagOff);
  *meterFlag_ = 0;
  meterUnits_.resize(numRegions_);
  for (uint32_t r = 0; r < numRegions_; ++r) meterUnits_[r] = r;
  return Ok{};
}

// The checks every backend relies on, once per op (the generated code and the records assume them).
bool ImageHost::validate(const g::Schedule& s) {
  auto opName = [](uint32_t i) { return "op " + std::to_string(i); };
  for (const g::Buffer& b : s.buffers) {
    if (b.cls == g::Buffer::Class::Block && b.lanes != 1 && b.lanes != 8) return fail("buffer lanes must be 1 or 8");
    if (!dsp::os::validFactor(b.factor) || (b.cls == g::Buffer::Class::Pattern && b.factor != 1))
      return fail("invalid buffer oversample factor");
  }
  for (const g::Stage& st : s.stages) {
    if (st.firstRegion + st.numRegions > s.regions.size()) return fail("stage regions out of range");
    for (uint32_t ri = st.firstRegion; ri < st.firstRegion + st.numRegions; ++ri) {
      const g::Region& reg = s.regions[ri];
      if (reg.firstOp + reg.numOps > s.ops.size()) return fail("region ops out of range");
      const bool control = reg.kind == g::RegionKind::Control;
      if (!dsp::os::validFactor(reg.factor) || (control && reg.factor != 1)) return fail("invalid region oversample factor");
      for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i) {
        const g::Op& op = s.ops[i];
        if (op.firstOperand + op.numIn + op.numOut > s.operands.size()) return fail(opName(i) + ": operands out of range");
        if (!control && !validateFactors(s, reg, op)) return fail(opName(i) + ": oversample factors disagree with its region");
        if (st.poly == g::Poly::Voice && op.kind == g::OpKind::Kernel && op.lanes != 8) return fail("a 1-lane op in a voice stage");
        if (op.kind == g::OpKind::Kernel && op.lanes != 1 && op.lanes != 8) return fail("op lanes must be 1 or 8");
        const auto ins = s.inputs(op);
        const auto outs = s.outputsOf(op);
        for (const g::Operand& x : ins)
          if (!validOperand(s, x)) return fail(opName(i) + " has an invalid operand");
        for (const g::Operand& x : outs) {
          if (!validOperand(s, x)) return fail(opName(i) + " has an invalid operand");
          if (x.kind != g::Operand::Kind::Buffer) return fail(opName(i) + " writes a non-buffer");
        }
        if (!control) {
          for (uint32_t j = 0; j < ins.size(); ++j) {
            const bool spl = ((op.splMask >> j) & 1u) != 0;
            if (spl != isPatternOperand(s, ins[j]))
              return fail(opName(i) + " input " + std::to_string(j) + ": Spl mask disagrees with the operand");
            if (!spl && op.kind == g::OpKind::Kernel && lanesOfOperand(s, ins[j]) != op.lanes)
              return fail(opName(i) + " input " + std::to_string(j) + ": lane count disagrees");
          }
          for (const g::Operand& x : outs)
            if (op.kind == g::OpKind::Kernel && (isPatternOperand(s, x) || lanesOfOperand(s, x) != op.lanes))
              return fail(opName(i) + ": output buffer disagrees with the op's lanes");
        } else {
          for (const g::Operand& x : outs)
            if (!isPatternOperand(s, x)) return fail(opName(i) + ": control op writes a block buffer");
          for (const g::Operand& x : ins)
            if (!isPatternOperand(s, x)) return fail(opName(i) + ": control op reads a block buffer");
        }
        switch (op.kind) {
          case g::OpKind::Kernel: {
            if (static_cast<uint32_t>(op.kernel) >= dsp::kAtomCount) return fail(opName(i) + " has no kernel");
            const dsp::KernelInfo& ki = dsp::kernelInfo(op.kernel);
            if (!ki.variadicIn && op.numIn != ki.numIn) return fail(opName(i) + ": wrong input count");
            if (!ki.variadicOut && op.numOut != ki.numOut) return fail(opName(i) + ": wrong output count");
            if (ki.variadicIn && op.numIn < ki.numIn) return fail(opName(i) + ": too few inputs");  // (mux: no data)
            if (op.kernel == dsp::Atom::TraceTap && op.numIn > dsp::kTraceTapMaxChannels)
              return fail(opName(i) + ": too many inputs");
            if (ki.variadicOut && op.numOut < 1) return fail(opName(i) + ": demux without outputs");
            if (ki.stateSize > 0 && op.state == g::kNone) return fail(opName(i) + " has no state entry");
            if (op.state != g::kNone && op.state >= s.state.entries.size()) return fail(opName(i) + " has an invalid state entry");
            break;
          }
          case g::OpKind::Broadcast:
            if (op.numIn != 1 || op.numOut != 1) return fail("broadcast with wrong arity");
            break;
          case g::OpKind::Reduce: {
            if (op.numIn != 1 || op.numOut != 1) return fail("reducer with wrong arity");
            if (!g::atomSignature(op.atom).name.starts_with("voice_")) return fail("unknown reducer");
            const bool inPat = isPatternOperand(s, ins[0]), outPat = isPatternOperand(s, outs[0]);
            if (!inPat && lanesOfOperand(s, ins[0]) != 8) return fail("reducer input is not a voice block");
            if (!outPat && lanesOfOperand(s, outs[0]) != 1) return fail("reducer output is not a global block");
            break;
          }
          case g::OpKind::Send:
            if (op.numIn != 1) return fail("send with wrong arity");
            break;
          case g::OpKind::Plugin:  // VP.4
            if (op.numIn < 4 || (op.numIn - 4u) % 3u != 0 || op.numOut < 1 || op.numOut > kPluginChannels)
              return fail("plugin with wrong arity");
            if (st.poly == g::Poly::Voice || reg.kind == g::RegionKind::Loop) return fail("a plugin op per voice or in a loop");
            for (const g::Operand& x : outs)
              if (isPatternOperand(s, x) || lanesOfOperand(s, x) != 1) return fail("plugin output is not a global block");
            break;
        }
      }
      // FD.1b: a run-time bounded loop (global, no solves) and its read ops.
      if (reg.numBounds != 0) {
        if (reg.kind != g::RegionKind::Loop || reg.poly != g::Poly::Global || reg.numSolves != 0 || reg.subBlock == 0)
          return fail("run-time loop bounds on a region that cannot have them");
        if (reg.firstBound + reg.numBounds > s.loopBounds.size()) return fail("loop bound out of range");
        for (uint32_t k = reg.firstBound; k < reg.firstBound + reg.numBounds; ++k) {
          const uint32_t i = s.loopBounds[k].op;
          if (i < reg.firstOp || i >= reg.firstOp + reg.numOps) return fail("loop bound outside its region");
          const g::Op& op = s.ops[i];
          if (op.kind != g::OpKind::Kernel || op.lanes != 1 || op.state == g::kNone || dsp::findDelayAge(op.kernel) == nullptr)
            return fail("loop bound on an op that is not a delay read");
        }
      }
      for (uint32_t k = reg.firstSolve; k < reg.firstSolve + reg.numSolves; ++k) {
        if (k >= s.solves.size()) return fail("solve index out of range");
        const g::SolveBlock& sb = s.solves[k];
        if (sb.numUnknowns != sb.numEquations || sb.numUnknowns == 0)
          return fail("solve block with " + std::to_string(sb.numUnknowns) + " unknowns and " +
                      std::to_string(sb.numEquations) + " equations");
        if (sb.firstOp < reg.firstOp || sb.firstOp + sb.numOps > reg.firstOp + reg.numOps) return fail("solve body outside its region");
        if (reg.kind == g::RegionKind::Block) return fail("solve block in a block region");
        if (reg.kind == g::RegionKind::Loop && reg.subBlock > 1) return fail("solve block in a sub-blocked loop");
        if (sb.firstUnknown + sb.numUnknowns > s.unknowns.size() || sb.firstEquation + sb.numEquations > s.equations.size())
          return fail("solve block out of range");
        for (uint32_t u = sb.firstUnknown; u < sb.firstUnknown + sb.numUnknowns; ++u) {
          const g::SolveUnknown& su = s.unknowns[u];
          if (su.value.kind != g::Operand::Kind::Buffer || !validOperand(s, su.value)) return fail("solve unknown without a buffer");
          if (su.init.kind != g::Operand::Kind::None && !validOperand(s, su.init)) return fail("invalid initial guess");
          if (su.state != g::kNone && su.state >= s.state.entries.size()) return fail("invalid solve state");
          if (su.init.kind == g::Operand::Kind::None && su.state == g::kNone)
            return fail("solve unknown with neither an initial guess nor a state entry");
        }
        for (uint32_t q = sb.firstEquation; q < sb.firstEquation + sb.numEquations; ++q)
          if (!validOperand(s, s.equations[q].lhs) || !validOperand(s, s.equations[q].rhs)) return fail("invalid equation operand");
        L_.maxSolveN = std::max(L_.maxSolveN, sb.numUnknowns);
      }
    }
  }
  if (!validateRamps(s)) return false;
  for (const g::OutputRef& x : s.outputs)
    if (!validOperand(s, x.value) || factorOfOperand(s, x.value) != 1) return fail("output with an invalid operand");
  for (const g::ProbeRef& p : s.probes)
    if (validOperand(s, p.value) && factorOfOperand(s, p.value) != 1) return fail("probe of an oversampled value");
  return true;
}

// TX.smooth (pq/graph/schedule.h "Param ramps"): each ramp is a param_ramp op reading its source and writing its
// Block output; each ramped op input reads that source as a pattern, in an op of the ramp's stage with the ramp's
// lanes and factor, whose kernel exists without the ramped inputs' Spl bits.
bool ImageHost::validateRamps(const g::Schedule& s) {
  if (s.ramps.empty() && s.rampOf.empty()) return true;
  if (s.rampOf.size() != s.operands.size()) return fail("ramp table does not match the operands");
  // TX.smooth-fix1: the host's per-stage ramp plan (RampStage).
  if (s.rampStages.size() != s.stages.size()) return fail("ramp stages do not match the stages");
  for (const g::RampStage& rs : s.rampStages)
    if (static_cast<uint64_t>(rs.firstParam) + rs.numParams > s.rampParams.size() || (rs.ramps && rs.frames == 0))
      return fail("invalid ramp stage");
  for (const uint32_t p : s.rampParams)
    if (p >= s.params.size()) return fail("ramp param out of range");
  for (const g::RampStage& rs : s.rampStages)
    if (static_cast<uint64_t>(rs.firstExt) + rs.numExts > s.rampExternals.size()) return fail("invalid ramp stage");
  for (const uint32_t x : s.rampExternals)
    if (x >= s.externals.size() || s.externals[x].poly != g::Poly::Global || s.externals[x].rate == g::Rate::Audio)
      return fail("invalid ramp external");
  std::vector<uint32_t> regionOf(s.ops.size(), g::kNone), stageOf(s.regions.size(), g::kNone);
  for (uint32_t k = 0; k < s.stages.size(); ++k)
    for (uint32_t r = s.stages[k].firstRegion; r < s.stages[k].firstRegion + s.stages[k].numRegions; ++r) stageOf[r] = k;
  for (uint32_t r = 0; r < s.regions.size(); ++r)
    for (uint32_t i = s.regions[r].firstOp; i < s.regions[r].firstOp + s.regions[r].numOps; ++i) regionOf[i] = r;
  for (const g::Ramp& rp : s.ramps) {
    if (rp.op >= s.ops.size() || regionOf[rp.op] == g::kNone) return fail("ramp op out of range");
    const g::Op& op = s.ops[rp.op];
    if (op.kind != g::OpKind::Kernel || op.kernel != dsp::Atom::ParamRamp || op.numIn != 2 || op.numOut != 1)
      return fail("ramp op is not a param_ramp");
    if (!(s.inputs(op)[0] == rp.source) || !(s.outputsOf(op)[0] == rp.out) || rp.out.kind != g::Operand::Kind::Buffer)
      return fail("ramp operands disagree with its op");
    if (s.regions[regionOf[rp.op]].kind == g::RegionKind::Control) return fail("ramp op in a Control region");
    const uint32_t k = stageOf[regionOf[rp.op]];
    if (k >= s.stages.size() || !s.rampStages[k].ramps || (!rp.staticSource && !s.rampStages[k].checked))
      return fail("ramp missing from its stage's ramp plan");
    const g::Operand len = s.inputs(op)[1];
    const uint32_t factor = s.regions[regionOf[rp.op]].factor;
    if (len.kind != g::Operand::Kind::Const || len.index >= s.constants.size() || factor == 0 ||
        !(static_cast<double>(s.constants[len.index].value) <= static_cast<double>(s.rampStages[k].frames) * factor))
      return fail("ramp longer than its stage's ramp plan");
  }
  for (uint32_t i = 0; i < s.ops.size(); ++i) {
    const g::Op& op = s.ops[i];
    uint32_t ramped = 0;
    for (uint32_t j = 0; j < op.numIn; ++j) {
      const uint32_t q = op.firstOperand + j;
      if (s.rampOf[q] == g::kNone) continue;
      if (s.rampOf[q] >= s.ramps.size()) return fail("ramp index out of range");
      const g::Ramp& rp = s.ramps[s.rampOf[q]];
      const g::Op& rop = s.ops[rp.op];
      if (op.kind != g::OpKind::Kernel || j >= 32 || ((op.splMask >> j) & 1u) == 0 || !(s.operands[q] == rp.source) ||
          regionOf[i] == g::kNone || s.regions[regionOf[i]].kind == g::RegionKind::Control || rop.lanes != op.lanes ||
          stageOf[regionOf[i]] != stageOf[regionOf[rp.op]] || rp.op >= i ||
          factorOfOperand(s, rp.out) != s.regions[regionOf[i]].factor)
        return fail("op " + std::to_string(i) + " input " + std::to_string(j) + ": invalid ramp");
      ramped |= 1u << j;
    }
    // Ramps in solve bodies are not supported (the solver evaluates the body per frame on its own pointers).
    if (ramped != 0) {
      for (const g::SolveBlock& sb : s.solves)
        if (i >= sb.firstOp && i < sb.firstOp + sb.numOps) return fail("op " + std::to_string(i) + ": ramp in a solve body");
      if (dsp::findKernel(op.kernel, op.lanes, op.splMask & ~ramped) == nullptr)
        return fail("op " + std::to_string(i) + ": no kernel for its ramped inputs");
    }
  }
  return true;
}

// TMM.6: every block operand of an op in a region of factor F holds F samples per frame, except a rate converter's
// base-rate side (up / phase / hold read the base rate, down / any write it), whose factor input is F. Reducers and
// sends run at the base rate only.
bool ImageHost::validateFactors(const g::Schedule& s, const g::Region& reg, const g::Op& op) const {
  const uint32_t F = reg.factor;
  const auto ins = s.inputs(op);
  const auto outs = s.outputsOf(op);
  uint32_t inF = F, outF = F;
  if (op.kind == g::OpKind::Kernel) {
    const bool up = op.kernel == dsp::Atom::OversampleUp || op.kernel == dsp::Atom::OversamplePhase ||
                    op.kernel == dsp::Atom::OversampleHold;
    const bool down = op.kernel == dsp::Atom::OversampleDown || op.kernel == dsp::Atom::OversampleAny;
    if (up || down) {
      if (F < 2 || op.numIn != 2 || ins[1].kind != g::Operand::Kind::Const || ins[1].index >= s.constants.size() ||
          dsp::os::sanitizeFactor(s.constants[ins[1].index].value) != F)
        return false;
      (up ? inF : outF) = 1;
    }
  } else if (F != 1 && op.kind != g::OpKind::Broadcast) {
    return false;
  }
  // An invalid operand is skipped here: validate() rejects it with its own message (and these lookups would read
  // out of range).
  for (const g::Operand& x : ins)
    if (validOperand(s, x) && !isPatternOperand(s, x) && factorOfOperand(s, x) != inF) return false;
  for (const g::Operand& x : outs)
    if (validOperand(s, x) && !isPatternOperand(s, x) && factorOfOperand(s, x) != outF) return false;
  return true;
}

bool ImageHost::layoutMemory(const g::Schedule& s, uint32_t extraBufFloats) {
  const uint32_t B = L_.maxBlock, G = L_.groups;
  uint32_t off = 0;
  L_.bufOff.resize(s.buffers.size());
  L_.bufSize.resize(s.buffers.size());
  bufPerGroup_.resize(s.buffers.size());
  for (size_t i = 0; i < s.buffers.size(); ++i) {
    const g::Buffer& b = s.buffers[i];
    bufPerGroup_[i] = b.perGroup ? 1 : 0;
    const uint32_t size = roundUp(b.cls == g::Buffer::Class::Pattern ? 8u : B * b.lanes * b.factor, kFloatAlign);
    L_.bufOff[i] = off;
    L_.bufSize[i] = size;
    off += size * (b.perGroup ? G : 1u);
  }
  L_.extraOff = off;
  off += roundUp(extraBufFloats, kFloatAlign);
  L_.meterOff = off;  // T4.5: per region (cycles, timings) as two uint64 (the backends time their regions into it)
  numRegions_ = static_cast<uint32_t>(s.regions.size());
  off += roundUp(std::max<uint32_t>(numRegions_, 1u) * 4u, kFloatAlign);
  L_.bufFloats = std::max<uint32_t>(off, kFloatAlign);
  uint32_t aux = 0;
  L_.paramOff = aux;
  aux += static_cast<uint32_t>(s.params.size()) * 8;
  L_.extOwnOff.clear();
  for (const g::External& x : s.externals) {
    L_.extOwnOff.push_back(aux);
    if (x.poly == g::Poly::Voice) continue;
    aux += roundUp(x.rate == g::Rate::Audio ? B : 8u, kFloatAlign);
  }
  aux = roundUp(aux, kFloatAlign);
  L_.sleepOff = aux;  // one flag word per sleep segment (T1.x-silence)
  aux += roundUp(std::max<uint32_t>(static_cast<uint32_t>(s.sleep.segments.size()), 1u), kFloatAlign);
  L_.coneOff = aux;  // DQ.1a: one flag word per voice cone
  aux += roundUp(std::max<uint32_t>(static_cast<uint32_t>(s.cones.cones.size()), 1u), kFloatAlign);
  L_.meterFlagOff = aux;  // T4.5
  aux += kFloatAlign;
  L_.zeroOff = aux;
  aux += B * 8;
  // PX.7: the constants last, so a constant added or removed moves nothing else in aux (the JIT's sleep and meter flags
  // stay where they were; its generated code reads constants from patterns of its own).
  L_.constOff = aux;
  aux += static_cast<uint32_t>(s.constants.size()) * 8;
  L_.auxFloats = aux;
  // State: global arena, then one block per voice group.
  const g::StateLayout& SL = s.state;
  L_.globalStateBytes = roundUp(SL.globalBytes, 64);
  L_.voiceStride = roundUp(SL.voiceBytes, 64);
  const size_t stateBytes = static_cast<size_t>(L_.globalStateBytes) + static_cast<size_t>(L_.voiceStride) * G;
  const size_t stateFloats = std::max<size_t>(stateBytes / 4, 16);
  // PF.4b: buf, aux and state in one zeroed block on the RT heap.
  mem_ = RtHeapArray<float>(L_.bufFloats + roundUp(aux, kFloatAlign) + stateFloats);
  bufMem_ = mem_.data();
  auxMem_ = bufMem_ + L_.bufFloats;
  stateMem_ = auxMem_ + roundUp(aux, kFloatAlign);
  float* auxp = auxMem_;
  zeros_ = auxp + L_.zeroOff;
  for (size_t i = 0; i < s.params.size(); ++i) {
    const g::ParamSlot& p = s.params[i];
    ParamRun pr;
    pr.pattern = auxp + L_.paramOff + i * 8;
    pr.isBool = p.kind == g::Kind::Bool;
    pr.def = p.defaultValue;
    pr.hasRange = p.hasRange && !pr.isBool && p.rangeMin <= p.rangeMax;
    pr.lo = p.rangeMin;
    pr.hi = p.rangeMax;
    for (uint32_t l = 0; l < 8; ++l) pr.pattern[l] = pr.isBool ? dsp::boolMask(pr.def != 0.0f) : pr.def;
    params_.push_back(pr);
  }
  for (size_t i = 0; i < s.constants.size(); ++i)
    for (uint32_t l = 0; l < 8; ++l) auxp[L_.constOff + i * 8 + l] = s.constants[i].value;
  // TX.smooth-fix1: the ramp side table, a separate allocation (global part, then one block per voice group).
  L_.sideGlobalBytes = roundUp(SL.sideGlobalBytes, 64);
  L_.sideVoiceStride = roundUp(SL.sideVoiceBytes, 64);
  const size_t sideBytes = static_cast<size_t>(L_.sideGlobalBytes) + static_cast<size_t>(L_.sideVoiceStride) * G;
  sideMem_ = sideBytes != 0 ? AlignedBuffer<float>(sideBytes / 4) : AlignedBuffer<float>();
  for (const g::StateEntry& e : SL.entries) {
    const uint32_t limit = e.side ? (e.arena == g::Poly::Voice ? SL.sideVoiceBytes : SL.sideGlobalBytes)
                                  : (e.arena == g::Poly::Voice ? SL.voiceBytes : SL.globalBytes);
    if (e.offset + e.size > limit) return fail("state entry outside its arena");
    if (e.side && e.tag.kernel != static_cast<uint16_t>(dsp::Atom::ParamRamp)) return fail("side state of another atom");
    if (e.tag.kernel == g::StateTag::kSolveGuess) continue;  // zeros
    // (MX.19: initStateEntry is also what a state reset writes, so a reset entry is exactly a fresh one.)
    for (uint32_t gi = 0; gi < (e.arena == g::Poly::Global ? 1u : G); ++gi) initStateEntry(e, statePtr(e, gi), gi);
  }
  return true;
}

// Interface slots and engine sources.
bool ImageHost::externals(const g::Schedule& s) {
  // Root input slots: per poly, sorted by (ordinal, channel).
  std::vector<uint32_t> gIn, vIn;
  for (uint32_t x = 0; x < s.externals.size(); ++x)
    if (s.externals[x].source == g::External::Source::RootInput) (s.externals[x].poly == g::Poly::Voice ? vIn : gIn).push_back(x);
  auto byOrd = [&](uint32_t a, uint32_t b) {
    const g::External &x = s.externals[a], &y = s.externals[b];
    return x.index != y.index ? x.index < y.index : x.channel < y.channel;
  };
  std::sort(gIn.begin(), gIn.end(), byOrd);
  std::sort(vIn.begin(), vIn.end(), byOrd);
  std::vector<uint32_t> slotOf(s.externals.size(), 0);
  auto addSlots = [&](const std::vector<uint32_t>& list, std::vector<IoSlot>& slots) {
    for (uint32_t x : list) {
      const g::External& ex = s.externals[x];
      slotOf[x] = static_cast<uint32_t>(slots.size());
      IoSlot sl;
      sl.node = ex.node;
      sl.channel = ex.channel;
      sl.rate = ex.rate;
      sl.ordinal = ex.index;
      slots.push_back(sl);
    }
  };
  addSlots(gIn, io_.globalIn);
  addSlots(vIn, io_.voiceIn);
  float* auxp = auxMem_;
  for (uint32_t x = 0; x < s.externals.size(); ++x) {
    const g::External& ex = s.externals[x];
    ExtRun r;
    r.voice = ex.poly == g::Poly::Voice;
    r.pattern = ex.rate != g::Rate::Audio;
    r.own = r.voice ? nullptr : auxp + L_.extOwnOff[x];
    if (ex.source == g::External::Source::RootInput) {
      r.src = r.voice ? Src::RootVoice : Src::RootGlobal;
      r.index = slotOf[x];
    } else {
      const std::string_view name = g::atomSignature(ex.atom).name;
      static constexpr std::string_view kVoice[kVoiceSignalCount] = {
          "voice.hz", "voice.cents", "voice.gate", "voice.trigger", "voice.velocity", "voice.release",
          "voice.ratio", "voice.harmonic", "voice.unisonCount", "voice.index", "voice.degree", "voice.equave",
          "voice.tuning", "voice.noteHz", "voice.noteDegree", "voice.key", "voice.pressure", "voice.timbre"};
      bool found = false;
      for (uint32_t k = 0; k < kVoiceSignalCount; ++k)
        if (name == kVoice[k]) {
          r.src = Src::VoiceSig;
          r.index = k;
          found = true;
        }
      if (found && !r.voice) return fail("voice source '" + std::string(name) + "' outside a voice stage");
      if (!found) {
        if (r.voice) return fail("per-voice engine source '" + std::string(name) + "' is not supported");
        r.index = ex.channel;
        if (name == "transport.bpm") r.src = Src::TransportBpm;
        else if (name == "transport.beat") r.src = Src::TransportBeat;
        else if (name == "transport.beatMod") r.src = Src::TransportBeatMod;
        else if (name == "transport.barPhase") r.src = Src::TransportBarPhase;
        else if (name == "transport.playing") r.src = Src::TransportPlaying;
        else if (name == "track.in") r.src = Src::TrackIn;
        else if (name == "trackInput") {  // RT.2: input slot `clip`'s pair (ProcessContext::trackIn: 2 per slot)
          r.src = ex.channel < 2 ? Src::TrackIn : Src::Silence;
          r.index = ex.clip * 2 + ex.channel;
        }
        else if (name == "sidechain.in") r.src = Src::Sidechain;
        else if (name == "clipPlayer") {  // T5.4: the clip slot's audio, rendered by the timeline's clip player
          r.src = ex.channel < kClipChannels ? Src::Clip : Src::Silence;
          r.index = ex.clip * kClipChannels + ex.channel;
          if (std::find(io_.clipSlots.begin(), io_.clipSlots.end(), ex.clip) == io_.clipSlots.end())
            io_.clipSlots.insert(std::upper_bound(io_.clipSlots.begin(), io_.clipSlots.end(), ex.clip), ex.clip);
        } else return fail("unknown engine source '" + std::string(name) + "'");
      }
    }
    exts_.push_back(r);
    if (g::memoExternal(ex)) memoExts_.push_back({static_cast<uint32_t>(exts_.size() - 1), 0});
  }
  extPtr_.assign(std::max<size_t>(s.externals.size() * L_.groups, 1), zeros_);
  for (const g::OutputRef& o : s.outputs) {
    IoSlot sl;
    sl.node = o.node;
    sl.channel = o.channel;
    sl.isExport = o.isExport;
    (o.poly == g::Poly::Voice ? io_.voiceOut : io_.globalOut).push_back(sl);
  }
  return true;
}

// One record per Reduce / Send op (not per voice group: the content is the same for every group).
void ImageHost::specialOps(const g::Schedule& s) {
  uint32_t numReduce = 0, numSend = 0;
  for (const g::Op& op : s.ops) {
    numReduce += op.kind == g::OpKind::Reduce;
    numSend += op.kind == g::OpKind::Send;
  }
  uint32_t numPlugin = 0, numPluginParams = 0;  // VP.4
  for (const g::Op& op : s.ops)
    if (op.kind == g::OpKind::Plugin) {
      ++numPlugin;
      numPluginParams += op.numIn > 4 ? (op.numIn - 4u) / 3u : 0u;
    }
  reduceInfos_.reserve(numReduce);  // records keep their addresses: no reallocation below
  sendInfos_.reserve(numSend);
  pluginInfos_.reserve(numPlugin);
  pluginIds_.assign(numPluginParams, 0);
  pluginLast_.assign(numPluginParams, std::numeric_limits<float>::quiet_NaN());
  // PX.8: room for a point per param every kPluginParamStride frames of the largest block.
  pluginPoints_.assign(static_cast<size_t>(numPluginParams) * ((maxFrames_ + kPluginParamStride - 1) / kPluginParamStride),
                       PluginParamPoint{});
  pluginPerFrame_.assign(numPluginParams, 0);
  pluginSplat_.assign(static_cast<size_t>(numPlugin) * 4 * maxFrames_, 0.0f);
  uint32_t pluginParam = 0;
  opInfo_.assign(s.ops.size(), g::kNone);
  opKind_.resize(s.ops.size());
  opStage_.assign(s.ops.size(), g::kNone);
  for (uint32_t k = 0; k < s.stages.size(); ++k)
    for (uint32_t ri = s.stages[k].firstRegion; ri < s.stages[k].firstRegion + s.stages[k].numRegions; ++ri)
      for (uint32_t i = s.regions[ri].firstOp; i < s.regions[ri].firstOp + s.regions[ri].numOps; ++i) opStage_[i] = k;
  for (uint32_t i = 0; i < s.ops.size(); ++i) {
    const g::Op& op = s.ops[i];
    opKind_[i] = op.kind;
    if (op.kind == g::OpKind::Kernel && dsp::kernelInfo(op.kernel).resource == dsp::Resource::Curve) {
      const auto* slot = static_cast<const dsp::CurveSlot*>(resource(dsp::Resource::Curve, op.resource));
      if (slot != nullptr && std::none_of(curves_.begin(), curves_.end(), [&](const CurveWatch& w) { return w.slot == slot; }))
        curves_.push_back({slot, 0});  // (version 0, generation 0: the first block looks if anything was ever published)
    }
    if (op.kind == g::OpKind::Reduce && op.numIn >= 1 && op.numOut >= 1) {
      ReduceInfo ri;
      const std::string_view name = g::atomSignature(op.atom).name;
      ri.mode = name == "voice_sum"       ? ReduceMode::Sum
                : name == "voice_last"    ? ReduceMode::Last
                : name == "voice_highest" ? ReduceMode::Highest
                : name == "voice_lowest"  ? ReduceMode::Lowest
                : name == "voice_loudest" ? ReduceMode::Loudest
                                          : ReduceMode::Sum;
      ri.isBool = op.valueKind == g::Kind::Bool;
      ri.inPattern = isPatternOperand(s, s.inputs(op)[0]);
      ri.outPattern = isPatternOperand(s, s.outputsOf(op)[0]);
      ri.run = &run_;
      opInfo_[i] = static_cast<uint32_t>(reduceInfos_.size());
      reduceInfos_.push_back(ri);
    } else if (op.kind == g::OpKind::Send && op.numIn >= 1) {
      SendInfo si;
      si.bus = op.resource;
      si.channel = op.channel;
      si.lanes = op.lanes;
      si.inPattern = isPatternOperand(s, s.inputs(op)[0]);
      si.run = &run_;
      opInfo_[i] = static_cast<uint32_t>(sendInfos_.size());
      sendInfos_.push_back(si);
    } else if (op.kind == g::OpKind::Plugin) {  // VP.4
      PluginInfo pi;
      pi.run = &run_;
      if (resources_ != nullptr && op.resource < resources_->plugins.size())
        pi.slot = resources_->plugins[op.resource].load(std::memory_order_acquire);
      pi.numOut = op.numOut;
      const auto ins = s.inputs(op);
      for (uint32_t k = 0; k < 4 && k < ins.size(); ++k)
        if (isPatternOperand(s, ins[k])) pi.audioPattern |= 1u << k;
      pi.numParams = op.numIn > 4 ? (op.numIn - 4u) / 3u : 0u;
      pi.paramIds = pluginIds_.data() + pluginParam;
      pi.last = pluginLast_.data() + pluginParam;
      pi.points = pluginPoints_.data() + static_cast<size_t>(pluginParam) * ((maxFrames_ + kPluginParamStride - 1) / kPluginParamStride);
      pi.perFrame = pluginPerFrame_.data() + pluginParam;
      for (uint32_t k = 0; k < pi.numParams; ++k) {
        auto constOf = [&](const g::Operand& o) -> uint32_t {
          if (o.kind != g::Operand::Kind::Const || o.index >= s.constants.size()) return 0;
          const float v = s.constants[o.index].value;
          return v >= 0.0f && v < 65536.0f ? static_cast<uint32_t>(v) : 0u;
        };
        pluginIds_[pluginParam + k] = (constOf(ins[4 + 3 * k]) << 16) | constOf(ins[4 + 3 * k + 1]);
        const g::Operand& val = ins[4 + 3 * k + 2];  // PX.8: a per-frame value (a cable), not a block constant
        pluginPerFrame_[pluginParam + k] = !isPatternOperand(s, val) && lanesOfOperand(s, val) == 1 ? 1 : 0;
      }
      pluginParam += pi.numParams;
      pi.splat = pluginSplat_.data() + static_cast<size_t>(pluginInfos_.size()) * 4 * maxFrames_;
      pi.zeros = zeros_;
      opInfo_[i] = static_cast<uint32_t>(pluginInfos_.size());
      pluginInfos_.push_back(pi);
    }
  }
  // The records of a pair's second group (T1b.2): the same, reading runB_ (one allocation, fixed addresses).
  reduceInfosB_ = reduceInfos_;
  for (ReduceInfo& ri : reduceInfosB_) ri.run = &runB_;
}

const ReduceInfo* ImageHost::reduceInfo(uint32_t op) const noexcept {
  if (op >= opKind_.size() || opKind_[op] != g::OpKind::Reduce || opInfo_[op] == g::kNone) return nullptr;
  return &reduceInfos_[opInfo_[op]];
}

PluginInfo* ImageHost::pluginInfo(uint32_t op) const noexcept {
  if (op >= opKind_.size() || opKind_[op] != g::OpKind::Plugin || opInfo_[op] == g::kNone) return nullptr;
  return const_cast<PluginInfo*>(&pluginInfos_[opInfo_[op]]);  // the kernel's record (it keeps the last values)
}

const SendInfo* ImageHost::sendInfo(uint32_t op) const noexcept {
  if (op >= opKind_.size() || opKind_[op] != g::OpKind::Send || opInfo_[op] == g::kNone) return nullptr;
  return &sendInfos_[opInfo_[op]];
}

void ImageHost::enablePairs(const std::vector<uint8_t>& pairableStages, const std::function<float*(uint32_t, uint32_t)>& alt) {
  pairable_.assign(stages_.size(), 0);
  for (uint32_t k = 0; k < stages_.size() && k < pairableStages.size(); ++k) {
    if (!pairableStages[k] || !stages_[k].voice || stageHasCones(k)) continue;  // DQ.1a: a cone's check is per group
    bool sends = false;
    for (uint32_t i = 0; i < opStage_.size(); ++i) sends = sends || (opStage_[i] == k && opKind_[i] == g::OpKind::Send);
    if (sends) continue;  // a bus channel adds one group's sends in op order: a pair would interleave two groups
    pairable_[k] = 1;
    const StageRun& st = stages_[k];
    for (uint32_t gi = 0; gi < L_.groups; ++gi)
      for (uint32_t c = st.firstOut + gi * st.numOut; c < st.firstOut + (gi + 1) * st.numOut; ++c)
        if (outBuffer_[c] != g::kNone) outs_[c].srcAlt = alt(k, outBuffer_[c]);
    for (uint32_t i = st.firstProbe; i < st.firstProbe + st.numProbes; ++i)  // T4.5
      if (probes_[i].buffer != g::kNone && !bufPerGroup_[probes_[i].buffer]) probes_[i].alt = alt(k, probes_[i].buffer);
  }
}

const ReduceInfo* ImageHost::reduceInfoB(uint32_t op) const noexcept {
  if (op >= opKind_.size() || opKind_[op] != g::OpKind::Reduce || opInfo_[op] == g::kNone) return nullptr;
  return &reduceInfosB_[opInfo_[op]];
}

float* ImageHost::resolve(const g::Operand& o, uint32_t gi) noexcept {
  float* auxp = auxMem_;
  switch (o.kind) {
    case g::Operand::Kind::Buffer:
      return bufMem_ + L_.bufOff[o.index] + (bufPerGroup_[o.index] ? static_cast<size_t>(gi) * L_.bufSize[o.index] : 0u);
    case g::Operand::Kind::Param: return auxp + L_.paramOff + static_cast<size_t>(o.index) * 8;
    case g::Operand::Kind::Const: return auxp + L_.constOff + static_cast<size_t>(o.index) * 8;
    default: return zeros_;
  }
}

bool ImageHost::outCopy(const g::Schedule& s, const g::OutputRef& o, uint32_t slot, uint32_t gi) {
  OutCopy c;
  c.slot = slot;
  c.group = gi;
  if (o.value.kind == g::Operand::Kind::External) {
    c.ext = o.value.index;
    if (s.externals[o.value.index].poly == g::Poly::Global) c.group = 0;
  } else {
    c.src = resolve(o.value, gi);
  }
  outBuffer_.push_back(o.value.kind == g::Operand::Kind::Buffer && !bufPerGroup_[o.value.index] ? o.value.index : g::kNone);
  c.srcLanes = isPatternOperand(s, o.value) ? 0u : lanesOfOperand(s, o.value);
  if (o.poly == g::Poly::Global && c.srcLanes == 8) return fail("global output reads a voice value");
  outs_.push_back(c);
  return true;
}

bool ImageHost::stages(const g::Schedule& s) {
  // JF.1: the watched taps' rings (graph/schedule.h "Watched taps").
  watchTaps_.clear();
  for (const uint32_t i : s.watches)
    watchTaps_.push_back(i < s.ops.size() ? static_cast<const TapRing*>(resource(dsp::Resource::SignalTap, s.ops[i].resource)) : nullptr);
  for (const g::Stage& st : s.stages) {
    StageRun sr;
    sr.voice = st.poly == g::Poly::Voice;
    if (sr.voice) io_.hasVoiceStages = true;
    // Reducer accumulators of this stage, initialised once per block before its group loop.
    sr.firstReduce = static_cast<uint32_t>(reduceInits_.size());
    for (uint32_t ri = st.firstRegion; ri < st.firstRegion + st.numRegions; ++ri) {
      const g::Region& reg = s.regions[ri];
      for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i) {
        if (s.ops[i].kind != g::OpKind::Reduce) continue;
        const ReduceInfo& info = reduceInfos_[opInfo_[i]];
        ReduceInit init;
        init.watch = s.watchOf.empty() ? 0 : s.watchOf[i];
        init.out = resolve(s.outputsOf(s.ops[i])[0], 0);
        init.pattern = info.outPattern;
        const float inf = std::numeric_limits<float>::infinity();
        init.value = info.isBool ? dsp::boolMask(info.mode == ReduceMode::Lowest)
                     : info.mode == ReduceMode::Highest ? -inf
                     : info.mode == ReduceMode::Lowest  ? inf
                                                        : 0.0f;
        reduceInits_.push_back(init);
      }
    }
    sr.numReduce = static_cast<uint32_t>(reduceInits_.size()) - sr.firstReduce;
    // Voice outputs read at the end of this stage, per group.
    sr.firstOut = static_cast<uint32_t>(outs_.size());
    if (sr.voice) {
      for (uint32_t gi = 0; gi < L_.groups; ++gi) {
        uint32_t count = 0, slot = 0;
        for (const g::OutputRef& o : s.outputs) {
          if (o.poly != g::Poly::Voice) continue;
          if (o.stage == st.index) {
            if (!outCopy(s, o, slot, gi)) return false;
            ++count;
          }
          ++slot;
        }
        sr.numOut = count;
      }
    }
    stages_.push_back(sr);
  }
  // Global outputs, after the last stage.
  firstGlobalOut_ = static_cast<uint32_t>(outs_.size());
  uint32_t slot = 0;
  for (const g::OutputRef& o : s.outputs) {
    if (o.poly == g::Poly::Voice) continue;
    if (!outCopy(s, o, slot, 0)) return false;
    ++slot;
  }
  // A voice output whose stage does not exist cannot happen (the scheduler adds an empty voice stage for them).
  for (const g::OutputRef& o : s.outputs) {
    if (o.poly != g::Poly::Voice) continue;
    bool found = false;
    for (const g::Stage& st : s.stages) found = found || (st.index == o.stage && st.poly == g::Poly::Voice);
    if (!found) return fail("voice output read at a stage that does not exist");
  }
  return true;
}

// ---- inspection (T4.5) -----------------------------------------------------------------------------------------

bool ImageHost::probeLayout(const g::Schedule& s) {
  probes_.clear();
  std::vector<ProbeRun> globals;
  std::vector<std::vector<ProbeRun>> perStage(s.stages.size());
  for (const g::ProbeRef& pr : s.probes) {
    if (!validOperand(s, pr.value)) return fail("probe with an invalid operand");
    ProbeRun r;
    r.id = pr.id;
    r.isBool = pr.kind == g::Kind::Bool;
    r.sum = pr.voiceSum;
    r.region = pr.region < s.regions.size() ? pr.region : g::kNone;
    switch (pr.value.kind) {
      case g::Operand::Kind::Buffer:
        r.buffer = pr.value.index;
        r.perFrame = isPatternOperand(s, pr.value) ? 0u : lanesOfOperand(s, pr.value);
        r.src = resolve(pr.value, 0);
        break;
      case g::Operand::Kind::External: {
        const g::External& x = s.externals[pr.value.index];
        r.ext = pr.value.index;
        r.perFrame = x.rate == g::Rate::Audio ? (x.poly == g::Poly::Voice ? 8u : 1u) : 0u;
        break;
      }
      case g::Operand::Kind::Param:
      case g::Operand::Kind::Const:
        r.src = resolve(pr.value, 0);
        r.perFrame = 0;
        break;
      default: return fail("probe with an invalid operand");
    }
    r.voice = pr.poly == g::Poly::Voice;
    if (r.voice) {
      if (pr.stage >= s.stages.size() || s.stages[pr.stage].poly != g::Poly::Voice) return fail("voice probe outside a voice stage");
      if (r.perFrame == 1) return fail("voice probe of a global block");
      r.stage = pr.stage;
      perStage[pr.stage].push_back(r);
    } else {
      if (r.perFrame == 8) return fail("global probe of a voice value");
      globals.push_back(r);
    }
  }
  for (uint32_t k = 0; k < perStage.size(); ++k) {
    stages_[k].firstProbe = static_cast<uint32_t>(probes_.size());
    stages_[k].numProbes = static_cast<uint32_t>(perStage[k].size());
    probes_.insert(probes_.end(), perStage[k].begin(), perStage[k].end());
  }
  firstGlobalProbe_ = static_cast<uint32_t>(probes_.size());
  numGlobalProbes_ = static_cast<uint32_t>(globals.size());
  probes_.insert(probes_.end(), globals.begin(), globals.end());
  const size_t stride = roundUp(L_.maxBlock, kFloatAlign);
  probeScratch_ = AlignedBuffer<float>(std::max<size_t>(probes_.size(), 1) * stride);
  for (size_t i = 0; i < probes_.size(); ++i) probes_[i].scratch = probeScratch_.data() + i * stride;
  return true;
}

bool ImageHost::bindInspect(const InspectBinding& b) {
  for (ProbeRun& p : probes_) {
    p.ring = nullptr;
    p.level = nullptr;
    for (const ProbeTap& t : b.probes)
      if (t.id == p.id) {
        p.ring = t.ring;
        p.level = t.level;
        break;
      }
  }
  meter_ = b.meter;
  meterKey_ = b.meter ? b.meter->attach(meterUnits_) : 0u;
  meterActivated_ = false;
  return true;
}

void ImageHost::probeStageBegin(const StageRun& st) noexcept {  // RT-safe
  for (uint32_t i = st.firstProbe; i < st.firstProbe + st.numProbes; ++i) probes_[i].captured = false;
}

// After voice group gi ran: the newest voice's lane (or the sum over the group's sounding lanes) into the scratch.
void ImageHost::probeGroup(const StageRun& st, uint32_t gi, uint32_t frames, bool second) noexcept {  // RT-safe
  const VoiceTable* vt = voices_;
  const uint32_t mask = vt->groups[gi].laneMask & 0xFFu;
  const uint32_t G = L_.groups;
  for (uint32_t i = st.firstProbe; i < st.firstProbe + st.numProbes; ++i) {
    ProbeRun& p = probes_[i];
    if (p.level == nullptr && (p.ring == nullptr || !p.ring->wanted())) continue;
    uint32_t lane = 8;
    if (!p.sum) {
      if (vt->lastGroup != gi || vt->lastLane >= 8 || ((mask >> vt->lastLane) & 1u) == 0) continue;
      lane = vt->lastLane;
    }
    const float* x = nullptr;
    if (p.buffer != g::kNone) {
      x = second && p.alt != nullptr ? p.alt
                                     : bufMem_ + L_.bufOff[p.buffer] +
                                           (bufPerGroup_[p.buffer] ? static_cast<size_t>(gi) * L_.bufSize[p.buffer] : 0u);
    } else if (p.ext != g::kNone) {
      x = extPtr_[static_cast<size_t>(p.ext) * G + gi];
    } else {
      x = p.src;
    }
    if (x == nullptr) continue;
    const uint32_t step = p.perFrame == 0 ? 0u : 8u;
    float* d = p.scratch;
    if (!p.sum) {
      for (uint32_t f = 0; f < frames; ++f) d[f] = x[f * step + lane];
    } else if (p.isBool) {  // any sounding voice high
      for (uint32_t f = 0; f < frames; ++f) {
        const uint32_t bits = static_cast<uint32_t>(_mm256_movemask_ps(_mm256_loadu_ps(x + f * step))) & mask;
        const bool high = bits != 0 || (p.captured && std::signbit(d[f]));
        d[f] = dsp::boolMask(high);
      }
    } else {
      const __m256 m = laneMaskVector(mask);
      for (uint32_t f = 0; f < frames; ++f) {
        const float v = horizontalSum(_mm256_and_ps(_mm256_loadu_ps(x + f * step), m));
        d[f] = p.captured ? d[f] + v : v;
      }
    }
    p.captured = true;
  }
}

void ImageHost::probeStageEnd(const StageRun& st, uint32_t frames) noexcept {  // RT-safe
  for (uint32_t i = st.firstProbe; i < st.firstProbe + st.numProbes; ++i) {
    ProbeRun& p = probes_[i];
    if (p.level == nullptr && (p.ring == nullptr || !p.ring->wanted())) continue;
    if (!p.captured) std::memset(p.scratch, 0, frames * sizeof(float));  // no voice: silence
    probeWrite(p, p.scratch, frames);
  }
}

void ImageHost::probeGlobals(uint32_t frames) noexcept {  // RT-safe
  for (uint32_t i = firstGlobalProbe_; i < firstGlobalProbe_ + numGlobalProbes_; ++i) {
    ProbeRun& p = probes_[i];
    if (p.level == nullptr && (p.ring == nullptr || !p.ring->wanted())) continue;
    const float* x = p.ext != g::kNone ? extPtr_[static_cast<size_t>(p.ext) * L_.groups] : p.src;
    if (p.region != g::kNone && regionAsleep(p.region)) {  // its region did not run: it outputs 0
      std::memset(p.scratch, 0, frames * sizeof(float));
      x = p.scratch;
    } else if (p.perFrame == 0) {
      const float v = x[0];
      for (uint32_t f = 0; f < frames; ++f) p.scratch[f] = v;
      x = p.scratch;
    }
    probeWrite(p, x, frames);
  }
}

void ImageHost::probeWrite(ProbeRun& p, const float* data, uint32_t frames) noexcept {  // RT-safe
  if (p.ring != nullptr) p.ring->write(&data, 1, frames);
  if (p.level == nullptr || frames == 0) return;
  if (p.isBool) {
    bool any = false, all = true;
    for (uint32_t f = 0; f < frames; ++f) {
      const bool h = std::signbit(data[f]);
      any = any || h;
      all = all && h;
    }
    p.level->write(std::signbit(data[frames - 1]) ? 1.0f : 0.0f, all ? 1.0f : 0.0f, any ? 1.0f : 0.0f);
    return;
  }
  float lo = data[0], hi = data[0];
  for (uint32_t f = 1; f < frames; ++f) {
    lo = std::min(lo, data[f]);
    hi = std::max(hi, data[f]);
  }
  p.level->write(data[frames - 1], lo, hi);
}

void ImageHost::meterEnd(uint32_t frames) noexcept {  // RT-safe
  const uint64_t total = __rdtsc() - meterT0_;
  meter_->add(regionCycles(), numRegions_, total, frames);
}

// ---- sleep (T1.x-silence) ---------------------------------------------------------------------------------------

// CP.7: per segment and external it waits for, the gains (gain, gain_add: smoothers it keeps) that read it as their signal,
// when nothing else of the segment or of what always runs reads it: it is heard there only while one of them is open. And
// the global in slots of which that is true in the whole image (gatedIns_).
void ImageHost::gateLayout(const g::Schedule& s) {
  using dsp::Atom;
  struct Read {
    uint32_t ext, seg;
    const dsp::GainState* gate;  // null: it is read in another way
  };
  std::vector<Read> reads;
  auto other = [&](const g::Operand& o) {
    if (o.kind == g::Operand::Kind::External) reads.push_back({o.index, g::kNone, nullptr});
  };
  for (uint32_t r = 0; r < s.regions.size(); ++r) {
    const uint32_t seg = s.sleep.regions[r].segment;
    for (uint32_t i = s.regions[r].firstOp; i < s.regions[r].firstOp + s.regions[r].numOps; ++i) {
      const g::Op& op = s.ops[i];
      const uint32_t signal = op.kind != g::OpKind::Kernel ? g::kNone : op.kernel == Atom::Gain ? 0u : op.kernel == Atom::GainAdd ? 1u : g::kNone;
      const bool gain = signal != g::kNone && op.lanes == 1 && op.state < s.state.entries.size() && seg != g::kNone;
      for (uint32_t k = 0; k < op.numIn; ++k)
        if (const g::Operand& o = s.inputs(op)[k]; o.kind == g::Operand::Kind::External)
          reads.push_back({o.index, seg, gain && k == signal ? reinterpret_cast<const dsp::GainState*>(globalState() + s.state.entries[op.state].offset) : nullptr});
    }
  }
  for (const g::OutputRef& o : s.outputs) other(o.value);
  for (const g::ProbeRef& p : s.probes) other(p.value);
  for (const g::SolveUnknown& u : s.unknowns) other(u.value), other(u.init);
  for (const g::SolveEquation& e : s.equations) other(e.lhs), other(e.rhs);
  for (const g::Ramp& p : s.ramps) other(p.source);
  gates_.clear();
  gatedIns_.clear();
  auto collect = [&](auto&& counts, uint32_t& first, uint32_t& n) {
    first = static_cast<uint32_t>(gates_.size());
    n = 0;
    for (const Read& x : reads)
      if (counts(x) && x.gate == nullptr) return;
    for (const Read& x : reads)
      if (counts(x)) gates_.push_back(x.gate), ++n;
  };
  for (uint32_t gi = 0; gi < segs_.size(); ++gi)
    for (uint32_t k = segs_[gi].firstSource; k < segs_[gi].firstSource + segs_[gi].numSources; ++k) {
      SegSource& src = segSources_[k];
      if (src.buf == nullptr)
        collect([&](const Read& x) { return x.ext == src.ext && (x.seg == gi || x.seg == g::kNone); }, src.firstGate, src.numGates);
    }
  uint32_t slots = 0;
  for (const ExtRun& e : exts_)
    if (e.src == Src::RootGlobal) slots = std::max(slots, e.index + 1);
  for (uint32_t slot = 0; slot < slots; ++slot) {
    GatedIn in;
    in.slot = slot;
    collect([&](const Read& x) { return x.ext < exts_.size() && exts_[x.ext].src == Src::RootGlobal && exts_[x.ext].index == slot; },
            in.firstGate, in.numGates);
    if (in.numGates != 0) gatedIns_.push_back(in);
  }
}

bool ImageHost::sleepLayout(const g::Schedule& s, SleepMode mode) {
  sleepMode_ = mode;
  const g::SleepPlan& plan = s.sleep;
  planSegments_ = !plan.segments.empty();
  stageSegFirst_.assign(s.stages.size() + 1, 0);
  regionSeg_.assign(s.regions.size(), g::kNone);
  regionFillFirst_.assign(s.regions.size() + 1, 0);
  paramBits_.assign(params_.size(), 0);
  paramChanged_.assign(params_.size(), 1);
  dormantCapable_ = plan.dormantCapable;
  asleepSegs_ = restSegs_ = 0;
  hasPhases_ = foresees_ = false;
  if (mode == SleepMode::Off || plan.segments.empty() || plan.regions.size() != s.regions.size()) {
    segs_.clear();
    return true;
  }
  // CP.7: 1: only voice reducers that start at 0 write it, 2: something else does.
  std::vector<uint8_t> voiceSum(s.buffers.size(), 0);
  for (uint32_t i = 0; i < s.ops.size(); ++i)
    for (const g::Operand& o : s.outputsOf(s.ops[i])) {
      if (o.kind != g::Operand::Kind::Buffer || o.index >= voiceSum.size()) continue;
      const bool sum = s.ops[i].kind == g::OpKind::Reduce && !reduceInfos_[opInfo_[i]].isBool &&
                       reduceInfos_[opInfo_[i]].mode != ReduceMode::Highest && reduceInfos_[opInfo_[i]].mode != ReduceMode::Lowest;
      voiceSum[o.index] |= sum ? 1u : 2u;
    }
  float* auxp = auxMem_;
  for (uint32_t gi = 0; gi < plan.segments.size(); ++gi) {
    const g::SleepSegment& sg = plan.segments[gi];
    if (sg.stage >= s.stages.size() || s.stages[sg.stage].poly != g::Poly::Global) return fail("sleep segment outside a global stage");
    if (gi > 0 && sg.stage < plan.segments[gi - 1].stage) return fail("sleep segments out of stage order");
    if (sg.firstSource + sg.numSources > plan.sources.size() || sg.firstState + sg.numStates > plan.states.size() ||
        sg.firstParam + sg.numParams > plan.params.size() || plan.sourceWatch.size() != plan.sources.size() ||
        plan.paramWatch.size() != plan.params.size())
      return fail("sleep segment out of range");
    SegRun r;
    r.stage = sg.stage;
    r.liveWatch = sg.liveWatch;
    r.displays = sg.liveWatch != 0;
    r.voices = sg.voices;
    r.readBy = sg.readBy;
    r.firstSource = static_cast<uint32_t>(segSources_.size());
    for (uint32_t k = sg.firstSource; k < sg.firstSource + sg.numSources; ++k) {
      const g::Operand& o = plan.sources[k];
      if (!validOperand(s, o)) return fail("sleep source out of range");
      SegSource src;
      if (o.kind == g::Operand::Kind::External) {
        const g::External& x = s.externals[o.index];
        if (x.poly != g::Poly::Global) return fail("sleep source is a voice signal");
        src.ext = o.index;
        src.perFrame = x.rate == g::Rate::Audio ? 1u : 0u;
        if (exts_[o.index].src == Src::RootGlobal) src.inSlot = exts_[o.index].index;
      } else if (o.kind == g::Operand::Kind::Buffer) {
        if (bufPerGroup_[o.index]) return fail("sleep source is a per-group buffer");
        src.buf = resolve(o, 0);
        src.perFrame = isPatternOperand(s, o) ? 0u : lanesOfOperand(s, o) * factorOfOperand(s, o);
        src.voiceSum = voiceSum[o.index] == 1;
      } else {
        return fail("sleep source is neither an engine input nor a buffer");
      }
      src.watch = plan.sourceWatch[k];
      r.displays = r.displays || src.watch != 0;
      segSources_.push_back(src);
    }
    r.numSources = static_cast<uint32_t>(segSources_.size()) - r.firstSource;
    r.firstState = static_cast<uint32_t>(segStates_.size());
    for (uint32_t k = sg.firstState; k < sg.firstState + sg.numStates; ++k) {
      const g::SleepState& st = plan.states[k];
      if (st.entry >= s.state.entries.size() || s.state.entries[st.entry].arena != g::Poly::Global)
        return fail("sleep state is not a global state entry");
      const g::StateEntry& e = s.state.entries[st.entry];
      const bool byAtom = st.kind == g::SleepStateKind::Decay || st.kind == g::SleepStateKind::Converged;
      const size_t need = st.kind == g::SleepStateKind::Delay      ? sizeof(dsp::DelayState)
                          : st.kind == g::SleepStateKind::Phase    ? sizeof(dsp::PhasorState)
                          : st.kind == g::SleepStateKind::Smoother ? sizeof(dsp::GainState)
                          : byAtom                                 ? dsp::stateBytes(static_cast<dsp::Atom>(e.tag.kernel), e.init)
                                                                   : sizeof(float);
      if (st.kind == g::SleepStateKind::Decay && (e.tag.lanes != 1 || !dsp::hasDecayState(static_cast<dsp::Atom>(e.tag.kernel))))
        return fail("decaying sleep state is not a global filter");
      if (st.kind == g::SleepStateKind::Converged &&
          (e.tag.lanes != 1 || !dsp::hasConvergeState(static_cast<dsp::Atom>(e.tag.kernel))))
        return fail("converging sleep state is not a global follower");
      r.converges = r.converges || st.kind == g::SleepStateKind::Converged;
      r.hasDelay = r.hasDelay || st.kind == g::SleepStateKind::Delay;
      if (e.size < need) return fail("sleep state smaller than its kind");
      SegState ss;
      ss.ptr = globalState() + e.offset;
      ss.kind = st.kind;
      ss.atom = e.tag.kernel;
      ss.tail = std::max<uint32_t>(st.tail, 1u);
      ss.factor = std::max<uint32_t>(e.tag.factor, 1u);
      ss.watch = st.watch;
      if (st.kind == g::SleepStateKind::Phase) {  // CP.7
        if (st.op >= s.ops.size() || s.ops[st.op].numIn == 0) return fail("a sleeping phase has no phasor");
        const g::Operand& hz = s.inputs(s.ops[st.op])[0];
        if (!validOperand(s, hz) || hz.kind == g::Operand::Kind::External || !isPatternOperand(s, hz))
          return fail("a sleeping phase has no constant rate");
        ss.rate = resolve(hz, 0);
        r.hasPhase = hasPhases_ = true;
      }
      r.displays = r.displays || st.watch != 0;
      segStates_.push_back(ss);
    }
    r.numStates = static_cast<uint32_t>(segStates_.size()) - r.firstState;
    r.firstParam = static_cast<uint32_t>(segParams_.size());
    for (uint32_t k = sg.firstParam; k < sg.firstParam + sg.numParams; ++k) {
      if (plan.params[k] >= params_.size()) return fail("sleep param out of range");
      segParams_.push_back({plan.params[k], plan.paramWatch[k]});
      r.displays = r.displays || plan.paramWatch[k] != 0;
    }
    r.numParams = static_cast<uint32_t>(segParams_.size()) - r.firstParam;
    r.flag = reinterpret_cast<uint32_t*>(auxp + L_.sleepOff + gi);
    *r.flag = 0;
    segs_.push_back(r);
  }
  for (uint32_t k = 0; k <= s.stages.size(); ++k) {
    uint32_t first = static_cast<uint32_t>(segs_.size());
    for (uint32_t gi = 0; gi < segs_.size(); ++gi)
      if (segs_[gi].stage >= k) {
        first = gi;
        break;
      }
    stageSegFirst_[k] = first;
  }
  for (uint32_t r = 0; r < s.regions.size(); ++r) {
    const g::RegionSleep& rs = plan.regions[r];
    regionFillFirst_[r] = static_cast<uint32_t>(fills_.size());
    if (rs.segment == g::kNone) continue;
    if (rs.segment >= segs_.size() || rs.firstFill + rs.numFills > plan.fills.size()) return fail("region sleep out of range");
    if (s.regions[r].stage != s.stages[segs_[rs.segment].stage].index) return fail("region sleeps in another stage's segment");
    regionSeg_[r] = rs.segment;
    for (uint32_t k = rs.firstFill; k < rs.firstFill + rs.numFills; ++k) {
      const uint32_t b = plan.fills[k];
      if (b >= s.buffers.size() || bufPerGroup_[b]) return fail("sleep fill is not a shared buffer");
      FillRun f;
      f.ptr = buf() + L_.bufOff[b];
      f.perFrame = s.buffers[b].cls == g::Buffer::Class::Pattern ? 0u : static_cast<uint32_t>(s.buffers[b].lanes) * s.buffers[b].factor;
      fills_.push_back(f);
    }
  }
  regionFillFirst_[s.regions.size()] = static_cast<uint32_t>(fills_.size());
  for (uint32_t gi = 0; gi < segs_.size(); ++gi) {  // BR.C: each segment's analysis taps
    segs_[gi].firstTap = static_cast<uint32_t>(segTaps_.size());
    segs_[gi].firstVoiceTap = static_cast<uint32_t>(segVoiceTaps_.size());
    for (uint32_t r = 0; r < s.regions.size(); ++r) {
      if (regionSeg_[r] != gi) continue;
      for (uint32_t i = s.regions[r].firstOp; i < s.regions[r].firstOp + s.regions[r].numOps; ++i) {
        const g::Op& op = s.ops[i];
        if (op.kind != g::OpKind::Kernel || op.resource == g::kNone) continue;
        if (op.kernel == dsp::Atom::VoiceTap)  // CP.7
          if (const auto* t = static_cast<const VoiceTap*>(resource(dsp::Resource::VoiceTap, op.resource))) segVoiceTaps_.push_back(t);
        if (dsp::kernelInfo(op.kernel).resource != dsp::Resource::SignalTap) continue;
        auto* t = static_cast<TapRing*>(const_cast<void*>(resource(dsp::Resource::SignalTap, op.resource)));
        if (t != nullptr && std::find(segTaps_.begin() + segs_[gi].firstTap, segTaps_.end(), t) == segTaps_.end())
          segTaps_.push_back(t);
        segs_[gi].tapWatch |= s.watchOf.empty() ? 0 : s.watchOf[i];
      }
    }
    segs_[gi].numVoiceTaps = static_cast<uint32_t>(segVoiceTaps_.size()) - segs_[gi].firstVoiceTap;
    segs_[gi].displays = segs_[gi].displays || segs_[gi].numVoiceTaps != 0;
    segs_[gi].moves = segs_[gi].readBy != 0 || segs_[gi].voices || segs_[gi].liveWatch != 0 || segs_[gi].numVoiceTaps != 0;
    foresees_ = foresees_ || segs_[gi].readBy != 0 || segs_[gi].numVoiceTaps != 0;
    segs_[gi].numTaps = static_cast<uint32_t>(segTaps_.size()) - segs_[gi].firstTap;
    segs_[gi].displays = segs_[gi].displays || segs_[gi].numTaps != 0;
  }
  gateLayout(s);
  return true;
}

namespace {

// Exactly ±0 over n floats (bools: false). Looks at the last float first: a sounding signal is caught at once.
inline bool allSilent(const float* p, uint32_t n) noexcept {  // RT-safe
  if (n == 0) return true;
  if ((std::bit_cast<uint32_t>(p[n - 1]) & 0x7FFFFFFFu) != 0) return false;
  const __m256i abs = _mm256_set1_epi32(0x7FFFFFFF);
  __m256i acc = _mm256_setzero_si256();
  uint32_t i = 0;
  for (; i + 8 <= n; i += 8) acc = _mm256_or_si256(acc, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p + i)));
  uint32_t tail = 0;
  for (; i < n; ++i) tail |= std::bit_cast<uint32_t>(p[i]);
  return _mm256_testz_si256(acc, abs) != 0 && (tail & 0x7FFFFFFFu) == 0;
}

inline bool small(float v) noexcept { return std::fabs(v) <= kSleepEpsilon; }  // NaN: false

// AQ.23: how many ring frames of a segment's delay lines one block looks at, and how many it zeroes, besides twice what it
// writes into each (so either gets done whatever the block and the factor). A line may hold seconds at an oversampled rate
// (5 s at 8x: 1.9 M frames; a reverb's forty lines 2.5 M): at once, that is milliseconds of one block of the audio thread.
constexpr uint32_t kDelayLookFrames = 8192;
constexpr uint32_t kDelayFlushFrames = 32768;

// Ring frames [from, to) from the newest: one past the first value > ε met (NaN: one), `from` when there is none; `some`:
// a value after it is not ±0. While a tail rings, its newest frames end the look.
uint32_t lookBack(const float* ring, uint32_t mask, uint32_t from, uint32_t to, bool& some) noexcept {  // RT-safe
  const __m256 sign = _mm256_set1_ps(-0.0f), eps = _mm256_set1_ps(kSleepEpsilon), zero = _mm256_setzero_ps();
  uint32_t pos = to;
  while (pos != from) {
    const uint32_t end = ((pos - 1) & mask) + 1;  // ring[0 … end) lies before pos in one piece
    uint32_t n = std::min(pos - from, end);
    const float* p = ring + end;
    for (; n >= 8; n -= 8, p -= 8, pos -= 8) {
      const __m256 a = _mm256_andnot_ps(sign, _mm256_loadu_ps(p - 8));
      const auto loud = static_cast<uint32_t>(_mm256_movemask_ps(_mm256_cmp_ps(a, eps, _CMP_NLE_UQ)));
      const auto set = static_cast<uint32_t>(_mm256_movemask_ps(_mm256_cmp_ps(a, zero, _CMP_NEQ_UQ)));
      if (loud != 0) {
        const uint32_t after = static_cast<uint32_t>(std::bit_width(loud));  // one past the newest loud lane
        some = some || (set >> after) != 0;
        return pos - 8 + after;
      }
      some = some || set != 0;
    }
    for (; n > 0; --n, --p, --pos) {
      if (!small(p[-1])) return pos;
      some = some || p[-1] != 0.0f;
    }
  }
  return from;
}

}  // namespace

// ---- DQ.1a: voice cones ------------------------------------------------------------------------------------------

bool ImageHost::coneLayout(const g::Schedule& s, SleepMode mode) {
  const g::VoiceConePlan& plan = s.cones;
  cones_.clear();
  coneStates_.clear();
  coneFills_.clear();
  stageConeFirst_.assign(s.stages.size() + 1, 0);
  regionCone_.assign(s.regions.size(), g::kNone);
  coneFillFirst_.assign(s.regions.size() + 1, 0);
  coneRecords_.assign(s.stages.size(), ConeRecord{});
  for (uint32_t k = 0; k < s.stages.size(); ++k) coneRecords_[k] = ConeRecord{this, k};
  coneFlag_.assign(std::max<size_t>(plan.cones.size(), 1), 0);
  if (mode != SleepMode::On || !plan.any() || plan.regions.size() != s.regions.size()) {
    std::fill(stageConeFirst_.begin(), stageConeFirst_.end(), 0u);
    return true;
  }
  for (uint32_t c = 0; c < plan.cones.size(); ++c) {
    const g::VoiceCone& vc = plan.cones[c];
    if (vc.stage >= s.stages.size() || s.stages[vc.stage].poly != g::Poly::Voice) return fail("voice cone outside a voice stage");
    if (c > 0 && vc.stage < plan.cones[c - 1].stage) return fail("voice cones out of stage order");
    if (vc.cond.kind != g::Operand::Kind::Buffer || vc.cond.index >= s.buffers.size() ||
        s.buffers[vc.cond.index].cls != g::Buffer::Class::Pattern)
      return fail("a voice cone's condition is not a pattern buffer");
    if (vc.firstState + vc.numStates > plan.states.size()) return fail("voice cone states out of range");
    ConeRun cr;
    cr.cond = vc.cond;
    cr.firstState = static_cast<uint32_t>(coneStates_.size());
    for (uint32_t q = vc.firstState; q < vc.firstState + vc.numStates; ++q) {
      const g::SleepState& st = plan.states[q];
      if (st.entry >= s.state.entries.size() || s.state.entries[st.entry].arena != g::Poly::Voice ||
          s.state.entries[st.entry].side != (st.kind == g::SleepStateKind::Ramp))
        return fail("a voice cone's state is not a voice state");
      const g::StateEntry& e = s.state.entries[st.entry];
      ConeState cs;
      cs.offset = e.offset;
      cs.kind = st.kind;
      if (st.kind == g::SleepStateKind::Memory) {
        const dsp::LaneStateInfo li = dsp::laneStateInfo(static_cast<dsp::Atom>(e.tag.kernel));
        if (li.kind != dsp::LaneState::PerLane || li.perLaneBytes == 0 || li.perLaneBytes > e.size)
          return fail("a voice cone's memory state has no per-lane words");
        cs.words = li.perLaneBytes / 4;
      } else if (st.kind == g::SleepStateKind::Ramp) {
        if (e.size < sizeof(dsp::ParamRampState)) return fail("a voice cone's ramp state is too small");
      } else if (st.kind != g::SleepStateKind::SampleRead || e.size < sizeof(dsp::SampleReadState)) {
        return fail("a voice cone's state kind is not checkable");
      }
      coneStates_.push_back(cs);
    }
    cr.numStates = static_cast<uint32_t>(coneStates_.size()) - cr.firstState;
    cones_.push_back(cr);
    stageConeFirst_[vc.stage + 1] = c + 1;
  }
  for (uint32_t k = 1; k <= s.stages.size(); ++k) stageConeFirst_[k] = std::max(stageConeFirst_[k], stageConeFirst_[k - 1]);
  for (uint32_t r = 0; r < s.regions.size(); ++r) {
    const g::VoiceConeRegion& vr = plan.regions[r];
    coneFillFirst_[r] = static_cast<uint32_t>(coneFills_.size());
    if (vr.cone == g::kNone) continue;
    if (vr.cone >= plan.cones.size() || vr.firstFill + vr.numFills > plan.fills.size()) return fail("voice cone region out of range");
    regionCone_[r] = vr.cone;
    for (uint32_t q = vr.firstFill; q < vr.firstFill + vr.numFills; ++q) {
      const uint32_t b = plan.fills[q];
      if (b >= s.buffers.size() || s.buffers[b].perGroup) return fail("a voice cone fills a per-group buffer");
      FillRun f;
      f.ptr = bufMem_ + L_.bufOff[b];
      f.perFrame = s.buffers[b].cls == g::Buffer::Class::Pattern ? 0u : static_cast<uint32_t>(s.buffers[b].lanes) * s.buffers[b].factor;
      coneFills_.push_back(f);
    }
  }
  coneFillFirst_[s.regions.size()] = static_cast<uint32_t>(coneFills_.size());
  return true;
}

namespace {
// Bit l set: lane l of the 8 floats at p is not ±0.
inline uint32_t nonzeroLanes(const void* p) noexcept {
  const __m256i v = _mm256_and_si256(_mm256_loadu_si256(static_cast<const __m256i*>(p)), _mm256_set1_epi32(0x7FFFFFFF));
  return ~static_cast<uint32_t>(_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpeq_epi32(v, _mm256_setzero_si256())))) & 0xFFu;
}
}  // namespace

// Per cone of the stage, for the group being run (run_): H holds when its condition is ±0 in every checked lane and
// its states are quiescent there (memories ≤ ε, then flushed to exactly 0; playheads stopped; ramps at rest on 0).
void ImageHost::decideCones(uint32_t stage) noexcept {  // RT-safe
  if (stage + 1 >= stageConeFirst_.size()) return;
  const uint32_t lanes = run_.laneMask & 0xFFu, gi = run_.group;
  // The lanes H must hold in: the occupied ones when a free lane's state is reset before a note starts in it (what a
  // free lane computes is then never heard or read), else all 8.
  const uint32_t check = voices_ != nullptr && voices_->freeLanesReset ? lanes : 0xFFu;
  const __m256i bits = _mm256_setr_epi32(1, 2, 4, 8, 16, 32, 64, 128);
  const __m256 checkV = _mm256_castsi256_ps(_mm256_cmpeq_epi32(_mm256_and_si256(_mm256_set1_epi32(static_cast<int>(check)), bits), bits));
  const __m256 absMask = _mm256_castsi256_ps(_mm256_set1_epi32(0x7FFFFFFF));
  const __m256 eps = _mm256_set1_ps(kSleepEpsilon);
  uint32_t* flags = reinterpret_cast<uint32_t*>(auxMem_ + L_.coneOff);
  std::byte* vs = voiceState(gi);
  for (uint32_t c = stageConeFirst_[stage]; c < stageConeFirst_[stage + 1]; ++c) {
    const ConeRun& cr = cones_[c];
    bool asleep = lanes != 0 && (nonzeroLanes(resolve(cr.cond, gi)) & check) == 0;
    bool flush = false;
    for (uint32_t q = cr.firstState; q < cr.firstState + cr.numStates && asleep; ++q) {
      const ConeState& st = coneStates_[q];
      switch (st.kind) {
        case g::SleepStateKind::Ramp: {  // at rest on 0 (rem 0, target ±0), or not started (it starts at its input)
          const auto* rs = reinterpret_cast<const dsp::ParamRampState*>(sideVoiceState(gi) + st.offset);
          const uint32_t moving = static_cast<uint32_t>(_mm256_movemask_ps(_mm256_cmp_ps(_mm256_loadu_ps(rs->rem), _mm256_setzero_ps(), _CMP_NEQ_UQ)));
          asleep = (nonzeroLanes(rs->started) & (moving | nonzeroLanes(rs->target)) & check) == 0;
          break;
        }
        case g::SleepStateKind::SampleRead:
          asleep = (nonzeroLanes(reinterpret_cast<const dsp::SampleReadState*>(vs + st.offset)->active) & check) == 0;
          break;
        default: {  // Memory: per-lane words (lane = word mod 8), ≤ ε (NaN: awake)
          const auto* w = reinterpret_cast<const float*>(vs + st.offset);
          uint32_t k = 0, loud = 0, small = 0;
          for (; k + 8 <= st.words; k += 8) {
            const __m256 a = _mm256_and_ps(_mm256_loadu_ps(w + k), absMask);
            loud |= static_cast<uint32_t>(_mm256_movemask_ps(_mm256_cmp_ps(a, eps, _CMP_NLE_UQ)));
            small |= static_cast<uint32_t>(_mm256_movemask_ps(_mm256_cmp_ps(a, _mm256_setzero_ps(), _CMP_NEQ_UQ)));
          }
          for (; k < st.words; ++k) {
            const float a = std::fabs(w[k]);
            loud |= !(a <= kSleepEpsilon) ? 1u << (k & 7u) : 0u;
            small |= a != 0.0f ? 1u << (k & 7u) : 0u;
          }
          asleep = (loud & check) == 0;
          flush = flush || (small & check) != 0;
          break;
        }
      }
    }
    if (asleep && flush) {  // the residue of the checked lanes' memories to exactly 0 (what H assumes)
      for (uint32_t q = cr.firstState; q < cr.firstState + cr.numStates; ++q) {
        const ConeState& st = coneStates_[q];
        if (st.kind != g::SleepStateKind::Memory) continue;
        auto* w = reinterpret_cast<float*>(vs + st.offset);
        uint32_t k = 0;
        for (; k + 8 <= st.words; k += 8) _mm256_storeu_ps(w + k, _mm256_andnot_ps(checkV, _mm256_loadu_ps(w + k)));
        for (; k < st.words; ++k)
          if ((check >> (k & 7u)) & 1u) w[k] = 0.0f;
      }
      ++sleepStats_.flushes;
    }
    sleepStats_.coneSkips += asleep ? 1u : 0u;
    coneFlag_[c] = asleep ? 1 : 0;
    flags[c] = asleep ? 1u : 0u;
  }
}

void ImageHost::fillConeRegion(uint32_t region, uint32_t frames) noexcept {  // RT-safe
  for (uint32_t k = coneFillFirst_[region]; k < coneFillFirst_[region + 1]; ++k) {
    const FillRun& f = coneFills_[k];
    std::memset(f.ptr, 0, sizeof(float) * (f.perFrame == 0 ? 8u : frames * f.perFrame));
  }
}

void ImageHost::fillRegion(uint32_t region, uint32_t frames) noexcept {  // RT-safe
  for (uint32_t k = regionFillFirst_[region]; k < regionFillFirst_[region + 1]; ++k) {
    const FillRun& f = fills_[k];
    std::memset(f.ptr, 0, sizeof(float) * (f.perFrame == 0 ? 8u : frames * f.perFrame));
  }
}

bool ImageHost::regionFillsSilent(uint32_t region, uint32_t frames) const noexcept {  // RT-safe
  for (uint32_t k = regionFillFirst_[region]; k < regionFillFirst_[region + 1]; ++k) {
    const FillRun& f = fills_[k];
    if (!allSilent(f.ptr, f.perFrame == 0 ? 8u : frames * f.perFrame)) return false;
  }
  return true;
}

// Whether the segment's states have decayed (see the header); flushes them when they have. AU.dsp: a state flushed
// since the segment last woke is exactly at rest (silent input keeps it there) and is not looked at again; Converged
// states are checked only after a block that ran from the flushed others (g.settled): asleep once none moved in it.
bool ImageHost::segmentQuiescent(SegRun& g, uint32_t frames) noexcept {  // RT-safe
  g.clean = false;  // (it may set small / flushed)
  bool quiet = true;
  RingWork look{kDelayLookFrames};
  // AQ.8: a state only an unwatched display reads: paused where it is, neither waited for nor touched.
  const auto paused = [this](const SegState& st) noexcept { return st.watch != 0 && (st.watch & watchMask_) == 0; };
  for (uint32_t k = g.firstState; k < g.firstState + g.numStates; ++k) {
    SegState& st = segStates_[k];
    if (st.kind == g::SleepStateKind::Delay && paused(st)) st.known = false;  // (it runs on unseen)
    if (st.flushed || paused(st) || (!quiet && st.kind != g::SleepStateKind::Delay)) continue;  // a delay's looks keep up
    switch (st.kind) {
      case g::SleepStateKind::Memory:
        quiet = small(*reinterpret_cast<const float*>(st.ptr));
        break;
      case g::SleepStateKind::Smoother:
        quiet = (std::bit_cast<uint32_t>(reinterpret_cast<const dsp::GainState*>(st.ptr)->d[0]) & 0x7FFFFFFFu) == 0;
        break;
      case g::SleepStateKind::Settled: break;
      case g::SleepStateKind::Phase: break;  // CP.7: movePhases
      case g::SleepStateKind::Converged: break;  // below, once the others are flushed
      case g::SleepStateKind::Decay:
        quiet = dsp::decayStateSmall(static_cast<dsp::Atom>(st.atom), st.ptr, kSleepEpsilon, st.small);
        st.small = quiet;
        break;
      case g::SleepStateKind::Delay: quiet = lookAtDelay(st, g.unseen, frames, look) && quiet; break;
    }
  }
  g.unseen = 0;
  sleepStats_.delayWork = std::max(sleepStats_.delayWork, look.done);
  if (!quiet) return false;
  // AQ.8: a watched display goes on (TapRing::hold) at what silence computes: one block of it first. AU.dsp (H4): so do
  // followers, whose inputs are the exact constants only in a block that ran from the flushed others.
  // CP.7: and so does what may run on while it rests: from states that are exactly 0.
  const bool settles = g.converges || g.moves || (g.tapWatch & watchMask_) != 0;
  // AQ.23: the delay lines first: a long one takes several blocks. Asleep it goes on (nobody reads it; what a wake finds of
  // it is ≤ ε); a segment that has to run from the flushed state waits for it. Shadow runs from it at once.
  RingWork flush{sleepMode_ == SleepMode::Shadow && !settles ? 1u << 31 : kDelayFlushFrames};
  const bool rings = !g.hasDelay || flushDelays(g, settles ? frames : 0u, flush);
  if (!rings && settles) return false;
  g.flushing = !rings;
  for (uint32_t k = g.firstState; k < g.firstState + g.numStates; ++k) {  // flush the ≤ ε residue
    SegState& st = segStates_[k];
    if (st.flushed || st.kind == g::SleepStateKind::Converged || paused(st)) continue;
    st.flushed = true;
    if (st.kind == g::SleepStateKind::Delay) continue;  // flushDelays
    if (st.kind == g::SleepStateKind::Decay) {
      if (dsp::decayStateFlush(static_cast<dsp::Atom>(st.atom), st.ptr)) ++sleepStats_.flushes;  // ≤ ε → exactly 0
    } else if (st.kind == g::SleepStateKind::Memory) {
      float& v = *reinterpret_cast<float*>(st.ptr);
      if ((std::bit_cast<uint32_t>(v) & 0x7FFFFFFFu) != 0) {
        v = 0.0f;
        ++sleepStats_.flushes;
      }
    }
  }
  if (!settles) return true;
  if (!g.settled) {
    g.settled = true;
    return false;
  }
  // Then each follower that did not move in it sits at its fixed point: exactly where it would stay (one that decayed
  // to ≤ ε toward 0 is set to 0; a lane already checked keeps its answer: the calls are idempotent).
  for (uint32_t k = g.firstState; k < g.firstState + g.numStates; ++k) {
    SegState& st = segStates_[k];
    if (st.kind == g::SleepStateKind::Converged && !paused(st) &&
        !dsp::convergeStateStill(static_cast<dsp::Atom>(st.atom), st.ptr, kSleepEpsilon))
      return false;
  }
  return true;
}

// AQ.23: a delay line under silent sources: whether nothing in its reach is > ε. From the newest frame back: what was
// written since the last look (`unseen` frames of the block's rate), then what is older and was not looked at yet, up to
// a loud frame, whose distance is all that counts from then on; twice what a block writes and work.left at most, the rest
// in the blocks after.
bool ImageHost::lookAtDelay(SegState& st, uint32_t unseen, uint32_t frames, RingWork& work) noexcept {  // RT-safe
  const auto& d = *reinterpret_cast<const dsp::DelayState*>(st.ptr);
  if (d.lanes != 1) return false;
  const uint32_t w = d.writePos, reach = std::min(st.tail, d.capacity);
  if (!st.known || uint64_t{unseen} * st.factor >= d.capacity) {  // nothing is known, or it is all overwritten
    st.known = true;
    st.edge = st.dirty = st.flushing = false;
    st.lo = st.hi = w;
  }
  const uint32_t own = 2 * frames * st.factor, most = own + work.left;
  uint32_t left = most;
  if (st.hi != w) {
    const uint32_t from = w - std::min(w - st.hi, left);
    bool some = false;
    const uint32_t lo = lookBack(d.ring(), d.mask, from, w, some);
    if (lo != from || from != st.hi) {  // a loud frame, or more than one look takes: what is older starts afresh
      st.edge = lo != from;
      st.dirty = some;
      st.lo = lo;
    } else {
      st.dirty = st.dirty || some;
    }
    left -= w - lo;
    st.hi = w;
  }
  if (!st.edge && left != 0 && w - st.lo < reach) {
    const uint32_t from = st.lo - std::min(reach - (w - st.lo), left);
    const uint32_t lo = lookBack(d.ring(), d.mask, from, st.lo, st.dirty);
    left -= st.lo - lo;
    st.edge = lo != from;
    st.lo = lo;
  }
  work.done += most - left;
  work.left = std::min(work.left, left);
  if (w - st.lo < reach) return false;
  st.lo = w - reach;  // (older frames cannot be read: the distance stays comparable)
  return small(d.apY1[0]);
}

// AQ.23: what is not ±0 in the reach of the segment's delay lines (quiet: ≤ ε) → 0, the oldest frames first, work.left of
// them and twice what a block of `frames` writes into each line (0: the segment sleeps, nothing is written); true once
// there is nothing left.
bool ImageHost::flushDelays(SegRun& g, uint32_t frames, RingWork& work) noexcept {  // RT-safe
  bool done = true;
  for (uint32_t k = g.firstState; k < g.firstState + g.numStates; ++k) {
    SegState& st = segStates_[k];
    if (st.kind != g::SleepStateKind::Delay || (st.watch != 0 && (st.watch & watchMask_) == 0)) continue;
    auto& d = *reinterpret_cast<dsp::DelayState*>(st.ptr);
    if ((std::bit_cast<uint32_t>(d.apY1[0]) & 0x7FFFFFFFu) != 0) {
      d.apY1[0] = 0.0f;
      ++sleepStats_.flushes;
    }
    if (!st.dirty) continue;
    const uint32_t w = d.writePos, reach = std::min(st.tail, d.capacity);
    uint32_t pos = st.flushing && w - st.cleanTo < reach ? st.cleanTo : w - reach;
    const uint32_t own = 2 * frames * st.factor, n0 = std::min(w - pos, own + work.left), end = pos + n0;
    work.left -= n0 > own ? n0 - own : 0u;
    work.done += n0;
    for (float* ring = d.ring(); pos != end;) {
      const uint32_t at = pos & d.mask, n = std::min(end - pos, d.capacity - at);
      std::memset(ring + at, 0, sizeof(float) * n);
      pos += n;
    }
    st.cleanTo = end;
    st.flushing = st.dirty = end != w;
    if (st.dirty) done = false;
    else ++sleepStats_.flushes;
  }
  if (sleepMode_ == SleepMode::On) sleepStats_.delayWork = std::max(sleepStats_.delayWork, work.done);
  return done;
}

bool ImageHost::closed(uint32_t first, uint32_t n) const noexcept {  // RT-safe
  for (uint32_t k = first; k < first + n; ++k) {
    const dsp::GainState& s = *gates_[k];
    if (s.started[0] == 0.0f || s.target[0] != 0.0f || s.d[0] != 0.0f) return false;
  }
  return true;
}

// CP.7: whether what segment g waits for is silent in this block. `early`: asked in an earlier stage, for a segment it reads:
// then a value of the stages between counts as loud, but for the voices' sums of a block without voices.
bool ImageHost::sourcesSilent(const SegRun& g, const ProcessContext& ctx, uint32_t frames, bool early) const noexcept {  // RT-safe
  const float* seen = nullptr;  // (one buffer may be listed through several inputs)
  for (uint32_t k = g.firstSource; k < g.firstSource + g.numSources; ++k) {
    const SegSource& src = segSources_[k];
    if (src.watch != 0 && (src.watch & watchMask_) == 0) continue;  // AQ.8 (schedule.h "Displays")
    if (src.inSlot != g::kNone && ctx.inSilent != nullptr && src.inSlot < ctx.numIn && ctx.inSilent[src.inSlot] != 0) continue;
    if (src.numGates != 0 && closed(src.firstGate, src.numGates)) continue;
    if (early && src.buf != nullptr) {
      if (!src.voiceSum || voicesRun_) return false;
      continue;
    }
    const float* p = src.buf != nullptr ? src.buf : extPtr(src.ext, 0);
    if (p == seen) continue;
    if (!allSilent(p, src.perFrame == 0 ? 8u : frames * src.perFrame)) return false;
    seen = p;
  }
  return true;
}

// Whether a param the segment wakes on changed in this block (whichever values rest on a curve: a published one wakes all).
bool ImageHost::wakingParam(const SegRun& g) const noexcept {  // RT-safe
  if (curvesChanged_) return true;
  if (!paramsChanged_) return false;  // PX.3 (X8): every paramChanged_ is 0 (begin())
  for (uint32_t k = g.firstParam; k < g.firstParam + g.numParams; ++k)
    if (paramChanged_[segParams_[k].slot] != 0 && (segParams_[k].watch == 0 || (segParams_[k].watch & watchMask_) != 0)) return true;
  return false;
}

// CP.7: whether a voice or a display reads what moves in the segment although its sources are silent (an LFO), or may.
bool ImageHost::readMoving(const SegRun& g) const noexcept {  // RT-safe
  return (g.liveWatch & watchMask_) != 0 || (g.voices && voicesRun_) || g.looked;
}

// CP.7: of the segments [first, end): one that a segment reads which does not sleep in this block does not sleep either
// (`will` of the later ones is what foresee() or decideSleep() left). Ends: each round but the last takes one out.
void ImageHost::sleepWithReaders(uint32_t first, uint32_t end) noexcept {  // RT-safe
  for (bool again = true; again;) {
    again = false;
    for (uint32_t gi = end; gi-- > first;) {
      SegRun& g = segs_[gi];
      if (!g.will || g.readBy == 0) continue;
      for (uint32_t k = stageSegFirst_[g.stage]; k < segs_.size() && g.will; ++k)
        if (k != gi && ((g.readBy >> (k & 31u)) & 1u) != 0 && !segs_[k].will) g.will = false;
      again = again || !g.will;
    }
  }
}

// CP.7, before the first stage: which segments will sleep in this block, for those of earlier stages that they read. Said
// only of one that decideSleep() is then sure to find asleep: it is, and nothing known by now wakes it.
void ImageHost::foresee(const ProcessContext& ctx, uint32_t frames) noexcept {  // RT-safe
  for (SegRun& g : segs_) {
    g.looked = false;
    for (uint32_t k = g.firstVoiceTap; k < g.firstVoiceTap + g.numVoiceTaps && !g.looked; ++k) g.looked = segVoiceTaps_[k]->wanted();
    g.will = g.asleep && g.rampLeft == 0 && !(ctx.viewArrived && g.displays) && !firstBlock_ && !wakingParam(g) && !readMoving(g) &&
             sourcesSilent(g, ctx, frames, true);
  }
  sleepWithReaders(0, static_cast<uint32_t>(segs_.size()));
}

// CP.7: the phases of a sleeping segment after `frames` more, as its phasors would have left them.
void ImageHost::movePhases(const SegRun& g, uint32_t frames) noexcept {  // RT-safe
  for (uint32_t k = g.firstState; k < g.firstState + g.numStates; ++k) {
    const SegState& st = segStates_[k];
    if (st.kind == g::SleepStateKind::Phase) reinterpret_cast<dsp::PhasorState*>(st.ptr)->phase[0] += st.inc * (frames * st.factor);
  }
}

void ImageHost::advanceIdle(uint32_t frames) noexcept {  // RT-safe
  for (const SegRun& g : segs_)
    if (g.hasPhase && g.asleep) movePhases(g, frames);
}

void ImageHost::decideSleep(uint32_t stage, const ProcessContext& ctx, uint32_t frames) noexcept {  // RT-safe
  const uint32_t first = stageSegFirst_[stage], end = stageSegFirst_[stage + 1];
  for (uint32_t gi = first; gi < end; ++gi) {
    SegRun& g = segs_[gi];
    const bool silentIn = sourcesSilent(g, ctx, frames, false);
    // EX.x-fix-settle: while the ramp of a param it wakes on moves, a smoother follows a moving target: awake until
    // the ramp ends, so it falls asleep AT its target. (Asleep mid-ramp, a gain kept the target of the block it fell
    // asleep in, and the next sound faded from there: a stopped locate's automation value reached it only once the
    // transport played.) A ramp lasts the stage's ramp length (kParamRampSeconds) after a change: nothing at rest.
    // AU.dsp (RB-DY M1): per segment, from its own params' changes (rampLeft; the stage's ramps of other params keep
    // it awake no longer).
    // (CP.7: before its first block nothing has computed the rates its phases would go on at.)
    bool changed = wakingParam(g) || (g.hasPhase && firstBlock_);
    if (changed && anyRamps_ && rampStage_[stage]) g.rampLeft = rampFrames_[stage];
    changed = changed || g.rampLeft != 0 || (ctx.viewArrived && g.displays);  // (BR22.F)
    if (!silentIn || changed) {
      if (g.rests) --restSegs_;
      g.rests = false;
      g.settled = false;
      g.flushing = false;
      // PX.3 (X8): an awake segment whose states nothing marked since its last reset skips the walk.
      if (!g.clean) {
        for (uint32_t k = g.firstState; k < g.firstState + g.numStates; ++k) segStates_[k].small = segStates_[k].flushed = false;
        g.clean = true;
      }
      // What this block writes into the delay lines is looked at at the next look like any other write (CP.4: a block
      // awake for a param change writes what the region computes: zeros from a silent region).
    } else if (!g.rests && segmentQuiescent(g, frames)) {
      g.rests = true;
      ++restSegs_;
    }
    g.will = g.rests && !readMoving(g);
  }
  if (foresees_) sleepWithReaders(first, end);
  for (uint32_t gi = first; gi < end; ++gi) {
    SegRun& g = segs_[gi];
    const bool asleep = g.will;
    if (asleep && !g.asleep) {
      ++sleepStats_.sleeps;
      ++asleepSegs_;
      if (g.hasPhase)  // CP.7: their rates are what they were in the block before: nothing changed since
        for (uint32_t k = g.firstState; k < g.firstState + g.numStates; ++k)
          if (SegState& st = segStates_[k]; st.kind == g::SleepStateKind::Phase)
            st.inc = dsp::phaseIncrement(*reinterpret_cast<const dsp::PhasorState*>(st.ptr), st.rate[0]);
    } else if (asleep && g.flushing) {
      RingWork flush{kDelayFlushFrames};
      g.flushing = !flushDelays(g, 0, flush);
    } else if (!asleep && g.asleep) {
      ++sleepStats_.wakes;
      --asleepSegs_;
    }
    g.asleep = asleep;
    if (g.asleep) ++sleepStats_.asleepBlocks;
    g.skip = g.asleep && sleepMode_ == SleepMode::On;
    *g.flag = g.skip ? 0xFFFFFFFFu : 0u;
    if (g.skip && g.hasPhase) movePhases(g, frames);
    if (!g.skip) g.unseen = std::min(g.unseen, 1u << 30) + frames;  // its delay lines are written
    if (g.skip)  // BR.C: a skipped signal_tap writes nothing: its taps go on at what stands there (BR22.F; silence: 0)
      for (uint32_t k = g.firstTap; k < g.firstTap + g.numTaps; ++k) segTaps_[k]->hold(frames);
  }
}

// MX.19: the arena was rewritten under the image (ProjectProgram::resetState): nothing it knew about its state holds.
// Every segment wakes with no small / flushed marks and its delay scans start afresh (a reset ring's positions start
// at 0 again), and the next block counts as a first one (every param changed: memo regions and ramps run as in a
// fresh image's first block). The block after then decides sleep from the reset state as usual.
void ImageHost::stateReset() noexcept {  // RT-safe
  for (SegRun& g : segs_) {
    g.asleep = false;
    g.rests = false;
    g.skip = false;
    g.settled = false;
    g.flushing = false;
    g.clean = true;
    if (g.flag != nullptr) *g.flag = 0u;
  }
  asleepSegs_ = restSegs_ = 0;
  for (SegState& st : segStates_) {
    st.known = false;
    st.small = st.flushed = false;
  }
  firstBlock_ = true;
}

void ImageHost::sleepReports(ProcessContext& ctx, bool anyVoice, bool outsSilent) noexcept {  // RT-safe
  // PX.3 (X8): the asleep count decideSleep keeps, not a walk of every segment.
  bool done = (sleepMode_ != SleepMode::Off || !planSegments_) && restSegs_ == segs_.size();  // Off: never done
  for (const PluginInfo& pi : pluginInfos_) done = done && (pi.slot == nullptr || !pi.slot->ringing());  // BR22.M
  ctx.tailsDone = done;
  bool dormant = done && asleepSegs_ == segs_.size() && outsSilent && !anyVoice && dormantCapable_ && sleepMode_ != SleepMode::Off;
  // VS.47: a ramp of a lane that moves ends with every call; the call after the last change has to see that the lane stands, or its
  // next change, whenever that is, would go on from this one. (`active` alone stays set after the last call of a 20 ms ramp.)
  for (size_t k = 0; dormant && k < globalRamps_.size(); ++k) {
    const dsp::ParamRampState& r = *globalRamps_[k];
    dormant = r.rem[0] == 0.0f && !(r.active != 0 && r.started[0] > 0.0f);
  }
  // CP.7: and until the last delay line is cleared: a unit that is skipped would leave the rest of it for the wake.
  for (size_t k = 0; dormant && k < segs_.size(); ++k) dormant = !segs_[k].flushing;
  ctx.dormant = dormant;
  if (dormant && ctx.inClosed != nullptr) {  // CP.7: once, as it falls asleep: the caller does not run it again meanwhile
    std::memset(ctx.inClosed, 0, ctx.numIn);
    for (const GatedIn& in : gatedIns_)
      if (in.slot < ctx.numIn && closed(in.firstGate, in.numGates)) ctx.inClosed[in.slot] = 1;
  }
  firstBlock_ = false;
}

// ---- per block --------------------------------------------------------------------------------------------------

// PX.3 (X8): an audio-rate transport.beat / bar phase, four frames at a time in double (the scalar rampValue's exact
// arithmetic: beat + f · beatsPerFrame, then (beat − barStart) / beatsPerBar, its fraction), not one frame per pass
// with the source re-tested (the session scenario's most sampled host function).
void ImageHost::transportRamp(ExtRun& e, const TransportSnapshot& tr, uint32_t frames) noexcept {  // RT-safe
  const bool wrapped = e.src == Src::TransportBeatMod, beatOnly = wrapped || e.src == Src::TransportBeat;
  const double bpb = tr.beatsPerBar > 0.0 ? tr.beatsPerBar : 4.0;
  const __m256d bar0 = _mm256_set1_pd(tr.barStartBeat), bars = _mm256_set1_pd(bpb);
  const __m128 one = _mm_set1_ps(1.0f), below = _mm_set1_ps(0.99999994f);
  const __m256d four = _mm256_set1_pd(4.0);
  // Frames [from, to) on the line beat0 + (f − from) · step (PX.8: a jump inside the block starts a second line).
  auto line = [&](uint32_t from, uint32_t to, double beat0, double step) noexcept {
    if (wrapped) beat0 = g::beatMod(beat0);  // (its first frame decides: a line may run a block past the edge)
    const __m256d b0 = _mm256_set1_pd(beat0), st = _mm256_set1_pd(step);
    __m256d idx = _mm256_setr_pd(0.0, 1.0, 2.0, 3.0);
    uint32_t f = from;
    for (; f + 4 <= to; f += 4, idx = _mm256_add_pd(idx, four)) {
      const __m256d beat = _mm256_add_pd(b0, _mm256_mul_pd(idx, st));
      if (beatOnly) {
        _mm_storeu_ps(e.own + f, _mm256_cvtpd_ps(beat));
        continue;
      }
      const __m256d b = _mm256_div_pd(_mm256_sub_pd(beat, bar0), bars);
      const __m128 ph = _mm256_cvtpd_ps(_mm256_sub_pd(b, _mm256_floor_pd(b)));
      _mm_storeu_ps(e.own + f, _mm_blendv_ps(below, ph, _mm_cmplt_ps(ph, one)));
    }
    for (; f < to; ++f) {
      const double beat = beat0 + static_cast<double>(f - from) * step;
      if (beatOnly) {
        e.own[f] = static_cast<float>(beat);
        continue;
      }
      const double b = (beat - tr.barStartBeat) / bpb;
      const float ph = static_cast<float>(b - std::floor(b));
      e.own[f] = ph < 1.0f ? ph : 0.99999994f;
    }
  };
  const uint32_t j = std::min(tr.jumpFrame, frames);
  line(0, j, tr.beat, tr.beatsPerFrame);
  if (j < frames) line(j, frames, tr.jumpBeat, tr.jumpBeatsPerFrame);
}

float* ImageHost::resolveGlobal(ExtRun& e, const ProcessContext& ctx, uint32_t frames) noexcept {  // RT-safe
  const TransportSnapshot& tr = ctx.transport;
  auto channelOf = [&](const float* const* chans, uint32_t count) noexcept -> const float* {
    return chans != nullptr && e.index < count && chans[e.index] != nullptr ? chans[e.index] : zeros_;
  };
  auto rampValue = [&](uint32_t f) noexcept -> float {
    const double beat = tr.beatAt(f);
    if (e.src == Src::TransportBeat) return static_cast<float>(beat);
    if (e.src == Src::TransportBeatMod) return static_cast<float>(g::beatMod(beat));
    const double bars = (beat - tr.barStartBeat) / (tr.beatsPerBar > 0.0 ? tr.beatsPerBar : 4.0);
    const float ph = static_cast<float>(bars - std::floor(bars));
    return ph < 1.0f ? ph : 0.99999994f;
  };
  const float* src = zeros_;
  switch (e.src) {
    case Src::RootGlobal: src = channelOf(ctx.in, ctx.numIn); break;
    case Src::TrackIn: src = channelOf(ctx.trackIn, ctx.numTrackIn); break;
    case Src::Sidechain: src = channelOf(ctx.sidechainIn, ctx.numSidechainIn); break;
    case Src::Clip: src = channelOf(ctx.clipIn, ctx.numClipSlots * kClipChannels); break;
    case Src::TransportBpm:
      if (e.pattern) {
        splat8(e.own, static_cast<float>(tr.bpm));
        return e.own;
      }
      for (uint32_t f = 0; f < frames; ++f) e.own[f] = static_cast<float>(tr.bpm);
      return e.own;
    case Src::TransportPlaying:
      if (e.pattern) {
        splat8(e.own, dsp::boolMask(tr.playing));
        return e.own;
      }
      for (uint32_t f = 0; f < frames; ++f) e.own[f] = dsp::boolMask(tr.playingAt(f));  // PX.8: a count-in's end
      return e.own;
    case Src::TransportBeat:
    case Src::TransportBeatMod:
    case Src::TransportBarPhase:
      if (e.pattern) {
        splat8(e.own, rampValue(0));
        return e.own;
      }
      transportRamp(e, tr, frames);
      return e.own;
    default: return zeros_;
  }
  if (!e.pattern) return const_cast<float*>(src);  // read-only by contract: ops never write their inputs
  splat8(e.own, src[0]);
  return e.own;
}

bool ImageHost::copyGlobalOut(const OutCopy& c, float* dst, uint32_t frames) noexcept {  // RT-safe
  const float* src = c.src ? c.src : extPtr(c.ext, c.group);
  if (c.srcLanes == 0) {
    for (uint32_t f = 0; f < frames; ++f) dst[f] = src[0];
    return frames == 0 || (std::bit_cast<uint32_t>(src[0]) & 0x7FFFFFFFu) == 0;
  }
  __m256i acc = _mm256_setzero_si256();
  uint32_t f = 0;
  for (; f + 8 <= frames; f += 8) {
    const __m256 v = _mm256_loadu_ps(src + f);
    _mm256_storeu_ps(dst + f, v);
    acc = _mm256_or_si256(acc, _mm256_castps_si256(v));
  }
  uint32_t tail = 0;
  for (; f < frames; ++f) {
    dst[f] = src[f];
    tail |= std::bit_cast<uint32_t>(src[f]);
  }
  return _mm256_testz_si256(acc, _mm256_set1_epi32(0x7FFFFFFF)) != 0 && (tail & 0x7FFFFFFFu) == 0;
}

void ImageHost::copyOut(const OutCopy& c, float* dst, uint32_t frames, bool voice) noexcept {  // RT-safe
  const float* src = c.src ? c.src : extPtr(c.ext, c.group);
  if (!voice) {
    if (c.srcLanes == 0) {
      for (uint32_t f = 0; f < frames; ++f) dst[f] = src[0];
    } else {
      std::memcpy(dst, src, sizeof(float) * frames);
    }
    return;
  }
  if (c.srcLanes == 8) {
    std::memcpy(dst, src, sizeof(float) * frames * 8);
  } else if (c.srcLanes == 0) {
    const __m256 v = _mm256_loadu_ps(src);
    for (uint32_t f = 0; f < frames; ++f) _mm256_storeu_ps(dst + f * 8, v);
  } else {
    for (uint32_t f = 0; f < frames; ++f) _mm256_storeu_ps(dst + f * 8, _mm256_set1_ps(src[f]));
  }
}

void ImageHost::zeroOutputs(const ProcessContext& ctx) noexcept {  // RT-safe
  for (uint32_t i = 0; i < ctx.numOut && ctx.out; ++i)
    if (ctx.out[i]) std::memset(ctx.out[i], 0, sizeof(float) * ctx.frames);
  if (ctx.voices && ctx.voices->groups)
    for (uint32_t gi = 0; gi < ctx.voices->numGroups; ++gi) {
      const VoiceGroupIO& gr = ctx.voices->groups[gi];
      for (uint32_t i = 0; i < gr.numOut && gr.out; ++i)
        if (gr.out[i]) std::memset(gr.out[i], 0, sizeof(float) * ctx.frames * 8);
    }
}

void ImageHost::initReducers(const StageRun& st, uint32_t frames, bool zero) noexcept {  // RT-safe
  for (uint32_t k = st.firstReduce; k < st.firstReduce + st.numReduce; ++k) {
    const ReduceInit& ri = reduceInits_[k];
    if (ri.watch != 0 && (ri.watch & watchMask_) == 0) continue;  // AQ.8: only unwatched displays would read it
    // DQ.1a: whole 8-float stores (a buffer is sized in 16-float units, layoutMemory: the rounded-up tail stays inside
    // it); the scalar loop was not vectorised (a 16-pad kit's 32 accumulators: 8 % of its block).
    const uint32_t count = ri.pattern ? 8u : (frames + 7u) & ~7u;
    const __m256 v = _mm256_set1_ps(zero ? 0.0f : ri.value);
    for (uint32_t f = 0; f < count; f += 8) _mm256_storeu_ps(ri.out + f, v);
  }
}

void ImageHost::tapLayout(const g::Schedule& s) {
  voiceTaps_.clear();
  for (const g::Op& op : s.ops) {
    if (op.kind != g::OpKind::Kernel || op.lanes != 8) continue;
    const dsp::Resource kind = dsp::kernelInfo(op.kernel).resource;
    VoiceTap* tap = nullptr;
    if (kind == dsp::Resource::FrameTable) {
      if (const auto* slot = static_cast<const dsp::FrameTableSlot*>(resource(kind, op.resource))) tap = slot->tap();
    } else if (kind == dsp::Resource::VoiceTap) {
      tap = const_cast<VoiceTap*>(static_cast<const VoiceTap*>(resource(kind, op.resource)));
    }
    if (tap != nullptr && std::find(voiceTaps_.begin(), voiceTaps_.end(), tap) == voiceTaps_.end()) voiceTaps_.push_back(tap);
  }
}

void ImageHost::tapMasks(const VoiceTable* vt) noexcept {  // RT-safe: only for taps someone reads
  for (VoiceTap* tap : voiceTaps_) {
    if (!tap->wanted()) continue;
    const uint32_t n = std::min(groups_, tap->groups());
    for (uint32_t gi = 0; gi < n; ++gi) tap->setLaneMask(gi, vt->groups[gi].laneMask);  // groups_ > 0: vt is valid
  }
}

bool ImageHost::begin(const ProcessContext& ctx) noexcept {  // RT-safe
  const uint32_t frames = ctx.frames;
  metering_ = false;
  if (frames == 0) return false;
  if (frames > maxFrames_) {
    ++rejected_;
    zeroOutputs(ctx);
    return false;
  }
  // T4.5: cost meter. Unbound or not shown: this test and the flag store are all it costs.
  if (meter_ != nullptr && !meterActivated_) {  // M4 review L5: the meter follows the image that runs
    meter_->activate(meterKey_);
    meterActivated_ = true;
  }
  if (meter_ != nullptr && meter_->wants(meterKey_)) {
    metering_ = true;
    meterT0_ = __rdtsc();
    std::memset(regionCycles(), 0, static_cast<size_t>(numRegions_) * 2 * sizeof(uint64_t));
  }
  *meterFlag_ = metering_ ? 1u : 0u;
  if (!watchTaps_.empty()) {  // JF.1: which watched taps are read this block (one relaxed load each)
    uint64_t m = 0;
    for (size_t w = 0; w < watchTaps_.size(); ++w)
      if (watchTaps_[w] != nullptr && watchTaps_[w]->wanted()) m |= uint64_t{1} << (w % g::kMaxWatches);
    watchMask_ = m;
  }
  run_.sends = ctx.sends;
  run_.numSends = ctx.sends ? ctx.numSends : 0;
  run_.ctx = &ctx;  // VP.4
  // Params: clamped to the declared range (Q44), NaN (AU.dsp: and ±inf, so a param is always finite, which the sleep
  // plan's ranges rely on) → default, splatted once per block. Sleep (T1.x-silence): which
  // of them changed since the previous block.
  // T5.x-perf-audio: the caller vouches that the params are the previous block's, and that block changed none of them
  // (paramChanged_ is all 0 already): nothing to read, clamp or splat.
  // A curve published since the previous block counts as a change of every param: what is computed from it runs, its
  // ramps glide to the new values and sleeping segments wake.
  curvesChanged_ = takeCurves();
  if (ctx.paramsUnchanged && !firstBlock_ && !paramsChanged_ && !curvesChanged_) {
    paramsChangedMask_ = 0;
    resolveExternals(ctx, frames);
    takeMemoExts();
    if (anyRamps_) decideRamps();
    return true;
  }
  const bool all = firstBlock_ || curvesChanged_;
  bool anyChanged = all;
  uint64_t changedMask = all ? ~uint64_t{0} : 0;
  for (uint32_t i = 0; i < params_.size(); ++i) {
    const ParamRun& p = params_[i];
    float v = ctx.params != nullptr && i < ctx.numParams ? ctx.params[i] : p.def;
    if (!(std::fabs(v) <= std::numeric_limits<float>::max())) v = p.def;
    if (p.isBool) {
      v = dsp::boolMask(v != 0.0f);
    } else if (p.hasRange) {
      v = v < p.lo ? p.lo : v > p.hi ? p.hi : v;
    }
    splat8(p.pattern, v);
    const uint32_t bits = std::bit_cast<uint32_t>(v);
    paramChanged_[i] = all || bits != paramBits_[i] ? 1 : 0;
    anyChanged = anyChanged || bits != paramBits_[i];
    changedMask |= bits != paramBits_[i] ? uint64_t{1} << (i & 63u) : 0;
    paramBits_[i] = bits;
  }
  paramsChanged_ = anyChanged;
  paramsChangedMask_ = changedMask;
  resolveExternals(ctx, frames);
  takeMemoExts();
  if (anyRamps_) decideRamps();
  return true;
}

bool ImageHost::takeCurves() noexcept {  // RT-safe: one load while no curve anywhere is published
  const uint32_t gen = dsp::CurveSlot::generation();
  if (gen == curveGen_) return false;
  curveGen_ = gen;  // (read before the versions: a publication meanwhile is looked for again in the next block)
  bool moved = false;
  for (CurveWatch& w : curves_) {
    const uint32_t v = w.slot->version();
    moved = moved || v != w.version;
    w.version = v;
  }
  return moved;
}

// The tempo (graph::memoExternal) is an input of memo regions, but no param: a change runs them whole and wakes nothing.
void ImageHost::takeMemoExts() noexcept {  // RT-safe: after resolveExternals()
  bool moved = false;
  for (MemoExt& m : memoExts_) {
    const uint32_t bits = std::bit_cast<uint32_t>(extPtr(m.ext, 0)[0]);
    moved = moved || bits != m.bits;
    m.bits = bits;
  }
  memoExtsChanged_ = moved;
  if (moved) paramsChangedMask_ = ~uint64_t{0};
}

// TX.smooth-fix1 (pq/graph/schedule.h "Param ramps"): which stages run their ramp mode this block. A static ramp
// moves only from a block in which one of the params it follows changed, for the ramp's length after it. The first
// block counts as such a change for every stage: a fresh state starts at its value, but a state carried over from the
// previous image (hot swap) may be mid-ramp or meet a new value. (Voice groups whose lanes started a note are added
// in run().) Cost at rest: one byte per stage with ramps; only after a param changed, a scan of that stage's params.
void ImageHost::decideRamps() noexcept {  // RT-safe
  // The global param-rate externals the ramps follow (transport.bpm, …): one value per block, compared bitwise.
  bool extsChanged = false;
  for (const uint32_t x : rampWatch_) {
    const uint32_t bits = std::bit_cast<uint32_t>(extPtr_[static_cast<size_t>(x) * extGroups_][0]);
    extChanged_[x] = bits != extBits_[x] ? 1 : 0;
    extsChanged = extsChanged || bits != extBits_[x];
    extBits_[x] = bits;
  }
  // PX.3 (X8): at rest (nothing changed, no ramp left from earlier blocks) every rampOn_ stays 0: no pass.
  if (!firstBlock_ && !paramsChanged_ && !extsChanged && !rampsLive_) return;
  const auto K = static_cast<uint32_t>(rampStage_.size());
  bool live = false;
  for (uint32_t k = 0; k < K; ++k) {
    if (!rampStage_[k]) continue;
    bool changed = firstBlock_ || curvesChanged_;
    if (!changed && paramsChanged_) {
      const uint32_t* p = rampParams_.data() + rampFirst_[k];
      for (uint32_t i = 0; i < rampCount_[k] && !changed; ++i) changed = paramChanged_[p[i]] != 0;
    }
    if (!changed && extsChanged) {
      const uint32_t* x = rampExts_.data() + rampExtFirst_[k];
      for (uint32_t i = 0; i < rampExtCount_[k] && !changed; ++i) changed = extChanged_[x[i]] != 0;
    }
    if (changed) rampLeft_[k] = rampFrames_[k];
    rampOn_[k] = rampLeft_[k] != 0 ? 1 : 0;
    live = live || rampOn_[k] != 0;
  }
  rampsLive_ = live;
}

void ImageHost::resolveExternals(const ProcessContext& ctx, uint32_t frames) noexcept {  // RT-safe
  const uint32_t G = extGroups_;
  // Engine data → the pointer table.
  const VoiceTable* vt = ctx.voices;
  voices_ = vt;
  groups_ = vt != nullptr && vt->groups != nullptr ? std::min(vt->numGroups, G) : 0u;
  for (uint32_t x = 0; x < exts_.size(); ++x) {
    ExtRun& er = exts_[x];
    if (!er.voice) {
      extPtr_[static_cast<size_t>(x) * G] = resolveGlobal(er, ctx, frames);
      continue;
    }
    for (uint32_t gi = 0; gi < groups_; ++gi) {
      const VoiceGroupIO& gr = vt->groups[gi];
      const float* p = zeros_;
      if (er.src == Src::RootVoice) {
        if (gr.in != nullptr && er.index < gr.numIn && gr.in[er.index] != nullptr) p = gr.in[er.index];
      } else if (er.src == Src::VoiceSig) {
        if (gr.signals != nullptr && gr.signals[er.index] != nullptr) p = gr.signals[er.index];
      }
      extPtr_[static_cast<size_t>(x) * G + gi] = const_cast<float*>(p);  // read-only by contract
    }
  }
}

}  // namespace pq::engine::host
