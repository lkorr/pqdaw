// Real FFT and the spectrum analyser (pq/dsp/fft.h, spectrum.h; T4.6): reference signals.

#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <complex>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "pq/core/alloc_trap.h"
#include "pq/core/fast_math.h"
#include "pq/dsp/fft.h"
#include "pq/dsp/spectrum.h"

using pq::dsp::RealFft;
using pq::dsp::SpectrumAnalyzer;
using pq::dsp::SpectrumConfig;

namespace {

constexpr double kPi = 3.14159265358979323846;

std::vector<float> sine(double hz, double amp, double sr, uint32_t n, double phase = 0.3) {
  std::vector<float> x(n);
  for (uint32_t i = 0; i < n; ++i) x[i] = static_cast<float>(amp * std::sin(2.0 * kPi * hz * i / sr + phase));
  return x;
}

// The point nearest to hz.
uint32_t pointAt(const SpectrumAnalyzer& a, float hz) {
  uint32_t best = 0;
  for (uint32_t p = 1; p < a.config().points; ++p)
    if (std::fabs(std::log(a.pointHz(p) / hz)) < std::fabs(std::log(a.pointHz(best) / hz))) best = p;
  return best;
}

float maxAround(const SpectrumAnalyzer& a, float hz) {
  const uint32_t p = pointAt(a, hz);
  float m = -1000.0f;
  for (uint32_t q = p > 3 ? p - 3 : 0; q <= std::min(a.config().points - 1, p + 3); ++q) m = std::max(m, a.levelsDb()[q]);
  return m;
}

SpectrumConfig flatConfig() {
  SpectrumConfig c;
  c.tiltDbPerOct = 0.0f;
  return c;
}

}  // namespace

TEST_CASE("fft: matches a direct DFT") {
  for (uint32_t n : {8u, 64u, 2048u}) {
    std::mt19937 rng(n);
    std::uniform_real_distribution<float> d(-1.0f, 1.0f);
    std::vector<float> x(n);
    for (float& v : x) v = d(rng);
    RealFft fft(n);
    std::vector<float> re(n / 2 + 1), im(n / 2 + 1), pw(n / 2 + 1);
    fft.forward(x.data(), re.data(), im.data());
    fft.power(x.data(), pw.data());
    double maxErr = 0.0;
    for (uint32_t k = 0; k <= n / 2; ++k) {
      std::complex<double> s = 0.0;
      for (uint32_t i = 0; i < n; ++i) s += static_cast<double>(x[i]) * std::polar(1.0, -2.0 * kPi * k * i / n);
      maxErr = std::max(maxErr, std::abs(s - std::complex<double>(re[k], im[k])));
      CHECK(pw[k] == doctest::Approx(std::norm(s)).epsilon(1e-3).scale(1.0));
    }
    CHECK(maxErr < 1e-4 * n);
    // SW.P4: the inverse of the forward transform is n x the input (the odd offset: an unaligned destination).
    std::vector<float> back(n + 1);
    fft.inverse(re.data(), im.data(), back.data() + 1);
    for (uint32_t i = 0; i < n; ++i) CHECK(back[i + 1] == doctest::Approx(n * x[i]).epsilon(1e-4).scale(n));
  }
}

// SW.P8: PFFFT's composite lengths (2^a 3^b 5^c, multiples of 32) and the autocorrelation in its internal order.
TEST_CASE("fft (SW.P8): composite lengths; goodSize; autocorrelate is the zero-padded circular autocorrelation") {
  CHECK(RealFft::validSize(8));
  CHECK(RealFft::validSize(16));
  CHECK_FALSE(RealFft::validSize(24));
  CHECK(RealFft::validSize(96));
  CHECK(RealFft::validSize(8640));
  CHECK_FALSE(RealFft::validSize(8400));  // 8400 = 2^4 · 3 · 5^2 · 7
  CHECK_FALSE(RealFft::validSize(65536 * 2));
  CHECK(RealFft::goodSize(5) == 8);
  CHECK(RealFft::goodSize(20) == 32);
  CHECK(RealFft::goodSize(8401) == 8640);
  CHECK(RealFft::goodSize(3074) == 3200);
  CHECK(RealFft::goodSize(65536) == 65536);
  for (uint32_t n = 33; n <= 65536; n += 97) {
    const uint32_t g = RealFft::goodSize(n);
    CHECK(g >= n);
    CHECK(RealFft::validSize(g));
    CHECK(g <= std::bit_ceil(n));
  }
  for (const uint32_t n : {64u, 96u, 160u, 480u, 2048u, 3200u}) {
    CAPTURE(n);
    std::mt19937 rng(n);
    std::uniform_real_distribution<float> d(-1.0f, 1.0f);
    const uint32_t len = n * 2 / 3;
    std::vector<float> x(len);
    for (float& v : x) v = d(rng);
    RealFft fft(n);
    // The ordered transforms on a composite length: the inverse of the forward is n × the input.
    std::vector<float> pad(n, 0.0f), re(n / 2 + 1), im(n / 2 + 1), back(n);
    std::copy(x.begin(), x.end(), pad.begin());
    fft.forward(pad.data(), re.data(), im.data());
    fft.inverse(re.data(), im.data(), back.data());
    for (uint32_t i = 0; i < n; ++i) CHECK(back[i] == doctest::Approx(n * pad[i]).epsilon(1e-4).scale(n));
    const float* ac = fft.autocorrelate(x.data(), len);
    for (uint32_t lag = 0; lag < n; ++lag) {
      double s = 0.0;
      for (uint32_t i = 0; i < n; ++i) s += static_cast<double>(pad[i]) * pad[(i + lag) % n];
      CHECK(ac[lag] == doctest::Approx(n * s).epsilon(1e-4).scale(n * 4.0));
    }
  }
}

TEST_CASE("spectrum: a full-scale sine reads 0 dB on a bin and between bins; -20 dB reads -20") {
  const SpectrumConfig cfg = flatConfig();
  for (double hz : {1000.0, 1000.0 + 0.5 * 48000.0 / 2048.0, 5321.7, 12000.0}) {
    SpectrumAnalyzer a(cfg);
    const auto x = sine(hz, 1.0, cfg.sampleRate, 48000);
    a.push(x.data(), static_cast<uint32_t>(x.size()));
    INFO("hz = " << hz);
    CHECK(std::fabs(maxAround(a, static_cast<float>(hz))) < 0.4f);
    SpectrumAnalyzer b(cfg);
    const auto y = sine(hz, 0.1, cfg.sampleRate, 48000);
    b.push(y.data(), static_cast<uint32_t>(y.size()));
    CHECK(std::fabs(maxAround(b, static_cast<float>(hz)) + 20.0f) < 0.4f);
  }
}

TEST_CASE("spectrum: low tones use the 4x window (sharper), and read 0 dB") {
  const SpectrumConfig cfg = flatConfig();
  SpectrumAnalyzer sharp(cfg);
  SpectrumConfig plainCfg = cfg;
  plainCfg.sharpLows = false;
  SpectrumAnalyzer plain(plainCfg);
  const auto x = sine(80.0, 1.0, cfg.sampleRate, 48000);
  sharp.push(x.data(), static_cast<uint32_t>(x.size()));
  plain.push(x.data(), static_cast<uint32_t>(x.size()));
  CHECK(std::fabs(maxAround(sharp, 80.0f)) < 0.5f);
  // Half an octave away the long window has fallen much further.
  const float awaySharp = sharp.levelsDb()[pointAt(sharp, 56.0f)];
  const float awayPlain = plain.levelsDb()[pointAt(plain, 56.0f)];
  CHECK(awaySharp < awayPlain - 20.0f);
}

TEST_CASE("spectrum: white noise reads one flat level across the crossover (no step at 500 Hz)") {
  const SpectrumConfig cfg = flatConfig();
  SpectrumAnalyzer a(cfg);
  std::mt19937 rng(7);
  std::uniform_real_distribution<float> d(-1.0f, 1.0f);
  std::vector<float> x(96000);
  for (float& v : x) v = d(rng);
  a.push(x.data(), static_cast<uint32_t>(x.size()));
  // The raw reading of the last hop, averaged in power (the ballistics' fast attack / slow release on dB sits near the
  // top of a noise reading's fluctuation, by design, so the displayed level is a few dB above the mean).
  auto meanDb = [&](float lo, float hi) {
    double s = 0.0;
    int n = 0;
    for (uint32_t p = 0; p < cfg.points; ++p)
      if (a.pointHz(p) >= lo && a.pointHz(p) <= hi) {
        s += std::pow(10.0, a.lastReadingDb()[p] / 10.0);
        ++n;
      }
    return 10.0 * std::log10(s / std::max(n, 1));
  };
  // Expected per-bin noise level with the 2/Σw amplitude scale: 6σ²/N for Hann (σ² = 1/3).
  const double expected = 10.0 * std::log10(6.0 / 3.0 / 2048.0);
  const double low = meanDb(150.0f, 300.0f), mid = meanDb(400.0f, 650.0f), high = meanDb(1000.0f, 4000.0f);
  INFO("low " << low << " mid " << mid << " high " << high << " expected " << expected);
  CHECK(std::fabs(high - expected) < 1.5);
  CHECK(std::fabs(low - high) < 1.5);
  CHECK(std::fabs(mid - high) < 1.5);
}

TEST_CASE("spectrum: tilt adds dB per octave about 1 kHz") {
  SpectrumConfig cfg;
  cfg.tiltDbPerOct = 4.5f;
  SpectrumAnalyzer a(cfg);
  const auto x = sine(4000.0, 1.0, cfg.sampleRate, 48000);
  a.push(x.data(), static_cast<uint32_t>(x.size()));
  CHECK(std::fabs(maxAround(a, 4000.0f) - 9.0f) < 0.5f);
}

TEST_CASE("spectrum: ballistics (attack 25 ms, release 350 ms on dB) and peak hold (1.5 s, then 12 dB/s)") {
  SpectrumConfig cfg = flatConfig();
  cfg.peakHold = true;
  SpectrumAnalyzer a(cfg);
  const auto x = sine(2000.0, 1.0, cfg.sampleRate, 24000);
  a.push(x.data(), static_cast<uint32_t>(x.size()));
  const uint32_t p = pointAt(a, 2000.0f);
  CHECK(std::fabs(a.levelsDb()[p]) < 0.5f);
  // Silence: once the window holds no more of the sine (2048 samples), the level falls toward the floor with τ = 350 ms.
  std::vector<float> z(2048 + 512, 0.0f);
  a.push(z.data(), static_cast<uint32_t>(z.size()));
  const float atStart = a.levelsDb()[p];
  std::vector<float> s(static_cast<size_t>(0.35 * cfg.sampleRate), 0.0f);
  a.push(s.data(), static_cast<uint32_t>(s.size()));
  const float expected = -140.0f + (atStart + 140.0f) * std::exp(-1.0f);
  CHECK(std::fabs(a.levelsDb()[p] - expected) < 3.0f);
  // Peak: held for 1.5 s, then 12 dB/s.
  CHECK(a.peaksDb()[p] > -0.6f);
  std::vector<float> more(static_cast<size_t>(1.5 * cfg.sampleRate), 0.0f);
  a.push(more.data(), static_cast<uint32_t>(more.size()));
  const float held = a.peaksDb()[p];
  CHECK(held < -0.0f);
  CHECK(held > -12.0f);
  std::vector<float> sec(static_cast<size_t>(cfg.sampleRate), 0.0f);
  a.push(sec.data(), static_cast<uint32_t>(sec.size()));
  CHECK(std::fabs((held - a.peaksDb()[p]) - 12.0f) < 1.0f);
}

TEST_CASE("spectrum: the hybrid axis (fMin = 0) is linear to 40 Hz and continuous") {
  SpectrumConfig cfg;
  cfg.fMin = 0.0f;
  cfg.fMax = 20000.0f;
  SpectrumAnalyzer a(cfg);
  CHECK(a.axisHz(0.0f) == 0.0f);
  CHECK(a.axisHz(1.0f) == doctest::Approx(20000.0f).epsilon(1e-4));
  const float t40 = a.axisT(40.0f);
  CHECK(a.axisHz(t40) == doctest::Approx(40.0f).epsilon(1e-4));
  CHECK(a.axisHz(0.5f * t40) == doctest::Approx(20.0f).epsilon(1e-4));
  CHECK(a.axisT(a.axisHz(0.7f)) == doctest::Approx(0.7f).epsilon(1e-4));
}

TEST_CASE("spectrum: push never allocates (analysis thread, RtScope)") {
  SpectrumAnalyzer a(flatConfig());
  const auto x = sine(440.0, 0.5, 48000.0, 20000);
  CHECK(pq::alloc_trap::countRtViolations([&] { a.push(x.data(), static_cast<uint32_t>(x.size())); }) == 0);
  CHECK(a.hops() > 0);
}

TEST_CASE("spectrum: analysis cost per hop (1024 points, sharp lows, music-like input)" * doctest::test_suite("perf")) {
  SpectrumConfig cfg;  // the hub's: FFT 2048, hop 512, the 4x low window, 1024 points
  SpectrumAnalyzer a(cfg);
  std::mt19937 rng(7);
  std::normal_distribution<float> g(0.0f, 0.05f);
  std::vector<float> x(static_cast<size_t>(cfg.hop) * 400);
  for (size_t i = 0; i < x.size(); ++i) {
    const double t = static_cast<double>(i) / cfg.sampleRate;
    x[i] = g(rng) + static_cast<float>(0.3 * std::sin(2.0 * kPi * 55.0 * t) + 0.2 * std::sin(2.0 * kPi * 440.0 * t) +
                                       0.1 * std::sin(2.0 * kPi * 3150.0 * t));
  }
  a.push(x.data(), cfg.hop * 40);  // warm
  const auto t0 = std::chrono::steady_clock::now();
  const uint32_t hops = a.push(x.data() + cfg.hop * 40, static_cast<uint32_t>(x.size()) - cfg.hop * 40);
  const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / hops;
  MESSAGE("spectrum analysis: " << us << " us per hop (" << hops << " hops)");
  CHECK(hops > 300);
}

// ---- VZ.2: the shared frequency axis, the dense read, the average ----------------------------------------------------

TEST_CASE("freq axis: every scale round-trips; the hybrid log axis is continuous in fMin (8f6b6ef)") {
  using pq::dsp::FreqAxis;
  using pq::dsp::FreqScale;
  for (FreqScale sc : {FreqScale::Log, FreqScale::Mel, FreqScale::Linear})
    for (float fMin : {0.0f, 1.0f, 5.0f, 10.0f, 19.9f, 20.0f, 30.0f, 200.0f}) {
      const FreqAxis a(sc, fMin, 20000.0f);
      CAPTURE(static_cast<int>(sc));
      CAPTURE(fMin);
      CHECK(a.unit(fMin) == doctest::Approx(0.0f).scale(1.0f).epsilon(1e-4));
      CHECK(a.unit(20000.0f) == doctest::Approx(1.0f).epsilon(1e-4));
      for (float u : {0.1f, 0.37f, 0.5f, 0.9f}) CHECK(a.unit(a.hz(u)) == doctest::Approx(u).epsilon(1e-3));
    }
  // Under 20 Hz the hybrid applies with its corner at 40 − fMin; at 20 it is the plain log axis: no jump at 0 → 1 Hz
  // (the old axis switched to pure log at 1 Hz and moved 1 kHz a quarter of the panel) nor at 20 Hz.
  auto at1k = [](float fMin) { return FreqAxis(FreqScale::Log, fMin, 20000.0f).unit(1000.0f); };
  CHECK(FreqAxis(FreqScale::Log, 0.0f, 20000.0f).hybrid());
  CHECK(FreqAxis(FreqScale::Log, 19.0f, 20000.0f).hybrid());
  CHECK(!FreqAxis(FreqScale::Log, 20.0f, 20000.0f).hybrid());
  CHECK(std::fabs(at1k(1.0f) - at1k(0.0f)) < 0.01f);
  CHECK(std::fabs(at1k(19.99f) - at1k(20.0f)) < 0.001f);
  for (float f = 0.0f; f < 30.0f; f += 0.5f) CHECK(std::fabs(at1k(f + 0.5f) - at1k(f)) < 0.01f);
  // Slope-continuous at the corner (no kink between the linear foot and the log part).
  const FreqAxis h(FreqScale::Log, 0.0f, 20000.0f);
  const float fc = h.hybridShape().fc, d = 0.01f;
  const float below = (h.unit(fc) - h.unit(fc - d)) / d, above = (h.unit(fc + d) - h.unit(fc)) / d;
  CHECK(below == doctest::Approx(above).epsilon(0.01));
}

TEST_CASE("freq axis: the Linear grid is even (2 kHz on 20 kHz); Log / Mel take the decade ladder first") {
  using pq::dsp::FreqGridLine;
  using pq::dsp::FreqScale;
  FreqGridLine g[24];
  const int n = pq::dsp::freqGridLines(FreqScale::Linear, 0.0f, 20000.0f, g, 24);
  REQUIRE(n == 9);  // 2k … 18k (0 is the edge, 20k past 98 %)
  std::vector<float> hz;
  for (int i = 0; i < n; ++i) hz.push_back(g[i].hz);
  std::sort(hz.begin(), hz.end());
  for (int i = 0; i < n; ++i) CHECK(hz[static_cast<size_t>(i)] == doctest::Approx(2000.0f * static_cast<float>(i + 1)));
  const int m = pq::dsp::freqGridLines(FreqScale::Log, 10.0f, 22000.0f, g, 24);
  REQUIRE(m >= 4);
  CHECK(g[0].hz == 20.0f);
  CHECK(g[1].hz == 100.0f);
  CHECK(std::string(g[2].label) == "1k");
}

TEST_CASE("spectrum: Mel and Linear axes space the points evenly on themselves and read tones at level") {
  for (pq::dsp::FreqScale sc : {pq::dsp::FreqScale::Mel, pq::dsp::FreqScale::Linear}) {
    SpectrumConfig cfg = flatConfig();
    cfg.scale = sc;
    cfg.fMin = 0.0f;
    cfg.fMax = 20000.0f;
    SpectrumAnalyzer a(cfg);
    CHECK(a.axisT(a.pointHz(300)) == doctest::Approx(300.0f / 1023.0f).epsilon(1e-3));
    for (double hz : {440.0, 3150.0, 12000.0}) {
      SpectrumAnalyzer b(cfg);
      const auto x = sine(hz, 0.5, cfg.sampleRate, 48000);
      b.push(x.data(), static_cast<uint32_t>(x.size()));
      INFO("scale " << static_cast<int>(sc) << " hz " << hz);
      CHECK(std::fabs(maxAround(b, static_cast<float>(hz)) + 6.02f) < 0.5f);
    }
  }
}

TEST_CASE("spectrum: the dense read (points denser than bins) is a smooth single lobe through the bin readings") {
  SpectrumConfig cfg = flatConfig();
  SpectrumAnalyzer a(cfg);
  const auto x = sine(97.3, 1.0, cfg.sampleRate, 48000);  // between the long window's bins
  a.push(x.data(), static_cast<uint32_t>(x.size()));
  const auto r = a.lastReadingDb();
  // Around the tone the 8192 window's bins (5.86 Hz) span several points: a monotone cubic through their readings has
  // one maximum, at level, and no flat runs or elbows (no point is a local extremum except the peak).
  uint32_t p0 = pointAt(a, 80.0f), p1 = pointAt(a, 115.0f);
  REQUIRE(p1 > p0 + 20);
  int maxima = 0;
  float peak = -1000.0f;
  for (uint32_t p = p0 + 1; p < p1; ++p) {
    if (r[p] > r[p - 1] && r[p] >= r[p + 1]) ++maxima;
    peak = std::max(peak, r[p]);
  }
  CHECK(maxima == 1);
  CHECK(std::fabs(peak) < 0.6f);
  // C1: the slope changes gradually from point to point on the lobe's flanks (a linear join kinks at every bin).
  float worstKink = 0.0f;
  for (uint32_t p = p0 + 1; p < p1; ++p) {
    if (r[p] < -40.0f || r[p - 1] < -40.0f || r[p + 1] < -40.0f) continue;
    worstKink = std::max(worstKink, std::fabs((r[p + 1] - r[p]) - (r[p] - r[p - 1])));
  }
  CHECK(worstKink < 3.0f);
}

TEST_CASE("spectrum: the average line is an unbiased power mean that skips silence and restarts on reset") {
  SpectrumConfig cfg = flatConfig();
  cfg.average = true;
  cfg.averageSeconds = 2.0f;
  SpectrumAnalyzer a(cfg);
  std::vector<float> avg(cfg.points);
  a.averageDb(avg.data());
  CHECK(avg[pointAt(a, 1000.0f)] == cfg.floorDb);  // nothing counted yet
  // Unbiased from the first hops: a steady tone averages at its level at once (the weight corrects the EMA's start).
  const auto loud = sine(1000.0, 1.0, cfg.sampleRate, 4800);
  a.push(loud.data(), static_cast<uint32_t>(loud.size()));
  a.averageDb(avg.data());
  const uint32_t p = pointAt(a, 1000.0f);
  CHECK(std::fabs(avg[p] - a.lastReadingDb()[p]) < 0.5f);
  // Silence does not sink it (once the window has left the tone: the hops that still hold part of it count).
  std::vector<float> quiet(48000, 0.0f);
  a.push(quiet.data(), cfg.fftSize + cfg.hop);
  a.averageDb(avg.data());
  const float before = avg[p];
  a.push(quiet.data(), static_cast<uint32_t>(quiet.size()));
  a.averageDb(avg.data());
  CHECK(avg[p] == doctest::Approx(before).epsilon(1e-3));
  // A power mean: equal time at 0 dB and -20 dB reads 10 log10((1 + 0.01) / 2) = -2.97 dB, not the dB mean (-10). The
  // segments are long against the window (a frame straddling a step mixes amplitudes, not powers: with 2400-sample
  // segments almost every frame does and the mean reads -3.44); the time constant long against the run.
  SpectrumConfig c2 = cfg;
  c2.averageSeconds = 600.0f;
  SpectrumAnalyzer b(c2);
  const auto quietTone = sine(1000.0, 0.1, cfg.sampleRate, 48000);
  const auto loudTone = sine(1000.0, 1.0, cfg.sampleRate, 48000);
  for (int i = 0; i < 10; ++i) {
    b.push(loudTone.data(), static_cast<uint32_t>(loudTone.size()));
    b.push(quietTone.data(), static_cast<uint32_t>(quietTone.size()));
  }
  b.averageDb(avg.data());
  // Against the analyser's own steady readings of the two levels (a full-scale tone need not read exactly 0 dB).
  const uint32_t p1k = pointAt(b, 1000.0f);
  auto steady = [&](const std::vector<float>& x) {
    SpectrumAnalyzer s(cfg);
    s.push(x.data(), static_cast<uint32_t>(x.size()));
    return static_cast<double>(s.lastReadingDb()[p1k]);
  };
  const double lo = steady(quietTone), hi = steady(loudTone);
  const double powerMean = 10.0 * std::log10(0.5 * (std::pow(10.0, hi / 10.0) + std::pow(10.0, lo / 10.0)));
  MESSAGE("power mean: " << avg[p1k] << " (expected " << powerMean << "; readings " << hi << ", " << lo << ")");
  CHECK(std::fabs(avg[p1k] - powerMean) < 0.1);
  CHECK(std::fabs(powerMean - (hi - 3.0103 + 10.0 * std::log10(1.01))) < 0.01);
  // reset() restarts it.
  b.reset();
  b.averageDb(avg.data());
  CHECK(avg[pointAt(b, 1000.0f)] == c2.floorDb);
  // setLive keeps the analysis running (no restart of the levels) and an average switched on starts empty.
  SpectrumConfig c3 = flatConfig();
  SpectrumAnalyzer c(c3);
  c.push(loud.data(), static_cast<uint32_t>(loud.size()));
  const float lvl = c.levelsDb()[p];
  pq::dsp::SpectrumLive live;
  live.average = true;
  live.releaseMs = 1000.0f;
  c.setLive(live);
  CHECK(c.levelsDb()[p] == lvl);
  c.averageDb(avg.data());
  CHECK(avg[p] == c3.floorDb);
  c.push(loud.data(), static_cast<uint32_t>(loud.size()));
  c.averageDb(avg.data());
  CHECK(avg[p] > -3.0f);
}

// BR.P (PQ Meter keeps the levels across a new slope / smoothing; pqdaw remade the analyser from silence, so the curve
// dipped to the floor at every step of a drag): a remade analyser on the same axis takes the old one's levels over.
TEST_CASE("spectrum: BR.P — an analyser remade on the same axis goes on from the levels shown (carryFrom)") {
  SpectrumConfig c;
  c.peakHold = true;
  c.tiltDbPerOct = 0.0f;
  SpectrumAnalyzer a(c);
  const std::vector<float> x = sine(2000.0, 1.0, c.sampleRate, 48000);
  a.push(x.data(), static_cast<uint32_t>(x.size()));
  const auto p = static_cast<uint32_t>(std::lround(a.axisT(2000.0f) * static_cast<float>(c.points - 1)));
  const auto quiet = static_cast<uint32_t>(std::lround(a.axisT(9000.0f) * static_cast<float>(c.points - 1)));
  const float was = a.levelsDb()[p];
  CHECK(was > -1.0f);
  CHECK(a.levelsDb()[quiet] == c.floorDb);
  // Another window, smoothing and tilt: the same axis and points.
  SpectrumConfig d = c;
  d.fftSize = 4096;
  d.smoothingOct = 1.0f / 6.0f;
  d.tiltDbPerOct = 3.0f;
  SpectrumAnalyzer b(d);
  CHECK(b.levelsDb()[p] == d.floorDb);  // (made from silence)
  REQUIRE(b.carryFrom(a));
  CHECK(b.levelsDb()[p] == doctest::Approx(was + 3.0f).epsilon(0.02));  // 2 kHz: an octave over the pivot, + 3 dB at once
  CHECK(b.peaksDb()[p] == doctest::Approx(a.peaksDb()[p] + 3.0f).epsilon(0.02));
  CHECK(b.levelsDb()[quiet] == d.floorDb);  // silence carries no tilt
  // … and the analysis goes on from there: no dip.
  b.push(x.data(), 512);
  CHECK(b.levelsDb()[p] > was - 1.0f);
  // Another axis: the points stand for other frequencies — nothing is taken over.
  SpectrumConfig e = c;
  e.scale = pq::dsp::FreqScale::Linear;
  SpectrumAnalyzer l(e);
  CHECK_FALSE(l.carryFrom(a));
  CHECK(l.levelsDb()[p] == e.floorDb);
}

// BR.P (PQ Meter's working tree after 1.0.21): the second scale is "Log (soft lows)", log10(1 + f / 50) — the mel
// formula with its corner at 50 Hz. The 700 Hz mel put 1 kHz a quarter of the way across a 20 Hz … 20 kHz panel.
TEST_CASE("freq axis: BR.P — Log (soft lows): 1 kHz near the middle, less room for the bottom octaves than Log") {
  const pq::dsp::FreqAxis soft(pq::dsp::FreqScale::Mel, 20.0f, 20000.0f), log(pq::dsp::FreqScale::Log, 20.0f, 20000.0f);
  CHECK(soft.unit(1000.0f) == doctest::Approx(0.479f).epsilon(0.01));
  CHECK(log.unit(1000.0f) == doctest::Approx(0.566f).epsilon(0.01));
  CHECK(soft.unit(80.0f) - soft.unit(20.0f) < 0.6f * (log.unit(80.0f) - log.unit(20.0f)));  // the bottom two octaves
  // Log through the mids and highs: an octave is nearly the same width at 2 kHz and at 8 kHz.
  const float o1 = soft.unit(4000.0f) - soft.unit(2000.0f), o2 = soft.unit(16000.0f) - soft.unit(8000.0f);
  CHECK(o1 == doctest::Approx(o2).epsilon(0.03));
  for (const float hz : {20.0f, 55.0f, 440.0f, 1000.0f, 12000.0f, 20000.0f}) CHECK(soft.hz(soft.unit(hz)) == doctest::Approx(hz).epsilon(1e-3));
  CHECK(std::string(pq::dsp::kFreqScaleNames[static_cast<int>(pq::dsp::FreqScale::Mel)]) == "Log (soft lows)");
}

// ---- OPT F1, F2: the analyser before them, kept as the reference ------------------------------------------------------
// The reader point by point, every bin of both windows worked out: src/dsp/src/spectrum.cpp as of 72088cf91.
namespace {

constexpr float kNodeUnset = 1e30f;  // a dense-read node not read yet this hop

// One FFT size. Powers are scaled so that amplitude = √power is |X|·2/Σw.
struct OldWindow {
  explicit OldWindow(uint32_t n, double sr, float noiseBins) : n(n), fft(n), binHz(static_cast<float>(sr / n)), noiseBins(noiseBins) {
    w.resize(n);
    double sum = 0.0;
    std::complex<double> w0 = 0.0, w1 = 0.0;
    for (uint32_t i = 0; i < n; ++i) {
      const double v = 0.5 * (1.0 - std::cos(2.0 * kPi * i / n));  // periodic Hann
      w[i] = static_cast<float>(v);
      sum += v;
      w0 += v;
      w1 += v * std::polar(1.0, -2.0 * kPi * i / n);
    }
    scale = static_cast<float>(4.0 / (sum * sum));
    peak3 = static_cast<float>((std::norm(w0) + 2.0 * std::norm(w1)) / std::norm(w0));  // 1.5 for Hann
    bins = n / 2 + 1;
    frame.resize(n);
    p.resize(bins + 2);
    prefix.resize(bins + 1);
    crest.resize(bins);
    node.resize(bins);
    half = static_cast<int32_t>(std::ceil(std::max(6.0f, 1.5f * noiseBins)));
  }

  // Window, transform, power, prefix sums. Clears the crest cache.
  void run(const float* x) noexcept {
    for (uint32_t i = 0; i < n; ++i) frame[i] = x[i] * w[i];
    fft.power(frame.data(), p.data());
    double acc = 0.0;
    float mx = 0.0f;
    prefix[0] = 0.0;
    for (uint32_t k = 0; k < bins; ++k) {
      p[k] *= scale;
      acc += p[k];
      mx = std::max(mx, p[k]);
      prefix[k + 1] = acc;
    }
    maxPower = mx;
    std::fill(crest.begin(), crest.end(), -1.0f);
    std::fill(node.begin(), node.end(), kNodeUnset);
  }

  float P(int32_t k) const noexcept { return k < 0 || k >= static_cast<int32_t>(bins) ? 0.0f : p[static_cast<size_t>(k)]; }

  // Mean power over [a, b] in bin units, bins as unit cells [k − ½, k + ½].
  float meanPower(float a, float b) const noexcept {
    a = std::max(a, -0.5f);
    b = std::min(b, static_cast<float>(bins) - 0.5f);
    if (b <= a) return P(static_cast<int32_t>(std::lround(a)));
    auto integral = [&](float x) {  // ∫ from −½ to x
      const float c = x + 0.5f;
      const int32_t k = std::clamp(static_cast<int32_t>(std::floor(c)), 0, static_cast<int32_t>(bins) - 1);
      return prefix[static_cast<size_t>(k)] + static_cast<double>(c - static_cast<float>(k)) * p[static_cast<size_t>(k)];
    };
    return static_cast<float>((integral(b) - integral(a)) / static_cast<double>(b - a));
  }

  float sum3(int32_t k) const noexcept { return P(k - 1) + P(k) + P(k + 1); }

  // The expected maximum of K noise bins + 7 (the crest test's threshold), for the usual window sizes.
  float threshold(int32_t K) const noexcept {
    if (K < static_cast<int32_t>(thresholds.size())) return thresholds[static_cast<size_t>(K)];
    const float k = static_cast<float>(K);
    return std::log(k) + 0.5772157f + 0.5f / k + 7.0f;
  }

  // Tone weight from the crest test over bins [a, b].
  float crestWeight(int32_t a, int32_t b) const noexcept {
    a = std::max(a, 0);
    b = std::min(b, static_cast<int32_t>(bins) - 1);
    if (b - a < 4) return 0.0f;
    float floorSum = 0.0f;
    int32_t strongest = a;
    const float* q = p.data();
    for (int32_t i = a; i <= b - 2; ++i) floorSum += std::min(q[i], q[i + 2]);
    for (int32_t i = a + 1; i <= b; ++i)
      if (q[i] > q[strongest]) strongest = i;
    const float F = 2.0f * floorSum / static_cast<float>(b - a - 1);
    if (F <= 1e-30f) return sum3(strongest) > 1e-30f ? 1.0f : 0.0f;
    const float r = sum3(strongest) / F;
    return std::clamp((r - threshold(b - a + 1)) * 0.2f, 0.0f, 1.0f);
  }

  // Per point, the span in this window's bins (constant: computed once).
  struct Geo {
    float blo, bhi, bc;
  };
  std::vector<Geo> geo;
  void prepare(std::span<const float> lo, std::span<const float> centre, std::span<const float> hi) {
    geo.resize(lo.size());
    for (size_t i = 0; i < lo.size(); ++i) geo[i] = {lo[i] / binHz, hi[i] / binHz, centre[i] / binHz};
    thresholds.assign(64, 0.0f);
    for (int32_t K = 1; K < 64; ++K) {
      const double k = K;
      thresholds[static_cast<size_t>(K)] = static_cast<float>(std::log(k) + 0.5772157 + 0.5 / k + 7.0);
    }
  }

  // The crest weight of the ≥ 13-bin window round bin kc, memoised for the hop.
  float crestAt(int32_t kc) noexcept {
    if (kc < 0 || kc >= static_cast<int32_t>(bins)) return 0.0f;
    float& c = crest[static_cast<size_t>(kc)];
    if (c < 0.0f) c = crestWeight(kc - half, kc + half);
    return c;
  }

  // The reading AT bin centre b as log2 power, memoised for the hop (PQ spectrum_grid.h nodeLn): the point reader's
  // noise / tone blend, the tone being the bin lifted by the 3-bin correction of the lobe it sits on.
  float nodeLog(int32_t b) noexcept {
    b = std::clamp(b, 0, static_cast<int32_t>(bins) - 1);
    float& memo = node[static_cast<size_t>(b)];
    if (memo != kNodeUnset) return memo;
    const float fb = static_cast<float>(b);
    const float noise = noiseBins <= 1.0f ? P(b) : noiseBins * meanPower(fb - 0.5f * noiseBins, fb + 0.5f * noiseBins);
    float r = noise;
    const float wt = crestAt(b);
    if (wt > 0.0f) {
      const int32_t last = static_cast<int32_t>(bins) - 1;
      int32_t pk = b;
      for (int k = 0; k < 3 && pk < last && P(pk + 1) > P(pk); ++k) ++pk;
      for (int k = 0; k < 3 && pk > 0 && P(pk - 1) > P(pk); ++k) --pk;
      const float pp = P(pk);
      const float corr = pp > 0.0f ? std::clamp(sum3(pk) / peak3 / pp, 1.0f, 2.0f) : 1.0f;
      const float tone = P(b) * corr;
      r = wt >= 1.0f ? tone : noise + wt * (tone - noise);
    }
    // 1e-30 (−300 dB): under any floor, and keeps the log finite through digital silence.
    memo = pq::fastLog2(std::max(r, 1e-30f));
    return memo;
  }

  // A point between bin centres (points denser than bins): a monotone cubic (Fritsch–Carlson PCHIP) through the node
  // readings in log power — C1, no overshoot, and every bin centre reads its node exactly (PQ denseRead). It replaces
  // the linear join of the two neighbouring bins (an elbow at every bin, a step where the nearest bin changed).
  float denseRead(float bc) noexcept {
    const int32_t i0 = std::clamp(static_cast<int32_t>(std::floor(bc)), 0, static_cast<int32_t>(bins) - 2);
    const float t = std::clamp(bc - static_cast<float>(i0), 0.0f, 1.0f);
    const float lm = nodeLog(i0 - 1), l0 = nodeLog(i0), l1 = nodeLog(i0 + 1), l2 = nodeLog(i0 + 2);
    auto slope = [](float a, float b) { return a * b <= 0.0f ? 0.0f : 2.0f * a * b / (a + b); };
    const float d0 = slope(l0 - lm, l1 - l0), d1 = slope(l1 - l0, l2 - l1);
    const float t2 = t * t, t3 = t2 * t;
    const float l = (2.0f * t3 - 3.0f * t2 + 1.0f) * l0 + (t3 - 2.0f * t2 + t) * d0 + (3.0f * t2 - 2.0f * t3) * l1 +
                    (t3 - t2) * d1;
    return pq::fastExp2(std::max(l, -126.0f));
  }

  // The power reading of point `pt` (PQ SpectrumGrid::readPoint).
  float read(uint32_t pt) noexcept {
    const float blo = geo[pt].blo, bhi = geo[pt].bhi, bc = geo[pt].bc;
    const float width = bhi - blo;
    if (width < 1.0f) return denseRead(bc);
    // Noise: the mean per reference bin over the span, or over one reference bin round the point when narrower.
    const float noise = width >= noiseBins ? noiseBins * meanPower(blo, bhi)
                                           : noiseBins * meanPower(bc - 0.5f * noiseBins, bc + 0.5f * noiseBins);
    // Tone: the strongest bin inside the span, 3-bin corrected when it is a lobe peak.
    const int32_t k0 = std::max(0, static_cast<int32_t>(std::ceil(blo)));
    const int32_t k1 = std::min(static_cast<int32_t>(bins) - 1, static_cast<int32_t>(std::floor(bhi)));
    if (k1 < k0) return denseRead(bc);  // (only the clamps at the grid's ends empty a span of a bin or more)
    int32_t k = k0;
    for (int32_t i = k0 + 1; i <= k1; ++i)
      if (P(i) > P(k)) k = i;
    const float tone = P(k - 1) <= P(k) && P(k + 1) <= P(k) ? sum3(k) / peak3 : P(k);
    // Tone or noise?
    const float wgt = width > static_cast<float>(2 * half + 1)
                          ? crestWeight(static_cast<int32_t>(std::floor(blo)), static_cast<int32_t>(std::ceil(bhi)))
                          : crestAt(static_cast<int32_t>(std::lround(bc)));
    return noise + wgt * (tone - noise);
  }

  uint32_t n;
  RealFft fft;
  float binHz;
  float noiseBins;
  float scale = 1.0f, peak3 = 1.5f, maxPower = 0.0f;
  uint32_t bins = 0;
  int32_t half = 6;
  std::vector<float> w, frame, p, crest, node, thresholds;
  std::vector<double> prefix;
};

// Its hop over a finished block: `x` holds the samples up to the hop's end.
struct OldAnalyzer {
  explicit OldAnalyzer(const SpectrumAnalyzer& a)
      : cfg(a.config()), lowN(cfg.sharpLows ? std::min<uint32_t>(4 * cfg.fftSize, 16384) : 0u),
        main(cfg.fftSize, cfg.sampleRate, 1.0f),
        low(std::max(lowN, 32u), cfg.sampleRate, static_cast<float>(lowN) / static_cast<float>(cfg.fftSize)) {
    const uint32_t P = cfg.points;
    std::vector<float> spanLo(P), spanHi(P);
    const float nyq = static_cast<float>(0.5 * cfg.sampleRate);
    for (uint32_t p = 0; p < P; ++p) {
      const float t = static_cast<float>(p) / static_cast<float>(P - 1), dt = 0.5f / static_cast<float>(P - 1);
      pointHz.push_back(a.axisHz(t));
      spanLo[p] = std::clamp(a.axisHz(std::max(0.0f, t - dt)), 0.0f, nyq);
      spanHi[p] = std::clamp(a.axisHz(std::min(1.0f, t + dt)), 0.0f, nyq);
      if (p == 0) spanLo[p] = std::max(0.0f, pointHz[p] - (spanHi[p] - pointHz[p]));
      if (p == P - 1) spanHi[p] = std::min(nyq, pointHz[p] + (pointHz[p] - spanLo[p]));
      tilt.push_back(cfg.tiltDbPerOct * std::log2(std::max(pointHz[p], 1.0f) / cfg.tiltPivotHz));
      const float u = std::clamp(std::log2(std::max(pointHz[p], 1e-3f) / 353.55339f), 0.0f, 1.0f);
      lowWeight.push_back(lowN != 0 ? 1.0f - u * u * (3.0f - 2.0f * u) : 0.0f);
    }
    main.prepare(spanLo, pointHz, spanHi);
    low.prepare(spanLo, pointHz, spanHi);
    levels.assign(P, cfg.floorDb);
    peaks.assign(P, cfg.floorDb);
    reading.assign(P, cfg.floorDb);
    peakAge.assign(P, 0.0f);
    avgPow.assign(P, 0.0f);
    hopSec = static_cast<float>(cfg.hop / cfg.sampleRate);
    attackA = 1.0f - std::exp(-hopSec / std::max(1e-6f, cfg.attackMs * 1e-3f));
    releaseA = 1.0f - std::exp(-hopSec / std::max(1e-6f, cfg.releaseMs * 1e-3f));
    avgA = cfg.averageSeconds > 1e-4f ? 1.0f - std::exp(-hopSec / cfg.averageSeconds) : 1.0f;
  }
  void hop(const std::vector<float>& x, size_t end) {
    main.run(x.data() + end - cfg.fftSize);
    const bool useLow = lowN != 0 && end >= lowN;
    if (useLow) {
      if (lowN < 8 * cfg.hop || !lowValid || (hops & 1u) == 0) low.run(x.data() + end - lowN);
      lowValid = true;
    }
    const uint32_t P = cfg.points;
    const float smoothHalf = 0.5f * cfg.smoothingOct;
    // The average counts hops with something in them (a pause between songs must not sink it).
    const bool avgOn = cfg.average && main.maxPower > 1e-10f;
    if (avgOn) avgWeight += (1.0f - avgWeight) * avgA;
    for (uint32_t p = 0; p < P; ++p) {
      const float f = pointHz[p];
      const float lw = useLow ? lowWeight[p] : 0.0f;
      float power = 0.0f;
      if (lw < 1.0f) {  // below the crossover the long window alone is read (the main reading would get weight 0)
        power = main.read(p);
        if (smoothHalf > 0.0f) {  // 1/N-octave smoothing where the band is wider than the window's resolution
          const float slo = f * std::exp2(-smoothHalf), shi = f * std::exp2(smoothHalf);
          if ((shi - slo) / main.binHz >= main.peak3) power = main.meanPower(slo / main.binHz, shi / main.binHz);
        }
      }
      if (lw > 0.0f) {
        float lp = low.read(p);
        if (smoothHalf > 0.0f) {
          const float slo = f * std::exp2(-smoothHalf), shi = f * std::exp2(smoothHalf);
          if ((shi - slo) / low.binHz >= low.noiseBins * low.peak3)
            lp = low.noiseBins * low.meanPower(slo / low.binHz, shi / low.binHz);
        }
        power = lw * lp + (1.0f - lw) * power;
      }
      // Tilt only on signal: silence stays at the floor at every frequency.
      // 10·log10 through the fast log2 (4.5e-6 absolute in log2: 1.4e-5 dB, far below what a display shows).
      const float db = power > 1e-14f ? std::max(3.0102999566f * pq::fastLog2(power) + tilt[p], cfg.floorDb) : cfg.floorDb;
      reading[p] = db;
      // The average in power, not dB: a dB mean reads a band with sparse hits low. 10^(db / 10) = 2^(db · 0.3322).
      if (avgOn) avgPow[p] += ((db > cfg.floorDb ? pq::fastExp2(db * 0.33219281f) : 0.0f) - avgPow[p]) * avgA;
      float& cur = levels[p];
      cur += (db - cur) * (db > cur ? attackA : releaseA);
      if (cfg.peakHold) {
        float& pk = peaks[p];
        if (cur >= pk) {
          pk = cur;
          peakAge[p] = 0.0f;
        } else {
          peakAge[p] += hopSec;
          if (peakAge[p] > cfg.holdSeconds) pk = std::max(cur, pk - cfg.fallDbPerSecond * hopSec);
        }
      }
    }
    ++hops;
  }
  float averageDb(uint32_t p) const {
    const float pw = avgWeight > 1e-6f ? avgPow[p] / avgWeight : 0.0f;
    return pw > 1e-14f ? std::max(3.0102999566f * pq::fastLog2(pw), cfg.floorDb) : cfg.floorDb;
  }

  SpectrumConfig cfg;
  uint32_t lowN;
  OldWindow main, low;
  bool lowValid = false;
  uint64_t hops = 0;
  std::vector<float> pointHz, tilt, lowWeight, levels, peaks, peakAge, reading, avgPow;
  float avgWeight = 0.0f, avgA = 1.0f, attackA = 1.0f, releaseA = 1.0f, hopSec = 0.0f;
};

// Noise and tones that begin, change and end in digital silence, a click in it, and a quiet noise. (Never a noise round
// 1e-14 in power, a pure tone's rounding included: there a reading is the floor or not by its last bit, in either way.)
std::vector<float> programme(double sr) {
  std::mt19937 rng(11);
  std::normal_distribution<float> g(0.0f, 1.0f);
  const auto n = static_cast<size_t>(2.4 * sr);
  std::vector<float> x(n, 0.0f);
  for (size_t i = 0; i < n; ++i) {
    const double t = static_cast<double>(i) / sr;
    auto tone = [&](double hz, double amp) { return static_cast<float>(amp * std::sin(2.0 * kPi * hz * t)); };
    if (t < 0.5) x[i] = 0.05f * g(rng) + tone(55.0, 0.3) + tone(441.0, 0.2) + tone(3150.0, 0.1);
    else if (t < 0.8) x[i] = 1e-3f * g(rng) + tone(97.3, 0.5) + tone(523.0, 0.25) + tone(9000.0, 0.01);
    else if (t > 1.5 && t < 1.9) x[i] = 1e-4f * g(rng) + tone(600.0, 1e-3);
    else if (t >= 1.9) x[i] = 0.2f * g(rng);
  }
  x[static_cast<size_t>(1.2 * sr)] = 0.9f;
  return x;
}

// The farthest a displayed value (level, peak, average) and a raw reading lie from the old way's, over every hop.
struct Apart {
  float shown = 0.0f, reading = 0.0f, readingLow = 0.0f;  // readingLow: the points that read the long window
  uint32_t hops = 0;
  uint64_t peaks = 0, ties = 0;  // peaks compared, and left out: see below
};
Apart apart(const SpectrumConfig& cfg) {
  SpectrumAnalyzer a(cfg);
  OldAnalyzer old(a);
  const std::vector<float> x = programme(cfg.sampleRate);
  std::vector<float> avg(a.config().points), held;
  std::vector<bool> tied(a.config().points, false);
  Apart d;
  size_t at = 0;
  while (at + a.untilHop() <= x.size()) {
    const uint32_t n = a.untilHop();
    REQUIRE(a.push(x.data() + at, n) == 1);
    at += n;
    held = old.peaks;
    old.hop(x, at);
    a.averageDb(avg.data());
    for (uint32_t p = 0; p < a.config().points; ++p) {
      d.shown = std::max({d.shown, std::fabs(a.levelsDb()[p] - old.levels[p]), std::fabs(avg[p] - old.averageDb(p))});
      // A level that comes back to its peak within 0.0001 dB starts the hold again or not by its last bits, and the peak then
      // falls some hops sooner or later: not compared until a level is clearly above it again.
      const float over = old.levels[p] - held[p];
      if (std::fabs(over) < 1e-4f && old.levels[p] > cfg.floorDb) tied[p] = true;  // (on the floor both lie on it exactly)
      else if (over > 0.0f) tied[p] = false;
      if (tied[p]) ++d.ties;
      else ++d.peaks, d.shown = std::max(d.shown, std::fabs(a.peaksDb()[p] - old.peaks[p]));
      const float r = std::fabs(a.lastReadingDb()[p] - old.reading[p]);
      d.reading = std::max(d.reading, r);
      if (old.lowWeight[p] > 0.0f) d.readingLow = std::max(d.readingLow, r);
    }
    ++d.hops;
  }
  return d;
}

}  // namespace

TEST_CASE("OPT F1 spectrum: 8 points at a time show what the point by point reader showed (0.01 dB)") {
  auto check = [](const char* what, const SpectrumConfig& cfg) {
    INFO(what);
    const Apart d = apart(cfg);
    CHECK(d.hops > 100);
    CHECK((d.ties * 20 < d.peaks || cfg.points < 20));  // (of 7 points a single one is more than that)
    CHECK(d.shown <= 0.01f);
    CHECK(d.reading <= 0.01f);
  };
  SpectrumConfig hub;  // as the displays run it
  hub.peakHold = true;
  check("the displays'", hub);
  SpectrumConfig c = hub;
  c.holdSeconds = 0.1f;  // (the peaks fall within the programme)
  c.average = true;
  c.averageSeconds = 1.0f;
  check("average, short hold", c);
  for (const float oct : {1.0f / 24.0f, 1.0f / 6.0f, 1.0f / 3.0f}) {
    c = hub;
    c.smoothingOct = oct;
    check("smoothing", c);
  }
  c = hub;
  c.sharpLows = false;
  check("one window", c);
  for (const uint32_t points : {2u, 7u, 333u, 2049u}) {  // not a multiple of 8; wide points in the lows; dense ones to the top
    c = hub;
    c.points = points;
    check("points", c);
  }
  for (const pq::dsp::FreqScale scale : {pq::dsp::FreqScale::Mel, pq::dsp::FreqScale::Linear}) {
    c = hub;
    c.scale = scale;
    c.fMin = 0.0f;
    check("scale", c);
  }
  c = hub;
  c.tiltDbPerOct = 0.0f;
  c.floorDb = -90.0f;
  c.fftSize = 4096;
  c.sampleRate = 44100.0;
  check("4096, another floor and rate", c);
}

TEST_CASE("OPT F2 spectrum: the long window stops at the last bin that is read, and its points read the same") {
  // Axes that end or begin inside the crossover, or above it (no point reads the long window at all).
  for (const std::pair<float, float> axis : {std::pair{10.0f, 22000.0f}, std::pair{20.0f, 500.0f}, std::pair{300.0f, 720.0f}, std::pair{1000.0f, 20000.0f}})
    for (const float oct : {0.0f, 1.0f / 3.0f})
      for (const uint32_t points : {64u, 1024u}) {
        SpectrumConfig c;
        c.fMin = axis.first;
        c.fMax = axis.second;
        c.smoothingOct = oct;
        c.points = points;
        INFO("axis " << c.fMin << " to " << c.fMax << " Hz, smoothing " << c.smoothingOct << ", points " << c.points);
        const Apart d = apart(c);
        CHECK(d.readingLow <= 0.01f);
        CHECK(d.reading <= 0.01f);
      }
  // The transform's part of it: the first bins alone, the rest untouched.
  RealFft f(2048);
  const auto x = sine(440.0, 0.5, 48000.0, 2048);
  std::vector<float> all(1025), some(1025, -1.0f);
  f.power(x.data(), all.data());
  f.power(x.data(), some.data(), 100);
  CHECK(std::equal(all.begin(), all.begin() + 100, some.begin()));
  CHECK(std::all_of(some.begin() + 100, some.end(), [](float v) { return v == -1.0f; }));
}
