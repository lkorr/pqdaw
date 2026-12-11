// CV.1: the `convolve` atom (pq/dsp/convolve.h) and the FFT it runs on.
//   convolve/fft pq <n> / fft signalsmith <n>   one forward real FFT of n samples, split re / im output: pq/dsp/fft.h's
//                                                RealFft against signalsmith-linear's RealFFT<float> (the one picked)
#include <cmath>
#include <random>
#include <string>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/core/epoch_reclaimer.h"
#include "pq/dsp/atom_state.h"
#include "pq/dsp/atoms.h"
#include "pq/dsp/convolve.h"
#include "pq/dsp/fft.h"
#include "pq/dsp/sample_slot.h"
#include "pq_bench.h"

#include <pffft/pffft.h>
#include <signalsmith-linear/fft.h>

namespace {

void benchFft(pq::bench::Runner& runner, uint32_t n) {
  runner.add("convolve/fft pq " + std::to_string(n), [=](pq::bench::Context& ctx) {
    pq::dsp::RealFft fft(n);
    pq::AlignedBuffer<float> x(n), re(n / 2 + 1), im(n / 2 + 1);
    std::mt19937 rng(1);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    for (uint32_t i = 0; i < n; ++i) x[i] = u(rng);
    ctx.measure([&] {
      fft.forward(x.data(), re.data(), im.data());
      pq::bench::doNotOptimize(re[1]);
    }, 1, "ns/fft");
  });
  runner.add("convolve/fft signalsmith " + std::to_string(n), [=](pq::bench::Context& ctx) {
    signalsmith::linear::RealFFT<float> fft(n);
    pq::AlignedBuffer<float> x(n), re(n / 2 + 1), im(n / 2 + 1);
    std::mt19937 rng(1);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    for (uint32_t i = 0; i < n; ++i) x[i] = u(rng);
    ctx.measure([&] {
      fft.fft(x.data(), re.data(), im.data());
      pq::bench::doNotOptimize(re[1]);
    }, 1, "ns/fft");
  });
  runner.add("convolve/fft pffft " + std::to_string(n), [=](pq::bench::Context& ctx) {
    PFFFT_Setup* setup = pffft_new_setup(static_cast<int>(n), PFFFT_REAL);
    pq::AlignedBuffer<float> x(n), y(n), work(n);
    std::mt19937 rng(1);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    for (uint32_t i = 0; i < n; ++i) x[i] = u(rng);
    ctx.measure([&] {
      pffft_transform(setup, x.data(), y.data(), work.data(), PFFFT_FORWARD);
      pq::bench::doNotOptimize(y[1]);
    }, 1, "ns/fft");
    pffft_destroy_setup(setup);
  });
  // The spectral multiply-add of one partition (pffft_zconvolve_accumulate on n floats), out of cache as in an IR of
  // many partitions: the cost model's other unit (convolve.cpp).
  runner.add("convolve/mac pffft " + std::to_string(n), [=](pq::bench::Context& ctx) {
    PFFFT_Setup* setup = pffft_new_setup(static_cast<int>(n), PFFFT_REAL);
    constexpr uint32_t kParts = 64;
    pq::AlignedBuffer<float> x(static_cast<size_t>(n) * kParts), h(static_cast<size_t>(n) * kParts), y(n);
    for (size_t i = 0; i < x.size(); ++i) x[i] = 0.001f * static_cast<float>(i % 97), h[i] = 0.002f * static_cast<float>(i % 89);
    uint32_t k = 0;
    ctx.measure([&] {
      pffft_zconvolve_accumulate(setup, x.data() + static_cast<size_t>(k) * n, h.data() + static_cast<size_t>(k) * n, y.data(), 1.0f);
      k = (k + 1) % kParts;
      pq::bench::doNotOptimize(y[1]);
    }, 1, "ns/mac");
    pffft_destroy_setup(setup);
  });
}

void benchConvolve(pq::bench::Runner& runner, double seconds, uint32_t maxPartition, bool spread = true) {
  std::string name = "convolve/" + std::to_string(static_cast<int>(seconds)) + " s stereo";
  if (maxPartition != pq::dsp::kConvMaxPartition) name += " max " + std::to_string(maxPartition);
  if (!spread) name += " unspread";
  runner.add(name, [=](pq::bench::Context& ctx) {
    constexpr uint32_t kBlock = 128;
    const auto frames = static_cast<uint32_t>(seconds * 48000.0);
    pq::dsp::ConvIr ir;
    ir.channels = 2;
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    for (auto& c : ir.ch) {
      c.resize(frames);
      for (uint32_t i = 0; i < frames; ++i) c[i] = u(rng) * std::exp(-6.9f * static_cast<float>(i) / static_cast<float>(frames));
    }
    pq::dsp::normaliseIr(ir);
    pq::EpochReclaimer reclaimer(1);
    pq::dsp::SampleSlot slot;
    slot.setConvolver(pq::dsp::ConvEngine::build(ir, maxPartition, spread), reclaimer);
    pq::dsp::ConvolveState st{};
    constexpr uint32_t kCycle = 1 << 16;  // a noise loop the blocks walk through
    pq::AlignedBuffer<float> xl(kCycle + kBlock), xr(kCycle + kBlock), yl(kBlock), yr(kBlock);
    for (uint32_t i = 0; i < kCycle + kBlock; ++i) xl[i] = u(rng), xr[i] = u(rng);
    const pq::dsp::KernelFn fn = pq::dsp::findKernel(pq::dsp::Atom::Convolve, 1, 0b100);  // (BR.AA: pos a Spl value)
    alignas(32) const float pos0[8] = {};
    const float* ins[3] = {xl.data(), xr.data(), pos0};
    float* outs[2] = {yl.data(), yr.data()};
    pq::dsp::KernelArgs args{ins, outs, &st, &slot, kBlock, 3, 2, 0};
    uint32_t pos = 0;
    // Prime past the IR's length, so every partition works on real data.
    for (uint32_t i = 0; i < frames / kBlock + 64; ++i) fn(args);
    auto block = [&] {
      ins[0] = xl.data() + pos;
      ins[1] = xr.data() + pos;
      pos = (pos + kBlock) % kCycle;
      fn(args);
      pq::bench::doNotOptimize(yl[0]);
    };
    // The mean (what the CPU load is): whole periods of the largest partition per round, per block.
    const uint32_t period = std::max<uint32_t>(16384 / kBlock, 64);
    ctx.measure([&] {
      for (uint32_t i = 0; i < period; ++i) block();
    }, period, "ns/block(128 stereo)", "[mean]");
    ctx.measureBlocks(block, 1, "ns/block(128 stereo)");
  });
}

}  // namespace

void addConvolveBenches(pq::bench::Runner& runner) {
  for (uint32_t n : {128u, 512u, 2048u, 8192u, 32768u}) benchFft(runner, n);
  for (double s : {1.0, 3.0, 8.0}) benchConvolve(runner, s, pq::dsp::kConvMaxPartition);
  for (uint32_t p : {1024u, 4096u, 16384u}) benchConvolve(runner, 8.0, p);
  benchConvolve(runner, 8.0, pq::dsp::kConvMaxPartition, false);
}
