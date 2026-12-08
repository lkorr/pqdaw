// TD.1: the `transient` atom's audio-thread cost (128-frame stereo blocks at 48 kHz; pq/dsp/transient.h).
//   transient_detector/stereo         noise with a hit every 250 ms (the detector's recursion, its bang logic)
//   transient_detector/stereo silent  a silent input before the host flushes it (the same per-sample work)
#include <random>
#include <string>

#include "pq_bench.h"
#include "pq/core/aligned_buffer.h"
#include "pq/dsp/atom_state.h"
#include "pq/dsp/atoms.h"
#include "pq/dsp/transient.h"

namespace {

constexpr uint32_t kBlock = 128;
constexpr uint32_t kCycle = 1 << 16;

void benchTransient(pq::bench::Runner& runner, std::string name, bool silent) {
  runner.add(std::move(name), [=](pq::bench::Context& ctx) {
    pq::AlignedBuffer<float> l(kCycle + kBlock), r(kCycle + kBlock);
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    for (uint32_t i = 0; i < kCycle + kBlock; ++i) {
      const float hit = (i % 12000) < 480 ? 0.8f : 0.05f;  // a 10 ms burst every 250 ms over a low bed
      l[i] = silent ? 0.0f : hit * u(rng);
      r[i] = silent ? 0.0f : hit * u(rng);
    }
    pq::dsp::StateInit init;
    pq::AlignedBuffer<float> st(pq::dsp::stateBytes(pq::dsp::Atom::Transient, init) / sizeof(float));
    pq::dsp::initState(pq::dsp::Atom::Transient, st.data(), init);
    const uint32_t spl = pq::dsp::kernelInfo(pq::dsp::Atom::Transient).splRequired;
    const pq::dsp::KernelFn fn = pq::dsp::findKernel(pq::dsp::Atom::Transient, 1, spl);
    const float thr = static_cast<float>(pq::dsp::kTransientThreshold), rt = 0.03f * 48000.0f,
                fc = static_cast<float>(pq::dsp::kTransientFocusHz);
    pq::AlignedBuffer<float> amount(kBlock), bang(kBlock);
    uint32_t pos = 0;
    auto block = [&] {
      const float* in[5] = {l.data() + pos, r.data() + pos, &thr, &rt, &fc};
      float* out[2] = {amount.data(), bang.data()};
      pos = (pos + kBlock) % kCycle;
      fn(pq::dsp::KernelArgs{in, out, st.data(), nullptr, kBlock, 5, 2, spl});
      pq::bench::doNotOptimize(amount[0]);
    };
    for (uint32_t i = 0; i < 64; ++i) block();
    constexpr uint32_t kPeriod = 64;
    ctx.measure([&] {
      for (uint32_t i = 0; i < kPeriod; ++i) block();
    }, kPeriod, "ns/block(128 stereo)", "[mean]");
    ctx.measureBlocks(block, 1, "ns/block(128 stereo)");
  });
}

}  // namespace

void addTransientBenches(pq::bench::Runner& runner) {
  benchTransient(runner, "transient_detector/stereo", false);
  benchTransient(runner, "transient_detector/stereo silent", true);
}
