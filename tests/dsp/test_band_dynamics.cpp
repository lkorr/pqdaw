// VS.11: the `band_dynamics` atom (pq/dsp/band_dynamics.h, kernels_band_dynamics.cpp), run on its own state block:
//   law        the action is the Compressor's soft knee, limited at |Gain|; the share gives it at the band's own frequency
//   reading    a steady sine of any level, 40 Hz … 9 kHz, is moved by what the law says of the level bandHearsPower gives;
//              its share stands still however fast Attack is (60 Hz with 0.1 ms / 5 ms), so nothing is added to the tone
//   the rest   what sounds outside the band does not make it louder: a bass under it and a hi-hat over it move it by no more than
//              the band's filter lets through of them
//   times      63 % of a step of the action after Attack, 37 % left after Release
//   channels   the louder of the two counts
//   splits     any split of the frames gives the same bits; 8 lanes give each lane's own (to 1e-5)
//   painted    frequency, Q, Gain and Threshold that move every frame (CP.5): the gain of a reference in double precision that
//              takes them anew at every control step, within 0.01 dB; any split gives the same bits there too
//   rest       under the knee and at a Gain of 0 dB the share is 0 exactly; silence decays and flushes; NaN does not stay; RtScope
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/core/alloc_trap.h"
#include "pq/dsp/atom_state.h"
#include "pq/dsp/atoms.h"
#include "pq/dsp/band_dynamics.h"
#include "pq/dsp/kernel.h"

using namespace pq::dsp;

namespace {

constexpr double kRate = 48000.0;

struct Settings {
  double hz = 1000.0, q = 0.70710678118654752, gainDb = -12.0, thresholdDb = -30.0, ratio = 4.0, attack = 0.010, release = 0.100;
  uint32_t mode = 4;  // svf_design.h: 4 bell, 5 low shelf, 6 high shelf
};

struct Ears {
  uint32_t lanes;
  pq::AlignedBuffer<float> state;
  KernelFn fn = nullptr;
  std::array<pq::AlignedBuffer<float>, 8> held;  // cutoff … mode: a value per lane (Spl)
  explicit Ears(const std::vector<Settings>& s) : lanes(static_cast<uint32_t>(s.size())) {
    StateInit init;
    init.sampleRate = kRate;
    init.lanes = lanes;
    state = pq::AlignedBuffer<float>(stateBytes(Atom::BandDynamics, init) / sizeof(float));
    initState(Atom::BandDynamics, state.data(), init);
    fn = findKernel(Atom::BandDynamics, lanes, kSpl);
    REQUIRE(fn != nullptr);
    for (auto& h : held) h = pq::AlignedBuffer<float>(8);
    for (uint32_t v = 0; v < 8; ++v) set(v, s[v % lanes]);
  }
  void set(uint32_t lane, const Settings& k) {
    const double v[8] = {k.hz, k.q, std::pow(10.0, k.gainDb / 20.0), k.thresholdDb, k.ratio, k.attack * kRate, k.release * kRate,
                         static_cast<double>(k.mode)};
    for (size_t i = 0; i < held.size(); ++i) held[i][lane] = static_cast<float>(v[i]);
  }
  // The share over `l`, `r` (lanes interleaved).
  std::vector<float> run(const std::vector<float>& l, const std::vector<float>& r, const std::vector<uint32_t>& blocks = {128}) {
    const size_t n = l.size() / lanes;
    pq::AlignedBuffer<float> a(4096 * lanes), b(4096 * lanes), o(4096 * lanes);
    std::vector<float> out(l.size());
    size_t pos = 0;
    for (size_t k = 0; pos < n; ++k) {
      const auto len = static_cast<uint32_t>(std::min<size_t>(blocks[k % blocks.size()], n - pos));
      std::copy_n(l.data() + pos * lanes, len * lanes, a.data());
      std::copy_n(r.data() + pos * lanes, len * lanes, b.data());
      call(a.data(), b.data(), o.data(), len);
      std::copy_n(o.data(), len * lanes, out.data() + pos * lanes);
      pos += len;
    }
    return out;
  }
  void call(const float* l, const float* r, float* o, uint32_t n) const noexcept {
    const float* ins[10] = {l, r, held[0].data(), held[1].data(), held[2].data(), held[3].data(), held[4].data(), held[5].data(), held[6].data(), held[7].data()};
    float* outs[1] = {o};
    fn(KernelArgs{ins, outs, const_cast<float*>(state.data()), nullptr, n, 10, 1, kSpl});
  }
  static constexpr uint32_t kSpl = 0x3FCu;  // everything but the signal is one value per lane
};

std::vector<float> sine(double hz, double dB, size_t n) {
  std::vector<float> x(n);
  const double a = std::pow(10.0, dB / 20.0), w = 2.0 * std::numbers::pi * hz / kRate;
  for (size_t i = 0; i < n; ++i) x[i] = static_cast<float>(a * std::sin(w * static_cast<double>(i) + 0.3));
  return x;
}

}  // namespace

TEST_CASE("VS.11 band_dynamics: the law is the soft knee, limited at Gain, and the share gives it back") {
  // Under the knee nothing, past it (1 - 1 / Ratio) of what is over Threshold, at most |Gain|.
  CHECK(bandDynamicsActionDb(-33.0, -30.0, 4.0, -12.0) == 0.0);
  CHECK(bandDynamicsActionDb(-30.0, -30.0, 4.0, -12.0) == doctest::Approx(0.75 * 9.0 / 12.0));
  CHECK(bandDynamicsActionDb(-20.0, -30.0, 4.0, -12.0) == doctest::Approx(7.5));
  CHECK(bandDynamicsActionDb(0.0, -30.0, 4.0, -12.0) == 12.0);
  CHECK(bandDynamicsActionDb(0.0, -30.0, 1.0, -12.0) == 0.0);
  CHECK(bandDynamicsActionDb(std::nan(""), -30.0, 4.0, -12.0) == 0.0);
  double last = -1.0;
  for (double level = -40.0; level <= 0.0; level += 0.01) {  // continuous and rising
    const double a = bandDynamicsActionDb(level, -30.0, 4.0, 12.0);
    CHECK(a >= last);
    if (last >= 0.0) CHECK(a - last < 0.0076);
    last = a;
  }
  for (const double gain : {-24.0, -3.0, 5.0, 24.0})
    for (const double action : {0.0, 0.5, 2.9, 5.0, 23.0}) {
      const double s = bandDynamicsShare(action, gain);
      CHECK(s >= 0.0);
      CHECK(s <= 1.0);
      CHECK(bandDynamicsGainDb(s, gain) == doctest::Approx(std::copysign(std::min(action, std::fabs(gain)), gain)).epsilon(1e-9));
    }
  CHECK(bandDynamicsShare(3.0, 0.0) == 0.0);
}

TEST_CASE("VS.11 band_dynamics: a steady sine gives the law's share, and it stands still however fast Attack is") {
  double worst = 0.0, ripple = 0.0;
  for (const uint32_t mode : {4u, 5u, 6u})
    for (const double hz : {40.0, 60.0, 1000.0, 9000.0})
      for (const double off : {0.7, 1.0, 1.6})
        for (const double level : {-29.0, -20.0, -3.0}) {
          CAPTURE(mode);
          CAPTURE(hz);
          CAPTURE(off);
          CAPTURE(level);
          Settings k;
          k.mode = mode;
          k.hz = std::min(hz * off, 18000.0);
          k.gainDb = -24.0;
          k.attack = 0.0001;
          k.release = 0.005;
          Ears e({k});
          const std::vector<float> x = sine(hz, level, 48000), s = e.run(x, x);
          const auto [lo, hi] = std::minmax_element(s.begin() + 24000, s.end());
          const double heard = level + 10.0 * std::log10(bandHearsPower(bandHears(mode), hz, k.hz, k.q, kRate));
          const double want = bandDynamicsActionDb(heard, k.thresholdDb, k.ratio, k.gainDb);
          worst = std::max(worst, std::fabs(-bandDynamicsGainDb(*hi, k.gainDb) - want));
          ripple = std::max(ripple, static_cast<double>(*hi) - *lo);
        }
  MESSAGE("largest distance from the law " << worst << " dB, largest ripple of the share " << ripple);
  CHECK(worst < 0.2);
  CHECK(ripple < 2e-3);
}

TEST_CASE("VS.11 band_dynamics: a bass under the band and a hi-hat over it are heard as the band's filter lets them through") {
  struct Part {
    double hz, level;
  };
  struct Case {
    double hz, q;
    std::vector<Part> parts;
    uint32_t mode = 4;
  };
  const std::vector<Case> all{{3000.0, 1.0, {{3000.0, -40.0}, {60.0, -6.0}}},
                              {3000.0, 4.0, {{3000.0, -40.0}, {60.0, -6.0}}},
                              {8000.0, 1.0, {{8000.0, -40.0}, {60.0, -6.0}}},
                              {100.0, 1.0, {{100.0, -40.0}, {5000.0, -10.0}}},
                              {1000.0, 1.0, {{60.0, -6.0}, {12000.0, -20.0}}},
                              {200.0, 0.7, {{60.0, -40.0}, {9000.0, -6.0}}, 5},
                              {5000.0, 0.7, {{9000.0, -40.0}, {60.0, -6.0}}, 6}};
  for (const Case& c : all) {
    CAPTURE(c.hz);
    CAPTURE(c.q);
    Settings k;
    k.hz = c.hz;
    k.q = c.q;
    k.mode = c.mode;
    k.gainDb = -60.0;
    k.thresholdDb = -80.0;
    k.attack = 0.001;
    std::vector<float> x(48000, 0.0f);
    double most = 0.0, one = 0.0;  // the peak behind the band's filter is never over the sum of its parts', nor under the largest one's
    for (const Part& p : c.parts) {
      const std::vector<float> tone = sine(p.hz, p.level, x.size());
      for (size_t i = 0; i < x.size(); ++i) x[i] += tone[i];
      const double peak = std::pow(10.0, p.level / 20.0) * std::sqrt(bandHearsPower(bandHears(c.mode), p.hz, c.hz, c.q, kRate));
      most += peak, one = std::max(one, peak);
    }
    Ears e({k});
    const std::vector<float> s = e.run(x, x);
    const double does = -bandDynamicsGainDb(*std::max_element(s.begin() + 24000, s.end()), k.gainDb);
    CHECK(does < bandDynamicsActionDb(20.0 * std::log10(most), k.thresholdDb, k.ratio, k.gainDb) + 0.1);
    CHECK(does > bandDynamicsActionDb(20.0 * std::log10(one), k.thresholdDb, k.ratio, k.gainDb) - 0.5);
  }
}

TEST_CASE("VS.11 band_dynamics: Attack and Release are the 63 % times of the action") {
  for (const double t : {0.005, 0.02, 0.1}) {
    CAPTURE(t);
    Settings k;
    k.gainDb = -24.0;
    k.thresholdDb = -24.0;
    k.ratio = 100.0;
    k.q = 0.3;  // (a wide band: its own filter's time does not count)
    k.attack = t;
    k.release = 2.0 * t;
    Ears e({k});
    std::vector<float> x = sine(1000.0, -10.0, 120000);
    for (size_t i = 0; i < x.size(); ++i)
      if (i < 24000 || i >= 72000) x[i] *= 0.00316f;
    const std::vector<float> s = e.run(x, x);
    auto action = [&](size_t i) { return -bandDynamicsGainDb(s[i], k.gainDb); };
    const double full = action(71999);
    size_t up = 24000, down = 72000;
    while (action(up) < 0.632 * full) ++up;
    while (action(down) > 0.368 * full) ++down;
    CHECK(static_cast<double>(up - 24000) / kRate == doctest::Approx(k.attack).epsilon(0.05));
    CHECK(static_cast<double>(down - 72000) / kRate == doctest::Approx(k.release).epsilon(0.05));
  }
}

TEST_CASE("VS.11 band_dynamics: the louder channel counts; any split of the frames gives the same bits; 8 lanes are 8 bands") {
  const std::vector<float> loud = sine(210.0, -10.0, 9600), soft = sine(180.0, -40.0, 9600);
  for (const uint32_t mode : {4u, 5u, 6u}) {
    CAPTURE(mode);
    Settings k;
    k.mode = mode;
    k.hz = 200.0;
    Ears a({k}), b({k}), c({k}), d({k}), e({k});
    const std::vector<float> one = a.run(loud, soft);
    CHECK(one == b.run(loud, soft, {1}));
    CHECK(one == c.run(loud, soft, {37, 8, 500, 3}));
    CHECK(one == d.run(soft, loud));
    CHECK(one != e.run(soft, soft));
    std::vector<Settings> eight(8, k);
    for (uint32_t v = 0; v < 8; ++v) eight[v].hz = 120.0 + 40.0 * v, eight[v].gainDb = v % 2 == 0 ? -12.0 : 9.0, eight[v].thresholdDb = -36.0 + v;
    Ears many(eight);
    std::vector<float> l(loud.size() * 8), r(loud.size() * 8);
    for (size_t i = 0; i < l.size(); ++i) l[i] = loud[i / 8] * (1.0f - 0.1f * static_cast<float>(i % 8)), r[i] = soft[i / 8];
    const std::vector<float> all = many.run(l, r, {128, 31});
    for (uint32_t v = 0; v < 8; ++v) {
      CAPTURE(v);
      Ears alone({eight[v]});
      std::vector<float> x(loud.size());
      for (size_t i = 0; i < x.size(); ++i) x[i] = loud[i] * (1.0f - 0.1f * static_cast<float>(v));
      const std::vector<float> s = alone.run(x, soft);
      float most = 0.0f;
      for (size_t i = 0; i < s.size(); ++i) most = std::max(most, std::fabs(s[i] - all[i * 8 + v]));
      CHECK(most < 1e-5f);
    }
  }
}

namespace {
// Inputs that move every frame, one lane's: strokes drawn from point to point, 0.05 s apart.
struct Painted {
  std::vector<float> l, r, in[4];  // in: cutoff, q, gain, threshold
  Painted(size_t n, uint32_t seed) : l(n), r(n) {
    for (auto& v : in) v.resize(n);
    const auto knot = [&](uint32_t which, size_t k) {  // 0 ... 1
      const double z = std::sin(12.9898 * static_cast<double>(k + 1) + 78.233 * which + 3.1 * seed) * 43758.5453;
      return z - std::floor(z);
    };
    for (size_t i = 0; i < n; ++i) {
      const double t = static_cast<double>(i) / kRate, at = t / 0.05, w = at - std::floor(at);
      double u[4];
      for (uint32_t k = 0; k < 4; ++k) u[k] = (1.0 - w) * knot(k, static_cast<size_t>(at)) + w * knot(k, static_cast<size_t>(at) + 1);
      in[0][i] = static_cast<float>(40.0 + 9000.0 * u[0] * u[0] * u[0]);
      in[1][i] = static_cast<float>(0.3 + 12.0 * u[1] * u[1]);
      in[2][i] = static_cast<float>(std::pow(10.0, (48.0 * u[2] - 24.0) / 20.0));
      in[3][i] = static_cast<float>(-50.0 + 30.0 * u[3]);
      const double burst = std::exp(-9.0 * std::fmod(t + 0.05 * seed, 0.3));
      l[i] = static_cast<float>(0.6 * burst * std::sin(1382.0 * t) + 0.2 * std::sin(9100.0 * t));
      r[i] = static_cast<float>(0.5 * burst * std::sin(5520.0 * t + 1.0));
    }
  }
};
// The header's text in double precision, one lane: the share at the end of every control step.
std::vector<double> reference(const Painted& p, uint32_t mode, double ratio, double attack, double release) {
  const BandHears band = bandHears(mode);
  constexpr uint32_t kStep = kBandDynamicsStep;
  double g = 0.0, k = 0.0, hold[kBandDynamicsHolds + 1] = {}, holdAt = 0.0, env = 0.0, peak = 0.0, s1[2] = {}, s2[2] = {};
  const auto design = [&](size_t i) {
    g = std::tan(std::numbers::pi * std::clamp(static_cast<double>(p.in[0][i]), 1e-3, 0.49 * kRate) / kRate);
    k = 1.0 / (band == BandHears::Bell ? std::clamp(static_cast<double>(p.in[1][i]), 0.01, 100.0) : std::numbers::sqrt2 / 2.0);
  };
  design(0);
  std::vector<double> out;
  for (size_t i = 0; i < p.l.size(); ++i) {
    for (uint32_t c = 0; c < 2; ++c) {
      const double x = static_cast<double>((c == 0 ? p.l : p.r)[i]);
      const double hp = (x - (g + k) * s1[c] - s2[c]) / (1.0 + g * (g + k)), bp = g * hp + s1[c], lp = g * bp + s2[c];
      s1[c] = g * hp + bp, s2[c] = g * bp + lp;
      const double heard = band == BandHears::Low ? lp : band == BandHears::High ? hp : k * bp;
      peak = std::max(peak, heard * heard);
    }
    if (i % kStep != kStep - 1) continue;
    design(i);
    const double steps = std::ceil(bandDynamicsHoldSeconds(band, static_cast<double>(p.in[0][i])) * kRate / (kBandDynamicsHolds * kStep) - 1e-6);
    double top = *std::max_element(std::begin(hold), std::end(hold));
    if (peak >= top) std::fill(std::begin(hold) + 1, std::end(hold), 0.0), holdAt = 0.0;
    hold[0] = std::max(hold[0], peak);
    top = std::max(top, peak);
    if (++holdAt >= steps) {
      for (uint32_t h = kBandDynamicsHolds; h > 0; --h) hold[h] = hold[h - 1];
      hold[0] = holdAt = 0.0;
    }
    peak = 0.0;
    const double gainDb = 20.0 * std::log10(static_cast<double>(p.in[2][i]));
    const double want = bandDynamicsActionDb(10.0 * std::log10(std::max(top, 1e-12)), static_cast<double>(p.in[3][i]), ratio, gainDb);
    env += (want - env) * -std::expm1(-static_cast<double>(kStep) / (want > env ? attack : release));
    env = std::min(env, std::fabs(gainDb));
    out.push_back(bandDynamicsShare(env, gainDb));
  }
  return out;
}
}  // namespace

TEST_CASE("CP.5 band_dynamics: painted inputs: the gain of a reference in double precision within 0.01 dB, in any split; 8 lanes are 8 bands") {
  constexpr size_t kFrames = 48000;
  constexpr uint32_t kMoving = 0x3C0u;  // Ratio, Attack, Release and the mode are one value per lane
  std::vector<Painted> strokes;
  for (uint32_t v = 0; v < 8; ++v) strokes.emplace_back(kFrames, v);
  for (const uint32_t mode : {4u, 5u, 6u}) {
    CAPTURE(mode);
    const auto run = [&](uint32_t lanes, const std::vector<uint32_t>& blocks) {
      Settings k;
      k.mode = mode;
      Ears e(std::vector<Settings>(lanes, k));
      const KernelFn fn = findKernel(Atom::BandDynamics, lanes, kMoving);
      REQUIRE(fn != nullptr);
      std::array<pq::AlignedBuffer<float>, 6> in;
      for (size_t i = 0; i < in.size(); ++i) {
        in[i] = pq::AlignedBuffer<float>(kFrames * lanes);
        for (uint32_t v = 0; v < lanes; ++v) {
          const std::vector<float>& from = i == 0 ? strokes[v].l : i == 1 ? strokes[v].r : strokes[v].in[i - 2];
          for (size_t f = 0; f < kFrames; ++f) in[i][f * lanes + v] = from[f];
        }
      }
      pq::AlignedBuffer<float> o(kFrames * lanes);
      size_t pos = 0;
      for (size_t b = 0; pos < kFrames; ++b) {
        const auto n = static_cast<uint32_t>(std::min<size_t>(blocks[b % blocks.size()], kFrames - pos));
        const float* ins[10] = {};
        for (size_t i = 0; i < in.size(); ++i) ins[i] = in[i].data() + pos * lanes;
        for (size_t i = 0; i < 4; ++i) ins[6 + i] = e.held[4 + i].data();
        float* outs[1] = {o.data() + pos * lanes};
        fn(KernelArgs{ins, outs, e.state.data(), nullptr, n, 10, 1, kMoving});
        pos += n;
      }
      return std::vector<float>(o.data(), o.data() + kFrames * lanes);
    };
    const std::vector<float> one = run(1, {128}), eight = run(8, {512, 31});
    CHECK(one == run(1, {1}));
    CHECK(one == run(1, {37, 8, 500, 3}));
    CHECK(eight == run(8, {128}));
    const Settings k;
    for (uint32_t v = 0; v < 8; ++v) {
      CAPTURE(v);
      const std::vector<double> want = reference(strokes[v], mode, k.ratio, k.attack * kRate, k.release * kRate);
      double most = 0.0, alone = 0.0, moves = 0.0;
      for (size_t i = 0; i + 1 < want.size(); ++i) {  // (a step's share is reached at the end of the next one)
        const size_t f = (i + 2) * kBandDynamicsStep - 1;
        const double gainDb = 20.0 * std::log10(static_cast<double>(strokes[v].in[2][(i + 1) * kBandDynamicsStep - 1]));
        const double ref = bandDynamicsGainDb(want[i], gainDb);
        most = std::max(most, std::fabs(bandDynamicsGainDb(static_cast<double>(eight[f * 8 + v]), gainDb) - ref));
        if (v == 0) alone = std::max(alone, std::fabs(bandDynamicsGainDb(static_cast<double>(one[f]), gainDb) - ref));
        moves = std::max(moves, std::fabs(ref));
      }
      CHECK(moves > 6.0);
      CHECK(most < 0.01);
      CHECK(alone < 0.01);
    }
  }
}

TEST_CASE("VS.11 band_dynamics: a sound that is one value per lane is heard as a block of it, on either side or both") {
  for (const uint32_t lanes : {1u, 8u})
    for (const uint32_t mode : {4u, 5u, 6u})
      for (const uint32_t one : {1u, 2u, 3u}) {
        CAPTURE(lanes);
        CAPTURE(mode);
        CAPTURE(one);
        std::vector<Settings> k(lanes);
        for (uint32_t v = 0; v < lanes; ++v) k[v].mode = mode, k[v].hz = 90.0 + 20.0 * v, k[v].thresholdDb = -40.0;
        Ears a(k), b(k);
        constexpr uint32_t kFrames = 700;
        const std::vector<float> tone = sine(150.0, -12.0, static_cast<size_t>(kFrames) * lanes);
        std::vector<float> in[2] = {tone, tone}, out[2] = {std::vector<float>(tone.size()), std::vector<float>(tone.size())};
        for (uint32_t c = 0; c < 2; ++c)
          if ((one >> c & 1u) != 0)
            for (size_t i = 0; i < in[c].size(); ++i) in[c][i] = 0.3f + 0.05f * static_cast<float>(i % lanes);
        pq::AlignedBuffer<float> l(tone.size()), r(tone.size()), o(tone.size());
        std::copy(in[0].begin(), in[0].end(), l.data()), std::copy(in[1].begin(), in[1].end(), r.data());
        a.call(l.data(), r.data(), o.data(), kFrames);
        std::copy_n(o.data(), tone.size(), out[0].data());
        const uint32_t mask = Ears::kSpl | one;
        const KernelFn fn = findKernel(Atom::BandDynamics, lanes, mask);
        REQUIRE(fn != nullptr);
        const float* ins[10] = {l.data(), r.data()};
        for (size_t i = 0; i < b.held.size(); ++i) ins[2 + i] = b.held[i].data();
        float* outs[1] = {o.data()};
        fn(KernelArgs{ins, outs, b.state.data(), nullptr, kFrames, 10, 1, mask});
        std::copy_n(o.data(), tone.size(), out[1].data());
        CHECK(out[0] == out[1]);
        if (mode == 5) CHECK(*std::max_element(out[0].begin(), out[0].end()) > 0.1f);
      }
}

TEST_CASE("VS.11 band_dynamics: when it began is forgotten: two that hear the same soon do the same") {
  // Bursts of 0.2 s that die away, a kick's and a bass's, over a floor.
  std::vector<float> x = sine(110.0, -8.0, 96000);
  const std::vector<float> body = sine(63.0, -14.0, x.size()), floor = sine(100.0, -45.0, x.size());
  for (size_t i = 0; i < x.size(); ++i) {
    const double t = static_cast<double>(i % 9600) / kRate;
    x[i] = static_cast<float>(x[i] * std::exp(-t / 0.03) + body[i] * std::exp(-t / 0.08)) + floor[i];
  }
  for (const uint32_t mode : {4u, 5u, 6u})
    for (const size_t lead : {40u, 616u, 2664u}) {
      CAPTURE(mode);
      CAPTURE(lead);
      Settings k;
      k.mode = mode, k.hz = mode == 6 ? 60.0 : 100.0, k.q = 1.0, k.thresholdDb = -40.0, k.gainDb = -18.0, k.release = 0.050;
      Ears a({k}), b({k});
      const std::vector<float> quiet = sine(90.0, -50.0, lead);
      (void)b.run(quiet, quiet);
      const std::vector<float> one = a.run(x, x), other = b.run(x, x);
      float most = 0.0f, moves = 0.0f;
      for (size_t i = 48000; i < x.size(); ++i) most = std::max(most, std::fabs(one[i] - other[i])), moves = std::max(moves, std::fabs(one[i] - one[i - 1200]));
      CHECK(moves > 0.1f);
      CHECK(most < 1e-4f);
    }
}

TEST_CASE("VS.11 band_dynamics (guard: the kernel did this before the knobs reached 0): at 0 ms a step is there after one control step, and the share stays finite and between 0 and 1") {
  Settings k;
  k.attack = k.release = 0.0;
  const std::vector<float> loud = sine(1000.0, -6.0, 9600), none(9600, 0.0f);
  const auto sound = [](const std::vector<float>& s) { return std::all_of(s.begin(), s.end(), [](float v) { return v >= 0.0f && v <= 1.0f; }); };
  Ears e({k});
  const std::vector<float> up = e.run(loud, loud), down = e.run(none, none);
  CHECK(sound(up));
  CHECK(sound(down));
  Settings slow = k;
  slow.attack = slow.release = 0.010;
  CHECK(up.back() == doctest::Approx(Ears({slow}).run(loud, loud).back()).epsilon(1e-3));  // the same law
  const auto reached = static_cast<size_t>(std::find_if(up.begin(), up.end(), [&](float v) { return v > 0.95f * up.back(); }) - up.begin());
  CHECK(reached < 96);  // (2 ms: the filter it listens through, no attack of its own)
  CHECK(down[960] == 0.0f);  // (the level is held for two half waves, then let go at once)
  // The times moving through 0 while it plays.
  for (int i = 0; i < 40; ++i) {
    Settings m = k;
    m.attack = std::max(0.0, 0.001 * (std::abs(i - 20) - 5));
    m.release = 2.0 * m.attack;
    e.set(0, m);
    CHECK(sound(e.run(std::vector<float>(loud.begin(), loud.begin() + 240), std::vector<float>(loud.begin(), loud.begin() + 240))));
  }
}

TEST_CASE("VS.11 band_dynamics: rest is exactly nothing; silence decays and flushes; a NaN does not stay") {
  for (const uint32_t mode : {4u, 5u, 6u}) {
    CAPTURE(mode);
    Settings k;
    k.mode = mode;
    Ears e({k});
    const std::vector<float> under = sine(1000.0, -36.0, 9600), over = sine(1000.0, -6.0, 9600), none(96000, 0.0f);
    const auto zero = [](const std::vector<float>& s) { return std::all_of(s.begin(), s.end(), [](float v) { return v == 0.0f; }); };
    CHECK(zero(e.run(under, under)));
    CHECK_FALSE(zero(e.run(over, over)));
    CHECK_FALSE(decayStateSmall(Atom::BandDynamics, e.state.data(), 1e-6f));
    (void)e.run(none, none);
    CHECK(decayStateSmall(Atom::BandDynamics, e.state.data(), 1e-6f));
    CHECK(decayStateFlush(Atom::BandDynamics, e.state.data()));
    CHECK(zero(e.run(none, none)));
    Settings flat = k;
    flat.gainDb = 0.0;
    Ears f({flat});
    CHECK(zero(f.run(over, over)));
    std::vector<float> bad = over;
    bad[100] = std::nanf("");
    const std::vector<float> s = e.run(bad, over);
    CHECK(std::all_of(s.begin(), s.end(), [](float v) { return std::isfinite(v) && v >= 0.0f && v <= 1.0f; }));
    const std::vector<float> later = e.run(over, over), clean = Ears({k}).run(over, over);
    CHECK(std::fabs(later.back() - clean.back()) < 1e-4f);
  }
}

TEST_CASE("VS.11 band_dynamics: the kernel allocates nothing (RtScope), whatever moves") {
  REQUIRE(pq::alloc_trap::installed());
  for (const uint32_t lanes : {1u, 8u})
    for (const uint32_t mode : {4u, 5u, 6u}) {
      Settings k;
      k.mode = mode;
      Ears e(std::vector<Settings>(lanes, k));
      pq::AlignedBuffer<float> x(1024 * lanes), o(1024 * lanes);
      for (size_t i = 0; i < 1024 * static_cast<size_t>(lanes); ++i) x[i] = 0.5f * std::sin(0.05f * static_cast<float>(i));
      CHECK(pq::alloc_trap::countRtViolations([&] {
              for (uint32_t b = 0; b < 40; ++b) {
                k.hz = 200.0 + 100.0 * b, k.gainDb = -12.0 + 0.5 * b, k.thresholdDb = -40.0 + b, k.attack = 0.001 * (b / 4);  // (still for some calls: the steps are batched)
                for (uint32_t v = 0; v < 8; ++v) e.set(v, k);
                e.call(x.data(), x.data(), o.data(), 1u + (b * 137u) % 1023u);
              }
            }) == 0);
    }
}

TEST_CASE("VS.11 band_dynamics: a band whose type is changed listens as one that was made with it") {
  // The state outlives the edit. Off its new filter's corner by an octave, and at it, where the bell's Q would read 17 dB too much.
  // (The last eighth of a second: the action from before the edit has been released by then.)
  for (const uint32_t lanes : {1u, 8u})
    for (const auto& [from, to] : {std::pair{4u, 5u}, {4u, 6u}, {5u, 4u}, {6u, 4u}, {5u, 6u}})
      for (const double hz : {500.0, 1000.0, 2000.0}) {
        CAPTURE(lanes);
        CAPTURE(from);
        CAPTURE(to);
        CAPTURE(hz);
        Settings k;
        k.q = 5.0;
        k.mode = from;
        Settings now = k;
        now.mode = to;
        Ears edited(std::vector<Settings>(lanes, k)), fresh(std::vector<Settings>(lanes, now));
        const std::vector<float> tone = sine(hz, -26.0, 48000);
        std::vector<float> x(tone.size() * lanes);
        for (size_t i = 0; i < x.size(); ++i) x[i] = tone[i / lanes];
        (void)edited.run(x, x);
        for (uint32_t v = 0; v < 8; ++v) edited.set(v, now);
        const std::vector<float> a = edited.run(x, x), b = fresh.run(x, x);
        double off = 0.0;
        for (size_t i = x.size() * 7 / 8; i < x.size(); ++i) off = std::max(off, std::fabs(static_cast<double>(a[i]) - b[i]));
        CHECK(off < 1e-3);
      }
}
