// EQ.1: the `svf` atom (pq/dsp/svf_design.h, kernels_svf.cpp) through findKernel as the interpreter and the JIT call it
// (both call the kernel), 64-frame blocks, white-noise input:
//   svf/<mode> s<N>              param-rate cutoff / q / gain (settled: no design in the timed calls), matched prewarp,
//                                N = 1, 8, 64 stages (64: the double cascade); rows L1 (ns/sample, a global filter) and
//                                L8 (ns/frame of 8 voices, one AVX2 vector per section and frame)
//   svf/lowpass s1 bilinear      the same with the bilinear prewarp (identical per-sample cost: only designs differ)
//   svf/<mode> s<N> audio cutoff the cutoff at audio rate, a curved sweep (an exponential per call: no two frames on a
//                                line, so every frame designs): matched / bilinear, 1 and 8 stages: a modulated filter
//                                (CX.2: allpass s32 — a phaser — and bandpass s4: a uniform cascade, one section a design)
//   svf/<mode> s<N> ramp         EQ.1b: a knob drag's param ramp (the cutoff a triangle 1 → 2 kHz → 1 kHz, linear,
//                                960 frames = 20 ms each way, continuing across calls; 8 lanes: the same ramp in every
//                                lane, as a poly synth's filter knob): matched, 1 and 8 stages
#include <cmath>
#include <random>
#include <string>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/dsp/atoms.h"
#include "pq/dsp/svf_design.h"
#include "pq_bench.h"

namespace {

constexpr uint32_t kFrames = 64;
using pq::dsp::Atom;
constexpr const char* kModeNames[] = {"lowpass", "highpass", "bandpass", "notch", "bell", "lowshelf", "highshelf", "allpass"};

enum class Drive { Param, Audio, Ramp };

// voices: how many lanes of the group hold a voice (AQ.27; KernelArgs::laneMask).
void benchSvf(pq::bench::Runner& runner, uint32_t mode, uint32_t stages, uint32_t prewarp, Drive drive, uint32_t voices = 8) {
  const bool audioCutoff = drive != Drive::Param;
  std::string name = std::string("svf/") + kModeNames[mode] + " s" + std::to_string(stages);
  if (prewarp) name += " bilinear";
  if (drive == Drive::Audio) name += prewarp ? " audio cutoff" : " matched audio cutoff";
  if (drive == Drive::Ramp) name += " ramp";
  if (voices < 8) name += " " + std::to_string(voices) + (voices == 1 ? " voice" : " voices");
  runner.add(name, [=](pq::bench::Context& ctx) {
    constexpr uint32_t kRampFrames = 960, kCycle = 2 * kRampFrames;  // 20 ms up, 20 ms down
    pq::AlignedBuffer<float> state(sizeof(pq::dsp::SvfState) / sizeof(float));
    pq::AlignedBuffer<float> in[7], out(kFrames * 8), ramp(kCycle * 8);
    for (auto& b : in) b = pq::AlignedBuffer<float>(kFrames * 8);
    std::mt19937 rng(1);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    for (uint32_t i = 0; i < kFrames * 8; ++i) in[0][i] = u(rng);
    for (uint32_t lanes : {1u, 8u}) {
      if (lanes == 1 && voices < 8) continue;
      for (uint32_t l = 0; l < 8; ++l) {
        in[1][l] = 1000.0f;
        in[2][l] = 0.9f;
        in[3][l] = 2.0f;  // +6 dB (bell, shelves)
        in[4][l] = static_cast<float>(mode);
        in[5][l] = static_cast<float>(stages);
        in[6][l] = static_cast<float>(prewarp);
      }
      if (drive == Drive::Audio)  // a curved sweep per lane, a different cutoff every frame
        for (uint32_t t = 0; t < kFrames; ++t)
          for (uint32_t l = 0; l < lanes; ++l)
            in[1][t * lanes + l] = (500.0f + 7.0f * static_cast<float>(l)) * std::exp(0.02f * static_cast<float>(t));
      if (drive == Drive::Ramp)  // the param ramp's arithmetic (target − inc·rem), the same in every lane
        for (uint32_t t = 0; t < kCycle; ++t) {
          const bool up = t < kRampFrames;
          const float target = up ? 2000.0f : 1000.0f, inc = (up ? 1000.0f : -1000.0f) / kRampFrames;
          const float rem = static_cast<float>(kRampFrames - 1 - t % kRampFrames);
          for (uint32_t l = 0; l < lanes; ++l) ramp[t * lanes + l] = target - inc * rem;
        }
      pq::dsp::StateInit init;
      init.lanes = lanes;
      pq::dsp::initState(Atom::Svf, state.data(), init);
      const float* ins[7];
      for (uint32_t i = 0; i < 7; ++i) ins[i] = in[i].data();
      float* outs[1] = {out.data()};
      const uint32_t mask = audioCutoff ? 0x7Cu : 0x7Eu;  // x a block; cutoff a block or a pattern
      const pq::dsp::KernelFn fn = pq::dsp::findKernel(Atom::Svf, lanes, mask);
      pq::dsp::KernelArgs args{ins, outs, state.data(), nullptr, kFrames, 7, 1, mask};
      args.laneMask = (1u << voices) - 1u;
      uint32_t pos = 0;  // Ramp: the frame of the cycle the next call starts at
      auto call = [&] {
        if (drive == Drive::Ramp) {
          ins[1] = ramp.data() + static_cast<size_t>(pos) * lanes;
          pos = (pos + kFrames) % kCycle;
        }
        fn(args);
      };
      call();  // the first design is outside the timed calls (param rate: settled from here on)
      ctx.measure([&] {
        call();
        pq::bench::doNotOptimize(out[0]);
      }, kFrames, lanes == 1 ? "ns/sample" : "ns/frame(8 voices)", lanes == 1 ? "L1" : "L8");
    }
  });
}

// SW.2 (SW-B-04): a 4-band stereo EQ's passes (lowshelf, 2 bells, highshelf; one section each, param rate, each
// band's L / R as neighbouring calls, the bands in series): the 8 kernel calls, against dsp::svfChain on the same calls.
void benchEqChain(pq::bench::Runner& runner) {
  runner.add("svf/eq 4 bands stereo", [=](pq::bench::Context& ctx) {
    constexpr uint32_t kSecs = 8;
    const uint32_t modes[4] = {5, 4, 4, 6};
    const float hz[4] = {100.0f, 400.0f, 2500.0f, 8000.0f};
    pq::AlignedBuffer<float> x[2], buf[kSecs], pat[kSecs][6];
    std::vector<pq::AlignedBuffer<float>> states;
    std::mt19937 rng(1);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    for (auto& b : x) {
      b = pq::AlignedBuffer<float>(kFrames);
      for (uint32_t i = 0; i < kFrames; ++i) b[i] = u(rng);
    }
    const uint32_t mask = 0x7Eu;
    const pq::dsp::KernelFn fn = pq::dsp::findKernel(Atom::Svf, 1, mask);
    const float* ins[kSecs][7];
    float* outs[kSecs][1];
    std::vector<pq::dsp::KernelArgs> args;
    for (uint32_t s = 0; s < kSecs; ++s) {
      const uint32_t band = s / 2, ch = s % 2;
      states.emplace_back(sizeof(pq::dsp::SvfState) / sizeof(float));
      pq::dsp::StateInit init;
      init.lanes = 1;
      init.svfSections = 1;
      pq::dsp::initState(Atom::Svf, states.back().data(), init);
      buf[s] = pq::AlignedBuffer<float>(kFrames);
      const float v[6] = {hz[band], 0.9f, 2.0f, static_cast<float>(modes[band]), 1.0f, 0.0f};
      for (uint32_t i = 0; i < 6; ++i) {
        pat[s][i] = pq::AlignedBuffer<float>(8);
        for (uint32_t l = 0; l < 8; ++l) pat[s][i][l] = v[i];
        ins[s][i + 1] = pat[s][i].data();
      }
      ins[s][0] = band == 0 ? x[ch].data() : buf[s - 2].data();
      outs[s][0] = buf[s].data();
    }
    for (uint32_t s = 0; s < kSecs; ++s) args.push_back({ins[s], outs[s], states[s].data(), nullptr, kFrames, 7, 1, mask});
    const pq::dsp::KernelArgs* list[kSecs];
    for (uint32_t s = 0; s < kSecs; ++s) list[s] = &args[s];
    for (const pq::dsp::KernelArgs& a : args) fn(a);  // designs outside the timed calls
    ctx.measure([&] {
      for (const pq::dsp::KernelArgs& a : args) fn(a);
      pq::bench::doNotOptimize(buf[7][0]);
    }, kFrames, "ns/frame", "8 kernel calls");
    ctx.measure([&] {
      pq::dsp::svfChain(list, kSecs, 0);
      pq::bench::doNotOptimize(buf[7][0]);
    }, kFrames, "ns/frame", "svfChain");
  });
}

}  // namespace

void addSvfBenches(pq::bench::Runner& runner) {
  for (uint32_t mode = 0; mode < pq::dsp::kSvfModeCount; ++mode)
    for (uint32_t stages : {1u, 8u, 64u}) {
      if ((mode == 3 || mode == 4) && stages > 1) continue;  // notch, bell: always one section
      benchSvf(runner, mode, stages, 0, Drive::Param);
    }
  benchSvf(runner, 0, 1, 1, Drive::Param);
  // SW.J4: the 1-lane wavefront's threshold and a user project's 29-stage allpass
  for (uint32_t stages : {2u, 3u, 4u, 5u, 6u}) benchSvf(runner, 0, stages, 0, Drive::Param);
  benchSvf(runner, 7, 29, 0, Drive::Param);
  for (uint32_t prewarp : {0u, 1u}) {
    benchSvf(runner, 0, 1, prewarp, Drive::Audio);
    benchSvf(runner, 0, 8, prewarp, Drive::Audio);
    benchSvf(runner, 4, 1, prewarp, Drive::Audio);
    benchSvf(runner, 5, 1, prewarp, Drive::Audio);
    benchSvf(runner, 7, 32, prewarp, Drive::Audio);  // CX.2: a phaser (uniform cascade: one section designed per frame)
    benchSvf(runner, 2, 4, prewarp, Drive::Audio);
  }
  for (uint32_t voices : {1u, 2u, 3u, 4u, 5u, 6u}) {
    benchSvf(runner, 0, 1, 0, Drive::Audio, voices);
    benchSvf(runner, 0, 2, 0, Drive::Audio, voices);
    benchSvf(runner, 0, 8, 0, Drive::Audio, voices);
    benchSvf(runner, 4, 1, 0, Drive::Audio, voices);
    benchSvf(runner, 7, 32, 0, Drive::Audio, voices);
  }
  benchSvf(runner, 0, 2, 0, Drive::Audio);
  for (uint32_t mode : {0u, 4u, 5u}) benchSvf(runner, mode, 1, 0, Drive::Ramp);
  benchSvf(runner, 0, 8, 0, Drive::Ramp);
  benchSvf(runner, 5, 8, 0, Drive::Ramp);
  benchEqChain(runner);
}
