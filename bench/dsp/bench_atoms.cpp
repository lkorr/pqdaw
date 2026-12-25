// Per-atom kernel cost (T1.6): every leaf atom at 1 lane (global signal) and 8 lanes (one AVX2 voice group),
// all inputs audio rate (Blk), 64-frame blocks, called through the KernelFn pointer exactly as the interpreter
// will. Also buffer ⊗ param (Blk ⊗ Spl) for the hot binary atoms.
//   L1: ns per sample.  L8: ns per frame (8 voices) and ns per voice-sample (= frame / 8).
// Prints BENCH lines and a markdown table for bench/RESULTS.md. T1.11: one runner benchmark per atom variant
// (`atom/<name>[ (spl…)]`, rows `… L1` / `… L8`): pq_bench_dsp [--filter REGEX] [--csv FILE] [--pad N] (pq_bench.h).
// Q94: `atom/<exact fn> (1-lane tail)`: the S1 scalar path of the exact transcendentals alone.

#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/core/cpu.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/tap_ring.h"
#include "pq/dsp/atoms.h"
#include "pq/dsp/atom_state.h"
#include "pq/dsp/sample_slot.h"
#include "pq/dsp/tables.h"
#include "pq_bench.h"

using pq::dsp::Atom;

void addResampleBenches(pq::bench::Runner& runner);  // bench_resample.cpp (T5.4)
void addWarpBenches(pq::bench::Runner& runner);      // bench_warp.cpp (T6.3)
void addFrameTableBenches(pq::bench::Runner& runner);  // bench_frame_table.cpp (TMM.1)
void addOversampleBenches(pq::bench::Runner& runner);  // bench_oversample.cpp (TMM.6)
void addWaveLiveBenches(pq::bench::Runner& runner);    // bench_wave_live.cpp (TMM.8)
void addCurveBenches(pq::bench::Runner& runner);       // bench_curve.cpp (GU.1)
void addSvfBenches(pq::bench::Runner& runner);         // bench_svf.cpp (EQ.1)
void addNoiseBenches(pq::bench::Runner& runner);       // bench_noise.cpp (NZ.1)
void addArpBenches(pq::bench::Runner& runner);         // bench_arp.cpp (AP.1)
void addDrumBenches(pq::bench::Runner& runner);        // bench_drum.cpp (DR.2)
void addScopeBenches(pq::bench::Runner& runner);       // bench_scope.cpp (OP.6)
void addPluginBenches(pq::bench::Runner& runner);      // bench_plugin.cpp (VP.4)
void addConvolveBenches(pq::bench::Runner& runner);    // bench_convolve.cpp (CV.1)
void addImagerBenches(pq::bench::Runner& runner);      // bench_imager.cpp (SI.1)
void addTransientBenches(pq::bench::Runner& runner);   // bench_transient.cpp (TD.1)
void addCrossoverBenches(pq::bench::Runner& runner);   // bench_crossover.cpp (MB.1)
void addVisualizerBenches(pq::bench::Runner& runner);  // bench_visualizer.cpp (VS.1)
void printOversampleTable();

namespace {

constexpr uint32_t kFrames = 64;
constexpr uint32_t kMaxIn = 13, kMaxOut = 4;  // sample_read has 13 inputs (SM.15: tempo, sampleBpm)

struct Fixture {
  // All block buffers are slices of one arena, like the interpreter's scratch memory. `pad` floats between
  // consecutive buffers: with pad = 0 the 2 KiB buffers sit at multiples of 4 KiB from each other in pairs,
  // which provokes 4K aliasing between loads and stores.
  pq::AlignedBuffer<float> arena;
  float* in[kMaxIn]{};
  float* out[kMaxOut]{};
  pq::AlignedBuffer<float> state{1 << 18};  // 1 MiB: an 8-lane delay with 4096 frames needs 256 KiB + header
  const float* inPtrs[kMaxIn]{};
  float* outPtrs[kMaxOut]{};
  pq::dsp::Wavetable wt;
  pq::dsp::ShaperTable sh;
  // SM.2: a mono and a stereo slot of the same 1 s sample (the stereo rows: gSampleStereo; with mips, as a pinned one).
  pq::EpochReclaimer reclaimer{1};
  pq::dsp::SampleSlot sampleMono, sampleStereo;
  explicit Fixture(uint32_t pad) : arena((kMaxIn + kMaxOut) * (kFrames * 8 + pad)) {
    const uint32_t stride = kFrames * 8 + pad;
    for (uint32_t i = 0; i < kMaxIn; ++i) in[i] = arena.data() + i * stride;
    for (uint32_t o = 0; o < kMaxOut; ++o) out[o] = arena.data() + (kMaxIn + o) * stride;
    for (uint32_t o = 0; o < kMaxOut; ++o) outPtrs[o] = out[o];
    const auto cycle = pq::dsp::Wavetable::basicCycle(pq::dsp::BasicShape::Saw, 2048);
    wt = pq::dsp::Wavetable::build(cycle.span()).value();
    std::vector<float> pts(1025);
    for (size_t i = 0; i < pts.size(); ++i) pts[i] = static_cast<float>(std::tanh(-3.0 + 6.0 * i / 1024.0));
    sh = pq::dsp::ShaperTable::build(pts, -1.0f, 1.0f).value();
    std::vector<float> smp(48000);
    for (size_t i = 0; i < smp.size(); ++i) smp[i] = static_cast<float>(std::sin(0.01 * i));
    std::vector<float> smpR(smp.size());
    for (size_t i = 0; i < smp.size(); ++i) smpR[i] = static_cast<float>(std::cos(0.013 * i));
    (void)sampleMono.publish(pq::dsp::SampleData::source(pq::dsp::SampleData::build(smp).value(), 48000.0), 48000.0, reclaimer);
    (void)sampleStereo.publish(pq::dsp::SampleData::source(pq::dsp::SampleData::build(smp, smpR, 3).value(), 48000.0), 48000.0,
                               reclaimer);
  }
};

// Wavetable phase increment per sample and its per-lane spread. Default: 0.013 cycles (624 Hz at 48 kHz, inside a
// mip crossfade), lanes 10 % apart; the " (steady 1 kHz)" variant: one pitch where only the upper level is read.
float gWavetableInc = 0.013f, gWavetableSpread = 0.1f;
// SM.2: the sample atoms read the stereo slot (the " (stereo …)" rows).
bool gSampleStereo = false;
// sample_read's rows by what a call meets: the lanes playing (of eight), one rate for all (0: 0.6 to 1.4), the loop
// crossfade and the fade in (frames).
struct SampleCase {
  uint32_t lanes = 8;
  float rate = 0.0f, loopFade = 0.0f, fadeIn = 0.0f;
};
SampleCase gSample;
// DT.4: delay_fade's `crossfade` input: 1 Crossfade (DT.2's rows), 0 Repitch (the " (repitch)" rows).
float gDelayFadeXfade = 1.0f;
// DY.1: window's length (frames) and op for the " (L …)" rows.
uint32_t gWindowFrames = 1, gWindowOp = 0;

// Realistic input values per atom/input (frame t, lane l).
float inputValue(Atom a, uint32_t i, uint32_t t, uint32_t l, bool isBool) {
  // Oscillator / playhead resets: none in the measured blocks (the common case; a firing reset switches the
  // block to the per-sample path).
  const bool isReset = i == 1 && (a == Atom::Phasor || a == Atom::SineHz || a == Atom::SampleReadLinear ||
                                  a == Atom::SampleReadCubic);
  if (isReset) return pq::dsp::boolMask(false);
  if (isBool) return pq::dsp::boolMask(((t + l) / 5) % 3 == 0);
  const float r = 0.1f + 0.8f * static_cast<float>((t * 37 + l * 11) % 101) / 100.0f;  // [0.1, 0.9]
  switch (a) {
    case Atom::DelayLinear: case Atom::DelayCubic: case Atom::DelayAllpass: case Atom::DelayWhole:
      return i == 1 ? 10.0f + 40.0f * r : r;
    case Atom::DelayReadLinear: case Atom::DelayReadCubic: case Atom::DelayReadAllpass: case Atom::DelayReadWhole:
      return 10.0f + 40.0f * r;
    // DT.2: delay_fade (x, delay, fade, crossfade) / its read (delay, fade, crossfade); fade 64 frames. A Blk delay
    // jumping per sample is the worst case (Crossfade: a fade every frame, both heads read; DT.4 Repitch: a new glide
    // every frame); " (spl delay)" is the common case, at rest. crossfade: gDelayFadeXfade (1: DT.2's rows).
    case Atom::DelayFade: return i == 1 ? 10.0f + 40.0f * r : i == 2 ? 64.0f : i == 3 ? gDelayFadeXfade : r;
    case Atom::DelayReadFade: return i == 0 ? 10.0f + 40.0f * r : i == 1 ? 64.0f : gDelayFadeXfade;
    case Atom::Phasor: case Atom::SineHz:
      return 100.0f + 1000.0f * r;
    case Atom::Wavetable:
      return std::fmod(gWavetableInc * static_cast<float>(t) * (1.0f + gWavetableSpread * l), 1.0f);
    // rate, reset, start, loopStart, loopEnd (a loop over most of the sample); SM.2: fade, pingpong 0, end (none),
    // fadeIn, fadeOut 0, units 0 (frames); tempo 0 (off), sampleBpm.
    case Atom::SampleReadLinear: case Atom::SampleReadCubic:
      if (i == 0) return gSample.rate > 0.0f ? gSample.rate : 0.5f + r;
      if (i == 5) return gSample.loopFade;
      if (i == 8) return gSample.fadeIn;
      return i == 3 ? 1000.0f : i == 4 ? 40000.0f : i == 7 ? 1.0e30f : 0.0f;
    case Atom::SamplePosLinear: case Atom::SamplePosCubic:
      return 100.0f + 30000.0f * r;
    case Atom::Mux: case Atom::Demux:
      return i == 0 ? 3.0f * r : r;
    case Atom::Counter: case Atom::ClockDiv:
      return 8.0f;
    case Atom::Pulse: return 16.0f;
    case Atom::Timer: return 8.0f;
    case Atom::Shaper: return 2.0f * r - 1.0f;
    case Atom::CentsToHz: case Atom::CentsToHzFast: return i == 0 ? 2400.0f * r - 1200.0f : 261.626f;
    case Atom::HzToCents: case Atom::HzToCentsFast: return i == 0 ? 1000.0f * r : 261.626f;
    case Atom::Clip: return i == 0 ? 2.0f * r - 1.0f : i == 1 ? -0.5f : 0.5f;
    // DY.1: follow's attack 1 ms, release 100 ms (samples at 48 kHz); window: a signal in [−0.8, 0.8].
    case Atom::Follow: return i == 1 ? 48.0f : i == 2 ? 4800.0f : r;
    case Atom::Window:
    case Atom::TruePeak: return 2.0f * r - 1.0f;  // DY.5: an audio signal (its cost does not depend on it)
    default: return r;
  }
}

struct TableRow {
  std::string name;
  double l1 = 0, l8 = 0;
};

TableRow benchAtom(pq::bench::Context& ctx, Fixture& fx, Atom a, uint32_t splMask, const char* suffix) {
  const auto& info = pq::dsp::kernelInfo(a);
  const uint32_t nIn = info.variadicIn ? 4u : info.numIn;
  const uint32_t nOut = info.variadicOut ? 4u : info.numOut;
  const void* resource = info.resource == pq::dsp::Resource::Wavetable ? static_cast<const void*>(&fx.wt.view())
                         : info.resource == pq::dsp::Resource::Shaper  ? static_cast<const void*>(&fx.sh.view())
                         : info.resource == pq::dsp::Resource::Sample
                             ? static_cast<const void*>(gSampleStereo ? &fx.sampleStereo : &fx.sampleMono)
                                                                       : nullptr;
  TableRow row;
  row.name = std::string(info.name) + suffix;
  for (uint32_t lanes : {1u, 8u}) {
    const uint32_t mask = splMask | info.splRequired;
    for (uint32_t i = 0; i < nIn; ++i) {
      const bool isBool = (info.boolIn >> i) & 1u;
      const bool spl = (mask >> i) & 1u;
      for (uint32_t t = 0; t < kFrames; ++t)
        for (uint32_t l = 0; l < lanes; ++l) {
          const float v = inputValue(a, i, spl ? 0 : t, l, isBool);
          fx.in[i][static_cast<size_t>(t) * lanes + l] = v;
        }
      if (spl && lanes == 1)
        for (uint32_t k = 1; k < 8; ++k) fx.in[i][k] = fx.in[i][0];
      fx.inPtrs[i] = fx.in[i];
    }
    pq::dsp::StateInit init;
    init.lanes = lanes;
    init.maxDelayFrames = 4096;
    init.seed = 7;
    init.windowFrames = gWindowFrames;
    init.windowOp = gWindowOp;
    if (pq::dsp::stateBytes(a, init) > fx.state.size() * sizeof(float)) {
      std::printf("state buffer too small for %s\n", info.name);
      std::abort();
    }
    pq::dsp::initState(a, fx.state.data(), init);
    if (a == Atom::SampleReadLinear || a == Atom::SampleReadCubic) {  // SM.2: playing (a read starts stopped)
      auto& st = *reinterpret_cast<pq::dsp::SampleReadState*>(fx.state.data());
      const auto* slot = static_cast<const pq::dsp::SampleSlot*>(resource);
      for (uint32_t l = 0; l < 8; ++l) {
        st.active[l] = pq::dsp::boolMask(l < gSample.lanes);
        st.gen[l] = static_cast<uint32_t>(slot->generation());
        st.index[l] = 0;  // (as the pre-SM.2 read started: every lane at frame 0, playing)
      }
    }
    const pq::dsp::KernelFn fn = pq::dsp::findKernel(a, lanes, mask);
    pq::dsp::KernelArgs args{fx.inPtrs, fx.outPtrs, fx.state.data(), resource, kFrames,
                             static_cast<uint16_t>(nIn), static_cast<uint16_t>(nOut), mask};
    const auto s = ctx.measure([&] {
      fn(args);
      pq::bench::doNotOptimize(fx.out[0][0]);
    }, kFrames, lanes == 1 ? "ns/sample" : "ns/frame(8 voices)", lanes == 1 ? "L1" : "L8");
    (lanes == 1 ? row.l1 : row.l8) = s.medianNs;
  }
  return row;
}

// The 1-lane scalar path alone (QUESTIONS Q94): an element-wise kernel at L = 1 runs 8 samples at a time with AVX2
// and only a block's remainder (or a per-sample loop's single frame) with the S1 functions. Nine 7-frame calls over
// the 64-frame inputs are all remainder, so this is the S1 cost per sample plus a ninth of a call each.
void benchScalarTail(pq::bench::Context& ctx, Fixture& fx, Atom a) {
  const auto& info = pq::dsp::kernelInfo(a);
  const uint32_t nIn = info.numIn, nOut = info.numOut;
  for (uint32_t i = 0; i < nIn; ++i)
    for (uint32_t t = 0; t < kFrames; ++t) fx.in[i][t] = inputValue(a, i, t, 0, false);
  constexpr uint32_t kTail = 7, kCalls = 9;
  const float* ins[kCalls][kMaxIn]{};
  float* outs[kCalls][kMaxOut]{};
  pq::dsp::KernelArgs args[kCalls];
  const pq::dsp::KernelFn fn = pq::dsp::findKernel(a, 1, info.splRequired);
  for (uint32_t c = 0; c < kCalls; ++c) {
    for (uint32_t i = 0; i < nIn; ++i) ins[c][i] = fx.in[i] + c * kTail;
    for (uint32_t o = 0; o < nOut; ++o) outs[c][o] = fx.out[o] + c * kTail;
    args[c] = pq::dsp::KernelArgs{ins[c], outs[c], nullptr, nullptr, kTail, static_cast<uint16_t>(nIn),
                                  static_cast<uint16_t>(nOut), info.splRequired};
  }
  ctx.measure([&] {
    for (const auto& ar : args) fn(ar);
    pq::bench::doNotOptimize(fx.out[0][0]);
  }, kTail * kCalls, "ns/sample", "S1 (7-frame calls)");
}

}  // namespace

int main(int argc, char** argv) {
  pq::DenormalGuard dg;
  // --pad N: padding (floats) between block buffers; default 16 (64 bytes), see Fixture. The other options are the
  // runner's (pq_bench.h).
  uint32_t pad = 16;
  std::vector<char*> args{argv[0]};
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--pad") == 0 && i + 1 < argc) pad = static_cast<uint32_t>(std::atoi(argv[++i]));
    else args.push_back(argv[i]);
  }
  std::printf("CPU: %s, buffer pad %u floats\n", pq::cpuFeatures().brand.c_str(), pad);
  Fixture fx(pad);
  std::vector<TableRow> rows;
  pq::bench::Runner runner("pq_bench_dsp");
  auto add = [&](Atom a, uint32_t splMask, const char* suffix) {
    runner.add(std::string("atom/") + pq::dsp::kernelInfo(a).name + suffix,
               [&fx, &rows, a, splMask, suffix](pq::bench::Context& c) {
                 rows.push_back(benchAtom(c, fx, a, splMask, suffix));
               });
  };
  for (uint32_t ai = 0; ai < pq::dsp::kAtomCount; ++ai) {
    const auto a = static_cast<Atom>(ai);
    // Atoms whose resource this fixture has no instance of are measured where one exists, chosen by the kernel's
    // resource field (TMM.13-fix1 M3: a name list missed TMM.8's wavetable_live / wavetable_shape, which then read a
    // null frame table): a tuning table (tuning_hz: pq_bench_tuning_signal), a frame-table slot or a voice tap
    // (wavetable_pos / _live / _shape, voice_tap: bench_frame_table.cpp, bench_wave_live.cpp, watched and unwatched).
    // signal_tap stays: a null tap is its hidden case (a relaxed load). TMM.6: the oversample converters need their
    // factor (bench_oversample.cpp).
    const pq::dsp::Resource res = pq::dsp::kernelInfo(a).resource;
    // GU.1: curve needs its slot's data (bench_curve.cpp: one segment linear / exp, 16 segments).
    const bool noFixture = res == pq::dsp::Resource::Tuning || res == pq::dsp::Resource::FrameTable ||
                           res == pq::dsp::Resource::VoiceTap || res == pq::dsp::Resource::Curve;
    const bool converter = ai >= static_cast<uint32_t>(Atom::OversampleUp) && ai <= static_cast<uint32_t>(Atom::OversampleAny);
    // EQ.1: svf needs its consts as patterns and per-mode / stage rows (bench_svf.cpp).
    // NZ.1: noise_step needs its consts and a configuration per row (bench_noise.cpp).
    // DY.1: window needs its length / op (the " (L …)" rows below).
    // SM.4: sampler_warp needs a triggered voice and its 16 inputs (bench_warp.cpp: sampler_warp/*); SM.6 granular
    // likewise (bench_warp.cpp: granular/*). CV.1: convolve needs an engine on its slot and is 1-lane only
    // (bench_convolve.cpp: convolve/*).
    if (!noFixture && !converter && a != Atom::Svf && a != Atom::NoiseStep && a != Atom::Window && a != Atom::SamplerWarp &&
        a != Atom::Granular && a != Atom::Convolve && a != Atom::Widen &&  // SI.1: widen is 1-lane only (bench_imager.cpp)
        a != Atom::SideBand &&   // SI.7: likewise
        a != Atom::Transient &&  // TD.1: 1-lane only, Spl params (bench_transient.cpp)
        a != Atom::LevelGain &&  // MC.1: 1-lane only (bench_crossover.cpp)
        a != Atom::Crossover)  // MB.1: 1-lane only, 10 outputs (bench_crossover.cpp)
      add(a, 0, "");
  }
  // Buffer ⊗ param: the second input is a Spl pattern (one vector load per block).
  for (Atom a : {Atom::Add, Atom::Mul, Atom::Div, Atom::Gt, Atom::CentsToHzFast}) add(a, 0b10, " (blk,spl)");
  add(Atom::MulAdd, 0b110, " (blk,spl,spl)");
  add(Atom::Phasor, 0b11, " (spl hz, spl reset)");
  add(Atom::Phasor, 0b10, " (blk hz, spl reset)");
  add(Atom::SineHz, 0b10, " (blk hz, spl reset)");
  add(Atom::SineHz, 0b11, " (spl hz, spl reset)");
  add(Atom::DelayLinear, 0b10, " (spl delay)");
  add(Atom::DelayCubic, 0b10, " (spl delay)");
  add(Atom::DelayFade, 0b10, " (spl delay, at rest)");
  for (const auto& [split, suffix] : {std::pair{0u, " (repitch)"}, std::pair{0b10u, " (spl delay, at rest, repitch)"}})
    runner.add(std::string("atom/delay_fade") + suffix, [&fx, &rows, split, suffix](pq::bench::Context& c) {
      gDelayFadeXfade = 0.0f;
      rows.push_back(benchAtom(c, fx, Atom::DelayFade, split, suffix));
      gDelayFadeXfade = 1.0f;
    });
  add(Atom::SampleReadCubic, 0b11, " (spl rate, spl reset)");
  // SM.2: the Sampler's Re-Pitch read is stereo (docs/plans/SM.md SM.2: ≤ 1.1 × two mono reads).
  for (const auto& [split, suffix] : {std::pair{0u, " (stereo)"}, std::pair{0b11u, " (stereo, spl rate, spl reset)"}})
    runner.add(std::string("atom/sample_read_cubic") + suffix, [&fx, &rows, split, suffix](pq::bench::Context& c) {
      gSampleStereo = true;
      rows.push_back(benchAtom(c, fx, Atom::SampleReadCubic, split, suffix));
      gSampleStereo = false;
    });
  // The same read by what its calls meet: few lanes of the loop, a mip level, a loop crossfade, a fade in.
  for (const auto& [sc, suffix] : {std::pair{SampleCase{1}, " (stereo, spl, loop, 1 of 8)"},
                                   std::pair{SampleCase{3}, " (stereo, spl, loop, 3 of 8)"},
                                   std::pair{SampleCase{1, 2.5f}, " (stereo, spl, rate 2.5, 1 of 8)"},
                                   std::pair{SampleCase{8, 2.5f}, " (stereo, spl, rate 2.5)"},
                                   std::pair{SampleCase{8, 0.0f, 900.0f}, " (stereo, spl, loop fade)"},
                                   std::pair{SampleCase{1, 0.0f, 0.0f, 240.0f}, " (stereo, spl, 5 ms fade in, 1 of 8)"},
                                   std::pair{SampleCase{8, 0.0f, 0.0f, 240.0f}, " (stereo, spl, 5 ms fade in)"}})
    runner.add(std::string("atom/sample_read_cubic") + suffix, [&fx, &rows, sc, suffix](pq::bench::Context& c) {
      gSample = sc;
      gSampleStereo = true;
      rows.push_back(benchAtom(c, fx, Atom::SampleReadCubic, 0b11, suffix));
      gSampleStereo = false;
      gSample = {};
    });
  // DY.1: follow with param-rate times (the dynamics devices' case; the plain row has audio-rate times: an exp per
  // frame); window max / mean / min at 1, 10, 100 ms (48 kHz).
  add(Atom::Follow, 0b110, " (spl attack, spl release)");
  for (const uint32_t op : {0u, 2u, 1u})
    for (const uint32_t len : {48u, 480u, 4800u}) {
      if (op == 1 && len != 480) continue;
      const std::string suffix = std::string(" (") + (op == 0 ? "max" : op == 1 ? "min" : "mean") + ", L " + std::to_string(len) + ")";
      runner.add("atom/window" + suffix, [&fx, &rows, op, len, suffix](pq::bench::Context& c) {
        gWindowFrames = len;
        gWindowOp = op;
        rows.push_back(benchAtom(c, fx, Atom::Window, 0, suffix.c_str()));
        gWindowFrames = 1;
        gWindowOp = 0;
      });
    }
  runner.add("atom/wavetable (steady 1 kHz)", [&fx, &rows](pq::bench::Context& c) {
    gWavetableInc = 1000.0f / 48000.0f;
    gWavetableSpread = 0.0f;
    rows.push_back(benchAtom(c, fx, Atom::Wavetable, 0, " (steady 1 kHz)"));
    gWavetableInc = 0.013f;
    gWavetableSpread = 0.1f;
  });
  for (Atom a : {Atom::Sin, Atom::Tan, Atom::Tanh, Atom::Exp, Atom::Log, Atom::Pow, Atom::CentsToHz, Atom::HzToCents,
                 Atom::DbToGain, Atom::GainToDb})
    runner.add(std::string("atom/") + pq::dsp::kernelInfo(a).name + " (1-lane tail)",
               [&fx, a](pq::bench::Context& c) { benchScalarTail(c, fx, a); });
  // SW.2 (SW-B-12): signal_tap with a reader (a face watching): L1 copies the block, L8 sums the group's lanes first.
  runner.add("atom/signal_tap (watched)", [](pq::bench::Context& c) {
    pq::TapRing ring(pq::dsp::kSignalTapChannels, 8192, 1024);
    ring.addReader();
    pq::AlignedBuffer<float> in(pq::dsp::kSignalTapChannels * kFrames * 8);
    for (size_t i = 0; i < in.size(); ++i) in[i] = std::sin(0.01f * static_cast<float>(i));
    for (uint32_t lanes : {1u, 8u}) {
      const float* ins[pq::dsp::kSignalTapChannels];
      for (uint32_t ch = 0; ch < pq::dsp::kSignalTapChannels; ++ch) ins[ch] = in.data() + ch * kFrames * 8;
      const pq::dsp::KernelFn fn = pq::dsp::findKernel(Atom::SignalTap, lanes, 0);
      const pq::dsp::KernelArgs a{ins, nullptr, nullptr, &ring, kFrames, pq::dsp::kSignalTapChannels, 0, 0};
      c.measure([&] { fn(a); }, kFrames, lanes == 1 ? "ns/sample" : "ns/frame(8 voices)", lanes == 1 ? "L1" : "L8");
    }
  });
  // MX.7a: trace_tap with a reader, n channels in one write (4: signal_tap's count, for comparison; 28: a Math face's
  // 26 variables + Out + the clock). Unwatched it is the relaxed load of "atom/trace_tap" above (a null tap).
  runner.add("atom/trace_tap (watched)", [](pq::bench::Context& c) {
    constexpr uint32_t kMax = 28;
    pq::AlignedBuffer<float> in(kMax * kFrames * 8);
    for (size_t i = 0; i < in.size(); ++i) in[i] = std::sin(0.01f * static_cast<float>(i));
    for (uint32_t n : {4u, kMax}) {
      pq::TapRing ring(n, 8192, 1024);
      ring.addReader();
      for (uint32_t lanes : {1u, 8u}) {
        const float* ins[kMax];
        for (uint32_t ch = 0; ch < n; ++ch) ins[ch] = in.data() + ch * kFrames * 8;
        const pq::dsp::KernelFn fn = pq::dsp::findKernel(Atom::TraceTap, lanes, 0);
        const pq::dsp::KernelArgs a{ins, nullptr, nullptr, &ring, kFrames, static_cast<uint16_t>(n), 0, 0};
        const std::string label = std::string(lanes == 1 ? "L1" : "L8") + " n=" + std::to_string(n);
        c.measure([&] { fn(a); }, kFrames, lanes == 1 ? "ns/sample" : "ns/frame(8 voices)", label.c_str());
      }
    }
  });
  addResampleBenches(runner);
  addWarpBenches(runner);
  addFrameTableBenches(runner);
  addOversampleBenches(runner);
  addWaveLiveBenches(runner);
  addCurveBenches(runner);
  addSvfBenches(runner);
  addNoiseBenches(runner);
  addArpBenches(runner);
  addDrumBenches(runner);
  addScopeBenches(runner);
  addPluginBenches(runner);
  addConvolveBenches(runner);
  addImagerBenches(runner);
  addTransientBenches(runner);
  addCrossoverBenches(runner);
  addVisualizerBenches(runner);
  const int code = runner.main(static_cast<int>(args.size()), args.data());
  printOversampleTable();
  if (code != 0 || rows.empty()) return code;

  std::printf("\n| Atom | L1 ns/sample | L8 ns/frame | L8 ns/voice-sample |\n|---|---|---|---|\n");
  for (const TableRow& r : rows) std::printf("| %s | %.3f | %.3f | %.3f |\n", r.name.c_str(), r.l1, r.l8, r.l8 / 8.0);
  return 0;
}
