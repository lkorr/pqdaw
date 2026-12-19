// MX.7a: the `trace_tap` atom through whole images — n signals (n = 1, 3, 4, 8, 27, plus a clock in channel 0) written
// into ONE ring and read back sample-aligned, on the interpreter and on the JIT (the same frames, bit for bit); a
// param-rate signal repeated; unwatched nothing is written; RtScope on every process(). JF.1 (graph/schedule.h "Watched
// taps"): what only feeds a tap is watched — it runs only while the tap is read — and a tap read from a block on gets
// exactly that block's frames (no block its feeders skipped).
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "../engine/interp_harness.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/tap_ring.h"
#include "pq/dsp/atoms.h"
#include "pq/engine/interpreter.h"
#include "pq/jit/compiler.h"

using namespace interp_test;
namespace jit = pq::jit;
namespace dsp = pq::dsp;

namespace {

jit::Compiler& compiler() {
  static std::unique_ptr<jit::Compiler> c = [] {
    auto r = jit::Compiler::create();
    REQUIRE(r.ok());
    return std::move(r.value());
  }();
  return *c;
}

pq::Result<std::unique_ptr<eng::ProgramImage>> buildImage(int backend, const Schedule& s, const eng::Resources& res) {
  if (backend == 0) {
    eng::InterpretOptions io;
    io.maxBlockFrames = 64;
    io.maxVoiceGroups = 1;
    io.resources = &res;
    return eng::buildInterpreted(s, io);
  }
  jit::CompileOptions o;
  o.maxBlockFrames = 64;
  o.maxVoiceGroups = 1;
  o.resources = &res;
  return compiler().compile(s, o);
}

// A patch with the clock `c` and `n` signal inputs s0 … s(n−1), all into trace_tap slot 1; signal i is tapped as
// s_i · (i + 1) + c (so every channel carries the clock: a channel one frame off shows in every frame), `spl` appends
// the param p as one more (param-rate) signal.
std::string patchText(uint32_t n, bool spl) {
  std::string t = "patch T {\n  in c : audio\n";
  for (uint32_t i = 0; i < n; ++i) t += "  in s" + std::to_string(i) + " : audio\n";
  if (spl) t += "  param p = 0.25 [0..1]\n";
  t += "  out y : audio\n  y = c\n  t = trace_tap(1, c";
  for (uint32_t i = 0; i < n; ++i) t += ", s" + std::to_string(i) + " * " + std::to_string(i + 1) + " + c";
  if (spl) t += ", p";
  t += ")\n}\n";
  return t;
}

// (Whole numbers below 2^24: the patch's s · k + c is exact, fused or not.)
float clockAt(uint32_t f) { return static_cast<float>(f); }
float signalAt(uint32_t i, uint32_t f) { return static_cast<float>((f * 7u + i * 13u) % 1000u) - 500.0f; }

struct Run {
  std::vector<std::vector<float>> ch;  // the ring's channels, read back
  uint64_t written = 0, violations = 0;
};

// Renders kN frames in blocks of `block` into a ring of `ringCh` channels and reads every channel back.
// JF.1: watchFrom: the reader registers before the first block at or after that frame.
Run render(int backend, const Compiled& c, uint32_t n, uint32_t ringCh, uint32_t block, uint32_t frames, bool watched,
           uint32_t watchFrom = 0) {
  pq::TapRing ring(ringCh, 8192, 64);
  std::vector<pq::TapRing*> taps = {nullptr, &ring};
  eng::Resources res;
  res.signalTaps = taps;
  bool reading = watched && watchFrom == 0;
  if (reading) ring.addReader();
  auto img = buildImage(backend, c.sched, res);
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const eng::ImageInterface& face = (*img)->io();
  REQUIRE(face.globalIn.size() == n + 1);
  std::vector<std::vector<float>> in(face.globalIn.size(), std::vector<float>(64)), out(face.globalOut.size(), std::vector<float>(64));
  std::vector<const float*> inP;
  std::vector<float*> outP;
  for (auto& v : in) inP.push_back(v.data());
  for (auto& v : out) outP.push_back(v.data());
  Run r;
  for (uint32_t t0 = 0; t0 < frames; t0 += block) {
    if (watched && !reading && t0 >= watchFrom) {
      ring.addReader();
      reading = true;
    }
    for (size_t s = 0; s < in.size(); ++s) {
      const uint32_t ord = face.globalIn[s].ordinal;  // 0: the clock, 1 + i: signal i
      for (uint32_t f = 0; f < block; ++f) in[s][f] = ord == 0 ? clockAt(t0 + f) : signalAt(ord - 1, t0 + f);
    }
    eng::ProcessContext ctx;
    ctx.frames = block;
    ctx.sampleRate = 48000.0;
    ctx.sampleTime = t0;
    ctx.in = inP.data();
    ctx.numIn = static_cast<uint32_t>(inP.size());
    ctx.out = outP.data();
    ctx.numOut = static_cast<uint32_t>(outP.size());
    r.violations += pq::alloc_trap::countRtViolations([&] {
      pq::DenormalGuard dg;
      (*img)->process(ctx);
    });
  }
  r.written = ring.written();
  r.ch.assign(ringCh, std::vector<float>(static_cast<size_t>(r.written)));
  for (uint32_t k = 0; k < ringCh && r.written > 0; ++k)
    REQUIRE(ring.read(k, 0, static_cast<uint32_t>(r.written), r.ch[k].data()) == r.written);
  if (reading) ring.removeReader();
  return r;
}

}  // namespace

TEST_CASE("trace_tap (MX.7a): n = 1, 3, 4, 8, 27 signals and a clock in one ring, sample-aligned; interpreter == JIT; RtScope") {
  constexpr uint32_t kBlock = 37, kFrames = 37 * 40;
  for (const uint32_t n : {1u, 3u, 4u, 8u, 27u}) {
    CAPTURE(n);
    const Compiled c = compileText(patchText(n, false));
    Run runs[2];
    for (int backend = 0; backend < 2; ++backend) {
      CAPTURE(backend);
      runs[backend] = render(backend, c, n, n + 1, kBlock, kFrames, true);
      const Run& r = runs[backend];
      CHECK(r.violations == 0);
      REQUIRE(r.written == kFrames);  // one write of the block per call: every channel has the same frames
      uint32_t wrong = 0;
      for (uint32_t f = 0; f < kFrames; ++f) {
        wrong += r.ch[0][f] != clockAt(f);
        // Slot i at frame f is signal i at frame f with the clock of frame f (the patch's float arithmetic).
        for (uint32_t i = 0; i < n; ++i) wrong += r.ch[i + 1][f] != signalAt(i, f) * static_cast<float>(i + 1) + clockAt(f);
      }
      CHECK(wrong == 0);
    }
    for (uint32_t k = 0; k <= n; ++k)
      CHECK(std::memcmp(runs[0].ch[k].data(), runs[1].ch[k].data(), kFrames * sizeof(float)) == 0);
  }
}

TEST_CASE("trace_tap (MX.7a): a param-rate signal is repeated; unwatched nothing is written; a narrower ring keeps its channels") {
  constexpr uint32_t kBlock = 64, kFrames = 64 * 8;
  const Compiled c = compileText(patchText(5, true));
  for (int backend = 0; backend < 2; ++backend) {
    CAPTURE(backend);
    const Run r = render(backend, c, 5, 7, kBlock, kFrames, true);
    CHECK(r.violations == 0);
    REQUIRE(r.written == kFrames);
    uint32_t wrong = 0;
    for (uint32_t f = 0; f < kFrames; ++f) {
      wrong += r.ch[6][f] != 0.25f;  // p
      wrong += r.ch[5][f] != signalAt(4, f) * 5.0f + clockAt(f);
    }
    CHECK(wrong == 0);
    const Run idle = render(backend, c, 5, 7, kBlock, kFrames, false);
    CHECK(idle.violations == 0);
    CHECK(idle.written == 0);
    const Run narrow = render(backend, c, 5, 3, kBlock, kFrames, true);  // (a ring of 3: the clock, slots 0 and 1)
    REQUIRE(narrow.written == kFrames);
    wrong = 0;
    for (uint32_t f = 0; f < kFrames; ++f) wrong += narrow.ch[2][f] != signalAt(1, f) * 2.0f + clockAt(f);
    CHECK(wrong == 0);
  }
}

TEST_CASE("trace_tap (MX.7a): more signals than dsp::kTraceTapMaxChannels do not schedule") {
  std::string t = "patch T {\n  in c : audio\n  out y : audio\n  y = c\n  t = trace_tap(1";
  for (uint32_t i = 0; i < dsp::kTraceTapMaxChannels + 1; ++i) t += ", c * " + std::to_string(i + 2);
  t += ")\n}\n";
  ParseResult pr = parseDetailed(t, "test.pqp");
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
  ScheduleOptions so;
  so.sampleRate = 48000.0;
  auto s = schedule(opt.value(), so);
  CHECK_FALSE(s.ok());
}

TEST_CASE("JF.1 watched taps: the ops that only feed a tap are watched; a tap read from a block on gets that block's frames") {
  // The schedule: s_i * k + c feed only the tap (watched, bit 0); y = c does not.
  const Compiled c = compileText(patchText(3, false));
  REQUIRE(c.sched.watches.size() == 1);
  REQUIRE(c.sched.watchOf.size() == c.sched.ops.size());
  uint32_t watched = 0;
  for (uint32_t i = 0; i < c.sched.ops.size(); ++i) {
    const auto& op = c.sched.ops[i];
    if (c.sched.watchOf[i] == 0) continue;
    CHECK(c.sched.watchOf[i] == 1u);
    CHECK(op.state == pq::graph::kNone);
    ++watched;
  }
  CHECK(watched >= 4);  // the tap and its three feeders at least
  // Both backends: unwatched for 5 blocks (the feeders skipped), then read: every frame from there is right.
  constexpr uint32_t kBlock = 64, kFrames = 64 * 12, kFrom = 64 * 5;
  Run runs[2];
  for (int backend = 0; backend < 2; ++backend) {
    CAPTURE(backend);
    runs[backend] = render(backend, c, 3, 4, kBlock, kFrames, true, kFrom);
    const Run& r = runs[backend];
    CHECK(r.violations == 0);
    REQUIRE(r.written == kFrames - kFrom);
    uint32_t wrong = 0;
    for (uint32_t k = 0; k < kFrames - kFrom; ++k) {
      const uint32_t f = kFrom + k;
      wrong += r.ch[0][k] != clockAt(f);
      for (uint32_t i = 0; i < 3; ++i) wrong += r.ch[i + 1][k] != signalAt(i, f) * static_cast<float>(i + 1) + clockAt(f);
    }
    CHECK(wrong == 0);
  }
}

// LF.2: a stateful op that only a display reads (an LFO wired to nothing: its phasor) is watched too — it PAUSES while
// nobody watches and resumes where it stopped; one that is also heard always runs. Both backends alike.
TEST_CASE("LF.2 watched taps: a phasor read only by a tap pauses while unwatched (its state resumes); a heard one runs") {
  const Compiled c = compileText(
      R"(patch T {
  in c : audio
  out y : audio
  y = c + phasor(375)
  t = trace_tap(1, c, phasor(750) * 2)
}
)");
  REQUIRE(c.sched.watches.size() == 1);
  REQUIRE(c.sched.watchOf.size() == c.sched.ops.size());
  uint32_t watchedState = 0, heardState = 0;
  for (uint32_t i = 0; i < c.sched.ops.size(); ++i) {
    if (c.sched.ops[i].state == pq::graph::kNone || c.sched.ops[i].kind != pq::graph::OpKind::Kernel) continue;
    (c.sched.watchOf[i] != 0 ? watchedState : heardState) += 1;
  }
  CHECK(watchedState >= 1);  // the tapped phasor
  CHECK(heardState >= 1);    // the heard one
  // Unwatched for 5 blocks, then read: the tapped phasor starts where it stopped (its first steps), not 5 blocks on.
  constexpr uint32_t kBlock = 64, kFrames = 64 * 12, kFrom = 64 * 5;
  Run runs[2], fresh[2];
  for (int backend = 0; backend < 2; ++backend) {
    CAPTURE(backend);
    runs[backend] = render(backend, c, 0, 2, kBlock, kFrames, true, kFrom);
    fresh[backend] = render(backend, c, 0, 2, kBlock, kFrames - kFrom, true);
    REQUIRE(runs[backend].written == kFrames - kFrom);
    REQUIRE(fresh[backend].written == kFrames - kFrom);
    CHECK(runs[backend].violations == 0);
    uint32_t wrong = 0;
    for (uint32_t k = 0; k < kFrames - kFrom; ++k) wrong += runs[backend].ch[1][k] != fresh[backend].ch[1][k];
    CHECK(wrong == 0);  // the paused phasor: as if it had started when the face opened
  }
  for (uint32_t k = 0; k < kFrames - kFrom; ++k) REQUIRE(runs[0].ch[1][k] == doctest::Approx(runs[1].ch[1][k]).epsilon(1e-6));
}

TEST_CASE("JF.1 watched taps: a voice signal's reducer into a tap is watched; one that is also heard is not") {
  const Compiled c = compileText(
      R"(patch T {
  in x : audio voice
  out y : audio
  out z : audio voice
  z = x
  y = voice_sum(x * 3)
  t = trace_tap(1, x * 2, x * 3)
}
)");
  REQUIRE(c.sched.watches.size() == 1);
  REQUIRE(c.sched.watchOf.size() == c.sched.ops.size());
  uint32_t watchedReducers = 0, heardReducers = 0;
  for (uint32_t i = 0; i < c.sched.ops.size(); ++i) {
    if (c.sched.ops[i].kind != pq::graph::OpKind::Reduce) continue;
    (c.sched.watchOf[i] != 0 ? watchedReducers : heardReducers) += 1;
  }
  CHECK(watchedReducers >= 1);  // x * 2's sum feeds only the tap
  CHECK(heardReducers >= 1);    // x * 3's sum is y too (shared: CSE) — it always runs
}
