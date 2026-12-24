// T1b.1: the LLVM JIT backend. Every T1.7 interpreter test, run through the JIT: the whole corpus (every patch of
// tests/graph/cases, tests/engine/patches and tests/jit/patches × 2 param sets × blocks 1/37/64/1024) bit-identical to
// the interpreter with the default options (T1b.1-fix1: contraction off) and within 1e-5 of the reference evaluator;
// opt-in contraction within 1e-6 on everything but the chaotic probes; every optimisation level; the ProgramImage
// contract cases (params, rejected blocks, missing inputs, interface, build errors, state arena, ImageRunner,
// NullDevice); RtScope around every process(); Newton probes; non-mask bools; compile time (100/1000 nodes, the
// 1200-input mux) and no stack probes; T1.x-arch1: a per-track project on JIT units and an interpreter → JIT unit
// swap after an edit.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <immintrin.h>
#include <string>
#include <thread>
#include <vector>

#include <malloc.h>
#include <windows.h>
#include <psapi.h>

#include "../engine/interp_harness.h"
#include "../engine/kernel_probes.h"
#include "../engine/delay_bounds_probes.h"
#include "../engine/liveness_probes.h"
#include "../engine/newton_probes.h"
#include "../engine/project_fixture.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/audio_stack.h"
#include "pq/core/denormal_guard.h"
#include "pq/engine/audio_workers.h"
#include "pq/engine/block_adapter.h"
#include "pq/engine/image_runner.h"
#include "pq/engine/interpreter.h"
#include "pq/engine/note_events.h"
#include "pq/engine/note_list.h"
#include "pq/engine/null_device.h"
#include "pq/engine/project_compile.h"
#include "pq/engine/project_program.h"
#include "pq/engine/voices.h"
#include "pq/jit/compiler.h"

using namespace interp_test;
namespace jit = pq::jit;

namespace {

constexpr double kTolInterp = 1e-6;  // JIT vs interpreter (TASKS T1b.1)
constexpr double kTolRef = 1e-5;     // JIT vs reference evaluator (the interpreter's own criterion)
constexpr uint32_t kFrames = 2048;
constexpr uint32_t kMaxBlock = 1024;
constexpr uint32_t kBlocks[] = {1, 37, 64, kMaxBlock};

jit::Compiler& compiler() {
  static std::unique_ptr<jit::Compiler> c = [] {
    auto r = jit::Compiler::create();
    if (!r) {
      std::fprintf(stderr, "%s\n", r.error().message.c_str());
      std::abort();
    }
    return std::move(r.value());
  }();
  return *c;
}

ImageBuilder jitBuilder(jit::CompileOptions base = {}, jit::Compiler* with = nullptr) {
  return [base, with](const Schedule& s, const eng::InterpretOptions& io) {
    jit::CompileOptions o = base;
    o.maxBlockFrames = io.maxBlockFrames;
    o.maxVoiceGroups = io.maxVoiceGroups;
    o.resources = io.resources;
    o.sleep = io.sleep;
    return (with ? *with : compiler()).compile(s, o);
  };
}

// test_voices.cpp (compiled into this executable too) builds its VoiceEngine images with the JIT here.
const bool kVoiceRigsUseJit = (rigImageBuilder() = jitBuilder(), true);

pq::Result<std::unique_ptr<eng::ProgramImage>> compileJit(const Schedule& s, jit::CompileOptions o = {}) {
  return compiler().compile(s, o);
}

uint32_t voicesFor(const Compiled& c) {
  for (const Stage& s : c.sched.stages)
    if (s.poly == Poly::Voice) return 11;  // two groups, the second one partly active
  return 0;
}

fs::path jitPatchesDir() { return fs::path(PQ_TEST_DATA_DIR) / "jit" / "patches"; }

// The T1.7 corpus plus tests/jit/patches (stateful atoms inside per-sample loops: the inline per-frame code).
std::vector<fs::path> allPatchFiles() {
  std::vector<fs::path> files = text_util::pqpFiles(text_util::casesDir());
  for (const fs::path& p : text_util::pqpFiles(patchesDir())) files.push_back(p);
  for (const fs::path& p : text_util::pqpFiles(jitPatchesDir())) files.push_back(p);
  return files;
}

// Samples that differ in any bit (NaN payloads aside: both NaN counts as equal).
uint64_t bitDifferences(const Streams& a, const Streams& b) {
  uint64_t n = 0;
  for (const auto& [key, x] : a) {
    const auto it = b.find(key);
    if (it == b.end() || it->second.size() != x.size()) return UINT64_MAX;
    for (size_t t = 0; t < x.size(); ++t) {
      const double p = x[t], q = it->second[t];
      if (std::isnan(p) && std::isnan(q)) continue;
      if (std::memcmp(&p, &q, sizeof p) != 0) ++n;
    }
  }
  return n;
}

struct CorpusStats {
  uint32_t patches = 0, files = 0, voicePatches = 0, configs = 0;
  double maxVsInterp = 0, maxVsRef = 0;
  std::string worstInterp, worstRef;
};

// tests/jit/patches/fold_scan.pqp multiplies one-ulp differences of exact transcendentals by 1e9; the reference
// evaluator computes them independently in double (a few ulp from the kernels, ref_eval.h), so only the backends'
// bit identity (here) and the probe's own exact zeros (its test below) apply to it.
bool ulpProbe(const Compiled& c) { return c.name == "foldscan"; }

// One patch × voices × param set × every block size: JIT vs interpreter and vs the reference.
void checkPatch(const Compiled& c, uint32_t voices, int paramSet, const jit::CompileOptions& jo, CorpusStats& cs,
                bool requireBitIdentical, const uint32_t* blocks, size_t numBlocks, jit::Compiler* with = nullptr) {
  const Setup st(c, voices, paramSet);
  std::string why;
  const Streams ref = runReference(st, kFrames, why);
  REQUIRE_MESSAGE(why.empty(), c.file << ":" << c.name << ": reference evaluator: " << why);
  eng::InterpretOptions io;
  io.maxBlockFrames = kMaxBlock;
  io.maxVoiceGroups = std::max<uint32_t>(1, (voices + 7) / 8);
  auto face = eng::buildInterpreted(c.sched, io);
  REQUIRE(face.ok());
  for (size_t bi = 0; bi < numBlocks; ++bi) {
    const uint32_t block = blocks[bi];
    INFO(c.file << ":" << c.name << " voices " << voices << " params " << paramSet << " block " << block);
    const InterpRun interp = runInterp(st, kFrames, block, kMaxBlock);
    REQUIRE_MESSAGE(interp.error.empty(), interp.error);
    const InterpRun run = runInterp(st, kFrames, block, kMaxBlock, jitBuilder(jo, with));
    REQUIRE_MESSAGE(run.error.empty(), run.error);
    CHECK(run.rtViolations == 0);
    const Mismatch mi = compare(c, interp.streams, run.streams, (*face)->io());
    const Mismatch mr = compare(c, ref, run.streams, (*face)->io());
    CHECK_MESSAGE(mi.maxErr <= kTolInterp, "vs interpreter: max error " << mi.maxErr << ": " << mi.where);
    if (!ulpProbe(c)) CHECK_MESSAGE(mr.maxErr <= kTolRef, "vs reference: max error " << mr.maxErr << ": " << mr.where);
    if (requireBitIdentical) CHECK_MESSAGE(bitDifferences(interp.streams, run.streams) == 0, "not bit-identical: " << mi.where);
    if (mi.maxErr >= cs.maxVsInterp) {
      cs.maxVsInterp = mi.maxErr;
      cs.worstInterp = c.file + ":" + c.name + " " + mi.where + " (block " + std::to_string(block) + ")";
    }
    if (!ulpProbe(c) && mr.maxErr >= cs.maxVsRef) {
      cs.maxVsRef = mr.maxErr;
      cs.worstRef = c.file + ":" + c.name + " " + mr.where + " (block " + std::to_string(block) + ")";
    }
    ++cs.configs;
  }
}

// The M1 review's chaotic feedback probes (tests/jit/patches/review_probes.pqp): any one-ulp difference grows to
// O(1), so only bit-identical backends agree on them.
bool chaotic(const Compiled& c) { return c.name == "Chaos" || c.name == "ChaosVoice"; }

CorpusStats runCorpus(const jit::CompileOptions& jo, bool requireBitIdentical, const uint32_t* blocks, size_t numBlocks,
                      bool includeChaotic = true) {
  CorpusStats cs;
  std::vector<std::string> skipped;
  for (const fs::path& path : allPatchFiles()) {
    ++cs.files;
    for (const Compiled& c : compileFile(path, 48000.0, skipped)) {
      if (!includeChaotic && chaotic(c)) continue;
      const uint32_t voices = voicesFor(c);
      cs.voicePatches += voices > 0;
      for (int paramSet = 0; paramSet < 2; ++paramSet) checkPatch(c, voices, paramSet, jo, cs, requireBitIdentical, blocks, numBlocks);
      ++cs.patches;
    }
  }
  return cs;
}

// A chain of n nodes mixing what real patches have: element-wise math (exact and fast), param-rate math, a z1
// outside any loop, and a one-pole feedback loop every 10 nodes.
// TX.smooth: the same patch scheduled without param ramps (ScheduleOptions::paramRamps = false).
Compiled withoutRamps(const Compiled& c) {
  Compiled r;
  r.file = c.file;
  r.name = c.name;
  r.typed = c.typed;
  ScheduleOptions so;
  so.sampleRate = c.sched.sampleRate;
  so.paramRamps = false;
  auto s = schedule(r.typed, so);
  REQUIRE(s.ok());
  r.sched = std::move(s.value());
  return r;
}

std::string mixedChain(int n) {
  std::string t = "patch Chain {\n  in x : audio\n  param p = 0.5 [0..1]\n  out y : audio\n  a0 = x\n";
  int i = 1;
  while (i <= n) {
    const std::string prev = "a" + std::to_string(i - 1), cur = "a" + std::to_string(i);
    switch (i % 10) {
      case 0: t += "  " + cur + " = z1(" + cur + " + (" + prev + " - " + cur + ") * 0.1)\n"; break;  // 3 nodes
      case 1: t += "  " + cur + " = " + prev + " * 0.99 + 0.01\n"; break;
      case 2: t += "  " + cur + " = tanh(" + prev + ")\n"; break;
      case 3: t += "  " + cur + " = min(" + prev + ", 0.9)\n"; break;
      case 4: t += "  " + cur + " = fast_tanh(" + prev + " * p)\n"; break;
      case 5: t += "  " + cur + " = " + prev + " + z1(" + prev + ")\n"; break;
      case 6: t += "  " + cur + " = max(" + prev + ", -0.9)\n"; break;
      case 7: t += "  " + cur + " = abs(" + prev + ") * 0.5\n"; break;
      case 8: t += "  " + cur + " = " + prev + " + 0.25\n"; break;
      default: t += "  " + cur + " = fast_sin(" + prev + ")\n"; break;
    }
    ++i;
  }
  return t + "  y = a" + std::to_string(n) + "\n}\n";
}

// docs/reviews/M1/probes/mux1200.pqp: one mux over n products of a sine (one fused run of n + 1 ops before
// T1b.1-fix1, interleaved 8 times: 1.3–3 s of machine code).
std::string bigMux(int n) {
  std::string t = "patch BigMux {\n  out y : audio\n  p = phasor(3Hz)\n  x = sine(phasor(220Hz))\n";
  std::string args;
  for (int i = 0; i < n; ++i) {
    t += "  d" + std::to_string(i) + " = x * " + std::to_string(1.0 - i / static_cast<double>(n)) + "\n";
    args += ", d" + std::to_string(i);
  }
  return t + "  y = mux(p * " + std::to_string(n) + args + ")\n}\n";
}

// The compile-size proxy's bounds (see its test case), about 1.5x what T1.11-fix1 measured (2026-10-25, default
// CompileOptions): 100-step chain 1436 IR instructions / 18666 B of code, 1200-input mux 9897 / 214474 B. A JIT change
// that legitimately grows the code more than that updates them (and says so in PROGRESS).
constexpr uint32_t kChainIrBound = 2200, kMuxIrBound = 15000;
constexpr uint64_t kChainCodeBound = 28000, kMuxCodeBound = 320000;

// Best total compile time of `reps` compiles.
jit::CompileStats bestCompile(const Schedule& s, const jit::CompileOptions& jo, int reps) {
  jit::CompileStats best;
  best.totalMs = 1e30;
  for (int r = 0; r < reps; ++r) {
    jit::CompileStats st;
    auto img = compiler().compile(s, jo, &st);
    REQUIRE(img.ok());
    if (st.totalMs < best.totalMs) best = st;
  }
  return best;
}

}  // namespace

TEST_CASE("jit: host CPU and features") {
  MESSAGE("JIT target: " << compiler().hostCpu() << " " << compiler().hostFeatures().substr(0, 400));
  CHECK(!compiler().hostCpu().empty());
  CHECK(compiler().hostFeatures().find("+avx2") != std::string::npos);
  CHECK(compiler().hostFeatures().find("+fma") != std::string::npos);
}

TEST_CASE("jit: every corpus patch is bit-identical to the interpreter and matches the reference evaluator (1e-5)" * doctest::test_suite("slow")) {
  const CorpusStats cs = runCorpus({}, true, kBlocks, std::size(kBlocks));
  MESSAGE("JIT (default options: light pipeline, no fast-math flags): compared " << cs.patches << " patches from " << cs.files
                                          << " files (" << cs.voicePatches << " with voice stages, 11 voices) × 2 param sets × "
                                          << "blocks 1/37/64/1024 = " << cs.configs << " runs of " << kFrames
                                          << " frames, bit-identical to the interpreter; max error vs reference " << cs.maxVsRef
                                          << " at " << cs.worstRef);
  CHECK(cs.maxVsInterp == 0.0);
  CHECK(cs.patches >= 30);
  CHECK(cs.voicePatches >= 8);
}

TEST_CASE("jit: opt-in contraction stays within 1e-6 of the interpreter except in chaotic feedback" * doctest::test_suite("slow")) {
  jit::CompileOptions jo;
  jo.contract = true;
  const CorpusStats cs = runCorpus(jo, false, kBlocks, std::size(kBlocks), false);
  MESSAGE("JIT (contract + afn): " << cs.configs << " runs; max error vs interpreter " << cs.maxVsInterp << " at " << cs.worstInterp
                                   << "; vs reference " << cs.maxVsRef);
}

TEST_CASE("jit: fold_scan: folded literals equal the runtime value at param rate (8 lanes) and global audio rate (1 lane), both backends") {
  // M1 review M4 + QUESTIONS Q94: constant folding runs the 8-lane kernel; Control regions run it too; a global
  // audio-rate op runs the 1-lane kernel, which calls the same SVML functions (dsp simd.h S1). Every channel of the
  // probe is (folded − runtime) · 1e9 with the default params, so it is exactly 0 at every sample — except, JF.2
  // (graph/optimise.h "Transcendental tiers"), z's audio-rate tanh and sin (channels 6k + 1, 6k + 2 below 30): the
  // optimiser makes them fast_tanh / sine by contract, so their runtime value is within that budget of the folded
  // exact one: fast_tanh 4e-7 absolute; sine of x / 2π 1.5e-7 plus the argument's rounding, |x| · 2^-24 · 2π ≤ 1.2e-6 ·
  // |x| / 3 for these |x| < 3 — within 4e-7 · 1e9 = 400 on the probe's scale (measured ≤ 179). Every other channel, and
  // all of y (param rate: exact), stays exactly 0.
  std::vector<std::string> skipped;
  const std::vector<Compiled> compiled = compileFile(jitPatchesDir() / "fold_scan.pqp", 48000.0, skipped);
  REQUIRE(compiled.size() == 1);
  const Compiled& c = compiled[0];
  const Setup st(c, 0, 0);
  for (const bool jit : {false, true}) {
    for (const uint32_t block : {1u, 64u}) {
      CAPTURE(jit);
      CAPTURE(block);
      const InterpRun run = runInterp(st, 256, block, kMaxBlock, jit ? jitBuilder() : ImageBuilder{});
      REQUIRE_MESSAGE(run.error.empty(), run.error);
      REQUIRE(run.streams.size() == 2 * 38);
      std::string nonzero;
      for (const auto& [key, x] : run.streams) {
        const uint32_t k = key.a % 38;
        const bool tier = key.a >= 38 && k < 30 && (k % 6 == 1 || k % 6 == 2);
        const bool zero = std::all_of(x.begin(), x.end(), [&](double v) { return tier ? std::fabs(v) <= 400.0 : v == 0.0; });
        if (!zero)  // global out slots: y's 38 channels, then z's
          nonzero += " " + std::string(key.a < 38 ? "y" : "z") + "[" + std::to_string(key.a % 38) + "]=" + std::to_string(x.front());
      }
      CHECK_MESSAGE(nonzero.empty(), "folded != runtime on:" << nonzero);
    }
  }
}

TEST_CASE("jit: the M1 review's chaotic feedback probes are bit-identical to the interpreter (contraction off by default)") {
  std::vector<std::string> skipped;
  const auto compiled = compileFile(jitPatchesDir() / "review_probes.pqp", 48000.0, skipped);
  REQUIRE_MESSAGE(skipped.empty(), skipped.front());
  uint32_t n = 0;
  for (const Compiled& c : compiled) {
    if (!chaotic(c)) continue;
    ++n;
    const Setup st(c, voicesFor(c), 0);
    const InterpRun interp = runInterp(st, kFrames, 64, kMaxBlock);
    REQUIRE(interp.error.empty());
    const InterpRun jitRun = runInterp(st, kFrames, 64, kMaxBlock, jitBuilder());
    REQUIRE(jitRun.error.empty());
    INFO(c.name);
    CHECK(bitDifferences(interp.streams, jitRun.streams) == 0);
    // Opting into contraction fuses r − r·fb into one FMA, and the map turns that ulp into an O(1) difference:
    // the reason it is not the default (and evidence that the option does what it says).
    jit::CompileOptions jo;
    jo.contract = true;
    const InterpRun fused = runInterp(st, kFrames, 64, kMaxBlock, jitBuilder(jo));
    REQUIRE(fused.error.empty());
    auto face = eng::buildInterpreted(c.sched);
    REQUIRE(face.ok());
    const Mismatch m = compare(c, interp.streams, fused.streams, (*face)->io());
    MESSAGE(c.name << " with contraction: max |jit - interp| " << m.maxErr);
    CHECK(m.maxErr > 0.01);
  }
  CHECK(n == 2);
}

TEST_CASE("jit: Newton probes converge and are bit-identical to the interpreter (tangents, finite differences, fallback)") {
  newton_probes::check(jitBuilder());
  for (const Compiled& c : newton_probes::probes()) {
    INFO(c.name);
    CHECK(liveness_probes::bitEqual(newton_probes::run(c, 512, 64, {}).streams, newton_probes::run(c, 512, 64, jitBuilder()).streams));
  }
}

TEST_CASE("jit: every optimisation level is bit-identical to the interpreter" * doctest::test_suite("slow")) {
  const uint32_t blocks[] = {37};
  for (uint32_t level : {0u, 2u, 3u}) {  // 1 (the default) is the corpus test above
    jit::CompileOptions jo;
    jo.optLevel = level;
    const CorpusStats cs = runCorpus(jo, true, blocks, 1);
    MESSAGE("JIT O" << level << ": " << cs.configs << " runs, max error vs interpreter " << cs.maxVsInterp);
    CHECK(cs.maxVsInterp == 0.0);
  }
  for (uint32_t cg = 0; cg <= 3; ++cg) {  // every machine-code level (CompilerConfig::codeGenLevel)
    auto own = jit::Compiler::create({cg});
    REQUIRE(own.ok());
    CorpusStats cs;
    std::vector<std::string> skipped;
    for (const fs::path& path : allPatchFiles())
      for (const Compiled& c : compileFile(path, 48000.0, skipped))
        checkPatch(c, voicesFor(c), 0, {}, cs, true, blocks, 1, own->get());
    MESSAGE("JIT codeGenLevel " << cg << ": " << cs.configs << " runs, max error vs interpreter " << cs.maxVsInterp);
    CHECK(cs.maxVsInterp == 0.0);
  }
  CHECK_FALSE(jit::Compiler::create({4}).ok());
  jit::CompileOptions bad;
  bad.optLevel = 4;
  const Compiled c = compileText("patch P { out y : audio\n y = sine(phasor(440Hz)) }");
  CHECK_FALSE(compileJit(c.sched, bad).ok());
}

TEST_CASE("jit: every simple stateful atom inside a per-sample loop (inline per-frame code), global and per voice") {
  std::vector<std::string> skipped;
  const auto compiled = compileFile(jitPatchesDir() / "stateful_loops.pqp", 48000.0, skipped);
  REQUIRE_MESSAGE(skipped.empty(), skipped.front());
  REQUIRE(compiled.size() == 2);
  for (const Compiled& c : compiled) {
    // The atoms really are in a per-sample loop (so the JIT generates them inline, not as kernel calls).
    std::vector<pq::dsp::Atom> inLoop;
    for (const Region& r : c.sched.regions)
      if (r.kind == RegionKind::Loop && r.subBlock == 1)
        for (uint32_t i = r.firstOp; i < r.firstOp + r.numOps; ++i) inLoop.push_back(c.sched.ops[i].kernel);
    using A = pq::dsp::Atom;
    for (A a : {A::Schmitt, A::Rise, A::Fall, A::Change, A::SrFlipFlop, A::DFlipFlop, A::TFlipFlop, A::Counter,
                A::ClockDiv, A::Pulse, A::Timer, A::SampleHold, A::Latch, A::Phasor, A::SineHz, A::Mux, A::Demux,
                A::TanhFast, A::SinFast, A::SinePhase, A::ExpFast, A::Z1Read, A::Z1Write}) {
      // (JF.2: the file's audio-rate sin(fb) runs as the oscillators' sine of fb / 2π — SinePhase — by the same tier.)
      // (MO.2c, optimise.h "Transcendental tiers": an exact tanh / exp written in a per-sample loop runs as its fast_
      // form, so the file's tanh and exp are among the TanhFast / ExpFast here.)
      INFO(c.name << " atom " << pq::dsp::kernelInfo(a).name);
      CHECK(std::find(inLoop.begin(), inLoop.end(), a) != inLoop.end());
    }
    jit::CompileStats st;
    REQUIRE(compiler().compile(c.sched, {}, &st).ok());
    const uint32_t voices = voicesFor(c);
    // Nothing in the loops is a call; the voice patch calls the voice_sum helper (its oscillator's phasor in the
    // block region outside the loop is inline too since T1b.2). TX.smooth: plus one param_ramp call per ramp (block-
    // wise, in its own region before the loops).
    CHECK(st.calledOps == (voices ? 1u : 0u) + c.sched.ramps.size());
    CorpusStats cs;
    for (int paramSet = 0; paramSet < 2; ++paramSet) checkPatch(c, voices, paramSet, {}, cs, false, kBlocks, std::size(kBlocks));
    jit::CompileOptions exact;
    exact.contract = false;
    checkPatch(c, voices, 0, exact, cs, true, kBlocks, std::size(kBlocks));
    MESSAGE(c.name << ": max error vs interpreter " << cs.maxVsInterp << ", vs reference " << cs.maxVsRef);
  }
}

// T1b.x-perf: tests/jit/patches/structural.pqp — off sections folded to per-voice literals (Q132), and cascades of
// global per-sample loops (Q122) — bit-identical to the interpreter, within 1e-5 of the reference, every block size.
TEST_CASE("jit: folded structural switches and global loop cascades match the interpreter bit for bit") {
  std::vector<std::string> skipped;
  const auto compiled = compileFile(jitPatchesDir() / "structural.pqp", 48000.0, skipped);
  REQUIRE_MESSAGE(skipped.empty(), skipped.front());
  REQUIRE(compiled.size() == 3);
  for (const Compiled& c : compiled) {
    INFO(c.name);
    if (c.name == "OffSections") {  // every switch folded: no select or mux runs (the off arms are per-voice literals)
      uint32_t switches = 0;
      for (const Op& op : c.sched.ops)
        switches += op.kind == OpKind::Kernel && (op.kernel == pq::dsp::Atom::Select || op.kernel == pq::dsp::Atom::Mux);
      CHECK(switches == 0);
    }
    CorpusStats cs;
    for (int paramSet = 0; paramSet < 2; ++paramSet)
      checkPatch(c, voicesFor(c), paramSet, {}, cs, true, kBlocks, std::size(kBlocks));
    CHECK(cs.maxVsInterp == 0.0);
  }
}

// T1b.2: the ways of generating voice stages (one group per call; two groups per call on 256-bit halves or 512-bit
// registers; the scalar-lane baseline) all compute the interpreter's bits. 19 voices = groups 0 and 1 as a pair,
// group 2 (three voices) alone.
static void voiceCodeCorpus(jit::VoiceCode vc, const uint32_t* blocks, size_t numBlocks, int paramSets) {
  CorpusStats cs;
  uint32_t patches = 0, paired = 0, scalarRefused = 0;
  std::vector<std::string> skipped;
  for (const fs::path& path : allPatchFiles())
    for (const Compiled& compiled : compileFile(path, 48000.0, skipped)) {
      if (voicesFor(compiled) == 0) continue;
      // TX.smooth: the scalar-lane baseline cannot run param_ramp calls (one voice lane per call); it is measured on
      // the schedules without ramps.
      const Compiled plain = vc == jit::VoiceCode::ScalarLanes ? withoutRamps(compiled) : Compiled{};
      const Compiled& c = vc == jit::VoiceCode::ScalarLanes ? plain : compiled;
      jit::CompileOptions jo;
      jo.voiceCode = vc;
      jo.maxVoiceGroups = 3;
      jit::CompileStats st;
      auto img = compiler().compile(c.sched, jo, &st);
      if (vc == jit::VoiceCode::ScalarLanes && !img) {  // a voice stage with kernel / special-op calls
        CHECK(img.error().message.find("scalar-lane baseline") != std::string::npos);
        ++scalarRefused;
        continue;
      }
      if (!img) FAIL(c.file << ":" << c.name << ": " << img.error().message);
      CHECK(st.stackBytes <= jit::kMaxStackBytes);  // SW.J8 (probes allowed within the pre-faulted stack)
      paired += st.pairedStages > 0;
      ++patches;
      for (int ps = 0; ps < paramSets; ++ps) checkPatch(c, 19, ps, jo, cs, true, blocks, numBlocks);
    }
  MESSAGE("voice code " << static_cast<int>(vc) << ": " << patches << " voice patches (" << paired << " with pair functions, "
                        << scalarRefused << " refused by the scalar baseline), " << cs.configs
                        << " runs bit-identical to the interpreter");
  CHECK(cs.maxVsInterp == 0.0);
  CHECK(patches >= (vc == jit::VoiceCode::ScalarLanes ? 3u : 8u));
  if (vc == jit::VoiceCode::Pairs256 || vc == jit::VoiceCode::Pairs512) CHECK(paired >= 5);
  if (vc == jit::VoiceCode::Groups || vc == jit::VoiceCode::ScalarLanes) CHECK(paired == 0);
}

TEST_CASE("jit: voice code: groups, pairs (256-bit halves, 512-bit registers) and the scalar lanes are bit-identical to the interpreter") {
  const uint32_t blocks[] = {37};
  MESSAGE("host AVX-512F: " << (compiler().hostFeatures().find("+avx512f") != std::string::npos));
  for (jit::VoiceCode vc : {jit::VoiceCode::Groups, jit::VoiceCode::Pairs256, jit::VoiceCode::Pairs512, jit::VoiceCode::ScalarLanes})
    voiceCodeCorpus(vc, blocks, 1, 1);
}

TEST_CASE("jit: voice code, every block size and param set (19 voices)" * doctest::test_suite("slow")) {
  for (jit::VoiceCode vc : {jit::VoiceCode::Groups, jit::VoiceCode::Pairs256, jit::VoiceCode::Pairs512, jit::VoiceCode::ScalarLanes})
    voiceCodeCorpus(vc, kBlocks, std::size(kBlocks), 2);
}

TEST_CASE("jit: the scalar-lane baseline refuses a voice that calls kernels; a pair function exists only where it pays") {
  // A voice delay line is a kernel call per block: the baseline cannot run it lane by lane.
  const Compiled echo = compileText(
      "patch E { out y : audio voice\n x = sine(phasor(voice.hz))\n y = x + delay(x, 3ms, 10ms) * 0.5 }");
  jit::CompileOptions scalar;
  scalar.voiceCode = jit::VoiceCode::ScalarLanes;
  auto r = compiler().compile(echo.sched, scalar);
  REQUIRE_FALSE(r.ok());
  CHECK(r.error().message.find("delay") != std::string::npos);
  // Oscillator + filter: every voice op inline, a chain (the oscillators fused into the filter's per-sample loop) and
  // a pair function; with one voice group there is nothing to pair.
  const Compiled osc = compileText(R"(patch OscFilter {
  param cutoff = 1500Hz [20Hz..20kHz]
  out   out : audio voice mono
  x   = phasor(voice.hz) * 2 - 1
  g   = tan(3.141592653589793 * cutoff / sr)
  lp  = z1(lp + (x - lp) * (g / (1 + g)))
  out = lp * gate_to_real(voice.gate)
})");
  jit::CompileStats st;
  REQUIRE(compiler().compile(osc.sched, {}, &st).ok());
  // TX.smooth: the coefficients into the voices' loop, one param_ramp each per group. MO.2a: the one-pole
  // lp + (x − lp)·k is (1 − k)·lp + k·x (one muladd on the loop-carried chain), so two coefficients: 1 − k and k.
  CHECK(osc.sched.ramps.size() == 2);
  CHECK(st.calledOps == osc.sched.ramps.size());
  CHECK(st.pairedStages == 1);
  jit::CompileOptions one;
  one.maxVoiceGroups = 1;
  REQUIRE(compiler().compile(osc.sched, one, &st).ok());
  CHECK(st.pairedStages == 0);
  // The scalar-lane baseline runs one voice lane per call, so it cannot run a param_ramp (a call per group): it
  // refuses the ramped schedule like any voice kernel call and runs the same patch scheduled without ramps.
  CHECK_FALSE(compiler().compile(osc.sched, scalar, &st).ok());
  const Compiled oscPlain = withoutRamps(osc);
  REQUIRE(compiler().compile(oscPlain.sched, scalar, &st).ok());
  CHECK(st.pairedStages == 0);
  CorpusStats cs;
  for (jit::VoiceCode vc : {jit::VoiceCode::Auto, jit::VoiceCode::ScalarLanes}) {
    jit::CompileOptions jo;
    jo.voiceCode = vc;
    const Compiled& c = vc == jit::VoiceCode::ScalarLanes ? oscPlain : osc;
    for (uint32_t voices : {1u, 8u, 19u, 64u}) checkPatch(c, voices, 0, jo, cs, true, kBlocks, std::size(kBlocks));
  }
  CHECK(cs.maxVsInterp == 0.0);
}

// OP.5: the scheduler puts a voice stage's independent recursions (envelopes: a Block lead-in and a per-sample loop
// each) next to each other and their kernel calls behind them, so they chain into one loop over frames. Thirty of
// them are one chain above the pair cap (T4.12): it is cut into chains below it, and the stage keeps its pair
// function. The gate (an engine block every envelope reads) is loaded once per frame, and the output's buffer, which
// held transients before, is stored once: all with the interpreter's bits.
TEST_CASE("jit: a voice stage's independent recursions chain across the calls that read them; a long chain is cut at the pair cap (OP.5)") {
  std::string text = "patch Envs {\n  param rate = 0.01 [0.001..0.5]\n  out y : audio voice\n  g = gate_to_real(voice.gate)\n";
  std::string sum = "0";
  for (int k = 1; k <= 30; ++k) {
    const std::string n = std::to_string(k);
    text += "  t" + n + " = g * " + std::to_string(0.5 + 0.01 * k) + "\n";
    text += "  e" + n + " = z1(e" + n + " + (t" + n + " - e" + n + ") * rate)\n";
    sum += " + tanh(e" + n + " * 2)";  // an exact transcendental: a kernel call per block
  }
  text += "  y = (" + sum + ") * sine(phasor(voice.hz)) * 0.05\n}\n";
  const Compiled c = compileText(text);
  // The schedule: no call between the first and the last per-sample loop.
  uint32_t firstLoop = pq::graph::kNone, lastLoop = 0, callsBetween = 0;
  for (uint32_t r = 0; r < c.sched.regions.size(); ++r)
    if (c.sched.regions[r].kind == pq::graph::RegionKind::Loop) {
      if (firstLoop == pq::graph::kNone) firstLoop = r;
      lastLoop = r;
    }
  REQUIRE(firstLoop != pq::graph::kNone);
  for (uint32_t r = firstLoop; r <= lastLoop; ++r) {
    const pq::graph::Region& reg = c.sched.regions[r];
    for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i)
      callsBetween += c.sched.ops[i].kind == OpKind::Kernel && c.sched.ops[i].kernel == pq::dsp::Atom::Tanh;
  }
  CHECK(callsBetween == 0);
  jit::CompileStats st;
  REQUIRE(compiler().compile(c.sched, {}, &st).ok());
  CHECK(st.pairedStages == 1);
  CHECK_FALSE(st.stackProbes);
  CorpusStats cs;
  for (jit::VoiceCode vc : {jit::VoiceCode::Auto, jit::VoiceCode::Groups, jit::VoiceCode::Pairs256}) {
    jit::CompileOptions jo;
    jo.voiceCode = vc;
    for (uint32_t voices : {1u, 8u, 19u}) checkPatch(c, voices, 0, jo, cs, true, kBlocks, std::size(kBlocks));
  }
  CHECK(cs.maxVsInterp == 0.0);
}

// DQ.1c (codegen.cpp emitSteady): a voice loop of envelopes whose state settles (a one-pole at its target with the gate
// held, at rest with it off) runs its first frame and fills the rest when the frame left the state as it was and the
// gate held one value: bit-identical to running every frame, at every block size (blocks with a gate edge run frame by
// frame). One voice: the group's other seven lanes idle, its own gate on for 450 frames at a time.
TEST_CASE("jit: steady frames — a settled envelope loop fills its frames with the first one's, bit-identical (DQ.1c)") {
  const Compiled c = compileText(R"(patch Steady {
  out y : audio voice
  g = gate_to_real(voice.gate)
  e1 = z1(e1 + (g - e1) * 0.5)
  e2 = z1(e2 + (g * 0.25 - e2) * 0.3)
  e3 = z1(max(e3 * 0.9, g * 0.75))
  y = (e1 + e2 + e3) * 0.1
}
)");
  jit::CompileStats st;
  REQUIRE(compiler().compile(c.sched, {}, &st).ok());
  CHECK(st.steadyLoops >= 1);
  CorpusStats cs;
  jit::CompileOptions jo;
  jo.voiceCode = jit::VoiceCode::Groups;
  for (uint32_t voices : {1u, 8u, 19u}) checkPatch(c, voices, 0, jo, cs, true, kBlocks, std::size(kBlocks));
  CHECK(cs.maxVsInterp == 0.0);
}

// AQ.21 (audit jit-4): an op of the loop writes over its own input (1 - d over d), and the first frame's store came before the
// scan read that input's first frame: where all eight lanes stepped at a block's second frame from the value the store
// had left, the block was taken for steady and the step came a block late (audit: 1 of 64 release positions).
TEST_CASE("jit: steady frames — an input written in place is compared as it was (AQ.21)") {
  const Compiled c = compileText(R"(patch SteadyInPlace {
  out y : audio voice
  d  = delay(gate_to_real(voice.gate), 48smp, 96smp)
  e1 = z1(e1 + (d - e1) * 0.5)
  e2 = z1(e2 + (d * 0.25 - e2) * 0.3)
  e3 = z1(max(e3 * 0.9, d * 0.75))
  k  = 1 - d
  y  = exp((e1 + e2 + e3) * 0.1) * 0.3 + exp(k) * 0.1
}
)");
  jit::CompileStats st;
  REQUIRE(compiler().compile(c.sched, {}, &st).ok());
  CHECK(st.steadyLoops >= 1);
  for (const uint32_t block : {64u, 256u}) {
    for (const uint32_t edge : {0u, 1u, 2u, block - 1}) {  // the frame of a block on which the delayed gate falls
      CAPTURE(block);
      CAPTURE(edge);
      const uint32_t on = 1024 + edge - 48;
      Setup s(c, 8, 0);
      s.gateAt = [on](uint32_t, uint64_t t) { return t < on; };
      const InterpRun want = runInterp(s, 2048, block);
      const InterpRun got = runInterp(s, 2048, block, 1024, jitBuilder());
      REQUIRE(want.error.empty());
      REQUIRE(got.error.empty());
      REQUIRE(want.streams.size() == got.streams.size());
      for (const auto& [key, stream] : want.streams) CHECK(got.streams.at(key) == stream);
    }
  }
}

// OP.5: a stage starts with the kernel calls that are ready, so what leads into a per-sample loop (an oscillator's
// phase that reads a call) and what reads the loop are inline ops next to it, in Block regions that also hold calls.
// The loop's chain takes those ops (codegen.h "Chains"): they run in its loop over frames.
TEST_CASE("jit: a per-sample loop takes the inline ops before and after it out of Block regions with calls (OP.5)") {
  const Compiled c = compileText(R"(patch Edge {
  param rate = 0.01 [0.001..0.5]
  out y : audio voice
  g  = gate_to_real(voice.gate)
  d  = delay(voice.hz, 1ms, 2ms)
  ph = phasor(voice.hz + d * 0.001)
  e  = z1(e + (g - e) * rate)
  a  = e * (ph * 2 - 1)
  y  = exp(a * 3) * 0.3
})");
  // (JF.2: the call after the loop was tanh, which the audio-rate tier now makes the inline fast_tanh; exp outside a
  // loop stays an exact call, so the regions keep their shape.)
  uint32_t loopOps = 0, loops = 0;
  for (const pq::graph::Region& reg : c.sched.regions)
    if (reg.kind == pq::graph::RegionKind::Loop) {
      ++loops;
      loopOps += reg.numOps;
      // The regions around the loop are not all inline: the delay line before it, exp after it.
      const pq::graph::Region& before = *(&reg - 1);
      const pq::graph::Region& after = *(&reg + 1);
      CHECK(before.kind == pq::graph::RegionKind::Block);
      CHECK(after.kind == pq::graph::RegionKind::Block);
    }
  REQUIRE(loops == 1);
  jit::CompileStats st;
  REQUIRE(compiler().compile(c.sched, {}, &st).ok());
  MESSAGE("Edge: " << st.inlinedOps << " inline ops, " << st.chainedOps << " in the chain, " << loopOps << " in the loop, "
                   << st.calledOps << " calls");
  // Everything inline but the product after exp and (MO.2a) the Control region's 1 − rate: the reassociation of
  // e + (g − e)·rate into (1 − rate)·e + rate·g (one muladd on the loop-carried chain) computes it once per block.
  CHECK(st.chainedOps == st.inlinedOps - 2);
  CHECK(st.chainedOps >= loopOps + 6);
  CHECK(st.pairedStages == 1);
  CorpusStats cs;
  for (jit::VoiceCode vc : {jit::VoiceCode::Auto, jit::VoiceCode::Groups, jit::VoiceCode::Pairs256}) {
    jit::CompileOptions jo;
    jo.voiceCode = vc;
    for (uint32_t voices : {1u, 8u, 19u}) checkPatch(c, voices, 0, jo, cs, true, kBlocks, std::size(kBlocks));
  }
  CHECK(cs.maxVsInterp == 0.0);
}

TEST_CASE("jit: VoiceEngine-driven FmVoice / echo / probe (note traffic, steals, voice moves) match the interpreter") {
  std::vector<std::string> skipped;
  std::vector<Compiled> patches = compileFile(fs::path(PQ_TEST_DATA_DIR) / "graph" / "cases" / "fm_voice.pqp", 48000.0, skipped);
  REQUIRE(patches.size() == 1);
  patches.push_back(compileText(R"(patch Echo {
  out y : audio voice
  x = sine(phasor(voice.hz)) * gate_to_real(voice.gate) * 0.2
  e = delay(x + e * 0.6, 3ms, 10ms)
  y = x + e * voice.velocity
})"));
  for (const Compiled& c : patches) {
    std::vector<float> outs[2];
    for (int backend = 0; backend < 2; ++backend) {
      eng::InterpretOptions io;
      io.maxBlockFrames = 64;
      io.maxVoiceGroups = 4;
      auto img = backend == 0 ? eng::buildInterpreted(c.sched, io) : jitBuilder({.contract = false})(c.sched, io);
      REQUIRE(img.ok());
      eng::VoiceEngine ve;
      eng::VoiceConfig cfg;
      cfg.maxVoices = 32;
      cfg.compact = true;
      REQUIRE(ve.prepare(img->get(), cfg).ok());
      REQUIRE(ve.numMixes() >= 1);
      eng::EventBuffer buf(256);
      uint32_t rng = 77, id = 1;
      std::vector<uint32_t> held;
      for (int b = 0; b < 400; ++b) {
        buf.clear();
        for (int k = 0; k < 3; ++k) {
          rng = rng * 1664525u + 1013904223u;
          const uint32_t frame = (rng >> 8) % 64;
          if ((rng >> 20) % 3 != 0 || held.empty()) {
            buf.push(eng::noteOn(frame, id, 60.0f * std::exp2(static_cast<float>((rng >> 4) % 4000) / 1200.0f), 0.6f));
            held.push_back(id++);
          } else {
            buf.push(eng::noteOff(frame, held.front()));
            held.erase(held.begin());
          }
        }
        // events must be in frame order
        std::vector<eng::NoteEvent> evs(buf.list().events, buf.list().events + buf.list().count);
        std::stable_sort(evs.begin(), evs.end(), [](const eng::NoteEvent& a, const eng::NoteEvent& z) { return a.frame < z.frame; });
        buf.clear();
        for (const auto& e : evs) buf.push(e);
        eng::ProcessContext ctx;
        ctx.frames = 64;
        ctx.sampleRate = 48000.0;
        ctx.sampleTime = static_cast<int64_t>(b) * 64;
        ctx.events = &buf.list();
        CHECK(pq::alloc_trap::countRtViolations([&] {
                pq::DenormalGuard dg;
                ve.process(ctx);
              }) == 0);
        outs[backend].insert(outs[backend].end(), ve.mix(0), ve.mix(0) + 64);
      }
    }
    uint64_t diff = 0;
    double energy = 0;
    for (size_t t = 0; t < outs[0].size(); ++t) {
      diff += std::memcmp(&outs[0][t], &outs[1][t], sizeof(float)) != 0;
      energy += outs[0][t] * outs[0][t];
    }
    INFO(c.name);
    CHECK(energy > 1.0);
    CHECK(diff == 0);  // contraction off: bit-identical
  }
}

TEST_CASE("jit: voice stages with 1, 8 and 16 voices (reducers, broadcasts, per-group buffers, sends)") {
  std::vector<std::string> skipped;
  const auto compiled = compileFile(patchesDir() / "interp.pqp", 48000.0, skipped);
  REQUIRE(skipped.empty());
  CorpusStats cs;
  for (const Compiled& c : compiled) {
    if (voicesFor(c) == 0) continue;
    for (uint32_t voices : {1u, 8u, 16u}) checkPatch(c, voices, 0, {}, cs, false, kBlocks, std::size(kBlocks));
  }
  CHECK(cs.configs > 0);
}

TEST_CASE("jit: no voices → voice stages do not run and reducers read 0") {
  std::vector<std::string> skipped;
  const Compiled c = compileFile(patchesDir() / "interp.pqp", 48000.0, skipped).at(3);
  REQUIRE(c.name == "VoiceMix");
  const Setup st(c, 0, 0);
  const InterpRun run = runInterp(st, 256, 64, 1024, jitBuilder());
  REQUIRE(run.error.empty());
  CHECK(run.rtViolations == 0);
  for (const auto& [key, stream] : run.streams)
    for (double x : stream) CHECK(x == 0.0);
}

TEST_CASE("jit: params are clamped to their declared range, NaN reads the default, bools are masks") {
  const Compiled c = compileText(R"(patch P {
  param p = 0.25 [0..1]
  param q = 3
  param on : bool = false
  out y : real
  out z : real
  out b : bool
  y = p
  z = q
  b = on
})");
  auto img = compileJit(c.sched);
  REQUIRE(img.ok());
  eng::ProgramImage& im = **img;
  REQUIRE(im.io().params.size() == 3);
  REQUIRE(im.io().globalOut.size() == 3);
  std::vector<float> o0(8), o1(8), o2(8);
  float* outs[3] = {o0.data(), o1.data(), o2.data()};
  eng::ProcessContext ctx;
  ctx.frames = 8;
  ctx.out = outs;
  ctx.numOut = 3;
  auto run = [&](float p, float q, float on) {
    const float params[3] = {p, q, on};
    ctx.params = params;
    ctx.numParams = 3;
    CHECK(pq::alloc_trap::countRtViolations([&] { im.process(ctx); }) == 0);
  };
  run(5.0f, -7.0f, 1.0f);
  CHECK(o0[7] == 1.0f);
  CHECK(o1[7] == -7.0f);  // no range: unclamped
  CHECK(pq::dsp::maskIsTrue(o2[0]));
  run(-2.0f, NAN, 0.0f);
  CHECK(o0[0] == 0.0f);
  CHECK(o1[0] == 3.0f);
  CHECK(!pq::dsp::maskIsTrue(o2[0]));
  run(NAN, 1.0f, 0.0f);
  CHECK(o0[3] == 0.25f);
  ctx.params = nullptr;  // no param block: defaults
  im.process(ctx);
  CHECK(o0[0] == 0.25f);
  CHECK(o1[0] == 3.0f);
}

// T1b.x-perf (Q126): the param-only Control math (a mixer's dB / pan law) is skipped in blocks whose params equal the
// previous block's, as in the interpreter: outputs stay bit-identical through runs of equal, changed, absent (NaN /
// no block) and re-set params, and in the first block of an image.
TEST_CASE("jit: memoised param math is recomputed exactly when a param changes, bit-identical to the interpreter") {
  const Compiled c = compileText(R"(patch Strip {
  in x : audio
  param vol = 0 [-60..6]
  param pan = 0 [-1..1]
  param mute : bool = false
  out l : audio
  out r : audio
  g = mute ? 0 : db_to_gain(vol)
  a = (pan + 1) * 0.785398163
  l = x * (g * sin(a + 1.570796327))
  r = x * (g * sin(a))
})");
  auto jitImg = compileJit(c.sched);
  REQUIRE(jitImg.ok());
  eng::InterpretOptions io;
  auto interpImg = eng::buildInterpreted(c.sched, io);
  REQUIRE(interpImg.ok());
  std::vector<float> x(32);
  for (size_t i = 0; i < x.size(); ++i) x[i] = std::sin(0.3f * static_cast<float>(i));
  const float* ins[1] = {x.data()};
  struct Step {
    float vol, pan, mute;
    bool block;  // false: no param block (defaults)
  };
  const Step steps[] = {{-6, 0.2f, 0, true},  {-6, 0.2f, 0, true}, {-6, 0.2f, 0, true}, {-12, 0.2f, 0, true},
                        {-12, 0.2f, 0, true}, {-12, -0.5f, 0, true}, {-12, -0.5f, 1, true}, {-12, -0.5f, 1, true},
                        {-12, -0.5f, 0, true}, {NAN, -0.5f, 0, true}, {NAN, -0.5f, 0, true}, {0, 0, 0, false},
                        {0, 0, 0, false},     {3, 0.9f, 0, true},  {3, 0.9f, 0, true}};
  for (size_t k = 0; k < std::size(steps); ++k) {
    CAPTURE(k);
    std::vector<float> lj(32), rj(32), li(32), ri(32);
    float* oj[2] = {lj.data(), rj.data()};
    float* oi[2] = {li.data(), ri.data()};
    const float params[3] = {steps[k].vol, steps[k].pan, steps[k].mute};
    eng::ProcessContext ctx;
    ctx.frames = 32;
    ctx.in = ins;
    ctx.numIn = 1;
    ctx.numOut = 2;
    ctx.params = steps[k].block ? params : nullptr;
    ctx.numParams = steps[k].block ? 3u : 0u;
    ctx.out = oj;
    CHECK(pq::alloc_trap::countRtViolations([&] { (*jitImg)->process(ctx); }) == 0);
    ctx.out = oi;
    (*interpImg)->process(ctx);
    CHECK(std::memcmp(lj.data(), li.data(), sizeof(float) * 32) == 0);
    CHECK(std::memcmp(rj.data(), ri.data(), sizeof(float) * 32) == 0);
  }
}

// TX.vca-knob2 (graph::Schedule::memoMask): a memo region whose ops read different params runs, in a block whose params
// changed, only the runs of ops that read a changed param; the values it keeps across the runs have buffers of their
// own. One param at a time, several, none, NaN, no param block and the first block: bit-identical to the interpreter.
TEST_CASE("jit: a memo region recomputes only the param-mask runs of the changed params, bit-identical to the interpreter") {
  const Compiled c = compileText(R"(patch Masks {
  in x : audio
  param a = 0.5 [-2..2]
  param b = 1 [0..4]
  param k = 0.25 [-1..1]
  out y : audio
  out z : audio
  u = exp(a) * 0.5
  v = log(b + 2) + u
  w = sin(k * 3) * v + a
  q = max(u - b, k)
  y = x * w
  z = x * (q + v * 0.125)
})");
  REQUIRE(c.sched.memoMask.size() == c.sched.ops.size());
  std::vector<uint64_t> masks;
  for (const Region& r : c.sched.regions)
    if (r.kind == RegionKind::Control)
      for (uint32_t i = r.firstOp; i < r.firstOp + r.numOps; ++i)
        if (std::find(masks.begin(), masks.end(), c.sched.memoMask[i]) == masks.end()) masks.push_back(c.sched.memoMask[i]);
  CHECK(masks.size() >= 4u);  // {a}, {b}, {k}, {a, b}, {a, b, k}, …
  auto jitImg = compileJit(c.sched);
  REQUIRE(jitImg.ok());
  eng::InterpretOptions io;
  auto interpImg = eng::buildInterpreted(c.sched, io);
  REQUIRE(interpImg.ok());
  std::vector<float> x(32);
  for (size_t i = 0; i < x.size(); ++i) x[i] = std::cos(0.21f * static_cast<float>(i));
  const float* ins[1] = {x.data()};
  struct Step {
    float a, b, k;
    bool block;
  };
  const Step steps[] = {{0.1f, 1.5f, 0.3f, true},  {0.1f, 1.5f, 0.3f, true},  {0.7f, 1.5f, 0.3f, true},
                        {0.7f, 1.5f, 0.3f, true},  {0.7f, 3.0f, 0.3f, true},  {0.7f, 3.0f, -0.6f, true},
                        {0.7f, 3.0f, -0.6f, true}, {-1.0f, 0.2f, -0.6f, true}, {-1.0f, 0.2f, 0.9f, true},
                        {NAN, 0.2f, 0.9f, true},   {NAN, 0.2f, 0.9f, true},   {0, 0, 0, false},
                        {1.2f, 0.2f, 0.9f, true},  {1.2f, 2.2f, 0.4f, true},  {1.2f, 2.2f, 0.4f, true}};
  for (size_t s = 0; s < std::size(steps); ++s) {
    CAPTURE(s);
    std::vector<float> yj(32), zj(32), yi(32), zi(32);
    float* oj[2] = {yj.data(), zj.data()};
    float* oi[2] = {yi.data(), zi.data()};
    const float params[3] = {steps[s].a, steps[s].b, steps[s].k};
    eng::ProcessContext ctx;
    ctx.frames = 32;
    ctx.in = ins;
    ctx.numIn = 1;
    ctx.numOut = 2;
    ctx.params = steps[s].block ? params : nullptr;
    ctx.numParams = steps[s].block ? 3u : 0u;
    ctx.out = oj;
    CHECK(pq::alloc_trap::countRtViolations([&] { (*jitImg)->process(ctx); }) == 0);
    ctx.out = oi;
    (*interpImg)->process(ctx);
    CHECK(std::memcmp(yj.data(), yi.data(), sizeof(float) * 32) == 0);
    CHECK(std::memcmp(zj.data(), zi.data(), sizeof(float) * 32) == 0);
  }
}

TEST_CASE("jit: a block above maxBlockFrames is rejected with silent outputs; frames = 0 does nothing") {
  const Compiled c = compileText("patch P { out y : audio\n y = sine(phasor(440Hz)) }");
  jit::CompileOptions o;
  o.maxBlockFrames = 32;
  auto img = compileJit(c.sched, o);
  REQUIRE(img.ok());
  std::vector<float> out(64, 7.0f);
  float* outs[1] = {out.data()};
  eng::ProcessContext ctx;
  ctx.out = outs;
  ctx.numOut = 1;
  ctx.frames = 64;
  (*img)->process(ctx);
  CHECK((*img)->rejectedBlocks() == 1);
  for (float x : out) CHECK(x == 0.0f);
  ctx.frames = 0;
  out.assign(64, 7.0f);
  (*img)->process(ctx);
  CHECK(out[0] == 7.0f);
  ctx.frames = 32;
  (*img)->process(ctx);
  CHECK(out[0] == 0.0f);  // phase 0
  CHECK(out[1] != 0.0f);
  CHECK(out[40] == 7.0f);
}

TEST_CASE("jit: missing engine inputs read silence; an image's interface lists its slots") {
  const Compiled c = compileText(R"(patch P {
  in a : audio
  in k : real param
  out y : audio
  export e = a * 2
  y = a + k + track.in[0]
})");
  auto img = compileJit(c.sched);
  REQUIRE(img.ok());
  const eng::ImageInterface& io = (*img)->io();
  REQUIRE(io.globalIn.size() == 2);
  CHECK(io.globalIn[0].rate == Rate::Audio);
  CHECK(io.globalIn[1].rate == Rate::Param);
  REQUIRE(io.globalOut.size() == 2);
  CHECK(io.sampleRate == 48000.0);
  std::vector<float> y(16, 5.0f), e(16, 5.0f);
  float* outs[2] = {y.data(), e.data()};
  const bool exportFirst = io.globalOut[0].isExport;
  eng::ProcessContext ctx;
  ctx.frames = 16;
  ctx.out = outs;
  ctx.numOut = 2;
  CHECK(pq::alloc_trap::countRtViolations([&] { (*img)->process(ctx); }) == 0);
  for (int i = 0; i < 16; ++i) {
    CHECK(y[i] == 0.0f);
    CHECK(e[i] == 0.0f);
  }
  std::vector<float> a(16, 0.5f), k(16, 0.25f);
  k[3] = 9.0f;  // param rate: only frame 0 is read
  const float* ins[2] = {a.data(), k.data()};
  ctx.in = ins;
  ctx.numIn = 2;
  (*img)->process(ctx);
  float* yy = exportFirst ? e.data() : y.data();
  float* ee = exportFirst ? y.data() : e.data();
  // TX.smooth: the param-rate input moved from 0 (missing) to 0.25, so `a + k` ramps there over 20 ms (pq/graph/
  // schedule.h "Param ramps"), from just above 0.5; k[3] stays unread.
  CHECK(yy[0] > 0.5f);
  for (int i = 0; i < 16; ++i) {
    if (i > 0) CHECK(yy[i] > yy[i - 1]);
    CHECK(yy[i] < 0.51f);
    CHECK(ee[i] == 1.0f);
  }
  for (int b = 0; b < 60; ++b) (*img)->process(ctx);  // 960 more frames: the ramp has arrived
  for (int i = 0; i < 16; ++i) {
    CHECK(yy[i] == 0.75f);
    CHECK(ee[i] == 1.0f);
  }
}

TEST_CASE("jit: build errors are reported, not crashed on") {
  Compiled c = compileText("patch P { in x : audio\n out y : audio\n y = x * 2 }");
  jit::CompileOptions bad;
  bad.maxBlockFrames = 0;
  CHECK_FALSE(compileJit(c.sched, bad).ok());
  Schedule broken = c.sched;
  REQUIRE(!broken.ops.empty());
  broken.ops[0].splMask ^= 1u;  // the Spl mask no longer matches the operand
  CHECK_FALSE(compileJit(broken).ok());
  Schedule broken2 = c.sched;
  broken2.operands[broken2.ops[0].firstOperand].index = 9999;
  CHECK_FALSE(compileJit(broken2).ok());
  CHECK(compileJit(c.sched).ok());  // the compiler is still usable afterwards
}

TEST_CASE("jit: state arena and layout are exposed for state transfer") {
  const Compiled c = compileText("patch P { out y : audio\n lp = z1(lp * 0.5 + 1)\n y = lp }");
  auto img = compileJit(c.sched);
  REQUIRE(img.ok());
  const eng::StateArena a = (*img)->stateArena();
  REQUIRE(a.global != nullptr);
  REQUIRE((*img)->stateLayout().entries.size() == 1);
  const StateEntry& e = (*img)->stateLayout().entries[0];
  std::vector<float> y(4);
  float* outs[1] = {y.data()};
  eng::ProcessContext ctx;
  ctx.frames = 4;
  ctx.out = outs;
  ctx.numOut = 1;
  (*img)->process(ctx);
  CHECK(y[0] == 0.0f);
  CHECK(y[1] == 1.0f);
  CHECK(y[2] == 1.5f);
  CHECK(y[3] == 1.75f);
  float last = 0;
  std::memcpy(&last, a.global + e.offset, sizeof last);
  CHECK(last == 1.875f);  // z1's stored input
}

TEST_CASE("jit: denormals flush under DenormalGuard exactly as in the interpreter; generated code leaves MXCSR alone") {
  // A decaying one-pole (per-sample loop) and a block-wise product chain both pass through the denormal range.
  const Compiled c = compileText(R"(patch D {
  in x : audio
  out y : audio
  out z : audio
  lp = z1(lp * 0.5 + x)
  y = lp
  z = x * 1e-30 * 1e-10
})");
  auto jitImg = compileJit(c.sched);
  auto interpImg = eng::buildInterpreted(c.sched);
  REQUIRE(jitImg.ok());
  REQUIRE(interpImg.ok());
  for (bool guard : {true, false}) {
    std::vector<float> x(512, 0.0f), yj(512), zj(512), yi(512), zi(512);
    x[0] = 1.0f;
    for (size_t i = 0; i < 64; ++i) x[i] = 1.0f;  // z = 1e-40: denormal unless flushed
    auto run = [&](eng::ProgramImage& im, std::vector<float>& y, std::vector<float>& z) {
      const float* ins[1] = {x.data()};
      float* outs[2] = {y.data(), z.data()};
      eng::ProcessContext ctx;
      ctx.frames = 512;
      ctx.in = ins;
      ctx.numIn = 1;
      ctx.out = outs;
      ctx.numOut = 2;
      const unsigned before = _mm_getcsr() & ~0x3Fu;  // control bits (the exception flags are sticky status)
      if (guard) {
        pq::DenormalGuard dg;
        im.process(ctx);
      } else {
        im.process(ctx);
      }
      CHECK((_mm_getcsr() & ~0x3Fu) == before);
    };
    run(**jitImg, yj, zj);
    run(**interpImg, yi, zi);
    for (size_t i = 0; i < 512; ++i) {
      CHECK(std::memcmp(&yj[i], &yi[i], sizeof(float)) == 0);
      CHECK(std::memcmp(&zj[i], &zi[i], sizeof(float)) == 0);
    }
    if (guard) {
      CHECK(zj[0] == 0.0f);    // flushed
      CHECK(yj[300] == 0.0f);  // the decay reached zero instead of crawling through denormals
    } else {
      CHECK(zj[0] != 0.0f);    // IEEE: a denormal
    }
  }
}

TEST_CASE("jit: an image outlives its compiler and frees its code") {
  const Compiled c = compileText("patch P { in x : audio\n out y : audio\n y = tanh(x * 3) }");
  std::unique_ptr<eng::ProgramImage> img;
  {
    auto own = jit::Compiler::create();
    REQUIRE(own.ok());
    auto r = (*own)->compile(c.sched);
    REQUIRE(r.ok());
    img = std::move(r.value());
  }
  std::vector<float> x(16, 0.25f), y(16);
  const float* ins[1] = {x.data()};
  float* outs[1] = {y.data()};
  eng::ProcessContext ctx;
  ctx.frames = 16;
  ctx.in = ins;
  ctx.numIn = 1;
  ctx.out = outs;
  ctx.numOut = 1;
  img->process(ctx);
  CHECK(y[15] == doctest::Approx(std::tanh(0.75)).epsilon(1e-6));
  img.reset();
}

TEST_CASE("ImageRunner: a mono JIT patch through BlockAdapter plays on every channel, scaled and limited") {
  const Compiled c = compileText("patch P { param g = 4 [0..8]\n out y : audio\n y = sine(phasor(1kHz)) * g }");
  jit::CompileOptions o;
  o.maxBlockFrames = 32;
  auto img = compileJit(c.sched, o);
  REQUIRE(img.ok());
  eng::ImageRunner runner;
  REQUIRE(runner.prepare(img->get(), 0, 2, 0.5f, true));
  eng::BlockAdapter adapter;
  REQUIRE(adapter.prepare(runner.callback(), 0, 2, 32, 100));  // 100-frame device buffers: FIFO mode
  std::vector<float> l(100), r(100);
  float* outs[2] = {l.data(), r.data()};
  float peak = 0;
  for (int b = 0; b < 10; ++b) {
    const eng::AudioBlock blk{nullptr, 0, outs, 2, 100, b * 100};
    CHECK(pq::alloc_trap::countRtViolations([&] {
            pq::DenormalGuard dg;
            adapter.deviceCallback().fn(adapter.deviceCallback().user, blk);
          }) == 0);
    for (int i = 0; i < 100; ++i) {
      CHECK(l[i] == r[i]);
      peak = std::max(peak, std::fabs(l[i]));
    }
  }
  CHECK(peak == 1.0f);  // 4 · 0.5 = 2 → limited to 1
  CHECK(runner.blocks() > 0);
}

TEST_CASE("ImageRunner on NullDevice: device → CallbackRunner → BlockAdapter → JIT comb filter") {
  const Compiled c = compileText(R"(patch Comb {
  in x : audio
  param fb = 0.7 [0..0.95]
  out y : audio
  c = delay(x + c * fb, 2.5ms, 10ms)
  y = c
})");
  jit::CompileOptions o;
  o.maxBlockFrames = 32;
  auto img = compileJit(c.sched, o);
  REQUIRE(img.ok());
  eng::NullDevice dev;
  eng::BlockAdapter adapter;
  eng::ImageRunner runner;
  eng::StreamConfig cfg;
  cfg.inputChannels = 1;
  cfg.outputChannels = 2;
  cfg.bufferFrames = 96;
  auto info = dev.open(cfg, adapter.deviceCallback());
  REQUIRE(info.ok());
  REQUIRE(runner.prepare(img->get(), 1, 2));
  REQUIRE(adapter.prepare(runner.callback(), 1, 2, 32, 96));
  std::vector<float> y;
  for (int b = 0; b < 5; ++b) {
    for (uint32_t i = 0; i < 96; ++i) dev.input(0)[i] = (b == 0 && i == 0) ? 1.0f : 0.0f;
    dev.processBlock();  // RtScope + DenormalGuard inside CallbackRunner: an allocation would fail this test
    for (uint32_t i = 0; i < 96; ++i) {
      CHECK(dev.output(0)[i] == dev.output(1)[i]);
      y.push_back(dev.output(0)[i]);
    }
  }
  CHECK(y[119] == 0.0f);
  CHECK(y[120] == 1.0f);
  CHECK(y[121] == 0.0f);
  CHECK(y[240] == doctest::Approx(0.7f));
  CHECK(y[360] == doctest::Approx(0.49f));
  dev.close();
}

TEST_CASE("jit: compile time of 100- and 1000-node patches (and they match the interpreter)" * doctest::test_suite("slow")) {
  for (int n : {100, 1000}) {
    const Compiled c = compileText(mixedChain(n));
    uint32_t nodes = 0;
    for (NodeIndex k = 0; k < c.typed.patch.nodeCount(); ++k) nodes += c.typed.patch.node(k).kind == NodeKind::Atom;
    for (uint32_t level : {1u, 2u, 3u}) {
      jit::CompileOptions jo;
      jo.optLevel = level;
      jit::CompileStats stats;
      double best = 1e30;
      jit::CompileStats bestStats;
      for (int rep = 0; rep < 3; ++rep) {
        auto img = compiler().compile(c.sched, jo, &stats);
        REQUIRE(img.ok());
        if (stats.totalMs < best) {
          best = stats.totalMs;
          bestStats = stats;
        }
      }
      MESSAGE(n << "-step chain (" << nodes << " atom nodes, " << c.sched.ops.size() << " ops) O" << level << ": total "
                << bestStats.totalMs << " ms (host " << bestStats.hostMs << ", IR " << bestStats.codegenMs << ", opt "
                << bestStats.optimiseMs << ", machine code " << bestStats.machineCodeMs << "); " << bestStats.inlinedOps
                << " ops inline, " << bestStats.calledOps << " called, " << bestStats.irInstructions << " IR instructions");
      CHECK(bestStats.totalMs < 30000.0);
    }
    CorpusStats cs;
    const uint32_t blocks[] = {64};
    checkPatch(c, 0, 0, {}, cs, false, blocks, 1);
  }
}

TEST_CASE("jit (perf): a 100-node patch compiles in <= 100 ms and the 1200-input mux in <= 300 ms (release, idle machine)" *
          doctest::test_suite("perf")) {
  const Compiled chain = compileText(mixedChain(100));
  const Compiled mux = compileText(bigMux(1200));
  const jit::CompileStats a = bestCompile(chain.sched, {}, 5);
  const jit::CompileStats b = bestCompile(mux.sched, {}, 3);
  MESSAGE("100-step chain (" << chain.sched.ops.size() << " ops): " << a.totalMs << " ms (machine code " << a.machineCodeMs
                             << "); 1200-input mux (" << mux.sched.ops.size() << " ops): " << b.totalMs << " ms (machine code "
                             << b.machineCodeMs << ", " << b.objectBytes << " B of code)");
#ifdef PQ_OPTIMIZED
  CHECK(a.totalMs <= 100.0);
  CHECK(b.totalMs <= 300.0);
#endif
}

TEST_CASE("jit: compile-size proxy for compile time: IR and machine code of the 100-step chain and the 1200-input mux") {
  // M1 review M14: the wall-clock bounds (100-node <= 100 ms, mux1200 <= 300 ms) are checked only in the perf tier,
  // which depends on machine load. Compile time follows the amount of IR and machine code, which does not: the
  // regression M14 found (an 8x interleave duplicating every select of the mux into one huge block) multiplied both.
  // Bounds = about 1.5x what T1.11-fix1 measured (printed below), so a real blow-up fails here in every tier.
  // TX.smooth: the chain reads its param `p` in its per-sample loop, so with param ramps the loop is generated twice
  // (the ramp-mode copy for blocks in which p moves, codegen.cpp emitUnits): the bounds hold for the schedule
  // without ramps, and the ramped one is at most one more copy of it.
  const Compiled chain = compileText(mixedChain(100));
  const Compiled chainPlain = withoutRamps(chain);
  const Compiled mux = compileText(bigMux(1200));
  jit::CompileStats a, a2, b;
  REQUIRE(compiler().compile(chainPlain.sched, {}, &a).ok());
  REQUIRE(compiler().compile(chain.sched, {}, &a2).ok());
  REQUIRE(compiler().compile(mux.sched, {}, &b).ok());
  MESSAGE("100-step chain: " << a.irInstructions << " IR instructions, " << a.objectBytes << " B of code (with its param ramp: "
                             << a2.irInstructions << ", " << a2.objectBytes << " B); 1200-input mux: " << b.irInstructions
                             << " IR instructions, " << b.objectBytes << " B of code");
  CHECK(a.irInstructions <= kChainIrBound);
  CHECK(a.objectBytes <= kChainCodeBound);
  CHECK(a2.irInstructions <= 2 * kChainIrBound);
  CHECK(a2.objectBytes <= 2 * kChainCodeBound);
  CHECK(b.irInstructions <= kMuxIrBound);
  CHECK(b.objectBytes <= kMuxCodeBound);
}

TEST_CASE("jit: a stage's ramp-mode code covers only the units that read a ramp (PF.3)") {
  // codegen.cpp emitUnits: a unit (region / chain) that reads no ramp is emitted once and runs in both modes. Here a
  // 100-step chain that reads no param feeds a Block region of three ops reading one: with the ramp, the chain must
  // not be generated twice (before PF.3 the whole stage was: about +100 %).
  std::string t = mixedChain(100);
  for (size_t at = t.find(" * p)"); at != std::string::npos; at = t.find(" * p)")) t.replace(at, 5, " * 0.5)");
  // (JF.2: the tail starts with a call, exp, so none of it joins the chain at its edge: an audio-rate sin is now the
  // tier's inline sine, and an independent x · p would be scheduled first — OP.5 — and joined, making the chain itself a
  // unit that reads the ramp.)
  t.replace(t.rfind("  y = "), std::string::npos, "  y = exp(a100) * p\n}\n");
  const Compiled c = compileText(t);
  REQUIRE(c.sched.ramps.size() == 1);
  const Compiled plain = withoutRamps(c);
  jit::CompileStats a, b;
  REQUIRE(compiler().compile(plain.sched, {}, &a).ok());
  REQUIRE(compiler().compile(c.sched, {}, &b).ok());
  MESSAGE("chain + ramped tail: " << a.irInstructions << " IR instructions without ramps, " << b.irInstructions << " with");
  CHECK(b.irInstructions <= a.irInstructions + a.irInstructions / 4);
}

TEST_CASE("jit: stack bound: every stage function call stays within kMaxStackBytes (the 1200-input mux, the corpus, the quick tier)") {
  // SW.J8 (QUESTIONS Q?-SW.J7-a): stack probes (__chkstk, frames over 4 KiB) are allowed, since every audio thread has
  // pq::kAudioStackBytes pre-faulted below its engine entry (pq/core/audio_stack.h); what must hold is that one stage
  // function call (its frames and its callees') stays within jit::kMaxStackBytes, half of it. CompileStats::stackBytes
  // comes from the objects' unwind info. (M1 review L4: the mux's 1201-operand call arrays were 2 x 9.6 KB in every
  // stage; that one stays probe-free.)
  const Compiled mux = compileText(bigMux(1200));
  jit::CompileStats st;
  REQUIRE(compiler().compile(mux.sched, {}, &st).ok());
  MESSAGE("1200-input mux: " << st.objectBytes << " B of code, " << st.totalMs << " ms, stack " << st.stackBytes << " B");
  CHECK(st.objectBytes > 0);
  CHECK_FALSE(st.stackProbes);
  CHECK(st.stackBytes > 0);
  CHECK(st.stackBytes <= jit::kMaxStackBytes);
  std::vector<std::string> skipped;
  uint32_t compiled = 0, finalMax = 0, finalProbes = 0;
  for (const fs::path& path : allPatchFiles())
    for (const Compiled& c : compileFile(path, 48000.0, skipped)) {
      INFO(c.file << ":" << c.name);
      jit::CompileStats cs;
      REQUIRE(compiler().compile(c.sched, {}, &cs).ok());
      if (cs.objects > 0) CHECK(cs.stackBytes > 0);  // (the unwind info was read)
      CHECK(cs.stackBytes <= jit::kMaxStackBytes);
      finalMax = std::max(finalMax, cs.stackBytes);
      finalProbes += cs.stackProbes ? 1u : 0u;
      ++compiled;
    }
  CHECK(compiled >= 30);
  // The quick tier (CodeGenOptLevel None spills more: most large codes get probes) keeps its probes (tierProbes, the
  // default) and stays within the bound too.
  jit::CompilerConfig tierAll;
  tierAll.tierInstructions = 0;
  auto tiered = jit::Compiler::create(tierAll);
  REQUIRE(tiered.ok());
  uint32_t quick = 0, quickMax = 0, quickProbes = 0, fallbacks = 0;
  for (const fs::path& path : allPatchFiles())
    for (const Compiled& c : compileFile(path, 48000.0, skipped)) {
      INFO(c.file << ":" << c.name);
      jit::CompileOptions o;
      o.quickFirst = true;
      jit::CompileStats cs;
      REQUIRE(tiered.value()->compile(c.sched, o, &cs).ok());
      CHECK(cs.stackBytes <= jit::kMaxStackBytes);
      quick += cs.quickTier ? 1u : 0u;
      quickMax = std::max(quickMax, cs.stackBytes);
      quickProbes += cs.stackProbes ? 1u : 0u;
      fallbacks += cs.quickProbeFallbacks;
    }
  MESSAGE("stack per call: final images max " << finalMax << " B (" << finalProbes << " with probes), quick tier max "
                                              << quickMax << " B (" << quickProbes << " with probes, " << fallbacks
                                              << " codes compiled at the final level), bound " << jit::kMaxStackBytes);
  CHECK(quick >= 30);
  CHECK(fallbacks == 0);
}

namespace {
// The tracks' sends into one bus: per send its level's gain and one smoothed gain_add (what document/lower.cpp makes of a return);
// `levels` false: the params are the gains.
std::string sendBus(int sends, bool levels = true) {
  std::string t = "patch Bus {\n  in x : audio\n  out y : audio\n";
  for (int i = 0; i < sends; ++i) t += "  param s" + std::to_string(i) + (levels ? " = -6 [-70..6]\n" : " = 0.5 [0..1]\n");
  t += "  a0 = x * 0\n";
  for (int i = 0; i < sends; ++i) {
    const std::string n = std::to_string(i), s = "s" + n;
    t += "  a" + std::to_string(i + 1) + " = gain_add(a" + n + ", x, " + s + (levels ? " <= -70 ? 0 : db_to_gain(" + s + ")" : "") + ", 0.002)\n";
  }
  return t + "  y = a" + std::to_string(sends) + "\n}\n";
}

// The same bits as the interpreter while the params step every few blocks and rest in between.
void playsAsInterpreted(const Compiled& c, const jit::CompileOptions& jo, jit::Compiler& with) {
  Setup st(c, 0, 0);
  st.paramAt = [](uint32_t slot, const ParamSlot& p, uint64_t t0, float base) {
    const uint64_t step = t0 / 1280 + slot;  // every 20 blocks, each param another step: as it is, half way down, at the bottom
    const auto bottom = static_cast<float>(p.hasRange ? p.rangeMin : 0.0);
    return step % 3 == 0 ? base : step % 3 == 1 ? 0.5f * (base + bottom) : bottom;
  };
  for (const uint32_t block : {64u, 37u}) {
    INFO(c.name << " block " << block);
    const InterpRun interp = runInterp(st, 8000, block, 1024);
    REQUIRE_MESSAGE(interp.error.empty(), interp.error);
    const InterpRun run = runInterp(st, 8000, block, 1024, jitBuilder(jo, &with));
    REQUIRE_MESSAGE(run.error.empty(), run.error);
    CHECK(run.rtViolations == 0);
    CHECK(bitDifferences(interp.streams, run.streams) == 0);
  }
}
}  // namespace

namespace {
// While it lives, the lowest free address space is one gap of 64 KiB with everything within 8 GB of it taken (reserved only).
struct SpaceInPieces {
  static constexpr uintptr_t kGap = 64 * 1024, kSpan = uintptr_t{8} << 30;
  std::vector<void*> taken;
  bool apart = false;  // the system gives the gap first, then what is past the taken space
  SpaceInPieces() {
    taken.reserve(4096);
    void* const gap = VirtualAlloc(nullptr, kGap, MEM_RESERVE, PAGE_NOACCESS);
    const uintptr_t at0 = reinterpret_cast<uintptr_t>(gap), limit = at0 + kSpan;
    for (uintptr_t at = at0 > kSpan ? at0 - kSpan : kGap; at < limit;) {
      MEMORY_BASIC_INFORMATION m{};
      if (VirtualQuery(reinterpret_cast<void*>(at), &m, sizeof m) == 0) break;
      const uintptr_t base = reinterpret_cast<uintptr_t>(m.BaseAddress), end = base + m.RegionSize;
      const uintptr_t from = (std::max(at, base) + kGap - 1) / kGap * kGap, to = std::min(end, limit);
      if (m.State == MEM_FREE && to >= from + kGap)
        if (void* r = VirtualAlloc(reinterpret_cast<void*>(from), (to - from) / kGap * kGap, MEM_RESERVE, PAGE_NOACCESS)) taken.push_back(r);
      at = end;
    }
    VirtualFree(gap, 0, MEM_RELEASE);
    void* const first = VirtualAlloc(nullptr, kGap, MEM_RESERVE, PAGE_NOACCESS);
    void* const second = VirtualAlloc(nullptr, kGap, MEM_RESERVE, PAGE_NOACCESS);
    const uintptr_t x = reinterpret_cast<uintptr_t>(first), y = reinterpret_cast<uintptr_t>(second);
    apart = x != 0 && y != 0 && (x > y ? x - y : y - x) > (uintptr_t{4} << 30);
    if (first != nullptr) VirtualFree(first, 0, MEM_RELEASE);
    if (second != nullptr) VirtualFree(second, 0, MEM_RELEASE);
  }
  ~SpaceInPieces() {
    for (void* r : taken) VirtualFree(r, 0, MEM_RELEASE);
  }
};
}  // namespace

TEST_CASE("jit: code linked where the free address space is in pieces more than 4 GB apart plays, compiled or from the cache") {
  // An object's unwind records name its code and its unwind info as 32-bit offsets. With a block of memory per section they
  // could be further apart than that in a process of several GB, and LLVM then ends the process ("relocation requires an
  // ordered section layout": the fuzz of the song of ticket 2026-12-24_12-35-59).
  const Compiled c = compileText(mixedChain(40)), other = compileText(mixedChain(5));
  const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("pq_jit_pieces_" + std::to_string(GetCurrentProcessId()));
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  jit::CompilerConfig cached;
  cached.cache.dir = dir;
  {
    auto first = jit::Compiler::create(cached);
    REQUIRE(first.ok());
    REQUIRE(first.value()->compile(c.sched, {}).ok());  // (into the cache)
  }
  for (const bool disk : {false, true}) {
    CAPTURE(disk);
    auto open = jit::Compiler::create(disk ? cached : jit::CompilerConfig{});
    REQUIRE(open.ok());
    REQUIRE(open.value()->compile(other.sched, {}).ok());  // (its own allocations are made before the space is taken)
    const uint64_t hits = open.value()->counters().diskHits;
    bool apart = false;
    auto img = [&] {
      const SpaceInPieces pieces;
      apart = pieces.apart;
      return open.value()->compile(c.sched, {});
    }();
    CHECK(apart);
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? std::string() : img.error().message));
    CHECK((open.value()->counters().diskHits > hits) == disk);
    playsAsInterpreted(c, {}, *open.value());
  }
  std::filesystem::remove_all(dir, ec);
}

TEST_CASE("jit: a first image refused for its stack with its callees is compiled at the final level, not left to the interpreter") {
  // The unit of ticket 2026-12-24_12-35-59: its quick code kept the bound alone and passed it (131456 of 131072 bytes) with the
  // part it calls: the compile failed and the unit was interpreted for good. The bound is lowered to one byte under what the
  // quick image of this chain uses, so its deepest call (a stage function + a part) is refused and neither of them alone is.
  const Compiled c = compileText(mixedChain(300));
  jit::CompilerConfig cfg;
  cfg.tierInstructions = 0;
  auto open = jit::Compiler::create(cfg);
  REQUIRE(open.ok());
  jit::CompileOptions first;
  first.quickFirst = true;
  jit::CompileStats quick, full;
  REQUIRE(open.value()->compile(c.sched, first, &quick).ok());
  REQUIRE(quick.quickTier);
  CHECK(quick.stackRetries == 0);
  REQUIRE(compiler().compile(c.sched, {}, &full).ok());
  REQUIRE(full.stackBytes < quick.stackBytes);
  cfg.maxStackBytes = quick.stackBytes - 1;
  auto tight = jit::Compiler::create(cfg);
  REQUIRE(tight.ok());
  jit::CompileStats st;
  auto img = tight.value()->compile(c.sched, first, &st);
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? std::string() : img.error().message));
  CHECK(st.stackRetries == 1);
  CHECK_FALSE(st.quickTier);
  CHECK_FALSE(st.refine);  // nothing better to compile later
  CHECK(st.stackBytes <= cfg.maxStackBytes);
  playsAsInterpreted(c, first, *tight.value());
  // Too deep at the final level too: refused, with the reason.
  cfg.maxStackBytes = 8;
  auto none = jit::Compiler::create(cfg);
  REQUIRE(none.ok());
  auto refused = none.value()->compile(c.sched, first);
  REQUIRE_FALSE(refused.ok());
  CHECK(refused.error().message.find("bytes of stack") != std::string::npos);
}

TEST_CASE("jit: 130 sends into one bus compile at both tiers and play what the interpreter plays") {
  const Compiled c = compileText(sendBus(130));
  jit::CompilerConfig cfg;
  cfg.tierInstructions = 0;
  auto tiered = jit::Compiler::create(cfg);
  REQUIRE(tiered.ok());
  jit::CompileOptions first;
  first.quickFirst = true;
  jit::CompileStats quick, full;
  auto img = tiered.value()->compile(c.sched, first, &quick);
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? std::string() : img.error().message));
  REQUIRE(compiler().compile(c.sched, {}, &full).ok());
  MESSAGE("130 sends: first image " << quick.stackBytes << " B of stack (" << quick.stackRetries << " retries), final "
                                    << full.stackBytes << " B, " << full.irInstructions << " IR instructions");
  CHECK(quick.stackBytes <= jit::kMaxStackBytes);
  CHECK(full.stackBytes <= jit::kMaxStackBytes);
  playsAsInterpreted(c, {}, compiler());
  playsAsInterpreted(c, first, *tiered.value());
}

TEST_CASE("jit: a loop holds at most a few smoothed gains: a bus of 130 sends needs no more stack than one of 16") {
  // Before, 256 gains were one loop: its stack grew with the sends (22.5 KB for a return of 129 stereo ones).
  jit::CompileStats few, many;
  REQUIRE(compiler().compile(withoutRamps(compileText(sendBus(16, false))).sched, {}, &few).ok());
  REQUIRE(compiler().compile(withoutRamps(compileText(sendBus(130, false))).sched, {}, &many).ok());
  MESSAGE("16 sends: " << few.stackBytes << " B of stack, " << few.irInstructions << " IR; 130: " << many.stackBytes << " B, "
                       << many.irInstructions << " IR");
  CHECK(many.stackBytes <= 2 * few.stackBytes + 1024);
  playsAsInterpreted(compileText(sendBus(130, false)), {}, compiler());  // the gains moving and resting, with their ramps
}

namespace {
uint64_t processPageFaults() {
  PROCESS_MEMORY_COUNTERS pmc{};
  pmc.cb = sizeof pmc;
  return GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc) ? pmc.PageFaultCount : 0;
}
// A frame of `bytes` (a stage function at the bound): _alloca probes it page by page (__chkstk, as the JIT's probes
// do) and every page is written once.
__declspec(noinline) uint32_t deepFrame(size_t bytes) noexcept {  // RT-safe on a pre-faulted thread
  auto* p = static_cast<volatile char*>(_alloca(bytes));
  for (size_t off = 0; off < bytes; off += pq::kStackPageBytes) p[off] = static_cast<char>(off);
  return static_cast<uint32_t>(p[bytes / 2]);
}
}  // namespace

TEST_CASE("SW.J8: audio threads pre-fault their stack: a stage code with stack probes and a frame at the bound run without a page fault") {
  // The quick-tier image of the corpus patch (global stages: the runner runs them without voices) with the deepest
  // stack per call; it has probes (CodeGenOptLevel None).
  jit::CompilerConfig tierAll;
  tierAll.tierInstructions = 0;
  auto tiered = jit::Compiler::create(tierAll);
  REQUIRE(tiered.ok());
  std::vector<std::string> skipped;
  std::unique_ptr<eng::ProgramImage> img;
  jit::CompileStats best;
  for (const fs::path& path : allPatchFiles())
    for (const Compiled& c : compileFile(path, 48000.0, skipped)) {
      if (voicesFor(c) != 0) continue;
      jit::CompileOptions o;
      o.quickFirst = true;
      o.maxBlockFrames = 64;
      jit::CompileStats cs;
      auto r = tiered.value()->compile(c.sched, o, &cs);
      REQUIRE(r.ok());
      if (cs.stackBytes > best.stackBytes) best = cs, img = std::move(r.value());
    }
  REQUIRE(img != nullptr);
  MESSAGE("deepest quick-tier global image: " << best.stackBytes << " B per call, probes " << best.stackProbes);
  CHECK(best.stackProbes);
  CHECK(best.stackBytes > pq::kStackPageBytes);
  eng::ImageRunner runner;
  REQUIRE(runner.prepare(img.get(), 0, 2));
  std::vector<float> l(64), r(64);
  float* outs[2] = {l.data(), r.data()};
  int64_t t = 0;
  auto block = [&] {
    const eng::AudioBlock blk{nullptr, 0, outs, 2, 64, t};
    t += 64;
    runner.process(blk);
  };
  for (int b = 0; b < 8; ++b) block();  // warm: the image's state, code and the runner's buffers are resident

  // A thread that is not ours (a driver's callback thread): its first engine entry pre-faults (ensureAudioStack);
  // after it, the image's blocks and a frame at the bound fault nothing. Process-wide counter: the best of 5 threads.
  auto driverThread = [&](bool prefault) {
    uint64_t delta = 0, violations = 0;
    std::thread th([&] {
      pq::DenormalGuard dg;
      bool touched = false;
      if (prefault) CHECK(pq::alloc_trap::countRtViolations([&] { touched = pq::ensureAudioStack(); }) == 0);
      if (prefault) CHECK(touched);
      const uint64_t before = processPageFaults();
      violations = pq::alloc_trap::countRtViolations([&] {
        for (int b = 0; b < 4; ++b) block();
        (void)deepFrame(jit::kMaxStackBytes);
      });
      delta = processPageFaults() - before;
      if (prefault) CHECK_FALSE(pq::ensureAudioStack());  // once per thread
    });
    th.join();
    CHECK(violations == 0);
    return delta;
  };
  uint64_t best0 = UINT64_MAX, control = UINT64_MAX;
  for (int i = 0; i < 5 && best0 != 0; ++i) best0 = std::min(best0, driverThread(true));
  for (int i = 0; i < 3; ++i) control = std::min(control, driverThread(false));
  MESSAGE("page faults across 4 blocks + a " << jit::kMaxStackBytes << "-byte frame: pre-faulted " << best0
                                            << ", fresh thread without it " << control);
  CHECK(best0 == 0);
  CHECK(control >= jit::kMaxStackBytes / pq::kStackPageBytes / 2);  // the measurement sees stack growth

  // An audio worker (created with its stack committed, pre-faulted at start): tasks at the bound fault nothing.
  eng::AudioWorkers::Config wc;
  wc.threads = 2;
  wc.realtime = false;
  auto workers = eng::AudioWorkers::create(wc);
  REQUIRE(workers.ok());
  eng::AudioWorkers& pool = *workers.value();
  for (int spin = 0; spin < 2000 && pool.stats().parks == 0; ++spin) Sleep(1);  // started and parked
  REQUIRE(pool.stats().parks > 0);
  pq::resetAudioStackForTests();
  pq::ensureAudioStack();  // the caller (worker 0) is a device thread: its first entry
  const eng::TaskGraph g = eng::TaskGraph::build(64, {});
  struct Ctx {
    std::atomic<uint32_t> poolTasks{0};
  } ctx;
  const eng::TaskRunner tr{[](void* user, uint32_t, uint32_t worker) noexcept {
                             const uint64_t until = __rdtsc() + 200000;  // ~50 µs: the helper takes some
                             (void)deepFrame(jit::kMaxStackBytes);
                             while (__rdtsc() < until) _mm_pause();
                             if (worker != 0) static_cast<Ctx*>(user)->poolTasks.fetch_add(1);
                           },
                           &ctx};
  uint64_t poolBest = UINT64_MAX;
  for (int i = 0; i < 5 && (poolBest != 0 || ctx.poolTasks.load() == 0); ++i) {
    const uint64_t before = processPageFaults();
    const uint64_t v = pq::alloc_trap::countRtViolations([&] { pool.run(g, tr); });
    poolBest = std::min(poolBest, processPageFaults() - before);
    CHECK(v == 0);
  }
  MESSAGE("audio worker: page faults across a block of 64 tasks at the bound " << poolBest << ", tasks on the pool thread "
                                                                               << ctx.poolTasks.load());
  CHECK(ctx.poolTasks.load() > 0);
  CHECK(poolBest == 0);
}

TEST_CASE("jit: non-mask bool inputs (1.0f) mean the same in the inline code and the dsp kernels") {
  // Bools are masks (all ones / zero); an engine input that violates that (1.0f) used to select per byte in the dsp
  // kernels (pblendvb) and by the sign bit in the JIT (M1 review L5). Both now select by the sign bit, so 1.0f is false
  // everywhere and the backends agree bit for bit. The loops put the atoms in a per-sample region, where the JIT
  // generates them inline and the interpreter calls the kernels.
  const Compiled c = compileText(R"(patch NonMask {
  in b : bool audio
  out p : audio
  out k : audio
  out q : audio
  out t : audio
  pp = phasor(1000Hz, reset: b || z1(pp) > 2)
  kk = counter(b || z1(kk) > 100, reset: b, wrap: 5)
  qq = gate_to_real(clockdiv(b || z1(qq) > 2, 3))
  tt = gate_to_real(timer(b || z1(tt) > 2, 10))
  p = pp
  k = kk
  q = qq
  t = tt
})");
  std::vector<std::vector<float>> outs[2];
  for (int backend = 0; backend < 2; ++backend) {
    eng::InterpretOptions io;
    io.maxBlockFrames = 64;
    auto img = backend == 0 ? eng::buildInterpreted(c.sched, io) : jitBuilder()(c.sched, io);
    REQUIRE(img.ok());
    REQUIRE((*img)->io().globalOut.size() == 4);
    std::vector<float> in(64);
    std::vector<std::vector<float>> o(4, std::vector<float>(64));
    float* op[4] = {o[0].data(), o[1].data(), o[2].data(), o[3].data()};
    outs[backend].assign(4, {});
    for (int blk = 0; blk < 16; ++blk) {
      for (int f = 0; f < 64; ++f) in[f] = ((blk * 64 + f) / 7) % 2 ? 1.0f : 0.0f;  // 1.0f, not a mask
      const float* ip[1] = {in.data()};
      eng::ProcessContext ctx;
      ctx.frames = 64;
      ctx.in = ip;
      ctx.numIn = 1;
      ctx.out = op;
      ctx.numOut = 4;
      (*img)->process(ctx);
      for (int k = 0; k < 4; ++k) outs[backend][k].insert(outs[backend][k].end(), o[k].begin(), o[k].end());
    }
  }
  uint32_t nonZero = 0;
  for (int k = 0; k < 4; ++k) {
    INFO("output " << k);
    CHECK(std::memcmp(outs[0][k].data(), outs[1][k].data(), outs[0][k].size() * sizeof(float)) == 0);
    for (float x : outs[0][k]) nonZero += x != 0.0f;
  }
  CHECK(nonZero > 0);  // the phasor runs (1.0f has a clear sign bit: never a reset)
}

TEST_CASE("jit: M1 review kernel edge probes (delay size, sample_read rates and loops, mod, timer, NaN hz, fast_sin)") {
  kernel_probes::check(jitBuilder());
  // The inlined mod, timer, phasor/sine_hz and fast_sin and the called kernels match the interpreter bit for bit.
  for (const char* name : {"SrTiny", "LoopFast", "ModTiny", "TimerNan", "PhNan", "FastSinBig"}) {
    const Compiled& c = kernel_probes::probe(name);
    const InterpRun interp = kernel_probes::run(c, 4096, 64, {});
    INFO(name);
    CHECK(liveness_probes::bitEqual(interp.streams, kernel_probes::run(c, 4096, 64, jitBuilder()).streams));
  }
}

TEST_CASE("jit: FD.1 delay-bound probes: the same bits at every block size, and the interpreter's") {
  delay_bounds_probes::check(jitBuilder());
  for (const Compiled& c : delay_bounds_probes::probes())
    for (int paramSet : {0, 1}) {
      INFO(c.name << " params " << paramSet);
      CHECK(liveness_probes::bitEqual(delay_bounds_probes::run(c, paramSet, 4096, 64, {}).streams,
                                      delay_bounds_probes::run(c, paramSet, 4096, 64, jitBuilder()).streams));
    }
}

TEST_CASE("jit: FD.1b run-time loop bounds: the per-sample schedule's bits at every block size, and the interpreter's") {
  delay_bounds_probes::checkRuntime(jitBuilder());
  for (const delay_bounds_probes::RtCase& k : delay_bounds_probes::rtCases()) {
    INFO(k.name);
    const Compiled sub = delay_bounds_probes::rtCompiled(k, false);
    for (uint32_t block : {1024u, 64u, 37u})
      CHECK(liveness_probes::bitEqual(delay_bounds_probes::runRt(sub, k, block, {}).streams,
                                      delay_bounds_probes::runRt(sub, k, block, jitBuilder()).streams));
  }
}

TEST_CASE("jit: M1 review liveness probes (solve operands, voice outputs, stereo feedback delay, delay sub-block)") {
  liveness_probes::check(jitBuilder());
  // The stereo feedback delay compiles (it was "op 6: wrong input count") and matches the interpreter bit for bit,
  // with contraction on (the default) and off; so do the other probes.
  for (const char* name : {"StereoFb", "DelayLb", "SolveInplace", "SolveUnk2", "VoiceOut"}) {
    const Compiled& c = liveness_probes::probe(liveness_probes::probes(), name);
    const uint32_t voices = std::string(name) == "VoiceOut" ? 8u : 0u;
    const InterpRun interp = liveness_probes::run(c, voices, 4096, 64, {});
    for (bool contract : {true, false}) {
      INFO(name << " contract " << contract);
      jit::CompileOptions jo;
      jo.contract = contract;
      CHECK(liveness_probes::bitEqual(interp.streams, liveness_probes::run(c, voices, 4096, 64, jitBuilder(jo)).streams));
    }
  }
}

namespace {

pq::Result<std::unique_ptr<eng::ProgramImage>> jitUnit(void*, const Schedule& s, uint32_t maxBlock, uint32_t groups,
                                                       const eng::Resources* res) {
  jit::CompileOptions o;
  o.maxBlockFrames = maxBlock;
  o.maxVoiceGroups = groups;
  o.resources = res;
  o.contract = false;  // bit-identical to the interpreter
  return compiler().compile(s, o);
}

struct ProjectRig {
  std::unique_ptr<project_fixture::Project> proj;
  std::unique_ptr<eng::ProjectCompiler> compiler;
  std::vector<std::unique_ptr<eng::NoteListSource>> notes;
  std::unique_ptr<eng::ProjectProgram> program;
  int64_t time = 0;
  uint64_t rtViolations = 0;

  explicit ProjectRig(bool useJit) {
    const project_fixture::Options o{4, 3, 3, 1};
    proj = project_fixture::makeProject(o);
    REQUIRE(proj != nullptr);
    eng::ProjectCompileOptions co;
    co.sampleRate = 48000.0;
    co.maxBlockFrames = 64;
    co.voice.maxVoices = 8;
    if (useJit) co.backend = {&jitUnit, nullptr};
    compiler = std::make_unique<eng::ProjectCompiler>(co);
    auto b = compiler->build(proj->graph);
    REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
    eng::ProjectConfig pc;
    pc.sampleRate = 48000.0;
    pc.maxBlockFrames = 64;
    for (uint32_t k = 0; k < o.numTracks; ++k) {
      const float hz = 110.0f * (1.0f + 0.25f * static_cast<float>(k));
      notes.push_back(std::make_unique<eng::NoteListSource>(
          std::vector<eng::TimedNote>{{0, 3000, hz, 0.8f, 0.5f}, {1200, 4000, hz * 1.5f, 0.6f, 0.5f}}));
      pc.eventSources.push_back(notes.back()->source());
    }
    auto prog = eng::ProjectProgram::create(pc, b.value().layout);
    REQUIRE(prog.ok());
    program = std::move(prog.value());
    for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(program->publish(u, std::move(b.value().images[u])).ok());
  }
  void render(uint32_t frames, std::vector<float>& out) {
    std::vector<float> l(64), r(64);
    float* outs[2] = {l.data(), r.data()};
    for (uint32_t f = 0; f < frames; f += 64) {
      eng::AudioBlock ab;
      ab.out = outs;
      ab.numOut = 2;
      ab.frames = 64;
      ab.frameTime = time;
      rtViolations += pq::alloc_trap::countRtViolations([&] {
        pq::DenormalGuard dg;
        program->process(ab);
      });
      out.insert(out.end(), l.begin(), l.end());
      time += 64;
    }
  }
  void editLevel(uint32_t track, double level) {
    Patch& tp = *proj->trackPatches[track];
    for (NodeIndex n = 0; n < tp.nodeCount(); ++n)
      if (tp.node(n).kind == NodeKind::Const && tp.constant(n).literal == 0.15) {
        tp.constant(n) = Constant::real(level);
        return;
      }
    FAIL("no level constant");
  }
};

}  // namespace

TEST_CASE("jit: a per-track project on JIT units == interpreted units; an interpreter -> JIT unit swap after an edit") {
  ProjectRig j(true), in(false);
  std::vector<float> a, b;
  j.render(2048, a);
  in.render(2048, b);
  REQUIRE(a.size() == b.size());
  CHECK(std::memcmp(a.data(), b.data(), sizeof(float) * a.size()) == 0);
  // Edit track 1: the JIT project plays the interpreted unit at once, then swaps to its JIT image.
  j.editLevel(1, 0.5);
  in.editLevel(1, 0.5);
  const uint32_t tracks[] = {1};
  const eng::UnitBackend interpreter{};
  auto uj = j.compiler->update(j.proj->graph, tracks, &interpreter);
  auto ui = in.compiler->update(in.proj->graph, tracks);
  REQUIRE(uj.ok());
  REQUIRE(ui.ok());
  REQUIRE(uj.value().size() == 1);
  const uint32_t unit = uj.value()[0].unit;
  REQUIRE(j.program->publish(unit, std::move(uj.value()[0].image)).ok());
  REQUIRE(in.program->publish(unit, std::move(ui.value()[0].image)).ok());
  j.render(1024, a);
  in.render(1024, b);
  auto img = jitUnit(nullptr, *j.compiler->unit(unit).schedule, 64, eng::voiceGroupsFor(8), nullptr);
  REQUIRE(img.ok());
  auto bound = j.compiler->bind(unit, std::move(img.value()));
  REQUIRE(bound.ok());
  REQUIRE(j.program->publish(unit, std::move(bound.value())).ok());
  j.render(2048, a);
  in.render(2048, b);
  CHECK(j.program->unitStats(unit).swaps == 3);
  CHECK(j.program->unitStats(unit).crossfades == 2);
  CHECK(in.program->unitStats(unit).crossfades == 1);
  CHECK(std::memcmp(a.data(), b.data(), sizeof(float) * a.size()) == 0);
  CHECK(j.rtViolations == 0);
  CHECK(in.rtViolations == 0);
}
