// OP.6 (OP.2 a): one oscilloscope frame (dsp::ScopeTracker::frame, the UI thread's work per painted scope while its
// tap moves): the newest `need` samples of a 48 kHz signal, a frame every 800 samples (60 fps), PQ Meter's default
// settings. ns per frame:
//   scope/frame tone     a bright 110 Hz tone: one detection window, its transform length stays
//   scope/frame noise    nothing pitched (noise; a chord or drums read the same): the detector runs on its whole
//                        window and again on a third of it, two padded lengths per frame. Each used to rebuild the
//                        tracker's single cached FFT (its sin / cos tables); it keeps one per length now.
//   scope/frame detect … / align tone   SW.P8: the detector alone (its window) and the shape search alone
//   spectrum/hop …       OPT F1, F2: one hop of the spectrum analyser (SpectrumAnalyzer::push of 512 samples, ns per hop, the
//                        mean of the hops with and without the long window) as the displays run it, music-like input;
//                        `smooth`: with 1/6 octave smoothing; `average`: with the long-term average; `long lows off`
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

#include "pq/dsp/scope.h"
#include "pq/dsp/spectrum.h"
#include "pq_bench.h"

namespace {
constexpr double kSr = 48000.0;
constexpr size_t kHop = 800, kLen = size_t{1} << 18;
}  // namespace

void addScopeBenches(pq::bench::Runner& runner) {
  runner.add("scope/frame", [](pq::bench::Context& ctx) {
    for (const bool noise : {false, true}) {
      std::vector<float> x(kLen);
      uint64_t s = 0x9E3779B97F4A7C15ull;
      for (size_t i = 0; i < kLen; ++i) {
        if (noise) {
          s ^= s << 13;
          s ^= s >> 7;
          s ^= s << 17;
          x[i] = 0.5f * (static_cast<float>(s >> 40) / static_cast<float>(1u << 23) - 1.0f);
        } else {
          const double ph = 110.0 * static_cast<double>(i) / kSr;
          x[i] = static_cast<float>(0.4 * std::sin(6.283185307179586 * ph) + 0.2 * std::sin(6.283185307179586 * 3.0 * ph));
        }
      }
      pq::dsp::ScopeTracker t;
      t.setSettings(pq::dsp::ScopeSettings{});
      size_t end = kLen / 2;
      ctx.measure([&] {
        const size_t need = std::min(t.need(kSr), end);
        const pq::dsp::ScopeFrame f = t.frame(std::span<const float>(x.data() + (end - need), need), kSr, 0.0f, false);
        pq::bench::doNotOptimize(f.start);
        end += kHop;
        if (end > kLen) end = kLen / 2;
      }, 1, "ns/frame", noise ? "noise" : "tone");
      // SW.P8: the parts — one detector run over the frame's window (noise: the cold search's 6000 samples, a lag
      // range to 2400; tone: 6 periods of 110 Hz) and the shape search of the tone's period.
      const size_t n = noise ? 6000 : 2616;
      ctx.measure([&] {
        const auto p = t.detectPitch(std::span<const float>(x.data() + end - n, n), n, kSr);
        pq::bench::doNotOptimize(p.period);
        end += kHop;
        if (end > kLen) end = kLen / 2;
      }, 1, "ns/run", noise ? "detect noise" : "detect tone");
      if (!noise) {
        ctx.measure([&] {
          const size_t s = t.alignToShape(std::span<const float>(x.data(), end), end - 2505, kSr / 110.0);
          pq::bench::doNotOptimize(s);
          end += kHop;
          if (end > kLen) end = kLen / 2;
        }, 1, "ns/run", "align tone");
      }
    }
  });
  runner.add("spectrum/hop", [](pq::bench::Context& ctx) {
    std::vector<float> x(kLen);
    uint64_t s = 0x9E3779B97F4A7C15ull;
    for (size_t i = 0; i < kLen; ++i) {
      s ^= s << 13;
      s ^= s >> 7;
      s ^= s << 17;
      const double t = 6.283185307179586 * static_cast<double>(i) / kSr;
      x[i] = 0.1f * (static_cast<float>(s >> 40) / static_cast<float>(1u << 23) - 1.0f) +
             static_cast<float>(0.3 * std::sin(55.0 * t) + 0.2 * std::sin(440.0 * t) + 0.1 * std::sin(3150.0 * t));
    }
    for (const char* what : {"plain", "smooth", "average", "long lows off"}) {
      const char kind = what[0];
      pq::dsp::SpectrumConfig cfg;
      cfg.peakHold = true;
      cfg.smoothingOct = kind == 's' ? 1.0f / 6.0f : 0.0f;
      cfg.average = kind == 'a';
      cfg.sharpLows = kind != 'l';
      pq::dsp::SpectrumAnalyzer a(cfg);
      a.push(x.data(), 1u << 15);  // (past the first long window)
      size_t at = 0;
      ctx.measure([&] {
        for (int hop = 0; hop < 2; ++hop) {
          a.push(x.data() + at, cfg.hop);
          at = (at + cfg.hop) % kLen;
        }
        pq::bench::doNotOptimize(a.levelsDb()[0]);
      }, 2, "ns/hop", what);
    }
  });
}
