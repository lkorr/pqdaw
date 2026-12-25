// T1.x-silence (SPEC §7.7): every atom's silence declaration (dsp::silenceInfo / silenceTail) is true of its kernel.
// The scheduler's sleep plan skips whole regions on these declarations, so a wrong one is wrong audio after a wake:
//   Any / All / Clip / MulAdd   the kernel's outputs are ±0 when the named inputs are ±0 (every lane count, every
//                               Blk/Spl combination, random finite coefficients);
//   Memory                      after silenceTail() frames of silent input, from any history, the outputs are ±0
//                               and the history it keeps is too (the split read halves: from the write's history);
//                               a decaying state (svf, EQ.1b: dsp::hasDecayState) instead decays under silence until
//                               decayStateSmall(ε), and once flushed the outputs are ±0 (AQ.23: the rate converters of
//                               an oversample region, at 8x here and at every factor in their own case);
//   Smoother                    with silent signal inputs the output is ±0 whatever the residual; a settled state
//                               (residual exactly 0) stays bit for bit unchanged while target and time do.
#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <random>
#include <string>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/dsp/atoms.h"

using pq::dsp::Atom;
using pq::dsp::SilenceRule;

namespace {

bool silent(float v) noexcept { return (std::bit_cast<uint32_t>(v) & 0x7FFFFFFFu) == 0; }

struct Kernel {
  Atom atom;
  uint32_t lanes;
  uint32_t spl;    // Spl mask
  uint32_t numIn, numOut;
};

// A coefficient for input i (not named by the rule): finite, non-zero, of either sign (div's denominator too).
float coefficient(Atom atom, uint32_t i, const pq::dsp::KernelInfo& info, std::mt19937& rng) {
  std::uniform_real_distribution<float> mag(0.1f, 2.0f);
  std::bernoulli_distribution coin(0.5);
  if ((info.boolIn >> i) & 1u) return pq::dsp::boolMask(coin(rng));
  switch (atom) {
    case Atom::Clip: return i == 1 ? -mag(rng) : mag(rng);  // lo ≤ 0 ≤ hi
    case Atom::Mux:
    case Atom::Demux: return static_cast<float>(std::uniform_int_distribution<int>(0, 3)(rng));  // the index
    case Atom::DelayLinear:
    case Atom::DelayCubic:
    case Atom::DelayAllpass:
    case Atom::DelayReadLinear:
    case Atom::DelayReadCubic:
    case Atom::DelayReadAllpass:
    case Atom::DelayWhole:
    case Atom::DelayReadWhole:
    case Atom::DelayFade:
    case Atom::DelayReadFade: return std::uniform_real_distribution<float>(1.0f, 40.0f)(rng);  // delay time (fade frames)
    case Atom::Svf:  // cutoff, q, gain, mode, stages, prewarp: a filter that decays in well under a second
      switch (i) {
        case 1: return std::uniform_real_distribution<float>(200.0f, 5000.0f)(rng);
        case 2: return std::uniform_real_distribution<float>(0.5f, 4.0f)(rng);
        case 3: return std::uniform_real_distribution<float>(0.25f, 4.0f)(rng);
        case 4: return static_cast<float>(std::uniform_int_distribution<int>(0, 7)(rng));
        case 5: return static_cast<float>(std::uniform_int_distribution<int>(1, 20)(rng));  // 17+: the double states
        default: return coin(rng) ? 1.0f : 0.0f;
      }
    case Atom::SideBand:  // SI.7: lo, hi: filters that decay in well under a second
      if (i == 2) return std::uniform_real_distribution<float>(60.0f, 1000.0f)(rng);
      if (i == 3) return std::uniform_real_distribution<float>(500.0f, 15000.0f)(rng);
      break;
    case Atom::BandDynamics:  // VS.11: likewise (cutoff, q, gain, threshold dB, ratio, attack and release in samples, mode)
      switch (i) {
        case 2: return std::uniform_real_distribution<float>(200.0f, 5000.0f)(rng);
        case 3: return std::uniform_real_distribution<float>(0.5f, 4.0f)(rng);
        case 4: return std::uniform_real_distribution<float>(0.25f, 4.0f)(rng);
        case 5: return std::uniform_real_distribution<float>(-60.0f, 0.0f)(rng);
        case 6: return std::uniform_real_distribution<float>(1.0f, 20.0f)(rng);
        case 7:
        case 8: return std::uniform_real_distribution<float>(0.0f, 200.0f)(rng);
        default: return static_cast<float>(std::uniform_int_distribution<int>(4, 6)(rng));
      }
    case Atom::LevelGain:  // MC.1: input, above dB, slope, below dB, slope, attack and release in samples, amount, knee, detector
      switch (i) {
        case 3:
        case 5: return std::uniform_real_distribution<float>(-60.0f, 0.0f)(rng);
        case 4:
        case 6: return std::uniform_real_distribution<float>(-2.0f, 2.0f)(rng);
        case 7:
        case 8: return std::uniform_real_distribution<float>(0.0f, 500.0f)(rng);
        case 10: return std::uniform_real_distribution<float>(0.0f, 24.0f)(rng);
        case 11: return coin(rng) ? 1.0f : 0.0f;
        default: return mag(rng);
      }
    case Atom::OversampleUp:
    case Atom::OversampleDown:
    case Atom::OversampleHold:
    case Atom::OversampleAny: return 8.0f;  // the factor: a constant of the call's region
    case Atom::Follow:  // DY.1: attack / release in samples (0: instant)
      if (i >= 1) return std::uniform_real_distribution<float>(0.0f, 200.0f)(rng);
      break;
    case Atom::Gain:
    case Atom::GainAdd:
      if (i == (atom == Atom::Gain ? 2u : 3u)) return std::uniform_real_distribution<float>(0.0f, 200.0f)(rng);  // time
      if (i == (atom == Atom::Gain ? 3u : 4u)) return coin(rng) ? 1.0f : 0.0f;  // start (T4.x-fix-dsp)
      break;
    default: break;
  }
  return coin(rng) ? mag(rng) : -mag(rng);
}

float silentValue(std::mt19937& rng) { return std::bernoulli_distribution(0.5)(rng) ? -0.0f : 0.0f; }

struct Run {
  std::vector<std::vector<float>> in, out;
  std::vector<const float*> inPtr;
  std::vector<float*> outPtr;
};

// Runs `frames` frames with input i's value from gen(i, f, lane).
template <class Gen>
void runKernel(const Kernel& k, void* state, uint32_t frames, Run& r, Gen&& gen) {
  const pq::dsp::KernelFn fn = pq::dsp::findKernel(k.atom, k.lanes, k.spl);
  REQUIRE(fn != nullptr);
  r.in.assign(k.numIn, {});
  r.out.assign(k.numOut, std::vector<float>(static_cast<size_t>(frames) * k.lanes + 8));
  r.inPtr.clear();
  r.outPtr.clear();
  for (uint32_t i = 0; i < k.numIn; ++i) {
    const bool spl = (k.spl >> i) & 1u;
    const uint32_t n = spl ? 1u : frames;
    std::vector<float>& v = r.in[i];
    v.assign(static_cast<size_t>(spl ? 8u : n * k.lanes) + 8, 0.0f);
    for (uint32_t f = 0; f < n; ++f)
      for (uint32_t l = 0; l < (spl ? 8u : k.lanes); ++l) v[f * (spl ? 8u : k.lanes) + l] = gen(i, f, l);
    r.inPtr.push_back(v.data());
  }
  for (auto& o : r.out) r.outPtr.push_back(o.data());
  pq::dsp::KernelArgs args{r.inPtr.data(), r.outPtr.data(), state, nullptr, frames, static_cast<uint16_t>(k.numIn),
                           static_cast<uint16_t>(k.numOut), k.spl};
  fn(args);
}

// The input counts a kernel is called with (mux: index + 3 inputs; demux: 3 outputs).
void arity(Atom a, const pq::dsp::KernelInfo& info, uint32_t& numIn, uint32_t& numOut) {
  numIn = a == Atom::Mux ? 4u : info.numIn;
  numOut = a == Atom::Demux ? 3u : info.numOut;
}

// Every Spl mask the kernel table has for this atom (variadic mux: all Blk and all Spl data inputs).
std::vector<uint32_t> splMasks(Atom a, const pq::dsp::KernelInfo& info, uint32_t numIn) {
  std::vector<uint32_t> masks;
  if (info.variadicIn) {
    masks = {0u, (1u << numIn) - 1u, 1u};
    return masks;
  }
  const uint32_t spec = info.splSpecMask;
  for (uint32_t m = 0; m < (1u << numIn); ++m) {
    if ((m & ~spec) != 0) continue;
    masks.push_back(m | info.splRequired);
  }
  (void)a;
  return masks;
}

// The inputs that must be silent for one check (Any: just one of them).
std::vector<uint32_t> silentSets(const pq::dsp::SilenceInfo& s, uint32_t numIn) {
  const uint32_t named = s.inputs & ((numIn >= 32 ? 0u : (1u << numIn)) - 1u);
  switch (s.rule) {
    case SilenceRule::Any: {
      std::vector<uint32_t> sets;
      for (uint32_t i = 0; i < numIn; ++i)
        if ((named >> i) & 1u) sets.push_back(1u << i);
      return sets;
    }
    case SilenceRule::MulAdd: return {0b101u, 0b110u};
    default: return {named};
  }
}

}  // namespace

TEST_CASE("dsp silence: every declaration holds for its kernel (T1.x-silence)") {
  uint32_t declared = 0;
  std::mt19937 rng(20261025);
  for (uint32_t a = 0; a < pq::dsp::kAtomCount; ++a) {
    const auto atom = static_cast<Atom>(a);
    const pq::dsp::KernelInfo& info = pq::dsp::kernelInfo(atom);
    const pq::dsp::SilenceInfo si = pq::dsp::silenceInfo(atom);
    const std::string name = info.name;
    INFO(name);
    if (si.rule == SilenceRule::None) continue;
    ++declared;
    // No declaration may depend on a table. CV.1: convolve's state counts its silent input and records the engine's tail
    // itself (decayStateSmall reads only the state; tests/dsp/test_convolve.cpp runs it with an engine; here, without
    // one, its output is 0).
    CHECK((info.resource == pq::dsp::Resource::None || atom == Atom::Convolve));
    uint32_t numIn = 0, numOut = 0;
    arity(atom, info, numIn, numOut);
    pq::dsp::StateInit init;
    init.maxDelayFrames = 48;
    init.windowFrames = 37;  // DY.1: window (op: one per trial below)
    for (uint32_t lanes : {1u, 8u}) {
      init.lanes = lanes;
      const size_t bytes = pq::dsp::stateBytes(atom, init);
      pq::AlignedBuffer<uint32_t> state(bytes / 4 + 8);
      for (uint32_t spl : splMasks(atom, info, numIn)) {
        const Kernel k{atom, lanes, spl, numIn, numOut};
        if (pq::dsp::findKernel(atom, lanes, spl) == nullptr) continue;
        INFO("lanes " << lanes << ", spl " << spl);
        for (int trial = 0; trial < 6; ++trial) {
          Run r;
          init.windowOp = static_cast<uint32_t>(trial % 3);
          if (si.rule == SilenceRule::Memory) {
            // Any history first (random inputs), then silence: the outputs from the tail on are ±0.
            pq::dsp::initState(atom, state.data(), init);
            const bool readHalf = si.inputs == 0;  // split read: drive the history through the fused delay / z1
            const Atom writer = !readHalf ? atom
                                : atom == Atom::Z1Read ? Atom::Z1
                                : atom == Atom::DelayReadLinear ? Atom::DelayLinear
                                : atom == Atom::DelayReadCubic ? Atom::DelayCubic
                                : atom == Atom::DelayReadFade ? Atom::DelayFade
                                : atom == Atom::DelayReadWhole ? Atom::DelayWhole
                                                               : Atom::DelayAllpass;
            const pq::dsp::KernelInfo& winfo = pq::dsp::kernelInfo(writer);
            const Kernel w{writer, lanes, winfo.splRequired, winfo.numIn, winfo.numOut};
            std::uniform_real_distribution<float> u(-1.0f, 1.0f);
            runKernel(w, state.data(), 37, r, [&](uint32_t i, uint32_t, uint32_t) {
              return i == 0 ? ((winfo.boolIn & 1u) ? pq::dsp::boolMask(u(rng) > 0.0f) : u(rng)) : coefficient(writer, i, winfo, rng);
            });
            const uint32_t tail = pq::dsp::silenceTail(atom, init);
            if (pq::dsp::hasDecayState(atom)) {
              // Decays under silence (any coefficients, held: a design per frame would make this slow) until ≤ ε, then
              // the host flushes it. DY.5: one with a tail (truepeak's FIR history) is exactly 0 after it.
              std::vector<float> fixedIn(numIn);
              for (uint32_t i = 1; i < numIn; ++i) fixedIn[i] = coefficient(atom, i, info, rng);
              // (SI.1: every input the rule names is silent — widen's two channels — the others held.)
              auto in = [&](uint32_t i, uint32_t, uint32_t) { return i == 0 || ((si.inputs >> i) & 1u) != 0 ? silentValue(rng) : fixedIn[i]; };
              if (tail > 0) {
                runKernel(k, state.data(), tail, r, in);
                CHECK(pq::dsp::decayStateSmall(atom, state.data(), 0.0f));
              }
              bool small = false;
              for (uint32_t b = 0; b < 4096 && !small; ++b) {
                runKernel(k, state.data(), 64, r, in);
                small = pq::dsp::decayStateSmall(atom, state.data(), 9.313225746154785e-10f);
              }
              REQUIRE(small);
              pq::dsp::decayStateFlush(atom, state.data());
              CHECK(pq::dsp::decayStateSmall(atom, state.data(), 0.0f));
              runKernel(k, state.data(), 29, r, in);
              for (uint32_t o = 0; o < numOut; ++o)
                for (uint32_t x = 0; x < 29 * lanes; ++x) {
                  INFO("output " << o << ", element " << x << " = " << r.out[o][x]);
                  REQUIRE(silent(r.out[o][x]));
                }
              continue;
            }
            CHECK(tail >= 1);
            runKernel(w, state.data(), tail, r, [&](uint32_t i, uint32_t, uint32_t) {
              return i == 0 ? silentValue(rng) : coefficient(writer, i, winfo, rng);
            });
            // The allpass interpolator's own one-sample recursion (DelayState::apY1, |coefficient| ≤ 1/3) decays
            // rather than ends: the sleep plan checks and flushes it like a z1 (SleepStateKind::Delay).
            if (atom == Atom::DelayAllpass || atom == Atom::DelayReadAllpass) {
              auto* ds = reinterpret_cast<pq::dsp::DelayState*>(state.data());
              for (uint32_t l = 0; l < lanes; ++l) CHECK(std::fabs(ds->apY1[l]) < 1.0f);
              std::memset(ds->apY1, 0, sizeof ds->apY1);
            }
            // From here every output is ±0 (the kernel under test, on more silence).
            // (A split read runs in slices no longer than its delay: one frame here.)
            const uint32_t frames = readHalf ? 1u : 29u;
            runKernel(k, state.data(), frames, r, [&](uint32_t i, uint32_t, uint32_t) {
              return ((si.inputs >> i) & 1u) ? silentValue(rng) : coefficient(atom, i, info, rng);
            });
            for (uint32_t o = 0; o < numOut; ++o)
              for (uint32_t x = 0; x < frames * lanes; ++x) {
                INFO("output " << o << ", element " << x << " = " << r.out[o][x]);
                REQUIRE(silent(r.out[o][x]));
              }
            continue;
          }
          if (si.rule == SilenceRule::Smoother) {
            // Random residual: the output is still ±0 for a silent signal.
            pq::dsp::initState(atom, state.data(), init);
            // Inputs: …, g, time, start (T4.x-fix-dsp).
            const uint32_t gi = numIn - 3, ti = numIn - 2, si0 = numIn - 1;
            const float g0 = coefficient(atom, gi, info, rng), t0 = coefficient(atom, ti, info, rng);
            const float s0 = coefficient(atom, si0, info, rng);
            auto fixedIn = [&](uint32_t i, float other) { return i == gi ? g0 : i == ti ? t0 : i == si0 ? s0 : other; };
            runKernel(k, state.data(), 16, r, [&](uint32_t i, uint32_t, uint32_t) {
              return fixedIn(i, ((si.inputs >> i) & 1u) ? silentValue(rng) : 0.5f);
            });
            for (uint32_t x = 0; x < 16 * lanes; ++x) REQUIRE(silent(r.out[0][x]));
            // Settle (a fixed target and time), then: unchanged state bit for bit, ±0 out.
            for (int b = 0; b < 400; ++b)
              runKernel(k, state.data(), 64, r, [&](uint32_t i, uint32_t, uint32_t) { return fixedIn(i, silentValue(rng)); });
            const auto* gs = reinterpret_cast<const pq::dsp::GainState*>(state.data());
            for (uint32_t l = 0; l < lanes; ++l) REQUIRE(silent(gs->d[l]));
            std::vector<uint32_t> before(state.data(), state.data() + bytes / 4);
            runKernel(k, state.data(), 33, r, [&](uint32_t i, uint32_t, uint32_t) { return fixedIn(i, silentValue(rng)); });
            for (uint32_t x = 0; x < 33 * lanes; ++x) REQUIRE(silent(r.out[0][x]));
            CHECK(std::memcmp(before.data(), state.data(), bytes) == 0);
            continue;
          }
          // Stateless rules: one call per silent set.
          for (uint32_t set : silentSets(si, numIn)) {
            const uint32_t frames = 19;
            runKernel(k, state.data(), frames, r, [&](uint32_t i, uint32_t, uint32_t) {
              return ((set >> i) & 1u) ? silentValue(rng) : coefficient(atom, i, info, rng);
            });
            for (uint32_t o = 0; o < numOut; ++o)
              for (uint32_t x = 0; x < frames * lanes; ++x) {
                INFO("silent inputs " << set << ", output " << o << ", element " << x << " = " << r.out[o][x]);
                REQUIRE(silent(r.out[o][x]));
              }
          }
        }
      }
    }
  }
  CHECK(declared >= 45);
}

TEST_CASE("dsp silence (AQ.23): an oversample region's half-bands decay under silence at every factor; flushed, they are as new") {
  std::mt19937 rng(20261222);
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  constexpr float eps = 9.313225746154785e-10f;  // engine::kSleepEpsilon
  for (const Atom atom : {Atom::OversampleUp, Atom::OversampleDown})
    for (const uint32_t lanes : {1u, 8u})
      for (const uint32_t factor : {2u, 4u, 8u, 16u}) {
        CAPTURE(std::string(pq::dsp::kernelInfo(atom).name));
        CAPTURE(lanes);
        CAPTURE(factor);
        pq::dsp::StateInit init;
        init.lanes = lanes;
        const size_t words = pq::dsp::stateBytes(atom, init) / 4;
        pq::AlignedBuffer<uint32_t> state(words + 8), fresh(words + 8);
        pq::dsp::initState(atom, state.data(), init);
        pq::dsp::initState(atom, fresh.data(), init);
        CHECK(pq::dsp::decayStateSmall(atom, state.data(), 0.0f));
        const Kernel k{atom, lanes, pq::dsp::kernelInfo(atom).splRequired, 2, 1};
        Run r;
        auto sound = [&](uint32_t i, uint32_t, uint32_t) { return i == 0 ? u(rng) : static_cast<float>(factor); };
        auto silence = [&](uint32_t i, uint32_t, uint32_t) { return i == 0 ? silentValue(rng) : static_cast<float>(factor); };
        runKernel(k, state.data(), 32 * factor, r, sound);
        CHECK_FALSE(pq::dsp::decayStateSmall(atom, state.data(), eps));
        uint32_t frames = 0;  // of the base rate
        for (; frames < 4096 && !pq::dsp::decayStateSmall(atom, state.data(), eps); frames += 16) runKernel(k, state.data(), 16 * factor, r, silence);
        CHECK(frames >= 100);
        CHECK(frames <= 1024);  // about 21 ms at 48 kHz: a region sleeps soon after its own tail
        CHECK(pq::dsp::decayStateFlush(atom, state.data()));
        CHECK_FALSE(pq::dsp::decayStateFlush(atom, state.data()));  // nothing left
        CHECK(std::memcmp(state.data(), fresh.data(), words * 4) == 0);
        // One voice still sounding keeps it (the check looks at every lane), and so does a NaN.
        reinterpret_cast<float*>(state.data())[17 * 8 + lanes - 1] = 1e-6f;
        CHECK_FALSE(pq::dsp::decayStateSmall(atom, state.data(), eps));
        reinterpret_cast<float*>(state.data())[17 * 8 + lanes - 1] = std::numeric_limits<float>::quiet_NaN();
        CHECK_FALSE(pq::dsp::decayStateSmall(atom, state.data(), eps));
      }
}

TEST_CASE("dsp silence: tails (T1.x-silence)") {
  pq::dsp::StateInit init;
  init.maxDelayFrames = 4800;
  CHECK(pq::dsp::silenceTail(Atom::Z1, init) == 1);
  CHECK(pq::dsp::silenceTail(Atom::Rise, init) == 1);
  CHECK(pq::dsp::silenceTail(Atom::DelayCubic, init) == 4803);
  CHECK(pq::dsp::silenceTail(Atom::DelayWrite, init) == 4803);
  CHECK(pq::dsp::silenceTail(Atom::Add, init) == 0);
  CHECK(pq::dsp::silenceTail(Atom::Gain, init) == 0);
  // Generators and held values make no promise. TMM.2: wavetable_pos reads a table (silent phase → table(0) ≠ 0); the
  // voice_tap sink has no output (and must never let its region sleep away the samples a face shows).
  for (Atom a : {Atom::Phasor, Atom::Noise, Atom::SampleHold, Atom::Latch, Atom::Exp, Atom::DbToGain, Atom::Ge,
                 Atom::Not, Atom::Counter, Atom::Shaper, Atom::Wavetable, Atom::WavetablePos, Atom::VoiceTap})
    CHECK(pq::dsp::silenceInfo(a).rule == SilenceRule::None);
  CHECK(pq::dsp::silenceTail(Atom::WavetablePos, init) == 0);
  CHECK(pq::dsp::silenceTail(Atom::VoiceTap, init) == 0);
}

TEST_CASE("dsp silence: value ranges (AU.dsp, RB-DY H4) bound every output the kernel gives for inputs within them") {
  using pq::dsp::ValueRange;
  constexpr float inf = std::numeric_limits<float>::infinity();
  std::mt19937 rng(20261113);
  // Range shapes: a point (0, a value, ±inf), finite, half-open to ±inf.
  auto randomRange = [&](int shape) -> ValueRange {
    std::uniform_real_distribution<float> u(-100.0f, 100.0f);
    const float a = u(rng), b = u(rng);
    switch (shape) {
      case 0: return {0.0f, 0.0f};
      case 1: return {-inf, -inf};
      case 2: return {a, a};
      case 3: return {std::min(a, b), std::max(a, b)};
      case 4: return {-inf, a};
      case 5: return {a, inf};
      case 6: return {0.0f, std::fabs(a)};
      default: return {std::fabs(std::min(a, b)) + 1.0f, std::fabs(std::max(a, b)) + 2.0f};  // positive
    }
  };
  // A sample within r: an end, or between them.
  auto sample = [&](ValueRange r) -> float {
    const int pick = std::uniform_int_distribution<int>(0, 3)(rng);
    if (pick == 0) return r.lo;
    if (pick == 1) return r.hi;
    const float lo = std::max(r.lo, -1e30f), hi = std::min(r.hi, 1e30f);
    if (lo >= hi) return pick == 2 ? r.lo : r.hi;
    return std::uniform_real_distribution<float>(lo, hi)(rng);
  };
  const Atom atoms[] = {Atom::Const, Atom::Add, Atom::Sub, Atom::Mul, Atom::Div, Atom::Min, Atom::Max, Atom::Neg,
                        Atom::Abs, Atom::Floor, Atom::Sqrt, Atom::SqrtFast, Atom::Clip, Atom::MulAdd, Atom::Lerp,
                        Atom::Select, Atom::Mux, Atom::GainToDb, Atom::GainToDbFast, Atom::DbToGain, Atom::DbToGainFast};
  uint32_t checked = 0;
  for (const Atom atom : atoms) {
    const pq::dsp::KernelInfo& info = pq::dsp::kernelInfo(atom);
    INFO(std::string(info.name));
    uint32_t numIn = 0, numOut = 0;
    arity(atom, info, numIn, numOut);
    for (int trial = 0; trial < 400; ++trial) {
      std::vector<ValueRange> in(numIn);
      for (uint32_t i = 0; i < numIn; ++i) in[i] = randomRange(std::uniform_int_distribution<int>(0, 7)(rng));
      ValueRange out;
      if (!pq::dsp::rangeOf(atom, in.data(), numIn, out)) continue;
      ++checked;
      CHECK(out.lo <= out.hi);
      constexpr uint32_t kFrames = 32;
      const Kernel k{atom, 1, 0, numIn, numOut};
      Run r;
      runKernel(k, nullptr, kFrames, r, [&](uint32_t i, uint32_t, uint32_t) {
        if (i == 0 && atom == Atom::Select) return pq::dsp::boolMask(std::bernoulli_distribution(0.5)(rng));
        if (i == 0 && atom == Atom::Mux) return static_cast<float>(std::uniform_int_distribution<int>(0, 2)(rng));
        return sample(in[i]);
      });
      for (uint32_t f = 0; f < kFrames; ++f) {
        const float y = r.out[0][f];
        INFO("trial " << trial << " frame " << f << ": " << y << " not in [" << out.lo << ", " << out.hi << "]");
        REQUIRE((y >= out.lo && y <= out.hi));
      }
    }
  }
  CHECK(checked > 2000);
  // The silence points the sleep plan relies on, exactly.
  const ValueRange zero{0.0f, 0.0f}, ninf{-inf, -inf}, finite{-3.4e38f, 3.4e38f};
  ValueRange o;
  REQUIRE(pq::dsp::rangeOf(Atom::GainToDbFast, &zero, 1, o));
  CHECK((o.lo == -inf && o.hi == -inf));
  REQUIRE(pq::dsp::rangeOf(Atom::DbToGainFast, &ninf, 1, o));
  CHECK((o.lo == 0.0f && o.hi == 0.0f));
  const ValueRange sub[2] = {ninf, finite};  // dB of silence − any finite Ceiling
  REQUIRE(pq::dsp::rangeOf(Atom::Sub, sub, 2, o));
  CHECK((o.lo == -inf && o.hi == -inf));
  const ValueRange mx[2] = {zero, ninf};  // max(0, that)
  REQUIRE(pq::dsp::rangeOf(Atom::Max, mx, 2, o));
  CHECK((o.lo == 0.0f && o.hi == 0.0f));
  // A NaN could arise: no range.
  const ValueRange zeroTimesInf[2] = {zero, {1.0f, inf}};
  CHECK_FALSE(pq::dsp::rangeOf(Atom::Mul, zeroTimesInf, 2, o));
  const ValueRange infMinusInf[2] = {{-inf, 0.0f}, {-inf, 0.0f}};
  CHECK_FALSE(pq::dsp::rangeOf(Atom::Sub, infMinusInf, 2, o));
  const ValueRange negSqrt{-1.0f, 1.0f};
  CHECK_FALSE(pq::dsp::rangeOf(Atom::Sqrt, &negSqrt, 1, o));
  CHECK_FALSE(pq::dsp::rangeOf(Atom::Exp, &zero, 1, o));  // no rule
}
