// TX.smooth: the param_ramp kernel (pq/dsp/atoms.h "Param smoothing", kernels_ramp.cpp).
// VS.47: how long a ramp is: a lane that moves is heard a call late, a jump takes 20 ms although the lane moves on, no ramp gets more than
// twice as steep as the one before it or goes past its input; and what is heard of steps, on a gain and on a filter's cutoff.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <numbers>
#include <random>
#include <string>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/denormal_guard.h"
#include "pq/dsp/atom_state.h"
#include "pq/dsp/atoms.h"

using namespace pq::dsp;

namespace {

struct Ramp {
  uint32_t lanes;
  float frames;
  pq::AlignedBuffer<float> state{sizeof(ParamRampState) / 4};
  explicit Ramp(uint32_t l, float f) : lanes(l), frames(f) {
    StateInit init;
    init.lanes = l;
    initState(Atom::ParamRamp, state.data(), init);
  }
  ParamRampState& st() { return *reinterpret_cast<ParamRampState*>(state.data()); }
  // One call over `n` frames with lane values x (lanes 8: per lane; 1: x[0]); returns whether it wrote `out`.
  bool run(const float* x8, uint32_t n, std::vector<float>& out) {
    alignas(32) float xs[8], fr[8];
    for (int l = 0; l < 8; ++l) xs[l] = x8[l], fr[l] = frames;
    out.assign(static_cast<size_t>(n) * lanes, -123.0f);
    const float* in[2] = {xs, fr};
    float* outs[1] = {out.data()};
    KernelArgs a;
    a.in = in;
    a.out = outs;
    a.state = state.data();
    a.frames = n;
    a.numIn = 2;
    a.numOut = 1;
    a.splMask = 3;
    KernelFn f = findKernel(Atom::ParamRamp, lanes, 3);
    REQUIRE(f != nullptr);
    CHECK(pq::alloc_trap::countRtViolations([&] { f(a); }) == 0);
    return st().active != 0;
  }
  bool run1(float x, uint32_t n, std::vector<float>& out) {
    const float x8[8] = {x, x, x, x, x, x, x, x};
    return run(x8, n, out);
  }
  // … with the value in every frame, whether it wrote them or rests.
  void values(float x, uint32_t n, std::vector<float>& out) {
    if (!run1(x, n, out)) paramRampHold(state.data(), out.data(), n, 1);
  }
};

constexpr double kRate = 48000.0;

// What is heard of a sound above 8 kHz: the loudest 21 ms of it, dB of a sine of height 1 (8 poles: a tone of 1 kHz is 144 dB down).
double above8k(const std::vector<double>& x) {
  std::vector<double> y = x;
  const double w = std::tan(std::numbers::pi * 8000.0 / kRate);
  for (const double qf : {0.50979558, 0.60134489, 0.89997622, 2.56291545}) {  // Butterworth's, of eight poles
    const double norm = 1.0 / (1.0 + w / qf + w * w), a1 = 2.0 * (w * w - 1.0) * norm, a2 = (1.0 - w / qf + w * w) * norm;
    double x1 = 0.0, x2 = 0.0, y1 = 0.0, y2 = 0.0;
    for (double& v : y) {
      const double o = norm * (v - 2.0 * x1 + x2) - a1 * y1 - a2 * y2;
      x2 = x1, x1 = v, y2 = y1, y1 = o, v = o;
    }
  }
  constexpr size_t kWindow = 1024;
  double sum = 0.0, most = 1e-30;
  for (size_t t = kWindow; t < y.size(); ++t) {  // (the first window: the filter's own beginning)
    sum += y[t] * y[t];
    if (t >= 2 * kWindow) sum -= y[t - kWindow] * y[t - kWindow];
    most = std::max(most, sum);
  }
  return 10.0 * std::log10(2.0 * most / kWindow);
}

// A param's value at a time in seconds, as the engine reads it at the start of a block.
using Input = std::function<double(double)>;

// A tone times the param; and a tone through a Low Pass of two stages whose cutoff it is (0 … 1: 100 Hz … 10 kHz), the tone in the middle.
double gainSteps(const Input& in, uint32_t block, double toneHz, double seconds) {
  Ramp r(1, 960.0f);
  std::vector<float> g;
  std::vector<double> y;
  for (uint32_t t0 = 0; t0 < static_cast<uint32_t>(seconds * kRate); t0 += block) {
    r.values(static_cast<float>(in(t0 / kRate)), block, g);
    for (uint32_t t = 0; t < block; ++t) y.push_back(static_cast<double>(g[t]) * std::cos(2.0 * std::numbers::pi * toneHz * (t0 + t) / kRate));
  }
  return above8k(y);
}
double cutoffSteps(const Input& in, uint32_t block, double toneHz, double seconds) {
  Ramp r(1, 960.0f);
  StateInit init;
  init.lanes = 1;
  init.sampleRate = kRate;
  pq::AlignedBuffer<float> state{sizeof(SvfState) / sizeof(float)}, x{block}, out{block}, ctl{block};
  initState(Atom::Svf, state.data(), init);
  std::vector<float> hz;
  std::vector<double> y;
  alignas(32) float rest[6][8];
  for (int l = 0; l < 8; ++l) rest[1][l] = 0.7071f, rest[2][l] = 1.0f, rest[3][l] = 0.0f, rest[4][l] = 2.0f, rest[5][l] = 0.0f;
  for (uint32_t t0 = 0; t0 < static_cast<uint32_t>(seconds * kRate); t0 += block) {
    const float cutoff = static_cast<float>(100.0 * std::pow(100.0, in(t0 / kRate)));
    const bool moves = r.run1(cutoff, block, hz);
    std::copy(hz.begin(), hz.end(), ctl.data());
    std::fill_n(rest[0], 8, cutoff);
    for (uint32_t t = 0; t < block; ++t) x[t] = static_cast<float>(std::sin(2.0 * std::numbers::pi * std::fmod(toneHz * (t0 + t) / kRate, 1.0)));
    const float* inputs[7] = {x.data(), moves ? ctl.data() : rest[0], rest[1], rest[2], rest[3], rest[4], rest[5]};
    float* outs[1] = {out.data()};
    KernelArgs a{inputs, outs, state.data(), nullptr, block, 7, 1, moves ? 0x7Cu : 0x7Eu};
    a.laneMask = 1;
    findKernel(Atom::Svf, 1, a.splMask)(a);
    for (uint32_t t = 0; t < block; ++t) y.push_back(out[t]);
  }
  return above8k(y);
}

// A hand on a knob or a controller: a new value every 5 to 20 ms, unevenly. `way`: where the hand is.
Input hand(uint32_t seed, const std::function<double(double)>& way, double steps = 0.0) {
  std::mt19937 rng(seed);
  std::uniform_real_distribution<double> gap(0.005, 0.020);
  auto times = std::make_shared<std::vector<double>>();
  for (double t = 0.0; t < 10.0; t += gap(rng)) times->push_back(t);
  return [=](double t) {
    const double v = std::clamp(way(*std::prev(std::upper_bound(times->begin(), times->end(), t))), 0.0, 1.0);
    return steps > 0.0 ? std::round(v * steps) / steps : v;
  };
}

}  // namespace

TEST_CASE("param_ramp: starts at its input, ramps linearly to a change, restarts from where it is, settles exactly") {
  Ramp r(1, 100.0f);
  std::vector<float> out;
  CHECK_FALSE(r.run1(0.5f, 64, out));  // first call: starts there, nothing written
  CHECK(out[0] == -123.0f);
  CHECK_FALSE(r.run1(0.5f, 64, out));  // resting
  CHECK(r.run1(1.5f, 64, out));        // a step of 1 over 100 frames
  for (uint32_t k = 0; k < 64; ++k) CHECK(out[k] == doctest::Approx(0.5 + (k + 1) / 100.0).epsilon(1e-6));
  // A new target at frame 64 of the ramp: from where it is (1.14) to −1 over 100 frames, continuous.
  const float where = out[63];
  CHECK(r.run1(-1.0f, 64, out));
  CHECK(out[0] == doctest::Approx(where + (-1.0 - where) / 100.0).epsilon(1e-5));
  CHECK(r.run1(-1.0f, 64, out));  // still moving (36 frames left), then exactly the target
  for (uint32_t k = 36; k < 64; ++k) CHECK(out[k] == -1.0f);
  CHECK(out[35] == -1.0f);
  CHECK_FALSE(r.run1(-1.0f, 64, out));  // settled
  // +0 → −0 is a change of bits but no distance: a jump (nothing to ramp), never a NaN ramp.
  Ramp z(1, 100.0f);
  CHECK_FALSE(z.run1(0.0f, 8, out));
  CHECK_FALSE(z.run1(-0.0f, 8, out));
  CHECK(std::signbit(z.st().target[0]));
  // Non-finite values jump; a finite value after them jumps too (no ramp from infinity).
  CHECK_FALSE(z.run1(std::numeric_limits<float>::infinity(), 8, out));
  CHECK_FALSE(z.run1(2.0f, 8, out));
  CHECK(z.st().target[0] == 2.0f);
}

TEST_CASE("param_ramp: 8 lanes ramp independently; a lane reset starts at its value; hold writes the values") {
  Ramp r(8, 10.0f);
  std::vector<float> out;
  float x[8] = {0, 1, 2, 3, 4, 5, 6, 7};
  CHECK_FALSE(r.run(x, 16, out));
  x[3] = 13.0f;  // one lane moves
  CHECK(r.run(x, 16, out));
  for (uint32_t k = 0; k < 16; ++k)
    for (uint32_t l = 0; l < 8; ++l) {
      const float want = l == 3 ? (k + 1 < 10 ? 3.0f + (k + 1) : 13.0f) : static_cast<float>(l);
      CHECK(out[k * 8 + l] == doctest::Approx(want).epsilon(1e-6));
    }
  // A voice's lane reset (pq/engine/voices.h: the PerLane words back to StateInit) starts that lane at its new value.
  const LaneStateInfo li = laneStateInfo(Atom::ParamRamp);
  REQUIRE(li.kind == LaneState::PerLane);
  CHECK(li.perLaneBytes == offsetof(ParamRampState, active));
  for (uint32_t off = 0; off < li.perLaneBytes; off += 32) reinterpret_cast<float*>(r.state.data())[off / 4 + 5] = 0.0f;
  x[5] = 50.0f;
  CHECK_FALSE(r.run(x, 16, out));
  CHECK(r.st().target[5] == 50.0f);
  std::vector<float> held(16 * 8, 0.0f);
  paramRampHold(r.state.data(), held.data(), 16, 8);
  for (uint32_t k = 0; k < 16; ++k)
    for (uint32_t l = 0; l < 8; ++l) CHECK(held[k * 8 + l] == x[l]);
}

TEST_CASE("param_ramp: any split of a block into calls gives the same bits (1 and 8 lanes)") {
  for (uint32_t lanes : {1u, 8u}) {
    Ramp a(lanes, 960.0f), b(lanes, 960.0f);
    std::vector<float> oa, ob, ca, cb;
    const float v0[8] = {0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f, 0.7f, 0.8f};
    const float v1[8] = {1.1f, -0.2f, 3.3f, 0.4f, -5.5f, 0.6f, 7.7f, 0.0f};
    a.run(v0, 64, oa);
    b.run(v0, 64, ob);
    for (int blk = 0; blk < 20; ++blk) {
      const float* v = blk < 3 ? v0 : v1;
      a.run(v, 64, oa);
      ca.insert(ca.end(), oa.begin(), oa.end());
      for (uint32_t n : {7u, 25u, 32u}) {  // 64 = 7 + 25 + 32
        if (b.run(v, n, ob)) cb.insert(cb.end(), ob.begin(), ob.end());
        else cb.insert(cb.end(), static_cast<size_t>(n) * lanes, -123.0f);
        v = blk < 3 ? v0 : v1;
      }
      if (!a.st().active) std::fill(ca.end() - static_cast<long>(64 * lanes), ca.end(), -123.0f);
    }
    REQUIRE(ca.size() == cb.size());
    // Where both wrote, the same bits (a call that rests after an earlier part of the block moved writes nothing).
    for (size_t i = 0; i < ca.size(); ++i)
      if (ca[i] != -123.0f && cb[i] != -123.0f) CHECK(std::memcmp(&ca[i], &cb[i], 4) == 0);
  }
}

TEST_CASE("param_ramp (VS.47): a lane that moves is heard one call late, and a jump is on it after 20 ms although it moves on") {
  for (const uint32_t n : {64u, 256u}) {
    CAPTURE(n);
    Ramp r(1, 960.0f);
    std::vector<float> out;
    // Rests at 1, moves by 0.01 a call; jumps by 5 in call 60 and moves on.
    const auto lane = [&](int c) { return 1.0f + 0.01f * static_cast<float>(std::max(0, c - 10)) + (c >= 60 ? 5.0f : 0.0f); };
    // On it for good: a movement out of a rest after 20 ms and what the slope's bound adds (21 ms at 64 frames a call, 27 at 256), a jump in
    // the call in which its 20 ms end.
    const int from = 10 + static_cast<int>(1280 / n) + 1, after = 60 + static_cast<int>((960 + n - 1) / n);
    for (int c = 0; c < 120; ++c) {
      r.values(lane(c), n, out);
      CAPTURE(c);
      if ((c < from || c >= 60) && c < after) continue;
      const float before = lane(c - 1);
      bool line = out[n - 1] == lane(c);
      for (uint32_t k = 0; k < n; ++k) line = line && std::fabs(out[k] - (before + (lane(c) - before) * static_cast<float>(k + 1) / static_cast<float>(n))) < 2e-6f;
      CHECK(line);
    }
    // The jump is one ramp, no steeper than a jump of a lane that stands but for what the lane does meanwhile: 5 in 20 ms, and
    // what the lane gains until the ramp is on it falls into its last stretch.
    Ramp j(1, 960.0f);
    float was = lane(50), steepest = 0.0f;
    for (int c = 50; c < 80; ++c) {
      j.values(lane(c), n, out);
      for (const float v : out) steepest = std::max(steepest, std::fabs(v - was)), was = v;
    }
    CHECK(steepest < 1.12f * 5.0f / 960.0f);
  }
}

TEST_CASE("param_ramp (VS.47): a lane that goes to and fro is followed round its corners, wherever between two calls they fall") {
  // Before a corner and after it the lane may have nearly the same value: that does not make it one that stands.
  for (const float half : {17.3f, 23.45f, 37.51f, 46.875f}) {  // calls from corner to corner
    CAPTURE(half);
    const auto lane = [half](int c) {
      const float turn = std::fmod(static_cast<float>(c) / half, 2.0f);
      return 0.02f * half * (turn < 1.0f ? turn : 2.0f - turn);
    };
    Ramp r(1, 960.0f);
    std::vector<float> out;
    int off = 0, corners = 0;
    for (int c = 0; c < 400; ++c) {
      r.values(lane(c), 64, out);
      if (c < 16) continue;
      corners += std::fmod(static_cast<float>(c) / half, 1.0f) < 1.0f / half ? 1 : 0;
      off += std::fabs(out[63] - lane(c)) < 1e-5f ? 0 : 1;
    }
    CHECK(corners >= 8);
    // (46.875: every fourth corner lies just in the middle, the two values are the same and the next change is one after a rest: 20 ms.)
    CHECK(off <= (half == 46.875f ? 16 * (corners / 4 + 1) : 0));
  }
}

TEST_CASE("param_ramp (VS.47): no ramp goes past its input, jumps, or gets more than twice as steep, whatever the input and the calls") {
  // The calls of a block that is cut short by a loop's wrap or another lane's step are 1 to 63 frames long.
  std::mt19937 rng(47);
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  for (int song = 0; song < 40; ++song) {
    CAPTURE(song);
    Ramp a(1, 960.0f), b(8, 960.0f);
    std::vector<float> one, eight;
    float lane = u(rng), slope = 0.0f, was = lane, steep = 0.0f;
    a.values(lane, 64, one);
    const float first[8] = {lane, lane, lane, lane, lane, lane, lane, lane};
    b.run(first, 64, eight);
    bool moved = false;
    for (int c = 0; c < 400; ++c) {
      if (rng() % 12 == 0) slope = rng() % 3 == 0 ? 0.0f : 0.05f * u(rng) * u(rng);
      if (rng() % 40 == 0) lane = u(rng);
      const float before = lane;
      lane += slope;
      const uint32_t n = rng() % 5 == 0 ? 1 + rng() % 63 : rng() % 7 == 0 ? 256 : 64;
      const bool changed = lane != a.st().target[0], ramps = a.run1(lane, n, one);
      if (!ramps) paramRampHold(a.state.data(), one.data(), n, 1);
      const float lo = std::min(was, lane) - 1e-6f, hi = std::max(was, lane) + 1e-6f;
      float most = 0.0f;
      bool within = true;
      for (uint32_t k = 0; k < n; ++k) {
        within = within && one[k] >= lo && one[k] <= hi;
        most = std::max(most, std::fabs(one[k] - (k == 0 ? was : one[k - 1])));
      }
      CAPTURE(c); CAPTURE(n); CAPTURE(before); CAPTURE(steep);
      CHECK(within);
      // (2e-6: what the rounding of values around 1 adds to a step.)
      if (changed) CHECK(most <= std::max(moved ? 2.0f * steep : 0.0f, std::fabs(lane - was) / 960.0f) * 1.001f + 2e-6f);
      steep = ramps && changed ? std::max(std::fabs(a.st().inc[0]), moved ? 0.6f * steep : 0.0f) : 0.0f;  // (how steep it was lately)
      moved = changed;
      was = one[n - 1];
      // Eight lanes at once: the same bits in this one, whatever the others do.
      const float x8[8] = {u(rng), u(rng), u(rng), lane, 0.0f, u(rng), 1.0f, u(rng)};
      if (!b.run(x8, n, eight)) paramRampHold(b.state.data(), eight.data(), n, 8);
      bool same = true;
      for (uint32_t k = 0; k < n; ++k) same = same && std::memcmp(&eight[k * 8 + 3], &one[k], 4) == 0;
      CHECK(same);
    }
  }
}

TEST_CASE("param_ramp (VS.47): no steps are heard of lanes and of a hand on a knob, on a gain and on a filter's cutoff") {
  pq::DenormalGuard denormals;
  struct Case {
    std::string name;
    Input in;
    uint32_t block;
  };
  std::vector<Case> cases;
  // Lanes: a value every 64 frames.
  cases.push_back({"a square, twice a second", [](double t) { return std::fmod(2.0 * t, 1.0) < 0.5 ? 1.0 : 0.0; }, 64});
  cases.push_back({"a gate, 8 a second, edges of 5 ms", [](double t) { const double p = std::fmod(8.0 * t, 1.0) / 8.0; return std::clamp(std::min(p, 0.0625 - p) / 0.005, 0.0, 1.0); }, 64});
  cases.push_back({"a saw, 8 a second", [](double t) { return 1.0 - std::fmod(8.0 * t, 1.0); }, 64});
  cases.push_back({"a sine, 5 a second", [](double t) { return 0.5 + 0.5 * std::sin(2.0 * std::numbers::pi * 5.0 * t); }, 64});
  // A hand: a value every 5 to 20 ms, read once a block. Live that is 256 frames; 64 when something else in the song is automated.
  for (const uint32_t block : {64u, 256u}) {
    const std::string at = ", block " + std::to_string(block);
    for (uint32_t seed = 1; seed <= 3; ++seed) {
      const std::string s = at + ", " + std::to_string(seed);
      cases.push_back({"a knob turned to and fro" + s, hand(seed, [](double t) { return 0.5 + 0.5 * std::sin(2.0 * std::numbers::pi * 0.7 * t); }), block});
      cases.push_back({"a knob turned fast" + s, hand(seed, [](double t) { return 0.5 + 0.5 * std::sin(2.0 * std::numbers::pi * 3.0 * t); }), block});
      cases.push_back({"a controller of 128 steps" + s, hand(seed, [](double t) { return 0.5 + 0.5 * std::sin(2.0 * std::numbers::pi * 1.0 * t); }, 127.0), block});
      cases.push_back({"a hand that shakes" + s, hand(seed, [seed](double t) { return 0.5 + 0.3 * std::sin(2.0 * std::numbers::pi * 0.7 * t) + 0.08 * std::sin(977.0 * t * seed); }), block});
      cases.push_back({"thrown about" + s, hand(seed, [seed](double t) { return 0.5 + 0.5 * std::sin(7919.0 * t * seed); }), block});
    }
  }
  double worst[2] = {-300.0, -300.0};
  for (const Case& c : cases) {
    const double gain = std::max(gainSteps(c.in, c.block, 110.0, 3.0), gainSteps(c.in, c.block, 1000.0, 3.0)), cutoff = cutoffSteps(c.in, c.block, 1000.0, 3.0);
    CAPTURE(c.name);
    CHECK(gain < -80.0);
    CHECK(cutoff < -80.0);
    worst[0] = std::max(worst[0], gain), worst[1] = std::max(worst[1], cutoff);
    MESSAGE(c.name << ": gain " << gain << " dB, cutoff " << cutoff << " dB");
  }
  MESSAGE("the worst: gain " << worst[0] << " dB, cutoff " << worst[1] << " dB");
}
