// Atom table, kernel lookup and state initialisation (T1.6).

#include "pq/dsp/atoms.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cmath>
#include <cstring>
#include <limits>

#include "hash.h"
#include "kernels_common.h"

namespace pq::dsp {
namespace {

constexpr uint32_t kB0 = 1u << 0, kB1 = 1u << 1, kB2 = 1u << 2, kB3 = 1u << 3, kB4 = 1u << 4, kB5 = 1u << 5,
                   kB6 = 1u << 6, kB7 = 1u << 7, kB8 = 1u << 8, kB9 = 1u << 9;

// name, numIn, numOut, variadicIn, variadicOut, boolIn, boolOut, splSpecMask, splRequired, stateSize, resource,
// inPlaceOk
constexpr KernelInfo bin(const char* n) { return {n, 2, 1, false, false, 0, 0, kB0 | kB1, 0, 0, Resource::None, true}; }
constexpr KernelInfo un(const char* n) { return {n, 1, 1, false, false, 0, 0, kB0, 0, 0, Resource::None, true}; }
constexpr KernelInfo ter(const char* n, uint32_t boolIn = 0) {
  return {n, 3, 1, false, false, boolIn, 0, kB0 | kB1 | kB2, 0, 0, Resource::None, true};
}
constexpr KernelInfo logic2(const char* n) {
  return {n, 2, 1, false, false, kB0 | kB1, kB0, kB0 | kB1, 0, 0, Resource::None, true};
}
constexpr KernelInfo cmp(const char* n) { return {n, 2, 1, false, false, 0, kB0, kB0 | kB1, 0, 0, Resource::None, true}; }
constexpr KernelInfo st(const char* n, uint8_t nin, uint32_t boolIn, uint32_t boolOut, uint32_t size,
                        uint32_t spec) {
  return {n, nin, 1, false, false, boolIn, boolOut, spec, 0, size, Resource::None, false};
}

constexpr KernelInfo kInfo[kAtomCount] = {
    bin("add"), bin("sub"), bin("mul"), bin("div"), bin("min"), bin("max"), bin("mod"), bin("pow"),
    bin("fast_pow"), bin("cents_to_hz"), bin("fast_cents_to_hz"), bin("hz_to_cents"), bin("fast_hz_to_cents"),
    un("neg"), un("abs"), un("sign"), un("floor"), un("frac"), un("sqrt"), un("fast_sqrt"), un("exp"), un("fast_exp"), un("log"),
    un("fast_log"), un("sin"), un("fast_sin"), un("tan"), un("fast_tan"), un("tanh"), un("fast_tanh"),
    un("db_to_gain"), un("fast_db_to_gain"), un("gain_to_db"), un("fast_gain_to_db"), un("const"),
    ter("clip"), ter("lerp"), ter("select", kB0), ter("muladd"),
    logic2("and"), logic2("or"), logic2("xor"), logic2("nand"), logic2("nor"),
    {"not", 1, 1, false, false, kB0, kB0, kB0, 0, 0, Resource::None, true},
    cmp("gt"), cmp("lt"), cmp("ge"), cmp("le"), cmp("eq"), cmp("ne"),
    {"gate_to_real", 1, 1, false, false, kB0, 0, kB0, 0, 0, Resource::None, true},
    {"mux", 2, 1, true, false, 0, 0, kB0, 0, 0, Resource::None, false},
    {"demux", 2, 1, false, true, 0, 0, kB0 | kB1, 0, 0, Resource::None, false},
    st("schmitt", 3, 0, kB0, sizeof(SchmittState), kB0 | kB1 | kB2),
    st("rise", 1, kB0, kB0, sizeof(EdgeState), kB0),
    st("fall", 1, kB0, kB0, sizeof(EdgeState), kB0),
    st("change", 1, kB0, kB0, sizeof(EdgeState), kB0),
    st("srff", 2, kB0 | kB1, kB0, sizeof(FlipFlopState), kB0 | kB1),
    st("dff", 2, kB0 | kB1, kB0, sizeof(FlipFlopState), kB0 | kB1),
    st("tff", 2, kB0 | kB1, kB0, sizeof(FlipFlopState), kB0 | kB1),
    st("counter", 4, kB0 | kB1 | kB2, 0, sizeof(CounterState), kB0 | kB1 | kB2 | kB3),
    st("clockdiv", 2, kB0, kB0, sizeof(ClockDivState), kB0 | kB1),
    st("pulse", 1, 0, kB0, sizeof(PulseState), kB0),
    st("timer", 2, kB0, kB0, sizeof(TimerState), kB0 | kB1),
    st("z1", 1, 0, 0, sizeof(Z1State), kB0),
    st("delay", 2, 0, 0, sizeof(DelayState), kB0 | kB1),
    st("delay_cubic", 2, 0, 0, sizeof(DelayState), kB0 | kB1),
    st("delay_allpass", 2, 0, 0, sizeof(DelayState), kB0 | kB1),
    st("samplehold", 2, kB1, 0, sizeof(SampleHoldState), kB0 | kB1),
    st("latch", 2, kB1, 0, sizeof(LatchState), kB0 | kB1),
    {"z1:read", 0, 1, false, false, 0, 0, 0, 0, sizeof(Z1State), Resource::None, false},
    {"z1:write", 1, 0, false, false, 0, 0, kB0, 0, sizeof(Z1State), Resource::None, false},
    {"delay:read", 1, 1, false, false, 0, 0, kB0, 0, sizeof(DelayState), Resource::None, false},
    {"delay_cubic:read", 1, 1, false, false, 0, 0, kB0, 0, sizeof(DelayState), Resource::None, false},
    {"delay_allpass:read", 1, 1, false, false, 0, 0, kB0, 0, sizeof(DelayState), Resource::None, false},
    {"delay:write", 1, 0, false, false, 0, 0, kB0, 0, sizeof(DelayState), Resource::None, false},
    st("phasor", 2, kB1, 0, sizeof(PhasorState), kB0 | kB1),
    {"sine", 1, 1, false, false, 0, 0, kB0, 0, 0, Resource::None, true},
    st("sine_hz", 2, kB1, 0, sizeof(PhasorState), kB0 | kB1),
    {"wavetable", 1, 1, false, false, 0, 0, kB0, 0, sizeof(WavetableState), Resource::Wavetable, false},
    {"noise", 0, 1, false, false, 0, 0, 0, 0, sizeof(NoiseState), Resource::None, false},
    {"shaper", 1, 1, false, false, 0, 0, kB0, 0, 0, Resource::Shaper, true},
    // SM.2: rate, reset, start, loopStart, loopEnd, fade, pingpong, end, fadeIn, fadeOut, units (SM.15: tempo,
    // sampleBpm) → out, playing, right, pos (kernels_sample.cpp); everything after reset is param rate.
    {"sample_read_linear", 13, 4, false, false, kB1, kB1, kB0 | kB1, 0x1FFCu, sizeof(SampleReadState),
     Resource::Sample, false, true},
    {"sample_read_cubic", 13, 4, false, false, kB1, kB1, kB0 | kB1, 0x1FFCu, sizeof(SampleReadState),
     Resource::Sample, false, true},
    {"sample_pos_linear", 1, 1, false, false, 0, 0, kB0, 0, 0, Resource::Sample, true},
    {"sample_pos_cubic", 1, 1, false, false, 0, 0, kB0, 0, 0, Resource::Sample, true},
    // Every input may be Spl or Blk; the kernel reads KernelArgs::splMask (kernels_tuning.cpp).
    {"tuning_hz", 10, 2, false, false, 0, 0, 0x3FFu, 0, 0, Resource::Tuning, false},
    // T3.17-fix2 (kernels_gain.cpp): stateful, but element-wise in time, so the output may take an input's buffer.
    // T4.x-fix-dsp: a fourth (fifth) input, `start` (a const).
    {"gain", 4, 1, false, false, 0, 0, kB0 | kB1, kB2 | kB3, sizeof(GainState), Resource::None, true},
    {"gain_add", 5, 1, false, false, 0, 0, kB0 | kB1 | kB2, kB3 | kB4, sizeof(GainState), Resource::None, true},
    // TMM.2 (kernels_frame_table.cpp): the live frame-table read and the voice-tap sink.
    {"wavetable_pos", 2, 1, false, false, 0, 0, kB0 | kB1, 0, sizeof(WavetablePosState), Resource::FrameTable, false,
     true},  // AQ.18: readsLanes (few voices: each occupied lane read on its own)
    {"voice_tap", 1, 0, false, false, 0, 0, kB0, 0, sizeof(VoiceTapState), Resource::VoiceTap, false},
    // TMM.6 (kernels_oversample.cpp): x is a block, the factor a splat; the output has another frame count.
    {"oversample_up", 2, 1, false, false, 0, 0, 0, kB1, sizeof(OversampleState), Resource::None, false, true},  // CP.3: readsLanes (voices in lanes 0 … 3: packed)
    {"oversample_down", 2, 1, false, false, 0, 0, 0, kB1, sizeof(OversampleState), Resource::None, false, true},  // CP.3: readsLanes (voices in lanes 0 … 3: packed)
    {"oversample_phase", 2, 1, false, false, 0, 0, 0, kB1, sizeof(OversamplePhaseState), Resource::None, false, true},  // CP.3: readsLanes
    {"oversample_hold", 2, 1, false, false, kB0, kB0, 0, kB1, 0, Resource::None, false},
    {"oversample_any", 2, 1, false, false, kB0, kB0, 0, kB1, 0, Resource::None, false},
    // TMM.8 (kernels_wave_live.cpp): every signal input may be Spl or Blk (the kernel reads splMask); mode, corr are
    // consts. WT.3: pd, drive, bias at kernel inputs 5 … 7, mode and corr moved to 8, 9 (the specialised inputs stay a
    // prefix).
    {"wavetable_live", 10, 1, false, false, 0, 0, kB0 | kB1 | kB2 | kB3 | kB4 | kB5 | kB6 | kB7, kB8 | kB9,
     sizeof(WavetableLiveState),
     Resource::FrameTable, false, true},  // CP.2: readsLanes (a few voices run the 1-lane form per occupied lane)
    {"wavetable_shape", 2, 1, false, false, 0, 0, kB0 | kB1, 0, sizeof(WavetableShapeState), Resource::FrameTable,
     false},
    // TX.smooth (kernels_ramp.cpp): the compiler's param smoothing; x and frames are patterns, the output a block.
    {"param_ramp", 2, 1, false, false, 0, 0, 0, kB0 | kB1, sizeof(ParamRampState), Resource::None, false},
    // TX.spectrum (kernels_signal_tap.cpp): the analysis-tap sink; any input Spl or Blk.
    {"signal_tap", 4, 0, false, false, 0, 0, kB0 | kB1 | kB2 | kB3, 0, 0, Resource::SignalTap, false},
    // GU.1 (kernels_curve.cpp): a control's curve; x Spl or Blk; `convert` a const (Spl, or a block in a Control
    // region: the kernel reads its first float); element-wise (in place).
    {"curve", 2, 1, false, false, 0, 0, kB0 | kB1, 0, 0, Resource::Curve, true},
    // EQ.1 (kernels_svf.cpp): x, cutoff, q, gain Blk or Spl (a template specialisation each); mode, stages, prewarp
    // consts. EQ.1b: the state's size is the header; stateBytes() adds the sections (StateInit::svfSections).
    {"svf", 7, 1, false, false, 0, 0, kB0 | kB1 | kB2 | kB3, kB4 | kB5 | kB6, kSvfHeaderBytes, Resource::None, false,
     true},  // CP.1: readsLanes (a free lane designs nothing)
    // DT.2 (kernels_memory.cpp DelayFade): x, delay Blk or Spl; fade a Spl (frames); DT.4 crossfade a Spl (< 0.5:
    // Repitch). Its split read: delay, fade, crossfade.
    {"delay_fade", 4, 1, false, false, 0, 0, kB0 | kB1, kB2 | kB3, sizeof(DelayState), Resource::None, false},
    {"delay_fade:read", 3, 1, false, false, 0, 0, kB0, kB1 | kB2, sizeof(DelayState), Resource::None, false},
    // NZ.1 (kernels_noise_step.cpp): rate, trig, beat, grid, reset, smooth, colour, density, steps, seed any rate (read at
    // run time from KernelArgs::splMask: one function per lane count); dist, lanes consts.
    {"noise_step", 12, 1, false, false, kB1 | kB4, 0, 0x3FFu, (1u << 10) | (1u << 11), sizeof(NoiseStepState),
     Resource::None, false},
    // DY.1 (kernels_dynamics.cpp): follow: x, attack, release Blk or Spl (attack / release in samples); output 0 may
    // take an input's buffer (each frame's inputs are read before its output is written). window: x Blk or Spl; its
    // length and op are state-init consts (StateInit::windowFrames / windowOp); the state is the header (stateBytes adds
    // the values).
    {"follow", 3, 1, false, false, 0, 0, kB0 | kB1 | kB2, 0, sizeof(FollowState), Resource::None, true},
    {"window", 1, 1, false, false, 0, 0, kB0, 0, sizeof(WindowState), Resource::None, true},
    // DY.5 (kernels_dynamics.cpp): x Blk only (a param-rate true peak is the value itself: the scheduler fills a
    // block); it reads x behind its output, so no in-place output.
    {"truepeak", 1, 1, false, false, 0, 0, 0, 0, sizeof(TruePeakState), Resource::None, false},
    bin("atan2"),  // MX.2 (kernels_math.cpp)
    // SM.2 (kernels_sample.cpp): sample_slice (key, units) → (start, end); sample_scrub (pos) → (out, right).
    {"sample_slice", 2, 2, false, false, 0, 0, kB0 | kB1, 0, 0, Resource::Sample, false},  // (any mask: control regions)
    {"sample_scrub", 1, 2, false, false, 0, 0, kB0, 0, sizeof(SampleScrubState), Resource::Sample, false},
    // SM.4 (kernels_sampler_warp.cpp): rate, reset, then 14 param-rate inputs (SM.5: + formants, formantOrder) → out,
    // playing, right, pos.
    {"sampler_warp", 16, 4, false, false, kB1, kB1, kB0 | kB1, 0xFFFCu, sizeof(SamplerWarpState), Resource::Sample,
     false, true},
    // SM.6 (kernels_granular.cpp): hz, reset, then 17 param-rate inputs → out, playing, right, pos.
    {"granular", 19, 4, false, false, kB1, kB1, kB0 | kB1, 0x7FFFCu, sizeof(GranularState), Resource::Sample, false,
     true},
    // FD.6 (kernels_memory.cpp): delay's line read at the nearest whole sample; its split read (with delay:write).
    st("delay_whole", 2, 0, 0, sizeof(DelayState), kB0 | kB1),
    {"delay_whole:read", 1, 1, false, false, 0, 0, kB0, 0, sizeof(DelayState), Resource::None, false},
    // CV.1 (kernels_convolve.cpp): xL, xR, BR.AA pos (the family position), each a block or a Spl value → outL, outR;
    // the engine is the slot's (1 lane only).
    {"convolve", 3, 2, false, false, 0, 0, kB0 | kB1 | kB2, 0, sizeof(ConvolveState), Resource::Sample, false, false, true},
    // SI.1 (kernels_widen.cpp): xL, xR, g (each a block or a Spl value) → outL, outR (1 lane only).
    {"widen", 3, 2, false, false, 0, 0, kB0 | kB1 | kB2, 0, sizeof(WidenState), Resource::None, false, false, true},
    // MX.7a (kernels_signal_tap.cpp): the n-input analysis-tap sink (n = the op's input count ≥ 1; any input Spl or
    // Blk, read from KernelArgs::splMask).
    {"trace_tap", 1, 0, true, false, 0, 0, 0, 0, 0, Resource::SignalTap, false},
    // TD.1 (kernels_transient.cpp): xL, xR blocks; threshold, retrigger (frames), focus (Hz) Spl → out, bang (1 lane only).
    {"transient", 5, 2, false, false, 0, kB1, 0, kB2 | kB3 | kB4, sizeof(TransientState), Resource::None, false, false,
     true},
    // MB.1 (kernels_crossover.cpp): xL, xR blocks; bands, slope Spl (structural); f1 … f4 blocks → 5 stereo pairs (1 lane only).
    {"crossover", 8, 10, false, false, 0, 0, 0, kB2 | kB3, sizeof(CrossoverState), Resource::None, false, false, true},
    // VS.11 (kernels_band_dynamics.cpp): xL, xR, cutoff, q, gain, threshold, ratio, attack, release (frames), each a block or a
    // Spl value (read from KernelArgs::splMask); mode Spl (structural) → the share.
    {"band_dynamics", 10, 1, false, false, 0, 0, 0x1FFu, 1u << 9, sizeof(BandDynamicsState), Resource::None, false},
    // SI.7 (kernels_side_band.cpp): xL, xR, lo, hi, each a block or a Spl value (KernelArgs::splMask) → outL, outR (1 lane only).
    {"side_band", 4, 2, false, false, 0, 0, kB0 | kB1 | kB2 | kB3, 0, sizeof(SideBandState), Resource::None, false, false, true},
    // MC.1 (kernels_level_gain.cpp): xL, xR, input, above, aboveSlope, below, belowSlope, attack, release (frames), amount,
    // knee, each a block or a Spl value (read from KernelArgs::splMask); detector Spl (structural) → out, right, level, change
    // (1 lane only).
    {"level_gain", 12, 4, false, false, 0, 0, 0x7FFu, 1u << 11, sizeof(LevelGainState), Resource::None, false, false, true},
};

bool isDelay(Atom a) noexcept {
  switch (a) {
    case Atom::DelayLinear: case Atom::DelayCubic: case Atom::DelayAllpass: case Atom::DelayReadLinear:
    case Atom::DelayWhole: case Atom::DelayReadWhole:
    case Atom::DelayReadCubic: case Atom::DelayReadAllpass: case Atom::DelayWrite: case Atom::DelayFade:
    case Atom::DelayReadFade:
      return true;
    default:
      return false;
  }
}

uint32_t ringLanes(const StateInit& init) noexcept { return init.lanes == kGroupLanes ? kGroupLanes : 1u; }

// Ring frames: the 4-point read reaches maxDelay + 2 back, and the 1-lane kernel writes 8 frames ahead of its
// reads (vectorised over time), so 10 frames of headroom.
constexpr uint32_t kRingHeadroom = 10;

// Max delay clamped to [2, maxDelayFramesLimit(lanes)]: ≥ 2 keeps every interpolator's minimum delay (≤ 1) below
// the maximum; the upper clamp is only a last line of defence (the compiler rejects larger maxima), so that the
// ring stateBytes() reports is always the ring the kernels address.
uint32_t clampMaxDelay(uint32_t d, uint32_t lanes) noexcept {
  const uint32_t hi = maxDelayFramesLimit(lanes);
  return d < 2u ? 2u : d > hi ? hi : d;
}

uint32_t delayCapacity(uint32_t maxDelay) noexcept {
  return std::bit_ceil(maxDelay + kRingHeadroom);  // maxDelay ≤ 2^28 − 10: no overflow
}

// Seeds for the noise lanes: well-mixed and distinct for every (seed, lane).
uint32_t mixSeed(uint32_t seed, uint32_t lane) noexcept {
  return detail::lowbias32(seed ^ (0x9E3779B9u * (lane + 1u)));
}

}  // namespace

const KernelInfo& kernelInfo(Atom a) noexcept { return kInfo[static_cast<uint32_t>(a)]; }

InlineForm inlineForm(Atom a) noexcept {
  switch (a) {
    case Atom::Add: case Atom::Sub: case Atom::Mul: case Atom::Div: case Atom::Min: case Atom::Max: case Atom::Mod:
    case Atom::PowFast: case Atom::CentsToHzFast: case Atom::HzToCentsFast: case Atom::Neg: case Atom::Abs:
    case Atom::Sign: case Atom::Floor: case Atom::Frac: case Atom::Sqrt: case Atom::SqrtFast: case Atom::ExpFast:
    case Atom::LogFast: case Atom::SinFast: case Atom::TanFast: case Atom::TanhFast: case Atom::DbToGainFast:
    case Atom::GainToDbFast: case Atom::Const: case Atom::Clip: case Atom::Lerp: case Atom::Select: case Atom::MulAdd:
    case Atom::And: case Atom::Or: case Atom::Xor: case Atom::Nand: case Atom::Nor: case Atom::Not: case Atom::Gt:
    case Atom::Lt: case Atom::Ge: case Atom::Le: case Atom::Eq: case Atom::Ne: case Atom::GateToReal: case Atom::Mux:
    case Atom::Demux: case Atom::SinePhase: case Atom::Atan2:
      return InlineForm::Elementwise;
    case Atom::Pow: case Atom::CentsToHz: case Atom::HzToCents: case Atom::Exp: case Atom::Log: case Atom::Sin:
    case Atom::Tan: case Atom::Tanh: case Atom::DbToGain: case Atom::GainToDb:
      return InlineForm::Exact;
    case Atom::Schmitt: case Atom::Rise: case Atom::Fall: case Atom::Change: case Atom::SrFlipFlop:
    case Atom::DFlipFlop: case Atom::TFlipFlop: case Atom::Counter: case Atom::ClockDiv: case Atom::Pulse:
    case Atom::Timer: case Atom::Z1: case Atom::Z1Read: case Atom::Z1Write: case Atom::SampleHold: case Atom::Latch:
    case Atom::Phasor: case Atom::SineHz:
      return InlineForm::Stateful;
    default:
      return InlineForm::Call;
  }
}

KernelFn findKernel(Atom a, uint32_t lanes, uint32_t splMask) noexcept {
  if (static_cast<uint32_t>(a) >= kAtomCount) return nullptr;
  const KernelInfo& info = kernelInfo(a);
  if ((splMask & info.splRequired) != info.splRequired) return nullptr;
  if (!info.variadicIn && (splMask & ~(info.splSpecMask | info.splRequired)) != 0) return nullptr;
  const uint32_t spec = splMask & info.splSpecMask;
  using namespace detail;
  if (KernelFn f = findMathKernel(a, lanes, spec)) return f;
  if (KernelFn f = findLogicKernel(a, lanes, spec)) return f;
  if (KernelFn f = findMemoryKernel(a, lanes, spec)) return f;
  if (KernelFn f = findGeneratorKernel(a, lanes, spec)) return f;
  if (KernelFn f = findGainKernel(a, lanes, spec)) return f;
  if (KernelFn f = findFrameTableKernel(a, lanes, spec)) return f;
  if (KernelFn f = findWaveLiveKernel(a, lanes, spec)) return f;
  if (KernelFn f = findOversampleKernel(a, lanes)) return f;
  if (KernelFn f = findRampKernel(a, lanes)) return f;
  if (KernelFn f = findSignalTapKernel(a, lanes, spec)) return f;
  if (KernelFn f = findCurveKernel(a, lanes, spec)) return f;
  if (KernelFn f = findSvfKernel(a, lanes, spec)) return f;
  if (KernelFn f = findNoiseStepKernel(a, lanes, spec)) return f;
  if (KernelFn f = findDynamicsKernel(a, lanes, spec)) return f;
  if (KernelFn f = findSampleKernel(a, lanes, spec)) return f;
  if (KernelFn f = findConvolveKernel(a, lanes, spec)) return f;  // CV.1
  if (KernelFn f = findWidenKernel(a, lanes, spec)) return f;  // SI.1
  if (KernelFn f = findTransientKernel(a, lanes)) return f;  // TD.1
  if (KernelFn f = findCrossoverKernel(a, lanes)) return f;  // MB.1
  if (KernelFn f = findBandDynamicsKernel(a, lanes)) return f;  // VS.11
  if (KernelFn f = findSideBandKernel(a, lanes)) return f;  // SI.7
  if (KernelFn f = findLevelGainKernel(a, lanes)) return f;  // MC.1
  return findTableKernel(a, lanes, spec);
}

KernelFramePair findKernelFramePair(Atom a, uint32_t lanes, uint32_t splMask) noexcept {  // RT-safe
  if (findKernel(a, lanes, splMask) == nullptr) return {};  // (the same combinations as the kernel)
  const uint32_t spec = splMask & kernelInfo(a).splSpecMask;
  using namespace detail;
  if (const KernelFramePair p = findWaveLiveFramePair(a, lanes); p.step != nullptr) return p;
  if (const KernelFramePair p = findSvfFramePair(a, lanes, spec); p.step != nullptr) return p;
  return findCurveFramePair(a, lanes, spec);
}

LaneStateInfo laneStateInfo(Atom a) noexcept {  // RT-safe
  // Every stateful atom is listed: a new one gets no default (tests/dsp/test_lane_state.cpp fails until it is added).
  switch (a) {
    case Atom::Schmitt:
    case Atom::Rise:
    case Atom::Fall:
    case Atom::Change:
    case Atom::SrFlipFlop:
    case Atom::DFlipFlop:
    case Atom::TFlipFlop:
    case Atom::Counter:
    case Atom::ClockDiv:
    case Atom::Pulse:
    case Atom::Timer:
    case Atom::Z1:
    case Atom::Z1Read:
    case Atom::Z1Write:
    case Atom::SampleHold:
    case Atom::Latch:
    case Atom::Wavetable:
    case Atom::SampleReadLinear:
    case Atom::SampleReadCubic:
    case Atom::SampleScrub: return {LaneState::PerLane, kernelInfo(a).stateSize};  // only [8] arrays
    // SM.4: the voices' words per lane; the scratch after them is the call's (no state across calls).
    case Atom::SamplerWarp: return {LaneState::PerLane, static_cast<uint32_t>(offsetof(SamplerWarpState, group))};
    // SM.6: the voice and its grain slots per lane; the group and seed are the group's.
    case Atom::Granular: return {LaneState::PerLane, static_cast<uint32_t>(offsetof(GranularState, group))};
    case Atom::Phasor:
    case Atom::SineHz: return {LaneState::PerLane, static_cast<uint32_t>(sizeof(PhasorState::phase))};
    case Atom::Noise: return {LaneState::PerLane, 0};
    // TMM.2: the reader's previous phase / delta (voice_tap: previous input) per lane; generation, fade and group are
    // the group's.
    case Atom::WavetablePos: return {LaneState::PerLane, static_cast<uint32_t>(offsetof(WavetablePosState, generation))};
    case Atom::VoiceTap: return {LaneState::PerLane, static_cast<uint32_t>(sizeof(VoiceTapState::prev))};
    // TMM.8: everything before the generation is [8] arrays (the ring is [slot][lane]).
    case Atom::WavetableLive: return {LaneState::PerLane, static_cast<uint32_t>(offsetof(WavetableLiveState, generation))};
    case Atom::WavetableShape:
      return {LaneState::PerLane, static_cast<uint32_t>(offsetof(WavetableShapeState, generation))};
    // gain / gain_add: target, d, tau, r, started: [8] arrays only.
    case Atom::Gain:
    case Atom::GainAdd: return {LaneState::PerLane, static_cast<uint32_t>(sizeof(GainState))};
    // TX.smooth: target, inc, rem, started per lane; `active` is the group's (this block's call wrote the output).
    case Atom::ParamRamp: return {LaneState::PerLane, static_cast<uint32_t>(offsetof(ParamRampState, active))};
    // EQ.1 / EQ.1b: [8] arrays only, its size set by its sections (shared values replicated per lane).
    case Atom::Svf: return {LaneState::Whole, 0};
    // NZ.1: [8] arrays up to the counter (seeds included: the lane reset writes the same values); counter, base and
    // group are the block's.
    case Atom::NoiseStep: return {LaneState::PerLane, static_cast<uint32_t>(offsetof(NoiseStepState, counter))};
    // DY.1: follow's envelope; window: every word per lane (its shared values replicated; positions re-aligned by the
    // 8-lane kernel after a lane reset or move).
    case Atom::Follow: return {LaneState::PerLane, static_cast<uint32_t>(sizeof(FollowState))};
    case Atom::Window: return {LaneState::Whole, 0};
    case Atom::Convolve: return {LaneState::Whole, 0};  // CV.1: one lane only (its engine is the slot's)
    case Atom::Widen: return {LaneState::Whole, 0};     // SI.1: one lane only
    case Atom::Transient: return {LaneState::Whole, 0};  // TD.1: one lane only
    case Atom::Crossover: return {LaneState::Whole, 0};  // MB.1: one lane only
    case Atom::SideBand: return {LaneState::Whole, 0};   // SI.7: one lane only
    case Atom::BandDynamics: return {LaneState::Whole, 0};  // VS.11: every word per lane (phases re-joined by the kernel)
    case Atom::LevelGain: return {LaneState::Whole, 0};  // MC.1: one lane only
    case Atom::TruePeak: return {LaneState::PerLane, static_cast<uint32_t>(sizeof(TruePeakState))};  // DY.5: h[k·8 + lane]
    case Atom::OversampleUp:
    case Atom::OversampleDown:
    case Atom::OversamplePhase: return {LaneState::PerLane, kernelInfo(a).stateSize};  // only [8] arrays
    case Atom::DelayLinear:
    case Atom::DelayCubic:
    case Atom::DelayAllpass:
    case Atom::DelayWhole:
    case Atom::DelayReadLinear:
    case Atom::DelayReadCubic:
    case Atom::DelayReadAllpass:
    case Atom::DelayReadWhole:
    case Atom::DelayWrite:
    case Atom::DelayFade:
    case Atom::DelayReadFade: return {LaneState::DelayLine, 0};
    default: return {};
  }
}

SilenceInfo silenceInfo(Atom a) noexcept {  // RT-safe
  using R = SilenceRule;
  constexpr uint32_t i0 = 1u, i1 = 2u, i2 = 4u, i3 = 8u;
  switch (a) {
    case Atom::Mul:
    case Atom::And: return {R::Any, i0 | i1, 0};
    case Atom::Add:
    case Atom::Sub:
    case Atom::Min:
    case Atom::Max:
    case Atom::Or:
    case Atom::Xor:
    case Atom::Gt:  // 0 > 0, 0 < 0 and 0 ≠ 0 are false
    case Atom::Lt:
    case Atom::Ne:
    case Atom::Lerp: return {R::All, i0 | i1, 0};  // a + t·(b − a): t is a coefficient
    case Atom::Div:  // 0 / y (y a finite non-zero coefficient)
    case Atom::Neg:
    case Atom::Abs:
    case Atom::Sign:
    case Atom::Floor:
    case Atom::Frac:
    case Atom::Sqrt:
    case Atom::SqrtFast:
    case Atom::Sin:
    case Atom::SinFast:
    case Atom::Tan:
    case Atom::TanFast:
    case Atom::Tanh:
    case Atom::TanhFast:
    case Atom::Const:
    case Atom::GateToReal:
    case Atom::SinePhase: return {R::All, i0, 0};  // sin(2π·0)
    case Atom::Select: return {R::All, i1 | i2, 0};
    case Atom::Mux: return {R::All, ~i0, 0};
    case Atom::Demux: return {R::All, i1, 0};
    case Atom::Clip: return {R::Clip, i0, 0};
    case Atom::MulAdd: return {R::MulAdd, i0 | i1 | i2, 0};
    case Atom::Z1:
    case Atom::Z1Write:
    case Atom::Rise:
    case Atom::Fall:
    case Atom::Change:
    case Atom::DelayLinear:
    case Atom::DelayCubic:
    case Atom::DelayAllpass:
    case Atom::DelayWhole:
    case Atom::DelayWrite:
    case Atom::DelayFade:
    case Atom::Svf:  // svf, follow, window: x; their state decays (hasDecayState)
    case Atom::Follow:
    case Atom::Window:
    case Atom::TruePeak: return {R::Memory, i0, 0};  // DY.5: a FIR (tail 11), checked by value like the decaying ones
    case Atom::Convolve: return {R::Memory, i0 | i1, 0};  // CV.1: its silence count (decayStateSmall)
    case Atom::Widen: return {R::Memory, i0 | i1, 0};     // SI.1: its lines decay (decayStateSmall), whatever g
    case Atom::Transient: return {R::Memory, i0 | i1, 0};  // TD.1: its envelopes decay; flushed, out 0 and no bang
    case Atom::Crossover: return {R::Memory, i0 | i1, 0};  // MB.1: its sections decay; flushed, every band 0
    case Atom::SideBand: return {R::Memory, i0 | i1, 0};   // SI.7: its filters decay, wherever lo and hi are
    case Atom::BandDynamics: return {R::Memory, i0 | i1, 0};  // VS.11: filter and follower decay; flushed, the share is 0
    case Atom::LevelGain: return {R::Memory, i0 | i1, 0};  // MC.1: level and followers decay; flushed, every output is 0
    case Atom::OversampleUp:  // AQ.23: x (input 1 is the factor); their half-band cascades decay
    case Atom::OversampleDown: return {R::Memory, i0, 0};
    case Atom::OversampleHold:  // no state: the frame's mask in every sub-sample; any of a frame's sub-samples
    case Atom::OversampleAny: return {R::All, i0, 0};
    case Atom::Z1Read:
    case Atom::DelayReadLinear:
    case Atom::DelayReadCubic:
    case Atom::DelayReadAllpass:
    case Atom::DelayReadWhole:
    case Atom::DelayReadFade: return {R::Memory, 0, 0};  // the history its write half stores
    case Atom::Gain: return {R::Smoother, i0, i1 | i2};
    case Atom::GainAdd: return {R::Smoother, i0 | i1, i2 | i3};
    default: return {};
  }
}

uint32_t silenceTail(Atom a, const StateInit& init) noexcept {  // RT-safe
  switch (a) {
    case Atom::Z1:
    case Atom::Z1Read:
    case Atom::Z1Write:
    case Atom::Rise:
    case Atom::Fall:
    case Atom::Change: return 1;
    case Atom::TruePeak: return 11;  // DY.5: x[n − 11] is its oldest tap
    default: break;
  }
  if (!isDelay(a)) return 0;  // svf: 0 (its state decays: decayStateSmall)
  // The oldest tap: floor(d) + 1 (linear, allpass after its borrow) or + 2 (cubic) frames for d ≤ max.
  return clampMaxDelay(init.maxDelayFrames, ringLanes(init)) + 3u;
}

bool hasDecayState(Atom a) noexcept {  // RT-safe
  return a == Atom::Svf || a == Atom::Follow || a == Atom::Window || a == Atom::TruePeak || a == Atom::Convolve ||
         a == Atom::Widen || a == Atom::Transient || a == Atom::Crossover || a == Atom::OversampleUp || a == Atom::OversampleDown || a == Atom::BandDynamics ||
         a == Atom::SideBand || a == Atom::LevelGain;
}

bool decayStateSmall(Atom a, const void* state, float eps, bool historySmall) noexcept {  // RT-safe
  switch (a) {
    case Atom::Svf: return detail::svfStateSmall(state, eps);
    case Atom::Follow: return detail::followStateSmall(state, eps);
    case Atom::Window: return detail::windowStateSmall(state, eps, historySmall);
    case Atom::TruePeak: return detail::truePeakStateSmall(state, eps);
    case Atom::Convolve: return detail::convolveStateSmall(state);  // CV.1: silent for the engine's tail
    case Atom::Widen: return detail::widenStateSmall(state, eps, historySmall);  // SI.1
    case Atom::Transient: return detail::transientStateSmall(state, eps);  // TD.1
    case Atom::Crossover: return detail::crossoverStateSmall(state, eps);  // MB.1
    case Atom::SideBand: return detail::sideBandStateSmall(state, eps);  // SI.7
    case Atom::BandDynamics: return detail::bandDynamicsStateSmall(state, eps);  // VS.11
    case Atom::LevelGain: return detail::levelGainStateSmall(state, eps);  // MC.1
    case Atom::OversampleUp:
    case Atom::OversampleDown: return detail::oversampleStateSmall(state, eps);  // AQ.23
    default: return false;
  }
}

bool decayStateFlush(Atom a, void* state) noexcept {  // RT-safe
  switch (a) {
    case Atom::Svf: return detail::svfStateFlush(state);
    case Atom::Follow: return detail::followStateFlush(state);
    case Atom::Window: return detail::windowStateFlush(state);
    case Atom::TruePeak: return detail::truePeakStateFlush(state);
    case Atom::Widen: return detail::widenStateFlush(state);  // SI.1
    case Atom::Transient: return detail::transientStateFlush(state);  // TD.1
    case Atom::Crossover: return detail::crossoverStateFlush(state);  // MB.1
    case Atom::SideBand: return detail::sideBandStateFlush(state);  // SI.7
    case Atom::BandDynamics: return detail::bandDynamicsStateFlush(state);  // VS.11
    case Atom::LevelGain: return detail::levelGainStateFlush(state);  // MC.1
    case Atom::OversampleUp:
    case Atom::OversampleDown: return detail::oversampleStateFlush(state);  // AQ.23
    default: return false;
  }
}

bool hasConvergeState(Atom a) noexcept { return a == Atom::Follow; }  // RT-safe

bool convergeStateStill(Atom a, void* state, float eps) noexcept {  // RT-safe
  return a == Atom::Follow && detail::followStill(state, eps);
}

// ---- value ranges (AU.dsp, RB-DY H4) ------------------------------------------------------------------------------

namespace {

constexpr float kInf = std::numeric_limits<float>::infinity();

bool hasInf(ValueRange r) noexcept { return r.lo == -kInf || r.hi == kInf; }
bool has0(ValueRange r) noexcept { return r.lo <= 0.0f && r.hi >= 0.0f; }
bool ordered(ValueRange r) noexcept { return r.lo == r.lo && r.hi == r.hi && r.lo <= r.hi; }

bool addRange(ValueRange a, ValueRange b, ValueRange& o) noexcept {
  if ((a.lo == -kInf && b.hi == kInf) || (a.hi == kInf && b.lo == -kInf)) return false;  // inf − inf
  o = {a.lo + b.lo, a.hi + b.hi};
  return true;
}
ValueRange negRange(ValueRange a) noexcept { return {-a.hi, -a.lo}; }
bool mulRange(ValueRange a, ValueRange b, ValueRange& o) noexcept {
  if ((has0(a) && hasInf(b)) || (has0(b) && hasInf(a))) return false;  // 0 · inf
  const float p[4] = {a.lo * b.lo, a.lo * b.hi, a.hi * b.lo, a.hi * b.hi};
  o = {std::min({p[0], p[1], p[2], p[3]}), std::max({p[0], p[1], p[2], p[3]})};
  return true;
}
// fma(a, b, c) over the box: the exact a·b + c is bilinear in (a, b) and increasing in c, the rounding monotone, so
// the corners with c's ends bound it.
bool fmaRange(ValueRange a, ValueRange b, ValueRange c, ValueRange& o) noexcept {
  ValueRange p;
  if (!mulRange(a, b, p) || !addRange(p, c, o)) return false;
  float lo = kInf, hi = -kInf;
  for (const float x : {a.lo, a.hi})
    for (const float y : {b.lo, b.hi}) {
      lo = std::min(lo, std::fma(x, y, c.lo));
      hi = std::max(hi, std::fma(x, y, c.hi));
    }
  o = {lo, hi};
  return true;
}
ValueRange unite(ValueRange a, ValueRange b) noexcept { return {std::min(a.lo, b.lo), std::max(a.hi, b.hi)}; }

// The dB conversions: exact at ±0 / ±inf (gain_to_db(0) = −inf, db_to_gain(−inf) = 0, both kernels), otherwise the
// double value widened by far more than either kernel's error (the fast ones': ≤ 4e-5 dB, ≤ 2e-6 relative).
float toDb(float g, bool up) noexcept {
  if (g < std::numeric_limits<float>::min()) return -kInf;  // 0 and denormals (flushed on audio threads: −inf)
  if (g == kInf) return kInf;
  const double d = 20.0 * std::log10(static_cast<double>(g));
  return static_cast<float>(up ? d + 1e-3 + 1e-6 * std::fabs(d) : d - 1e-3 - 1e-6 * std::fabs(d));
}
float fromDb(float db, bool up) noexcept {
  if (db == -kInf) return 0.0f;
  if (db == kInf) return kInf;
  const double g = std::pow(10.0, static_cast<double>(db) / 20.0) * (up ? 1.0 + 1e-4 : 1.0 - 1e-4);
  if (!up) return g < static_cast<double>(std::numeric_limits<float>::min()) ? 0.0f : static_cast<float>(g);
  return g > static_cast<double>(std::numeric_limits<float>::max()) ? kInf : static_cast<float>(g);
}

}  // namespace

bool rangeOf(Atom a, const ValueRange* in, uint32_t numIn, ValueRange& out) noexcept {  // RT-safe
  for (uint32_t i = 0; i < numIn; ++i)
    if (!ordered(in[i])) return false;
  auto need = [&](uint32_t k) noexcept { return numIn >= k; };
  ValueRange o{};
  switch (a) {
    case Atom::Const:
      if (!need(1)) return false;
      o = in[0];
      break;
    case Atom::Add:
      if (!need(2) || !addRange(in[0], in[1], o)) return false;
      break;
    case Atom::Sub:
      if (!need(2) || !addRange(in[0], negRange(in[1]), o)) return false;
      break;
    case Atom::Mul:
      if (!need(2) || !mulRange(in[0], in[1], o)) return false;
      break;
    case Atom::Div: {
      if (!need(2) || has0(in[1]) || (hasInf(in[0]) && hasInf(in[1]))) return false;
      const ValueRange x = in[0], y = in[1];
      const float p[4] = {x.lo / y.lo, x.lo / y.hi, x.hi / y.lo, x.hi / y.hi};
      o = {std::min({p[0], p[1], p[2], p[3]}), std::max({p[0], p[1], p[2], p[3]})};
      break;
    }
    case Atom::Min:
      if (!need(2)) return false;
      o = {std::min(in[0].lo, in[1].lo), std::min(in[0].hi, in[1].hi)};
      break;
    case Atom::Max:
      if (!need(2)) return false;
      o = {std::max(in[0].lo, in[1].lo), std::max(in[0].hi, in[1].hi)};
      break;
    case Atom::Neg:
      if (!need(1)) return false;
      o = negRange(in[0]);
      break;
    case Atom::Abs:
      if (!need(1)) return false;
      o = in[0].lo >= 0.0f ? in[0] : in[0].hi <= 0.0f ? negRange(in[0]) : ValueRange{0.0f, std::max(-in[0].lo, in[0].hi)};
      break;
    case Atom::Floor:
      if (!need(1)) return false;
      o = {std::floor(in[0].lo), std::floor(in[0].hi)};
      break;
    case Atom::Sqrt:
    case Atom::SqrtFast:
      if (!need(1) || in[0].lo < 0.0f) return false;
      o = {std::sqrt(in[0].lo), std::sqrt(in[0].hi)};
      break;
    case Atom::Clip:  // min(max(x, lo), hi)
      if (!need(3)) return false;
      o = {std::min(std::max(in[0].lo, in[1].lo), in[2].lo), std::min(std::max(in[0].hi, in[1].hi), in[2].hi)};
      break;
    case Atom::MulAdd:
      if (!need(3) || !fmaRange(in[0], in[1], in[2], o)) return false;
      break;
    case Atom::Lerp: {  // fma(t, b − a, a)
      ValueRange d;
      if (!need(3) || !addRange(in[1], negRange(in[0]), d) || !fmaRange(in[2], d, in[0], o)) return false;
      break;
    }
    case Atom::Select:
      if (!need(3)) return false;
      o = unite(in[1], in[2]);
      break;
    case Atom::Mux:
      if (!need(2)) return false;
      o = in[1];
      for (uint32_t i = 2; i < numIn; ++i) o = unite(o, in[i]);
      break;
    case Atom::GainToDb:
    case Atom::GainToDbFast:
      if (!need(1) || in[0].lo < 0.0f) return false;
      o = {toDb(in[0].lo, false), toDb(in[0].hi, true)};
      break;
    case Atom::DbToGain:
    case Atom::DbToGainFast:
      if (!need(1)) return false;
      o = {fromDb(in[0].lo, false), fromDb(in[0].hi, true)};
      break;
    case Atom::Atan2:  // MX.2: [−π, π] (the float constants round up: π's float is above π)
      if (!need(2)) return false;
      o = {-3.14159274f, 3.14159274f};
      break;
    default: return false;
  }
  if (!ordered(o)) return false;
  out = o;
  return true;
}

float delayMaxFloat(uint32_t maxDelay) noexcept {  // (the oldest taps past the headroom wrap onto frames just written)
  const float f = static_cast<float>(maxDelay);
  return static_cast<uint64_t>(f) > maxDelay ? std::nextafter(f, 0.0f) : f;
}

uint32_t maxDelayFramesLimit(uint32_t lanes) noexcept {
  const size_t l = lanes == kGroupLanes ? kGroupLanes : 1u;
  return static_cast<uint32_t>(kMaxDelayRingBytes / sizeof(float) / l) - kRingHeadroom;
}

uint32_t windowFramesLimit(uint32_t lanes) noexcept {
  // 8 lanes: L + 1 rows of values and ⌈L / 8⌉ rows of scratch, ≈ 9L floats per lane-row of 8.
  return lanes == kGroupLanes ? static_cast<uint32_t>(kMaxDelayRingBytes / sizeof(float) / 9u) - 16u
                              : static_cast<uint32_t>(kMaxDelayRingBytes / sizeof(float)) - 16u;
}

static uint32_t windowLength(const StateInit& init) noexcept {
  const uint32_t lanes = init.lanes == kGroupLanes ? kGroupLanes : 1u;
  const uint32_t hi = windowFramesLimit(lanes);
  return init.windowFrames < 1 ? 1u : init.windowFrames > hi ? hi : init.windowFrames;
}

static size_t windowStateBytes(const StateInit& init) noexcept {
  const size_t len = windowLength(init);
  const size_t floats = init.lanes == kGroupLanes ? (len + 1) * 8 + (len + 7) / 8 * 8 : len + 1;
  return (sizeof(WindowState) + floats * sizeof(float) + kStateAlign - 1) / kStateAlign * kStateAlign;
}

static size_t svfStateBytes(const StateInit& init) noexcept {
  const uint32_t n = init.svfSections < 1 ? 1u : init.svfSections > kSvfStateSections ? kSvfStateSections : init.svfSections;
  const size_t bytes = kSvfHeaderBytes + static_cast<size_t>(n) * kSvfFields * sizeof(float) * (init.lanes == kGroupLanes ? 8u : 1u);
  return (bytes + kStateAlign - 1) / kStateAlign * kStateAlign;
}

size_t stateBytes(Atom a, const StateInit& init) noexcept {
  if (static_cast<uint32_t>(a) >= kAtomCount) return 0;
  if (a == Atom::Svf) return svfStateBytes(init);
  if (a == Atom::Window) return windowStateBytes(init);
  if (a == Atom::Widen) return detail::widenStateBytes(init.sampleRate);  // SI.1
  const size_t base = kernelInfo(a).stateSize;
  if (!isDelay(a)) return base;
  const uint32_t lanes = ringLanes(init);
  const uint32_t maxDelay = clampMaxDelay(init.maxDelayFrames, lanes);
  // size_t throughout (M1 review H3: the uint32 product wrapped to 0 bytes for a 2^30-frame mono ring).
  return base + static_cast<size_t>(delayCapacity(maxDelay)) * lanes * sizeof(float);
}

DelayAgeFn findDelayAge(Atom readKernel) noexcept { return detail::findMemoryDelayAge(readKernel); }  // RT-safe

PassThroughFn findPassThrough(Atom a, uint32_t lanes) noexcept {  // RT-safe
  return a == Atom::TuningHz ? detail::findTuningPassThrough(lanes) : nullptr;
}
int32_t passThroughInput(Atom a, uint32_t out) noexcept {  // RT-safe
  if (a == Atom::TuningHz) return out == 0 ? 2 : out == 1 ? 3 : -1;  // hz ← hz, cents ← cents
  return -1;
}

uint32_t rampableInputs(Atom a, uint32_t numIn) noexcept {  // RT-safe
  const KernelInfo& ki = kernelInfo(a);
  const uint32_t all = numIn >= 32 ? 0xFFFFFFFFu : (1u << numIn) - 1u;
  uint32_t no = ki.boolIn | ki.splRequired;
  switch (a) {
    case Atom::Mux: no |= kB0; break;                 // the index
    case Atom::Demux: no |= kB0; break;               // the index
    case Atom::Counter: no |= kB3; break;             // n
    case Atom::ClockDiv: no |= kB1; break;            // n
    case Atom::Pulse: no |= kB0; break;               // the period (a count of samples)
    case Atom::Timer: no |= kB1; break;               // the duration (a count of samples)
    case Atom::DelayFade: no |= kB1; break;           // DT.2: the delay (its head glides / crossfades itself)
    case Atom::DelayReadFade: no |= kB0; break;
    // DY.1: follow's time constants (a new value takes effect at once: the envelope itself is continuous, so a ramp
    // would only move the coefficients onto the per-frame path).
    case Atom::Follow: no |= kB1 | kB2; break;
    // VS.11: all but the gain (which has to be the svf's at every step): the follower smooths what they do.
    case Atom::BandDynamics: no |= kB2 | kB3 | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 8); break;
    // MC.1: input only (a gain on the sound itself): the followers smooth what the law's inputs do, and the gain runs on a line.
    case Atom::LevelGain: no |= 0x7F8u; break;
    // noise_step: the sync grid (a note value), colour (a design: recomputed when it changes), steps (a count), seed.
    case Atom::NoiseStep: no |= kB3 | kB6 | (1u << 8) | (1u << 9); break;
    // tuning_hz: none. Its inputs are pitch identities (degree, equave, the tuning node) and the tuning's values, which
    // automation already drives per sample (TuningTableView::live) and whose region crossings fall on exact samples.
    case Atom::TuningHz: return 0;
    case Atom::Const: break;                          // a fill: its input is the value
    case Atom::ParamRamp: return 0;
    default: break;
  }
  return all & ~no;
}

void initState(Atom a, void* state, const StateInit& init) noexcept {  // RT-safe
  const size_t bytes = stateBytes(a, init);
  if (bytes == 0 || state == nullptr) return;
  std::memset(state, 0, bytes);  // every field's initial value is 0 / false unless set below
  switch (a) {
    case Atom::Z1:
    case Atom::Z1Read:
    case Atom::Z1Write: {
      auto& s = *static_cast<Z1State*>(state);
      for (float& v : s.last) v = init.z1Init;
      break;
    }
    case Atom::ClockDiv: {
      auto& s = *static_cast<ClockDivState*>(state);
      for (int32_t& k : s.k) k = -1;
      break;
    }
    case Atom::Phasor:
    case Atom::SineHz: {
      auto& s = *static_cast<PhasorState*>(state);
      s.incScale = 4294967296.0 / init.sampleRate;
      s.halfSr = static_cast<float>(0.5 * init.sampleRate);
      break;
    }
    case Atom::Noise: {
      auto& s = *static_cast<NoiseState*>(state);
      for (uint32_t l = 0; l < 8; ++l) s.seed[l] = mixSeed(init.seed, l);
      break;
    }
    case Atom::DelayLinear:
    case Atom::DelayCubic:
    case Atom::DelayAllpass:
    case Atom::DelayWhole:
    case Atom::DelayReadLinear:
    case Atom::DelayReadCubic:
    case Atom::DelayReadAllpass:
    case Atom::DelayReadWhole:
    case Atom::DelayWrite:
    case Atom::DelayFade:
    case Atom::DelayReadFade: {
      auto& s = *static_cast<DelayState*>(state);
      s.lanes = ringLanes(init);
      const uint32_t maxDelay = clampMaxDelay(init.maxDelayFrames, s.lanes);
      s.capacity = delayCapacity(maxDelay);
      s.mask = s.capacity - 1;
      s.writePos = 0;
      s.maxDelay = delayMaxFloat(maxDelay);
      break;
    }
    case Atom::SampleReadLinear:
    case Atom::SampleReadCubic: {
      auto& s = *static_cast<SampleReadState*>(state);  // SM.2: stopped until its first reset
      for (float& m : s.active) m = boolMask(false);
      break;
    }
    case Atom::Widen: detail::widenStateInit(state, init.sampleRate); break;  // SI.1
    case Atom::Transient: detail::transientStateInit(state, init.sampleRate); break;  // TD.1
    case Atom::Crossover: detail::crossoverStateInit(state, init.sampleRate); break;  // MB.1
    case Atom::SideBand: detail::sideBandStateInit(state, init.sampleRate); break;  // SI.7
    case Atom::BandDynamics: detail::bandDynamicsStateInit(state, init.sampleRate); break;  // VS.11
    case Atom::LevelGain: detail::levelGainStateInit(state, init.sampleRate); break;  // MC.1
    case Atom::WavetablePos: static_cast<WavetablePosState*>(state)->group = init.voiceGroup; break;
    case Atom::VoiceTap: static_cast<VoiceTapState*>(state)->group = init.voiceGroup; break;
    case Atom::SamplerWarp: static_cast<SamplerWarpState*>(state)->group = init.voiceGroup; break;  // SM.5
    case Atom::Granular: {  // SM.6
      auto& s = *static_cast<GranularState*>(state);
      s.group = init.voiceGroup;
      s.seed = init.seed;
      break;
    }
    case Atom::WavetableLive: {
      auto& s = *static_cast<WavetableLiveState*>(state);
      s.group = init.voiceGroup;
      s.sampleRate = static_cast<float>(init.sampleRate);
      break;
    }
    case Atom::WavetableShape: {
      auto& s = *static_cast<WavetableShapeState*>(state);
      s.group = init.voiceGroup;
      s.sampleRate = static_cast<float>(init.sampleRate);
      break;
    }
    case Atom::NoiseStep: {
      auto& s = *static_cast<NoiseStepState*>(state);
      const float nan = std::numeric_limits<float>::quiet_NaN();
      for (uint32_t l = 0; l < 8; ++l) {
        s.seed[l] = mixSeed(init.seed, l);
        s.prevCell[l] = nan;
        s.colourKey[l] = nan;  // designed at the first call
        s.white[l] = boolMask(true);
        s.gain[l] = 1.0f;
        s.u[l] = 1.0f;
        s.du[l] = 2.0f;
        s.keyTag[l] = std::bit_cast<float>(kNoiseStepNoKey);
        s.rateKey[l] = std::bit_cast<float>(kNoiseStepNoKey);
      }
      s.base = mixSeed(init.seed, 0x51ED27u);
      s.group = init.voiceGroup * 0x9E3779B9u;  // voice groups apart (0: one instance)
      s.sampleRate = static_cast<float>(init.sampleRate);
      break;
    }
    case Atom::Window: {  // zero history: values 0 (initState's memset), the empty suffix and prefix NaN
      auto& s = *static_cast<WindowState*>(state);
      const uint32_t lanes = init.lanes == kGroupLanes ? kGroupLanes : 1u;
      const uint32_t len = windowLength(init);
      const uint32_t op = init.windowOp <= 2 ? init.windowOp : 0u;
      const float nan = std::numeric_limits<float>::quiet_NaN();
      for (uint32_t l = 0; l < 8; ++l) {
        s.prefix[l] = nan;
        s.length[l] = len;
        s.op[l] = op;
        s.lanes[l] = lanes;
      }
      float* v = s.values();
      for (uint32_t l = 0; l < lanes; ++l) v[static_cast<size_t>(len) * lanes + l] = nan;
      break;
    }
    case Atom::Svf: {  // key 0: designed on the first call
      auto& s = *static_cast<SvfState*>(state);
      const uint32_t n = init.svfSections < 1 ? 1u : init.svfSections > kSvfStateSections ? kSvfStateSections : init.svfSections;
      const auto f = static_cast<float>(init.sampleRate);
      const double sr = f > 0.0f && f < 1e12f ? f : 48000.0;  // (NaN: 48000)
      for (uint32_t l = 0; l < 8; ++l) {
        s.sampleRate[l] = f;
        s.wPerHz[l] = static_cast<float>(6.283185307179586 / sr);
        s.maxHz[l] = static_cast<float>(0.49 * sr);
        s.sections[l] = n;
        s.lanes[l] = init.lanes == kGroupLanes ? 8u : 1u;
      }
      break;
    }
    default:
      break;
  }
}

}  // namespace pq::dsp
