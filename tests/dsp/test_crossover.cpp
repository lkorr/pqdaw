// MB.1: the `crossover` atom (pq/dsp/crossover.h, kernels_crossover.cpp), run on its own state block:
//   sum        the bands sum to an allpass: |Σ H_b| flat to ±0.01 dB over 20 Hz … 20 kHz, every slope, 2 … 5 bands;
//              at 6 dB/oct the sum is the input to 1e-6
//   points     each band at its crossovers: −6.02 dB (LR4, LR2), −3.01 dB (one-pole)
//   slopes     far from the crossovers a band falls 24 / 12 / 6 dB per octave
//   clamp      the frequencies ≥ 1/6 octave apart in 20 Hz … 20 kHz, NaN → the default, in the kernel
//   moving     frequencies swept at audio rate, jumping, non-finite: no NaN or blow-up; block splits give the same bits
//   unused     the pairs past `bands` are 0; silence decays and flushes; RtScope
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <numbers>
#include <random>
#include <string>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/core/alloc_trap.h"
#include "pq/dsp/atom_state.h"
#include "pq/dsp/atoms.h"
#include "pq/dsp/crossover.h"
#include "pq/dsp/kernel.h"

using namespace pq::dsp;

namespace {

constexpr double kRate = 48000.0;

struct Split {
  pq::AlignedBuffer<float> state;
  KernelFn fn = nullptr;
  float bands, slope;
  explicit Split(uint32_t b, float s, double rate = kRate) : bands(static_cast<float>(b)), slope(s) {
    StateInit init;
    init.sampleRate = rate;
    state = pq::AlignedBuffer<float>(stateBytes(Atom::Crossover, init) / sizeof(float));
    initState(Atom::Crossover, state.data(), init);
    fn = findKernel(Atom::Crossover, 1, kernelInfo(Atom::Crossover).splRequired);
    REQUIRE(fn != nullptr);
  }
  // The ten outputs over the input pair; f[c] the frequency inputs (one per frame).
  std::vector<std::vector<float>> run(const std::vector<float>& l, const std::vector<float>& r,
                                      const std::vector<std::vector<float>>& f, std::vector<uint32_t> blocks = {128, 31, 500, 1, 64}) {
    const size_t n = l.size();
    std::vector<std::vector<float>> o(10, std::vector<float>(n, -7.0f));
    size_t pos = 0;
    for (size_t k = 0; pos < n; ++k) {
      const auto len = static_cast<uint32_t>(std::min<size_t>(blocks[k % blocks.size()], n - pos));
      const float* ins[8] = {l.data() + pos, r.data() + pos, &bands, &slope, f[0].data() + pos, f[1].data() + pos,
                             f[2].data() + pos, f[3].data() + pos};
      float* outs[10];
      for (int b = 0; b < 10; ++b) outs[b] = o[static_cast<size_t>(b)].data() + pos;
      fn(KernelArgs{ins, outs, state.data(), nullptr, len, 8, 10, kernelInfo(Atom::Crossover).splRequired});
      pos += len;
    }
    return o;
  }
};

std::vector<std::vector<float>> constFreqs(size_t n, uint32_t bands) {
  std::vector<std::vector<float>> f(4, std::vector<float>(n, 1000.0f));
  for (uint32_t c = 0; c + 1 < bands; ++c) std::fill(f[c].begin(), f[c].end(), static_cast<float>(crossoverDefaultHz(bands, c)));
  return f;
}

// The response of an impulse response at `hz`.
std::complex<double> at(const std::vector<double>& h, double hz) {
  const double w = 2.0 * std::numbers::pi * hz / kRate;
  std::complex<double> s{};
  for (size_t n = 0; n < h.size(); ++n) s += h[n] * std::polar(1.0, -w * static_cast<double>(n));
  return s;
}
double db(std::complex<double> z) { return 20.0 * std::log10(std::abs(z)); }

std::vector<double> logFreqs(int count) {
  std::vector<double> f;
  for (int i = 0; i < count; ++i) f.push_back(20.0 * std::pow(1000.0, static_cast<double>(i) / (count - 1)));
  return f;
}

constexpr size_t kIr = 1 << 15;

// Per band its impulse responses (left; the right channel gets the impulse too and must match).
std::vector<std::vector<double>> bandIrs(uint32_t bands, float slope) {
  Split s(bands, slope);
  std::vector<float> x(kIr, 0.0f);
  x[0] = 1.0f;
  const auto o = s.run(x, x, constFreqs(kIr, bands));
  std::vector<std::vector<double>> h(bands, std::vector<double>(kIr));
  for (uint32_t b = 0; b < bands; ++b)
    for (size_t i = 0; i < kIr; ++i) {
      h[b][i] = o[2 * b][i];
      REQUIRE(o[2 * b][i] == o[2 * b + 1][i]);  // L and R alike
    }
  return h;
}

}  // namespace

TEST_CASE("MB.1 crossover: the bands sum flat (±0.01 dB, 20 Hz … 20 kHz) at every slope and band count; 6 dB sums to x") {
  for (const float slope : {6.0f, 12.0f, 24.0f})
    for (uint32_t bands = 2; bands <= 5; ++bands) {
      const auto h = bandIrs(bands, slope);
      std::vector<double> sum(kIr, 0.0);
      for (const auto& b : h)
        for (size_t i = 0; i < kIr; ++i) sum[i] += b[i];
      double worst = 0.0;
      for (const double f : logFreqs(61)) worst = std::max(worst, std::fabs(db(at(sum, f))));
      CHECK_MESSAGE(worst < 0.01, slope << " dB/oct, " << bands << " bands: " << worst << " dB");
    }
  // 6 dB/oct: the sum is the input (noise, every band count), sample by sample.
  std::mt19937 rng(5);
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  std::vector<float> l(20000), r(20000);
  for (size_t i = 0; i < l.size(); ++i) l[i] = u(rng), r[i] = u(rng);
  for (uint32_t bands = 2; bands <= 5; ++bands) {
    Split s(bands, 6.0f);
    const auto o = s.run(l, r, constFreqs(l.size(), bands));
    double worst = 0.0;
    for (size_t i = 0; i < l.size(); ++i) {
      double sl = 0.0, sr = 0.0;
      for (uint32_t b = 0; b < bands; ++b) sl += o[2 * b][i], sr += o[2 * b + 1][i];
      worst = std::max({worst, std::fabs(sl - l[i]), std::fabs(sr - r[i])});
    }
    CHECK_MESSAGE(worst <= 1e-6, bands << " bands: " << worst);
  }
}

TEST_CASE("MB.1 crossover: each band is −6 dB (LR4, LR2) / −3 dB (6 dB) at its crossovers; the slopes") {
  for (const float slope : {6.0f, 12.0f, 24.0f}) {
    const double point = slope == 6.0f ? -3.0103 : -6.0206;
    for (uint32_t bands = 2; bands <= 5; ++bands) {
      const auto h = bandIrs(bands, slope);
      for (uint32_t c = 0; c + 1 < bands; ++c) {
        const double fc = crossoverDefaultHz(bands, c);
        // Two bands: exactly; more: the other crossovers (≥ 1.9 octaves away at the defaults) leak a little into the
        // point — little at 24 dB/oct, more at the shallow slopes (LR2 a quarter of the way off: −0.53 dB per neighbour).
        const double tol = bands == 2 ? 0.002 : slope == 24.0f ? 0.12 : 1.2;
        CHECK_MESSAGE(std::fabs(db(at(h[c], fc)) - point) < tol, slope << "/" << bands << " band " << c << " at " << fc << ": " << db(at(h[c], fc)));
        CHECK_MESSAGE(std::fabs(db(at(h[c + 1], fc)) - point) < tol, slope << "/" << bands << " band " << c + 1 << " at " << fc << ": " << db(at(h[c + 1], fc)));
      }
    }
    // Two bands at other frequencies: the point exactly.
    for (const double fc : {40.0, 2500.0, 12000.0}) {
      Split sp(2, slope);
      std::vector<float> x(kIr, 0.0f);
      x[0] = 1.0f;
      std::vector<std::vector<float>> fr(4, std::vector<float>(kIr, static_cast<float>(fc)));
      const auto o = sp.run(x, x, fr);
      std::vector<double> lo(o[0].begin(), o[0].end()), hi(o[2].begin(), o[2].end());
      CHECK_MESSAGE(std::fabs(db(at(lo, fc)) - point) < 0.002, slope << " at " << fc << ": " << db(at(lo, fc)));
      CHECK_MESSAGE(std::fabs(db(at(hi, fc)) - point) < 0.002, slope << " at " << fc << ": " << db(at(hi, fc)));
    }
    // The slope: two bands at 500 Hz, the low band over 2 → 4 kHz, the high band over 31.25 → 62.5 Hz (the bilinear
    // warp adds a little at the top).
    const auto h = bandIrs(2, slope);
    const double expect = slope;
    CHECK(std::fabs((db(at(h[0], 2000.0)) - db(at(h[0], 4000.0))) - expect) < 1.0);
    CHECK(std::fabs((db(at(h[1], 62.5)) - db(at(h[1], 31.25))) - expect) < 0.3);
  }
}

TEST_CASE("MB.1 crossover: the frequencies are clamped in the kernel (20 Hz … 20 kHz, 1/6 octave apart, NaN: default)") {
  double f[4] = {5.0, 6.0, 30000.0, std::nan("")};
  crossoverClamp(f, 5, kRate);
  CHECK(f[0] == doctest::Approx(20.0));
  CHECK(f[1] == doctest::Approx(20.0 * kCrossoverSpacing));
  CHECK(f[3] == doctest::Approx(20000.0));  // NaN → 5 kHz (the default), then pushed up past f[2] and capped
  CHECK(f[2] == doctest::Approx(f[3] / kCrossoverSpacing));
  double d[2] = {100.0, std::nan("")};
  crossoverClamp(d, 3, kRate);
  CHECK(d[1] == doctest::Approx(2000.0));  // the 3-band default
  double g[2] = {1000.0, 1001.0};
  crossoverClamp(g, 3, kRate);
  CHECK(g[0] == doctest::Approx(1000.0));
  CHECK(g[1] == doctest::Approx(1000.0 * kCrossoverSpacing));
  double top[2] = {19990.0, 20000.0};
  crossoverClamp(top, 3, kRate);
  CHECK(top[1] == doctest::Approx(20000.0));
  CHECK(top[0] == doctest::Approx(20000.0 / kCrossoverSpacing));
  // The kernel applies it: two crossovers given equal read as 1/6 octave apart (the sum still flat: an allpass).
  Split s(3, 24.0f);
  std::vector<float> x(kIr, 0.0f);
  x[0] = 1.0f;
  std::vector<std::vector<float>> fr(4, std::vector<float>(kIr, 1000.0f));
  const auto o = s.run(x, x, fr);
  std::vector<double> sum(kIr, 0.0), mid(kIr);
  for (size_t i = 0; i < kIr; ++i) sum[i] = static_cast<double>(o[0][i]) + o[2][i] + o[4][i], mid[i] = o[2][i];
  for (const double hz : logFreqs(31)) CHECK(std::fabs(db(at(sum, hz))) < 0.01);
  CHECK(db(at(mid, 1000.0 * std::sqrt(kCrossoverSpacing))) > -15.0);  // a narrow band, not nothing
}

TEST_CASE("MB.1 crossover: audio-rate frequency moves, jumps and non-finite inputs stay finite and bounded") {
  constexpr size_t n = 96000;
  std::mt19937 rng(9);
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  std::vector<float> l(n), r(n);
  for (size_t i = 0; i < n; ++i) l[i] = u(rng), r[i] = 0.5f * std::sin(0.01f * static_cast<float>(i));
  std::vector<std::vector<float>> f(4, std::vector<float>(n));
  for (size_t i = 0; i < n; ++i) {
    const double t = static_cast<double>(i) / kRate;
    f[0][i] = static_cast<float>(300.0 * std::pow(2.0, 4.0 * std::sin(2.0 * std::numbers::pi * 2000.0 * t)));  // audio rate
    f[1][i] = (i / 37) % 2 ? 50.0f : 15000.0f;                                                                // jumps
    f[2][i] = i % 1000 == 0 ? std::nanf("") : i % 777 == 0 ? INFINITY : i % 555 == 0 ? -3.0f : 2000.0f;      // garbage
    f[3][i] = static_cast<float>(20.0 + 30000.0 * std::fabs(std::sin(0.37 * static_cast<double>(i))));
  }
  for (const float slope : {6.0f, 12.0f, 24.0f})
    for (uint32_t bands = 2; bands <= 5; ++bands) {
      Split s(bands, slope);
      const auto o = s.run(l, r, f);
      float peak = 0.0f;
      bool finite = true;
      for (uint32_t b = 0; b < 2 * bands; ++b)
        for (const float v : o[b]) finite = finite && std::isfinite(v), peak = std::max(peak, std::fabs(v));
      CHECK_MESSAGE(finite, slope << "/" << bands);
      CHECK_MESSAGE(peak < 20.0f, slope << "/" << bands << ": " << peak);
      // The same input split into other blocks gives the same bits.
      Split t(bands, slope);
      const auto p = t.run(l, r, f, {7, 64, 1, 256, 3});
      bool same = true;
      for (uint32_t b = 0; b < 10; ++b) same = same && o[b] == p[b];
      CHECK_MESSAGE(same, slope << "/" << bands);
    }
}

TEST_CASE("MB.1 crossover: the pairs past `bands` are 0; silence decays and flushes; a new band count starts at rest") {
  std::vector<float> l(4800), r(4800);
  for (size_t i = 0; i < l.size(); ++i) l[i] = std::sin(0.05f * static_cast<float>(i)), r[i] = -l[i];
  Split s(3, 24.0f);
  const auto o = s.run(l, r, constFreqs(l.size(), 3));
  for (uint32_t b = 6; b < 10; ++b)
    for (const float v : o[b]) REQUIRE(v == 0.0f);
  CHECK_FALSE(decayStateSmall(Atom::Crossover, s.state.data(), 1e-6f));
  std::vector<float> zero(48000, 0.0f);
  (void)s.run(zero, zero, constFreqs(zero.size(), 3));
  CHECK(decayStateSmall(Atom::Crossover, s.state.data(), 1e-6f));
  CHECK(decayStateFlush(Atom::Crossover, s.state.data()));
  const auto z = s.run(std::vector<float>(256, 0.0f), std::vector<float>(256, 0.0f), constFreqs(256, 3));
  for (const auto& b : z)
    for (const float v : b) REQUIRE(v == 0.0f);
  // Another band count on the same state: the sections restart at rest (its impulse response is a fresh one's).
  s.bands = 4.0f;
  std::vector<float> x(4096, 0.0f);
  x[0] = 1.0f;
  const auto a = s.run(x, x, constFreqs(x.size(), 4));
  Split fresh(4, 24.0f);
  const auto b = fresh.run(x, x, constFreqs(x.size(), 4));
  for (uint32_t k = 0; k < 10; ++k) CHECK(a[k] == b[k]);
}

TEST_CASE("MB.1 crossover: the kernel allocates nothing (RtScope)") {
  REQUIRE(pq::alloc_trap::installed());
  Split s(5, 24.0f);
  std::vector<float> l(2048), r(2048);
  for (size_t i = 0; i < l.size(); ++i) l[i] = 0.01f * static_cast<float>(i % 7), r[i] = -l[i];
  std::vector<std::vector<float>> f = constFreqs(2048, 5), o(10, std::vector<float>(2048));
  for (size_t i = 0; i < 2048; ++i) f[1][i] = 400.0f + static_cast<float>(i);
  const uint32_t sizes[] = {1, 64, 333, 2048, 17, 2047};
  const uint32_t spl = kernelInfo(Atom::Crossover).splRequired;
  CHECK(pq::alloc_trap::countRtViolations([&] {
          for (uint32_t k = 0; k < 60; ++k) {
            s.slope = k % 3 == 0 ? 6.0f : k % 3 == 1 ? 12.0f : 24.0f;
            s.bands = static_cast<float>(2 + k % 4);
            const float* ins[8] = {l.data(), r.data(), &s.bands, &s.slope, f[0].data(), f[1].data(), f[2].data(), f[3].data()};
            float* outs[10];
            for (int b = 0; b < 10; ++b) outs[b] = o[static_cast<size_t>(b)].data();
            s.fn(KernelArgs{ins, outs, s.state.data(), nullptr, sizes[k % 6], 8, 10, spl});
            (void)decayStateSmall(Atom::Crossover, s.state.data(), 1e-6f);
          }
          (void)decayStateFlush(Atom::Crossover, s.state.data());
        }) == 0);
}

// AU.1: one NaN / inf input sample used to latch the sections' states for good (every band NaN until a reset); now
// the states go back to 0 at the end of the call, as the SVF's do.
TEST_CASE("MB.1 crossover: a NaN or inf input does not latch the tree (AU.1)") {
  constexpr size_t n = 4096;
  for (const float bad : {std::nanf(""), INFINITY})
    for (const float slope : {6.0f, 12.0f, 24.0f}) {
      Split s(3, slope);
      std::vector<float> l(n), r(n);
      for (size_t i = 0; i < n; ++i) l[i] = r[i] = 0.5f * std::sin(0.05f * static_cast<float>(i));
      l[100] = bad;
      const auto o = s.run(l, r, constFreqs(n, 3), {256});
      bool finite = true;
      for (uint32_t b = 0; b < 6; ++b)
        for (size_t i = 512; i < n; ++i) finite = finite && std::isfinite(o[b][i]);
      CHECK_MESSAGE(finite, slope);
    }
}
