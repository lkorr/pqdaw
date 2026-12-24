// TMM.8: the Wavetable's live warp / fold / sync path (wavetable_live) and Shape mode (wavetable_shape, ADAA):
//   - the kernel against its double evaluation (the same formulas), 1 lane == each of 8 lanes, block splits;
//   - agreement with the baked table at static values;
//   - the alias proof: the region's output against the 64× double-precision reference with warp / fold / sync
//     modulated at audio rate (wave_live_rig.h), at os 4 / 8 (16 in the slow tier), and the corrections' share;
//   - Shape mode's alias suite (sine inputs, bin-exact, AliasMeter) at os 2 (|x| ≤ 1) and driven ×4 at os 4;
//   - AQ.1: the per-lane form of calls of 8+ frames against the lanes form, bit for bit (random calls);
//   - swaps crossfade; nothing allocates;
//   - WS.1: exact curves (basic cycles, node curves, crossfade morphs, sine tables) against a double reference, the saw
//     as the clamped identity, the fallbacks to the table, and a curve-fidelity measure of the table path.
// The measured numbers are recorded in docs/QUESTIONS.md (TMM.8) and bench/RESULTS.md; the bounds checked here are
// those measurements with a 2 dB margin (a regression shows), not the plan's targets where those are not reached.
#include <doctest/doctest.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <functional>
#include <numbers>
#include <random>
#include <string>
#include <tuple>

#include "../support/alias_meter.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/epoch_reclaimer.h"
#include "wave_live_rig.h"

using namespace pq::dsp;
using namespace wlrig;

namespace {

constexpr double kSr = 48000;

// The baked path's output for the same controls: the table baked with them, read at the base rate.
std::vector<double> bakedAmplitudes(std::vector<ftfix::Cycle> cycles, double sr, FrameBake bake, uint32_t k0,
                                    uint32_t N) {
  const TablePtr t = build(std::move(cycles), sr, bake, false, 64);
  FrameReadState st{};
  std::vector<float> ph(N + 4096), y(N + 4096);
  rampPhase(0, N + 4096, k0, N, ph.data());
  const float pos = 0.0f;
  readFrameTableL1(t->view(), st, ph.data(), &pos, false, N + 4096, y.data());
  return amplitudes(std::vector<float>(y.begin() + 4096, y.end()));
}

struct Static {
  const char* name;
  WarpMode mode;
  double warp, fold, sync;
  double pd = 0, drive = 0, bias = 0;  // WT.3
};
// bug-wavetable: fold's θ is 12π·fold now (3× TMM.1's): the cases TMM.8 measured keep their θ (fold / 3), and the
// knob's top joins them.
const Static kStatics[] = {
    {"bend 0.6", WarpMode::Bend, 0.6, 0, 0},
    {"mirror 0.6", WarpMode::Mirror, 0.6, 0, 0},
    {"pulse width -0.6", WarpMode::PulseWidth, -0.6, 0, 0},
    {"fold 0.1 (theta 1.2 pi)", WarpMode::Bend, 0, 0.1, 0},
    {"sync 0.37", WarpMode::Bend, 0, 0, 0.37},
    {"pw 0.4 + sync 0.2 + fold 1/30", WarpMode::PulseWidth, 0.4, 0.1 / 3.0, 0.2},
    {"fold 1 (theta 12 pi)", WarpMode::Bend, 0, 1.0, 0},
    // WT.3: phase distortion, drive, bias (with fold), and all of them over a mirror warp
    {"pd 0.7", WarpMode::Bend, 0, 0, 0, 0.7},
    {"drive 0.3", WarpMode::Bend, 0, 0, 0, 0, 0.3},
    {"fold 0.05 + bias 0.4", WarpMode::Bend, 0, 0.05, 0, 0, 0, 0.4},
    {"mirror 0.5 + pd -0.5 + drive 0.15 + bias -0.3", WarpMode::Mirror, 0.5, 0, 0, -0.5, 0.15, -0.3},
    // WT.6: the bias alone (its own bend), the level-compensated drive at full
    {"bias 0.6", WarpMode::Bend, 0, 0, 0, 0, 0, 0.6},
    {"drive 1", WarpMode::Bend, 0, 0, 0, 0, 1.0},
};
LiveRegion staticRegion(const Static& c, uint32_t os, double sr, bool corr) {
  LiveRegion r(os, sr, c.mode, corr, constant(c.warp), constant(c.fold), constant(c.sync));
  r.pd = constant(c.pd);
  r.drive = constant(c.drive);
  r.bias = constant(c.bias);
  return r;
}

double staticAgreement(const Static& c, const std::vector<ftfix::Cycle>& cycles, uint32_t os, uint32_t k0,
                       uint32_t N) {
  FrameBake bake;
  bake.warpMode = c.mode;
  bake.warp = static_cast<float>(c.warp);
  bake.fold = static_cast<float>(c.fold);
  bake.sync = static_cast<float>(c.sync);
  bake.pd = static_cast<float>(c.pd);
  bake.drive = static_cast<float>(c.drive);
  bake.bias = static_cast<float>(c.bias);
  const std::vector<double> baked = bakedAmplitudes(cycles, kSr, bake, k0, N);
  const TablePtr plain = build(cycles, kSr);
  FrameTableSlot slot(plain);
  LiveRegion r = staticRegion(c, os, kSr, true);
  r.splControls = true;
  return compare(amplitudes(renderLive(r, slot, k0, N)), baked, kSr, N).worstDb;
}

struct AliasCase {
  std::string name;
  WarpMode mode;
  Ctl warp, fold, sync;
  bool corr;
  Ctl pd = constant(0), drive = constant(0), bias = constant(0);  // WT.3
};

std::vector<AliasCase> aliasCases(double fm) {
  return {
      {"bend", WarpMode::Bend, sine(1.0, 0.0, fm), constant(0), constant(0), true},
      {"mirror", WarpMode::Mirror, sine(1.0, 0.0, fm), constant(0), constant(0), true},
      {"pulse width", WarpMode::PulseWidth, sine(1.0, 0.0, fm), constant(0), constant(0), true},
      // (TMM.8's fold case: θ swept over 0 … 4π, TMM.1's whole range — bug-wavetable: fold 0 … 1/3)
      {"fold", WarpMode::Bend, constant(0), sine(1.0 / 6.0, 1.0 / 6.0, fm), constant(0), false},
      {"sync", WarpMode::Bend, constant(0), constant(0), sine(0.5, 0.5, fm), true},
      // bug-wavetable: the whole new range (θ 0 … 12π) swept at audio rate
      {"fold 0-1", WarpMode::Bend, constant(0), sine(0.5, 0.5, fm), constant(0), false},
      // WT.3: phase distortion swept over its whole range, the drive over 0 … 0.5 (WT.6: g ≤ 5), the bias over ±1
      // into a fold of 1/30 (θ = 0.4π; WT.6: and its own quadratic bend)
      {"pd", WarpMode::Bend, constant(0), constant(0), constant(0), true, sine(1.0, 0.0, fm)},
      {"drive", WarpMode::Bend, constant(0), constant(0), constant(0), false, constant(0), sine(0.25, 0.25, fm)},
      {"bias", WarpMode::Bend, constant(0), constant(1.0 / 30.0), constant(0), false, constant(0), constant(0),
       sine(1.0, 0.0, fm)},
  };
}

struct AliasResult {
  double worst = -400;     // | |live| − |ref| | below 20 kHz, dBFS
  double inherent = -400;  // what sampling the reference at os·sr folds below 20 kHz
};

AliasResult runAliasCase(const AliasCase& c, const std::vector<ftfix::Cycle>& cycles, uint32_t os, uint32_t k0,
                         uint32_t N, double sr) {
  const TablePtr t = build(cycles, sr);
  FrameTableSlot slot(t);
  LiveRegion r(os, sr, c.mode, c.corr, c.warp, c.fold, c.sync);
  r.pd = c.pd;
  r.drive = c.drive;
  r.bias = c.bias;
  const std::vector<double> live = amplitudes(renderLive(r, slot, k0, N));
  Reference ref;
  ref.os = os;
  ref.sampleRate = sr;
  ref.pd = c.pd;
  ref.drive = c.drive;
  ref.bias = c.bias;
  const std::vector<double> want = ref.amplitudes(t->view(), c.mode, c.warp, c.fold, c.sync, k0, N);
  return {compare(live, want, sr, N).worstDb, ref.inherentDb};
}

}  // namespace

TEST_CASE("wavetable_live: the kernel is its double evaluation (os 1, static controls); 8 lanes == 1 lane; splits") {
  const TablePtr t = build({ftfix::basic(BasicCycle::Saw), ftfix::basic(BasicCycle::Square)}, kSr);
  FrameTableSlot slot(t);
  constexpr uint32_t N = 1u << 12, k0 = 151;
  for (const Static& c : kStatics) {
    CAPTURE(c.name);
    LiveRegion r = staticRegion(c, 1, kSr, false);
    r.splControls = true;
    const std::vector<float> y = renderLive(r, slot, k0, N, 0);
    const double inc = static_cast<double>(k0) / N;
    const LiveControls lc{c.mode, c.warp, c.fold, c.sync, c.pd, c.drive, c.bias};
    double worst = 0;
    for (uint32_t i = 2; i < N; ++i) {
      const double phi = static_cast<double>((static_cast<uint64_t>(i) * k0) % N) / N;
      worst = std::max(worst, std::fabs(liveValue(t->view(), 0.0f, lc, phi, inc) - y[i]));
    }
    MESSAGE(c.name << ": kernel vs double " << worst);
    CHECK(worst < 2e-5);  // float formulas and reads against double: rounding only
  }
  // Every lane of an 8-lane call (different pitches, controls per lane, a per-sample position) equals the 1-lane
  // kernel on that lane's inputs, bit for bit, with corrections on; and splitting the calls changes nothing.
  for (const uint32_t mode : {0u, 1u, 2u}) {
    CAPTURE(mode);
    constexpr uint32_t F = 700;
    std::vector<float> src8[5];
    for (auto& v : src8) v.resize(F * 8);
    for (uint32_t i = 0; i < F; ++i)
      for (uint32_t l = 0; l < 8; ++l) {
        src8[0][i * 8 + l] = static_cast<float>(std::fmod((0.003 + 0.0041 * l) * i, 1.0));
        src8[1][i * 8 + l] = static_cast<float>(0.5 + 0.5 * std::sin(0.01 * i + l));
        src8[2][i * 8 + l] = static_cast<float>(std::sin(0.02 * i + 0.7 * l));
        src8[3][i * 8 + l] = static_cast<float>(0.2 + 0.2 * std::sin(0.013 * i + l));
        src8[4][i * 8 + l] = static_cast<float>(0.3 + 0.3 * std::sin(0.017 * i + 2 * l));
      }
    alignas(32) float modeV[8], corrV[8];
    std::fill(modeV, modeV + 8, static_cast<float>(mode));
    std::fill(corrV, corrV + 8, 1.0f);
    auto run = [&](uint32_t lanes, const std::vector<float>* src, std::vector<float>& out, uint32_t chunk) {
      State st(Atom::WavetableLive, lanes, kSr);
      const uint32_t mask = (1u << 5) | (1u << 6) | (1u << 7) | (1u << 8) | (1u << 9);  // (pd, drive, bias 0; mode, corr)
      const KernelFn fn = findKernel(Atom::WavetableLive, lanes, mask);
      REQUIRE(fn != nullptr);
      alignas(32) static const float zero8[8] = {};
      for (uint32_t f0 = 0; f0 < F; f0 += chunk) {
        const uint32_t n = std::min(chunk, F - f0);
        const float* ins[10] = {src[0].data() + f0 * lanes, src[1].data() + f0 * lanes, src[2].data() + f0 * lanes,
                                src[3].data() + f0 * lanes, src[4].data() + f0 * lanes, zero8, zero8, zero8, modeV, corrV};
        float* outs[1] = {out.data() + f0 * lanes};
        KernelArgs a{ins, outs, st.mem.data(), &slot, n, 10, 1, mask};
        fn(a);
      }
    };
    std::vector<float> y8(F * 8);
    run(8, src8, y8, 64);
    for (uint32_t lane : {0u, 3u, 7u}) {
      std::vector<float> src1[5];
      for (int k = 0; k < 5; ++k) {
        src1[k].resize(F);
        for (uint32_t i = 0; i < F; ++i) src1[k][i] = src8[k][i * 8 + lane];
      }
      std::vector<float> a(F), b(F);
      run(1, src1, a, 64);
      run(1, src1, b, 13);
      bool same = true, split = true;
      for (uint32_t i = 0; i < F; ++i) {
        same &= std::memcmp(&a[i], &y8[i * 8 + lane], 4) == 0;
        split &= std::memcmp(&a[i], &b[i], 4) == 0;
      }
      CAPTURE(lane);
      CHECK(same);
      CHECK(split);
    }
  }
}

TEST_CASE("wavetable_pos over a swept table (AQ.11): a moving fold / drive / bias is the shaped cycle, sample by sample") {
  // The control runs over its whole range and back (0 → 1 → 0, or −1 → 1 → −1) in the period analysed, at audio rate as
  // far as the reader goes (a value per sample). The yardstick: shapeValue of the table's whole cycle at 64x — what a
  // still knob plays (baked). The live path (x8, its automatic factor) shapes a band-limited cycle: the same for a sine,
  // another high end for a saw (since WT.5), as the message says.
  constexpr uint32_t N = 1u << 13, k0 = 38, R = 64;  // 223 Hz at 48 kHz
  struct Case {
    const char* name;
    SweepControl control;
    BasicCycle wave;
    double bound;  // dB of the yardstick's power
  };
  const Case cases[] = {{"fold, sine", SweepControl::Fold, BasicCycle::Sine, -52.0},
                        {"fold, triangle", SweepControl::Fold, BasicCycle::Triangle, -45.0},
                        {"fold, saw", SweepControl::Fold, BasicCycle::Saw, -45.0},
                        {"drive, saw", SweepControl::Drive, BasicCycle::Saw, -45.0},
                        {"bias, saw", SweepControl::Bias, BasicCycle::Saw, -45.0}};
  for (const Case& c : cases) {
    const std::string name = c.name;
    CAPTURE(name);
    const bool bias = c.control == SweepControl::Bias;
    const Ctl axis = [](double t) { return 0.5 - 0.5 * std::cos(kTwoPi * t / N); };  // 0 … 1: the frame position
    const Ctl value = [&, bias](double t) { return bias ? 2.0 * axis(t) - 1.0 : axis(t); };
    const TablePtr plain = build({ftfix::basic(c.wave)}, kSr, {}, false, 1);
    const Ctl zero = constant(0);
    std::vector<double> y(static_cast<size_t>(N) * R), im(y.size(), 0.0);
    const LiveLevels whole = liveLevels(plain->view(), 0.0f);  // every harmonic
    for (size_t i = 0; i < y.size(); ++i) {
      const double t = static_cast<double>(i) / R, v = value(t);
      const double phi = static_cast<double>((i * k0) % y.size()) / static_cast<double>(y.size());
      double slope = 0;
      const double x = liveRead(plain->view(), 0.0f, whole, phi, &slope);
      y[i] = shapeValue(x, valueShape(c.control == SweepControl::Fold ? v : 0.0, c.control == SweepControl::Drive ? v : 0.0, bias ? v : 0.0));
    }
    fftInPlace(y, im, false);
    std::vector<double> want(N / 2 + 1);
    for (uint32_t b = 0; b <= N / 2; ++b) want[b] = (b == 0 ? 1.0 : 2.0) * std::hypot(y[b], im[b]) / static_cast<double>(y.size());
    // The swept table, read with the control as the position.
    FrameTableBuilder b;
    ftfix::SpecHolder s({ftfix::basic(c.wave)}, kSr, sweepFrames(c.control));
    s.spec.sweep = {c.control, 0.0f};
    auto built = b.build(s.spec);
    REQUIRE(built.ok());
    FrameTableSlot slot(std::make_shared<const FrameTable>(std::move(built.value())));
    State st{Atom::WavetablePos, 1, kSr};
    const KernelFn fn = findKernel(Atom::WavetablePos, 1, 0u);
    REQUIRE(fn != nullptr);
    std::vector<float> ph(N), at(N), out;
    for (uint32_t pass = 0; pass < 2; ++pass) {  // (the second period: the reader has started)
      std::vector<float> z(N);
      rampPhase(0, N, k0, N, ph.data());
      for (uint32_t i = 0; i < N; ++i) at[i] = static_cast<float>(axis(i));
      for (uint32_t f = 0; f < N; f += 64) {
        const float* ins[2] = {ph.data() + f, at.data() + f};
        float* outs[1] = {z.data() + f};
        KernelArgs a{ins, outs, st.mem.data(), &slot, 64, 2, 1, 0u};
        fn(a);
      }
      out = std::move(z);
    }
    // The live path on the plain table, for scale.
    LiveRegion live(8, kSr, WarpMode::Bend, false, zero, c.control == SweepControl::Fold ? value : zero, zero);
    if (c.control == SweepControl::Drive) live.drive = value;
    if (bias) live.bias = value;
    FrameTableSlot plainSlot(plain);
    const std::vector<double> got = amplitudes(out), liveAmps = amplitudes(renderLive(live, plainSlot, k0, N, N));
    const auto top = static_cast<uint32_t>(18000.0 / kSr * N);  // (below the live path's decimator edge)
    double e = 0, el = 0, p = 0, worst = 0;
    for (uint32_t i = 1; i <= top; ++i) {
      e += (got[i] - want[i]) * (got[i] - want[i]);
      el += (liveAmps[i] - want[i]) * (liveAmps[i] - want[i]);
      p += want[i] * want[i];
      worst = std::max(worst, std::fabs(got[i] - want[i]));
    }
    const double db = 10.0 * std::log10(e / p), liveDb = 10.0 * std::log10(el / p);
    MESSAGE(name << ": swept " << db << " dB, live path x8 " << liveDb << " dB of the shaped whole cycle; worst bin "
                 << 20.0 * std::log10(worst) << " dBFS");
    CHECK(db <= c.bound);
  }
}

TEST_CASE("wavetable_live (CP.2): a few occupied lanes run per lane, bit for bit; free lanes are 0 and start fresh") {
  REQUIRE(pq::alloc_trap::installed());
  const TablePtr t = build({ftfix::basic(BasicCycle::Saw), ftfix::basic(BasicCycle::Square)}, kSr);
  FrameTableSlot slot(t);
  constexpr uint32_t F = 900;  // > the sparse path's chunk, in calls of 300 frames
  std::vector<float> src[6];
  for (auto& v : src) v.resize(F * 8);
  for (uint32_t i = 0; i < F; ++i)
    for (uint32_t l = 0; l < 8; ++l) {
      src[0][i * 8 + l] = static_cast<float>(std::fmod((0.003 + 0.0041 * l) * i, 1.0));  // phase
      src[1][i * 8 + l] = static_cast<float>(0.5 + 0.5 * std::sin(0.01 * i + l));         // position
      src[3][i * 8 + l] = static_cast<float>(0.2 + 0.2 * std::sin(0.013 * i + l));        // fold
      src[4][i * 8 + l] = static_cast<float>(0.3 + 0.3 * std::sin(0.017 * i + 2 * l));    // sync
      src[5][i * 8 + l] = static_cast<float>(0.8 * std::sin(0.006 * i + 3 * l));          // pd (audio rate)
    }
  alignas(32) float warpP[8], modeV[8], corrV[8];
  for (uint32_t l = 0; l < 8; ++l) warpP[l] = 0.1f * static_cast<float>(l) - 0.3f;  // warp: a pattern per lane
  std::fill(corrV, corrV + 8, 1.0f);
  alignas(32) static const float zero8[8] = {};
  const uint32_t mask = (1u << 2) | (1u << 6) | (1u << 7) | (1u << 8) | (1u << 9);
  for (const uint32_t mode : {0u, 1u, 2u}) {
    CAPTURE(mode);
    std::fill(modeV, modeV + 8, static_cast<float>(mode));
    const KernelFn fn = findKernel(Atom::WavetableLive, 8, mask);
    REQUIRE(fn != nullptr);
    // masks per call: all lanes, then three of them (sparse), then lane 6 freed and lane 2 taken again (fresh)
    auto run = [&](State& st, std::vector<float>& out, const uint32_t (&lanes)[3]) {
      for (uint32_t c = 0; c < 3; ++c) {
        const uint32_t f0 = c * 300;
        const float* ins[10] = {src[0].data() + f0 * 8, src[1].data() + f0 * 8, warpP, src[3].data() + f0 * 8,
                                src[4].data() + f0 * 8, src[5].data() + f0 * 8, zero8, zero8, modeV, corrV};
        float* outs[1] = {out.data() + f0 * 8};
        KernelArgs a{ins, outs, st.mem.data(), &slot, 300, 10, 1, mask};
        a.laneMask = lanes[c];
        fn(a);
      }
    };
    State dense(Atom::WavetableLive, 8, kSr), sparse(Atom::WavetableLive, 8, kSr);
    std::vector<float> yd(F * 8), ys(F * 8);
    run(dense, yd, {0xFFu, 0xFFu, 0xFFu});
    uint64_t violations = pq::alloc_trap::countRtViolations([&] { run(sparse, ys, {0xFFu, 0x49u, 0x0Du}); });
    CHECK(violations == 0);
    // Calls 1 and 2: every occupied lane equals the 8-lane form bit for bit; free lanes are 0.
    bool same = true, silent = true;
    for (uint32_t i = 0; i < 600; ++i)
      for (uint32_t l = 0; l < 8; ++l) {
        const bool on = i < 300 || ((0x49u >> l) & 1u) != 0;
        if (on) same &= std::memcmp(&yd[i * 8 + l], &ys[i * 8 + l], 4) == 0;
        else silent &= ys[i * 8 + l] == 0.0f;
      }
    CHECK(same);
    CHECK(silent);
    // Call 3: lanes 0 and 3 continue (bit for bit); lane 2, free in call 2, starts as on a fresh state: the 1-lane
    // form from its initial state on that lane's inputs.
    std::vector<float> src1[6], y1(300);
    for (int k : {0, 1, 3, 4, 5}) {
      src1[k].resize(300);
      for (uint32_t i = 0; i < 300; ++i) src1[k][i] = src[k][(600 + i) * 8 + 2];
    }
    State one(Atom::WavetableLive, 1, kSr);
    const float* ins1[10] = {src1[0].data(), src1[1].data(), warpP + 2, src1[3].data(), src1[4].data(), src1[5].data(),
                             zero8, zero8, modeV, corrV};
    float* outs1[1] = {y1.data()};
    KernelArgs a1{ins1, outs1, one.mem.data(), &slot, 300, 10, 1, mask};
    findKernel(Atom::WavetableLive, 1, mask)(a1);
    bool cont = true, fresh = true;
    for (uint32_t i = 600; i < F; ++i) {
      for (const uint32_t l : {0u, 3u}) cont &= std::memcmp(&yd[i * 8 + l], &ys[i * 8 + l], 4) == 0;
      fresh &= std::memcmp(&y1[i - 600], &ys[i * 8 + 2], 4) == 0;
    }
    CHECK(cont);
    CHECK(fresh);
  }
}

// CP.3 (ticket 2026-12-17_23-52-58): a feedback loop through the Wavetable's region runs it one region frame a call.
// Calls of 1 … 7 frames (liveSmall for a few occupied lanes; the 8-lane form for more) give what calls of 300 give,
// bit for bit — Bend's c kept across calls included —, free lanes 0 and a lane taken again fresh; no allocation.
TEST_CASE("wavetable_live (CP.3): calls of 1 … 7 frames equal one long call bit for bit, per lane and 8 lanes") {
  REQUIRE(pq::alloc_trap::installed());
  const TablePtr t = build({ftfix::basic(BasicCycle::Saw), ftfix::basic(BasicCycle::Square)}, kSr);
  FrameTableSlot slot(t);
  constexpr uint32_t F = 1200;
  std::vector<float> src[6];
  for (auto& v : src) v.resize(F * 8);
  for (uint32_t i = 0; i < F; ++i)
    for (uint32_t l = 0; l < 8; ++l) {
      src[0][i * 8 + l] = static_cast<float>(std::fmod((0.003 + 0.0041 * l) * i, 1.0));
      src[1][i * 8 + l] = static_cast<float>(0.5 + 0.5 * std::sin(0.01 * i + l));
      src[3][i * 8 + l] = static_cast<float>(0.2 + 0.2 * std::sin(0.013 * i + l));
      src[4][i * 8 + l] = static_cast<float>(0.3 + 0.3 * std::sin(0.017 * i + 2 * l));
      src[5][i * 8 + l] = static_cast<float>(0.8 * std::sin(0.006 * i + 3 * l));
    }
  alignas(32) float warpP[8], modeV[8], corrV[8];
  for (uint32_t l = 0; l < 8; ++l) warpP[l] = 0.1f * static_cast<float>(l) - 0.3f;
  std::fill(corrV, corrV + 8, 1.0f);
  alignas(32) static const float zero8[8] = {};
  const uint32_t mask = (1u << 2) | (1u << 6) | (1u << 7) | (1u << 8) | (1u << 9);
  for (const uint32_t mode : {0u, 1u, 2u}) {
    CAPTURE(mode);
    std::fill(modeV, modeV + 8, static_cast<float>(mode));
    const KernelFn fn = findKernel(Atom::WavetableLive, 8, mask);
    REQUIRE(fn != nullptr);
    // One call of `n` frames from frame f0 with lane mask `lanes`.
    auto call = [&](State& st, std::vector<float>& out, uint32_t f0, uint32_t n, uint32_t lanes) {
      const float* ins[10] = {src[0].data() + f0 * 8, src[1].data() + f0 * 8, warpP, src[3].data() + f0 * 8,
                              src[4].data() + f0 * 8, src[5].data() + f0 * 8, zero8, zero8, modeV, corrV};
      float* outs[1] = {out.data() + f0 * 8};
      KernelArgs a{ins, outs, st.mem.data(), &slot, n, 10, 1, mask};
      a.laneMask = lanes;
      fn(a);
    };
    // (8 lanes; 3: the 8-lane form; lane 2 alone, free before: liveSmall's copy, fresh; lane 0 alone: in place, fresh)
    const uint32_t masks[4] = {0xFFu, 0x49u, 0x04u, 0x01u};
    State longCalls(Atom::WavetableLive, 8, kSr), shortCalls(Atom::WavetableLive, 8, kSr);
    std::vector<float> yl(F * 8), ys(F * 8, 1.0f);
    for (uint32_t c = 0; c < 4; ++c) call(longCalls, yl, c * 300, 300, masks[c]);
    const uint64_t violations = pq::alloc_trap::countRtViolations([&] {
      uint32_t n = 1;
      for (uint32_t c = 0; c < 4; ++c)
        for (uint32_t f = c * 300; f < (c + 1) * 300;) {
          const uint32_t m = std::min(n, (c + 1) * 300 - f);
          call(shortCalls, ys, f, m, masks[c]);
          f += m;
          n = n % 7 + 1;
        }
    });
    CHECK(violations == 0);
    bool same = true, silent = true;
    for (uint32_t i = 0; i < F; ++i)
      for (uint32_t l = 0; l < 8; ++l) {
        const bool on = ((masks[i / 300] >> l) & 1u) != 0;
        if (on) same &= std::memcmp(&yl[i * 8 + l], &ys[i * 8 + l], 4) == 0;
        else silent &= ys[i * 8 + l] == 0.0f;
      }
    CHECK(same);
    CHECK(silent);
  }
}

// AQ.1: a call of 8+ frames runs each occupied lane 8 frames a step at any occupancy (a 1-lane op too). Its reference is
// the lanes form at the same call lengths (wavetableLiveLanesForm: a frame at a time, 8 voices a step): outputs and
// state bit for bit, for random mixes of params and audio-rate controls — params that rest, step (they ramp over the
// call) and return to 0 —, positions on and between the frames of small and large tables, still to fast and backward
// phases, voices that come and go, and a table swap while they sound.
TEST_CASE("wavetable_live (AQ.1): calls of 8+ frames equal the lanes form bit for bit, whatever moves, rests or stops") {
  REQUIRE(pq::alloc_trap::installed());
  const TablePtr tables[3] = {
      build({ftfix::basic(BasicCycle::Saw)}, kSr),
      build({ftfix::basic(BasicCycle::Saw), ftfix::basic(BasicCycle::Square)}, kSr),
      build({ftfix::basic(BasicCycle::Sine), ftfix::basic(BasicCycle::Saw), ftfix::basic(BasicCycle::Square),
             ftfix::basic(BasicCycle::Triangle), ftfix::basic(BasicCycle::Pulse25)},
            kSr)};
  constexpr uint32_t kLengths[] = {8, 9, 15, 16, 64, 100, 128, 131, 256, 300};
  constexpr uint32_t kMaxF = 300, kTrials = 360, kCalls = 9;
  struct Range {
    double lo, hi;
  };
  // position, warp, fold, sync, pd, drive, bias (the inputs 1 … 7)
  constexpr Range kRange[8] = {{0, 1}, {0, 1}, {-1, 1}, {0, 1}, {0, 1}, {-1, 1}, {0, 1}, {-1, 1}};
  std::mt19937 rng(20261222);
  auto u = [&](double lo, double hi) { return std::uniform_real_distribution<double>(lo, hi)(rng); };
  auto one = [&](uint32_t n) { return rng() % n == 0; };
  pq::EpochReclaimer rec;
  std::vector<float> src[8], yl(kMaxF * 8), yr(kMaxF * 8);
  for (auto& v : src) v.resize(kMaxF * 8);
  uint32_t rest = 0, ramps = 0, between = 0, dense = 0, sparse = 0, swaps = 0;  // calls that met each path
  uint64_t violations = 0;
  double peak = 0;
  bool outputs = true, states = true;
  for (uint32_t trial = 0; trial < kTrials && outputs && states; ++trial) {
    CAPTURE(trial);
    const uint32_t L = one(5) ? 1u : 8u, mode = rng() % 3, os = 1u << (rng() % 5);
    const bool atRest = one(3);  // warp and sync are params at 0 throughout
    uint32_t mask = (1u << 8) | (1u << 9);
    if (one(16)) mask |= 1u;
    for (uint32_t i = 1; i < 8; ++i)
      if (!one(3)) mask |= 1u << i;
    if (atRest) mask |= (1u << 2) | (1u << 4);
    FrameTableSlot slot(tables[rng() % 3]);
    State live(Atom::WavetableLive, L, kSr * os), ref(Atom::WavetableLive, L, kSr * os);
    alignas(32) float param[10][8] = {};
    std::fill(param[8], param[8] + 8, static_cast<float>(mode));
    std::fill(param[9], param[9] + 8, one(2) ? 1.0f : 0.0f);
    double phase[8], inc[8], centre[8][8], depth[8][8], speed[8][8];
    for (uint32_t l = 0; l < 8; ++l) {
      phase[l] = u(0, 1);
      inc[l] = one(12) ? 0.0 : (one(4) ? -1.0 : 1.0) * std::exp(u(std::log(1e-5), std::log(0.3)));
      for (uint32_t i = 1; i < 8; ++i) {
        const Range r = kRange[i];
        depth[i][l] = one(4) ? 0.0 : u(0, 0.5 * (r.hi - r.lo));
        centre[i][l] = u(r.lo + depth[i][l], r.hi - depth[i][l]);
        speed[i][l] = std::exp(u(std::log(1e-4), std::log(0.5)));
      }
    }
    for (uint32_t c = 0; c < kCalls; ++c) {
      const uint32_t n = kLengths[rng() % std::size(kLengths)];
      uint32_t lanes = L == 1 ? 0xFFu : rng() & 0xFFu;
      if (one(3) || lanes == 0) lanes = 0xFFu;
      if (one(9)) {
        slot.publish(tables[rng() % 3], rec);
        ++swaps;
      }
      bool stepped = false;
      for (uint32_t i = 0; i < 8; ++i) {
        if (((mask >> i) & 1u) == 0) {
          for (uint32_t f = 0; f < n; ++f)
            for (uint32_t l = 0; l < L; ++l) {
              double v;
              if (i == 0) {
                v = phase[l] + inc[l] * f;
                v -= std::floor(v);
              } else {
                v = centre[i][l] + depth[i][l] * std::sin(speed[i][l] * (c * kMaxF + f));
              }
              src[i][static_cast<size_t>(f) * L + l] = static_cast<float>(v);
            }
          continue;
        }
        const uint32_t move = rng() % 8;  // a param: held (as in most blocks), back to 0, an end, or a new value
        if ((atRest && (i == 2 || i == 4)) || (c > 0 && move < 4)) continue;
        for (uint32_t l = 0; l < 8; ++l) {
          const Range r = kRange[i];
          const float v = move == 4   ? 0.0f
                          : move == 5 ? static_cast<float>(one(2) ? r.lo : r.hi)
                          : i == 3 && move == 6 ? static_cast<float>(u(0, 1.0 / 24.0))  // a fold below θ = π/2
                                                : static_cast<float>(u(r.lo, r.hi));
          stepped = stepped || (i > 1 && c > 0 && v != param[i][l]);
          param[i][l] = v;
        }
      }
      for (uint32_t l = 0; l < 8; ++l) phase[l] = std::fmod(phase[l] + inc[l] * n, 1.0);
      const float* ins[10];
      for (uint32_t i = 0; i < 10; ++i) ins[i] = ((mask >> i) & 1u) != 0 ? param[i] : src[i].data();
      float *ol[1] = {yl.data()}, *orf[1] = {yr.data()};
      std::fill(yl.begin(), yl.end(), 1.0f);
      std::fill(yr.begin(), yr.end(), 1.0f);
      KernelArgs a{ins, ol, live.mem.data(), &slot, n, 10, 1, mask};
      a.laneMask = lanes;
      KernelArgs b{ins, orf, ref.mem.data(), &slot, n, 10, 1, mask};
      b.laneMask = lanes;
      const KernelFn fn = findKernel(Atom::WavetableLive, L, mask);
      REQUIRE(fn != nullptr);
      if (L == 8 && one(10)) {  // a group without a voice (on a copy): silence, every lane's state back to zeros
        State idle(Atom::WavetableLive, 8, kSr * os);
        std::memcpy(idle.mem.data(), live.mem.data(), sizeof(WavetableLiveState));
        KernelArgs z = a;
        z.state = idle.mem.data();
        z.laneMask = 0;
        fn(z);
        bool silent = true;
        for (uint32_t i = 0; i < n * 8; ++i) silent = silent && yl[i] == 0.0f;
        for (size_t i = 0; i < offsetof(WavetableLiveState, generation) / sizeof(float); ++i) silent = silent && idle.mem.data()[i] == 0.0f;
        CHECK(silent);
      }
      violations += pq::alloc_trap::countRtViolations([&] { fn(a); });
      wavetableLiveLanesForm(b, L);
      CAPTURE(c);
      CAPTURE(L);
      CAPTURE(mode);
      CAPTURE(mask);
      CAPTURE(n);
      CAPTURE(lanes);
      outputs = std::memcmp(yl.data(), yr.data(), yl.size() * sizeof(float)) == 0;
      // The state: the occupied lanes' values and the group's words. (A free lane's are zeros in both; the lanes form
      // leaves its bendW / bendC, a cache.)
      constexpr size_t kRows = offsetof(WavetableLiveState, generation) / (8 * sizeof(float));
      const float *sl = live.mem.data(), *sr = ref.mem.data();
      for (size_t r = 0; r < kRows; ++r)
        for (uint32_t l = 0; l < L; ++l)
          if (((lanes >> l) & 1u) != 0) states = states && std::memcmp(&sl[r * 8 + l], &sr[r * 8 + l], 4) == 0;
      states = states && std::memcmp(sl + kRows * 8, sr + kRows * 8, sizeof(WavetableLiveState) - kRows * 32) == 0;
      CHECK(outputs);
      CHECK(states);
      if (!outputs || !states) break;
      for (uint32_t i = 0; i < n * L; ++i) peak = std::max(peak, std::fabs(static_cast<double>(yl[i])));
      const int occupied = L == 1 ? 1 : std::popcount(lanes);
      rest += atRest && mode == 0 ? 1 : 0;
      ramps += stepped ? 1 : 0;
      between += ((mask >> 1) & 1u) != 0 && param[1][0] > 0.0f && param[1][0] < 1.0f ? 1 : 0;
      (occupied >= 3 ? dense : sparse) += 1;
    }
  }
  CHECK(violations == 0);
  CHECK(peak > 0.5);
  // The generator reaches every path (a change to it that stops doing so is no longer this test).
  CHECK(rest > 100);
  CHECK(ramps > 500);
  CHECK(between > 300);
  CHECK(dense > 1000);
  CHECK(sparse > 200);
  CHECK(swaps > 100);
}

// CP.4 (atoms.h "KernelFramePair"): the per-frame pair — prepare at a block's first frame, then step a frame a call —
// gives what the kernel's own one-frame calls give, bit for bit (outputs and the whole state), in every warp mode with
// and without corrections: a lone voice on lane 0 (in place), three voices (the 8-lane form, free lanes cleared), the
// lone voice on lane 2 (the step's fallback to the kernel), a 1-lane op; no allocation. AQ.2: the same with a reader on
// the pair's tap, which `prepare` feeds: the phase and position of its frame, one sample a call.
TEST_CASE("wavetable_live (CP.4): the per-frame pair equals one-frame kernel calls bit for bit, watched or not") {
  REQUIRE(pq::alloc_trap::installed());
  const TablePtr t = build({ftfix::basic(BasicCycle::Saw), ftfix::basic(BasicCycle::Square)}, kSr);
  FrameTableSlot slot(t);
  constexpr uint32_t F = 900;
  std::vector<float> src[6];
  for (auto& v : src) v.resize(F * 8);
  for (uint32_t i = 0; i < F; ++i)
    for (uint32_t l = 0; l < 8; ++l) {
      src[0][i * 8 + l] = static_cast<float>(std::fmod((0.003 + 0.0041 * l) * i, 1.0));
      src[1][i * 8 + l] = static_cast<float>(0.5 + 0.5 * std::sin(0.01 * i + l));
      src[3][i * 8 + l] = static_cast<float>(0.2 + 0.2 * std::sin(0.013 * i + l));
      src[4][i * 8 + l] = static_cast<float>(0.3 + 0.3 * std::sin(0.017 * i + 2 * l));
      src[5][i * 8 + l] = static_cast<float>(0.8 * std::sin(0.006 * i + 3 * l));
    }
  alignas(32) float warpP[8], modeV[8], corrV[8];
  for (uint32_t l = 0; l < 8; ++l) warpP[l] = 0.1f * static_cast<float>(l) - 0.3f;
  alignas(32) static const float zero8[8] = {};
  const uint32_t mask = (1u << 2) | (1u << 6) | (1u << 7) | (1u << 8) | (1u << 9);
  for (const uint32_t lanes : {8u, 1u})
    for (const uint32_t mode : {0u, 1u, 2u})
      for (const float corr : {0.0f, 1.0f})
        for (const bool watched : {false, true}) {
        CAPTURE(lanes);
        CAPTURE(mode);
        CAPTURE(corr);
        CAPTURE(watched);
        FrameTableSlot seen(t);  // the pair's slot
        if (watched) seen.tap()->addReader();
        std::fill(modeV, modeV + 8, static_cast<float>(mode));
        std::fill(corrV, corrV + 8, corr);
        const KernelFn fn = findKernel(Atom::WavetableLive, lanes, mask);
        const KernelFramePair pair = findKernelFramePair(Atom::WavetableLive, lanes, mask);
        REQUIRE(fn != nullptr);
        REQUIRE(pair.step != nullptr);
        REQUIRE(pair.prepare != nullptr);
        const uint32_t W = lanes;
        // Frame f with lane mask `m`, through `k`.
        auto frame = [&](KernelFn k, State& st, const FrameTableSlot& sl, std::vector<float>& out, uint32_t f, uint32_t m) {
          const float* ins[10] = {src[0].data() + f * W, src[1].data() + f * W, warpP, src[3].data() + f * W,
                                  src[4].data() + f * W, src[5].data() + f * W, zero8, zero8, modeV, corrV};
          float* outs[1] = {out.data() + f * W};
          KernelArgs a{ins, outs, st.mem.data(), &sl, 1, 10, 1, mask};
          a.laneMask = m;
          k(a);
        };
        const uint32_t masks[3] = {0x01u, 0x49u, 0x04u};
        State kernel(Atom::WavetableLive, lanes, kSr), paired(Atom::WavetableLive, lanes, kSr);
        std::vector<float> yk(F * W), yp(F * W, 1.0f);
        for (uint32_t f = 0; f < F; ++f) frame(fn, kernel, slot, yk, f, masks[f / 300]);
        const uint64_t violations = pq::alloc_trap::countRtViolations([&] {
          for (uint32_t f = 0; f < F; ++f) {
            if (f % kFramePairPrepareFrames == 0) frame(pair.prepare, paired, seen, yp, f, masks[f / 300]);  // (outputs nothing)
            frame(pair.step, paired, seen, yp, f, masks[f / 300]);
          }
        });
        CHECK(violations == 0);
        CHECK(std::memcmp(yk.data(), yp.data(), yk.size() * sizeof(float)) == 0);
        // The state: every byte but the pair's own word.
        constexpr size_t kVar = offsetof(WavetableLiveState, stepVariant);
        CHECK(std::memcmp(kernel.mem.data(), paired.mem.data(), kVar) == 0);
        // The tap: every full record, each sample the phase its frame read.
        const uint64_t records = seen.tap()->written(0);
        CHECK(records == (watched ? (F + kFramePairPrepareFrames - 1) / kFramePairPrepareFrames / pq::kVoiceTapSamples : 0u));
        bool samples = true;
        for (uint64_t r = 0; r < records; ++r) {
          pq::VoiceTapRecord rec;
          REQUIRE(seen.tap()->read(0, r, rec));
          for (uint32_t q = 0; q < pq::kVoiceTapSamples; ++q)
            for (uint32_t l = 0; l < W; ++l)
              samples = samples && rec.sample[q][l] == src[0][(r * pq::kVoiceTapSamples + q) * kFramePairPrepareFrames * W + l];
        }
        CHECK(samples);
        double peak = 0;
        for (const float v : yk) peak = std::max(peak, std::fabs(static_cast<double>(v)));
        CHECK(peak > 0.1);
      }
}

TEST_CASE("wavetable_live: static controls agree with the baked table below 20 kHz (in-band tables)") {
  // Tables whose harmonics the region's read keeps at every speed the controls reach (a saw cut where the fastest read
  // of its top harmonic, times the band headroom and the fold's spread, stays inside the os-4 level rule): the live and
  // baked paths then compute the same waveform, and agree within −80 dB.
  constexpr uint32_t N = 1u << 14;
  for (const uint32_t k0 : {37u, 151u, 601u})
    for (const Static& c : kStatics) {
      const double s = 1.0 + 15.0 * c.sync;
      double slope = 1.0;
      if (c.mode == WarpMode::Bend) slope = std::max(bendCurve(c.warp), 1.0 / bendCurve(c.warp));
      if (c.mode == WarpMode::PulseWidth) slope = 0.5 / std::min(pulseWidth(c.warp), 1.0 - pulseWidth(c.warp));
      slope *= 1.0 + std::fabs(c.pd);  // WT.3
      const double fastest =
          k0 * kSr / N * s * slope * liveSpeedScale(c.fold, c.drive, c.bias) * 1.4;  // ≤ r × the level's top
      // A level holds H_j ≥ (sr − P)/sr / (r·speed) harmonics (r = 1.4 at 48 kHz): ≈ 0.4 per unit of speed.
      const uint32_t top = std::clamp(static_cast<uint32_t>(0.38 * kSr / fastest), 1u, 64u);
      const double w = staticAgreement(c, {sawTo(top)}, 4, k0, N);
      CAPTURE(c.name);
      CAPTURE(k0);
      MESSAGE("live vs baked (in-band saw to " << top << ", os 4): " << c.name << " at " << k0 * kSr / N << " Hz: " << w
                                                 << " dB");
      CHECK(w <= -80.0);
    }
}

TEST_CASE("wavetable_live (WT.5): the full-band bake vs the live path for the full saw — the baked <-> live jump") {
  // WT.5: the bake is full-band (pitch-independent; Print exact), while the live path keeps its band rule (the
  // shaping's spread lowers the level it reads), so moving a static control onto the live path (modulating it) may
  // change the high notes. Measured, not bounded: the worst per-harmonic difference below 20 kHz at os 8.
  constexpr uint32_t N = 1u << 14;
  for (const uint32_t k0 : {37u, 151u, 601u, 1501u})
    for (const Static& c : kStatics) {
      const double w = staticAgreement(c, {ftfix::basic(BasicCycle::Saw)}, 8, k0, N);
      MESSAGE("live (os 8) vs full-band bake, full saw: " << std::string(c.name) << " at " << k0 * kSr / N << " Hz: " << w << " dB");
    }
}

// WT.6: each shaper changes a plain sine on its own (the user's criterion), and the drive changes the colour, not the
// level: a sine table baked with one control, read at 750 Hz (bin-exact), its harmonics against the fundamental.
TEST_CASE("wavetable (WT.6): pd, drive and bias each change a plain sine alone; the drive keeps the sine's level") {
  constexpr uint32_t N = 1u << 14, k0 = 256;  // 750 Hz
  auto harmonics = [&](FrameBake bake) {
    const std::vector<double> a = bakedAmplitudes({ftfix::basic(BasicCycle::Sine)}, kSr, bake, k0, N);
    double rms2 = 0.0;
    for (uint32_t h = 1; h * k0 <= N / 2; ++h) rms2 += 0.5 * a[h * k0] * a[h * k0];
    // the fundamental, harmonics 2 and 3 relative to it (dB), the RMS (dB re a full-scale sine), harmonic 7 (dB)
    const double a1 = a[k0];
    auto rel = [&](uint32_t h) { return 20.0 * std::log10(a[h * k0] / a1 + 1e-12); };
    return std::array<double, 5>{a1, rel(2), rel(3), 10.0 * std::log10(rms2 / 0.5), rel(7)};
  };
  const auto dry = harmonics({});
  CHECK(dry[1] < -100.0);
  CHECK(dry[2] < -100.0);
  FrameBake pd;
  pd.pd = 0.5f;
  const auto p = harmonics(pd);
  MESSAGE("pd 0.5: H2 " << p[1] << " dB, H3 " << p[2] << " dB");
  CHECK(p[1] > -20.0);  // the CZ squeeze: every harmonic, the 2nd strongly
  FrameBake bias;
  bias.bias = 0.5f;
  const auto b = harmonics(bias);
  MESSAGE("bias 0.5 alone: H2 " << b[1] << " dB, H3 " << b[2] << " dB");
  CHECK(b[1] == doctest::Approx(20.0 * std::log10(0.25)).epsilon(0.01));  // exactly b/2: −12 dB at 0.5
  CHECK(b[2] < -100.0);  // a quadratic: the 2nd harmonic only
  double lastH7 = -400.0;
  for (const float d : {0.1f, 0.25f, 0.5f, 0.75f, 1.0f}) {
    FrameBake drive;
    drive.drive = d;
    const auto r = harmonics(drive);
    MESSAGE("drive " << d << ": H3 " << r[2] << " dB, H7 " << r[4] << " dB, level " << r[3] << " dB re the dry sine");
    CHECK(r[4] > lastH7 + 1.0);         // richer at every step (the colour moves over the whole knob)
    CHECK(std::fabs(r[3]) <= 0.3);      // the level stays (WT.3's peak-normalised tanh rose by up to 2.8 dB)
    CHECK(r[1] < -100.0);               // odd: no even harmonics without a bias
    lastH7 = r[4];
  }
  CHECK(lastH7 > -20.0);
  CHECK(lastH7 < -17.0);  // rich, not a square (a square's 7th: −16.9 dB)
}

// Ticket 2026-12-21_22-47-37: bias -1 with drive 0.6 played at -55 dB, drive 1 at -80 dB (the drive saturated the whole wave).
TEST_CASE("wavetable (BR22.E): the drive keeps the wave's level at every bias and fold, and starts at the undriven wave") {
  constexpr uint32_t N = 8192;
  auto stage = [&](double amp, double fold, double drive, double bias) {
    const ValueShape s = valueShape(fold, drive, bias);
    std::vector<double> y(N);
    for (uint32_t i = 0; i < N; ++i) y[i] = shapeValue(amp * std::sin(2.0 * std::numbers::pi * (i + 0.5) / N), s);
    return y;
  };
  auto ac = [&](const std::vector<double>& y) {
    double m = 0.0, e = 0.0;
    for (const double v : y) m += v / N;
    for (const double v : y) e += (v - m) * (v - m) / N;
    return std::sqrt(e);
  };
  for (const double amp : {1.0, 0.3})
    for (const double fold : {0.0, 0.01, 0.1, 0.5})
      for (const double bias : {-1.0, -0.5, 0.0, 0.5, 1.0}) {
        CAPTURE(amp);
        CAPTURE(fold);
        CAPTURE(bias);
        const std::vector<double> dry = stage(amp, fold, 0.0, bias);
        for (const double drive : {0.1, 0.3, 0.6, 1.0}) {
          CAPTURE(drive);
          const double r = ac(stage(amp, fold, drive, bias)) / ac(dry);
          CHECK(r > 0.45);  // (WT.6: 0.00003 at bias -1, drive 1)
          CHECK(r < 4.5);   // (a quiet wave driven hard comes up to full scale, as without a bias)
        }
        const std::vector<double> barely = stage(amp, fold, 1e-5, bias);  // no step where the knob leaves 0
        double step = 0.0;
        for (uint32_t i = 0; i < N; ++i) step = std::max(step, std::fabs(barely[i] - dry[i]));
        CHECK(step < 1e-6);
      }
}

TEST_CASE("wavetable_live: the bake stays alias-free (bin-exact reads, ≤ −100 dBFS below 20 kHz)") {
  constexpr uint32_t N = 1u << 15;
  pq::test::AliasMeter meter(N);
  double worst = -400;
  for (const Static& c : kStatics) {
    FrameBake bake;
    bake.warpMode = c.mode;
    bake.warp = static_cast<float>(c.warp);
    bake.fold = static_cast<float>(c.fold);
    bake.sync = static_cast<float>(c.sync);
    bake.pd = static_cast<float>(c.pd);
    bake.drive = static_cast<float>(c.drive);
    bake.bias = static_cast<float>(c.bias);
    const TablePtr t = build({ftfix::basic(BasicCycle::Saw)}, kSr, bake, false, 64);
    for (const uint32_t k0 : {27u, 111u, 443u, 1777u, 5001u}) {  // 40 Hz … 7.3 kHz
      FrameReadState st{};
      std::vector<float> ph(N + 4096), y(N + 4096);
      rampPhase(0, N + 4096, k0, N, ph.data());
      const float pos = 0.0f;
      readFrameTableL1(t->view(), st, ph.data(), &pos, false, N + 4096, y.data());
      const auto rep = meter.measure(std::span<const float>(y.data() + 4096, N), k0, kSr, [](uint32_t) { return -1.0; });
      CAPTURE(c.name);
      CAPTURE(k0);
      CHECK(rep.worstAliasDb <= -100.0);
      worst = std::max(worst, rep.worstAliasDb);
    }
  }
  MESSAGE("bake, static controls: worst alias " << worst << " dBFS");
}

namespace {

struct Bound {
  const char* name;
  uint32_t os;
  double bound;
};

void aliasSuite(double sr, uint32_t N, std::vector<uint32_t> pitches, std::vector<double> mods,
                std::vector<uint32_t> factors, const std::vector<Bound>& bounds) {
  for (const double fmHz : mods) {
    const uint32_t km = static_cast<uint32_t>(std::lround(fmHz * N / sr)) | 1u;
    for (const AliasCase& c : aliasCases(static_cast<double>(km) / N))
      for (const uint32_t os : factors) {
        AliasResult worst;
        double at = 0;
        for (const uint32_t k0 : pitches) {
          const AliasResult r = runAliasCase(c, {ftfix::basic(BasicCycle::Saw)}, os, k0, N, sr);
          if (r.worst > worst.worst) {
            worst.worst = r.worst;
            at = k0 * sr / N;
          }
          worst.inherent = std::max(worst.inherent, r.inherent);
        }
        MESSAGE("alias proof " << sr << " Hz, modulator " << km * sr / N << " Hz, " << c.name << ", os " << os
                               << ": worst " << worst.worst << " dBFS (f0 " << at << " Hz); sampling the reference at "
                               << os << "x folds " << worst.inherent << " dBFS");
        for (const Bound& b : bounds)
          if (c.name == b.name && os == b.os) {
            CAPTURE(c.name);
            CAPTURE(os);
            CHECK(worst.worst <= b.bound);
          }
      }
  }
}

}  // namespace

TEST_CASE("wavetable_live: the alias proof against the 64x reference (48 kHz, 1760 Hz, a 2 kHz modulator)") {
  aliasSuite(kSr, 1u << 14, {601u}, {2001.0}, {4u, 8u},
             {{"bend", 4, -79}, {"mirror", 4, -88}, {"pulse width", 4, -77}, {"fold", 4, -74}, {"sync", 4, -58},
              {"bend", 8, -87}, {"mirror", 8, -107}, {"pulse width", 8, -84}, {"fold", 8, -89}, {"sync", 8, -65},
              // bug-wavetable: a full-depth 2 kHz sweep of θ over 0 … 12π spreads past 8·48 kHz: the live path equals
              // the reference sampled at ×4 / ×8 (−64 / −75 dBFS: that sampling's own folding — QUESTIONS
              // Q?-bug-wavetable-a); the bound guards the kernel against it
              {"fold 0-1", 4, -63}, {"fold 0-1", 8, -74},
              // WT.3 (measured −63.8 / −71.2 dBFS): phase distortion swept over its whole range at 2 kHz is an FM of
              // the read at full depth; its auto factor is ×16 (a live pd takes sync along), measured below. WT.6
              // (measured): the level-compensated drive −95.2 / −110.7; the bias, now also bending the saw itself
              // (a band ×2) while swept over ±1 at 2 kHz, −88.1 / −99.8 — what sampling the reference at ×4 / ×8
              // folds (−88.1 / −99.8): the kernel adds nothing
              {"pd", 4, -62}, {"pd", 8, -70}, {"drive", 4, -94}, {"drive", 8, -109}, {"bias", 4, -87}, {"bias", 8, -99}});
}

TEST_CASE("wavetable_live (WT.3): phase distortion swept at audio rate, at its auto factor x16") {
  constexpr uint32_t N = 1u << 14;
  const uint32_t km = static_cast<uint32_t>(std::lround(2001.0 * N / kSr)) | 1u;
  for (const AliasCase& c : aliasCases(static_cast<double>(km) / N)) {
    if (c.name != "pd") continue;
    const AliasResult r = runAliasCase(c, {ftfix::basic(BasicCycle::Saw)}, 16, 601, N, kSr);
    MESSAGE("pd at x16: worst " << r.worst << " dBFS; sampling the reference at 16x folds " << r.inherent << " dBFS");
    CHECK(r.worst <= -76.0);
  }
}

TEST_CASE("wavetable_live (TMM.18): a backward phase (negative frequency) is the time-reversed output, corrections included") {
  // Static controls: φ = frac(−k0·n / N) is the forward render mirrored in time (the region's sub-sample grid, the
  // phase interpolation, the linear-phase residuals and the level rule are all symmetric; the half-bands are LTI), so
  // the two spectra's magnitudes agree bin for bin. Audio-rate modulated controls (their time reversed too: a sine at
  // −fm): the kernel's control deltas are backward differences, which time reversal turns into forward ones, so the
  // renders are not exact mirrors; there the backward render's alias level against the (reversal-invariant) spectrum
  // of the 64x reference must stay at the forward one's: within 2 dB at a 120 Hz modulator, within 6 dB at 2 kHz
  // (measured: sync −69.3 vs −69.8 dBFS; pulse width −89.7 vs −95.1, the one residual difference, QUESTIONS
  // Q?-TMM.18-a). Before TMM.18 the corrections assumed a forward phase (a backward wrap was no event, a backward kink
  // no crossing): static backward renders differed from the forward ones by −73.7 … −86.8 dB, and the modulated
  // backward renders aliased at −65.5 / −80.4 dBFS (120 Hz) and −35.2 / −50.9 dBFS (2 kHz).
  constexpr uint32_t N = 1u << 14, k0 = 601;
  const TablePtr t = build({ftfix::basic(BasicCycle::Saw)}, kSr);
  struct Static {
    const char* name;
    WarpMode mode;
    double warp, fold, sync;
  };
  const Static statics[] = {{"sync 0.37", WarpMode::Bend, 0, 0, 0.37},
                            {"bend 0.8", WarpMode::Bend, 0.8, 0, 0},
                            {"pulse width -0.6", WarpMode::PulseWidth, -0.6, 0, 0},
                            {"mirror 0.6", WarpMode::Mirror, 0.6, 0, 0},
                            {"pw 0.4 + sync 0.2 + fold 0.1", WarpMode::PulseWidth, 0.4, 0.1, 0.2}};
  for (const Static& c : statics)
    for (const bool corr : {true, false}) {
      FrameTableSlot slot(t);
      LiveRegion fwd(8, kSr, c.mode, corr, constant(c.warp), constant(c.fold), constant(c.sync));
      LiveRegion bwd(8, kSr, c.mode, corr, constant(c.warp), constant(c.fold), constant(c.sync));
      const double d =
          compare(amplitudes(renderLive(bwd, slot, N - k0, N)), amplitudes(renderLive(fwd, slot, k0, N)), kSr, N).worstDb;
      CAPTURE(std::string(c.name));
      CAPTURE(corr);
      MESSAGE("backward vs forward spectra (os 8, " << k0 * kSr / N << " Hz): " << std::string(c.name)
                                                    << (corr ? std::string() : std::string(" (no corr)")) << ": " << d
                                                    << " dB");
      CHECK(d <= -120.0);
    }
  for (const auto& [km, margin] : {std::pair{41.0, 2.0}, std::pair{683.0, 6.0}}) {
    const double fm = km / N;
    struct Modulated {
      const char* name;
      WarpMode mode;
      Ctl warp, sync, warpB, syncB;
    };
    const Modulated mods[] = {
        {"sync", WarpMode::Bend, constant(0), sine(0.3, 0.4, fm), constant(0), sine(0.3, 0.4, -fm)},
        {"pulse width", WarpMode::PulseWidth, sine(0.8, 0.0, fm), constant(0), sine(0.8, 0.0, -fm), constant(0)},
    };
    for (const Modulated& c : mods) {
      FrameTableSlot slot(t);
      LiveRegion fwd(8, kSr, c.mode, true, c.warp, constant(0), c.sync);
      LiveRegion bwd(8, kSr, c.mode, true, c.warpB, constant(0), c.syncB);
      Reference ref;
      ref.os = 8;
      ref.sampleRate = kSr;
      const std::vector<double> want = ref.amplitudes(t->view(), c.mode, c.warp, constant(0), c.sync, k0, N);
      const double af = compare(amplitudes(renderLive(fwd, slot, k0, N)), want, kSr, N).worstDb;
      const double ab = compare(amplitudes(renderLive(bwd, slot, N - k0, N)), want, kSr, N).worstDb;
      CAPTURE(std::string(c.name));
      CAPTURE(km);
      MESSAGE("alias against the 64x reference (os 8, " << k0 * kSr / N << " Hz, modulator " << km * kSr / N
                                                         << " Hz): " << std::string(c.name) << ": forward " << af
                                                         << " dBFS, backward " << ab << " dBFS");
      CHECK(ab <= af + margin);
    }
  }
}

// The slow tier: 108 Hz … 12 kHz, os 4 / 8 / 16, one case per rate and modulator (each ≈ 20 s: the suite's shards
// run them in parallel). Measured only (QUESTIONS TMM.8 records the table); the default case above guards regressions.
void slowAliasProof(double sr, double fm) {
  constexpr uint32_t N = 1u << 14;
  std::vector<uint32_t> pitches;
  for (const double f : {108.0, 442.0, 1760.0, 4400.0, 12000.0})
    pitches.push_back(static_cast<uint32_t>(std::lround(f * N / sr)) | 1u);
  aliasSuite(sr, N, pitches, {fm}, {4u, 8u, 16u}, {});
}
#define PQ_SLOW_ALIAS(sr, fm)                                                                                   TEST_CASE("wavetable_live: the alias proof at " #sr " Hz, a " #fm " Hz modulator, 108 Hz - 12 kHz, os 4 / 8 / 16" *             doctest::test_suite("slow")) {                                                                        slowAliasProof(sr, fm);                                                                                     }
PQ_SLOW_ALIAS(44100.0, 1000.0)
PQ_SLOW_ALIAS(44100.0, 2000.0)
PQ_SLOW_ALIAS(44100.0, 5000.0)
PQ_SLOW_ALIAS(48000.0, 1000.0)
PQ_SLOW_ALIAS(48000.0, 2000.0)
PQ_SLOW_ALIAS(48000.0, 5000.0)
PQ_SLOW_ALIAS(96000.0, 1000.0)
PQ_SLOW_ALIAS(96000.0, 2000.0)
PQ_SLOW_ALIAS(96000.0, 5000.0)

TEST_CASE("wavetable_live: the corrections remove the sync step's and the kinks' aliasing") {
  constexpr uint32_t N = 1u << 14, k0 = 601;
  const double fm = 683.0 / N;
  (void)fm;
  for (const AliasCase& base : {AliasCase{"sync", WarpMode::Bend, constant(0), constant(0), constant(0.37), true},
                                AliasCase{"pulse width", WarpMode::PulseWidth, constant(-0.6), constant(0),
                                          constant(0), true},
                                AliasCase{"bend", WarpMode::Bend, constant(0.8), constant(0), constant(0), true}}) {
    AliasCase off = base;
    off.corr = false;
    const double with = runAliasCase(base, {ftfix::basic(BasicCycle::Saw)}, 8, k0, N, kSr).worst;
    const double without = runAliasCase(off, {ftfix::basic(BasicCycle::Saw)}, 8, k0, N, kSr).worst;
    MESSAGE(base.name << " (static, os 8, 1760 Hz): with corrections " << with << " dBFS, without " << without << " dBFS");
    CAPTURE(base.name);
    CHECK(with <= without - 10.0);
  }
}

// ---- WV.1: an automatic factor's strides (wave_live.h "Stride") --------------------------------------------------------
namespace {

float strideOf(const LiveRegion& r) {
  return static_cast<const WavetableLiveState*>(static_cast<const void*>(r.live.mem.data()))->stride[0];
}
// The worst bin below 20 kHz between two renders of N samples (periodic in N), the first one `late` samples later.
double shiftedDifference(const std::vector<float>& a, const std::vector<float>& b, double late) {
  const uint32_t N = static_cast<uint32_t>(a.size());
  RealFft fft(N);
  std::vector<float> ar(N / 2 + 1), ai(N / 2 + 1), br(N / 2 + 1), bi(N / 2 + 1);
  fft.forward(a.data(), ar.data(), ai.data());
  fft.forward(b.data(), br.data(), bi.data());
  double worst = 0;
  for (uint32_t q = 1; q < N / 2 && q * kSr / N < 20000.0; ++q) {
    const double w = -kTwoPi * q * late / N, co = std::cos(w), si = std::sin(w);
    worst = std::max(worst, std::hypot(ar[q] - (br[q] * co - bi[q] * si), ai[q] - (br[q] * si + bi[q] * co)));
  }
  return 20.0 * std::log10(std::max(worst * 2.0 / N, 1e-30));
}
constexpr double kStrideLate = 0.75;  // base samples: kLiveCorrHalf·4 region frames instead of kLiveCorrHalf, at x16

struct StrideCase {
  AliasCase c;
  double hz;
  uint32_t os;
  float shortest, longest;  // the strides it may run at
};

}  // namespace

TEST_CASE("wavetable_live (WV.1): an automatic factor computes low notes at x4 and gives what every frame gives") {
  constexpr uint32_t N = 1u << 13;
  const double lfo = 1.0 / N;  // 5.9 Hz
  const auto off = constant(0);
  const StrideCase cases[] = {
      {{"pd", WarpMode::Bend, off, off, off, true, sine(0.4, 0.3, lfo)}, 110, 16, 4, 4},
      {{"bend", WarpMode::Bend, sine(0.4, 0.4, lfo), off, off, true}, 220, 16, 4, 4},
      {{"mirror + pd", WarpMode::Mirror, sine(0.9, 0.0, lfo), off, off, true, constant(0.4)}, 330, 16, 4, 4},
      {{"sync", WarpMode::Bend, off, off, sine(0.05, 0.1, lfo), true}, 110, 16, 4, 4},
      {{"pd + fold", WarpMode::Bend, off, sine(0.05, 0.1, lfo), off, true, constant(0.4)}, 110, 16, 4, 4},
      {{"fold", WarpMode::Bend, off, sine(0.05, 0.1, lfo), off, false}, 220, 8, 2, 2},
      // The safe rates of high and driven notes: as the second reader of AQ found, x4 is not enough for this one.
      {{"pulse width + sync 7.5 + pd", WarpMode::PulseWidth, constant(0.5), off, constant(6.5 / 15.0), true, constant(0.5)}, 439, 16, 1, 1},
      {{"bend high", WarpMode::Bend, sine(0.4, 0.4, lfo), off, off, true}, 1760, 16, 1, 2},
      {{"fold full", WarpMode::Bend, off, sine(0.5, 0.5, lfo), off, false}, 1760, 8, 1, 1},
  };
  const TablePtr t = build({ftfix::basic(BasicCycle::Saw)}, kSr);
  for (const StrideCase& s : cases) {
    CAPTURE(s.c.name);
    const uint32_t k0 = static_cast<uint32_t>(std::lround(s.hz * N / kSr)) | 1u;
    FrameTableSlot slot(t);
    auto region = [&](bool automatic) {
      LiveRegion r(s.os, kSr, s.c.mode, s.c.corr, s.c.warp, s.c.fold, s.c.sync);
      r.pd = s.c.pd;
      r.automatic = automatic;
      return r;
    };
    LiveRegion fixed = region(false), automatic = region(true);
    const std::vector<float> y0 = renderLive(fixed, slot, k0, N), y1 = renderLive(automatic, slot, k0, N);
    CHECK(strideOf(fixed) == 0.0f);
    CHECK(strideOf(automatic) >= s.shortest);
    CHECK(strideOf(automatic) <= s.longest);
    const double d = shiftedDifference(y1, y0, s.c.corr ? kStrideLate : 0.0);
    Reference ref;
    ref.os = s.os;
    ref.pd = s.c.pd;
    const std::vector<double> want = ref.amplitudes(t->view(), s.c.mode, s.c.warp, s.c.fold, s.c.sync, k0, N);
    const double a0 = compare(amplitudes(y0), want, kSr, N).worstDb, a1 = compare(amplitudes(y1), want, kSr, N).worstDb;
    MESSAGE(s.c.name << " at " << s.hz << " Hz: stride " << strideOf(automatic) << ", against every frame " << d
                     << " dBFS; aliases " << a1 << " (every frame " << a0 << ") dBFS");
    CHECK(d <= -100.0);
    CHECK(a1 <= std::max(-100.0, a0 + 1.0));
  }
}

TEST_CASE("wavetable_live (WV.1): a stride that changes inside a held note leaves no trace") {
  // pd's depth and the sync sweep the bounds up and down across the limits, so the stride goes 4 → 2 → 1 and back.
  constexpr uint32_t N = 1u << 13, k0 = 37;
  const TablePtr t = build({ftfix::basic(BasicCycle::Saw)}, kSr);
  for (const uint32_t block : {64u, 128u, 17u}) {
    CAPTURE(block);
    FrameTableSlot slot(t);
    auto render = [&](bool automatic, uint32_t& changes) {
      LiveRegion r(16, kSr, WarpMode::Bend, true, constant(0.3), constant(0), sine(0.45, 0.5, 1.0 / N));
      r.automatic = automatic;
      std::vector<float> out, ph(block), y(block);
      float last = 0;
      while (r.time < 2 * N) {
        const uint32_t b = std::min<uint32_t>(block, static_cast<uint32_t>(2 * N - r.time));
        rampPhase(r.time, b, k0, N, ph.data());
        r.block(slot, ph.data(), b, y.data());
        out.insert(out.end(), y.begin(), y.begin() + b);
        changes += strideOf(r) != last;
        last = strideOf(r);
      }
      return std::vector<float>(out.end() - N, out.end());
    };
    uint32_t c0 = 0, c1 = 0;
    const std::vector<float> y0 = render(false, c0), y1 = render(true, c1);
    CHECK(c0 == 0);
    CHECK(c1 >= 5);
    const double d = shiftedDifference(y1, y0, kStrideLate);
    MESSAGE("blocks of " << block << ": " << c1 << " strides, against every frame " << d << " dBFS");
    CHECK(d <= -90.0);
  }
}

TEST_CASE("wavetable_live (WV.1): 8 lanes at their own strides equal each lane alone, bit for bit; freed lanes are 0") {
  const TablePtr a = build({ftfix::basic(BasicCycle::Saw)}, kSr), b = build({ftfix::basic(BasicCycle::Square)}, kSr);
  pq::EpochReclaimer rec;
  FrameTableSlot slot(a);
  constexpr uint32_t kOs = 16, kMaxBase = 128;
  const double hz[8] = {55, 220, 700, 1500, 3000, 12000, 110, 440};
  for (const uint32_t mode : {0u, 1u, 2u})
    for (const uint32_t mask : {0xFFu, 0x25u, 0x10u}) {
      CAPTURE(mode);
      CAPTURE(mask);
      State all(Atom::WavetableLive, 8, kSr * kOs);
      std::vector<State> one;
      for (uint32_t l = 0; l < 8; ++l) one.emplace_back(Atom::WavetableLive, 1, kSr * kOs);
      alignas(32) float zero[8] = {}, modeV[8], corr[8];
      std::fill(modeV, modeV + 8, static_cast<float>(mode) + kLiveAutomatic);
      std::fill(corr, corr + 8, 1.0f);
      std::vector<float> ph(kMaxBase * kOs * 8), pd(ph.size()), y(ph.size()), p1(kMaxBase * kOs), d1(p1.size()), y1(p1.size());
      uint64_t frame = 0;
      uint32_t seen = 0, wrong = 0, round = 0;
      for (const uint32_t base : {128u, 7u, 64u, 1u, 128u, 33u, 128u, 2u, 128u, 128u}) {
        if (++round == 4) slot.publish(slot.acquire()->generation % 2 ? b : a, rec);
        const uint32_t n = base * kOs;
        for (uint32_t f = 0; f < n; ++f, ++frame)
          for (uint32_t l = 0; l < 8; ++l) {
            const double x = static_cast<double>(frame + 1) * hz[l] * (round >= 5 ? 1.0 : 0.5) / (kSr * kOs);
            ph[f * 8 + l] = std::min(static_cast<float>(x - std::floor(x)), 0.99999994f);
            pd[f * 8 + l] = static_cast<float>(0.4 * std::sin(1e-5 * static_cast<double>(frame) + l));
          }
        constexpr uint32_t kSpl = 0x3DEu;  // all but the phase and pd
        const float* in8[10] = {ph.data(), zero, zero, zero, zero, pd.data(), zero, zero, modeV, corr};
        float* out8[1] = {y.data()};
        KernelArgs k8{in8, out8, all.mem.data(), &slot, n, 10, 1, kSpl};
        k8.laneMask = mask;
        findKernel(Atom::WavetableLive, 8, kSpl)(k8);
        const auto& st = *static_cast<const WavetableLiveState*>(static_cast<const void*>(all.mem.data()));
        for (uint32_t l = 0; l < 8; ++l) {
          if (((mask >> l) & 1u) == 0) {
            for (uint32_t f = 0; f < n; ++f) wrong += y[f * 8 + l] != 0.0f;
            continue;
          }
          seen |= static_cast<uint32_t>(st.stride[l]);
          for (uint32_t f = 0; f < n; ++f) {
            p1[f] = ph[f * 8 + l];
            d1[f] = pd[f * 8 + l];
          }
          const float* in1[10] = {p1.data(), zero, zero, zero, zero, d1.data(), zero, zero, modeV, corr};
          float* out1[1] = {y1.data()};
          KernelArgs k1{in1, out1, one[l].mem.data(), &slot, n, 10, 1, kSpl};
          findKernel(Atom::WavetableLive, 1, kSpl)(k1);
          for (uint32_t f = 0; f < n; ++f) wrong += y1[f] != y[f * 8 + l];
        }
      }
      CHECK(wrong == 0);
      if (mask == 0xFFu) CHECK(seen == 7u);  // every stride ran
      rec.collect();
    }
}

TEST_CASE("wavetable_live (WV.1): a loop's calls of one frame run as without strides; nothing allocates") {
  REQUIRE(pq::alloc_trap::installed());
  FrameTableSlot slot(build({ftfix::basic(BasicCycle::Saw)}, kSr));
  State plain(Atom::WavetableLive, 1, kSr * 16), automatic(Atom::WavetableLive, 1, kSr * 16);
  alignas(32) float zero[8] = {}, warp[8], modeP[8] = {}, modeA[8], corr[8];
  std::fill(warp, warp + 8, 0.4f);
  std::fill(modeA, modeA + 8, kLiveAutomatic);
  std::fill(corr, corr + 8, 1.0f);
  constexpr uint32_t kSpl = 0x3FEu;
  const KernelFn fn = findKernel(Atom::WavetableLive, 1, kSpl);
  uint32_t wrong = 0;
  uint64_t violations = 0;
  auto call = [&](State& s, const float* mode, const float* ph, uint32_t n, float* out) {
    const float* in[10] = {ph, zero, warp, zero, zero, zero, zero, zero, mode, corr};
    float* outs[1] = {out};
    KernelArgs k{in, outs, s.mem.data(), &slot, n, 10, 1, kSpl};
    fn(k);
  };
  violations += pq::alloc_trap::countRtViolations([&] {
    for (uint32_t f = 0; f < 4000; ++f) {
      const float ph = static_cast<float>((f * 9u) % 4096u) / 4096.0f;
      float a = 0, b = 0;
      call(plain, modeP, &ph, 1, &a);
      call(automatic, modeA, &ph, 1, &b);
      wrong += a != b;
    }
  });
  CHECK(wrong == 0);
  std::vector<float> ph(2048), y(2048);
  for (uint32_t f = 0; f < 2048; ++f) ph[f] = static_cast<float>(f % 1024u) / 1024.0f * 0.5f;
  violations += pq::alloc_trap::countRtViolations([&] {
    for (uint32_t i = 0; i < 4; ++i) call(automatic, modeA, ph.data(), 2048, y.data());
  });
  CHECK(violations == 0);
}

TEST_CASE("wavetable_live (WV.1): a fast position, tables published without a pause and a set factor end long strides") {
  const TablePtr a = build({ftfix::basic(BasicCycle::Saw), ftfix::basic(BasicCycle::Square)}, kSr), b = build({ftfix::basic(BasicCycle::Square), ftfix::basic(BasicCycle::Saw)}, kSr);
  constexpr uint32_t kOs = 16, kN = 128 * kOs;
  pq::EpochReclaimer rec;
  FrameTableSlot slot(a);
  State state(Atom::WavetableLive, 1, kSr * kOs);
  const auto& st = *static_cast<const WavetableLiveState*>(static_cast<const void*>(state.mem.data()));
  alignas(32) float zero[8] = {}, warp[8], mode[8], corr[8];
  std::fill(warp, warp + 8, 0.3f);
  std::fill(corr, corr + 8, 1.0f);
  std::vector<float> ph(kN), pos(kN), y(kN);
  double phase = 0;
  uint64_t frame = 0;
  // One block of 128 base frames at `hz`, the position swinging over both table frames at `posHz`.
  auto run = [&](double hz, double posHz, bool automatic) {
    std::fill(mode, mode + 8, automatic ? kLiveAutomatic : 0.0f);
    for (uint32_t f = 0; f < kN; ++f, ++frame) {
      ph[f] = std::min(static_cast<float>(phase), 0.99999994f);
      phase += hz / (kSr * kOs);
      phase -= std::floor(phase);
      pos[f] = static_cast<float>(0.5 + 0.4 * std::sin(kTwoPi * posHz * static_cast<double>(frame) / (kSr * kOs)));
    }
    constexpr uint32_t kSpl = 0x3FCu;  // all but the phase and the position
    const float* in[10] = {ph.data(), pos.data(), warp, zero, zero, zero, zero, zero, mode, corr};
    float* out[1] = {y.data()};
    KernelArgs k{in, out, state.mem.data(), &slot, kN, 10, 1, kSpl};
    findKernel(Atom::WavetableLive, 1, kSpl)(k);
    return st.stride[0];
  };
  CHECK(run(110, 5, true) == 4.0f);
  CHECK(run(110, 5000, true) == 1.0f);  // a corner per table frame passed: -57 dBFS at a quarter of the frames
  CHECK(run(110, 5, true) == 4.0f);
  for (uint32_t i = 0; i < 40; ++i) {  // a crossfade is always running
    slot.publish(i % 2 ? a : b, rec);
    const float stride = run(i < 20 ? 110 : 5000, 5, true);
    CHECK(stride == (i < 20 ? 4.0f : 1.0f));
    rec.collect();
  }
  for (uint32_t i = 0; i < 40; ++i) (void)run(110, 5, true);
  CHECK(st.stride[0] == 4.0f);
  CHECK(run(110, 5, false) == 0.0f);  // the user set the factor: every frame, nothing held back
  for (const auto& w : st.wait) CHECK(w[0] == 0.0f);
}

TEST_CASE("wavetable_live: with corrections a swap is the crossfade of the two tables' outputs at any call length") {
  const TablePtr a = build({ftfix::basic(BasicCycle::Saw)}, kSr), b = build({ftfix::basic(BasicCycle::Square)}, kSr);
  constexpr uint32_t kBefore = 256, kFrames = 1600;
  const uint32_t fade = frameTableFadeFrames(kSr);
  REQUIRE(fade + 64 < kFrames);
  alignas(32) float zero[8] = {}, warp[8], corr[8];
  std::fill(warp, warp + 8, 0.4f);
  std::fill(corr, corr + 8, 1.0f);
  std::vector<float> ph(kBefore + kFrames);
  for (uint32_t f = 0; f < kBefore + kFrames; ++f) ph[f] = static_cast<float>(std::fmod(440.0 / kSr * f, 1.0));
  constexpr uint32_t kSpl = 0x3FEu;  // all but the phase
  auto run = [&](State& s, const FrameTableSlot& slot, uint32_t from, uint32_t n, uint32_t call, float* out) {
    for (uint32_t f = 0; f < n; f += call) {
      const float* in[10] = {ph.data() + from + f, zero, warp, zero, zero, zero, zero, zero, zero, corr};
      float* outs[1] = {out + f};
      KernelArgs k{in, outs, s.mem.data(), &slot, std::min(call, n - f), 10, 1, kSpl};
      findKernel(Atom::WavetableLive, 1, kSpl)(k);
    }
  };
  for (const uint32_t call : {1u, 4u, 7u, 64u, 100u, kFrames}) {
    CAPTURE(call);
    pq::EpochReclaimer rec;
    FrameTableSlot slot(a), onlyA(a), onlyB(b);  // (all three at generation 1: a copied state goes on without a fade)
    State s(Atom::WavetableLive, 1, kSr), sa(Atom::WavetableLive, 1, kSr), sb(Atom::WavetableLive, 1, kSr);
    std::vector<float> head(kBefore), y(kFrames), ya(kFrames), yb(kFrames);
    run(s, slot, 0, kBefore, call, head.data());
    std::memcpy(sa.mem.data(), s.mem.data(), sizeof(WavetableLiveState));
    std::memcpy(sb.mem.data(), s.mem.data(), sizeof(WavetableLiveState));
    slot.publish(b, rec);
    run(s, slot, kBefore, kFrames, call, y.data());
    run(sa, onlyA, kBefore, kFrames, call, ya.data());
    run(sb, onlyB, kBefore, kFrames, call, yb.data());
    double worst = 0, apart = 0;
    for (uint32_t f = 0; f < kFrames; ++f) {
      const double g = std::min(1.0, static_cast<double>(f + 1) / fade);
      worst = std::max(worst, std::fabs(ya[f] + g * (static_cast<double>(yb[f]) - ya[f]) - y[f]));
      apart = std::max(apart, std::fabs(static_cast<double>(yb[f]) - ya[f]));
    }
    CHECK(apart > 0.5);
    CHECK(worst < 1e-4);
  }
}

TEST_CASE("wavetable_live / wavetable_shape: swaps crossfade, taps are written, no kernel call allocates") {
  REQUIRE(pq::alloc_trap::installed());
  const TablePtr a = build({ftfix::basic(BasicCycle::Saw)}, kSr, {}, true);
  const TablePtr b = build({ftfix::basic(BasicCycle::Square), ftfix::basic(BasicCycle::Triangle)}, kSr, {}, true);
  // WS.1: a and c are exact (c: a crossfade, read between frames at position 0.25), b is not (a spectral morph).
  ftfix::SpecHolder ch({ftfix::basic(BasicCycle::Saw), ftfix::basic(BasicCycle::Sine)}, kSr, 64, GapMode::Crossfade);
  ch.spec.antiderivative = true;
  const TablePtr c = std::make_shared<const FrameTable>(FrameTableBuilder{}.build(ch.spec).value());
  REQUIRE(a->view().exact != nullptr);
  REQUIRE(b->view().exact == nullptr);
  REQUIRE(c->view().exact != nullptr);
  pq::EpochReclaimer rec;
  FrameTableSlot slot(a);
  slot.tap()->addReader();
  constexpr uint32_t F = 256;
  // The kernels' own inputs, prepared outside the allocation scope.
  std::vector<float> ph(F * 8), pos(F * 8, 0.25f), w(F * 8), f(F * 8), s(F * 8), x(F * 8), out(F * 8);
  for (uint32_t i = 0; i < F * 8; ++i) {
    ph[i] = static_cast<float>(std::fmod(0.0123 * i, 1.0));
    w[i] = static_cast<float>(std::sin(0.01 * i));
    f[i] = static_cast<float>(0.3 + 0.3 * std::sin(0.007 * i));
    s[i] = static_cast<float>(0.5 + 0.5 * std::sin(0.003 * i));
    x[i] = static_cast<float>(0.9 * std::sin(0.05 * i));
  }
  alignas(32) float corr[8] = {1, 1, 1, 1, 1, 1, 1, 1};
  std::vector<State> lives, shapes;
  for (const uint32_t lanes : {1u, 8u}) {
    lives.emplace_back(Atom::WavetableLive, lanes, 4 * kSr);
    shapes.emplace_back(Atom::WavetableShape, lanes, 2 * kSr);
  }
  uint64_t violations = 0;
  double peak = 0;
  for (uint32_t round = 0; round < 8; ++round) {
    if (round % 2) slot.publish(round % 4 == 1 ? b : c, rec);  // outside the scope (it allocates by design)
    violations += pq::alloc_trap::countRtViolations([&] {
      for (uint32_t li = 0; li < 2; ++li) {
        const uint32_t lanes = li == 0 ? 1u : 8u;
        for (const float mode : {0.0f, 1.0f, 2.0f}) {
          alignas(32) float modeV[8] = {mode, mode, mode, mode, mode, mode, mode, mode};
          alignas(32) static const float zero8[8] = {};
          const float* ins[10] = {ph.data(), pos.data(), w.data(), f.data(), s.data(), zero8, zero8, zero8, modeV, corr};
          float* outs[1] = {out.data()};
          constexpr uint32_t kMask = (1u << 5) | (1u << 6) | (1u << 7) | (1u << 8) | (1u << 9);
          KernelArgs ka{ins, outs, lives[li].mem.data(), &slot, F, 10, 1, kMask};
          findKernel(Atom::WavetableLive, lanes, kMask)(ka);
          for (uint32_t i = 0; i < F * lanes; ++i) peak = std::max(peak, std::fabs(static_cast<double>(out[i])));
        }
        const float* sins[2] = {x.data(), pos.data()};
        float* outs[1] = {out.data()};
        KernelArgs ks{sins, outs, shapes[li].mem.data(), &slot, F, 2, 1, 0u};
        findKernel(Atom::WavetableShape, lanes, 0u)(ks);
      }
    });
    for (uint32_t i = 0; i < F * 8; ++i) CHECK(std::isfinite(out[i]));
    rec.collect();
  }
  CHECK(violations == 0);
  CHECK(peak > 0.3);
  CHECK(slot.tap()->written(0) > 0);
  slot.tap()->removeReader();
}

// ---- TMM.8-fix (3): the common case, LFO- and envelope-rate modulation at the auto factor ------------------------

namespace {

// The control a Spl input plays: the function's values at the block ends, joined linearly (the kernel's ramp).
Ctl blockRamp(Ctl f, uint32_t block) {
  return [f, block](double t) {
    const double b = static_cast<double>(block);
    const double k = std::floor((t + 1.0) / b);  // the block whose end is at or after t: ends at k·b − 1 … (k+1)·b − 1
    const double t0 = k * b - 1.0, t1 = t0 + b;
    const double w = (t - t0) / b;
    return f(t0) + w * (f(t1) - f(t0));
  };
}

// A periodic envelope: 50 ms raised-cosine rise from lo to hi at t = 0, held, 50 ms fall at half the period.
Ctl envelope(double lo, double hi, double period, double sr) {
  return [=](double t) {
    double x = std::fmod(t, period);
    if (x < 0) x += period;
    const double ramp = 0.05 * sr;
    double g;
    if (x < ramp) g = 0.5 - 0.5 * std::cos(std::numbers::pi * x / ramp);
    else if (x < period / 2) g = 1.0;
    else if (x < period / 2 + ramp) g = 0.5 + 0.5 * std::cos(std::numbers::pi * (x - period / 2) / ramp);
    else g = 0.0;
    return lo + (hi - lo) * g;
  };
}

double runSlowCase(const AliasCase& c, uint32_t os, uint32_t k0, uint32_t N, bool spl) {
  const TablePtr t = build({ftfix::basic(BasicCycle::Saw)}, kSr);
  FrameTableSlot slot(t);
  LiveRegion r(os, kSr, c.mode, c.corr, c.warp, c.fold, c.sync);
  r.splControls = spl;
  r.automatic = true;  // WV.1: as the Wavetable runs them (its strides)
  const std::vector<double> live = amplitudes(renderLive(r, slot, k0, N, 16384));
  Reference ref;
  ref.os = os;
  ref.sampleRate = kSr;
  const auto ctl = [&](const Ctl& f) { return spl ? blockRamp(f, 64) : f; };
  const std::vector<double> want = ref.amplitudes(t->view(), c.mode, ctl(c.warp), ctl(c.fold), ctl(c.sync), k0, N);
  return compare(live, want, kSr, N).worstDb;
}

struct SlowMod {
  const char* name;
  std::function<Ctl(double lo, double hi)> make;
};

void slowModSuite(const std::vector<uint32_t>& pitches, const std::vector<SlowMod>& mods, bool spl, double bound,
                  const std::vector<std::string>& only = {}) {
  constexpr uint32_t N = 1u << 16;  // bins of 0.73 Hz: the slowest bin-exact LFO
  for (const SlowMod& m : mods) {
    const std::vector<AliasCase> cases = {
        {"bend", WarpMode::Bend, m.make(-1.0, 1.0), constant(0), constant(0), true},
        {"mirror", WarpMode::Mirror, m.make(-1.0, 1.0), constant(0), constant(0), true},
        {"pulse width", WarpMode::PulseWidth, m.make(-1.0, 1.0), constant(0), constant(0), true},
        {"fold", WarpMode::Bend, constant(0), m.make(0.0, 1.0), constant(0), false},
        {"sync", WarpMode::Bend, constant(0), constant(0), m.make(0.0, 1.0), true},
    };
    for (const AliasCase& c : cases) {
      if (!only.empty() && std::find(only.begin(), only.end(), c.name) == only.end()) continue;
      const uint32_t os = c.name == "fold" ? 8u : 16u;  // the auto factors (wavetableOversampling)
      double worst = -400, at = 0;
      for (const uint32_t k0 : pitches) {
        const double w = runSlowCase(c, os, k0, N, spl);
        if (w > worst) {
          worst = w;
          at = k0 * kSr / N;
        }
      }
      MESSAGE("slow modulation (" << (spl ? "automation, block ramps" : "audio-rate wire") << "): " << std::string(m.name)
                                  << ", " << c.name << " at x" << os << ": worst " << worst << " dBFS (f0 " << at << " Hz)");
      CAPTURE(m.name);
      CAPTURE(c.name);
      CHECK(worst <= bound);
    }
  }
}

// km: the LFO's bin (0.73 Hz each); 0: the 50 ms envelope.
std::vector<SlowMod> slowMods(std::vector<uint32_t> kms) {
  constexpr double N = 1u << 16;
  std::vector<SlowMod> v;
  for (const uint32_t km : kms) {
    if (km == 0) {
      v.push_back({"50 ms envelope", [N](double lo, double hi) { return envelope(lo, hi, N, kSr); }});
      continue;
    }
    const char* label = km == 1 ? "0.73 Hz LFO" : km == 3 ? "2.2 Hz LFO" : km == 7 ? "5.1 Hz LFO" : "19.8 Hz LFO";
    v.push_back({label, [km, N](double lo, double hi) { return sine(0.5 * (hi - lo), 0.5 * (hi + lo), km / N, 0.3); }});
  }
  return v;
}

}  // namespace

TEST_CASE("wavetable_live: LFO / envelope-rate modulation at the auto factor (48 kHz, 1760 Hz; bend and sync)") {
  slowModSuite({2405u}, slowMods({27u, 0u}), false, -100.0, {"bend", "sync"});
}

// The slow tier: every control, 0.73 / 2.2 / 5.1 / 19.8 Hz LFOs and the envelope, an audio-rate wire and automation
// (block ramps), 109 Hz and 4.4 kHz; one case per modulation and rate (each ≈ 30 s; the shards run them in parallel).
#define PQ_SLOW_MOD(km, spl, label)                                                                                    \
  TEST_CASE("wavetable_live: slow modulation " label " at the auto factor, 109 Hz / 4.4 kHz" *                         \
            doctest::test_suite("slow")) {                                                                           \
    slowModSuite({149u, 6005u}, slowMods({km}), spl, -100.0);                                                        \
  }
PQ_SLOW_MOD(1u, false, "(0.73 Hz LFO, audio rate)")
PQ_SLOW_MOD(3u, false, "(2.2 Hz LFO, audio rate)")
PQ_SLOW_MOD(7u, false, "(5.1 Hz LFO, audio rate)")
PQ_SLOW_MOD(27u, false, "(19.8 Hz LFO, audio rate)")
PQ_SLOW_MOD(0u, false, "(50 ms envelope, audio rate)")
PQ_SLOW_MOD(1u, true, "(0.73 Hz LFO, automation)")
PQ_SLOW_MOD(27u, true, "(19.8 Hz LFO, automation)")
PQ_SLOW_MOD(0u, true, "(50 ms envelope, automation)")

// ---- Shape mode ---------------------------------------------------------------------------------------------------

TEST_CASE("wavetable_shape: a still input reads the curve; ADAA is the mean of the curve over each step") {
  // WS.1: a drawn curve (not piecewise polynomial: the table path; the saw is exact now, tested below).
  const TablePtr t = build({ftfix::drawnFixture(1)[0]}, kSr, {}, true);
  REQUIRE(t->view().exact == nullptr);
  FrameTableSlot slot(t);
  ShapeRegion r(1, kSr);
  // A ramp in x from −1.5 to 1.5 (through the clamp on both sides), slow enough for the full-band level.
  constexpr uint32_t F = 3000;
  std::vector<float> x(F), y(F);
  for (uint32_t i = 0; i < F; ++i) x[i] = static_cast<float>(-1.5 + 3.0 * i / (F - 1));
  r.block(slot, x.data(), F, y.data());
  double worst = 0;
  for (uint32_t i = 1; i < F; ++i) {
    // The level the kernel holds at this speed (|Δcu| at most 1/(F − 1)·1.5), and the mean of g over [u₀, u₁].
    const double u0 = 0.5 * x[i - 1] + 0.5, u1 = 0.5 * x[i] + 0.5;
    const double du = std::fabs(std::clamp(u1, 0.0, 1.0) - std::clamp(u0, 0.0, 1.0));
    const LiveLevels lv = liveLevels(t->view(), static_cast<float>(i > 1 ? 1.5 / (F - 1) : du));
    double m = 0;
    for (int k = 0; k < 64; ++k) m += shapeCurve(t->view(), 0.0f, lv, u0 + (u1 - u0) * (k + 0.5) / 64);
    m /= 64;
    worst = std::max(worst, std::fabs(m - y[i]));
  }
  MESSAGE("ADAA vs the curve's mean: " << worst);
  CHECK(worst < 2e-3);
  // A constant input: the midpoint fallback, the curve itself.
  std::vector<float> c(64, 0.3f), yc(64);
  ShapeRegion r2(1, kSr);
  r2.block(slot, c.data(), 64, yc.data());
  CHECK(std::fabs(yc[63] - shapeCurve(t->view(), 0.0f, liveLevels(t->view(), 0.0f), 0.65)) < 1e-5);
  // A table built without the antiderivative plays silence (Shape mode needs it).
  FrameTableSlot plain(build({ftfix::basic(BasicCycle::Saw)}, kSr));
  ShapeRegion r3(1, kSr);
  r3.block(plain, x.data(), 256, y.data());
  CHECK(*std::max_element(y.begin(), y.begin() + 256) == 0.0f);
}

TEST_CASE("wavetable_shape (BR.wt): a small input round a low point shapes the curve there; the tap is the display's u") {
  // The bug report: a small signal biased onto a sine curve's trough. The output must be the curve over the swept
  // span (here −cos: a ripple at twice the input frequency, not DC), and the voice tap — the face's dots — must sit at
  // the u the kernel read, through the one mapping both use (shapeTablePosition).
  const TablePtr t = build({ftfix::basic(BasicCycle::Sine)}, kSr, {}, true);
  FrameTableSlot slot(t);
  slot.tap()->addReader();
  ShapeRegion r(1, kSr);
  constexpr uint32_t F = 4096;
  constexpr double kBias = 0.5, kAmp = 0.15;  // u = 0.75 ± 0.075: the trough of sin(2πu)
  std::vector<float> x(F), y(F);
  for (uint32_t i = 0; i < F; ++i) x[i] = static_cast<float>(kBias + kAmp * std::sin(kTwoPi * 100.0 * i / kSr));
  r.block(slot, x.data(), F, y.data());
  double worst = 0, worstU = 0, lo = 1e9, hi = -1e9, wantLo = 1e9, wantHi = -1e9;
  for (uint32_t i = 64; i < F; ++i) {
    const double u = shapeTablePosition(x[i]);
    worstU = std::max(worstU, std::fabs(u - (0.5 * x[i] + 0.5)));
    const double want = shapeCurve(t->view(), 0.0f, liveLevels(t->view(), 0.0f), u);
    worst = std::max(worst, std::fabs(want - y[i]));
    lo = std::min(lo, static_cast<double>(y[i]));
    hi = std::max(hi, static_cast<double>(y[i]));
    wantLo = std::min(wantLo, want);
    wantHi = std::max(wantHi, want);
  }
  MESSAGE("trough: output " << lo << " … " << hi << ", the curve " << wantLo << " … " << wantHi << ", worst " << worst);
  CHECK(worstU < 1e-6);  // u = (x + 1)/2 inside −1 … 1
  CHECK(worst < 2e-3);
  CHECK(wantHi - wantLo > 0.1);  // the curve's span there is a ripple (1 − cos(2π·0.075) ≈ 0.11), not DC
  CHECK(hi - lo == doctest::Approx(wantHi - wantLo).epsilon(0.05));
  CHECK(lo == doctest::Approx(-1.0).epsilon(2e-3));
  // Every tapped sample is shapeTablePosition of an input sample (the face draws dots at exactly these u).
  const pq::VoiceTap& tap = *slot.tap();
  REQUIRE(tap.written(0) > 0);
  uint32_t checked = 0;
  float worstTap = 0.0f, tapLo = 1.0f, tapHi = 0.0f;
  for (uint64_t k = 0; k < tap.written(0); ++k) {
    pq::VoiceTapRecord rec;
    if (!tap.read(0, k, rec)) continue;
    for (uint32_t j = 0; j < pq::kVoiceTapSamples; ++j) {
      float best = 1.0f;
      for (uint32_t i = 0; i < F; ++i) best = std::min(best, std::fabs(rec.sample[j][0] - shapeTablePosition(x[i])));
      worstTap = std::max(worstTap, best);
      tapLo = std::min(tapLo, rec.sample[j][0]);
      tapHi = std::max(tapHi, rec.sample[j][0]);
      ++checked;
    }
  }
  CHECK(checked > 0);
  CHECK(worstTap == 0.0f);
  CHECK(tapLo >= 0.675f - 1e-6f);  // within the swept span 0.75 ± 0.075
  CHECK(tapHi <= 0.825f + 1e-6f);
  slot.tap()->removeReader();
}

namespace {

// WS.1: a saw-like drawn curve that is not exactly piecewise polynomial (a saw plus a small sine), so Shape mode reads
// it from the table: what the table path's level rule is measured on.
ftfix::Cycle sawLike() {
  ftfix::Cycle c = ftfix::basic(BasicCycle::Saw);
  for (size_t i = 0; i < c.size(); ++i) c[i] = static_cast<float>(0.95 * c[i] + 0.05 * std::sin(kTwoPi * 3.0 * i / c.size()));
  return c;
}

ftfix::Cycle perturbed(BasicCycle b) {
  ftfix::Cycle c = ftfix::basic(b);
  for (size_t i = 0; i < c.size(); ++i) c[i] += static_cast<float>(1e-5 * std::sin(kTwoPi * i / c.size()));
  return c;
}

void shapeSuite(double sr, uint32_t N, const std::vector<uint32_t>& ks,
                const std::vector<std::pair<double, uint32_t>>& drive,
                const std::vector<std::tuple<std::string, double, uint32_t, double>>& bounds) {
  pq::test::AliasMeter meter(N);
  const std::vector<std::pair<std::string, std::vector<ftfix::Cycle>>> curves = {
      {"saw", {ftfix::basic(BasicCycle::Saw)}},
      {"square", {ftfix::basic(BasicCycle::Square)}},
      {"drawn", {ftfix::drawnFixture(1)[0]}},
      {"sawlike", {sawLike()}},
      // The saw through the table (a 1e-5 ripple: not the basic cycle any more), for the comparison with the exact.
      {"saw (table)", {perturbed(BasicCycle::Saw)}},
  };
  for (const auto& [name, cyc] : curves) {
    const TablePtr t = build(cyc, sr, {}, true);
    FrameTableSlot slot(t);
    for (const auto& [amp, os] : drive) {
      double worst = -400, at = 0;
      for (const uint32_t k0 : ks) {
        ShapeRegion r(os, sr);
        const std::vector<float> y = renderShape(r, slot, amp, k0, N);
        const pq::test::AliasReport rep = meter.measure(y, k0, sr, [](uint32_t) { return -1.0; });
        if (rep.worstAliasDb > worst) {
          worst = rep.worstAliasDb;
          at = k0 * sr / N;
        }
      }
      MESSAGE("shape " << sr << " Hz: " << name << " amplitude " << amp << " os " << os << ": worst alias " << worst
                       << " dBFS (input " << at << " Hz)");
      for (const auto& [bn, ba, bo, bound] : bounds)
        if (bn == name && ba == amp && bo == os) {
          CAPTURE(name);
          CAPTURE(amp);
          CHECK(worst <= bound);
        }
    }
  }
}

// WS.1: how faithfully Shape mode plays a curve: a 0.9 sine at ≈ 1 kHz (48 kHz, os 2) through the curve, each output
// harmonic against the ideal g(x(t))'s (double, bin-exact), and the loudest non-harmonic bin. The table path's old
// speed-chosen level truncated the curve's Fourier series (stairs: wrong harmonics); exact curves and level 0 keep it.
struct Fidelity {
  double harmonicDb = 0, quietError = 0, aliasDb = -400;
};
Fidelity shapeFidelity(const ftfix::Cycle& cycle, const std::function<double(double)>& g, double amp, uint32_t k0,
                       uint32_t os = 2, double sr = kSr) {
  constexpr uint32_t N = 1u << 15;
  const TablePtr t = build({cycle}, sr, {}, true);
  FrameTableSlot slot(t);
  ShapeRegion r(os, sr);
  const std::vector<float> y = renderShape(r, slot, amp, k0, N);
  std::vector<double> re(N), im(N, 0.0);
  for (uint32_t n = 0; n < N; ++n) re[n] = g(amp * std::sin(kTwoPi * static_cast<double>((uint64_t{n} * k0) % N) / N));
  pq::dsp::fftInPlace(re, im, false);
  pq::test::AliasMeter meter(N);
  // The ADAA's droop (the mean over one region sample, a box of width 1/(os·sr)) is part of the method, not an error.
  const auto want = [&](uint32_t h) {
    const double a = 2.0 * std::hypot(re[h * k0], im[h * k0]) / N;
    const double x = std::numbers::pi * h * k0 / static_cast<double>(N) / os;
    return a * (x == 0.0 ? 1.0 : std::sin(x) / x);
  };
  const pq::test::AliasReport rep = meter.measure(y, k0, sr, want);
  return {rep.worstHarmonicDb, rep.worstQuietError, rep.worstAliasDb};
}

}  // namespace

TEST_CASE("wavetable_shape (WS.1): curve fidelity, a 0.9 sine at 1 kHz through saw-like curves") {
  constexpr uint32_t k0 = 683;  // 1000.5 Hz at 48 kHz, N = 2^15
  const auto saw = [](double x) { return x; };
  const auto sawLikeG = [](double x) { return 0.95 * x + 0.05 * std::sin(kTwoPi * 3.0 * (x + 1.0) * 0.5); };
  const Fidelity a = shapeFidelity(ftfix::basic(BasicCycle::Saw), saw, 0.9, k0);
  const Fidelity b = shapeFidelity(sawLike(), sawLikeG, 0.9, k0);
  MESSAGE("saw: harmonic error " << a.harmonicDb << " dB, quiet error " << 20 * std::log10(a.quietError + 1e-30)
                                 << " dBFS, alias " << a.aliasDb << " dBFS");
  MESSAGE("sawlike: harmonic error " << b.harmonicDb << " dB, quiet error " << 20 * std::log10(b.quietError + 1e-30)
                                     << " dBFS, alias " << b.aliasDb << " dBFS");
  // The exact saw: every harmonic as the ideal (the identity: none but the fundamental), nothing else.
  CHECK(a.harmonicDb < 0.01);
  CHECK(a.quietError < 1e-6);
  CHECK(a.aliasDb < -140.0);
  // The saw-like curve stays on the table with the held-speed level (QUESTIONS WS.1-a): its stairs are measured here
  // (8.5 dB on the 1 kHz case at the time of WS.1) so a change of the level rule shows.
  CHECK(b.aliasDb < -87.0);
}

TEST_CASE("wavetable_shape: the alias suite (48 kHz, sine inputs 100 Hz - 5 kHz)") {
  shapeSuite(kSr, 1u << 15, {69u, 273u, 1093u, 3415u}, {{1.0, 2}, {4.0, 4}},
             {{"saw", 1.0, 2, -140}, {"square", 1.0, 2, -88}, {"drawn", 1.0, 2, -92},
              {"saw", 4.0, 4, -72}, {"square", 4.0, 4, -59}, {"drawn", 4.0, 4, -82}});
}

TEST_CASE("wavetable_shape: the alias suite, 44.1 / 96 kHz, amplitudes 0.5 / 1 / 4, os 2 / 4 / 8" *
          doctest::test_suite("slow")) {
  for (const double sr : {44100.0, 96000.0}) {
    constexpr uint32_t N = 1u << 15;
    std::vector<uint32_t> ks;
    for (const double f : {100.0, 400.0, 1600.0, 5000.0})
      ks.push_back(static_cast<uint32_t>(std::lround(f * N / sr)) | 1u);
    shapeSuite(sr, N, ks, {{0.5, 2}, {1.0, 2}, {4.0, 4}, {4.0, 8}}, {});
  }
}

TEST_CASE("wavetable_live: a control that turns param-rate after an audio-rate block continues from its last value") {
  // AU.fold: the compiler's param ramp (TX.smooth) feeds a moving param per sample (an audio-rate block), then the param
  // itself once it rests. The kernel ramps a param-rate control from the previous block's value: that must be the
  // ramp's last value, not the one before the ramp (the click at the end of every knob move / lane step on a live
  // fold, warp or sync: the control jumped back and re-ramped over one block). So a param-rate block after a ramp
  // renders bit for bit as the same block given the value per sample.
  const TablePtr t = build({ftfix::basic(BasicCycle::Saw), ftfix::basic(BasicCycle::Square)}, kSr);
  FrameTableSlot slot(t);
  constexpr uint32_t F = 64;
  std::vector<float> phase(2 * F), pos(8, 0.3f);
  for (uint32_t i = 0; i < 2 * F; ++i) phase[i] = static_cast<float>(std::fmod(0.0071 * i, 1.0));
  alignas(32) float modeV[8], corrV[8];
  for (const WarpMode mode : {WarpMode::Bend, WarpMode::PulseWidth}) {
    std::fill(modeV, modeV + 8, static_cast<float>(mode));
    std::fill(corrV, corrV + 8, 1.0f);
    // Block 1: warp, fold, sync ramp per sample to (0.3, 0.6, 0.25); block 2: those values, as params or per sample.
    const float end[3] = {0.3f, 0.6f, 0.25f};
    std::vector<float> ramp[3], hold[3];
    alignas(32) float spl[3][8];
    for (int c = 0; c < 3; ++c) {
      ramp[c].resize(F);
      hold[c].assign(F, end[c]);
      for (uint32_t i = 0; i < F; ++i) ramp[c][i] = end[c] * static_cast<float>(i + 1) / F;
      std::fill(spl[c], spl[c] + 8, end[c]);
    }
    auto render = [&](bool paramRate) {
      State st(Atom::WavetableLive, 1, kSr);
      std::vector<float> out(2 * F);
      for (int blk = 0; blk < 2; ++blk) {
        const bool p = blk == 1 && paramRate;
        const uint32_t mask = (1u << 1) | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 8) | (1u << 9) |  // (pd … corr)
                              (p ? (1u << 2) | (1u << 3) | (1u << 4) : 0u);
        alignas(32) static const float zero8[8] = {};
        const float* ins[10] = {phase.data() + blk * F, pos.data(),
                                p ? spl[0] : (blk == 0 ? ramp[0] : hold[0]).data(),
                                p ? spl[1] : (blk == 0 ? ramp[1] : hold[1]).data(),
                                p ? spl[2] : (blk == 0 ? ramp[2] : hold[2]).data(), zero8, zero8, zero8, modeV, corrV};
        float* outs[1] = {out.data() + blk * F};
        KernelArgs a{ins, outs, st.mem.data(), &slot, F, 10, 1, mask};
        const KernelFn fn = findKernel(Atom::WavetableLive, 1, mask);
        REQUIRE(fn != nullptr);
        fn(a);
      }
      return out;
    };
    const std::vector<float> asParams = render(true), perSample = render(false);
    CAPTURE(static_cast<int>(mode));
    CHECK(std::memcmp(asParams.data(), perSample.data(), asParams.size() * sizeof(float)) == 0);
  }
}

// ---- WS.1: exact curves -------------------------------------------------------------------------------------------

namespace {

// The extended curve's antiderivative in double: g(0⁺)·u below 0, ∫_0^u g on [0, 1], ∫_0^1 g + g(1⁻)·(u − 1) above.
double exactG(const ExactCycle& e, double u) {
  auto inner = [&](double v) {
    double s = 0;
    for (uint32_t k = 0; k < e.pieces; ++k) {
      const double a = e.start[k], b = std::min(e.start[k + 1], v);
      if (b <= a) break;
      const double w = b - a;
      const auto& c = e.c[k];
      s += w * (c[0] + w * (c[1] / 2 + w * (c[2] / 3 + w * c[3] / 4)));
    }
    if (e.sineAmp != 0)
      s -= e.sineAmp / kTwoPi * (std::cos(kTwoPi * (v + e.sineTheta)) - std::cos(kTwoPi * e.sineTheta));
    return s;
  };
  const double sn = e.sineAmp * std::sin(kTwoPi * e.sineTheta);
  if (u < 0) return (e.c[0][0] + sn) * u;
  if (u <= 1) return inner(u);
  const uint32_t l = e.pieces - 1;
  const double x = 1.0 - e.start[l];
  const double g1 = e.c[l][0] + x * (e.c[l][1] + x * (e.c[l][2] + x * e.c[l][3])) + sn;
  return inner(1.0) + g1 * (u - 1.0);
}
// The ADAA output the kernel computes, in double: the extended curve's mean over [u0, u1] (its value when equal).
double exactRef(const ExactCycle& e, double u0, double u1) {
  if (u0 == u1) {
    if (u0 <= 0) return exactG(e, -1.0) / -1.0;
    if (u0 >= 1) return exactG(e, 2.0) - exactG(e, 1.0);
    return exactCycleValue(e, u0);
  }
  return (exactG(e, u1) - exactG(e, u0)) / (u1 - u0);
}

ftfix::Cycle cycleOfExact(const ExactCycle& e) {
  ftfix::Cycle c(kKeyframeCycle);
  for (uint32_t i = 0; i < kKeyframeCycle; ++i) c[i] = static_cast<float>(exactCycleValue(e, static_cast<double>(i) / kKeyframeCycle));
  return c;
}

TablePtr buildSpec(const FrameTableSpec& spec) {
  FrameTableBuilder b;
  auto t = b.build(spec);
  REQUIRE_MESSAGE(t.ok(), (t.ok() ? "" : t.error().message));
  return std::make_shared<const FrameTable>(std::move(t.value()));
}

// The kernel at the base rate (no region), `lanes` lanes, x[n·lanes + l], a per-lane Spl position.
std::vector<float> runShape(const FrameTableSlot& slot, uint32_t lanes, const std::vector<float>& x, const float* pos) {
  alignas(32) static const float kZeros[8] = {};
  if (pos == nullptr) pos = kZeros;
  State st(Atom::WavetableShape, lanes, kSr);
  const auto frames = static_cast<uint32_t>(x.size() / lanes);
  std::vector<float> y(x.size());
  for (uint32_t f0 = 0; f0 < frames; f0 += 64) {
    const uint32_t m = std::min(64u, frames - f0);
    const float* ins[2] = {x.data() + static_cast<size_t>(f0) * lanes, pos};
    float* outs[1] = {y.data() + static_cast<size_t>(f0) * lanes};
    KernelArgs a{ins, outs, st.mem.data(), &slot, m, 2, 1, 2u};
    findKernel(Atom::WavetableShape, lanes, 2u)(a);
  }
  return y;
}

// An input that exercises everything: slow and fast sines, through the clamp, steps, constants, tiny moves.
std::vector<float> wildInput(uint32_t n, uint32_t seed) {
  std::vector<float> x(n);
  uint64_t z = seed * 0x9E3779B97F4A7C15ull + 1;
  double hold = 0;
  for (uint32_t i = 0; i < n; ++i) {
    z = z * 6364136223846793005ull + 1442695040888963407ull;
    const double r = static_cast<double>(z >> 11) / 9007199254740992.0;
    const uint32_t part = (i / 512 + seed) % 5;
    double v = 0;
    switch (part) {
      case 0: v = 0.9 * std::sin(kTwoPi * 0.003 * i); break;               // slow
      case 1: v = 1.4 * std::sin(kTwoPi * 0.07 * i + 0.3); break;          // fast, through the clamp
      case 2: v = 2.0 * r - 1.0; break;                                    // jumps
      case 3: if (i % 37 == 0) hold = 2.6 * r - 1.3; v = hold; break;      // steps and constants
      default: v = 0.5 + 1e-5 * std::sin(0.1 * i); break;                  // tiny moves
    }
    x[i] = static_cast<float>(v);
  }
  return x;
}

// Worst |kernel − double reference| over a run (the reference from the float u the kernel forms).
double worstVsRef(const ExactCycle& e, const std::vector<float>& x, const std::vector<float>& y) {
  double worst = 0;
  for (size_t i = 0; i < x.size(); ++i) {
    const double u1 = std::fma(x[i], 0.5f, 0.5f), u0 = i > 0 ? std::fma(x[i - 1], 0.5f, 0.5f) : u1;
    worst = std::max(worst, std::fabs(exactRef(e, u0, u1) - y[i]));
  }
  return worst;
}

}  // namespace

TEST_CASE("wavetable_shape (WS.1): the saw is the clamped identity; its ADAA is the input delayed half a sample") {
  const TablePtr t = build({ftfix::basic(BasicCycle::Saw)}, kSr, {}, true);
  REQUIRE(t->view().exact != nullptr);
  CHECK(t->view().exactBreaks == 0u);
  FrameTableSlot slot(t);
  // Still inputs: the curve itself, the clamp beyond ±1.
  for (const float v : {-3.0f, -1.0f, -0.731f, 0.0f, 0.37f, 0.999f, 1.0f, 2.5f}) {
    const std::vector<float> y = runShape(slot, 1, std::vector<float>(16, v), nullptr);
    CAPTURE(v);
    CHECK(std::fabs(y[15] - std::clamp(v, -1.0f, 1.0f)) <= 1e-6f);
  }
  // A slow sine: y[n] = (x[n − 1] + x[n]) / 2.
  std::vector<float> x(4096);
  for (uint32_t i = 0; i < x.size(); ++i) x[i] = static_cast<float>(0.8 * std::sin(kTwoPi * 100.0 * i / kSr));
  const std::vector<float> y = runShape(slot, 1, x, nullptr);
  double worst = 0;
  for (uint32_t i = 1; i < x.size(); ++i) worst = std::max(worst, std::fabs(0.5 * (x[i - 1] + x[i]) - y[i]));
  MESSAGE("saw: ADAA vs the half-sample mean " << worst);
  CHECK(worst < 1e-6);
  // A full-scale 1 kHz sine through the region (×2): no harmonic and nothing else above −120 dBFS.
  constexpr uint32_t N = 1u << 15, k0 = 683;
  ShapeRegion r(2, kSr);
  const std::vector<float> out = renderShape(r, slot, 1.0, k0, N);
  pq::test::AliasMeter meter(N);
  const pq::test::AliasReport rep = meter.measure(out, k0, kSr, [](uint32_t h) { return h >= 2 ? 0.0 : -1.0; });
  MESSAGE("saw, full-scale 1 kHz: harmonics ≥ 2 at most " << 20 * std::log10(rep.worstQuietError + 1e-30)
                                                         << " dBFS, non-harmonic " << rep.worstAliasDb << " dBFS");
  CHECK(rep.harmonicsChecked > 10u);
  CHECK(rep.worstQuietError < 1e-6);
  CHECK(rep.worstAliasDb < -120.0);
}

namespace {

// A smooth (C1) piecewise cubic: the Hermite spline through (u, value, slope) knots; four pieces.
ExactCycle splineCurve() {
  const double u[5] = {0.0, 0.2, 0.45, 0.8, 1.0}, v[5] = {-0.4, 0.9, -0.2, 0.35, 0.1}, m[5] = {1.5, -2.0, 0.5, 3.0, -1.0};
  ExactCycle e;
  e.pieces = 4;
  for (uint32_t k = 0; k < 4; ++k) {
    const double h = u[k + 1] - u[k], d = (v[k + 1] - v[k]) / h;
    e.start[k] = u[k];
    e.c[k] = {v[k], m[k], (3.0 * d - 2.0 * m[k] - m[k + 1]) / h, (m[k] + m[k + 1] - 2.0 * d) / (h * h)};
  }
  e.start[4] = 1.0;
  return e;
}

}  // namespace

TEST_CASE("wavetable_shape (WS.1): smooth exact curves against a double reference; jumps and kinks stay on the table") {
  // Node curves (as the Wavetable's node tool makes them: value = −1 + 2y): straight segments and integer powers
  // have a polynomial form; other shapes have none.
  Curve c;
  c.min = -1.0;
  c.max = 1.0;
  c.preset = CurvePreset::Custom;
  c.segments = 4;
  c.points[0] = {0.0, 0.5};
  c.points[1] = {0.2, 1.0};
  c.points[2] = {0.45, 0.1};
  c.points[3] = {0.8, 0.3};
  c.points[4] = {1.0, 0.5};
  c.shapes[0] = {CurveShape::Linear, 0.0};
  c.shapes[1] = {CurveShape::Power, 1.0};             // q = 2
  c.shapes[2] = {CurveShape::Power, std::log2(3.0)};  // q = 3
  c.shapes[3] = {CurveShape::Power, 0.0};             // straight
  const std::optional<ExactCycle> nodes = curveExact(c);
  REQUIRE(nodes.has_value());
  CHECK(nodes->pieces == 4u);
  for (uint32_t i = 0; i < kKeyframeCycle; i += 97) {
    const double u = static_cast<double>(i) / kKeyframeCycle;
    CHECK(exactCycleValue(*nodes, u) == doctest::Approx(evalCurveUnits(c, u)).epsilon(1e-12));
  }
  for (const CurveSegment sg : {CurveSegment{CurveShape::Power, 0.5}, CurveSegment{CurveShape::SCurve, 3.0},
                                CurveSegment{CurveShape::Exp, 2.0}, CurveSegment{CurveShape::Log, -2.0}}) {
    Curve d = c;
    d.shapes[1] = sg;
    CHECK_FALSE(curveExact(d).has_value());
  }
  auto tableFor = [](const ftfix::Cycle& cycle, const ExactCycle* given) {
    const Keyframe key{0.0f, cycle, given};
    FrameTableSpec spec;
    spec.keyframes = {&key, 1};
    spec.denseFrames = 1;
    spec.sampleRate = kSr;
    spec.antiderivative = true;
    return buildSpec(spec);
  };
  // Smooth curves: the sine (found by the builder) and a C1 spline (given), against the double reference.
  const ExactCycle spline = splineCurve();
  for (const auto& [name, e, cycle, given] :
       {std::tuple{"sine", *basicCycleExact(BasicCycle::Sine), ftfix::basic(BasicCycle::Sine), false},
        std::tuple{"spline", spline, cycleOfExact(spline), true}}) {
    const std::string label = name;
    CAPTURE(label);
    const TablePtr t = tableFor(cycle, given ? &e : nullptr);
    REQUIRE(t->view().exact != nullptr);
    FrameTableSlot slot(t);
    double worst = 0;
    for (uint32_t seed = 0; seed < 5; ++seed) {
      const std::vector<float> x = wildInput(4096, seed);
      worst = std::max(worst, worstVsRef(e, x, runShape(slot, 1, x, nullptr)));
    }
    MESSAGE(label << ": kernel vs the double reference " << worst);
    CHECK(worst < 1e-6);
  }
  // Interior jumps and kinks (square, pulse, triangle, the node polygon) read through the table: exactly, through
  // first-order ADAA at ×2, they alias far more than the band-limited curve (the alias suite above).
  for (const BasicCycle b : {BasicCycle::Square, BasicCycle::Pulse25, BasicCycle::Triangle})
    CHECK(tableFor(ftfix::basic(b), nullptr)->view().exact == nullptr);
  CHECK(tableFor(cycleOfExact(*nodes), &*nodes)->view().exact == nullptr);
  // A given form that does not reproduce the cycle is refused; a smooth cycle without one is not found.
  const ExactCycle saw = *basicCycleExact(BasicCycle::Saw);
  CHECK(tableFor(cycleOfExact(spline), &saw)->view().exact == nullptr);
  CHECK(tableFor(cycleOfExact(spline), nullptr)->view().exact == nullptr);
}

TEST_CASE("wavetable_shape (WS.1): crossfade morphs stay exact (8 lanes == 1 lane); spectral morph, bake, noise fall back") {
  const ExactCycle es = *basicCycleExact(BasicCycle::Saw), ep = splineCurve(), en = *basicCycleExact(BasicCycle::Sine);
  const ftfix::Cycle saw = ftfix::basic(BasicCycle::Saw), sp = cycleOfExact(ep), sine = ftfix::basic(BasicCycle::Sine);
  ftfix::SpecHolder h({saw, sp, sine}, kSr, 64, GapMode::Crossfade);
  h.keys[1].exact = &ep;
  h.spec.antiderivative = true;
  const TablePtr t = buildSpec(h.spec);
  REQUIRE(t->view().exact != nullptr);
  CHECK(t->view().exactBreaks == 3u);
  CHECK(t->view().exactSine == 1u);
  FrameTableSlot slot(t);
  // Per lane a position (between dense frames, on one, on a keyframe, the ends); the reference blends the keyframes
  // as the dense frames do (frame d at d/63 blends its gap's two keyframes at 0, ½, 1) and the frames as the kernel
  // does (the pair and weight from the position: framePosition, its 2^−20 snap).
  alignas(32) const float pos[8] = {0.0f, 0.1234f, 0.25f, 0.5f, 0.61803f, 0.75f, 0.9876f, 1.0f};
  constexpr uint32_t F = 4096;
  std::vector<float> x8(F * 8);
  for (uint32_t l = 0; l < 8; ++l) {
    const std::vector<float> x = wildInput(F, l + 3);
    for (uint32_t i = 0; i < F; ++i) x8[i * 8 + l] = x[i];
  }
  const std::vector<float> y8 = runShape(slot, 8, x8, pos);
  auto frameWeights = [](uint32_t d, double (&wk)[3]) {
    const double u = d / 63.0;
    const double s = u <= 0.5 ? 2.0 * u : 2.0 * u - 1.0;
    wk[0] = u <= 0.5 ? 1 - s : 0;
    wk[1] = u <= 0.5 ? s : 1 - s;
    wk[2] = u <= 0.5 ? 0 : s;
  };
  double worst = 0;
  bool same = true;
  for (uint32_t l = 0; l < 8; ++l) {
    std::vector<float> x(F);
    for (uint32_t i = 0; i < F; ++i) x[i] = x8[i * 8 + l];
    const std::vector<float> y1 = runShape(slot, 1, x, &pos[l]);
    for (uint32_t i = 0; i < F; ++i) same = same && y1[i] == y8[i * 8 + l];
    const double fp = static_cast<double>(pos[l]) * 63.0;
    double kf = std::floor(fp), fw = fp - kf;
    if (fw >= 1.0 - 0x1p-20) kf += 1.0, fw = 0.0;
    if (fw <= 0x1p-20) fw = 0.0;
    double wa[3], wb[3] = {0, 0, 0}, kw[3];
    frameWeights(static_cast<uint32_t>(kf), wa);
    if (fw > 0) frameWeights(static_cast<uint32_t>(kf) + 1, wb);
    for (int q = 0; q < 3; ++q) kw[q] = (1 - fw) * wa[q] + fw * wb[q];
    double w = 0;
    for (uint32_t i = 0; i < F; ++i) {
      const double u1 = std::fma(x[i], 0.5f, 0.5f), u0 = i > 0 ? std::fma(x[i - 1], 0.5f, 0.5f) : u1;
      const double want = kw[0] * exactRef(es, u0, u1) + kw[1] * exactRef(ep, u0, u1) + kw[2] * exactRef(en, u0, u1);
      w = std::max(w, std::fabs(want - y1[i]));
    }
    CAPTURE(pos[l]);
    CHECK(w < 2e-6);
    worst = std::max(worst, w);
  }
  MESSAGE("crossfade morph: kernel vs the blended double reference " << worst);
  CHECK(same);
  // A spectral morph between different shapes is not piecewise polynomial: the table path; between equal shapes it
  // is that shape.
  ftfix::SpecHolder spm({saw, sine}, kSr, 64, GapMode::Spectral);
  spm.spec.antiderivative = true;
  CHECK(buildSpec(spm.spec)->view().exact == nullptr);
  ftfix::SpecHolder eqs({saw, saw}, kSr, 64, GapMode::Spectral);
  eqs.spec.antiderivative = true;
  CHECK(buildSpec(eqs.spec)->view().exact != nullptr);
  // A crossfade into a curve with a jump: the table path.
  ftfix::SpecHolder sq({saw, ftfix::basic(BasicCycle::Square)}, kSr, 64, GapMode::Crossfade);
  sq.spec.antiderivative = true;
  CHECK(buildSpec(sq.spec)->view().exact == nullptr);
  // A baked warp: the table path; Noise: the table path; a Phase-mode table (no antiderivative): none.
  ftfix::SpecHolder wb({saw}, kSr, 1);
  wb.spec.antiderivative = true;
  wb.spec.bake.warp = 0.3f;
  CHECK(buildSpec(wb.spec)->view().exact == nullptr);
  CHECK(build({ftfix::basic(BasicCycle::Noise)}, kSr, {}, true)->view().exact == nullptr);
  CHECK(build({saw}, kSr)->view().exact == nullptr);
  // removeDc subtracts the exact mean; normalise scales by the samples' peak.
  ftfix::Cycle shifted = saw;
  for (float& v : shifted) v = 0.5f * v + 0.3f;
  ExactCycle shiftedExact = es;
  shiftedExact.c[0] = {-0.2, 1.0, 0.0, 0.0};  // 0.5·(2u − 1) + 0.3
  ftfix::SpecHolder dc({shifted}, kSr, 1);
  dc.keys[0].exact = &shiftedExact;
  dc.spec.antiderivative = true;
  dc.spec.removeDc = true;
  {
    FrameTableSlot s(buildSpec(dc.spec));
    REQUIRE(s.acquire()->view.exact != nullptr);
    CHECK(runShape(s, 1, std::vector<float>(8, 0.4f), nullptr)[7] == doctest::Approx(0.2f).epsilon(1e-6));
  }
  ftfix::Cycle half = saw;
  for (float& v : half) v *= 0.5f;
  ExactCycle halfSaw = es;
  halfSaw.c[0] = {-0.5, 1.0, 0.0, 0.0};
  ftfix::SpecHolder nm({half}, kSr, 1);
  nm.keys[0].exact = &halfSaw;
  nm.spec.antiderivative = true;
  nm.spec.normalise = true;
  {
    FrameTableSlot s(buildSpec(nm.spec));
    REQUIRE(s.acquire()->view.exact != nullptr);
    CHECK(runShape(s, 1, std::vector<float>(8, 0.4f), nullptr)[7] == doctest::Approx(0.4f).epsilon(1e-6));
  }
}

TEST_CASE("wavetable_shape (WS.1): a sine table (any phase, DC, spectral morph between sines) is exact") {
  // Two sines of different phase and level morphed spectrally: every dense frame a sine (step 6), so exact.
  ftfix::Cycle a(kKeyframeCycle), b(kKeyframeCycle);
  for (uint32_t i = 0; i < kKeyframeCycle; ++i) {
    const double u = static_cast<double>(i) / kKeyframeCycle;
    a[i] = static_cast<float>(0.2 + 0.7 * std::sin(kTwoPi * (u + 0.1)));
    b[i] = static_cast<float>(-0.1 + 0.9 * std::sin(kTwoPi * (u - 0.3)));
  }
  ftfix::SpecHolder h({a, b}, kSr, 16);
  h.spec.antiderivative = true;
  const TablePtr t = buildSpec(h.spec);
  REQUIRE(t->view().sine != nullptr);
  REQUIRE(t->view().exact != nullptr);
  CHECK(t->view().exactSine == 1u);
  FrameTableSlot slot(t);
  for (const uint32_t frame : {0u, 7u, 15u}) {
    const float p = static_cast<float>(frame) / 15.0f;
    const float* sc = t->view().sine + 4 * frame;
    ExactCycle e;
    e.pieces = 1;
    e.start[1] = 1.0;
    e.c[0][0] = sc[0];
    e.sineAmp = sc[1];
    e.sineTheta = sc[2];
    double worst = 0;
    for (uint32_t seed = 0; seed < 3; ++seed) {
      const std::vector<float> x = wildInput(4096, seed);
      worst = std::max(worst, worstVsRef(e, x, runShape(slot, 1, x, &p)));
    }
    CAPTURE(frame);
    MESSAGE("sine frame " << frame << ": kernel vs the double reference " << worst);
    CHECK(worst < 2e-6);
  }
}
