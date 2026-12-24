// AQ.5: the svf kernel while its inputs move (src/dsp/src/svf_moving.h: designs in float, eight at once), against a design in
// double per frame run in double (svfDesign, svfKernelCoefs). Every mode the float designs cover (all but the shelves), 1 and
// 8 lanes, at 48 kHz and at 384 kHz (a filter in an x8 group):
//   paths     a slow and a fast LFO, one at 5.66 kHz (ticket 2026-12-21_21-47-30), a new cutoff every frame, Q and gain
//             moving with it (a bell's gain through 0 dB): the output within -90 dB of the reference; the lanes of a group
//             with few voices (AQ.27: each on its own) the full group's, bit for bit, its free lanes 0
//   designs   random points over the whole range of cutoff, Q and gain: finite, stable, and the kernel's step response to them
//   overdamped  Qs beyond the float designs' range take the exact ones
//   pair      one frame a call through the per-frame pair (a feedback loop's): the kernel's bits and state
//   switching a moving lane that comes to rest runs its exact design, one that starts moving goes on without a step; a lane
//             that changes mode or stages while it moves starts the sections it had not at rest
//   chain     a voice slice's svf calls and taps as one svfChain call (a stereo filter's channels share their designs): the
//             bits, states and rings of the calls one after the other
//   RtScope on all of it
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <numbers>
#include <random>
#include <string>
#include <vector>

#include "../../src/dsp/src/kernels_common.h"  // svfTwin
#include "pq/core/aligned_buffer.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/tap_ring.h"
#include "pq/dsp/atoms.h"
#include "pq/dsp/svf_design.h"

using namespace pq::dsp;

namespace {

constexpr double kPi = std::numbers::pi;
constexpr const char* kModeNames[] = {"lowpass", "highpass", "bandpass", "notch", "bell", "lowshelf", "highshelf", "allpass"};
constexpr uint32_t kFloatModes[] = {0, 1, 2, 3, 4, 7};

struct Point {
  float hz = 1000.0f, q = 0.70710678f, gain = 1.0f;
};
using Path = std::function<Point(uint32_t t)>;

struct Kernel {
  uint32_t lanes, mode, stages, prewarp;
  double sr;
  uint32_t laneMask = 0xFFu;
  pq::AlignedBuffer<float> state{sizeof(SvfState) / sizeof(float)};
  pq::AlignedBuffer<float> in[7], out{64 * 8};
  Kernel(uint32_t l, uint32_t m, uint32_t s, uint32_t p, double rate) : lanes(l), mode(m), stages(s), prewarp(p), sr(rate) {
    for (auto& b : in) b = pq::AlignedBuffer<float>(64 * 8);
    StateInit init;
    init.lanes = l;
    init.sampleRate = rate;
    initState(Atom::Svf, state.data(), init);
  }
  // `frames` of x through paths[lane] from frame t0 on; the output is appended to out[lane]. spl: inputs taken once per call.
  void run(uint32_t t0, uint32_t frames, const std::vector<float>& x, const std::vector<Path>& paths, std::vector<std::vector<float>>& to,
           uint32_t spl = 0x70u) {
    for (uint32_t l = 0; l < 8; ++l) {
      in[4][l] = static_cast<float>(mode);
      in[5][l] = static_cast<float>(stages);
      in[6][l] = static_cast<float>(prewarp);
    }
    for (uint32_t t = 0; t < frames; ++t)
      for (uint32_t l = 0; l < lanes; ++l) {
        const Point p = paths[l](t0 + t);
        in[0][t * lanes + l] = x[t0 + t];
        in[1][t * lanes + l] = p.hz;
        in[2][t * lanes + l] = p.q;
        in[3][t * lanes + l] = p.gain;
      }
    const float* ins[7];
    for (uint32_t i = 0; i < 7; ++i) ins[i] = in[i].data();
    float* outs[1] = {out.data()};
    const KernelFn fn = findKernel(Atom::Svf, lanes, spl);
    REQUIRE(fn != nullptr);
    KernelArgs a{ins, outs, state.data(), nullptr, frames, 7, 1, spl};
    a.laneMask = laneMask;
    {
      pq::RtScope rt;
      fn(a);
    }
    for (uint32_t t = 0; t < frames; ++t)
      for (uint32_t l = 0; l < lanes; ++l) to[l].push_back(out[t * lanes + l]);
  }
};

// The reference: each frame's design in double, the sections run in double. A bell at exactly 0 dB is designed as the identity
// without poles (its state would stand still for that one frame, a step in the sound when the gain passes through it):
// the reference takes the design one float above, whose poles are the neighbouring frames'.
struct Reference {
  uint32_t mode, stages, prewarp;
  double sr;
  std::vector<double> ic = std::vector<double>(2 * kSvfMaxStages, 0.0);
  std::vector<SvfSection> s = std::vector<SvfSection>(kSvfMaxStages);
  double step(double v, const Point& p) {
    const float gain = p.gain == 1.0f || std::isnan(p.gain) ? std::nextafter(1.0f, 2.0f) : p.gain;
    const uint32_t n = svfDesign(svfParamsFromInputs(p.hz, p.q, gain, static_cast<float>(mode), static_cast<float>(stages),
                                                     static_cast<float>(prewarp), sr),
                                 s.data());
    for (uint32_t k = 0; k < n; ++k) {
      const SvfKernelCoefs c = svfKernelCoefs(s[k]);
      double &i1 = ic[2 * k], &i2 = ic[2 * k + 1];
      const double w = v - i2;
      const double n1 = c.b1 * w + (c.d1 * i1 + i1), n2 = c.b2 * w + (c.b1 * i1 + i2);
      v = c.h1 * (i1 + n1) + (c.h2 * (i2 + n2) + c.m0 * v);
      i1 = n1;
      i2 = n2;
    }
    return v;
  }
};

std::vector<float> noise(uint32_t n, uint32_t seed) {
  std::mt19937 rng(seed);
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  std::vector<float> x(n);
  for (float& v : x) v = u(rng);
  return x;
}
// Hz `octaves` either way of `centre`, by a sine of `rate` Hz.
Path lfo(double sr, double centre, double octaves, double rate, double phase = 0.0, float q = 0.70710678f, float gain = 1.0f) {
  return [=](uint32_t t) {
    const double m = std::sin(2.0 * kPi * (rate * t / sr + phase));
    return Point{static_cast<float>(centre * std::exp2(octaves * m)), q, gain};
  };
}
double db(double e2, double r2) { return 10.0 * std::log10(e2 / std::max(r2, 1e-300) + 1e-300); }

}  // namespace

TEST_CASE("svf (AQ.5): a filter whose cutoff, Q or gain moves is within -90 dB of a design in double per frame (every mode but "
          "the shelves, 1 / 2 / 8 stages, both prewarps, 48 and 384 kHz); 8 lanes = 1 lane, bit for bit but for lines (VS.40)") {
  pq::DenormalGuard dg;
  constexpr uint32_t kFrames = 4096;
  const std::vector<float> x = noise(kFrames, 5);
  double worst = -300.0;
  std::string where;
  for (const uint32_t mode : kFloatModes)
    for (const uint32_t stages : {1u, 2u, 8u})
      for (const uint32_t prewarp : {0u, 1u})
        for (const double sr : {48000.0, 384000.0}) {
          if (stages > 1 && (mode == 3 || mode == 4)) continue;  // one section whatever the stages
          if (prewarp == 1 && (stages > 1 || sr != 48000.0)) continue;
          std::mt19937 rng(mode * 100 + stages);
          std::vector<Point> jumps(kFrames);
          for (Point& p : jumps) {
            std::uniform_real_distribution<float> u(0.0f, 1.0f);
            p = Point{20.0f * std::exp2(9.9f * u(rng)), 0.5f * std::exp2(4.0f * u(rng)), std::exp2(8.0f * u(rng) - 4.0f)};
          }
          const float g = 4.0f, cut = 0.2f;
          const std::vector<Path> paths = {
              lfo(sr, 1000.0, 1.5, 3.0, 0.1, 0.70710678f, g),
              lfo(sr, 1000.0, 3.0, 110.0, 0.0, 2.0f, cut),
              lfo(sr, 428.0, 3.6, 5661.0, 0.0, 4.4f, g),  // the ticket's
              lfo(sr, 150.0, 2.5, 8.0, 0.3, 12.0f, 0.5f),
              lfo(sr, 9000.0, 1.1, 40.0, 0.7, 25.0f, 2.0f),
              [&](uint32_t t) { return Point{jumps[t].hz, 1.3f, 3.0f}; },  // a new cutoff every frame
              [&](uint32_t t) { return jumps[t]; },                        // and Q, gain
              [&](uint32_t t) {  // Q and gain alone, the gain through 0 dB
                const double m = std::sin(2.0 * kPi * 30.0 * t / sr);
                return Point{700.0f, static_cast<float>(std::exp2(2.0 + 3.0 * m)), static_cast<float>(std::exp2(2.0 * m))};
              }};
          Kernel k8(8, mode, stages, prewarp, sr);
          std::vector<std::vector<float>> got8(8);
          for (uint32_t t = 0; t < kFrames; t += 64) k8.run(t, 64, x, paths, got8);
          for (const uint32_t voices : {0x40u, 0x24u, 0x92u, 0xE1u}) {  // AQ.27: 1 … 4 lanes hold one
            Kernel few(8, mode, stages, prewarp, sr);
            few.laneMask = voices;
            std::vector<std::vector<float>> got(8);
            bool silent = true;
            for (uint32_t t = 0, n; t < kFrames; t += n) {
              n = std::min(t % 5 == 0 ? 64u : t % 3 == 0 ? 7u : 45u, kFrames - t);
              few.run(t, n, x, paths, got);
              for (uint32_t l = 0; l < 8 && n >= 8; ++l)
                silent = silent && ((voices >> l & 1u) != 0 || std::all_of(got[l].end() - n, got[l].end(), [](float v) { return v == 0.0f; }));
            }
            bool same = true;
            for (uint32_t l = 0; l < 8; ++l)
              same = same && ((voices >> l & 1u) == 0 || std::memcmp(got[l].data(), got8[l].data(), kFrames * sizeof(float)) == 0);
            const std::string which = std::string(kModeNames[mode]) + " s" + std::to_string(stages) + ", voices " + std::to_string(voices);
            CAPTURE(which);
            CHECK(same);
            CHECK(silent);
          }
          for (uint32_t l = 0; l < 8; ++l) {
            const std::string which = std::string(kModeNames[mode]) + " s" + std::to_string(stages) +
                                      (prewarp ? " bilinear " : " matched ") + std::to_string(sr) + " Hz, path " + std::to_string(l);
            CAPTURE(which);
            Kernel k1(1, mode, stages, prewarp, sr);
            std::vector<std::vector<float>> got(1);
            for (uint32_t t = 0, n; t < kFrames; t += n) {  // other splits than the group's
              n = std::min({t % 5 == 0 ? 64u : t % 3 == 0 ? 7u : 13u, kFrames - t});
              k1.run(t, n, x, {paths[l]}, got);
            }
            // VS.40: a slow LFO is a line over a call (384 kHz: every one), which one lane designs a few times and a group every frame:
            // -100 dB apart, below what 16 bits hold.
            double apart = 0.0, size = 0.0;
            for (uint32_t t = 0; t < kFrames; ++t) {
              const double d = static_cast<double>(got[0][t]) - got8[l][t];
              apart += d * d, size += static_cast<double>(got8[l][t]) * got8[l][t];
            }
            CHECK(db(apart, size) <= -100.0);
            if (sr == 48000.0 && l != 0 && l != 3) CHECK(std::memcmp(got[0].data(), got8[l].data(), kFrames * sizeof(float)) == 0);
            Reference ref{mode, stages, prewarp, sr};
            double e2 = 0.0, r2 = 0.0;
            for (uint32_t t = 0; t < kFrames; ++t) {
              const double want = ref.step(x[t], paths[l](t));
              e2 += (got[0][t] - want) * (got[0][t] - want);
              r2 += want * want;
            }
            const double e = db(e2, r2);
            CHECK(e <= -90.0);
            if (e > worst) {
              worst = e;
              where = std::string(kModeNames[mode]) + " s" + std::to_string(stages) + (prewarp ? " bil" : " mat") + " sr " +
                      std::to_string(static_cast<int>(sr)) + " path " + std::to_string(l);
            }
          }
        }
  MESSAGE("moving inputs vs a design in double per frame: worst " << worst << " dB (" << where << ")");
}

TEST_CASE("svf (AQ.5): inputs beyond the float designs' range (very low Q high up), and any input at all, stay with the exact design") {
  pq::DenormalGuard dg;
  constexpr uint32_t kFrames = 2048;
  const std::vector<float> x = noise(kFrames, 6);
  for (const uint32_t mode : kFloatModes)
    for (const double sr : {44100.0, 48000.0}) {
      const std::string which = std::string(kModeNames[mode]) + " " + std::to_string(sr);
      CAPTURE(which);
      std::mt19937 rng(mode);
      std::uniform_real_distribution<float> u(0.0f, 1.0f);
      std::vector<Point> a(kFrames), b(kFrames);
      for (Point& p : a) p = Point{20.0f * std::exp2(10.0f * u(rng)), 0.01f * std::exp2(6.0f * u(rng)), std::exp2(4.0f * u(rng) - 2.0f)};
      for (Point& p : b) p = Point{1.0f * std::exp2(15.0f * u(rng)), 0.01f * std::exp2(13.3f * u(rng)), std::exp2(30.0f * u(rng) - 15.0f)};
      // Out of every range: as svf_design.h clamps them.
      const float odd[] = {0.0f, -5.0f, 1e9f, std::nanf(""), INFINITY, -INFINITY, 1e-30f};
      for (uint32_t t = 0; t < kFrames; t += 97) (t % 3 == 0 ? b[t].hz : t % 3 == 1 ? b[t].q : b[t].gain) = odd[(t / 97) % 7];
      const std::vector<Path> paths = {[&](uint32_t t) { return a[t]; }, [&](uint32_t t) { return b[t]; }};
      for (const Path& p : paths) {
        Kernel k(1, mode, 2, 0, sr);
        std::vector<std::vector<float>> got(1);
        for (uint32_t t = 0; t < kFrames; t += 64) k.run(t, 64, x, {p}, got);
        Reference ref{mode, 2, 0, sr};
        double e2 = 0.0, r2 = 0.0;
        for (uint32_t t = 0; t < kFrames; ++t) {
          const double want = ref.step(x[t], p(t));
          REQUIRE(std::isfinite(got[0][t]));
          e2 += (got[0][t] - want) * (got[0][t] - want);
          r2 += want * want;
        }
        CHECK(db(e2, r2) <= -80.0);
      }
    }
}

TEST_CASE("svf (AQ.5): from rest to moving and back without a step; at rest again the exact design runs; a new mode or stage "
          "count while moving starts its own sections at rest") {
  pq::DenormalGuard dg;
  constexpr double sr = 48000.0;
  constexpr uint32_t kFrames = 6144;
  const std::vector<float> x = noise(kFrames, 7);
  // At rest, an LFO for 2048 frames, at rest where it stopped.
  const Path stopGo = [&](uint32_t t) {
    const uint32_t m = std::clamp<uint32_t>(t, 2048, 4096) - 2048;
    return Point{static_cast<float>(900.0 * std::exp2(1.3 * std::sin(2.0 * kPi * 23.0 * m / sr))), 3.0f, 0.4f};
  };
  for (const uint32_t mode : kFloatModes)
    for (const uint32_t lanes : {1u, 8u}) {
      const std::string which = std::string(kModeNames[mode]) + " lanes " + std::to_string(lanes);
      CAPTURE(which);
      Kernel k(lanes, mode, 2, 0, sr);
      std::vector<std::vector<float>> got(lanes);
      const std::vector<Path> paths(lanes, stopGo);
      for (uint32_t t = 0; t < kFrames; t += 64) k.run(t, 64, x, paths, got);
      Reference ref{mode, 2, 0, sr};
      double e2 = 0.0, r2 = 0.0, emax = 0.0, rmax = 0.0;
      for (uint32_t t = 0; t < kFrames; ++t) {
        const double want = ref.step(x[t], stopGo(t));
        e2 += (got[lanes - 1][t] - want) * (got[lanes - 1][t] - want);
        r2 += want * want;
        emax = std::max(emax, std::fabs(got[lanes - 1][t] - want));
        rmax = std::max(rmax, std::fabs(want));
      }
      CHECK(db(e2, r2) <= -95.0);
      CHECK(emax <= 1e-4 * rmax);
      // At rest again: the coefficients of a filter that never moved (its output converges to that filter's exactly).
      Kernel still(lanes, mode, 2, 0, sr);
      std::vector<std::vector<float>> want(lanes), tail(lanes);
      const Point end = stopGo(kFrames);
      const std::vector<Path> held(lanes, [&](uint32_t) { return end; });
      const std::vector<float> quiet(1u << 16, 0.0f);
      // Both run silence until their states are gone, then the same input.
      for (uint32_t t = 0; t < (1u << 16) - 64; t += 64) {
        std::vector<std::vector<float>> drop(lanes);
        k.run(t, 64, quiet, held, drop);
        still.run(t, 64, quiet, held, drop);
      }
      std::vector<std::vector<float>> zeroA(lanes), zeroB(lanes);
      auto* sa = reinterpret_cast<SvfState*>(k.state.data());
      auto* sb = reinterpret_cast<SvfState*>(still.state.data());
      const uint32_t fields = lanes == 1 ? kSvfFields : kSvfFields * 8;
      for (uint32_t s = 0; s < 2; ++s)  // the states themselves may hold different last bits: start both at zero
        for (uint32_t f = 0; f < 4 * (lanes == 1 ? 1u : 8u); ++f) sa->sec[s * fields + f] = sb->sec[s * fields + f] = 0.0f;
      for (uint32_t t = 0; t < 1024; t += 64) {
        k.run(t, 64, x, held, tail);
        still.run(t, 64, x, held, want);
      }
      for (uint32_t l = 0; l < lanes; ++l) CHECK(std::memcmp(tail[l].data(), want[l].data(), 1024 * sizeof(float)) == 0);
    }
  // Stages 8 -> 2 -> 8 while the cutoff moves: the six sections that come back start from zero, as in a param-rate call.
  for (const uint32_t lanes : {1u, 8u}) {
    INFO("lanes " << lanes);
    const std::vector<Path> paths(lanes, lfo(sr, 800.0, 1.0, 12.0));
    Kernel k(lanes, 0, 8, 0, sr);
    std::vector<std::vector<float>> got(lanes);
    for (uint32_t t = 0; t < 1024; t += 64) k.run(t, 64, x, paths, got);
    k.stages = 2;
    for (uint32_t t = 1024; t < 2048; t += 64) k.run(t, 64, x, paths, got);
    const auto* st = reinterpret_cast<const SvfState*>(k.state.data());
    const uint32_t fields = lanes == 1 ? kSvfFields : kSvfFields * 8, width = lanes == 1 ? 1u : 8u;
    for (uint32_t s = 2; s < 8; ++s)
      for (uint32_t f = 0; f < 4 * width; ++f) CHECK(st->sec[s * fields + f] == 0.0f);
    k.stages = 8;
    for (uint32_t t = 2048; t < 3072; t += 64) k.run(t, 64, x, paths, got);
    for (const float v : got[lanes - 1]) REQUIRE(std::fabs(v) < 10.0f);
  }
}

// AQ.5: generated code calls a filter in a feedback loop through its per-frame pair (atoms.h "KernelFramePair").
TEST_CASE("svf (AQ.5): the per-frame pair gives what the kernel gives for one frame, bit for bit, and leaves its state") {
  pq::DenormalGuard dg;
  std::mt19937 rng(7);
  const auto uni = [&](double lo, double hi) { return lo + (hi - lo) * (rng() / 4294967296.0); };
  constexpr size_t kCall = offsetof(SvfState, call);  // `prepare`'s own words
  uint64_t outputs = 0, states = 0;
  for (int c = 0; c < 800; ++c) {
    const uint32_t lanes = c % 2 != 0 ? 8u : 1u, mode = rng() % 8, stages = rng() % 5 == 0 ? 1 + rng() % 40 : 1 + rng() % 8;
    const bool mixed = rng() % 8 == 0;
    StateInit si;
    si.lanes = lanes;
    si.sampleRate = rng() % 2 != 0 ? 48000.0 : 384000.0;
    si.svfSections = 40;
    const size_t bytes = stateBytes(Atom::Svf, si);
    pq::AlignedBuffer<float> a(bytes / 4), b(bytes / 4), init(bytes / 4);
    for (auto* s : {&a, &b, &init}) initState(Atom::Svf, s->data(), si);
    alignas(32) float v[7][8];
    double base[3][8], rate[3][8], depth[3][8];
    for (uint32_t l = 0; l < 8; ++l) {
      base[0][l] = 20.0 * std::pow(900.0, uni(0, 1));
      base[1][l] = std::pow(10.0, uni(-0.7, 1.4));
      base[2][l] = std::pow(10.0, uni(-1.2, 1.2));
      for (uint32_t i = 0; i < 3; ++i) {
        rate[i][l] = uni(0, 0.05);
        depth[i][l] = rng() % 3 == 0 ? 0.0 : uni(0, 1);
      }
      v[4][l] = static_cast<float>(mixed && rng() % 3 == 0 ? rng() % 8 : mode);
      v[5][l] = static_cast<float>(stages);
      v[6][l] = c % 5 == 0 ? 1.0f : 0.0f;
    }
    const uint32_t spl = 0x70u | rng() % 16;
    const KernelFn fn = findKernel(Atom::Svf, lanes, spl);
    const KernelFramePair pair = findKernelFramePair(Atom::Svf, lanes, spl);
    REQUIRE(fn != nullptr);
    REQUIRE(pair.prepare != nullptr);
    REQUIRE(pair.step != nullptr);
    uint32_t mask = lanes == 1 ? 1u : 0xFFu;
    int rest = 0;
    for (int t = 0; t < 240; ++t) {
      if (rest == 0 && rng() % 60 == 0) rest = 1 + static_cast<int>(rng() % 40);
      if (rest > 0) --rest;
      for (uint32_t l = 0; l < 8; ++l) {
        v[0][l] = static_cast<float>(uni(-1, 1));
        if (rest == 0) {
          for (uint32_t i = 0; i < 3; ++i) v[1 + i][l] = static_cast<float>(base[i][l] * std::exp2(depth[i][l] * std::sin(rate[i][l] * t)));
          if (rng() % 200 == 0) v[1][l] = static_cast<float>(20.0 * std::pow(900.0, uni(0, 1)));  // a jump
        }
        if (rng() % 3000 == 0) v[rng() % 4][l] = std::numeric_limits<float>::quiet_NaN();
        if (rng() % 3000 == 0) v[0][l] = std::numeric_limits<float>::infinity();
      }
      if (lanes == 8) {
        if (rng() % 50 == 0) mask = rng() & 0xFFu;
        const bool reset = rng() % 80 == 0, copied = rng() % 200 == 0;  // a voice starts in a lane; one moves to another
        const uint32_t from = rng() % 8, at = rng() % 8;
        for (auto* s : {&a, &b})
          for (size_t w = 0; w + 8 <= s->size(); w += 8) {
            if (reset) (*s)[w + at] = init[w + at];
            if (copied) (*s)[w + at] = (*s)[w + from];
          }
      }
      const float* ins[7] = {v[0], v[1], v[2], v[3], v[4], v[5], v[6]};
      alignas(32) float ya[8] = {}, yb[8] = {};
      float* const oa[1] = {ya};
      float* const ob[1] = {yb};
      KernelArgs ka{ins, oa, a.data(), nullptr, 1, 7, 1, spl}, kb{ins, ob, b.data(), nullptr, 1, 7, 1, spl};
      ka.laneMask = kb.laneMask = mask;
      {
        pq::RtScope rt;
        fn(ka);
        if (t % 8 == 0 && rng() % 6 != 0) pair.prepare(kb);  // (safe at any frame, or not at all)
        pair.step(kb);
      }
      for (uint32_t l = 0; l < lanes; ++l) outputs += ((mask >> l) & 1u) != 0 && std::memcmp(&ya[l], &yb[l], 4) != 0 ? 1u : 0u;
      if (t % 16 == 15) {
        const auto* pa = reinterpret_cast<const char*>(a.data());
        const auto* pb = reinterpret_cast<const char*>(b.data());
        states += std::memcmp(pa, pb, kCall) != 0 || std::memcmp(pa + kCall + 32, pb + kCall + 32, bytes - kCall - 32) != 0 ? 1u : 0u;
      }
    }
  }
  CHECK(outputs == 0);
  CHECK(states == 0);
}

// ---- A voice slice's calls as one (atoms.h svfChain, 8 lanes) --------------------------------------------------------------
namespace {

struct VoiceCall {
  bool tap = false, watched = false;
  int tapIn[4] = {};
  uint32_t mode = 0, stages = 1, warp = 0;
  int x = 0, cut = 2, out = 4;  // pool buffers; cut < 0: a pattern (Spl)
  bool qMoves = false, gainMoves = false;
  float q = 1.0f, gain = 2.0f;
};

// The calls' states, rings and a pool of 8-lane blocks: inputs 0 and 1, cutoffs 2, 3 and 6, Q 8, gain 9.
struct VoiceSlice {
  static constexpr uint32_t kMax = 128, kPool = 10;
  std::vector<VoiceCall> calls;
  std::vector<pq::AlignedBuffer<float>> state, pat;
  std::vector<std::unique_ptr<pq::TapRing>> rings;
  std::vector<pq::AlignedBuffer<float>> pool;
  explicit VoiceSlice(const std::vector<VoiceCall>& c) : calls(c) {
    for (uint32_t i = 0; i < kPool; ++i) {
      pool.emplace_back(kMax * 8);
      std::fill_n(pool.back().data(), kMax * 8, 0.0f);
    }
    for (const VoiceCall& k : calls) {
      StateInit init;
      init.lanes = 8;
      init.sampleRate = 48000.0;
      state.emplace_back(sizeof(SvfState) / sizeof(float));
      initState(Atom::Svf, state.back().data(), init);
      pat.emplace_back(6 * 8);
      rings.push_back(std::make_unique<pq::TapRing>(4, 4096, 1024));
      if (k.tap && k.watched) rings.back()->addReader();
    }
  }
  struct Args {
    std::vector<std::array<const float*, 7>> in;
    std::vector<std::array<float*, 1>> out;
    std::vector<KernelArgs> args;
    std::vector<const KernelArgs*> list;
    uint32_t sinks = 0;
  };
  void setup(Args& r, uint32_t frames, uint32_t laneMask, float hz, uint32_t oddLane) {
    r.in.resize(calls.size()), r.out.resize(calls.size()), r.args.resize(calls.size());
    for (size_t k = 0; k < calls.size(); ++k) {
      const VoiceCall& c = calls[k];
      if (c.tap) {
        for (uint32_t i = 0; i < 4; ++i) r.in[k][i] = pool[c.tapIn[i]].data();
        r.args[k] = KernelArgs{r.in[k].data(), nullptr, nullptr, rings[k].get(), frames, 4, 0, 0};
        r.sinks |= 1u << k;
      } else {
        float* const p = pat[k].data();
        for (uint32_t l = 0; l < 8; ++l) {
          p[l] = hz * (1.0f + 0.1f * static_cast<float>(l));
          p[8 + l] = c.q;
          p[16 + l] = c.gain;
          p[24 + l] = static_cast<float>(l == oddLane && k == 0 ? (c.mode + 1) % 8 : c.mode);
          p[32 + l] = static_cast<float>(c.stages);
          p[40 + l] = static_cast<float>(c.warp);
        }
        const uint32_t spl = 0x70u | (c.cut < 0 ? 2u : 0u) | (c.qMoves ? 0u : 4u) | (c.gainMoves ? 0u : 8u);
        r.in[k] = {pool[c.x].data(), c.cut < 0 ? p : pool[c.cut].data(), c.qMoves ? pool[8].data() : p + 8,
                   c.gainMoves ? pool[9].data() : p + 16, p + 24, p + 32, p + 40};
        r.out[k][0] = pool[c.out].data();
        r.args[k] = KernelArgs{r.in[k].data(), r.out[k].data(), state[k].data(), nullptr, frames, 7, 1, spl};
      }
      r.args[k].laneMask = laneMask;
      r.list.push_back(&r.args[k]);
    }
  }
  bool operator==(const VoiceSlice& o) const {
    for (size_t k = 0; k < calls.size(); ++k) {
      if (std::memcmp(state[k].data(), o.state[k].data(), sizeof(SvfState)) != 0 || rings[k]->written() != o.rings[k]->written()) return false;
      const auto n = static_cast<uint32_t>(std::min<uint64_t>(rings[k]->written(), 1024));
      std::vector<float> a(1024), b(1024);
      for (uint32_t c = 0; n != 0 && c < 4; ++c) {
        if (rings[k]->read(c, rings[k]->written() - n, n, a.data()) != o.rings[k]->read(c, rings[k]->written() - n, n, b.data())) return false;
        if (std::memcmp(a.data(), b.data(), n * sizeof(float)) != 0) return false;
      }
    }
    return true;
  }
};

}  // namespace

TEST_CASE("svf (AQ.5): svfChain of a voice slice (a stereo filter's channels on one design per frame) = its calls in order, bit "
          "for bit") {
  pq::DenormalGuard dg;
  std::mt19937 rng(11);
  const auto pick = [&](uint32_t n) { return rng() % n; };
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  uint64_t violations = 0;
  uint32_t bad = 0;
  std::string first;
  for (uint32_t c = 0; c < 150; ++c) {
    VoiceCall l;
    l.mode = pick(8);
    l.stages = pick(12) == 0 ? 20 : 1 + pick(l.mode == 7 ? 14 : 8);
    l.warp = pick(4) == 0;
    l.cut = pick(8) == 0 ? -1 : 2;
    l.q = 0.3f + 3.0f * (u(rng) + 1.0f);
    l.gain = std::exp2(3.0f * u(rng));
    l.qMoves = pick(4) == 0;
    l.gainMoves = pick(4) == 0;
    // The right channel: its cutoffs the left one's buffer, or one of its own with the same values, with a few others, with
    // none of them, or the same but in some blocks. Its output may be the left one's cutoff buffer.
    VoiceCall r = l;
    r.x = 1;
    r.out = pick(2) != 0 ? 5 : 2;
    const uint32_t cutoffs = pick(5);
    if (l.cut >= 0) r.cut = cutoffs == 0 ? 2 : 3;
    if (r.out == r.cut) r.out = 5;
    if (pick(8) == 0) r.stages = 1 + pick(8);
    if (pick(8) == 0) r.q += 0.1f;
    if (pick(10) == 0) r.x = 4;  // in series
    const auto tap = [&](int second) {
      VoiceCall t;
      t.tap = true;
      t.watched = pick(2) != 0;
      t.tapIn[0] = 0, t.tapIn[1] = second, t.tapIn[2] = 4, t.tapIn[3] = 1;
      return t;
    };
    std::vector<VoiceCall> calls{l};
    if (pick(2) != 0) calls.push_back(tap(pick(4) == 0 ? r.out : 1));
    if (pick(6) == 0) calls.push_back(tap(1));
    calls.push_back(r);
    if (pick(2) != 0) calls.push_back(tap(r.out));
    if (pick(4) == 0) {  // a third
      VoiceCall m = l;
      m.x = 4, m.cut = 6, m.out = 7;
      calls.push_back(m);
    }
    VoiceSlice a(calls), b(calls);
    const float hz = 800.0f * std::exp2(3.0f * u(rng));
    double phase = 0.0;
    uint32_t laneMask = 0xFFu;
    bool still = false;
    for (uint32_t blk = 0; blk < 24; ++blk) {
      const uint32_t frames = pick(5) == 0 ? 1 + pick(9) : pick(4) == 0 ? 1 + pick(VoiceSlice::kMax) : 64;
      if (pick(6) == 0) laneMask = rng() & 0xFFu;
      if (pick(6) == 0) still = !still;
      if (pick(12) == 0)
        for (auto* s : {&a, &b})
          for (VoiceCall& k : s->calls) k.stages = blk % 2 == 0 ? l.stages : std::max(1u, l.stages - 1);
      const uint32_t oddLane = pick(25) == 0 ? 3u : 8u;
      const bool other = cutoffs == 3 || (cutoffs == 4 && pick(4) == 0);
      for (uint32_t t = 0; t < frames; ++t) {
        if (!still) phase += 0.01;
        for (uint32_t i = 0; i < 8; ++i) {
          const float cut = hz * static_cast<float>(std::exp2(2.0 * std::sin(phase * 17.0 + i)));
          const float right = other ? cut * 1.01f : cutoffs == 2 && t % 7 == 3 && i == t / 7 % 8 ? cut * 1.00001f : cut;
          const float v[VoiceSlice::kPool] = {u(rng), u(rng), cut, right, 0.0f, 0.0f, cut * 0.7f, 0.0f,
                                              static_cast<float>(2.3 + 2.0 * std::sin(phase)), static_cast<float>(std::exp2(2.0 * std::sin(phase + i)))};
          for (uint32_t p = 0; p < VoiceSlice::kPool; ++p) a.pool[p][t * 8 + i] = b.pool[p][t * 8 + i] = v[p];
        }
      }
      VoiceSlice::Args ka, kb;
      a.setup(ka, frames, laneMask, hz, oddLane);
      b.setup(kb, frames, laneMask, hz, oddLane);
      for (size_t k = 0; k < calls.size(); ++k) findKernel(calls[k].tap ? Atom::SignalTap : Atom::Svf, 8, ka.args[k].splMask)(ka.args[k]);
      violations += pq::alloc_trap::countRtViolations([&] { svfChain(kb.list.data(), static_cast<uint32_t>(kb.list.size()), kb.sinks); });
      bool same = a == b;
      for (uint32_t p = 0; p < VoiceSlice::kPool; ++p) same = same && std::memcmp(a.pool[p].data(), b.pool[p].data(), frames * 32) == 0;
      if (same) continue;
      if (bad++ == 0) first = std::string(kModeNames[l.mode]) + " s" + std::to_string(l.stages) + ", cutoffs " + std::to_string(cutoffs) + ", block " + std::to_string(blk);
      break;
    }
  }
  CAPTURE(first);
  CHECK(bad == 0);
  CHECK(violations == 0);

  // Which pairs share: every mode but the shelves, with one cutoff (or two that differ by a rounding: 7); not where the
  // cutoffs, a Q or a count differ, nothing moves, or the second reads the first.
  for (uint32_t mode = 0; mode < 8; ++mode)
    for (uint32_t what = 0; what < 8; ++what) {
      VoiceCall l, r;
      l.mode = r.mode = mode;
      r.x = 1, r.cut = 3, r.out = 2;  // (the right output in the left one's cutoff buffer)
      if (what == 2) r.q = 2.0f;
      if (what == 3) r.stages = 3;
      if (what == 5) r.x = 4;
      VoiceSlice s({l, r});
      bool shared = false;
      for (uint32_t blk = 0; blk < 3; ++blk) {  // (the first designs the new keys)
        for (uint32_t i = 0; i < 64 * 8; ++i) {
          s.pool[2][i] = s.pool[3][i] = what == 4 ? 900.0f : 900.0f + static_cast<float>(blk * 512 + i);
          if (what == 1) s.pool[3][i] *= 1.5f;
          if (what == 6 && i == 77) s.pool[3][i] += 1.0f;
          if (what == 7) s.pool[3][i] = (s.pool[3][i] + 10.0f) - 10.0f;
        }
        VoiceSlice::Args k;
        s.setup(k, 64, 0xFFu, 900.0f, 8u);
        shared = detail::svfTwin(k.args[0], k.args[1]);
        if (!shared) svfChain(k.list.data(), 2, 0);
      }
      const std::string which = std::string(kModeNames[mode]) + " case " + std::to_string(what);
      CAPTURE(which);
      CHECK(shared == (mode != 5 && mode != 6 && (what == 0 || what >= 6)));
    }
}

TEST_CASE("svf (AQ.5): a right channel whose cutoff is the left one's but for a rounding runs at the left one's: inaudible") {
  // The Auto Filter's: ((f + 10) · 1) − 10, never f bit for bit. Swept over 4 octaves three times a second, resonant.
  pq::DenormalGuard dg;
  std::mt19937 rng(5);
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  double worst = -400.0;
  for (const uint32_t mode : {0u, 1u, 2u, 3u, 4u, 7u}) {
    VoiceCall l;
    l.mode = mode, l.stages = 2, l.q = 8.0f, l.gain = 4.0f;
    VoiceCall r = l;
    r.x = 1, r.cut = 3, r.out = 5;
    VoiceSlice a({l, r}), b({l, r});
    double e = 0, p = 0, phase = 0;
    for (uint32_t blk = 0; blk < 375; ++blk) {
      for (uint32_t t = 0; t < 64; ++t, phase += 2.0 * 3.14159265358979 * 3.0 / 48000.0)
        for (uint32_t i = 0; i < 8; ++i) {
          const float cut = 1000.0f * static_cast<float>(std::exp2(2.0 * std::sin(phase + i)));
          const float v[VoiceSlice::kPool] = {u(rng), u(rng), cut, (cut + 10.0f) - 10.0f};
          for (uint32_t k = 0; k < VoiceSlice::kPool; ++k) a.pool[k][t * 8 + i] = b.pool[k][t * 8 + i] = v[k];
        }
      VoiceSlice::Args ka, kb;
      a.setup(ka, 64, 0xFFu, 1000.0f, 8u);
      b.setup(kb, 64, 0xFFu, 1000.0f, 8u);
      for (size_t k = 0; k < 2; ++k) findKernel(Atom::Svf, 8, ka.args[k].splMask)(ka.args[k]);
      svfChain(kb.list.data(), 2, 0);
      for (uint32_t i = 0; i < 64 * 8; ++i) {
        const double d = static_cast<double>(b.pool[5][i]) - a.pool[5][i];
        e += d * d, p += static_cast<double>(a.pool[5][i]) * a.pool[5][i];
      }
    }
    const double db = 10.0 * std::log10(std::max(e, 1e-40) / p);
    MESSAGE(std::string(kModeNames[mode]) << ": the right channel at the left one's design against its own: " << db << " dB");
    worst = std::max(worst, db);
  }
  CHECK(worst < -110.0);
}
