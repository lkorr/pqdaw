// MB.1: the `crossover` atom's audio-thread cost (128-frame stereo blocks at 48 kHz; pq/dsp/crossover.h), noise in:
//   multiband/<N> bands <S> dB           the native tree, the frequencies held (the per-block path)
//   multiband/5 bands 24 dB moving       every frequency on a ramp (a knob drag / automation: a design per sample)
//   multiband/5 bands 24 dB as svf atoms the same filtering composed of `svf` atoms (the atom route, measured for the
//                                        CPU decision): per channel four LR4 splits as lowpass + highpass s2 and the four
//                                        compensation allpasses s1, bilinear, param-rate cutoffs — a lower bound of the
//                                        composition (no copies, no band sums)
//   multiband/level_gain <Peak|RMS>       MC.1: one band's dynamics (the `level_gain` atom), the law's inputs held, both stages at
//                                        work, the level moving (noise under a slow swell); a Multiband Compressor of N bands is
//                                        one crossover and N of these
#include <cmath>
#include <random>
#include <string>
#include <vector>

#include "pq_bench.h"
#include "pq/core/aligned_buffer.h"
#include "pq/dsp/atom_state.h"
#include "pq/dsp/atoms.h"
#include "pq/dsp/crossover.h"

namespace {

constexpr uint32_t kBlock = 128;
constexpr uint32_t kCycle = 1 << 16;
using pq::dsp::Atom;

void benchCrossover(pq::bench::Runner& runner, uint32_t bands, float slope, bool moving) {
  std::string name = "multiband/" + std::to_string(bands) + " bands " + std::to_string(static_cast<int>(slope)) + " dB";
  if (moving) name += " moving";
  runner.add(std::move(name), [=](pq::bench::Context& ctx) {
    pq::AlignedBuffer<float> l(kCycle + kBlock), r(kCycle + kBlock);
    std::mt19937 rng(3);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    for (uint32_t i = 0; i < kCycle + kBlock; ++i) l[i] = u(rng), r[i] = u(rng);
    std::vector<pq::AlignedBuffer<float>> f;
    for (uint32_t c = 0; c < 4; ++c) {
      f.emplace_back(kCycle + kBlock);
      for (uint32_t i = 0; i < kCycle + kBlock; ++i) {
        const auto base = static_cast<float>(pq::dsp::crossoverDefaultHz(bands, c));
        f[c][i] = moving ? base * (1.0f + 0.25f * static_cast<float>(i % 960) / 960.0f) : base;  // 20 ms ramps
      }
    }
    pq::dsp::StateInit init;
    pq::AlignedBuffer<float> st(pq::dsp::stateBytes(Atom::Crossover, init) / sizeof(float));
    pq::dsp::initState(Atom::Crossover, st.data(), init);
    const uint32_t spl = pq::dsp::kernelInfo(Atom::Crossover).splRequired;
    const pq::dsp::KernelFn fn = pq::dsp::findKernel(Atom::Crossover, 1, spl);
    const float b = static_cast<float>(bands), s = slope;
    std::vector<pq::AlignedBuffer<float>> out;
    for (int k = 0; k < 10; ++k) out.emplace_back(kBlock);
    uint32_t pos = 0;
    auto block = [&] {
      const float* in[8] = {l.data() + pos, r.data() + pos, &b, &s, f[0].data() + pos, f[1].data() + pos, f[2].data() + pos, f[3].data() + pos};
      float* o[10];
      for (int k = 0; k < 10; ++k) o[k] = out[static_cast<size_t>(k)].data();
      pos = (pos + kBlock) % kCycle;
      fn(pq::dsp::KernelArgs{in, o, st.data(), nullptr, kBlock, 8, 10, spl});
      pq::bench::doNotOptimize(out[0][0]);
    };
    for (uint32_t i = 0; i < 64; ++i) block();
    constexpr uint32_t kPeriod = 64;
    ctx.measure([&] {
      for (uint32_t i = 0; i < kPeriod; ++i) block();
    }, kPeriod, "ns/block(128 stereo)", "[mean]");
  });
}

// The atom route: svf calls as the compiled composition would make them (per channel; x a block, the rest patterns).
void benchSvfComposition(pq::bench::Runner& runner) {
  runner.add("multiband/5 bands 24 dB as svf atoms", [](pq::bench::Context& ctx) {
    pq::AlignedBuffer<float> x(kBlock), y(kBlock);
    std::mt19937 rng(3);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    for (uint32_t i = 0; i < kBlock; ++i) x[i] = u(rng);
    struct Call {
      pq::AlignedBuffer<float> state, p[6];
    };
    constexpr float kHz[4] = {100.0f, 400.0f, 1500.0f, 5000.0f};
    std::vector<Call> calls;
    auto add = [&](float hz, float mode, float stages) {
      Call c;
      c.state = pq::AlignedBuffer<float>(sizeof(pq::dsp::SvfState) / sizeof(float));
      pq::dsp::StateInit init;
      pq::dsp::initState(Atom::Svf, c.state.data(), init);
      const float v[6] = {hz, 0.70710678f, 1.0f, mode, stages, 1.0f};  // cutoff, q, gain, mode, stages, bilinear
      for (int i = 0; i < 6; ++i) {
        c.p[i] = pq::AlignedBuffer<float>(8);
        for (int k = 0; k < 8; ++k) c.p[i][static_cast<size_t>(k)] = v[i];
      }
      calls.push_back(std::move(c));
    };
    for (int ch = 0; ch < 2; ++ch)
      for (const float hz : kHz) {
        add(hz, 0.0f, 2.0f);  // lowpass s2
        add(hz, 1.0f, 2.0f);  // highpass s2
        add(hz, 7.0f, 1.0f);  // allpass s1
      }
    const uint32_t mask = 0x7Eu;
    const pq::dsp::KernelFn fn = pq::dsp::findKernel(Atom::Svf, 1, mask);
    auto block = [&] {
      for (Call& c : calls) {
        const float* in[7] = {x.data(), c.p[0].data(), c.p[1].data(), c.p[2].data(), c.p[3].data(), c.p[4].data(), c.p[5].data()};
        float* o[1] = {y.data()};
        fn(pq::dsp::KernelArgs{in, o, c.state.data(), nullptr, kBlock, 7, 1, mask});
      }
      pq::bench::doNotOptimize(y[0]);
    };
    for (uint32_t i = 0; i < 64; ++i) block();
    constexpr uint32_t kPeriod = 64;
    ctx.measure([&] {
      for (uint32_t i = 0; i < kPeriod; ++i) block();
    }, kPeriod, "ns/block(128 stereo)", "[mean]");
  });
}

void benchLevelGain(pq::bench::Runner& runner, bool rms) {
  runner.add(std::string("multiband/level_gain ") + (rms ? "RMS" : "Peak"), [=](pq::bench::Context& ctx) {
    pq::AlignedBuffer<float> l(kCycle + kBlock), r(kCycle + kBlock);
    std::mt19937 rng(3);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    for (uint32_t i = 0; i < kCycle + kBlock; ++i) {
      const float swell = std::exp2(-9.0f * static_cast<float>(i % 9600) / 9600.0f);  // 0 … -54 dB, five times a second
      l[i] = u(rng) * swell, r[i] = u(rng) * swell;
    }
    // input, above, slope, below, slope, attack, release (frames), amount, knee, detector: OTT's middle band
    pq::AlignedBuffer<float> held[10];
    const float v[10] = {1.82f, -30.25f, -0.985f, -41.75f, 0.76f, 1073.0f, 13553.0f, 1.0f, 6.0f, rms ? 1.0f : 0.0f};
    for (int k = 0; k < 10; ++k) {
      held[k] = pq::AlignedBuffer<float>(8);
      for (size_t i = 0; i < 8; ++i) held[k][i] = v[k];
    }
    pq::dsp::StateInit init;
    pq::AlignedBuffer<float> st(pq::dsp::stateBytes(Atom::LevelGain, init) / sizeof(float));
    pq::dsp::initState(Atom::LevelGain, st.data(), init);
    constexpr uint32_t kSpl = 0xFFCu;
    const pq::dsp::KernelFn fn = pq::dsp::findKernel(Atom::LevelGain, 1, kSpl);
    std::vector<pq::AlignedBuffer<float>> out;
    for (int k = 0; k < 4; ++k) out.emplace_back(kBlock);
    uint32_t pos = 0;
    auto block = [&] {
      const float* in[12] = {l.data() + pos, r.data() + pos};
      for (int k = 0; k < 10; ++k) in[2 + k] = held[k].data();
      float* o[4] = {out[0].data(), out[1].data(), out[2].data(), out[3].data()};
      pos = (pos + kBlock) % kCycle;
      fn(pq::dsp::KernelArgs{in, o, st.data(), nullptr, kBlock, 12, 4, kSpl});
      pq::bench::doNotOptimize(out[0][0]);
    };
    for (uint32_t i = 0; i < 64; ++i) block();
    constexpr uint32_t kPeriod = 64;
    ctx.measure([&] {
      for (uint32_t i = 0; i < kPeriod; ++i) block();
    }, kPeriod, "ns/block(128 stereo)", "[mean]");
  });
}

}  // namespace

void addCrossoverBenches(pq::bench::Runner& runner) {
  benchCrossover(runner, 3, 24.0f, false);
  benchCrossover(runner, 5, 24.0f, false);
  benchCrossover(runner, 5, 12.0f, false);
  benchCrossover(runner, 5, 6.0f, false);
  benchCrossover(runner, 5, 24.0f, true);
  benchSvfComposition(runner);
  benchLevelGain(runner, true);
  benchLevelGain(runner, false);
}
