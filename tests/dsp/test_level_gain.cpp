// MC.1: the `level_gain` atom (pq/dsp/level_gain.h, kernels_level_gain.cpp), run on its own state block, against the formulas
// written again here in double precision:
//   law       a held level in: the gain is Amount · (Above Ratio · knee(L − Above) + Below Ratio · knee(Below − L)), Peak and RMS;
//             a sine's RMS level; a stage lifts at most 36 dB and nothing under −100 dB
//   times     63 % of a step after Attack, 37 % left after Release; the lower stage takes Attack when the band gets louder
//   the rest  slopes of 0: bit for bit the input times Input; any split of the frames gives the same bits; the louder channel
//             counts; silence decays and flushes; a NaN does not stay; RtScope
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
#include <random>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/core/alloc_trap.h"
#include "pq/dsp/atom_state.h"
#include "pq/dsp/atoms.h"
#include "pq/dsp/kernel.h"
#include "pq/dsp/level_gain.h"

using namespace pq::dsp;

namespace {

constexpr double kRate = 48000.0;
constexpr uint32_t kSpl = 0xFFCu;  // everything but the signal is one value

struct Law {
  double input = 0.0, above = -20.0, aboveSlope = 0.0, below = -40.0, belowSlope = 0.0;  // input in dB
  double attack = 0.001, release = 0.001, amount = 1.0, knee = 6.0;
  bool rms = true;
};

struct Band {
  pq::AlignedBuffer<float> state;
  KernelFn fn = nullptr;
  std::array<pq::AlignedBuffer<float>, 10> held;
  std::vector<float> l, r, level, change;  // the outputs so far
  explicit Band(const Law& k) {
    StateInit init;
    init.sampleRate = kRate;
    init.lanes = 1;
    state = pq::AlignedBuffer<float>(stateBytes(Atom::LevelGain, init) / sizeof(float));
    initState(Atom::LevelGain, state.data(), init);
    fn = findKernel(Atom::LevelGain, 1, kSpl);
    REQUIRE(fn != nullptr);
    for (auto& h : held) h = pq::AlignedBuffer<float>(8);
    set(k);
  }
  void set(const Law& k) {
    const double v[10] = {std::pow(10.0, k.input / 20.0), k.above, k.aboveSlope, k.below, k.belowSlope,
                          k.attack * kRate, k.release * kRate, k.amount, k.knee, k.rms ? 1.0 : 0.0};
    for (size_t i = 0; i < held.size(); ++i)
      for (size_t j = 0; j < 8; ++j) held[i][j] = static_cast<float>(v[i]);
  }
  void call(const float* xl, const float* xr, float* const* out, uint32_t n) const noexcept {
    const float* ins[12] = {xl, xr};
    for (size_t i = 0; i < held.size(); ++i) ins[2 + i] = held[i].data();
    fn(KernelArgs{ins, out, const_cast<float*>(state.data()), nullptr, n, 12, 4, kSpl});
  }
  void run(const std::vector<float>& xl, const std::vector<float>& xr, const std::vector<uint32_t>& blocks = {64}) {
    size_t pos = 0;
    pq::AlignedBuffer<float> a(4096), b(4096), o0(4096), o1(4096), o2(4096), o3(4096);
    for (size_t k = 0; pos < xl.size(); ++k) {
      const auto n = static_cast<uint32_t>(std::min<size_t>(blocks[k % blocks.size()], xl.size() - pos));
      std::copy_n(xl.data() + pos, n, a.data());
      std::copy_n(xr.data() + pos, n, b.data());
      float* out[4] = {o0.data(), o1.data(), o2.data(), o3.data()};
      call(a.data(), b.data(), out, n);
      l.insert(l.end(), o0.data(), o0.data() + n);
      r.insert(r.end(), o1.data(), o1.data() + n);
      level.insert(level.end(), o2.data(), o2.data() + n);
      change.insert(change.end(), o3.data(), o3.data() + n);
      pos += n;
    }
  }
};

double amp(double dB) { return std::pow(10.0, dB / 20.0); }
std::vector<float> held(double a, size_t n) { return std::vector<float>(n, static_cast<float>(a)); }

// The law, on its own: the knee as a parabola between its two straight parts.
double kneed(double over, double width) {
  if (over >= 0.5 * width) return over;
  if (over <= -0.5 * width) return 0.0;
  return (over + 0.5 * width) * (over + 0.5 * width) / (2.0 * width);
}
double lawDb(const Law& k, double levelDb) {
  const double there = std::clamp((levelDb + 100.0) / 20.0, 0.0, 1.0);
  const double a = std::clamp(k.aboveSlope * kneed(levelDb - k.above, k.knee), -70.0, 36.0) * there;
  const double b = std::clamp(k.belowSlope * kneed(k.below - levelDb, k.knee), -70.0, 36.0) * there;
  return std::clamp(k.amount * (a + b), -70.0, 36.0);
}

}  // namespace

TEST_CASE("MC.1 level_gain: a held level is moved by the law of both stages, Peak and RMS") {
  const Law laws[] = {
      {5.2, -30.25, -0.985, -41.75, 0.76, 0.001, 0.001, 1.0, 6.0, true},   // OTT's middle band
      {0.0, -24.25, -0.845, -29.25, 1.0, 0.001, 0.001, 1.0, 6.0, true},    // Flatline's upper band
      {0.0, -30.0, -0.5, -80.0, 0.0, 0.001, 0.001, 0.5, 0.0, false},       // 2 : 1 with a hard knee, half of it
      {-3.0, 0.0, 0.0, -45.0, -2.0, 0.001, 0.001, 1.0, 6.0, false},        // a gate
      {0.0, -30.0, 0.5, -50.0, 0.0, 0.001, 0.001, 1.0, 12.0, true},        // expanded upwards
  };
  double worst = 0.0;
  for (const Law& k : laws)
    for (double in = -96.0; in <= 0.0; in += 3.0) {
      Band b(k);
      const size_t n = 12000;
      b.run(held(amp(in), n), held(0.25 * amp(in), n));
      const double level = in + k.input, want = lawDb(k, level);
      const double got = 20.0 * std::log10(static_cast<double>(b.l.back())) - level;
      CAPTURE(k.above);
      CAPTURE(in);
      worst = std::max(worst, std::fabs(got - want));
      CHECK(std::fabs(got - want) < 0.05);
      CHECK(std::fabs(b.change.back() - want) < 0.05);
      CHECK(20.0 * std::log10(static_cast<double>(b.level.back())) == doctest::Approx(level).epsilon(0.001));
      CHECK(b.r.back() == doctest::Approx(0.25 * b.l.back()));
    }
  MESSAGE("largest difference from the law: " << worst << " dB");
}

TEST_CASE("MC.1 level_gain: RMS hears a sine 3.01 dB under its peak") {
  const Law k{0.0, -30.0, -1.0, -80.0, 0.0, 0.05, 0.05};
  Band b(k);
  std::vector<float> x(48000);
  for (size_t i = 0; i < x.size(); ++i) x[i] = static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * 1000.0 * static_cast<double>(i) / kRate));
  b.run(x, x);
  const double level = 20.0 * std::log10(0.5) - 3.0103;
  CHECK(b.change.back() == doctest::Approx(lawDb(k, level)).epsilon(0.01));
}

TEST_CASE("MC.1 level_gain: a stage lifts at most 36 dB, and what is under -100 dB not at all") {
  Law k{0.0, 0.0, 0.0, 0.0, 1.0};
  for (const auto& [in, want] : {std::pair{-60.0, 36.0}, std::pair{-30.0, 30.0}, std::pair{-90.0, 18.0}, std::pair{-101.0, 0.0}, std::pair{-130.0, 0.0}}) {
    Band b(k);
    b.run(held(amp(in), 12000), held(amp(in), 12000));
    CAPTURE(in);
    CHECK(b.change.back() == doctest::Approx(want).epsilon(0.005).scale(1.0));
  }
}

TEST_CASE("MC.1 level_gain: Attack and Release are the followers' time constants, the lower stage's the other way round") {
  // Each step begins on a control step; what `change` shows is up to one step (8 frames) old: 1.7 % of a time of 480 frames.
  const size_t at = 24000, attack = 480, release = 4800;
  std::vector<float> x = held(amp(-40.0), at);
  const std::vector<float> loud = held(amp(-20.0), at), quiet = held(amp(-40.0), at);
  x.insert(x.end(), loud.begin(), loud.end());
  x.insert(x.end(), quiet.begin(), quiet.end());
  auto changeAt = [&](const Law& k, size_t i) {
    Band b(k);
    b.run(x, x);
    return static_cast<double>(b.change[i]);
  };
  const double e = std::exp(-1.0);
  // Above −30 dB, a limiter: 10 dB at −20 dB.
  const Law up{0.0, -30.0, -1.0, -80.0, 0.0, 0.010, 0.100, 1.0, 0.0, false};
  CHECK(changeAt(up, at + attack) == doctest::Approx(-10.0 * (1.0 - e)).epsilon(0.02));
  CHECK(changeAt(up, 2 * at - 1) == doctest::Approx(-10.0).epsilon(0.005));
  CHECK(changeAt(up, 2 * at + release) == doctest::Approx(-10.0 * e).epsilon(0.02));
  // Below −30 dB, all the way up: 10 dB at −40 dB, gone after Attack when it gets loud, back after Release.
  const Law down{0.0, 0.0, 0.0, -30.0, 1.0, 0.010, 0.100, 1.0, 0.0, false};
  CHECK(changeAt(down, at - 1) == doctest::Approx(10.0).epsilon(0.01));
  CHECK(changeAt(down, at + attack) == doctest::Approx(10.0 * e).epsilon(0.04));
  CHECK(changeAt(down, 2 * at + release) == doctest::Approx(10.0 * (1.0 - e)).epsilon(0.02));
}

TEST_CASE("MC.1 level_gain: with both ratios at 0 the sound is the input times Input, bit for bit; Amount 0 likewise") {
  std::mt19937 rng(5);
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  std::vector<float> l(5000), r(5000);
  for (size_t i = 0; i < l.size(); ++i) l[i] = u(rng), r[i] = u(rng);
  Law k;
  Band a(k);
  a.run(l, r);
  CHECK(a.l == l);
  CHECK(a.r == r);
  k.aboveSlope = -1.0, k.belowSlope = 1.0, k.amount = 0.0, k.input = 6.0;
  Band b(k);
  b.run(l, r);
  const float g = static_cast<float>(amp(6.0));
  for (size_t i = 0; i < l.size(); ++i) REQUIRE(b.l[i] == l[i] * g);
}

TEST_CASE("MC.1 level_gain: any split of the frames gives the same bits") {
  std::mt19937 rng(6);
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  std::vector<float> l(20000), r(20000);
  for (size_t i = 0; i < l.size(); ++i) {
    const auto swell = static_cast<float>(amp(-60.0 * static_cast<double>(i % 3000) / 3000.0));
    l[i] = u(rng) * swell, r[i] = u(rng) * swell;
  }
  for (const bool rms : {false, true}) {
    const Law k{5.2, -30.0, -0.985, -41.0, 0.76, 0.005, 0.05, 1.0, 6.0, rms};
    Band whole(k);
    whole.run(l, r, {64});
    for (const std::vector<uint32_t>& blocks : {std::vector<uint32_t>{1}, std::vector<uint32_t>{7, 13, 1, 64}, std::vector<uint32_t>{256}, std::vector<uint32_t>{3, 8, 5}}) {
      Band b(k);
      b.run(l, r, blocks);
      CHECK(b.l == whole.l);
      CHECK(b.r == whole.r);
      CHECK(b.change == whole.change);
      CHECK(b.level == whole.level);
    }
  }
}

TEST_CASE("MC.1 level_gain: silence decays, flushes to zeros; a NaN and an inf do not stay") {
  const Law k{5.2, -30.0, -0.985, -41.0, 1.0, 0.02, 0.28, 1.0, 6.0, true};
  Band b(k);
  b.run(held(0.5, 24000), held(0.5, 24000));
  CHECK_FALSE(decayStateSmall(Atom::LevelGain, b.state.data(), 9.313225746154785e-10f));
  size_t frames = 0;
  while (!decayStateSmall(Atom::LevelGain, b.state.data(), 9.313225746154785e-10f) && frames < 480000) {
    b.run(held(0.0, 64), held(0.0, 64));
    frames += 64;
  }
  MESSAGE("at rest after " << static_cast<double>(frames) / kRate << " s (Release 0.28 s)");
  CHECK(frames < 4 * 48000);
  decayStateFlush(Atom::LevelGain, b.state.data());
  CHECK(decayStateSmall(Atom::LevelGain, b.state.data(), 0.0f));
  b.l.clear(), b.level.clear(), b.change.clear();
  b.run(held(0.0, 100), held(0.0, 100));
  for (size_t i = 0; i < 100; ++i) {
    REQUIRE(b.l[i] == 0.0f);
    REQUIRE(b.level[i] == 0.0f);
    REQUIRE(b.change[i] == 0.0f);
  }
  for (const float bad : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), 1e30f}) {
    Band c(k), clean(k);
    std::vector<float> x = held(0.5, 96000), y = x;
    x[1000] = bad;
    c.run(x, x);
    clean.run(y, y);
    CHECK(std::isfinite(c.l.back()));
    CHECK(c.change.back() == doctest::Approx(clean.change.back()).epsilon(0.001));
  }
}

TEST_CASE("MC.1 level_gain: allocates nothing on the audio thread") {
  Band b(Law{5.2, -30.0, -0.985, -41.0, 0.76});
  pq::AlignedBuffer<float> x(128), o0(128), o1(128), o2(128), o3(128);
  std::fill_n(x.data(), 128, 0.3f);
  float* out[4] = {o0.data(), o1.data(), o2.data(), o3.data()};
  const uint64_t before = pq::alloc_trap::violationCount();
  {
    pq::RtScope rt;
    for (uint32_t n = 1; n <= 128; ++n) b.call(x.data(), x.data(), out, n);
  }
  CHECK(pq::alloc_trap::violationCount() == before);
}
