// EQ.1: the svf atom (pq/dsp/svf_design.h, kernels_svf.cpp).
//   response   the kernel's impulse response, transformed (a DFT in double at 96 log-spaced frequencies), equals
//              svfResponse of the design within 0.01 dB / 0.1° for every mode, stages {1, 2, 8, 64}, both prewarps and
//              cutoffs 20 Hz … 0.45·sr (the full sweep is slow; 16 and 17 stages: the last float and the first double
//              cascade), wherever |H| is within 60 dB of its maximum (below
//              that the float recursion's rounding noise, not the design, sets the measured value)
//   lanes      8 lanes with eight different filters: each lane its own response, bit-identical to the 1-lane kernel
//   matched    a matched bell at 15 kHz / 48 kHz within 0.5 dB of its analog prototype over 0 … 20 kHz (the bilinear
//              one is not: the cramping the matched design removes)
//   design     every mode / stages / extreme input gives finite coefficients and stable poles
//   behaviour  audio-rate cutoff / q / gain sweeps stay bounded and finite; any split of the frames into calls gives
//              the same bits (param and audio rate); a NaN input does not poison the filter; RtScope on the process
//              path (designs at param and audio rate, 1 and 8 lanes)
//   EQ.1b      20 ms param ramps (interpolated coefficients) within −90 dB of a design per frame, no clicks, 8 lanes = 1
//              lane bit for bit (a group on one ramp designs once); after a ramp the exact design runs (bit-identical
//              to a filter set there from the start); the state is sized by its sections; RtScope on the new paths
//   SH.1       a shelf's poles and zeros die away as fast as its prototype's over the whole range the design clamps to,
//              its peak is no higher, every float coefficient is finite; the settings that whistled, standing and moving
//   OP.3       the per-call key: the inputs round as std::lround did; a changed mode / stages / prewarp switches the
//              lane on the call it changes (one lane of a group alone too); a reset state or lane designs again
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <complex>
#include <cstring>
#include <limits>
#include <memory>
#include <numbers>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/tap_ring.h"
#include "pq/dsp/atoms.h"
#include "pq/dsp/svf_design.h"

using namespace pq::dsp;
using cd = std::complex<double>;

namespace {

constexpr double kSr = 48000.0;
constexpr double kPi = std::numbers::pi;
constexpr const char* kModeNames[] = {"lowpass", "highpass", "bandpass", "notch", "bell", "lowshelf", "highshelf", "allpass"};

// The atom's input values for one filter.
struct Filt {
  float cutoff = 1000.0f, q = 0.70710678f, gain = 1.0f;
  uint32_t mode = 0, stages = 1, prewarp = 0;
  SvfParams params(double sr = kSr) const {
    return svfParamsFromInputs(cutoff, q, gain, static_cast<float>(mode), static_cast<float>(stages),
                               static_cast<float>(prewarp), sr);
  }
  std::string name() const {
    return std::string(kModeNames[mode]) + " stages " + std::to_string(stages) + (prewarp ? " bilinear" : " matched") +
           " fc " + std::to_string(cutoff) + " q " + std::to_string(q) + " gain " + std::to_string(gain);
  }
};

// The kernel with its state and input buffers; x and every other input can be a block or a pattern per call.
struct Rig {
  uint32_t lanes;
  pq::AlignedBuffer<float> state{sizeof(SvfState) / sizeof(float)};
  pq::AlignedBuffer<float> in[7];
  pq::AlignedBuffer<float> out;
  explicit Rig(uint32_t l, uint32_t maxFrames = 4096, double sr = kSr) : lanes(l), out(static_cast<size_t>(maxFrames) * 8) {
    for (auto& b : in) b = pq::AlignedBuffer<float>(static_cast<size_t>(maxFrames) * 8);
    StateInit init;
    init.lanes = l;
    init.sampleRate = sr;
    initState(Atom::Svf, state.data(), init);
  }
  // Consts and (when spl) cutoff / q / gain as patterns from per-lane filters.
  void setPatterns(const std::vector<Filt>& f) {
    for (uint32_t l = 0; l < 8; ++l) {
      const Filt& g = f[std::min<size_t>(l, f.size() - 1)];
      in[1][l] = g.cutoff;
      in[2][l] = g.q;
      in[3][l] = g.gain;
      in[4][l] = static_cast<float>(g.mode);
      in[5][l] = static_cast<float>(g.stages);
      in[6][l] = static_cast<float>(g.prewarp);
    }
  }
  // One call over `frames`; inputs whose bit is in `blkMask` (bit i = input i) are blocks already filled.
  void call(uint32_t frames, uint32_t splMask) {
    const float* ins[7];
    for (uint32_t i = 0; i < 7; ++i) ins[i] = in[i].data();
    float* outs[1] = {out.data()};
    const KernelFn fn = findKernel(Atom::Svf, lanes, splMask);
    REQUIRE(fn != nullptr);
    const KernelArgs a{ins, outs, state.data(), nullptr, frames, 7, 1, splMask};
    fn(a);
  }
};

constexpr uint32_t kAllSpl = 0x7Eu;  // everything but x a pattern

// The 1-lane impulse response, run in 64-frame calls until a 4096-sample window holds nothing above 1e-12 of the
// peak (at most 2^21 samples).
std::vector<double> impulse(const Filt& f, double sr = kSr) {
  pq::DenormalGuard dg;
  Rig r(1, 64, sr);
  r.setPatterns({f});
  std::vector<double> h;
  double peak = 0.0, window = 0.0;
  for (uint32_t t0 = 0; t0 < (1u << 21); t0 += 64) {
    for (uint32_t t = 0; t < 64; ++t) r.in[0][t] = t0 + t == 0 ? 1.0f : 0.0f;
    r.call(64, kAllSpl);
    for (uint32_t t = 0; t < 64; ++t) {
      const double y = r.out[t];
      h.push_back(y);
      peak = std::max(peak, std::fabs(y));
      window = std::max(window, std::fabs(y));
    }
    if ((t0 + 64) % 4096 == 0) {
      if (h.size() >= 8192 && peak > 0.0 && window <= 1e-12 * peak) break;
      window = 0.0;
    }
  }
  return h;
}

cd dft(const std::vector<double>& h, double w) {
  const cd rot = std::polar(1.0, -w);
  cd z(1.0, 0.0), acc(0.0, 0.0);
  for (size_t n = 0; n < h.size(); ++n) {
    acc += h[n] * z;
    z *= rot;
    if ((n & 4095) == 4095) z = std::polar(1.0, -w * static_cast<double>(n + 1));  // re-anchor the rotation
  }
  return acc;
}

// 96 log-spaced frequencies from 10 Hz to 0.49·sr, and 64 more within half an octave of the cutoff (a deep cascade's
// passband can lie between the coarse points).
std::vector<double> grid(double fc, double sr = kSr) {
  std::vector<double> w;
  const double lo = std::log(10.0), hi = std::log(0.49 * sr);
  for (int i = 0; i < 96; ++i) w.push_back(2.0 * kPi * std::exp(lo + (hi - lo) * i / 95.0) / sr);
  const double a = std::log(fc * std::sqrt(0.5)), b = std::log(std::min(fc * std::sqrt(2.0), 0.49 * sr));
  for (int i = 0; i < 64; ++i) w.push_back(2.0 * kPi * std::exp(a + (b - a) * i / 63.0) / sr);
  return w;
}

struct Err {
  double db = 0.0, deg = 0.0;
  int compared = 0;
};

// Measured (impulse) vs svfResponse on the grid, where |H| is within 60 dB of its maximum on the grid.
Err measure(const Filt& f, double sr = kSr) {
  const std::vector<double> h = impulse(f, sr);
  const SvfParams p = f.params(sr);
  const std::vector<double> w = grid(f.cutoff, sr);
  std::vector<cd> want;
  double top = 0.0;
  for (double x : w) {
    want.push_back(svfResponse(p, x));
    top = std::max(top, std::abs(want.back()));
  }
  Err e;
  for (size_t i = 0; i < w.size(); ++i) {
    if (std::abs(want[i]) < top * 1e-3) continue;
    const cd got = dft(h, w[i]);
    const cd ratio = got / want[i];
    e.db = std::max(e.db, std::fabs(20.0 * std::log10(std::abs(ratio))));
    e.deg = std::max(e.deg, std::fabs(std::arg(ratio)) * 180.0 / kPi);
    ++e.compared;
  }
  return e;
}

Filt filt(uint32_t mode, uint32_t stages, uint32_t prewarp, float fc, bool cut = false) {
  Filt f;
  f.mode = mode;
  f.stages = stages;
  f.prewarp = prewarp;
  f.cutoff = fc;
  const auto m = static_cast<SvfMode>(mode);
  f.q = m == SvfMode::Lowpass || m == SvfMode::Highpass || m == SvfMode::LowShelf || m == SvfMode::HighShelf ? 0.70710678f
                                                                                                           : 1.5f;
  f.gain = static_cast<float>(std::pow(10.0, (cut ? -9.0 : 9.0) / 20.0));
  return f;
}

void sweep(const std::vector<uint32_t>& stagesList, const std::vector<float>& cutoffs) {
  for (uint32_t mode = 0; mode < kSvfModeCount; ++mode)
    for (uint32_t prewarp : {0u, 1u})
      for (uint32_t stages : stagesList)
        for (float fc : cutoffs)
          for (bool cut : {false, true}) {
            const auto m = static_cast<SvfMode>(mode);
            const bool gainMode = m == SvfMode::Bell || m == SvfMode::LowShelf || m == SvfMode::HighShelf;
            if (cut && !gainMode) continue;
            if ((m == SvfMode::Bell || m == SvfMode::Notch) && stages != stagesList.front()) continue;  // always 1
            const Filt f = filt(mode, stages, prewarp, fc, cut);
            INFO(f.name());
            if (m == SvfMode::Lowpass && fc >= 20000.0f) {  // (VS.40: a low pass from 20 kHz on is open: its input)
              const std::vector<double> h = impulse(f, kSr);
              CHECK(h.front() == 1.0);
              CHECK(std::all_of(h.begin() + 1, h.end(), [](double v) { return v == 0.0; }));
              continue;
            }
            const Err e = measure(f);
            CHECK(e.compared >= 4);
            CHECK(e.db <= 0.01);
            CHECK(e.deg <= 0.1);
          }
}

}  // namespace

TEST_CASE("svf: the kernel's impulse response is svfResponse (every mode, stages 1 / 2 / 8, 1 kHz and 15 kHz)") {
  sweep({1, 2, 8}, {1000.0f, 15000.0f});
}

TEST_CASE("svf: the kernel's impulse response is svfResponse (every mode, stages 1 / 2 / 8 / 16 / 17 / 64, 20 Hz … 0.45·sr)" *
          doctest::test_suite("slow")) {
  sweep({1, 2, 8, 16, 17, 64}, {20.0f, 60.0f, 200.0f, 1000.0f, 5000.0f, 15000.0f, static_cast<float>(0.45 * kSr)});
}

TEST_CASE("svf: 8 lanes, eight filters: each lane its own response, bit-identical to the 1-lane kernel") {
  pq::DenormalGuard dg;
  // Group 0: float cascades (one lane deeper than the others: the rest run identity sections). Group 1: double ones
  // (every lane ≥ 17 sections; a group runs in double when its deepest lane does).
  for (int group = 0; group < 2; ++group) {
    INFO("group " << group);
    std::vector<Filt> f;
    for (uint32_t l = 0; l < 8; ++l)
      f.push_back(filt(l, group == 0 ? 1 + (l % 3) * 3 : 17 + l * 6, l & 1, 300.0f * static_cast<float>(l + 1), l == 4));
    if (group == 0) f[6].stages = 16;
    for (Filt& g : f)  // bell and notch are one section whatever their stages: give them a deep lowpass in group 1
      if (group == 1 && (g.mode == 3 || g.mode == 4)) g.mode = 0;
    Rig r8(8, 64);
    r8.setPatterns(f);
    std::vector<Rig> r1;
    for (uint32_t l = 0; l < 8; ++l) {
      r1.emplace_back(1, 64);
      r1.back().setPatterns({f[l]});
    }
    std::mt19937 rng(5);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    bool same = true;
    double apErr = 0.0;  // CX.1: an allpass lane runs in float alone, in double in this double group: close, not equal
    for (int blk = 0; blk < 40; ++blk) {
      for (uint32_t t = 0; t < 64; ++t)
        for (uint32_t l = 0; l < 8; ++l) {
          const float x = u(rng);
          r8.in[0][t * 8 + l] = x;
          r1[l].in[0][t] = x;
        }
      r8.call(64, kAllSpl);
      for (uint32_t l = 0; l < 8; ++l) {
        r1[l].call(64, kAllSpl);
        const bool ap = group == 1 && f[l].mode == 7;
        for (uint32_t t = 0; t < 64; ++t) {
          if (ap) apErr = std::max(apErr, static_cast<double>(std::fabs(r8.out[t * 8 + l] - r1[l].out[t])));
          else same &= std::memcmp(&r8.out[t * 8 + l], &r1[l].out[t], 4) == 0;
        }
      }
    }
    CHECK(same);
    CHECK(apErr <= 3e-6);  // −110 dB of the ±1 input
    for (uint32_t l = 0; l < 8; ++l) {  // and each 1-lane run is its design (the response check above, per filter)
      INFO(f[l].name());
      const Err e = measure(f[l]);
      CHECK(e.db <= 0.01);
      CHECK(e.deg <= 0.1);
    }
  }
}

TEST_CASE("svf: a matched bell at 15 kHz / 48 kHz is within 0.5 dB of its analog prototype over 0 … 20 kHz") {
  for (float q : {0.70710678f, 2.0f, 5.0f})
    for (double db : {-12.0, -6.0, 6.0, 12.0}) {
      Filt f;
      f.mode = static_cast<uint32_t>(SvfMode::Bell);
      f.cutoff = 15000.0f;
      f.q = q;
      f.gain = static_cast<float>(std::pow(10.0, db / 20.0));
      double worstMatched = 0.0, worstBilinear = 0.0;
      for (uint32_t prewarp : {0u, 1u}) {
        f.prewarp = prewarp;
        const SvfParams p = f.params();
        for (int i = 0; i <= 400; ++i) {
          const double w = 2.0 * kPi * (20000.0 * i / 400.0) / kSr;
          const double e = std::fabs(20.0 * std::log10(std::abs(svfResponse(p, w)) / std::abs(svfAnalogResponse(p, w))));
          (prewarp ? worstBilinear : worstMatched) = std::max(prewarp ? worstBilinear : worstMatched, e);
        }
      }
      INFO("q " << q << " gain " << db << " dB: matched " << worstMatched << " dB, bilinear " << worstBilinear << " dB");
      CHECK(worstMatched <= 0.5);
      CHECK(worstBilinear > 1.0);  // what the matched design removes
    }
}

TEST_CASE("svf: every mode, stages and extreme input designs finite coefficients and stable poles") {
  std::vector<float> cutoffs = {-5.0f, 0.0f, 1e-3f, 0.5f, 7.0f, 20.0f, 76.0f, 77.0f, 1000.0f, 20000.0f, 23520.0f, 24000.0f, 1e9f,
                                std::nanf("")};
  std::vector<float> qs = {0.0f, 0.01f, 0.5f, 0.70710678f, 3.0f, 40.0f, 100.0f, 1e6f, std::nanf("")};
  std::vector<float> gains = {0.0f, 1e-7f, 0.25f, 1.0f, 4.0f, 1e7f, std::nanf("")};
  uint32_t designs = 0;
  bool ok = true;
  std::string firstBad;
  for (uint32_t mode = 0; mode < kSvfModeCount; ++mode)
    for (uint32_t prewarp : {0u, 1u})
      for (uint32_t stages : {1u, 3u, 64u})
        for (float c : cutoffs)
          for (float q : qs)
            for (float g : gains) {
              const SvfParams p = svfParamsFromInputs(c, q, g, static_cast<float>(mode), static_cast<float>(stages),
                                                      static_cast<float>(prewarp), kSr);
              SvfSection s[kSvfMaxStages];
              const uint32_t n = svfDesign(p, s);
              for (uint32_t k = 0; k < n; ++k) {
                const SvfKernelCoefs kc = svfKernelCoefs(s[k]);
                const double v[] = {kc.d1, kc.b1, kc.b2, kc.m0, kc.h1, kc.h2};
                bool good = std::all_of(std::begin(v), std::end(v), [](double x) { return std::isfinite(x); });
                // The recursion's matrix [[1 + d1, −b1], [b1, 1 − b2]]: both eigenvalues inside the unit circle (Jury:
                // det < 1, 1 + det ± trace > 0), written without the cancellation of 1 + det − trace near DC.
                const double d1 = kc.d1, b1 = kc.b1, b2 = kc.b2;
                const bool identity = d1 == 0.0 && b1 == 0.0 && b2 == 0.0;  // no recursion
                good &= identity || (d1 - b2 - d1 * b2 + b1 * b1 < 0.0 && b1 * b1 - d1 * b2 > 0.0 &&
                                     4.0 + 2.0 * d1 - 2.0 * b2 - d1 * b2 + b1 * b1 > 0.0);
                if (!good && ok) {
                  ok = false;
                  firstBad = std::string(kModeNames[mode]) + " prewarp " + std::to_string(prewarp) + " stages " +
                             std::to_string(stages) + " c " + std::to_string(c) + " q " + std::to_string(q) + " g " +
                             std::to_string(g) + " section " + std::to_string(k);
                }
              }
              ++designs;
            }
  INFO(firstBad);
  CHECK(ok);
  CHECK(designs > 10000);
}

namespace {
// 12000 samples (0.25 s) with the cutoff swept over 20 Hz … 0.49·sr at 28 Hz, q and gain at 12 / 20 Hz.
void audioRateSweep(std::initializer_list<uint32_t> stagesList) {
  pq::DenormalGuard dg;
  std::mt19937 rng(9);
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  for (uint32_t mode = 0; mode < kSvfModeCount; ++mode)
    for (uint32_t prewarp : {0u, 1u})
      for (uint32_t stages : stagesList) {
        Rig r(1, 64);
        Filt f;
        f.mode = mode;
        f.prewarp = prewarp;
        f.stages = stages;
        r.setPatterns({f});
        double worst = 0.0;
        bool finite = true;
        for (uint32_t t0 = 0; t0 < 12000; t0 += 64) {
          for (uint32_t t = 0; t < 64; ++t) {
            const double n = t0 + t;
            r.in[0][t] = u(rng);
            r.in[1][t] = static_cast<float>(20.0 * std::pow(0.49 * kSr / 20.0, 0.5 + 0.5 * std::sin(n * 2.0 * kPi * 28.0 / kSr)));
            r.in[2][t] = static_cast<float>(0.5 + 0.4 * std::sin(n * 2.0 * kPi * 12.0 / kSr));
            r.in[3][t] = static_cast<float>(std::pow(10.0, 18.0 * std::sin(n * 2.0 * kPi * 20.0 / kSr) / 20.0));
          }
          r.call(64, 0x70u);
          for (uint32_t t = 0; t < 64; ++t) {
            finite &= std::isfinite(r.out[t]);
            worst = std::max(worst, static_cast<double>(std::fabs(r.out[t])));
          }
        }
        INFO(kModeNames[mode] << " prewarp " << prewarp << " stages " << stages << " worst " << worst);
        CHECK(finite);
        CHECK(worst < 1000.0);  // ±18 dB gains, a white input of amplitude 1
      }
}
}  // namespace

TEST_CASE("svf: audio-rate cutoff / q / gain sweeps stay bounded and finite (every mode, both prewarps, 1 / 8 stages)") {
  audioRateSweep({1u, 8u});
}

TEST_CASE("svf: audio-rate sweeps stay bounded and finite at 17 and 64 stages (the double cascade)" * doctest::test_suite("slow")) {
  audioRateSweep({17u, 64u});
}

TEST_CASE("svf: any split of the frames into calls gives the same bits (param and audio rate, 1 and 8 lanes)") {
  pq::DenormalGuard dg;
  for (uint32_t lanes : {1u, 8u})
    for (bool audio : {false, true}) {
      INFO("lanes " << lanes << (audio ? " audio rate" : " param rate"));
      constexpr uint32_t kN = 2000;
      std::mt19937 rng(3);
      std::uniform_real_distribution<float> u(-1.0f, 1.0f);
      std::vector<float> x(kN * lanes), cut(kN * lanes);
      for (uint32_t i = 0; i < kN * lanes; ++i) {
        x[i] = u(rng);
        cut[i] = 500.0f + 400.0f * std::sin(i * 0.003f);
      }
      std::vector<float> got[2];
      for (int run = 0; run < 2; ++run) {
        Rig r(lanes, 512);
        Filt f = filt(5, 4, 0, 800.0f);  // a 4-stage matched low shelf
        r.setPatterns({f});
        std::mt19937 split(run == 0 ? 1 : 2);
        for (uint32_t t0 = 0; t0 < kN;) {
          const uint32_t n = run == 0 ? std::min<uint32_t>(64, kN - t0) : std::min<uint32_t>(1 + split() % 97, kN - t0);
          std::copy_n(x.begin() + t0 * lanes, n * lanes, r.in[0].data());
          if (audio) std::copy_n(cut.begin() + t0 * lanes, n * lanes, r.in[1].data());
          r.call(n, audio ? 0x7Cu : kAllSpl);  // param rate: the pattern setPatterns wrote (800 Hz)
          got[run].insert(got[run].end(), r.out.data(), r.out.data() + n * lanes);
          t0 += n;
        }
      }
      CHECK(std::memcmp(got[0].data(), got[1].data(), got[0].size() * 4) == 0);
    }
}

TEST_CASE("svf (SW.J4): a 1-lane float cascade at param rate (the wavefront) is the 8-lane kernel's lane bit for bit") {
  pq::DenormalGuard dg;
  // Allpasses stay float at any depth (uniform: section 0's coefficients); lowpasses up to 16 (non-uniform sections).
  // Calls of 1 … 97 frames (shorter and longer than the pipeline), x a block, and x a pattern.
  for (uint32_t mode : {7u, 0u})
    for (uint32_t stages : {3u, 5u, 8u, 9u, 16u, 24u, 29u, 32u, 33u, 41u, 64u}) {
      if (mode == 0 && stages > 16) continue;
      for (bool xSpl : {false, true}) {
        const Filt f = filt(mode, stages, 0, 700.0f + 13.0f * stages);
        INFO(f.name() << (xSpl ? " x pattern" : " x block"));
        Rig r1(1, 128), r8(8, 128);
        r1.setPatterns({f});
        r8.setPatterns({f});
        std::mt19937 rng(stages * 7 + mode), split(stages);
        std::uniform_real_distribution<float> u(-1.0f, 1.0f);
        const uint32_t mask = kAllSpl | (xSpl ? 1u : 0u);
        bool same = true;
        for (uint32_t t0 = 0; t0 < 3000;) {
          const uint32_t n = 1 + split() % 97;
          for (uint32_t t = 0; t < (xSpl ? 1u : n); ++t) {
            const float x = u(rng);
            r1.in[0][t] = x;
            for (uint32_t l = 0; l < 8; ++l) r8.in[0][t * 8 + l] = x;
          }
          r1.call(n, mask);
          r8.call(n, mask);
          for (uint32_t t = 0; t < n; ++t) same &= std::memcmp(&r1.out[t], &r8.out[t * 8], 4) == 0;
          t0 += n;
        }
        CHECK(same);
      }
    }
}

TEST_CASE("svf: a NaN input sample does not poison the filter") {
  pq::DenormalGuard dg;
  Rig r(1, 64);
  r.setPatterns({filt(4, 1, 0, 1000.0f)});
  for (int blk = 0; blk < 4; ++blk) {
    for (uint32_t t = 0; t < 64; ++t) r.in[0][t] = blk == 1 && t == 10 ? std::nanf("") : 0.1f * std::sin(t * 0.3f);
    r.call(64, kAllSpl);
  }
  bool finite = true;
  for (uint32_t t = 0; t < 64; ++t) finite &= std::isfinite(r.out[t]);
  CHECK(finite);  // the block after the NaN's call is clean again
}

TEST_CASE("svf: no allocation on the process path (designs at param and audio rate, 1 and 8 lanes)") {
  pq::DenormalGuard dg;
  uint64_t violations = 0;
  for (uint32_t lanes : {1u, 8u})
    for (uint32_t mode = 0; mode < kSvfModeCount; ++mode) {
      Rig r(lanes, 64);
      r.setPatterns({filt(mode, 8, mode & 1, 1000.0f)});
      for (uint32_t i = 0; i < 64 * 8; ++i) {
        r.in[0][i] = std::sin(i * 0.1f);
        r.in[1][i] = 200.0f + i;  // audio-rate cutoff
      }
      violations += pq::alloc_trap::countRtViolations([&] {
        for (int blk = 0; blk < 4; ++blk) {
          for (uint32_t l = 0; l < 8; ++l) r.in[2][l] = 0.5f + 0.25f * blk;  // a param change: a design per block
          r.call(64, kAllSpl);
          r.call(64, 0x7Cu);  // the cutoff at audio rate: a design per frame
        }
      });
    }
  CHECK(violations == 0);
}


// ---- SW.2 (SW-B-04): svfChain --------------------------------------------------------------------------------------
namespace {

// One chain member: an svf call (x and out are buffers of the world's pool, or x a pattern) or a signal_tap of four
// buffers.
struct ChainMember {
  bool tap = false;
  Filt f;
  int x = 0;           // pool index; −1: x is a Spl pattern
  int out = 0;
  int tapIn[4] = {0, 0, 0, 0};
  bool watched = false;
  bool rampCutoff = false;  // the cutoff a block (a moving ramp): not chainable
};

// Everything a run of the members touches, twice: once called in order, once through svfChain.
struct ChainWorld {
  static constexpr uint32_t kMax = 128, kPool = 8;
  std::vector<ChainMember> m;
  std::vector<pq::AlignedBuffer<float>> state, pat, blk;
  std::vector<std::unique_ptr<pq::TapRing>> rings;
  pq::AlignedBuffer<float> pool[kPool];
  pq::AlignedBuffer<float> xPat{8};
  explicit ChainWorld(std::vector<ChainMember> members) : m(std::move(members)) {
    for (auto& b : pool) {
      b = pq::AlignedBuffer<float>(kMax);
      std::fill_n(b.data(), kMax, 0.0f);
    }
    for (const ChainMember& c : m) {
      state.emplace_back(sizeof(SvfState) / sizeof(float));
      StateInit init;
      init.lanes = 1;
      init.sampleRate = kSr;
      init.svfSections = svfSectionCount(c.f.params().mode, c.f.params().stages);
      initState(Atom::Svf, state.back().data(), init);
      pat.emplace_back(6 * 8);
      blk.emplace_back(kMax);
      rings.push_back(std::make_unique<pq::TapRing>(4, 4096, 1024));
      if (c.tap && c.watched) rings.back()->addReader();
    }
  }
  // One block: inputs 0 and 1 of the pool get `x0`, `x1`; the members' patterns their filters (cutoff moved by `blkNo`).
  // Returns the allocation-trap violations of the svfChain call.
  uint64_t run(bool chain, uint32_t frames, uint32_t blkNo, const float* x0, const float* x1) {
    std::copy_n(x0, frames, pool[0].data());
    std::copy_n(x1, frames, pool[1].data());
    for (uint32_t l = 0; l < 8; ++l) xPat[l] = 0.25f;
    std::vector<std::array<const float*, 7>> ins(m.size());
    std::vector<std::array<float*, 1>> outs(m.size());
    std::vector<KernelArgs> args(m.size());
    std::vector<const KernelArgs*> list;
    uint32_t sinks = 0;
    for (size_t k = 0; k < m.size(); ++k) {
      const ChainMember& c = m[k];
      if (c.tap) {
        for (uint32_t i = 0; i < 4; ++i) ins[k][i] = pool[c.tapIn[i]].data();
        args[k] = KernelArgs{ins[k].data(), nullptr, nullptr, rings[k].get(), frames, 4, 0, 0};
        sinks |= 1u << k;
      } else {
        const float fc = c.f.cutoff * (1.0f + 0.1f * static_cast<float>(blkNo % 3));
        const float v[6] = {fc, c.f.q, c.f.gain, static_cast<float>(c.f.mode), static_cast<float>(c.f.stages),
                            static_cast<float>(c.f.prewarp)};
        for (uint32_t i = 0; i < 6; ++i)
          for (uint32_t l = 0; l < 8; ++l) pat[k][i * 8 + l] = v[i];
        for (uint32_t t = 0; t < frames; ++t) blk[k][t] = fc * (1.0f + 0.001f * static_cast<float>(t));
        ins[k][0] = c.x < 0 ? xPat.data() : pool[c.x].data();
        for (uint32_t i = 1; i < 7; ++i) ins[k][i] = pat[k].data() + (i - 1) * 8;
        if (c.rampCutoff) ins[k][1] = blk[k].data();
        outs[k][0] = pool[c.out].data();
        const uint32_t mask = (c.x < 0 ? 1u : 0u) | (c.rampCutoff ? 0x7Cu : 0x7Eu);
        args[k] = KernelArgs{ins[k].data(), outs[k].data(), state[k].data(), nullptr, frames, 7, 1, mask};
      }
      list.push_back(&args[k]);
    }
    if (chain)
      return pq::alloc_trap::countRtViolations([&] { svfChain(list.data(), static_cast<uint32_t>(list.size()), sinks); });
    for (size_t k = 0; k < m.size(); ++k) findKernel(m[k].tap ? Atom::SignalTap : Atom::Svf, 1, args[k].splMask)(args[k]);
    return 0;
  }
};

void checkChain(const std::vector<ChainMember>& members) {
  pq::DenormalGuard dg;
  ChainWorld a(members), b(members);
  std::mt19937 rng(5);
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  std::vector<float> x0(ChainWorld::kMax), x1(ChainWorld::kMax);
  uint64_t violations = 0;
  for (uint32_t blkNo = 0; blkNo < 40; ++blkNo) {
    const uint32_t frames = blkNo % 5 == 4 ? 1 + blkNo % 7 : 64 + blkNo % 3;  // short calls too
    for (uint32_t t = 0; t < frames; ++t) x0[t] = u(rng), x1[t] = u(rng);
    a.run(false, frames, blkNo, x0.data(), x1.data());
    violations += b.run(true, frames, blkNo, x0.data(), x1.data());
    for (uint32_t i = 0; i < ChainWorld::kPool; ++i)
      CHECK(std::memcmp(a.pool[i].data(), b.pool[i].data(), frames * sizeof(float)) == 0);
  }
  CHECK(violations == 0);
  for (size_t k = 0; k < members.size(); ++k) {
    CHECK(std::memcmp(a.state[k].data(), b.state[k].data(), sizeof(SvfState)) == 0);
    CHECK(a.rings[k]->written() == b.rings[k]->written());
    std::vector<float> ra(1024), rb(1024);
    const uint64_t w = a.rings[k]->written();
    if (w == 0) continue;
    const auto n = static_cast<uint32_t>(std::min<uint64_t>(w, 1024));
    for (uint32_t c = 0; c < 4; ++c) {
      CHECK(a.rings[k]->read(c, w - n, n, ra.data()) == b.rings[k]->read(c, w - n, n, rb.data()));
      CHECK(std::memcmp(ra.data(), rb.data(), n * sizeof(float)) == 0);
    }
  }
}

ChainMember svfM(Filt f, int x, int out) {
  ChainMember c;
  c.f = f;
  c.x = x;
  c.out = out;
  return c;
}
ChainMember tapM(int a, int b, int c, int d, bool watched) {
  ChainMember m;
  m.tap = true;
  m.tapIn[0] = a, m.tapIn[1] = b, m.tapIn[2] = c, m.tapIn[3] = d;
  m.watched = watched;
  return m;
}

}  // namespace

TEST_CASE("svf (SW.2): svfChain gives the bits of its calls in order (stereo EQ bands, taps, singles, fallbacks)") {
  const Filt lo = filt(5, 1, 0, 120.0f), b1 = filt(4, 1, 0, 700.0f), b2 = filt(4, 1, 1, 3000.0f), hi = filt(6, 1, 0, 9000.0f);
  for (bool watched : {false, true}) {
    INFO("taps watched " << watched);
    // An EQ as the schedule lays it out: each band's L / R, then its taps (its input and output); a band's output
    // buffer reused by the band after next (what a tap of the band between reads, so a watched tap cuts the loop).
    std::vector<ChainMember> eq = {svfM(lo, 0, 2), svfM(lo, 1, 3), tapM(0, 1, 2, 3, watched), svfM(b1, 2, 4),
                                   svfM(b1, 3, 5), tapM(2, 3, 4, 5, watched), svfM(b2, 4, 2), svfM(b2, 5, 3),
                                   tapM(4, 5, 2, 3, watched), svfM(hi, 2, 6), svfM(hi, 3, 7)};
    checkChain(eq);
  }
  // Singles (a channel reading its neighbour's output), a pattern x, in place, 9 units (more than one loop).
  checkChain({svfM(b1, 0, 2), svfM(b2, 2, 3), svfM(lo, -1, 4), svfM(hi, 3, 3), svfM(b1, 1, 5), svfM(b2, 0, 6),
              svfM(lo, 5, 5), svfM(hi, 6, 7), svfM(b1, 7, 7), svfM(b2, 4, 4), svfM(lo, 1, 2), svfM(hi, 0, 6)});
  // PX.6: a mono EQ (each band reads the one before, all x Blk: no call pairs, the SingleUnits loop), one in place;
  // and 9 such units (two loops).
  checkChain({svfM(lo, 0, 2), svfM(b1, 2, 3), svfM(b2, 3, 3), svfM(hi, 3, 4)});
  checkChain({svfM(lo, 0, 2), svfM(b1, 2, 3), svfM(b2, 3, 4), svfM(hi, 4, 5), svfM(lo, 5, 6), svfM(b1, 6, 7),
              svfM(b2, 7, 2), svfM(hi, 2, 3), svfM(lo, 3, 4)});
  // Not chainable: four sections, a moving cutoff.
  ChainMember ramp = svfM(b2, 3, 5);
  ramp.rampCutoff = true;
  checkChain({svfM(lo, 0, 2), svfM(lo, 1, 3), svfM(filt(0, 4, 0, 500.0f), 2, 4), svfM(b1, 3, 6), ramp, svfM(hi, 4, 7)});
}

// ---- EQ.1b: state size, param ramps, exactness at rest ---------------------------------------------------------------
namespace {

// A ramp of cutoff, q and gain over 20 ms (960 frames at 48 kHz), with the param ramp kernel's arithmetic
// (target − inc·rem: within a few ulp of its line), held before and after.
struct Ramp {
  const char* name;
  float from[3], to[3];
};
constexpr Ramp kRamps[] = {
    {"fc 100 -> 10k", {100, 0.7071f, 4}, {10000, 0.7071f, 4}},
    {"fc 10k -> 100", {10000, 0.7071f, 4}, {100, 0.7071f, 4}},
    {"fc 20 -> 19.9k", {20, 0.7071f, 4}, {19900, 0.7071f, 4}},  // (VS.40: from 20 kHz on a low pass is open)
    {"fc 19.9k -> 20", {19900, 0.7071f, 4}, {20, 0.7071f, 4}},
    {"fc 1k -> 1.2k", {1000, 0.7071f, 4}, {1200, 0.7071f, 4}},
    {"q 0.5 -> 10 at 1k", {1000, 0.5f, 4}, {1000, 10, 4}},
    {"gain -18 -> +18 dB at 1k", {1000, 0.7071f, 0.1259f}, {1000, 0.7071f, 7.943f}},
    {"gain +18 -> -18 dB at 200", {200, 2.0f, 7.943f}, {200, 2.0f, 0.1259f}},
    {"all three", {300, 0.5f, 0.5f}, {5000, 3.0f, 3.0f}},
};
constexpr uint32_t kPre = 128, kRampLen = 960, kPost = 512, kRun = kPre + kRampLen + kPost;

float rampAt(const Ramp& r, uint32_t i, uint32_t t) {
  if (t < kPre) return r.from[i];
  const float inc = (r.to[i] - r.from[i]) / static_cast<float>(kRampLen);
  const float rem = static_cast<float>(kPre + kRampLen - 1) - static_cast<float>(t);
  return rem > 0.0f ? r.to[i] - inc * rem : r.to[i];
}

// The kernel on 1 or 8 lanes (lane l: ramp ramps[l]), cutoff / q / gain Blk, in calls of 64 frames; per lane outputs.
std::vector<std::vector<float>> runRamps(const Filt& f, const std::vector<const Ramp*>& ramps, const std::vector<float>& x) {
  const uint32_t lanes = static_cast<uint32_t>(ramps.size());
  Rig r(lanes, 64);
  r.setPatterns({f});
  std::vector<std::vector<float>> out(lanes);
  for (uint32_t t0 = 0; t0 < kRun; t0 += 64) {
    const uint32_t n = std::min<uint32_t>(64, kRun - t0);
    for (uint32_t t = 0; t < n; ++t)
      for (uint32_t l = 0; l < lanes; ++l) {
        r.in[0][t * lanes + l] = x[t0 + t];
        for (uint32_t i = 0; i < 3; ++i) r.in[1 + i][t * lanes + l] = rampAt(*ramps[l], i, t0 + t);
      }
    r.call(n, 0x70u);
    for (uint32_t t = 0; t < n; ++t)
      for (uint32_t l = 0; l < lanes; ++l) out[l].push_back(r.out[t * lanes + l]);
  }
  return out;
}

// The reference: a design per frame (svfDesign of that frame's inputs, the kernel's float coefficients), run in double.
std::vector<double> perFrameDesign(const Filt& f, const Ramp& ramp, const std::vector<float>& x) {
  std::vector<double> y;
  std::vector<double> ic(2 * kSvfMaxStages, 0.0);
  std::vector<SvfSection> s(kSvfMaxStages);
  for (uint32_t t = 0; t < kRun; ++t) {
    Filt g = f;
    g.cutoff = rampAt(ramp, 0, t);
    g.q = rampAt(ramp, 1, t);
    g.gain = rampAt(ramp, 2, t);
    const uint32_t n = svfDesign(g.params(), s.data());
    double v = x[t];
    for (uint32_t k = 0; k < n; ++k) {
      const SvfKernelCoefs c = svfKernelCoefs(s[k]);
      double& i1 = ic[2 * k];
      double& i2 = ic[2 * k + 1];
      const double w = v - i2;
      const double n1 = c.b1 * w + (c.d1 * i1 + i1), n2 = c.b2 * w + (c.b1 * i1 + i2);
      v = c.h1 * (i1 + n1) + (c.h2 * (i2 + n2) + c.m0 * v);
      i1 = n1;
      i2 = n2;
    }
    y.push_back(v);
  }
  return y;
}

}  // namespace

// AQ.5: a lane at rest is designed exactly when it is alone, in float beside lanes that move: the group's output is the
// 1-lane kernel's to -90 dB, no longer bit for bit.
TEST_CASE("svf (EQ.1b): 20 ms param ramps follow a design per frame within -90 dB, no clicks (every mode, 1 / 8 "
          "stages, both prewarps); 8 lanes = 1 lane within -90 dB") {
  pq::DenormalGuard dg;
  std::mt19937 rng(11);
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  std::vector<float> x(kRun);
  for (float& v : x) v = u(rng);
  double worstAll = -300.0;
  std::string worstWhere;
  for (uint32_t mode = 0; mode < kSvfModeCount; ++mode)
    for (uint32_t stages : {1u, 8u})
      for (uint32_t prewarp : {0u, 1u}) {
        const auto m = static_cast<SvfMode>(mode);
        if ((m == SvfMode::Bell || m == SvfMode::Notch) && stages > 1) continue;
        if (prewarp == 1 && stages > 1) continue;
        Filt f;
        f.mode = mode;
        f.stages = stages;
        f.prewarp = prewarp;
        std::vector<const Ramp*> all;
        for (const Ramp& r : kRamps) all.push_back(&r);
        const std::vector<const Ramp*> eight(all.begin(), all.begin() + 8);
        const auto got8 = runRamps(f, eight, x);
        for (size_t k = 0; k < all.size(); ++k) {
          const Ramp& r = *all[k];
          INFO(std::string(kModeNames[mode]) << " stages " << stages << (prewarp ? " bilinear " : " matched ") << r.name);
          const std::vector<float> got = runRamps(f, {&r}, x)[0];
          if (k < 8) {
            double d2 = 0.0, g2 = 0.0;
            for (size_t t = 0; t < got.size(); ++t) {
              d2 += (static_cast<double>(got[t]) - got8[k][t]) * (static_cast<double>(got[t]) - got8[k][t]);
              g2 += static_cast<double>(got[t]) * got[t];
            }
            CHECK(10.0 * std::log10(d2 / g2 + 1e-300) <= -90.0);
          }
          const std::vector<double> want = perFrameDesign(f, r, x);
          double e2 = 0.0, r2 = 0.0, emax = 0.0, rmax = 0.0;
          for (uint32_t t = 0; t < kRun; ++t) {
            const double d = got[t] - want[t];
            e2 += d * d;
            r2 += want[t] * want[t];
            emax = std::max(emax, std::fabs(d));
            rmax = std::max(rmax, std::fabs(want[t]));
          }
          const double db = 10.0 * std::log10(e2 / r2 + 1e-300);
          if (db > worstAll) {
            worstAll = db;
            worstWhere = std::string(kModeNames[mode]) + " s" + std::to_string(stages) + (prewarp ? " bil " : " mat ") + r.name;
          }
          CHECK(db <= -90.0);
          CHECK(emax <= 3e-4 * rmax);  // no click: the largest deviation is 70 dB below the signal
        }
      }
  MESSAGE("ramps vs a design per frame: worst " << worstAll << " dB (" << worstWhere << ")");
}

TEST_CASE("svf (EQ.1b): eight lanes on the same ramp are one filter (one design for the group), the 1-lane one within -90 dB") {
  pq::DenormalGuard dg;
  std::mt19937 rng(12);
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  std::vector<float> x(kRun);
  for (float& v : x) v = u(rng);
  for (uint32_t mode : {0u, 5u}) {
    Filt f;
    f.mode = mode;
    f.stages = 4;
    for (size_t k : {size_t{4}, size_t{8}}) {
      const Ramp& r = kRamps[k];
      INFO(std::string(kModeNames[mode]) << " " << r.name);
      const std::vector<float> one = runRamps(f, {&r}, x)[0];
      const auto eight = runRamps(f, std::vector<const Ramp*>(8, &r), x);
      for (uint32_t l = 1; l < 8; ++l) CHECK(std::memcmp(eight[0].data(), eight[l].data(), one.size() * 4) == 0);
      // VS.40: one lane designs a line a few times and goes between the designs, a group designs every frame.
      double apart = 0.0, size = 0.0;
      for (size_t t = 0; t < one.size(); ++t) {
        const double d = static_cast<double>(one[t]) - eight[0][t];
        apart += d * d, size += static_cast<double>(one[t]) * one[t];
      }
      CHECK(10.0 * std::log10(apart / size + 1e-300) <= -90.0);
    }
  }
}

// SH.1: the fit of a matched shelf looks at 16 frequencies. A sharp zero between two of them came out with any damping,
// down to none, and a High Shelf up or a Low Shelf down, designed as the opposite and turned over, had a POLE there: its
// peak up to 110 dB too high, ringing on for a minute.
namespace {

// How fast the slower one of a pair dies away, −ln |z| a sample: of s² + b·s + c with z = (1 + s) / (1 − s), and of a
// prototype's (w rad, Q).
double decayOf(double b, double c) {
  const double d = 0.25 * b * b - c;
  if (d < 0.0) return -0.5 * std::log1p(-2.0 * b / (1.0 + b + c));
  const auto of = [](double s) { return -std::log(std::fabs((1.0 - s) / (1.0 + s)) + 1e-300); };
  const double r = std::sqrt(d);
  return std::min(of(c / (0.5 * b + r)), of(0.5 * b + r));
}
double decayOfProto(double w, double q) {
  const double z = 0.5 / q;
  return z < 1.0 ? w * z : w / (z + std::sqrt(z * z - 1.0));
}

// How far a shelf's peak lies over its prototype's, dB: both looked for within half a width of the pole and the zero of
// its sharpest section, no further off.
double peakOver(const SvfParams& p) {
  SvfSection s[kSvfMaxStages];
  SvfProto a[kSvfMaxStages];
  const uint32_t n = svfDesign(p, s);
  svfPrototype(p, a);
  uint32_t sharp = 0;
  for (uint32_t k = 0; k < n; ++k)
    if (a[k].qp > a[sharp].qp) sharp = k;
  double made = -1e9, meant = -1e9;
  const SvfSection& S = s[sharp];
  const SvfProto& A = a[sharp];
  const double zeroMeant = A.wp * std::sqrt(A.cLp / A.cHp), zeroMade = 2.0 * std::atan(S.g * std::sqrt(S.cLp / S.cHp));
  for (const double at : {A.wp, zeroMeant, 2.0 * std::atan(S.g), zeroMade})
    for (const double off : {-0.5, -0.1, 0.0, 0.1, 0.5}) {
      const double w = std::min(at * std::exp(off / std::max(A.qp, 1.0)), 0.9999 * kPi);
      made = std::max(made, 20.0 * std::log10(std::abs(svfResponse(std::span<const SvfSection>(s, n), w))));
      meant = std::max(meant, 20.0 * std::log10(std::abs(svfAnalogResponse(std::span<const SvfProto>(a, n), w))));
    }
  return made - meant;
}

// What is wrong with a shelf's design, nothing: "".
//   finite     every coefficient, in the kernel's floats
//   damping    no pole and no zero dies away slower than 0.985 of its prototype's (the design lets it be a hundredth less,
//              so that an ordinary shelf stays the plain fit; the rest is this test's rounding), or it is gone, 60 dB down,
//              within kSoon samples all the same: above Nyquist and for the wide pairs (Q <= 1/2, real) the prototype's
//              own time is no measure, and nothing that short whistles
//   fitted     the bilinear section stands in where the fit has nothing: nowhere, so that no corner jumps to the next
//   peak       the peak itself (peakOver) at most kPeakOver dB over the prototype's, up to `peakTo` dB of gain a section
//              (the highest: 7 stages at Q 1.9, +24 dB, 17.6 kHz at 44.1 kHz, their sharpest section at Q 12, 1.22 dB; it
//              has a case of its own below). Not looked at: the curve beside it. With 30 dB and more in all, which no knob
//              has, it lies up to 4 dB too high near the top. One place may be further over, by the sharpest section: its
//              pole from 0.01 rad, where the matched design begins, to 0.015 (76 to 115 Hz at 48 kHz), a section Q over
//              300 and under 0.03 dB a section (16 stages and more, the whole shelf under 2 dB). There pole and zero lie
//              closer together than rounding in the fit can tell, and the peak comes out up to 6.4 dB too high (measured;
//              kPeakRounded). Everything else holds there as it does everywhere.
constexpr double kSoon = 200.0, kPeakOver = 1.25, kPeakRounded = 8.0;
bool roundingCounts(const SvfProto& sharpest, double dbSection) {
  return sharpest.wp < 0.015 && sharpest.qp > 300.0 && dbSection < 0.03;
}
std::string wrongShelf(const SvfParams& p, double peakTo) {
  SvfSection s[kSvfMaxStages], flat[kSvfMaxStages];
  SvfProto a[kSvfMaxStages];
  const uint32_t n = svfDesign(p, s);
  svfPrototype(p, a);
  SvfParams b = p;
  b.prewarp = SvfPrewarp::Bilinear;
  svfDesign(b, flat);
  uint32_t sharp = 0;
  for (uint32_t k = 0; k < n; ++k) {
    const SvfKernelCoefs c = svfKernelCoefs(s[k]);
    for (const float v : {c.d1, c.b1, c.b2, c.m0, c.h1, c.h2})
      if (!std::isfinite(v)) return "not finite";
    if (a[k].qp > a[sharp].qp) sharp = k;
    if (a[k].wp < 0.01) continue;  // (bilinear by its corner: its poles and zeros have the prototype's Q)
    // (the design's poles and its zeros; turned over, the other way round)
    const double low = a[k].wp, high = a[k].wp * std::sqrt(a[k].cLp / a[k].cHp), g2 = s[k].g * s[k].g;
    const double madeP = decayOf(s[k].g * s[k].k, g2);
    const double madeZ = decayOf(s[k].g * s[k].cBp / s[k].cHp, g2 * s[k].cLp / s[k].cHp);
    const double wantP = decayOfProto(a[k].invert ? high : low, a[k].qp);
    const double wantZ = decayOfProto(a[k].invert ? low : high, a[k].qp);
    const double soon = std::log(1000.0) / kSoon;
    if (madeP < std::min(0.985 * wantP, soon)) return "a pole rings " + std::to_string(wantP / madeP) + " times as long";
    if (madeZ < std::min(0.985 * wantZ, soon)) return "a zero rings " + std::to_string(wantZ / madeZ) + " times as long";
    if (std::memcmp(&s[k], &flat[k], sizeof(SvfSection)) == 0) return "a bilinear section";
  }
  if (std::fabs(p.gainDb) / n > peakTo) return "";  // (tens of dB over what the knobs have)
  const double over = peakOver(p);
  const double most = roundingCounts(a[sharp], std::fabs(p.gainDb) / n) ? kPeakRounded : kPeakOver;
  return over > most ? "its peak is " + std::to_string(over) + " dB too high" : "";
}

SvfParams shelfParams(bool low, double hz, double q, double db, uint32_t stages, double sr = kSr) {
  SvfParams p;
  p.mode = low ? SvfMode::LowShelf : SvfMode::HighShelf;
  p.cutoffHz = hz;
  p.q = q;
  p.gainDb = db;
  p.stages = stages;
  p.sampleRate = sr;
  return p;
}
std::string shelfName(const SvfParams& p) {
  return std::string(p.mode == SvfMode::LowShelf ? "low" : "high") + " shelf " + std::to_string(p.gainDb) + " dB, Q " +
         std::to_string(p.q) + ", " + std::to_string(p.stages) + " stages, " + std::to_string(p.cutoffHz) + " Hz at " +
         std::to_string(p.sampleRate);
}

// Everything the design clamps to, drawn at random (log-even in the corner, Q, gain and stages).
void shelvesAnywhere(int designs) {
  std::mt19937 rng(21);
  std::uniform_real_distribution<double> u(0.0, 1.0);
  int wrong = 0;
  std::string first;
  for (int i = 0; i < designs; ++i) {
    const double sr = std::array{44100.0, 48000.0, 96000.0}[static_cast<size_t>(i % 3)];
    const double hz = 5.0 * std::pow(0.49 * sr / 5.0, u(rng)), q = 0.01 * std::pow(1e4, u(rng));
    const double db = (u(rng) < 0.5 ? -0.01 : 0.01) * std::pow(12000.0, u(rng));
    const auto stages = static_cast<uint32_t>(std::pow(64.99, u(rng)));
    const SvfParams p = shelfParams(u(rng) < 0.5, hz, q, db, stages, sr);
    const std::string w = wrongShelf(p, 24.0);
    if (!w.empty() && wrong++ == 0) first = shelfName(p) + ": " + w;
  }
  INFO(first);
  CHECK(wrong == 0);
}

struct Whistler {
  double hz, q, db;
  uint32_t stages;
};
constexpr Whistler kWhistlers[] = {{7934.0, 40.0, 24.0, 1}, {7989.0, 12.0, 24.0, 4}, {90.5, 0.71, 6.0, 64}};

}  // namespace

TEST_CASE("svf (SH.1): a shelf dies away as its prototype and peaks no higher: where it whistled, and some of everywhere") {
  for (const Whistler& w : kWhistlers)
    for (const bool low : {false, true})
      for (const bool down : {false, true})
        for (int i = -20; i <= 20; ++i) {  // (a twelfth of an octave around it)
          const SvfParams p = shelfParams(low, w.hz * std::exp2(i / 480.0), w.q, down ? -w.db : w.db, w.stages);
          const std::string bad = wrongShelf(p, 24.0);
          INFO(shelfName(p) << ": " << bad);
          CHECK(bad.empty());
        }
  shelvesAnywhere(3000);
}

TEST_CASE("svf (SH.1): a shelf dies away as its prototype and peaks no higher: the whole range, and the knobs' evenly" *
          doctest::test_suite("slow")) {
  shelvesAnywhere(200000);
  int wrong = 0;
  std::string first;
  for (const uint32_t stages : {1u, 4u, 16u, 32u, 64u})
    for (const double q : {0.5, 0.501, 0.71, 1.0, 2.0, 4.0, 6.0, 8.0, 12.0, 20.0, 40.0, 100.0})
      for (const double db : {1.0, 6.0, 24.0})
        for (const bool low : {false, true})
          for (double hz = 20.0; hz < 0.49 * kSr;) {
            const SvfParams p = shelfParams(low, hz, q, low ? -db : db, stages);
            const std::string bad = wrongShelf(p, 24.0);
            if (!bad.empty() && wrong++ == 0) first = shelfName(p) + ": " + bad;
            const bool dense = (hz > 75.0 && hz < 95.0) || (hz > 7000.0 && hz < 8500.0);  // (where the worst were)
            hz *= std::exp2(dense ? 1.0 / 300.0 : 1.0 / 30.0);
          }
  INFO(first);
  CHECK(wrong == 0);
}

TEST_CASE("svf (SH.1): a Bell of up to 120 dB, up and down, has its gain at its corner and only finite coefficients") {
  int wrong = 0;
  std::string first;
  for (const double db : {24.0, 96.0, 97.0, 108.0, 120.0})
    for (const bool cut : {false, true})
      for (const double q : {0.1, 0.71, 2.0, 8.0, 40.0, 100.0})
        for (double hz = 20.0; hz < 0.49 * kSr; hz *= std::exp2(1.0 / 48.0)) {
          SvfParams p = shelfParams(false, hz, q, cut ? -db : db, 1);
          p.mode = SvfMode::Bell;
          SvfSection s;
          svfDesign(p, &s);
          const SvfKernelCoefs c = svfKernelCoefs(s);
          bool ok = true;
          for (const float v : {c.d1, c.b1, c.b2, c.m0, c.h1, c.h2}) ok = ok && std::isfinite(v);
          const std::span<const SvfSection> one(&s, 1);
          // (within half a dB; at -120 dB, a millionth of the input, float coefficients leave up to 2 dB)
          const double made = std::abs(svfResponse(one, 2.0 * kPi * hz / kSr)), meant = std::pow(10.0, p.gainDb / 20.0);
          if (!(ok && std::fabs(made - meant) < 0.06 * meant + 2e-7) && wrong++ == 0)
            first = std::to_string(p.gainDb) + " dB, Q " + std::to_string(q) + ", " + std::to_string(hz) + " Hz: " +
                    (ok ? std::to_string(20.0 * std::log10(made)) + " dB" : "not finite");
        }
  INFO(first);
  CHECK(wrong == 0);
}

TEST_CASE("svf (SH.1): a sharp Bell with a gain of 0 (-120 dB) whose corner moves puts out only finite samples") {
  pq::DenormalGuard dg;
  std::mt19937 rng(8);
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  for (const double sr : {48000.0, 96000.0})
    for (const float q : {8.0f, 20.0f, 40.0f})
      for (const bool audioRate : {false, true}) {  // (a new corner each call, or each sample)
        Rig r(1, 64, sr);
        r.setPatterns({Filt{60.0f, q, 0.0f, static_cast<uint32_t>(SvfMode::Bell)}});
        int bad = 0, calls = 0, after = 0;  // samples not finite; the calls they are in; samples once the corner has gone on
        for (uint32_t c = 0; c < 1200; ++c) {
          bool here = false;
          for (uint32_t t = 0; t < 64; ++t) {
            const double x = (c + (audioRate ? t / 64.0 : 0.0)) / 1000.0;
            r.in[0][t] = u(rng);
            r.in[1][t] = c < 1000 ? static_cast<float>(60.0 * std::pow(450.0 / 60.0, x)) : 2000.0f;
          }
          r.call(64, audioRate ? 0x7Cu : kAllSpl);
          for (uint32_t t = 0; t < 64; ++t)
            if (!(std::fabs(r.out[t]) < 4.0f)) here = true, ++bad, after += c > 1000;
          calls += here;
        }
        INFO("rate " << sr << ", Q " << q << std::string(audioRate ? ", a corner a sample: " : ", a corner a call: ") << bad
                     << " samples in " << calls << " of 1200 calls, " << after << " after the corner has gone on to 2 kHz");
        CHECK(bad == 0);
      }
}

// (Q 8 is the sharpest SECTION's, not the knob's: 8 stages at Q 2 have one of 14, 16 stages at Q 0.71 one of 10.) The rule
// for sharp sections has no say in these, and with it they would be up to 5 dB too high beside a peak near the top: a
// finished song would sound different. (Sharper ones near the top are off by more, whatever makes them.)
TEST_CASE("svf (SH.1): a shelf with no section sharper than Q 8 has its prototype's shape near the top") {
  struct Shelf {
    uint32_t stages;
    double q;
  };
  for (const Shelf& f : {Shelf{1, 0.71}, Shelf{1, 4.0}, Shelf{2, 0.71}, Shelf{2, 2.0}, Shelf{2, 4.0}, Shelf{4, 0.71},
                         Shelf{4, 2.0}, Shelf{8, 0.71}}) {
    double most = 0.0;
    std::string first;
    for (const double sr : {44100.0, 48000.0})
      for (const double db : {6.0, 12.0, 24.0})
        for (double hz = 5000.0; hz <= 20000.0; hz *= std::exp2(1.0 / 24.0)) {
          const SvfParams p = shelfParams(false, hz, f.q, db, f.stages, sr);
          std::array<SvfSection, kSvfMaxStages> s;
          std::array<SvfProto, kSvfMaxStages> want;
          const uint32_t n = svfDesign(p, s.data());
          svfPrototype(p, want.data());
          for (double w = 0.05; w < 2.0 * kPi * 20000.0 / sr; w += 0.01) {
            const double made = std::abs(svfResponse(std::span<const SvfSection>(s.data(), n), w));
            const double off =
                20.0 * std::log10(made / std::abs(svfAnalogResponse(std::span<const SvfProto>(want.data(), n), w)));
            if (std::fabs(off) <= most) continue;
            most = std::fabs(off);
            first = shelfName(p) + ": " + std::to_string(off) + " dB off at " + std::to_string(w * sr / (2.0 * kPi)) + " Hz";
          }
        }
    INFO(first);
    CHECK(most < 2.6);
  }
}

// The highest peak outside the place of rounding, so that kPeakOver is measured where it is reached.
TEST_CASE("svf (SH.1): a shelf's highest peak near the top: 6 and 7 stages, the sharpest section at Q 12") {
  struct Shelf {
    uint32_t stages;
    double q, hz;
  };
  double most = -1e9;
  std::string first;
  for (const Shelf& f : {Shelf{6, 2.19, 17241.0}, Shelf{7, 1.90, 17545.0}})
    for (int j = -6; j <= 6; ++j)
      for (int i = -60; i <= 60; ++i) {  // (a tenth of an octave to each side, Q 6 %)
        const SvfParams p = shelfParams(false, f.hz * std::exp2(i / 600.0), f.q * (1.0 + 0.01 * j), 24.0, f.stages, 44100.0);
        const std::string bad = wrongShelf(p, 24.0);
        INFO(shelfName(p) << ": " << bad);
        CHECK(bad.empty());
        const double over = peakOver(p);
        if (over > most) most = over, first = shelfName(p);
      }
  MESSAGE("the highest peak: " << most << " dB over the prototype's (" << first << ")");
  CHECK(most > 1.0);  // (it is the highest place still)
}

// The one place where the peak may be more than kPeakOver too high (wrongShelf), drawn densely: nothing else is wrong there.
TEST_CASE("svf (SH.1): where rounding in a shelf's fit counts, its peak is bounded and it dies away as its prototype") {
  std::mt19937 rng(22);
  std::uniform_real_distribution<double> u(0.0, 1.0);
  int wrong = 0, there = 0;
  std::string first;
  for (int i = 0; i < 6000; ++i) {
    const uint32_t stages = std::array{16u, 24u, 32u, 48u, 64u}[static_cast<size_t>(i % 5)];
    const double q = 5.0 * std::pow(8.0, u(rng)), db = (u(rng) < 0.5 ? -0.002 : 0.002) * std::pow(1000.0, u(rng));
    const double rad = 0.01 * std::pow(1.5, u(rng)), sr = i % 2 != 0 ? 44100.0 : 48000.0;
    const SvfParams p = shelfParams(u(rng) < 0.5, rad * sr / (2.0 * kPi), q, db, stages, sr);
    std::array<SvfProto, kSvfMaxStages> a;
    const uint32_t n = svfPrototype(p, a.data());
    const auto blunter = [](const SvfProto& x, const SvfProto& y) { return x.qp < y.qp; };
    there += roundingCounts(*std::max_element(a.begin(), a.begin() + n, blunter), std::fabs(db) / n) ? 1 : 0;
    const std::string w = wrongShelf(p, 24.0);
    if (!w.empty() && wrong++ == 0) first = shelfName(p) + ": " + w;
  }
  INFO(first);
  CHECK(wrong == 0);
  CHECK(there > 2000);
}

TEST_CASE("svf (SH.1): a shelf in the kernel rings no longer than the bilinear one: where it whistled, and moving through") {
  pq::DenormalGuard dg;
  // Noise for 0.1 s, the filter standing or on a line to `to`, then 0.1 s of nothing: the highest sample, and the highest
  // of the last 0.05 s.
  const auto run = [](const Whistler& w, const Whistler& to, uint32_t prewarp) {
    Rig r(1, 64);
    Filt f = filt(static_cast<uint32_t>(SvfMode::HighShelf), w.stages, prewarp, 1000.0f);
    r.setPatterns({f});
    std::mt19937 rng(5);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    std::pair<double, double> out{0.0, 0.0};
    const auto gain = [](double db) { return std::pow(10.0, db / 20.0); };
    for (uint32_t t0 = 0; t0 < 9600; t0 += 64) {
      for (uint32_t t = 0; t < 64; ++t) {
        const double x = std::min((t0 + t) / 4800.0, 1.0);
        r.in[0][t] = t0 < 4800 ? u(rng) : 0.0f;
        r.in[1][t] = static_cast<float>(w.hz + x * (to.hz - w.hz));
        r.in[2][t] = static_cast<float>(w.q + x * (to.q - w.q));
        r.in[3][t] = static_cast<float>(gain(w.db) + x * (gain(to.db) - gain(w.db)));
      }
      r.call(64, 0x70u);
      for (uint32_t t = 0; t < 64; ++t) {
        const double y = std::isfinite(r.out[t]) ? std::fabs(static_cast<double>(r.out[t])) : 1e30;
        out.first = std::max(out.first, y);
        if (t0 >= 7200) out.second = std::max(out.second, y);
      }
    }
    return out;
  };
  const auto db = [](double v) { return 20.0 * std::log10(v + 1e-30); };
  const auto check = [&](const Whistler& a, const Whistler& b) {
    const auto [high, late] = run(a, b, 0);
    const auto [highFlat, lateFlat] = run(a, b, 1);
    INFO("from " << a.hz << " Hz Q " << a.q << " " << a.db << " dB to " << b.hz << " Hz Q " << b.q << " " << b.db << " dB, "
                 << a.stages << " stages: " << db(high) << " dBFS (bilinear " << db(highFlat) << "), then " << db(late / high)
                 << " dB (" << db(lateFlat / highFlat) << ")");
    CHECK(db(high) <= db(highFlat) + 6.0);  // (the bilinear one's peak is as high but narrower, up to 4 dB less of a noise)
    CHECK(db(late / high) <= std::max(db(lateFlat / highFlat), -120.0) + 6.0);
  };
  for (const Whistler& w : kWhistlers) check(w, w);
  for (const uint32_t stages : {1u, 4u}) {
    check({300.0, 0.71, 2.0, stages}, {9000.0, 40.0, 24.0, stages});
    check({9000.0, 40.0, 24.0, stages}, {300.0, 2.0, 2.0, stages});
    check({4000.0, 12.0, 24.0, stages}, {8000.0, 40.0, 6.0, stages});
    check({7900.0, 8.0, 24.0, stages}, {8050.0, 40.0, 24.0, stages});
  }
}

TEST_CASE("svf (EQ.1b): after a ramp (and with gain ramped on a mode without a gain) the filter runs its exact design") {
  pq::DenormalGuard dg;
  for (uint32_t lanes : {1u, 8u})
    for (uint32_t mode : {0u, 4u, 5u, 6u}) {
      INFO("lanes " << lanes << " " << std::string(kModeNames[mode]));
      const Filt target = filt(mode, mode == 4 ? 1 : 6, 0, 2400.0f);
      // A: ramps from 300 Hz (and half the gain) to the target, its inputs Blk throughout (held after the ramp);
      // B: the target as a pattern from the start.
      Rig a(lanes, 64), b(lanes, 64);
      a.setPatterns({target});
      b.setPatterns({target});
      std::mt19937 rng(13);
      std::uniform_real_distribution<float> u(-1.0f, 1.0f);
      auto block = [&](uint32_t t0, bool noise) {
        for (uint32_t t = 0; t < 64; ++t) {
          const float frac = std::min(1.0f, static_cast<float>(t0 + t) / 960.0f);
          for (uint32_t l = 0; l < lanes; ++l) {
            const float xv = noise ? u(rng) : 0.0f;
            a.in[0][t * lanes + l] = xv;
            b.in[0][t * lanes + l] = xv;
            a.in[1][t * lanes + l] = 300.0f + (target.cutoff - 300.0f) * frac;
            a.in[2][t * lanes + l] = target.q;
            // a lowpass ignores its gain: ramped all the time here, it must not move the filter
            a.in[3][t * lanes + l] = mode == 0 ? 0.5f + 0.001f * static_cast<float>(t0 + t)
                                               : target.gain * (0.5f + 0.5f * frac);
          }
        }
        a.call(64, 0x70u);
        b.call(64, kAllSpl);
      };
      uint32_t t0 = 0;
      for (; t0 < 1600; t0 += 64) block(t0, true);
      // Silence until both have decayed to exactly 0 (FTZ), then the same noise: the same bits iff the same coefficients.
      for (int k = 0; k < 2000; ++k, t0 += 64) {
        block(t0, false);
        if (decayStateSmall(Atom::Svf, a.state.data(), 0.0f) && decayStateSmall(Atom::Svf, b.state.data(), 0.0f)) break;
      }
      REQUIRE(decayStateSmall(Atom::Svf, a.state.data(), 0.0f));
      REQUIRE(decayStateSmall(Atom::Svf, b.state.data(), 0.0f));
      bool same = true;
      for (int k = 0; k < 8; ++k, t0 += 64) {
        block(t0, true);
        same = same && std::memcmp(a.out.data(), b.out.data(), static_cast<size_t>(64) * lanes * 4) == 0;
      }
      CHECK(same);
    }
}

TEST_CASE("svf (EQ.1b): the state is sized by its sections; a state holds what it was sized for and no more") {
  StateInit init;
  init.svfSections = 1;
  init.lanes = 1;
  CHECK(stateBytes(Atom::Svf, init) <= 1024);
  CHECK(stateBytes(Atom::Svf, init) == kSvfHeaderBytes + 96);  // 22 fields of 4 bytes, rounded to 32
  init.lanes = 8;
  CHECK(stateBytes(Atom::Svf, init) == kSvfHeaderBytes + kSvfFields * 32);
  init.svfSections = 64;
  CHECK(stateBytes(Atom::Svf, init) == sizeof(SvfState));
  init.svfSections = 0;  // clamped to 1 … 64
  CHECK(stateBytes(Atom::Svf, init) == kSvfHeaderBytes + kSvfFields * 32);
  // A 2-section state: a 2-stage lowpass in it is its design; a 64-stage const runs its first 2 sections and never
  // writes past the state (param and audio rate).
  pq::DenormalGuard dg;
  for (uint32_t lanes : {1u, 8u}) {
    INFO("lanes " << lanes);
    StateInit si;
    si.lanes = lanes;
    si.svfSections = 2;
    const size_t bytes = stateBytes(Atom::Svf, si);
    pq::AlignedBuffer<uint8_t> mem(bytes + 256);
    std::memset(mem.data() + bytes, 0xA5, 256);
    initState(Atom::Svf, mem.data(), si);
    Rig r(lanes, 64);
    for (uint32_t stages : {2u, 64u}) {
      r.setPatterns({filt(0, stages, 0, 1000.0f)});
      for (uint32_t i = 0; i < 64 * 8; ++i) {
        r.in[0][i] = std::sin(0.05f * static_cast<float>(i));
        r.in[1][i] = 900.0f + static_cast<float>(i);  // audio rate: the segment fields too
      }
      if (stages == 2) {  // the impulse response of the sized state = svfResponse
        Rig full(lanes, 64);  // the full-size state, the same inputs
        for (uint32_t k = 0; k < 7; ++k)
          for (uint32_t i = 0; i < 64 * 8; ++i) full.in[k][i] = r.in[k][i];
        full.call(64, kAllSpl);
        const float* ins[7];
        for (uint32_t i = 0; i < 7; ++i) ins[i] = r.in[i].data();
        float* outs[1] = {r.out.data()};
        const KernelArgs ka{ins, outs, mem.data(), nullptr, 64, 7, 1, kAllSpl};
        findKernel(Atom::Svf, lanes, kAllSpl)(ka);
        CHECK(std::memcmp(full.out.data(), r.out.data(), static_cast<size_t>(64) * lanes * 4) == 0);
      }
      const float* ins[7];
      for (uint32_t i = 0; i < 7; ++i) ins[i] = r.in[i].data();
      float* outs[1] = {r.out.data()};
      for (uint32_t spl : {kAllSpl, 0x7Cu}) {
        const KernelArgs ka{ins, outs, mem.data(), nullptr, 64, 7, 1, spl};
        findKernel(Atom::Svf, lanes, spl)(ka);
      }
      bool finite = true;
      for (uint32_t i = 0; i < 64 * lanes; ++i) finite = finite && std::isfinite(r.out[i]);
      CHECK(finite);
    }
    bool canary = true;
    for (size_t i = 0; i < 256; ++i) canary = canary && mem[bytes + i] == 0xA5;
    CHECK(canary);
  }
}

TEST_CASE("svf (EQ.1b): no allocation on the ramp, lane-follow and held-block paths (1 and 8 lanes)") {
  pq::DenormalGuard dg;
  uint64_t violations = 0;
  for (uint32_t lanes : {1u, 8u})
    for (uint32_t mode : {0u, 5u}) {
      Rig r(lanes, 64);
      r.setPatterns({filt(mode, 8, 0, 1000.0f)});
      violations += pq::alloc_trap::countRtViolations([&] {
        for (uint32_t t0 = 0; t0 + 64 <= kRun; t0 += 64) {  // a ramp (segments; 8 lanes on one ramp: followed), held
          for (uint32_t t = 0; t < 64; ++t)
            for (uint32_t l = 0; l < lanes; ++l) {
              r.in[0][t * lanes + l] = 0.25f;
              for (uint32_t i = 0; i < 3; ++i) r.in[1 + i][t * lanes + l] = rampAt(kRamps[8], i, t0 + t);
            }
          r.call(64, 0x70u);
        }
      });
    }
  CHECK(violations == 0);
}

// ---- OP.3: the per-call key (mode / stages / prewarp → enums; no CRT call per block) ---------------------------------
namespace {

// atom_state.h SvfState: a lane's key word for a filter's settings.
uint32_t keyWord(const Filt& f) {
  const SvfParams p = f.params();
  return 1u | static_cast<uint32_t>(p.mode) << 1 | static_cast<uint32_t>(p.prewarp) << 4 | p.stages << 8;
}

SvfState& stateOf(Rig& r) { return *reinterpret_cast<SvfState*>(r.state.data()); }

// Section s, field f (4 … 9: d1 b1 b2 m0 h1 h2), lane l of the rig's state.
float secField(Rig& r, uint32_t s, uint32_t f, uint32_t l) {
  const uint32_t w = r.lanes == 8 ? 8u : 1u;
  return stateOf(r).sec[(static_cast<size_t>(s) * kSvfFields + f) * w + l];
}

// Lane l holds f's key and count, and the identity in its sections from the count on; `exact` (param rate): the
// sections below it are f's design.
void checkLane(Rig& r, uint32_t l, const Filt& f, bool exact) {
  const SvfState& st = stateOf(r);
  const SvfParams p = f.params();
  CHECK(st.key[l] == keyWord(f));
  SvfSection secs[kSvfMaxStages];
  const uint32_t n = svfDesign(p, secs);
  CHECK(n == svfSectionCount(p.mode, p.stages));
  CHECK(st.count[l] == n);
  bool ok = true;
  for (uint32_t s = 0; s < kSvfMaxStages; ++s) {
    if (s < n && !exact) continue;
    const SvfKernelCoefs c = s < n ? svfKernelCoefs(secs[s]) : SvfKernelCoefs{};
    const float want[6] = {c.d1, c.b1, c.b2, c.m0, c.h1, c.h2};
    for (uint32_t k = 0; k < 6; ++k) ok = ok && secField(r, s, 4 + k, l) == want[k];
  }
  CHECK(ok);
  if (exact) CHECK(st.exact[l] == 1);
}

// Settings that differ from their neighbours in one of mode / stages / prewarp (cutoff, q and gain the same throughout;
// one step to 17 sections, the double cascade, and back).
std::vector<Filt> keySequence() {
  std::vector<Filt> seq;
  auto add = [&](uint32_t mode, uint32_t stages, uint32_t prewarp) {
    Filt f;
    f.mode = mode;
    f.stages = stages;
    f.prewarp = prewarp;
    f.cutoff = 700.0f;
    f.q = 0.9f;
    f.gain = 2.0f;
    seq.push_back(f);
  };
  add(0, 4, 0);
  add(1, 4, 0);   // mode
  add(1, 8, 0);   // stages
  add(1, 8, 1);   // prewarp
  add(0, 8, 1);   // mode
  add(0, 2, 1);   // stages
  add(0, 2, 0);   // prewarp
  add(4, 2, 0);   // a bell: one section, a gain mode
  add(5, 2, 0);   // shelves
  add(5, 2, 1);
  add(6, 3, 1);
  add(7, 3, 1);
  add(7, 17, 1);  // 17 sections: double
  add(2, 17, 1);
  add(2, 1, 1);   // float again
  add(3, 1, 1);
  add(3, 1, 0);
  return seq;
}

// x: noise; audio: the cutoff a curve (no two frames on a line: a design per frame), the same in every lane.
void fillBlock(Rig& r, std::mt19937& rng, bool audio, uint32_t t0) {
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  for (uint32_t t = 0; t < 64; ++t)
    for (uint32_t l = 0; l < r.lanes; ++l) {
      r.in[0][t * r.lanes + l] = u(rng);
      if (audio) r.in[1][t * r.lanes + l] = 700.0f * std::exp(0.004f * static_cast<float>((t0 + t) % 300));
    }
}

}  // namespace

TEST_CASE("svf (OP.3): mode / stages / prewarp inputs round half away from zero and clamp, as std::lround did (every "
          "float around every tie and integer, a fine sweep, NaN, infinities)") {
  auto want = [](float v, uint32_t lo, uint32_t hi) -> uint32_t {  // the conversion before OP.3
    if (!(v >= static_cast<float>(lo))) return lo;
    if (v >= static_cast<float>(hi)) return hi;
    return static_cast<uint32_t>(std::lround(v));
  };
  const float inf = std::numeric_limits<float>::infinity();
  std::vector<float> vals = {std::nanf(""), -inf, inf, -1.0f, -0.0f, 0.0f, 1e-30f, 1e30f, -1e30f};
  for (int k = 0; k <= 66; ++k)
    for (float base : {static_cast<float>(k), static_cast<float>(k) + 0.5f}) {
      float lo = base, hi = base;
      vals.push_back(base);
      for (int i = 0; i < 4; ++i) {
        lo = std::nextafter(lo, -1e9f);
        hi = std::nextafter(hi, 1e9f);
        vals.push_back(lo);
        vals.push_back(hi);
      }
    }
  for (uint32_t i = 0; i < 70 * 4096; ++i) vals.push_back(static_cast<float>(i) / 4096.0f * 1.0009765625f - 1.0f);
  uint32_t bad = 0;
  for (float v : vals) {
    const SvfParams p = svfParamsFromInputs(1000.0f, 1.0f, 1.0f, v, v, v, kSr);
    const bool ok = static_cast<uint32_t>(p.mode) == want(v, 0, kSvfModeCount - 1) && p.stages == want(v, 1, kSvfMaxStages) &&
                    (p.prewarp == SvfPrewarp::Bilinear) == (v >= 0.5f);
    bad += ok ? 0u : 1u;
  }
  CHECK(bad == 0);
}

TEST_CASE("svf (OP.3): a changed mode / stages / prewarp input switches the lane's key on the call it changes (param and "
          "audio rate, 1 and 8 lanes, one lane of a group alone too)") {
  pq::DenormalGuard dg;
  const std::vector<Filt> seq = keySequence();
  for (uint32_t lanes : {1u, 8u})
    for (bool audio : {false, true})
      for (bool oneLane : {false, true}) {  // 8 lanes: lane 3 changes a call before the others
        if (oneLane && lanes == 1) continue;
        Rig r(lanes, 64);
        std::mt19937 rng(21);
        // Every setting for two calls (the second: nothing changed), the sequence twice (a key held before comes back).
        uint32_t t0 = 0;
        for (uint32_t step = 0; step < 4 * seq.size(); ++step) {
          std::vector<Filt> f(8, seq[(step / 2) % seq.size()]);
          if (oneLane) f[3] = seq[((step + 1) / 2) % seq.size()];
          INFO("lanes " << lanes << std::string(audio ? " audio" : " param") << std::string(oneLane ? " lane 3 ahead" : "")
                        << " step " << step << " " << f[0].name());
          r.setPatterns(f);
          fillBlock(r, rng, audio, t0);
          r.call(64, audio ? 0x7Cu : kAllSpl);
          t0 += 64;
          for (uint32_t l = 0; l < lanes; ++l) checkLane(r, l, f[l], !audio);
          bool finite = true;
          for (uint32_t i = 0; i < 64 * lanes; ++i) finite = finite && std::isfinite(r.out[i]);
          CHECK(finite);
        }
      }
}

TEST_CASE("svf (OP.3): after a state reset (the whole state, or one lane of a group) the same inputs design again: the "
          "reset filter is a fresh one, bit for bit") {
  pq::DenormalGuard dg;
  const Filt f = keySequence()[2];  // an 8-stage highpass
  for (uint32_t lanes : {1u, 8u})
    for (bool audio : {false, true})
      for (bool whole : {true, false}) {
        if (!whole && lanes == 1) continue;
        INFO("lanes " << lanes << std::string(audio ? " audio" : " param") << std::string(whole ? " whole state" : " lane 3"));
        Rig a(lanes, 64), keep(lanes, 64), fresh(lanes, 64);
        const std::vector<float> blank(fresh.state.data(), fresh.state.data() + fresh.state.size());  // the initial state
        a.setPatterns({f});
        keep.setPatterns({f});
        fresh.setPatterns({f});
        std::mt19937 rng(22);
        uint32_t t0 = 0;
        auto block = [&](bool withFresh) {
          fillBlock(a, rng, audio, t0);
          for (uint32_t k = 0; k < 2; ++k) {
            std::copy_n(a.in[k].data(), 64 * 8, keep.in[k].data());
            std::copy_n(a.in[k].data(), 64 * 8, fresh.in[k].data());
          }
          a.call(64, audio ? 0x7Cu : kAllSpl);
          keep.call(64, audio ? 0x7Cu : kAllSpl);
          if (withFresh) fresh.call(64, audio ? 0x7Cu : kAllSpl);
          t0 += 64;
        };
        for (int k = 0; k < 5; ++k) block(false);
        // The reset: every word of the state (whole), or lane 3's word of every [8] array, back to its initial value.
        for (size_t w = 0; w < blank.size(); ++w)
          if (whole || w % 8 == 3) a.state[w] = blank[w];
        CHECK(stateOf(a).key[whole ? 0 : 3] == 0);
        bool same = true, others = true;
        for (int k = 0; k < 4; ++k) {
          block(true);  // `fresh` starts here: the same frames as `a` from the reset on
          for (uint32_t l = 0; l < lanes; ++l) {
            checkLane(a, l, f, !audio);
            for (uint32_t t = 0; t < 64; ++t) {
              const uint32_t got = std::bit_cast<uint32_t>(a.out[t * lanes + l]);
              if (whole || l == 3) same = same && got == std::bit_cast<uint32_t>(fresh.out[t * lanes + l]);
              else others = others && got == std::bit_cast<uint32_t>(keep.out[t * lanes + l]);
            }
          }
        }
        CHECK(same);    // the reset lanes: a fresh filter
        CHECK(others);  // the other lanes of the group: as if nothing happened
      }
}

// ---- CP.1: uniform cascades design one section; free lanes (KernelArgs::laneMask) design nothing ------------------
TEST_CASE("svf (CP.1): a bandpass / notch / allpass cascade is its 1-stage design repeated, bit for bit") {
  for (uint32_t mode : {2u, 3u, 7u})
    for (uint32_t prewarp : {0u, 1u})
      for (float fc : {5.0f, 61.0f, 440.0f, 9000.0f, 23000.0f})
        for (uint32_t stages : {2u, 17u, 32u, 64u}) {
          Filt f;
          f.mode = mode;
          f.prewarp = prewarp;
          f.cutoff = fc;
          f.q = 3.5f;
          f.stages = stages;
          SvfSection many[kSvfMaxStages], one[kSvfMaxStages];
          const uint32_t n = svfDesign(f.params(), many);
          f.stages = 1;
          REQUIRE(svfDesign(f.params(), one) == 1u);
          INFO(f.name() << " stages " << stages);
          CHECK(n == svfSectionCount(static_cast<SvfMode>(mode), stages));
          bool same = true;
          for (uint32_t k = 0; k < n; ++k) same = same && std::memcmp(&many[k], &one[0], sizeof(SvfSection)) == 0;
          CHECK(same);
        }
}

TEST_CASE("svf (CP.1): occupied lanes run bit-identically to an all-lanes call; a free half of a double cascade is 0") {
  pq::DenormalGuard dg;
  std::mt19937 rng(17);
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  // Lanes 0 … 3 share one audio-rate cutoff (they follow each other's designs), 4 … 7 another; float (8 stages) and
  // double (32) cascades; masks with a free lane between occupied ones (no follow across it) and with a free half.
  // CX.1: an allpass runs in float at any depth, so the double cascade is a lowpass.
  for (uint32_t stages : {8u, 32u})
    for (uint32_t mask : {0x0Du, 0x30u, 0x81u}) {
      INFO("stages " << stages << " mask " << mask);
      Filt f;
      f.mode = stages >= 17 ? 0 : 7;
      f.stages = stages;
      f.q = 2.0f;
      Rig all(8, 64), some(8, 64);
      all.setPatterns({f});
      some.setPatterns({f});
      constexpr uint32_t kSpl = kAllSpl & ~(1u << 1);  // the cutoff a block
      bool same = true, zero = true, finite = true;
      for (uint32_t blk = 0; blk < 40; ++blk) {
        for (uint32_t t = 0; t < 64; ++t)
          for (uint32_t l = 0; l < 8; ++l) {
            const double n = blk * 64.0 + t;
            const double hz = l < 4 ? 31.0 : 113.0;
            const float c = static_cast<float>(60.0 * std::pow(250.0, 0.5 + 0.5 * std::sin(n * 2.0 * kPi * hz / kSr)));
            const float x = u(rng);
            all.in[0][t * 8 + l] = some.in[0][t * 8 + l] = x;
            all.in[1][t * 8 + l] = some.in[1][t * 8 + l] = c;
          }
        all.call(64, kSpl);
        const float* ins[7];
        for (uint32_t i = 0; i < 7; ++i) ins[i] = some.in[i].data();
        float* outs[1] = {some.out.data()};
        const KernelFn fn = findKernel(Atom::Svf, 8, kSpl);
        REQUIRE(fn != nullptr);
        fn(KernelArgs{ins, outs, some.state.data(), nullptr, 64, 7, 1, kSpl, mask});
        for (uint32_t t = 0; t < 64; ++t)
          for (uint32_t l = 0; l < 8; ++l) {
            const float a = all.out[t * 8 + l], b = some.out[t * 8 + l];
            finite = finite && std::isfinite(b);
            if ((mask >> l) & 1u) same = same && std::memcmp(&a, &b, 4) == 0;
            else if (stages >= 17 && ((mask >> (l & 4u)) & 0xFu) == 0) zero = zero && b == 0.0f;
          }
      }
      CHECK(same);
      CHECK(zero);
      CHECK(finite);
    }
}

// AQ.5: a group of one mode that moves is designed in float, as a 1-lane filter is: the same bits. A mixed group's lanes are
// designed in double: from its first block on the lanes are close to their 1-lane runs, not equal.
TEST_CASE("svf (CP.1): a uniform group and a mixed one (every section kept) agree with the 1-lane kernel (bit for bit until "
          "the first mixed block, within -90 dB from there), across switches between them") {
  pq::DenormalGuard dg;
  std::mt19937 rng(23);
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  for (uint32_t stages : {6u, 24u}) {
    INFO("stages " << stages);
    Filt ap;
    ap.mode = 7;
    ap.stages = stages;
    ap.q = 1.5f;
    Filt lp = ap;
    lp.mode = 0;
    Rig r8(8, 64);
    std::vector<Rig> r1;
    for (uint32_t l = 0; l < 8; ++l) r1.emplace_back(1, 64);
    constexpr uint32_t kSpl = kAllSpl & ~(1u << 1);
    bool same = true, drifted = false;
    double apErr = 0.0;
    for (uint32_t blk = 0; blk < 60; ++blk) {
      // Blocks 20 … 39: lane 5 a lowpass (a mixed group: every section kept), else every lane an allpass (uniform).
      std::vector<Filt> f(8, ap);
      if (blk >= 20 && blk < 40) f[5] = lp;
      r8.setPatterns(f);
      for (uint32_t l = 0; l < 8; ++l) r1[l].setPatterns({f[l]});
      for (uint32_t t = 0; t < 64; ++t)
        for (uint32_t l = 0; l < 8; ++l) {
          const double n = blk * 64.0 + t;
          const float c = static_cast<float>(80.0 * std::pow(150.0, 0.5 + 0.5 * std::sin(n * 2.0 * kPi * (40.0 + 9.0 * (l % 3)) / kSr)));
          const float x = u(rng);
          r8.in[0][t * 8 + l] = r1[l].in[0][t] = x;
          r8.in[1][t * 8 + l] = r1[l].in[1][t] = c;
        }
      r8.call(64, kSpl);
      if (blk >= 20) drifted = true;
      for (uint32_t l = 0; l < 8; ++l) {
        r1[l].call(64, kSpl);
        const bool close = drifted;
        for (uint32_t t = 0; t < 64; ++t) {
          if (close) apErr = std::max(apErr, static_cast<double>(std::fabs(r8.out[t * 8 + l] - r1[l].out[t])));
          else same = same && std::memcmp(&r8.out[t * 8 + l], &r1[l].out[t], 4) == 0;
        }
      }
    }
    CHECK(same);
    CHECK(apErr <= 3e-5);  // −90 dB of the ±1 input
  }
}

// AQ.5: with a new cutoff every frame the kernel's coefficients are the float designs', not the reference's: 64 stages in
// series add up what one is off by (q 10: -102 dB), about what one float step of the cutoff input itself does.
TEST_CASE("svf (CX.1): deep allpass cascades run in float within -110 dB of the exact design in double (64 stages, q 0.5 / 2 "
          "/ 10, held at 20 Hz / 15 kHz; -95 dB with a new cutoff every frame)") {
  // The reference: the kernel's own float coefficients of the exact design at each frame's inputs, run through every
  // section in double (what the double cascade computed). A cutoff that jumps every frame is never on a ramp line: every
  // frame runs an exact design, no segment.
  pq::DenormalGuard dg;
  std::mt19937 rng(41);
  std::uniform_real_distribution<float> u(-1.0f, 1.0f), lc(std::log(20.0f), std::log(20000.0f));
  constexpr uint32_t kStages = 64, kBlocks = 150;
  double worst = -400.0;
  for (uint32_t mode : {7u})  // (not bandpass: 64 at 20 Hz, q 2, are −74 dB from double in float: it stays in double)
    for (float q : {0.5f, 2.0f, 10.0f})
      for (int held : {0, 1, 2}) {  // 0: a new cutoff every frame; 1: 20 Hz; 2: 15 kHz
        Filt f;
        f.mode = mode;
        f.stages = kStages;
        f.q = q;
        f.cutoff = held == 1 ? 20.0f : 15000.0f;
        const std::string what = held == 0 ? "allpass q " + std::to_string(q) + " cutoff per frame" : f.name() + " held";
        INFO(what);
        Rig r(1, 64);
        r.setPatterns({f});
        const uint32_t spl = held == 0 ? (kAllSpl & ~(1u << 1)) : kAllSpl;
        std::vector<double> ic1(kStages, 0.0), ic2(kStages, 0.0);
        SvfKernelCoefs c{};
        float designedAt = -1.0f;
        double err2 = 0.0, ref2 = 0.0;
        for (uint32_t blk = 0; blk < kBlocks; ++blk) {
          for (uint32_t t = 0; t < 64; ++t) {
            r.in[0][t] = u(rng);
            if (held == 0) r.in[1][t] = std::exp(lc(rng));
          }
          r.call(64, spl);
          for (uint32_t t = 0; t < 64; ++t) {
            const float fc = held == 0 ? r.in[1][t] : f.cutoff;
            if (fc != designedAt) {
              Filt g = f;
              g.cutoff = fc;
              SvfSection secs[kSvfMaxStages];
              (void)svfDesign(g.params(), secs);
              c = svfKernelCoefs(secs[0]);
              designedAt = fc;
            }
            double v = r.in[0][t];
            for (uint32_t s = 0; s < kStages; ++s) {
              const double x = v, w = x - ic2[s];
              const double n1 = c.b1 * w + (c.d1 * ic1[s] + ic1[s]);
              const double n2 = c.b2 * w + (c.b1 * ic1[s] + ic2[s]);
              v = c.h1 * (ic1[s] + n1) + (c.h2 * (ic2[s] + n2) + c.m0 * x);
              ic1[s] = n1;
              ic2[s] = n2;
            }
            const double e = r.out[t] - v;
            err2 += e * e;
            ref2 += v * v;
          }
        }
        const double db = 10.0 * std::log10(std::max(err2, 1e-300) / std::max(ref2, 1e-300));
        MESSAGE(what << ": float vs double " << db << " dB");
        worst = std::max(worst, db);
        CHECK(db <= (held == 0 ? -95.0 : -110.0));
      }
  MESSAGE("worst " << worst << " dB");
}

namespace {
// CX.2: the scalar design of a uniform section as svfDesign computed it before (std:: math), the reference for the
// vector one.
SvfSection scalarUniform(SvfMode mode, bool matchedPrewarp, double fc, double q, double sr) {
  fc = std::clamp(fc, 1e-3, 0.49 * sr);
  q = std::clamp(q, 0.01, 100.0);
  const double w0 = 2.0 * kPi * fc / sr;
  SvfSection s{};
  const double cBpProto = mode == SvfMode::Bandpass ? 1.0 / q : mode == SvfMode::Allpass ? -1.0 / q : 0.0;
  if (!(matchedPrewarp && w0 >= 0.01)) {
    s.g = std::tan(0.5 * w0);
    s.k = 1.0 / q;
    s.cHp = s.cLp = mode == SvfMode::Bandpass ? 0.0 : 1.0;
    s.cBp = cBpProto;
    return s;
  }
  const double z = 1.0 / (2.0 * q);
  double P, M, a2, omA2;
  if (z < 1.0) {
    const double e = std::exp(-z * w0), om = -std::expm1(-z * w0);
    const double th = w0 * std::sqrt(1.0 - z * z);
    P = om * om + 4.0 * e * std::sin(0.5 * th) * std::sin(0.5 * th);
    M = om * om + 4.0 * e * std::cos(0.5 * th) * std::cos(0.5 * th);
    a2 = e * e;
  } else {
    const double r = std::sqrt(z * z - 1.0);
    const double p1 = std::exp(-w0 / (z + r)), p2 = std::exp(-(z + r) * w0);
    P = std::expm1(-w0 / (z + r)) * std::expm1(-(z + r) * w0);
    M = (1.0 + p1) * (1.0 + p2);
    a2 = p1 * p2;
  }
  omA2 = -std::expm1(-2.0 * z * w0);
  s.g = std::sqrt(P / M);
  s.k = 2.0 * omA2 / (s.g * M);
  const double f1 = std::sin(0.5 * w0) * std::sin(0.5 * w0), f0 = std::cos(0.5 * w0) * std::cos(0.5 * w0);
  if (mode == SvfMode::Allpass) {
    s.cHp = s.cLp = 1.0;
    s.cBp = -s.k;
  } else if (mode == SvfMode::Notch) {
    s.cLp = 1.0;
    s.cHp = (P / M) * (f0 / f1);
  } else {
    const double f2 = 4.0 * f0 * f1, A0 = P * P, A1 = M * M, A2 = -4.0 * a2;
    const double Aw = A0 * f0 + A1 * f1 + A2 * f2;
    const double R2 = -A0 + A1 + 4.0 * (f0 - f1) * A2;
    const double B2 = (Aw - R2 * f1) / (4.0 * f1 * f1);
    const double B1 = std::max(R2 + 4.0 * (f1 - f0) * B2, 0.0);
    s.cHp = std::sqrt(B1) / M;
    s.cBp = 2.0 * std::sqrt(std::max(B2 + 0.25 * B1, 0.0)) / (s.g * M);
  }
  return s;
}
}  // namespace

TEST_CASE("svf (CX.2): the vector uniform design is the scalar one (g, k within 1e-12; the mix within 1e-12, a bandpass's "
          "within 1e-5 of its largest term), every lane's bits as if alone, its coefficients svfKernelCoefs' bit for bit") {
  // A matched bandpass's cHp = √B1 / M, B1 a difference of near-equal terms at a low cutoff and a high q: both designs
  // round it (std:: and SVML math differ in the last bits), to ~1e-6 of the mix there (the float coefficients the
  // kernel runs then differ by about that: the high-pass part of a narrow low bandpass, −120 dB of its output).
  std::mt19937 rng(77);
  std::uniform_real_distribution<double> lf(std::log(1e-3), std::log(30000.0)), lq(std::log(0.005), std::log(150.0));
  double worst = 0.0, worstBp = 0.0;
  std::string where;
  bool sameAlone = true;
  for (SvfMode mode : {SvfMode::Bandpass, SvfMode::Notch, SvfMode::Allpass})
    for (SvfPrewarp pw : {SvfPrewarp::Matched, SvfPrewarp::Bilinear})
      for (int rep = 0; rep < 400; ++rep) {
        double fc[8], q[8];
        for (uint32_t l = 0; l < 8; ++l) {
          fc[l] = std::exp(lf(rng));
          q[l] = l == 3 ? 0.5 : std::exp(lq(rng));  // damping exactly 1 (the real-pole edge) in one lane
        }
        const uint32_t n = 1 + static_cast<uint32_t>(rep % 8);
        SvfSection all[8], one[1];
        SvfKernelCoefs coefs[8], coef1[1];
        svfUniformSections(mode, pw, fc, q, n, kSr, all);
        svfUniformCoefs(mode, pw, fc, q, n, kSr, coefs);
        for (uint32_t l = 0; l < n; ++l) {
          svfUniformSections(mode, pw, &fc[l], &q[l], 1, kSr, one);
          svfUniformCoefs(mode, pw, &fc[l], &q[l], 1, kSr, coef1);
          const SvfKernelCoefs wantC = svfKernelCoefs(all[l]);
          sameAlone = sameAlone && std::memcmp(&all[l], &one[0], sizeof(SvfSection)) == 0 &&
                      std::memcmp(&coefs[l], &wantC, sizeof wantC) == 0 && std::memcmp(&coef1[0], &wantC, sizeof wantC) == 0;
          const SvfSection r = scalarUniform(mode, pw == SvfPrewarp::Matched, fc[l], q[l], kSr);
          const double got[5] = {all[l].g, all[l].k, all[l].cHp, all[l].cBp, all[l].cLp};
          const double want[5] = {r.g, r.k, r.cHp, r.cBp, r.cLp};
          const double mixScale = std::max({std::fabs(want[2]), std::fabs(want[3]), std::fabs(want[4])});
          for (uint32_t i = 0; i < 5; ++i) {
            if (want[i] == 0.0) {
              CHECK(got[i] == 0.0);
              continue;
            }
            const double e = std::fabs(got[i] - want[i]) / (i < 2 ? std::fabs(want[i]) : mixScale);
            double& w = mode == SvfMode::Bandpass && i >= 2 ? worstBp : worst;
            if (e > w) {
              w = e;
              if (&w == &worst)
                where = std::string(kModeNames[static_cast<int>(mode)]) + " fc " + std::to_string(fc[l]) + " q " +
                        std::to_string(q[l]) + " field " + std::to_string(i);
            }
          }
        }
      }
  MESSAGE("vector vs scalar uniform design: worst relative " << worst << " (" << where << "), bandpass mix " << worstBp);
  CHECK(sameAlone);
  CHECK(worst <= 1e-12);
  CHECK(worstBp <= 1e-5);
}
