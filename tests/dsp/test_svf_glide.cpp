// VS.40: filters whose cutoff, Q and gain are lines (what an automation lane's param ramp gives): the rows of
// src/dsp/src/svf_glide.h, one design per segment with the coefficients in a line between, and the bands that rest at 0 dB.
//   painted   an EQ of 27 stereo bells moved the way painted automation moves it, as one svfChain call and as single kernels:
//             against a design in double per frame run in double, in windows of 10 ms
//   strokes   the fastest a lane can move a band through its param ramp (±24 dB, Q 0.3 - 40, octaves a block): the same reference,
//             finite, no louder than the reference is
//   rests     a bell and a shelf at 0 dB pass their input bit for bit whatever cutoff and Q do, and come and go without a step
//   wiring    random runs of calls over a small pool of buffers, the way generated code reuses them: every buffer as after the
//             kernels one by one
//   RtScope on every call
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <numbers>
#include <random>
#include <string>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/denormal_guard.h"
#include "pq/dsp/atom_state.h"
#include "pq/dsp/atoms.h"
#include "pq/dsp/svf_design.h"

using namespace pq::dsp;

namespace {

constexpr double kRate = 48000.0;
constexpr uint32_t kRampFrames = 960;  // param_ramp's 20 ms

struct Point3 {
  float hz = 1000.0f, q = 1.0f, gain = 1.0f;
  float operator[](uint32_t i) const { return i == 0 ? hz : i == 1 ? q : gain; }
};
// A band's target at the start of a block, by the frame.
using Target = std::function<Point3(uint32_t frame)>;

// What the engine feeds a filter: the param_ramp kernel (VS.47: itself, how long its ramps are depends on what went before).
struct Line {
  ParamRampState st{};
  float target = 0.0f;
  // True: it moves, and its n values are in o.
  bool ramps(float v, float* o, uint32_t n) {
    const float frames = static_cast<float>(kRampFrames);
    const float* in[2] = {&v, &frames};
    KernelArgs a;
    a.in = in, a.out = &o, a.state = &st, a.frames = n, a.numIn = 2, a.numOut = 1, a.splMask = 3;
    findKernel(Atom::ParamRamp, 1, 3)(a);
    target = v;
    return st.active != 0;
  }
};

// One section in double, designed every frame (a bell at exactly 0 dB one float above it, with its neighbours' poles).
struct Exact {
  double ic1 = 0.0, ic2 = 0.0;
  Point3 of{-1.0f, 0.0f, 0.0f};
  SvfKernelCoefs c{};
  double step(double x, const Point3& p, float mode) {
    if (p.hz != of.hz || p.q != of.q || p.gain != of.gain) {
      of = p;
      SvfSection s[kSvfMaxStages];
      svfDesign(svfParamsFromInputs(p.hz, p.q, p.gain == 1.0f ? std::nextafter(1.0f, 2.0f) : p.gain, mode, 1.0f, 0.0f, kRate), s);
      c = svfKernelCoefs(s[0]);
    }
    const double v = x - ic2, n1 = c.b1 * v + (c.d1 * ic1 + ic1), n2 = c.b2 * v + (c.b1 * ic1 + ic2);
    const double y = c.h1 * (ic1 + n1) + (c.h2 * (ic2 + n2) + c.m0 * x);
    ic1 = n1, ic2 = n2;
    return y;
  }
};

// Whether a band rests in a block (atoms.h svfChain): a bell or a shelf at 0 dB in every frame of it is its input, its states 0.
bool atZeroDb(float mode, const std::vector<Point3>& p) {
  return mode >= 4.0f && mode <= 6.0f && std::all_of(p.begin(), p.end(), [](const Point3& v) { return v.gain == 1.0f; });
}

// A stereo EQ the way generated code runs it: each band's left and right call next to each other, two buffers a channel in turns, its
// cutoff, Q and gain from ramps both read.
struct Eq {
  static constexpr uint32_t kMax = 1024;
  uint32_t bands;
  float mode;
  std::vector<pq::AlignedBuffer<float>> state, ctl, pat;
  pq::AlignedBuffer<float> buf[4], x[2];
  std::vector<Line> lines;
  Eq(uint32_t n, float m, float stages = 1.0f) : bands(n), mode(m), lines(3 * n) {
    for (auto& b : buf) b = pq::AlignedBuffer<float>(kMax);
    for (auto& b : x) b = pq::AlignedBuffer<float>(kMax);
    for (uint32_t i = 0; i < 3 * n; ++i) ctl.emplace_back(kMax), pat.emplace_back(8);
    for (uint32_t i = 0; i < 3; ++i) {
      pat.emplace_back(8);
      std::fill_n(pat.back().data(), 8, i == 0 ? mode : i == 1 ? stages : 0.0f);
    }
    for (uint32_t i = 0; i < 2 * n; ++i) {
      StateInit init;
      init.lanes = 1;
      init.sampleRate = kRate;
      state.emplace_back(sizeof(SvfState) / sizeof(float));
      initState(Atom::Svf, state.back().data(), init);
    }
  }
  // One block of x; `points[band]` gets what the filters see, per frame. chain: one svfChain call for up to kSvfChainMax calls.
  void run(uint32_t t0, uint32_t frames, const std::vector<Target>& to, bool chain, std::vector<std::vector<Point3>>* points) {
    std::vector<std::array<const float*, 7>> in(2 * bands);
    std::vector<std::array<float*, 1>> out(2 * bands);
    std::vector<KernelArgs> args(2 * bands);
    std::vector<const KernelArgs*> list(2 * bands);
    for (uint32_t b = 0; b < bands; ++b) {
      const Point3 p = to[b](t0);
      uint32_t spl = 0x70u;
      const float* from[3];
      for (uint32_t i = 0; i < 3; ++i) {
        Line& l = lines[3 * b + i];
        if (l.ramps(p[i], ctl[3 * b + i].data(), frames)) {
          from[i] = ctl[3 * b + i].data();
        } else {
          std::fill_n(pat[3 * b + i].data(), 8, l.target);
          from[i] = pat[3 * b + i].data();
          spl |= 2u << i;
        }
      }
      if (points != nullptr)
        for (uint32_t t = 0; t < frames; ++t) {
          const auto at = [&](uint32_t i) { return from[i][(spl & (2u << i)) != 0 ? 0u : t]; };
          (*points)[b][t] = Point3{at(0), at(1), at(2)};
        }
      for (uint32_t ch = 0; ch < 2; ++ch) {
        const uint32_t c = 2 * b + ch;
        in[c] = {b == 0 ? x[ch].data() : buf[2 * ((b - 1) % 2) + ch].data(), from[0], from[1], from[2],
                 pat[3 * bands].data(), pat[3 * bands + 1].data(), pat[3 * bands + 2].data()};
        out[c] = {buf[2 * (b % 2) + ch].data()};
        args[c] = KernelArgs{in[c].data(), out[c].data(), state[c].data(), nullptr, frames, 7, 1, spl};
        args[c].laneMask = 1;
        list[c] = &args[c];
      }
    }
    pq::RtScope rt;
    for (uint32_t c = 0; c < 2 * bands; c += kSvfChainMax) {
      const uint32_t n = std::min(kSvfChainMax, 2 * bands - c);
      if (chain) svfChain(list.data() + c, n, 0);
      else
        for (uint32_t k = c; k < c + n; ++k) findKernel(Atom::Svf, 1, args[k].splMask)(args[k]);
    }
  }
  const float* out(uint32_t ch) const { return buf[2 * ((bands - 1) % 2) + ch].data(); }
};

struct Heard {
  double worst = -300.0;      // the largest window of the error, dB of that window of the reference
  double worstPeak = -300.0;  // the largest single error, dB of the window's peak
  double pairs = -300.0;      // the chain against the kernels one by one, like `worst`
  double loudest = 0.0, reference = 0.0;
  bool finite = true;
};

// `frames` of a sound through the EQ, both ways, against the reference.
Heard compare(uint32_t bands, float mode, const std::vector<Target>& to, uint32_t frames, uint32_t block, const std::function<float(uint32_t, uint32_t)>& sound) {
  Eq a(bands, mode), b(bands, mode);
  std::vector<Exact> exact(2 * bands);
  std::vector<std::vector<Point3>> points(bands, std::vector<Point3>(block));
  std::vector<bool> rest(bands);
  constexpr uint32_t kWindow = 480;
  Heard h;
  double e[2] = {}, r[2] = {}, d[2] = {}, peakE = 0.0, peakR = 0.0;
  uint32_t held = 0;
  const auto close = [&] {
    for (uint32_t ch = 0; ch < 2; ++ch) {
      const double floor = 1e-10 * held;  // (-100 dBFS)
      h.worst = std::max(h.worst, 10.0 * std::log10((e[ch] + 1e-300) / (r[ch] + floor)));
      h.pairs = std::max(h.pairs, 10.0 * std::log10((d[ch] + 1e-300) / (r[ch] + floor)));
      e[ch] = r[ch] = d[ch] = 0.0;
    }
    h.worstPeak = std::max(h.worstPeak, 20.0 * std::log10((peakE + 1e-300) / (peakR + 1e-5)));
    peakE = peakR = 0.0;
    held = 0;
  };
  for (uint32_t t0 = 0; t0 < frames; t0 += block) {
    for (uint32_t ch = 0; ch < 2; ++ch)
      for (uint32_t t = 0; t < block; ++t) a.x[ch][t] = b.x[ch][t] = sound(t0 + t, ch);
    a.run(t0, block, to, true, &points);
    b.run(t0, block, to, false, nullptr);
    for (uint32_t k = 0; k < bands; ++k) {
      rest[k] = atZeroDb(mode, points[k]);
      if (rest[k]) exact[2 * k] = exact[2 * k + 1] = Exact{};
    }
    for (uint32_t t = 0; t < block; ++t) {
      for (uint32_t ch = 0; ch < 2; ++ch) {
        double y = a.x[ch][t];
        for (uint32_t k = 0; k < bands; ++k)
          if (!rest[k]) y = exact[2 * k + ch].step(y, points[k][t], mode);
        const double ya = a.out(ch)[t], yb = b.out(ch)[t];
        h.finite = h.finite && std::isfinite(ya) && std::isfinite(yb);
        e[ch] += std::max((ya - y) * (ya - y), (yb - y) * (yb - y));
        d[ch] += (ya - yb) * (ya - yb);
        r[ch] += y * y;
        peakE = std::max({peakE, std::fabs(ya - y), std::fabs(yb - y)});
        peakR = std::max(peakR, std::fabs(y));
        h.loudest = std::max({h.loudest, std::fabs(ya), std::fabs(yb)});
        h.reference = std::max(h.reference, std::fabs(y));
      }
      if (++held == kWindow) close();
    }
  }
  return h;
}

// The largest fourth difference, dB of the largest sample: a step of a sound's height has about 0, a corner less.
double clickOf(const std::vector<double>& y, size_t* at = nullptr) {
  double click = 1e-300, peak = 1e-300;
  for (size_t t = 4; t < y.size(); ++t) {
    const double d = std::fabs(y[t] - 4.0 * y[t - 1] + 6.0 * y[t - 2] - 4.0 * y[t - 3] + y[t - 4]) / 6.0;
    if (d > click && at != nullptr) *at = t;
    click = std::max(click, d);
    peak = std::max(peak, std::fabs(y[t]));
  }
  return 20.0 * std::log10(click / peak);
}

// Sounds: noise; a saw of 110 Hz (the ticket's), its two channels a little apart; two sines, where a filter's faults stand alone.
float noiseAt(uint32_t t, uint32_t ch) {
  uint32_t v = (t * 2u + ch) * 2654435761u;
  v ^= v >> 15, v *= 2246822519u, v ^= v >> 13, v *= 3266489917u, v ^= v >> 16;
  return static_cast<float>(v) * 0x1p-33f - 0.25f;
}
float sawAt(uint32_t t, uint32_t ch) {
  double y = 0.0;
  const double w = 2.0 * std::numbers::pi * (ch == 0 ? 110.0 : 110.7) / kRate;
  for (uint32_t k = 1; k <= 40; ++k) y += std::sin(std::fmod(w * k * t, 2.0 * std::numbers::pi)) / k;
  return static_cast<float>(0.25 * y);
}
float sinesAt(uint32_t t, uint32_t ch) {
  const double w = 2.0 * std::numbers::pi * t / kRate;
  return static_cast<float>(0.25 * (std::sin(std::fmod(w * 317.0, 2.0 * std::numbers::pi)) + std::sin(std::fmod(w * (ch == 0 ? 2711.0 : 2713.0), 2.0 * std::numbers::pi))));
}

// A painted band: slow lines and waves in octaves and dB, sometimes a stroke that takes it several octaves in a tenth of a second.
std::vector<Target> painted(uint32_t bands, uint32_t seed, double speed) {
  std::mt19937 rng(seed);
  std::uniform_real_distribution<double> u(0.0, 1.0);
  std::vector<Target> to;
  for (uint32_t b = 0; b < bands; ++b) {
    const double hz = 60.0 * std::exp2(7.5 * b / bands), oct = 1.5 * u(rng), rate = speed * (0.2 + 2.0 * u(rng)), phase = 6.28 * u(rng);
    const double q = 0.6 * std::exp2(3.0 * u(rng)), qOct = u(rng), level = 24.0 * (u(rng) - 0.5), depth = 9.0 * u(rng);
    to.push_back([=](uint32_t t) {
      const double s = 6.283185307 * rate * t / kRate + phase;
      return Point3{static_cast<float>(hz * std::exp2(oct * std::sin(s))), static_cast<float>(q * std::exp2(qOct * std::sin(1.7 * s + 1.0))),
                    static_cast<float>(std::pow(10.0, (level + depth * std::sin(1.3 * s + 2.0)) / 20.0))};
    });
  }
  return to;
}

}  // namespace

TEST_CASE("svf (VS.40): an EQ of 27 moving bells is a design in double per frame to an ear, as one call and as single kernels") {
  pq::DenormalGuard denormals;
  struct Sound {
    std::string name;
    float (*at)(uint32_t, uint32_t);
  };
  for (const Sound& s : {Sound{"noise", noiseAt}, Sound{"saw", sawAt}, Sound{"two sines", sinesAt}})
    for (const uint32_t block : {256u, 64u, 480u})
      for (const double speed : {0.3, 1.0, 6.0}) {
        const Heard h = compare(27, 4.0f, painted(27, 5, speed), 48000, block, s.at);
        CAPTURE(s.name); CAPTURE(block); CAPTURE(speed); CAPTURE(h.worst); CAPTURE(h.worstPeak); CAPTURE(h.pairs);
        CHECK(h.finite);
        // The errors of 27 filters in a row, of any 10 ms, dB of the sound in them. A stroke of an octave in 50 ms (speed 1) stays below what
        // 15 bits hold; six times as fast, all 27 at once, below -71 dB: as if a band stood 0.0025 dB elsewhere for that moment. (The saw, -72.0
        // at 256 frames and -71.6 at 64. It was -74 while the 20 ms ramps rounded strokes this fast off; since VS.47 the filters get them
        // as they are drawn, which is harder on them.)
        CHECK(h.worst <= (speed > 1.0 ? -71.0 : -90.0));
        CHECK(h.worstPeak <= (speed > 1.0 ? -72.0 : -86.0));
        MESSAGE(s.name << " block " << block << " speed " << speed << ": " << h.worst << " dB, peak " << h.worstPeak << " dB, chain / kernels " << h.pairs << " dB");
      }
}

TEST_CASE("svf (VS.40): the fastest strokes a lane can give stay a design per frame's: no step, no ring, no zipper") {
  pq::DenormalGuard denormals;
  // Every block new targets anywhere in the range, ±24 dB, Q 0.3 - 40, and now and then exactly 0 dB or a stop.
  // (The passes from 100 Hz on: at w = 0.01, 76 Hz, a design changes from matched to bilinear and the reference itself steps by -43 dB.)
  const auto strokes = [](uint32_t bands, uint32_t seed, uint32_t every, double lowest) {
    std::vector<Target> to;
    for (uint32_t b = 0; b < bands; ++b)
      to.push_back([=](uint32_t t) {
        std::mt19937 rng(seed + 1000 * b + t / every);
        std::uniform_real_distribution<double> u(0.0, 1.0);
        const double level = rng() % 6 == 0 ? 0.0 : 48.0 * (u(rng) - 0.5);
        return Point3{static_cast<float>(lowest * std::exp2(7.2 * u(rng))), static_cast<float>(0.3 * std::exp2(7.0 * u(rng))),
                      static_cast<float>(std::pow(10.0, level / 20.0))};
      });
    return to;
  };
  for (const uint32_t bands : {1u, 5u, 19u})
    for (const uint32_t block : {256u, 128u})
      for (const uint32_t every : {256u, 1024u, 4096u})
        for (const float mode : {4.0f, 0.0f, 1.0f}) {
          if (mode != 4.0f && bands != 1) continue;
          const Heard h = compare(bands, mode, strokes(bands, 11, every, mode == 4.0f ? 40.0 : 100.0), 48000, block, noiseAt);
          CAPTURE(bands); CAPTURE(block); CAPTURE(every); CAPTURE(mode); CAPTURE(h.worst); CAPTURE(h.worstPeak); CAPTURE(h.pairs);
          CHECK(h.finite);
          CHECK(h.loudest <= h.reference * 1.05);
          // Of any 10 ms: a band as closely as 15 bits hold; 19 in a row, each thrown about by up to 48 dB at once, what 12 to 13 bits hold.
          CHECK(h.worst <= (bands == 1 ? -90.0 : -76.0));
          CHECK(h.worstPeak <= (bands == 1 ? -90.0 : -76.0));
          MESSAGE("mode " << mode << ", " << bands << " bands, block " << block << ", every " << every << ": " << h.worst << " dB, peak " << h.worstPeak
                          << " dB, chain / kernels " << h.pairs << " dB");
        }
}

TEST_CASE("svf (VS.40): a bell or a shelf at 0 dB is its input, bit for bit, and comes and goes without a step") {
  pq::DenormalGuard denormals;
  for (const float mode : {4.0f, 5.0f, 6.0f}) {
    CAPTURE(mode);
    // Cutoff and Q move all along; the gain leaves 0 dB for a while and comes back.
    const std::vector<Target> to(3, [](uint32_t t) {
      const double s = t / kRate;
      return Point3{static_cast<float>(900.0 * std::exp2(std::sin(9.0 * s))), static_cast<float>(2.0 + std::sin(5.0 * s)),
                    t >= 9600 && t < 28800 ? 3.0f : 1.0f};
    });
    Eq a(3, mode), b(3, mode);
    std::vector<Exact> exact(6);
    std::vector<std::vector<Point3>> points(3, std::vector<Point3>(256));
    double worst = 0.0;
    uint32_t resting = 0;
    for (uint32_t t0 = 0; t0 < 48128; t0 += 256) {
      for (uint32_t ch = 0; ch < 2; ++ch)
        for (uint32_t t = 0; t < 256; ++t) a.x[ch][t] = b.x[ch][t] = sinesAt(t0 + t, ch);
      a.run(t0, 256, to, true, &points);
      b.run(t0, 256, to, false, nullptr);
      const bool rest = atZeroDb(mode, points[0]);
      resting += rest ? 1u : 0u;
      if (rest) std::fill(exact.begin(), exact.end(), Exact{});
      for (uint32_t ch = 0; ch < 2; ++ch) {
        if (rest) {
          CHECK(std::memcmp(a.out(ch), a.x[ch].data(), 256 * sizeof(float)) == 0);
          CHECK(std::memcmp(b.out(ch), a.x[ch].data(), 256 * sizeof(float)) == 0);
        }
        for (uint32_t t = 0; t < 256; ++t) {
          double y = a.x[ch][t];
          for (uint32_t k = 0; k < 3 && !rest; ++k) y = exact[2 * k + ch].step(y, points[k][t], mode);
          worst = std::max({worst, std::fabs(a.out(ch)[t] - y), std::fabs(b.out(ch)[t] - y)});
        }
      }
    }
    MESSAGE("mode " << mode << ": " << resting << " blocks at rest, largest error " << 20.0 * std::log10(worst) << " dBFS");
    CHECK(resting > 100);
    // (A moving shelf runs the ramp segments it ran before VS.40.)
    CHECK(20.0 * std::log10(worst) <= (mode == 4.0f ? -90.0 : -60.0));
  }
}

TEST_CASE("svf (VS.40): eight designs in 256 frames follow a cutoff that moves an octave in 50 ms") {
  pq::DenormalGuard denormals;
  // Up and down between 200 Hz and 3.2 kHz, an octave in 2400 frames; +24 dB and -24 dB, Q 1 and 20, and a low and a high pass.
  for (const float mode : {4.0f, 0.0f, 1.0f})
    for (const float q : {1.0f, 20.0f})
      for (const float gain : {15.85f, 0.0631f}) {
        if (mode != 4.0f && gain < 1.0f) continue;  // (they have no gain)
        const std::vector<Target> to(1, [q, gain](uint32_t t) {
          const double turn = std::fmod(t / 2400.0, 8.0);
          return Point3{static_cast<float>(200.0 * std::exp2(turn < 4.0 ? turn : 8.0 - turn)), q, gain};
        });
        for (const auto& sound : {noiseAt, sinesAt}) {
          const Heard h = compare(1, mode, to, 48000, 256, sound);
          CAPTURE(mode); CAPTURE(q); CAPTURE(gain); CAPTURE(h.worst); CAPTURE(h.worstPeak);
          CHECK(h.finite);
          CHECK(h.worst <= -90.0);
          CHECK(h.worstPeak <= -90.0);
          MESSAGE("mode " << mode << ", Q " << q << ", gain " << gain << ": " << h.worst << " dB, peak " << h.worstPeak << " dB");
        }
      }
}

TEST_CASE("svf (VS.40): a stroke of 48 dB at Q 40 has no zipper noise, and a band that wakes from 0 dB or goes back to it no click") {
  pq::DenormalGuard denormals;
  // One sine through one bell that sweeps past it; what a design per frame does not give. A segment is 4, 8, 16 or 32 frames: zipper
  // noise would stand 1500 Hz and its multiples beside the sine. A step or a corner stands out in the fourth difference, where the sound
  // itself is far below -100 dB; the param ramp has corners of its own, so the measure is a filter in double that never rests.
  const auto sine = [](uint32_t t, uint32_t) { return static_cast<float>(0.25 * std::sin(std::fmod(2.0 * std::numbers::pi * 200.0 * t / kRate, 2.0 * std::numbers::pi))); };
  struct Case {
    std::string name;
    double from, to;  // dB
    float q;
    double ms;
    bool sweeps;
  };
  for (const Case& c : {Case{"-24 to +24 dB in 50 ms", -24.0, 24.0, 40.0f, 50.0, true}, Case{"-24 to +24 dB in 200 ms", -24.0, 24.0, 40.0f, 200.0, true},
                        Case{"0 to +24 dB in 50 ms", 0.0, 24.0, 20.0f, 50.0, false}, Case{"0 to -24 dB in 50 ms", 0.0, -24.0, 20.0f, 50.0, false}}) {
    // Holds for 200 ms, the stroke, holds, and back.
    const std::vector<Target> to(1, [&c](uint32_t t) {
      const double ms = std::fmod(t / 48.0, 800.0), up = std::clamp((ms - 200.0) / c.ms, 0.0, 1.0), down = std::clamp((ms - 600.0) / c.ms, 0.0, 1.0), at = up - down;
      const double level = c.from + (c.to - c.from) * at;
      return Point3{static_cast<float>(c.sweeps ? 100.0 * std::exp2(2.0 * at) : 200.0), c.q, level == 0.0 ? 1.0f : static_cast<float>(std::pow(10.0, level / 20.0))};
    });
    Eq eq(1, 4.0f);
    Exact exact, awake;
    std::vector<std::vector<Point3>> points(1, std::vector<Point3>(256));
    std::vector<double> off, out, never;
    uint32_t resting = 0;
    for (uint32_t t0 = 0; t0 < 76800; t0 += 256) {
      for (uint32_t ch = 0; ch < 2; ++ch)
        for (uint32_t t = 0; t < 256; ++t) eq.x[ch][t] = sine(t0 + t, ch);
      eq.run(t0, 256, to, true, &points);
      const bool rest = atZeroDb(4.0f, points[0]);
      if (rest) exact = Exact{}, ++resting;
      for (uint32_t t = 0; t < 256; ++t) {
        const double y = rest ? eq.x[0][t] : exact.step(eq.x[0][t], points[0][t], 4.0f);
        off.push_back(eq.out(0)[t] - y), out.push_back(eq.out(0)[t]), never.push_back(awake.step(eq.x[0][t], points[0][t], 4.0f));
      }
    }
    // In windows of 4096 frames (85 ms): the error's level beside the sine, of the output's.
    double zipper = -300.0, total = -300.0;
    for (size_t w = 0; w + 4096 <= off.size(); w += 1024) {
      double level = 0.0, all = 0.0;
      for (size_t t = 0; t < 4096; ++t) level += out[w + t] * out[w + t], all += off[w + t] * off[w + t];
      total = std::max(total, 10.0 * std::log10((all + 1e-300) / level));
      for (const double hz : {1500.0, 3000.0, 6000.0, 12000.0})
        for (const double side : {-200.0, 200.0}) {
          double re = 0.0, im = 0.0;
          for (size_t t = 0; t < 4096; ++t) {
            const double p = 2.0 * std::numbers::pi * (hz + side) * static_cast<double>(t) / kRate;
            const double v = off[w + t] * (0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(t) / 4096.0));
            re += v * std::cos(p), im += v * std::sin(p);
          }
          const double amp = 4.0 * std::sqrt(re * re + im * im) / 4096.0;
          zipper = std::max(zipper, 20.0 * std::log10((amp + 1e-300) / std::sqrt(2.0 * level / 4096.0)));
        }
    }
    const double clickDb = clickOf(out), rampDb = clickOf(never);
    CAPTURE(c.name); CAPTURE(zipper); CAPTURE(clickDb); CAPTURE(rampDb); CAPTURE(total);
    if (!c.sweeps) CHECK(resting > 60);
    CHECK(zipper <= -90.0);
    CHECK(clickDb <= std::max(-90.0, rampDb + 1.0));
    MESSAGE(c.name << ": error " << total << " dB, zipper " << zipper << " dB, click " << clickDb << " dB (the ramp's own " << rampDb << " dB), " << resting << " blocks at rest");
  }
}

TEST_CASE("svf (VS.40): a low pass at 20 kHz and a high pass at 0 Hz are their input, bit for bit, and come and go without a click") {
  pq::DenormalGuard denormals;
  constexpr uint32_t t0Open = 4800;  // (it starts open: no fade)
  // The drawn filters' way (VS.42): open, in to a cutoff within 1/16 beat (50 ms), held, and open again.
  for (const float mode : {0.0f, 1.0f})
    for (const float stages : {1.0f, 2.0f, 20.0f})
      for (const uint32_t block : {256u, 64u, 480u, 1000u}) {
        const bool low = block != 480;  // a tone of 63 Hz, which leaves a high pass that stops at 0 Hz with a large offset; or two sines
        const auto cutoffAt = [mode](uint32_t t) {
          const double ms = std::fmod(t / 48.0, 700.0), in = std::clamp((ms - 200.0) / 50.0, 0.0, 1.0) - std::clamp((ms - 450.0) / 50.0, 0.0, 1.0);
          return static_cast<float>(mode == 0.0f ? 20000.0 * std::pow(700.0 / 20000.0, in) : 500.0 * in);
        };
        const std::vector<Target> to(1, [&cutoffAt](uint32_t t) { return Point3{cutoffAt(t), 0.70710678f, 1.0f}; });
        // The same stroke that stops just short of open: the filter works all the time.
        const std::vector<Target> toShort(1, [&cutoffAt](uint32_t t) { return Point3{std::clamp(cutoffAt(t), 1e-3f, 19990.0f), 0.70710678f, 1.0f}; });
        Eq eq(1, mode, stages), awake(1, mode, stages);
        std::vector<std::vector<Point3>> points(1, std::vector<Point3>(block));
        std::vector<double> out, held, never;
        uint32_t resting = 0, passed = 0, openFor = t0Open;
        for (uint32_t t0 = 0; t0 + block <= 96000; t0 += block) {
          for (uint32_t ch = 0; ch < 2; ++ch)
            for (uint32_t t = 0; t < block; ++t) eq.x[ch][t] = low ? 0.5f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 63.0 * (t0 + t) / kRate)) : sinesAt(t0 + t, ch);
          for (uint32_t ch = 0; ch < 2; ++ch) std::copy_n(eq.x[ch].data(), block, awake.x[ch].data());
          eq.run(t0, block, to, true, &points);
          awake.run(t0, block, toShort, true, nullptr);
          const bool open = std::all_of(points[0].begin(), points[0].end(), [mode](const Point3& p) { return mode == 0.0f ? p.hz >= 19999.0f : p.hz <= 0.0f; });
          openFor = open ? openFor + block : 0;
          if (openFor >= 480 + 2 * block) {  // (10 ms of fade, and the block it ends in)
            ++resting;
            passed += std::memcmp(eq.out(0), eq.x[0].data(), block * sizeof(float)) == 0 && std::memcmp(eq.out(1), eq.x[1].data(), block * sizeof(float)) == 0 ? 1u : 0u;
          }
          for (uint32_t t = 0; t < block; ++t) out.push_back(eq.out(0)[t]), held.push_back(eq.x[0][t]), never.push_back(awake.out(0)[t]);
        }
        // The two sines have fourth differences of their own, and so has the filter's stroke: a click stands above both. (Its first 10 ms
        // are left out: there the one that works starts from silence.)
        never.erase(never.begin(), never.begin() + 480);
        size_t where = 0;
        const double clickDb = clickOf(out, &where), soundDb = std::max({-76.0, clickOf(held), clickOf(never)});
        CAPTURE(mode); CAPTURE(stages); CAPTURE(block); CAPTURE(clickDb); CAPTURE(soundDb);
        CHECK(resting * block > 30000);
        CHECK(passed == resting);
        CHECK(clickDb <= soundDb + 1.0);
        MESSAGE("mode " << mode << ", " << stages << " stages, block " << block << ": click " << clickDb << " dB in frame " << where << " (the sound's own " << soundDb << " dB), " << resting << " blocks at rest");
      }
}

TEST_CASE("svf (VS.40): a run of calls leaves every buffer as its kernels one by one do, whatever buffers they share") {
  pq::DenormalGuard denormals;
  constexpr uint32_t kFrames = 256, kPool = 10, kBlocks = 12;
  double worst = -300.0;
  for (uint32_t seed = 0; seed < 400; ++seed) {
    std::mt19937 rng(seed);
    const auto pick = [&](uint32_t n) { return static_cast<uint32_t>(rng() % n); };
    // A call: x and out in the pool (audio, then cutoffs in the even buffers and Qs and gains in the odd ones); each control a pattern or a
    // line in the pool, whose buffer another call may write; its gain at 0 dB now and then. Half the runs are stereo pairs, as an EQ's.
    struct Call {
      uint32_t x, out, mode, stages, kind[3], buf[3];
      bool flat;
    };
    const uint32_t n = 2 + pick(kSvfChainMax - 1), audio = 2 + pick(4);
    const bool stereo = pick(2) == 0;
    std::vector<Call> calls(n);
    // What a call writes over a control is sound, no cutoff (a filter that takes it for one is chaos: a rounding grows without end); but a
    // band at rest hands a line on, for the calls after it to read.
    std::array<bool, kPool> line{};
    for (uint32_t i = audio; i < kPool; ++i) line[i] = i >= 5;
    for (uint32_t k = 0; k < n; ++k) {
      Call& c = calls[k];
      c.mode = pick(8) == 0 ? pick(8) : 4u, c.stages = pick(8) == 0 ? 1 + pick(5) : 1u, c.flat = pick(5) == 0;
      for (uint32_t i = 0; i < 3; ++i) c.kind[i] = pick(4) == 0 ? 0u : 1u, c.buf[i] = i == 0 ? 6u + 2u * pick(2) : 5u + 2u * pick(3);
      c.x = pick(audio), c.out = pick(6) == 0 ? pick(kPool) : pick(audio);
      if (stereo && k % 2 == 1) {
        const Call l = calls[k - 1];
        c = l, c.x = l.x ^ 1u, c.out = l.out < audio ? l.out ^ 1u : l.out;
      } else if (stereo) {
        c.x = k == 0 ? 0u : calls[k - 2].out;
      }
      c.x = std::min(c.x, kPool - 1), c.out = std::min(c.out, kPool - 1);
      if (!stereo && pick(10) == 0) c.x = 6u + 2u * pick(2), c.out = 14u - c.x, c.mode = 4u + pick(3), c.stages = 1, c.flat = true;
      for (uint32_t i = 0; i < 3; ++i)
        if (!line[c.buf[i]]) c.kind[i] = 0;
      line[c.out] = c.out >= 5 && c.flat && c.mode >= 4 && c.mode <= 6 && line[c.x] && c.x % 2 == c.out % 2;
    }
    struct Side {
      std::vector<pq::AlignedBuffer<float>> pool, state, pat;
    } side[2];
    for (Side& s : side) {
      for (uint32_t i = 0; i < kPool; ++i) s.pool.emplace_back(kFrames);
      for (uint32_t k = 0; k < n; ++k) {
        StateInit init;
        init.lanes = 1;
        init.sampleRate = kRate;
        s.state.emplace_back(sizeof(SvfState) / sizeof(float));
        initState(Atom::Svf, s.state.back().data(), init);
        s.pat.emplace_back(6 * 8);
      }
    }
    for (uint32_t block = 0; block < kBlocks; ++block) {
      const float at = static_cast<float>(block);
      for (Side& s : side) {
        for (uint32_t i = 0; i < kPool; ++i)
          for (uint32_t t = 0; t < kFrames; ++t)
            s.pool[i][t] = i < audio ? noiseAt(block * kFrames + t, i) : (i % 2 == 0 ? 400.0f : 1.0f) * (0.1f * static_cast<float>(i) + 0.05f * (at + static_cast<float>(t + 1) / kFrames));
        std::vector<std::array<const float*, 7>> in(n);
        std::vector<std::array<float*, 1>> out(n);
        std::vector<KernelArgs> args(n);
        std::vector<const KernelArgs*> list(n);
        for (uint32_t k = 0; k < n; ++k) {
          const Call& c = calls[k];
          float* const p = s.pat[k].data();
          const float v[6] = {200.0f + 300.0f * static_cast<float>(k), 1.5f, c.flat ? 1.0f : 2.0f, static_cast<float>(c.mode), static_cast<float>(c.stages), 0.0f};
          uint32_t spl = 0x70u;
          for (uint32_t i = 0; i < 6; ++i) std::fill_n(p + 8 * i, 8, v[i]);
          in[k][0] = s.pool[c.x].data();
          for (uint32_t i = 0; i < 6; ++i) in[k][1 + i] = p + 8 * i;
          for (uint32_t i = 0; i < 3; ++i) {
            if (c.kind[i] == 0 || (i == 2 && c.flat)) spl |= 2u << i;
            else in[k][1 + i] = s.pool[c.buf[i]].data();
          }
          out[k] = {s.pool[c.out].data()};
          args[k] = KernelArgs{in[k].data(), out[k].data(), s.state[k].data(), nullptr, kFrames, 7, 1, spl};
          args[k].laneMask = 1;
          list[k] = &args[k];
        }
        pq::RtScope rt;
        if (&s == side) svfChain(list.data(), n, 0);
        else
          for (uint32_t k = 0; k < n; ++k) findKernel(Atom::Svf, 1, args[k].splMask)(args[k]);
      }
      for (uint32_t i = 0; i < kPool; ++i) {
        double e = 0.0, r = 1e-3 * kFrames;  // (of at least -30 dBFS: the sound is noise at -12, or a control's line)
        for (uint32_t t = 0; t < kFrames; ++t) {
          const double a = side[0].pool[i][t], b = side[1].pool[i][t];
          e += (a - b) * (a - b), r += b * b;
        }
        const double db = 10.0 * std::log10(e / r + 1e-30);
        worst = std::max(worst, std::isfinite(db) ? db : 300.0);
        CAPTURE(seed); CAPTURE(block); CAPTURE(i); CAPTURE(n); CAPTURE(stereo);
        REQUIRE(db < -50.0);  // (what stands in the buffer, not how well: the cases above have the sound)
      }
    }
  }
  MESSAGE("largest difference of a buffer: " << worst << " dB");
}
