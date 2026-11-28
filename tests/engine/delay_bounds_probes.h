#pragma once

// Tests only (FD.1): tests/engine/patches/delay_bounds.pqp on one backend — the interpreter (test_interpreter.cpp) or
// the JIT (test_jit.cpp). Each patch is a feedback loop whose sub-block comes from the interval analysis of a delay
// time and the cut choice (pq/graph/schedule.h "Loop"). A bound that is too long makes a tap read a frame its
// sub-block has not written yet, and then the output depends on the block size: at block 1 every loop runs one frame
// at a time (the per-sample schedule), so the same bits at blocks 1, 37, 64 and 1024 is the comparison with it.
// Both param sets: the defaults (every time at its range minimum: the tap exactly as old as the bound) and set 1.
// FadeTap (delay_fade, the Delay Tap's glided read) runs with MOVING params — time and mode step every 2048 frames,
// so the read head glides and crossfades inside sub-blocks and the param ramps run — against the per-sample schedule
// of the same patch (ScheduleOptions::maxLoopSubBlock = 1) at the same block size.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "interp_harness.h"
#include "liveness_probes.h"

namespace delay_bounds_probes {

using namespace interp_test;

inline const std::vector<Compiled>& probes() {
  static const std::vector<Compiled> all = [] {
    std::vector<std::string> skipped;
    auto v = compileFile(patchesDir() / "delay_bounds.pqp", 48000.0, skipped);
    REQUIRE(skipped.empty());
    return v;
  }();
  return all;
}

inline std::vector<uint32_t> loopSubs(const Compiled& c) {  // ascending
  std::vector<uint32_t> subs;
  for (const Region& r : c.sched.regions)
    if (r.kind == RegionKind::Loop) subs.push_back(r.subBlock);
  std::sort(subs.begin(), subs.end());
  return subs;
}

inline InterpRun run(const Compiled& c, int paramSet, uint32_t frames, uint32_t block, const ImageBuilder& b) {
  const Setup st(c, 0, paramSet);
  InterpRun r = runInterp(st, frames, block, 1024, b);
  REQUIRE_MESSAGE(r.error.empty(), c.name << ": " << r.error);
  CHECK(r.rtViolations == 0);  // RtScope around every process()
  return r;
}

inline Compiled compileWith(const std::string& text, ScheduleOptions so) {
  ParseResult pr = parseDetailed(text, "test.pqp");
  REQUIRE(pr.ok());
  PatchLibrary lib;
  lib.add(pr.file);
  InferOptions io;
  io.library = &lib;
  auto inf = infer(pr.file.patches[0], io);
  REQUIRE(inf.ok());
  OptimiseOptions oo;
  oo.sampleRate = 48000.0;
  auto opt = optimise(std::move(inf.value()), oo);
  REQUIRE(opt.ok());
  so.sampleRate = 48000.0;
  auto s = schedule(opt.value(), so);
  REQUIRE_MESSAGE(s.ok(), (s.ok() ? std::string() : s.error().message));
  Compiled c;
  c.name = pr.file.patches[0].name();
  c.typed = std::move(opt.value());
  c.sched = std::move(s.value());
  return c;
}

inline const char* const kFadeTap = R"(patch FadeTap {
  param time = 3.01ms [3.01ms..50ms]
  param sync = 0.5 [0..1]
  param mode = 0 [0..1]
  param glide = 0 [0..1]
  out y : audio
  src = noise() * 0.1
  synced = min(max(sync * 20ms, 5ms), 50ms)
  d = delay_fade(src + 0.6 * d, lerp(time, synced, mode), 100ms, 30ms, glide)
  y = d
}
)";

// FadeTap, sub-blocked against per sample, params stepping every 2048 frames (a multiple of every block size used, so
// each frame reads the same params whatever the block).
inline void checkFade(const ImageBuilder& b) {
  constexpr uint32_t kFrames = 2048 * 12;
  const Compiled sub = compileWith(kFadeTap, {});
  ScheduleOptions per;
  per.maxLoopSubBlock = 1;
  const Compiled ref = compileWith(kFadeTap, per);
  CHECK(loopSubs(sub) == std::vector<uint32_t>{143});  // 3.01 ms = 144.48 samples (lerp's allowance is 0.002): cubic 144 − 1
  CHECK(loopSubs(ref) == std::vector<uint32_t>{1});
  auto run = [&](const Compiled& c, uint32_t block) {
    Setup st(c, 0, 0);
    st.paramAt = [&c](uint32_t, const ParamSlot& info, uint64_t t0, float base) {
      const std::string& name = c.typed.patch.nodeName(info.node);
      const uint64_t seg = t0 / 2048;
      // time: the floor (a fractional delay: the newest tap, exactly a sub-block old, has weight), a jump up (more than an octave: a crossfade when glide is 1), small moves (glides), back down.
      static constexpr float kTimes[] = {0.00301f, 0.00301f, 0.0304f, 0.0333f, 0.00407f, 0.00353f, 0.00301f, 0.0123f, 0.00301f, 0.05f, 0.00301f, 0.00301f};
      if (name == "time") return kTimes[seg % 12];
      if (name == "mode") return seg == 5 || seg == 6 ? 1.0f : seg == 7 ? 0.5f : 0.0f;
      if (name == "sync") return seg % 2 ? 0.2f : 0.9f;
      if (name == "glide") return seg >= 6 ? 1.0f : 0.0f;
      return base;
    };
    InterpRun r = runInterp(st, kFrames, block, 1024, b);
    REQUIRE_MESSAGE(r.error.empty(), r.error);
    CHECK(r.rtViolations == 0);
    return r;
  };
  for (uint32_t block : {64u, 1024u, 256u}) {
    INFO("FadeTap block " << block);
    const InterpRun want = run(ref, block), got = run(sub, block);
    double energy = 0;
    for (const auto& [k, x] : want.streams)
      for (double v : x) energy += v * v;
    CHECK(energy > 1e-3);
    CHECK(liveness_probes::bitEqual(want.streams, got.streams));
  }
}

inline void check(const ImageBuilder& b) {
  checkFade(b);
  constexpr uint32_t kFrames = 8192;
  // The schedules under test: sub-blocks from the shortest main tap (3.1 ms = 148.8 samples); the modulated 4 ms tap
  // (190.08, cubic ⌊d⌋ − 1); lerp's low end, 3 ms less its rounding allowance (143.998, cubic); the 2 ms ring, and the
  // allpass tap's own loop (48.504: ⌊d⌋); the 2.5 ms lane.
  const std::vector<std::pair<std::string, std::vector<uint32_t>>> want = {
      {"FdnPack8", {148}}, {"Fdn8", {148}}, {"ModTap", {189}}, {"LerpTap", {142}}, {"ShortLong", {48, 96}}, {"PerLane", {120}},
      {"WholeTap", {125}}};  // FD.6: delay_whole ⌊124.8 + 0.5⌋
  REQUIRE(probes().size() == want.size());
  for (const auto& [name, sub] : want) {
    const Compiled& c = liveness_probes::probe(probes(), name);
    INFO(name);
    CHECK(loopSubs(c) == sub);
    for (int paramSet : {0, 1}) {
      INFO("param set " << paramSet);
      const InterpRun r1 = run(c, paramSet, kFrames, 1, b);
      double energy = 0;
      for (const auto& [k, x] : r1.streams)
        for (double v : x) energy += v * v;
      CHECK(energy > 1e-3);  // it sounds (the loop feeds back)
      for (uint32_t block : {37u, 64u, 1024u}) {
        INFO("block " << block);
        CHECK(liveness_probes::bitEqual(r1.streams, run(c, paramSet, kFrames, block, b).streams));
      }
    }
  }
}

// ---- FD.1b: run-time bounds (pq/graph/schedule.h "Run-time bounds") ----------------------------------------------
// Loops through delay lines whose time has no compile-time floor (a knob that reaches 0, a tempo-synced time): the
// loop asks each cut line for its tap age while it runs. Every case renders bit for bit what the per-sample schedule
// of the same patch renders (ScheduleOptions::maxLoopSubBlock = 1), at blocks 1 / 37 / 64 / 1024, while its params
// (and the tempo) move.

// The stock Delay Tap's circuit (doc::delayTapBlocks): delay_fade at lerp(Time, synced, Mode) with Time 0 … 2 s and a
// sync time that divides by the tempo; Glide 1 crossfades, 0 repitches.
inline const char* const kRtTap = R"(patch RtTap {
  param time = 250ms [0s..2s]
  param beats = 0.5 [0.0104..6]
  param mode = 0 [0..1]
  param glide = 1 [0..1]
  param fb = 0.6 [0..0.95]
  out y : audio
  src = noise() * 0.1
  synced = min(beats * 60 / transport.bpm, 2)
  d = delay_fade(src + fb * d, lerp(time, synced, mode), 2s, 30ms, glide)
  y = d
}
)";

// The same with a slow modulator on the time (an audio-rate time, computed before the loop).
inline const char* const kRtMod = R"(patch RtMod {
  param time = 20ms [0s..2s]
  param glide = 1 [0..1]
  out y : audio
  src = noise() * 0.1
  d = delay_fade(src + 0.6 * d, time * (1 + 0.01 * sine_hz(3)), 2s, 30ms, glide)
  y = d
}
)";

// The plain read kernels on a knob that reaches 0 (their time is a param ramp's block while the knob moves).
inline const char* const kRtPlain = R"(patch RtPlain {
  param time = 5ms [0s..1s]
  out y : audio ch(3)
  src = noise() * 0.1
  a = delay(src + 0.6 * a, time, 1s)
  b = delay_cubic(src + 0.6 * b, time * 1.37, 1s)
  c = delay_allpass(src + 0.6 * c, time * 0.61, 1s)
  y = (a, b, c)
}
)";

// An 8-lane FDN of glided taps: per-lane times (a Spread) scaled by a Size that reaches 0, an unnormalised Hadamard
// and a short per-lane stage delay behind it (a Matrix with stages: fused inside the sub-block, the taps are the cuts).
inline const char* const kRtFdn = R"(patch RtFdn8 {
  param g = 0.45 [0..0.5]
  param size = 1 [0..2]
  param glide = 1 [0..1]
  out y : audio stereo
  src = noise() * 0.1
  d = delay_fade((m0, m1, m2, m3, m4, m5, m6, m7), (3.1ms, 3.7ms, 4.3ms, 5.3ms, 5.9ms, 6.1ms, 7.1ms, 7.9ms) * size, 50ms, 5ms, glide)
  a0 = d[0] + d[1]
  a1 = d[0] - d[1]
  a2 = d[2] + d[3]
  a3 = d[2] - d[3]
  a4 = d[4] + d[5]
  a5 = d[4] - d[5]
  a6 = d[6] + d[7]
  a7 = d[6] - d[7]
  b0 = a0 + a2
  b1 = a1 + a3
  b2 = a0 - a2
  b3 = a1 - a3
  b4 = a4 + a6
  b5 = a5 + a7
  b6 = a4 - a6
  b7 = a5 - a7
  c0 = b0 + b4
  c1 = b1 + b5
  c2 = b2 + b6
  c3 = b3 + b7
  c4 = b0 - b4
  c5 = b1 - b5
  c6 = b2 - b6
  c7 = b3 - b7
  st = delay((c0, c1, c2, c3, c4, c5, c6, c7), (0.1ms, 0.15ms, 0.2ms, 0.22ms, 0.27ms, 0.3ms, 0.35ms, 0.4ms), 2ms)
  k = g * 0.35355339
  m0 = src + st[0] * k
  m1 = src + st[1] * k
  m2 = src + st[2] * k
  m3 = src + st[3] * k
  m4 = src + st[4] * k
  m5 = src + st[5] * k
  m6 = src + st[6] * k
  m7 = src + st[7] * k
  y = (d[0] + d[2] + d[4] + d[6], d[1] + d[3] + d[5] + d[7])
}
)";

// What generated code treats differently in the loop's two forms (pq/jit/codegen.h): a smoothed gain (the feedback
// amount: inline with its prologue, and its g a param ramp's block while the knob moves), a z1 that is not a cut (an
// FIR in the feedback: inline frame by frame, a kernel call in slices) and an exact transcendental.
inline const char* const kRtRich = R"(patch RtRich {
  param time = 5ms [0s..1s]
  param fb = 0.6 [0..0.95]
  out y : audio
  src = noise() * 0.1
  d = delay_fade(src + gain(f, fb, 5ms), time, 1s, 30ms, 1)
  f = tanh(d + 0.5 * z1(d))
  y = f
}
)";

// The loop inside an oversampled region: its frames, the tap's age and the time are counted at 2 × the rate.
inline const char* const kRtOver = R"(patch RtOver {
  param time = 1ms [0s..1s]
  out y : audio
  src = noise() * 0.1
  oversample(2) {
    d = delay_fade(src + 0.6 * d, time, 1s, 30ms, 1)
    y = d
  }
}
)";

struct RtCase {
  std::string name;
  const char* text = nullptr;
  uint32_t frames = 0;
  uint32_t bounds = 0;  // delay lines the loop asks
  // The value of param `name` for the block starting at t0 (NaN: its default).
  std::function<float(const std::string& name, uint64_t t0)> param;
  std::function<double(uint64_t t0)> bpm;
};

inline const std::vector<RtCase>& rtCases() {
  static const std::vector<RtCase> all = [] {
    constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();
    std::vector<RtCase> v;
    constexpr uint32_t kSeg = 2048;
    // Time steps: at rest, short (3.01 ms: several sub-blocks per block), 0 (the 1-sample tap), sub-slice ages, a
    // jump up (a crossfade), a small move (a glide), back; then the same in Repitch.
    static constexpr float kTimes[] = {0.25f, 0.25f, 0.00301f, 0.0f, 0.0f, 0.5f, 0.48f, 0.02f, 0.0001f, 0.25f, 0.26f, 0.0004f, 1.9f, 0.031f};
    v.push_back({"tap: time steps, Crossfade", kRtTap, kSeg * 14, 1, [](const std::string& n, uint64_t t0) {
                   return n == "time" ? kTimes[(t0 / kSeg) % 14] : kNaN;
                 }, {}});
    v.push_back({"tap: time steps, Repitch", kRtTap, kSeg * 14, 1, [](const std::string& n, uint64_t t0) {
                   return n == "time" ? kTimes[(t0 / kSeg) % 14] : n == "glide" ? 0.0f : kNaN;
                 }, {}});
    // Mode switches (ms ↔ sync), sync steps and a Glide switch in the middle of what they started.
    v.push_back({"tap: mode switch, sync steps, glide switch", kRtTap, kSeg * 14, 1, [](const std::string& n, uint64_t t0) {
                   const uint64_t seg = t0 / kSeg, half = t0 / (kSeg / 2);
                   static constexpr float kBeats[] = {0.5f, 0.5f, 0.25f, 1.0f, 0.0104f, 0.0104f, 1.5f, 1.0f / 3.0f, 0.5f, 6.0f, 0.0625f, 0.5f, 0.5f, 0.5f};
                   if (n == "mode") return seg >= 1 && seg <= 11 ? 1.0f : seg == 12 ? 0.5f : 0.0f;
                   if (n == "beats") return kBeats[seg % 14];
                   if (n == "time") return seg >= 12 ? 0.004f : 0.3f;
                   if (n == "glide") return half % 5 < 3 ? 1.0f : 0.0f;
                   return kNaN;
                 }, {}});
    // Sync mode under a tempo change: steps and a slide, every block.
    v.push_back({"tap: sync mode, the tempo moves", kRtTap, kSeg * 12, 1, [](const std::string& n, uint64_t) {
                   return n == "mode" ? 1.0f : n == "beats" ? 0.125f : kNaN;
                 }, [](uint64_t t0) {
                   const uint64_t seg = t0 / kSeg;
                   if (seg < 2) return 120.0;
                   if (seg < 4) return 90.0;
                   if (seg < 6) return 174.0;
                   if (seg < 9) return 174.0 - 100.0 * static_cast<double>(t0 - 6 * kSeg) / (3.0 * kSeg);  // a slide
                   return seg < 10 ? 999.0 : 60.0;
                 }});
    // Time swept from 500 ms down to 0 (held) and back, a new value every block; both glide modes.
    auto sweep = [](uint64_t t0) {
      const double x = std::fabs(1.0 - 2.0 * static_cast<double>(t0) / (kSeg * 16.0));  // 1 → 0 → 1
      return static_cast<float>(0.5 * std::max(0.0, (x - 0.15) / 0.85));
    };
    v.push_back({"tap: time swept 500 ms → 0 → 500 ms, Crossfade", kRtTap, kSeg * 16, 1,
                 [sweep](const std::string& n, uint64_t t0) { return n == "time" ? sweep(t0) : kNaN; }, {}});
    v.push_back({"tap: time swept 500 ms → 0 → 500 ms, Repitch", kRtTap, kSeg * 16, 1,
                 [sweep](const std::string& n, uint64_t t0) { return n == "time" ? sweep(t0) : n == "glide" ? 0.0f : kNaN; }, {}});
    // A slow modulator on the time: an audio-rate time. Crossfade (the read follows it) and Repitch (per sample while
    // it moves: no bound).
    static constexpr float kModTimes[] = {0.02f, 0.02f, 0.25f, 0.0f, 0.004f, 0.02f, 0.0005f, 0.1f};
    v.push_back({"modulated tap, Crossfade", kRtMod, kSeg * 8, 1, [](const std::string& n, uint64_t t0) {
                   return n == "time" ? kModTimes[(t0 / kSeg) % 8] : kNaN;
                 }, {}});
    v.push_back({"modulated tap, Repitch", kRtMod, kSeg * 8, 1, [](const std::string& n, uint64_t t0) {
                   return n == "time" ? kModTimes[(t0 / kSeg) % 8] : n == "glide" ? 0.0f : kNaN;
                 }, {}});
    // The plain read kernels (their time ramps for 20 ms after each step).
    static constexpr float kPlain[] = {0.005f, 0.005f, 0.0f, 0.25f, 0.0002f, 0.02f, 0.021f, 0.9f};
    v.push_back({"plain delay lines on a knob", kRtPlain, kSeg * 8, 3, [](const std::string& n, uint64_t t0) {
                   return n == "time" ? kPlain[(t0 / kSeg) % 8] : kNaN;
                 }, {}});
    // A smoothed gain, a fused z1 and tanh in the loop; the feedback knob moves too (at other times than the tap).
    static constexpr float kFb[] = {0.6f, 0.3f, 0.9f, 0.9f, 0.0f, 0.8f, 0.6f, 0.6f, 0.2f, 0.7f, 0.7f, 0.5f, 0.6f, 0.6f, 0.1f, 0.6f};
    v.push_back({"gain, z1 and tanh in the loop", kRtRich, kSeg * 8, 1, [](const std::string& n, uint64_t t0) {
                   return n == "time" ? kPlain[(t0 / kSeg) % 8] : n == "fb" ? kFb[(t0 / (kSeg / 2)) % 16] : kNaN;
                 }, {}});
    v.push_back({"the loop in an oversample(2) region", kRtOver, kSeg * 8, 1, [](const std::string& n, uint64_t t0) {
                   return n == "time" ? kPlain[(t0 / kSeg) % 8] : kNaN;
                 }, {}});
    // The FDN: Size steps (to 0 and back), a Glide switch.
    static constexpr float kSizes[] = {1.0f, 1.0f, 0.5f, 2.0f, 0.0f, 0.0f, 1.0f, 1.02f, 1.0f, 0.01f, 1.5f, 1.5f};
    v.push_back({"8-lane FDN of taps", kRtFdn, kSeg * 12, 8, [](const std::string& n, uint64_t t0) {
                   return n == "size" ? kSizes[(t0 / kSeg) % 12] : n == "glide" ? (t0 / kSeg >= 8 ? 0.0f : 1.0f) : kNaN;
                 }, {}});
    return v;
  }();
  return all;
}

inline InterpRun runRt(const Compiled& c, const RtCase& k, uint32_t block, const ImageBuilder& b) {
  Setup st(c, 0, 0);
  st.paramAt = [&c, &k](uint32_t, const ParamSlot& info, uint64_t t0, float base) {
    const float v = k.param ? k.param(c.typed.patch.nodeName(info.node), t0) : base;
    return std::isnan(v) ? base : v;
  };
  st.bpmAt = k.bpm;
  InterpRun r = runInterp(st, k.frames, block, 1024, b);
  REQUIRE_MESSAGE(r.error.empty(), k.name << ": " << r.error);
  CHECK(r.rtViolations == 0);  // RtScope around every process()
  return r;
}

inline std::vector<uint32_t> loopBoundCounts(const Compiled& c) {
  std::vector<uint32_t> n;
  for (const Region& r : c.sched.regions)
    if (r.kind == RegionKind::Loop) n.push_back(r.numBounds);
  return n;
}

inline Compiled rtCompiled(const RtCase& k, bool perSample) {
  ScheduleOptions so;
  if (perSample) so.maxLoopSubBlock = 1;
  return compileWith(k.text, so);
}

inline void checkRuntime(const ImageBuilder& b) {
  for (const RtCase& k : rtCases()) {
    INFO(k.name);
    const Compiled sub = rtCompiled(k, false), ref = rtCompiled(k, true);
    uint32_t bounds = 0;
    for (uint32_t n : loopBoundCounts(sub)) bounds += n;
    CHECK(bounds == k.bounds);
    for (uint32_t n : loopBoundCounts(ref)) CHECK(n == 0);
    for (uint32_t s : loopSubs(ref)) CHECK(s == 1);
    for (uint32_t block : {1024u, 64u, 37u, 1u}) {
      INFO("block " << block);
      const InterpRun want = runRt(ref, k, block, b), got = runRt(sub, k, block, b);
      double energy = 0;
      for (const auto& [key, x] : want.streams)
        for (double v : x) energy += v * v;
      CHECK(energy > 1e-3);
      CHECK(liveness_probes::bitEqual(want.streams, got.streams));
    }
  }
  // Mutation: one frame more than the tap's age reads a frame the sub-block has not written. 3.01 ms at rest (a
  // fractional delay: the newest tap, exactly a sub-block old, has weight), blocks of 1024.
  {
    RtCase k{"mutation", kRtTap, 8192, 1, [](const std::string& n, uint64_t) {
               return n == "time" ? 0.00301f : std::numeric_limits<float>::quiet_NaN();
             }, {}};
    const Compiled sub = rtCompiled(k, false), ref = rtCompiled(k, true);
    Compiled longer = rtCompiled(k, false);
    REQUIRE(longer.sched.loopBounds.size() == 1);
    longer.sched.loopBounds[0].bias = 1;
    const InterpRun want = runRt(ref, k, 1024, b);
    CHECK(liveness_probes::bitEqual(want.streams, runRt(sub, k, 1024, b).streams));
    CHECK(!liveness_probes::bitEqual(want.streams, runRt(longer, k, 1024, b).streams));
  }
}

// The interpreter's count of sub-blocks (SleepStats::loopSubBlocks) in blocks of 1024: the loop runs as one sub-block
// while the tap is long, per sample while a head sits at the 1-sample floor, and recovers.
inline void checkSubBlockCounts() {
  const RtCase& k = rtCases()[0];  // time steps, Crossfade (2048 frames each): 250 ms, 250 ms, 3.01 ms, 0, 0, 500 ms, …
  const Compiled sub = rtCompiled(k, false);
  const InterpRun r = runRt(sub, k, 1024, {});
  REQUIRE(r.loopSubBlocksPerBlock.size() == k.frames / 1024);
  CHECK(r.loopSubBlocksPerBlock[1] == 1);     // 250 ms at rest: the block in one piece
  CHECK(r.loopSubBlocksPerBlock[3] == 1);
  CHECK(r.loopSubBlocksPerBlock[5] == 8);     // 3.01 ms at rest (the crossfade is over): ⌈1024 / 143⌉
  CHECK(r.loopSubBlocksPerBlock[7] == 1024);  // 0: the 1-sample tap, per sample
  CHECK(r.loopSubBlocksPerBlock[9] == 1024);
  // 500 ms fades in while the 1-sample head fades out (30 ms = 1440 frames from frame 10240): per sample until the
  // fade ends at frame 416 of block 11, and to the next time the bound is asked (every 64 frames: 448); then the rest
  // of the block in one piece.
  CHECK(r.loopSubBlocksPerBlock[10] == 1024);
  CHECK(r.loopSubBlocksPerBlock[11] == 448 + 1);
  CHECK(r.loopSubBlocksPerBlock[12] == 1);    // 480 ms: a glide (the head stays far from the write)
  CHECK(r.loopSubBlocksPerBlock[13] == 1);
  // The per-sample schedule has no such loop.
  const InterpRun p = runRt(rtCompiled(k, true), k, 1024, {});
  for (uint64_t n : p.loopSubBlocksPerBlock) CHECK(n == 0);
}

}  // namespace delay_bounds_probes
