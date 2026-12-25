// SI.1: the Stereo Imager's audio-thread cost (128-frame stereo blocks at 48 kHz) and its off-thread design.
//   imager/eq <mode> [flat]       the `convolve` atom on the designed family (pq/dsp/imager.h: 2047 taps; Minimum
//                                 flat: the one-tap identity, a copy) at Scale 100 % (one entry)
//   imager/eq <mode> scale 90%    BR.AA: the same between two entries (the blend: two multiply-adds per partition)
//   imager/eq linear scale lfo    BR.AA: Scale swept 0 … 200 % and back over 2 s, a new position every block
//   imager/widen g=<g>            the `widen` atom (g = 0: the bit-transparent copy)
//   imager/side_band <what>       SI.7, the `side_band` atom (Mono Low / Mono High): off (the copy), the low filter
//                                 alone, both, the low one swept 60 … 960 Hz (a glide and a design every 32 frames)
//   imager/module <mode>          the module's two heavy atoms in series, the EQ then widen at g = 1 (its Swap and Pan
//                                 are three settled smoothed gains: a multiply per sample each)
//   imager/design <mode>          designImagerFamily + ConvEngine::build: what one re-prep costs the link's thread
#include <algorithm>
#include <random>
#include <string>

#include "pq_bench.h"
#include "pq/core/aligned_buffer.h"
#include "pq/core/epoch_reclaimer.h"
#include "pq/dsp/atom_state.h"
#include "pq/dsp/atoms.h"
#include "pq/dsp/convolve.h"
#include "pq/dsp/imager.h"
#include "pq/dsp/sample_slot.h"

namespace {

constexpr uint32_t kBlock = 128;
constexpr uint32_t kCycle = 1 << 16;  // a noise loop the blocks walk through

pq::dsp::ImagerCurve benchCurve(bool flat) {
  pq::dsp::ImagerCurve c;
  if (!flat) c.nodes = {{150.0, 0.0}, {350.0, -0.35}, {900.0, 0.4}, {2400.0, -0.45}, {6000.0, 0.5}, {14000.0, -0.3}};
  return c;
}

struct Noise {
  pq::AlignedBuffer<float> l{kCycle + kBlock}, r{kCycle + kBlock};
  Noise() {
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    for (uint32_t i = 0; i < kCycle + kBlock; ++i) l[i] = u(rng), r[i] = u(rng);
  }
};

// eq: the convolve atom; widen ≥ 0: the widen atom after it (or alone when !eq).
// scale: the EQ's Scale (lfo: swept 0 … 2 and back, a triangle over 2 s at 128-frame blocks).
void benchChain(pq::bench::Runner& runner, std::string name, bool eq, pq::dsp::ImagerMode mode, bool flat, bool widen, float g,
                double scale = 1.0, bool lfo = false) {
  runner.add(std::move(name), [=](pq::bench::Context& ctx) {
    Noise x;
    pq::EpochReclaimer reclaimer(1);
    pq::dsp::SampleSlot slot;
    slot.setConvolver(pq::dsp::ConvEngine::build(pq::dsp::designImagerFamily(benchCurve(flat), mode, 48000.0).family), reclaimer);
    pq::dsp::ConvolveState cst{};
    pq::dsp::StateInit init;
    pq::AlignedBuffer<float> wst(pq::dsp::stateBytes(pq::dsp::Atom::Widen, init) / sizeof(float));
    pq::dsp::initState(pq::dsp::Atom::Widen, wst.data(), init);
    pq::AlignedBuffer<float> el(kBlock), er(kBlock), yl(kBlock), yr(kBlock), gs(kBlock);
    for (uint32_t i = 0; i < kBlock; ++i) gs[i] = g;
    const pq::dsp::KernelFn conv = pq::dsp::findKernel(pq::dsp::Atom::Convolve, 1, 0b100);  // (pos a Spl value)
    alignas(32) float posv[8];
    std::fill(posv, posv + 8, pq::dsp::imagerFamilyPos(scale, mode));
    uint32_t blockNo = 0;
    const pq::dsp::KernelFn wide = pq::dsp::findKernel(pq::dsp::Atom::Widen, 1, 0);
    uint32_t pos = 0;
    auto block = [&] {
      const float* in[2] = {x.l.data() + pos, x.r.data() + pos};
      pos = (pos + kBlock) % kCycle;
      if (eq) {
        if (lfo) {
          constexpr uint32_t kHalf = 375;  // blocks per second
          const uint32_t t = blockNo++ % (2 * kHalf);
          std::fill(posv, posv + 8, pq::dsp::imagerFamilyPos(2.0 * (t < kHalf ? t : 2 * kHalf - t) / kHalf, mode));
        }
        float* out[2] = {el.data(), er.data()};
        const float* cin[3] = {in[0], in[1], posv};
        conv(pq::dsp::KernelArgs{cin, out, &cst, &slot, kBlock, 3, 2, 0});
        in[0] = el.data();
        in[1] = er.data();
      }
      if (widen) {
        const float* win[3] = {in[0], in[1], gs.data()};
        float* out[2] = {yl.data(), yr.data()};
        wide(pq::dsp::KernelArgs{win, out, wst.data(), nullptr, kBlock, 3, 2, 0});
      }
      pq::bench::doNotOptimize(widen ? yl[0] : el[0]);
    };
    for (uint32_t i = 0; i < 256; ++i) block();  // past the FIR's length and the lines' fill
    constexpr uint32_t kPeriod = 64;  // whole periods of the engine's largest partition here (1024 frames)
    ctx.measure([&] {
      for (uint32_t i = 0; i < kPeriod; ++i) block();
    }, kPeriod, "ns/block(128 stereo)", "[mean]");
    ctx.measureBlocks(block, 1, "ns/block(128 stereo)");
  });
}

// SI.7: the side_band atom at rest (lo, hi Spl) or with lo a ramp block (sweep: a triangle of 4 octaves over 1 s).
void benchSideBand(pq::bench::Runner& runner, const char* name, float lo, float hi, bool sweep) {
  runner.add(name, [=](pq::bench::Context& ctx) {
    using pq::dsp::Atom;
    Noise x;
    pq::dsp::StateInit init;
    pq::AlignedBuffer<float> st(pq::dsp::stateBytes(Atom::SideBand, init) / sizeof(float));
    pq::dsp::initState(Atom::SideBand, st.data(), init);
    pq::AlignedBuffer<float> los(kBlock), his(kBlock), yl(kBlock), yr(kBlock);
    std::fill(los.data(), los.data() + kBlock, lo);
    std::fill(his.data(), his.data() + kBlock, hi);
    const uint32_t spl = sweep ? 0b1000u : 0b1100u;
    const pq::dsp::KernelFn fn = pq::dsp::findKernel(Atom::SideBand, 1, spl);
    uint32_t pos = 0, t = 0;
    auto block = [&] {
      if (sweep)
        for (uint32_t i = 0; i < kBlock; ++i, t = (t + 1) % 48000)
          los[i] = lo * (1.0f + 15.0f * static_cast<float>(t < 24000 ? t : 48000 - t) / 24000.0f);
      const float* in[4] = {x.l.data() + pos, x.r.data() + pos, los.data(), his.data()};
      float* out[2] = {yl.data(), yr.data()};
      pos = (pos + kBlock) % kCycle;
      fn(pq::dsp::KernelArgs{in, out, st.data(), nullptr, kBlock, 4, 2, spl});
      pq::bench::doNotOptimize(yl[0]);
    };
    for (uint32_t i = 0; i < 64; ++i) block();
    constexpr uint32_t kPeriod = 64;
    ctx.measure([&] {
      for (uint32_t i = 0; i < kPeriod; ++i) block();
    }, kPeriod, "ns/block(128 stereo)", "[mean]");
  });
}

void benchDesign(pq::bench::Runner& runner, const char* name, pq::dsp::ImagerMode mode) {
  runner.add(name, [=](pq::bench::Context& ctx) {
    const pq::dsp::ImagerCurve c = benchCurve(false);
    ctx.measure([&] {
      const pq::dsp::ImagerFamily d = pq::dsp::designImagerFamily(c, mode, 48000.0);
      auto e = pq::dsp::ConvEngine::build(d.family);
      pq::bench::doNotOptimize(e->tailFrames());
    }, 1, "ns/design + engine build");
  });
}

}  // namespace

void addImagerBenches(pq::bench::Runner& runner) {
  using pq::dsp::ImagerMode;
  benchChain(runner, "imager/eq linear", true, ImagerMode::Linear, false, false, 0.0f);
  benchChain(runner, "imager/eq minimum", true, ImagerMode::Minimum, false, false, 0.0f);
  benchChain(runner, "imager/eq linear scale 90%", true, ImagerMode::Linear, false, false, 0.0f, 0.9);
  benchChain(runner, "imager/eq minimum scale 90%", true, ImagerMode::Minimum, false, false, 0.0f, 0.9);
  benchChain(runner, "imager/eq linear scale lfo", true, ImagerMode::Linear, false, false, 0.0f, 1.0, true);
  benchChain(runner, "imager/eq linear flat", true, ImagerMode::Linear, true, false, 0.0f);
  benchChain(runner, "imager/eq minimum flat", true, ImagerMode::Minimum, true, false, 0.0f);
  benchChain(runner, "imager/widen g=1", false, ImagerMode::Minimum, true, true, 1.0f);
  benchChain(runner, "imager/widen g=0", false, ImagerMode::Minimum, true, true, 0.0f);
  benchSideBand(runner, "imager/side_band off", 20.0f, 20000.0f, false);
  benchSideBand(runner, "imager/side_band low", 120.0f, 20000.0f, false);
  benchSideBand(runner, "imager/side_band low + high", 120.0f, 12000.0f, false);
  benchSideBand(runner, "imager/side_band low swept", 60.0f, 20000.0f, true);
  benchChain(runner, "imager/module linear", true, ImagerMode::Linear, false, true, 1.0f);
  benchChain(runner, "imager/module minimum", true, ImagerMode::Minimum, false, true, 1.0f);
  benchDesign(runner, "imager/design linear", ImagerMode::Linear);
  benchDesign(runner, "imager/design minimum", ImagerMode::Minimum);
}
