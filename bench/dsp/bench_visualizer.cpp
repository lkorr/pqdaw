// VS.1: what one source of the Visualizer costs (pq/dsp/source_analyzer.h, pq/dsp/print_store.h), ns per column of 512
// frames (93.75 a second at 48 kHz: 1 µs per column is 0.0094 % of a core).
#include <cmath>
#include <vector>

#include "pq/core/denormal_guard.h"
#include "pq/dsp/fft.h"
#include "pq/dsp/print_store.h"
#include "pq/dsp/source_analyzer.h"
#include "pq_bench.h"

void addVisualizerBenches(pq::bench::Runner& runner) {
  using namespace pq::dsp;
  runner.add("visualizer/analyse", [](pq::bench::Context& ctx) {
    pq::DenormalGuard dg;
    constexpr size_t kLen = 1 << 17;
    std::vector<float> l(kLen), r(kLen);
    uint64_t s = 0x9E3779B97F4A7C15ull;
    for (size_t i = 0; i < kLen; ++i) {  // a chord with harmonics over noise
      double v = 0.0;
      for (const double f : {110.0, 164.8, 220.0, 277.2, 1318.5, 3520.0}) v += 0.1 * std::sin(6.283185307179586 * f * static_cast<double>(i) / 48000.0);
      s ^= s << 13, s ^= s >> 7, s ^= s << 17;
      const double n = 0.02 * (static_cast<double>(s >> 40) / 8388608.0 - 1.0);
      l[i] = static_cast<float>(v + n);
      r[i] = static_cast<float>(0.5 * v - n);
    }
    for (const double sr : {48000.0, 96000.0, 192000.0}) {
      SourceKernel k(sr);
      SourceAnalyzer a(k);
      size_t at = 0;
      const uint32_t hop = k.hopFrames();
      float x = 0.0f;
      ctx.measure([&] {
        a.push(l.data() + at, r.data() + at, hop, [&](const SourceColumn& c) { x += c.power[100]; });
        at = (at + hop) % kLen;
      }, 1, "ns/column", sr == 48000.0 ? "48k" : sr == 96000.0 ? "96k" : "192k");
      pq::bench::doNotOptimize(x);
    }
    SourceKernel k(48000.0);
    SourceAnalyzer a(k);
    uint64_t n = 0;
    std::vector<float> zero(512);
    ctx.measure([&] { a.push(zero.data(), zero.data(), 512, [&](const SourceColumn&) { ++n; }); }, 1, "ns/column", "zeros");
    ctx.measure([&] { a.pushSilence(512, [&](const SourceColumn&) { ++n; }); }, 1, "ns/column", "silence");
    pq::bench::doNotOptimize(n);
    for (const uint32_t size : {2048u, 768u}) {
      ComplexFft f(size);
      pq::AlignedBuffer<float> in(2 * size), re(size), im(size);
      for (uint32_t i = 0; i < size; ++i) in[2 * i] = l[i], in[2 * i + 1] = r[i];
      ctx.measure([&] { f.forward(in.data(), re.data(), im.data()); }, 1, "ns/fft", size == 2048 ? "fft 2048" : "fft 768");
    }
  });
  runner.add("visualizer/print", [](pq::bench::Context& ctx) {
    pq::DenormalGuard dg;
    constexpr double kCol = static_cast<double>(PrintStore::kColumnTicks);
    SourceColumn sound;
    for (uint32_t r = 0; r < SourceColumn::kRows; ++r) {
      sound.power[r] = std::pow(10.0f, -1.0f - 0.017f * static_cast<float>(r));
      sound.side[r] = sound.power[r] * 0.3f;
    }
    sound.silent = false;
    const SourceColumn silent;
    // One source, looping over 32 beats at 120 BPM (1.024 grid columns per analysed one).
    for (const bool loud : {true, false}) {
      PrintStore s;
      double t = 0.0;
      ctx.measure([&] {
        s.write(0, t, t + 1.024 * kCol, 1, loud ? sound : silent);
        t += 1.024 * kCol;
        if (t > 1536.0 * kCol) t = 0.0;
      }, 1, "ns/column", loud ? "write" : "write silence");
    }
    // 16 sources, 8 bars of 4/4 (1536 columns), every cell sounding.
    PrintStore s;
    for (uint32_t i = 0; i < 16; ++i) s.write(i, 0.0, 1536.0 * kCol, 1, sound);
    auto query = [&](const char* name, std::span<const PrintStore::Region> g) {
      double x = 0.0;
      ctx.measure([&] {
        const auto v = s.view();
        for (uint32_t i = 0; i < 16; ++i) x += v.energy(i, g);
      }, 1, "ns/16 sources", name);
      pq::bench::doNotOptimize(x);
    };
    using Region = PrintStore::Region;
    const pq::Ticks end = 1536 * PrintStore::kColumnTicks;
    const Region box{1000, end - 1000}, panned{1000, end - 1000, 20.0f, 20000.0f, -0.2f, 0.5f};
    query("query 8 bars", {&box, 1});
    query("query 8 bars, a pan range", {&panned, 1});
    std::vector<Region> loop;  // a drawn loop: 384 slices of 4 columns over 8 bars, each 200 … 4000 Hz
    for (int i = 0; i < 384; ++i) loop.push_back({end * i / 384, end * (i + 1) / 384, 200.0f + 0.5f * static_cast<float>(i), 4000.0f});
    query("query a loop over 8 bars", loop);
  });
}
