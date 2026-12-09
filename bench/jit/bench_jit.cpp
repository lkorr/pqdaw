// T1b.1: LLVM JIT vs interpreter, cost per sample of the T1.7 benchmark patches, and compile times. Release build.
//   chain32        32-node global chain (mul/add/tanh/min…, audio rate), block 64
//   fm_voice ×8    PATCH_LANGUAGE §4 FmVoice (2 phasors, 2 sines, adsr from atoms: a per-sample loop), 8 voices
//   fm_voice ×64   the same, 64 voices = 8 groups
//   fm_osc ×8      FmVoice's oscillators without the adsr (no per-sample loop)
//   comb_delay     feedback comb through a delay line (loop in sub-blocks of 119 frames)
//   loop_z1        one-pole feedback through z1 (per-sample loop, 3 ops)
//   zdf_tanh       nonlinear ZDF one-pole: per-sample solve (6 Newton iterations; tangents since T1b.1-fix1)
//   chain32_fast   chain32 with fast_ transcendentals (everything inline)
//   mx15 …         MX.15: a delay of 16 samples as 16 chained z1 vs one delay_whole (feed-forward, feedback), and 1 sample
// T1b.1-fix1: the same at the default IR level with contraction opted in (`+contract`) and at machine-code levels
// 1–3 (`cgN`).
// T1b.2 (`voice-code`): voice patches at 8 and 64 voices with every jit::VoiceCode — the scalar-lane baseline
// ("scalar JIT": one voice lane per call, scalar code), groups (<8 x float>, T1b.1), pairs on 256-bit halves and on
// 512-bit registers — plus the interpreter; speed-ups against the scalar baseline. Patches: osc_filter (phasor saw
// + sine sub into a TPT SVF low-pass), fm_voice, and the M1 review's proto-Operator (4 FM operators, 4 ADSRs, SVF,
// LFO; docs/reviews/M1/probes/proto_operator.pqp) as the SPEC §13 calibration row. Compile time: 100- and 1000-step mixed chains (element-wise, z1, a one-pole loop every 10 steps) at
// O1/O2/O3, and the 100-step chain and the M1 review's 1200-input mux at every machine-code level.
// FD.1 (`fd1/`, run with the filter "fd1"): feedback loops whose sub-block comes from the interval analysis of the
// delay time and the cut choice (pq/graph/schedule.h "Loop"), each scheduled per sample (ScheduleOptions::
// maxLoopSubBlock = 1: what every one of these was before FD.1, their times being a lerp, a product with a sine or a
// pack) and sub-blocked, on both backends: tap_lerp (a Delay-Tap-like echo: delay_fade, time = lerp(ms, sync, mode),
// floor 10 ms, through a gain), tap_mod (time · (1 + 0.01 · sine)), fdn8 / fdn16 (one width-N delay line, a pack of N
// times · size, add / sub butterflies, a loop gain), fdn8_stages (plus a 3 … 17-sample stage delay per lane).
// FD.1b (`fd1b/`, filter "fd1b"): loops whose delay time has no compile-time floor (the stock Delay Tap: Time 0 … 5 s,
// a tempo-synced time), per sample, on compile-time bounds only (FD.1: per sample too) and on run-time bounds
// (pq/graph/schedule.h "Run-time bounds"): tap_250ms / tap_20ms (the Tap's echo loop through a gain), fdn8 / fdn16 /
// fdn8_stages (FD.1's networks with delay_fade taps and a Size that reaches 0), and tap_0 / fdn at size 0 (the tap at
// its 1-sample floor: the loop runs per sample either way, the difference is what asking costs).
// FD.4 (`fd4/`, filter "fd4"): the Matrix module's atoms (pq/document/modules.h "the Matrix": the rotation butterflies
// with c, s from a Mix param, whole-sample stage delays (FD.6; allpass before) whose times are constants × a Smear param, as the module lowers) in
// the same width-N loop: loop8 / loop16 (the loop alone: the baseline), matrix8 / matrix16 at 1, 2 and 4 stages; the
// Matrix's own cost is the difference to the baseline.
#include <cmath>
#include <cstdio>
#include <string>
#include <tuple>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/core/denormal_guard.h"
#include "pq/dsp/atoms.h"
#include "pq/engine/interpreter.h"
#include "pq/graph/infer.h"
#include "pq/graph/optimise.h"
#include "pq/graph/parse.h"
#include "pq/graph/schedule.h"
#include "pq/jit/compiler.h"
#include "pq_bench.h"

using namespace pq;
namespace g = pq::graph;
namespace e = pq::engine;

namespace {

constexpr uint32_t kBlock = 64;
std::string gFilter;  // run only benchmarks whose name contains this (first argument; "--compile": compile times only)

g::Schedule scheduleOf(const std::string& text, const g::ScheduleOptions& so = {}) {
  auto parsed = g::parse(text, "bench.pqp");
  if (!parsed) {
    std::fprintf(stderr, "%s\n", parsed.error().message.c_str());
    std::exit(1);
  }
  g::PatchLibrary lib;
  lib.add(*parsed);
  g::InferOptions io;
  io.library = &lib;
  auto typed = g::infer(parsed->patches[0], io);
  if (!typed) std::exit(2);
  g::OptimiseOptions oo;
  oo.sampleRate = 48000.0;
  auto opt = g::optimise(std::move(typed.value()), oo);
  if (!opt) std::exit(3);
  auto s = g::schedule(opt.value(), so);
  if (!s) {
    std::fprintf(stderr, "%s\n", s.error().message.c_str());
    std::exit(4);
  }
  return std::move(s.value());
}

// One compiler per machine-code level (CompilerConfig::codeGenLevel); `compiler()` is the default one.
jit::Compiler& compilerAt(uint32_t codeGenLevel) {
  static std::unique_ptr<jit::Compiler> c[4];
  if (!c[codeGenLevel]) {
    auto r = jit::Compiler::create({codeGenLevel});
    if (!r) {
      std::fprintf(stderr, "%s\n", r.error().message.c_str());
      std::exit(6);
    }
    c[codeGenLevel] = std::move(r.value());
  }
  return *c[codeGenLevel];
}
jit::Compiler& compiler() { return compilerAt(jit::CompilerConfig::kDefaultCodeGenLevel); }

// Runs blocks of kBlock frames with a sine input, `voices` voices (gates held, staggered pitches).
bench::Stats runImage(e::ProgramImage& img, uint32_t voices) {
  const uint32_t groups = voices ? (voices + 7) / 8 : 1;
  const e::ImageInterface& io = img.io();
  std::vector<std::vector<float>> in(io.globalIn.size(), std::vector<float>(kBlock)), out(io.globalOut.size(), std::vector<float>(kBlock));
  std::vector<const float*> inP;
  std::vector<float*> outP;
  for (auto& b : in) {
    for (uint32_t i = 0; i < kBlock; ++i) b[i] = 0.5f * std::sin(0.05f * static_cast<float>(i));
    inP.push_back(b.data());
  }
  for (auto& b : out) outP.push_back(b.data());
  std::vector<std::vector<std::vector<float>>> sig(groups, std::vector<std::vector<float>>(e::kVoiceSignalCount, std::vector<float>(kBlock * 8)));
  std::vector<std::vector<std::vector<float>>> vout(groups, std::vector<std::vector<float>>(io.voiceOut.size(), std::vector<float>(kBlock * 8)));
  std::vector<std::vector<const float*>> sigP(groups);
  std::vector<std::vector<float*>> voutP(groups);
  std::vector<e::VoiceGroupIO> gio(groups);
  for (uint32_t gi = 0; gi < groups; ++gi) {
    for (uint32_t f = 0; f < kBlock; ++f)
      for (uint32_t l = 0; l < 8; ++l) {
        const uint32_t v = gi * 8 + l;
        sig[gi][static_cast<size_t>(e::VoiceSignal::Hz)][f * 8 + l] = 110.0f * (1.0f + 0.1f * static_cast<float>(v));
        sig[gi][static_cast<size_t>(e::VoiceSignal::Gate)][f * 8 + l] = dsp::boolMask(v < voices);
        sig[gi][static_cast<size_t>(e::VoiceSignal::Velocity)][f * 8 + l] = 0.8f;
      }
    for (auto& b : sig[gi]) sigP[gi].push_back(b.data());
    for (auto& b : vout[gi]) voutP[gi].push_back(b.data());
    gio[gi].laneMask = 0xFF;
    gio[gi].signals = sigP[gi].data();
    gio[gi].out = voutP[gi].data();
    gio[gi].numOut = static_cast<uint32_t>(voutP[gi].size());
  }
  e::VoiceTable vt;
  vt.groups = gio.data();
  vt.numGroups = voices ? groups : 0;
  e::ProcessContext ctx;
  ctx.frames = kBlock;
  ctx.in = inP.data();
  ctx.numIn = static_cast<uint32_t>(inP.size());
  ctx.out = outP.data();
  ctx.numOut = static_cast<uint32_t>(outP.size());
  ctx.voices = voices ? &vt : nullptr;
  DenormalGuard dg;
  const bench::Stats s = bench::measure([&] { img.process(ctx); }, kBlock);
  if (!out.empty()) bench::doNotOptimize(out[0][kBlock - 1]);
  return s;
}

const char* voiceCodeName(jit::VoiceCode vc) {
  switch (vc) {
    case jit::VoiceCode::ScalarLanes: return "scalar-lanes";
    case jit::VoiceCode::Groups: return "groups";
    case jit::VoiceCode::Pairs256: return "pairs256";
    case jit::VoiceCode::Pairs512: return "pairs512";
    default: return "auto";
  }
}

// T1b.2: one voice patch with every voice code (and the interpreter), at `voices` voices.
void runVoiceCodes(const char* name, const std::string& text, uint32_t voices) {
  const std::string full = std::string("voice-code/") + name + " x" + std::to_string(voices);
  if (!gFilter.empty() && full.find(gFilter) == std::string::npos) return;
  const uint32_t groups = (voices + 7) / 8;
  const g::Schedule sched = scheduleOf(text);
  e::InterpretOptions eo;
  eo.maxBlockFrames = kBlock;
  eo.maxVoiceGroups = groups;
  auto interp = e::buildInterpreted(sched, eo);
  if (!interp) std::exit(5);
  const double per = static_cast<double>(voices);
  char label[160];
  std::snprintf(label, sizeof label, "%s interp (%zu ops)", full.c_str(), sched.ops.size());
  const bench::Stats si = runImage(**interp, voices);
  bench::report(label, {si.medianNs / per, si.minNs / per}, "ns/voice-sample");
  double scalarNs = 0;
  for (jit::VoiceCode vc : {jit::VoiceCode::ScalarLanes, jit::VoiceCode::Groups, jit::VoiceCode::Pairs256, jit::VoiceCode::Pairs512}) {
    jit::CompileOptions jo;
    jo.maxBlockFrames = kBlock;
    jo.maxVoiceGroups = groups;
    jo.voiceCode = vc;
    jit::CompileStats cs;
    auto img = compiler().compile(sched, jo, &cs);
    if (!img) {
      std::printf("      %s: %s\n", voiceCodeName(vc), img.error().message.c_str());
      continue;
    }
    const bench::Stats sj = runImage(**img, voices);
    if (vc == jit::VoiceCode::ScalarLanes) scalarNs = sj.medianNs;
    std::snprintf(label, sizeof label, "%s %s", full.c_str(), voiceCodeName(vc));
    bench::report(label, {sj.medianNs / per, sj.minNs / per}, "ns/voice-sample");
    std::printf("      %.1fx the scalar lanes, %.1fx the interpreter; compile %.1f ms, %u paired stages, %llu B code\n",
                scalarNs > 0 ? scalarNs / sj.medianNs : 0.0, si.medianNs / sj.medianNs, cs.totalMs, cs.pairedStages,
                static_cast<unsigned long long>(cs.objectBytes));
  }
}

void runBench(const char* name, const std::string& text, uint32_t voices, uint32_t optLevel = 2, bool contract = false,
              uint32_t codeGenLevel = jit::CompilerConfig::kDefaultCodeGenLevel) {
  if (!gFilter.empty() && std::string(name).find(gFilter) == std::string::npos) return;
  const uint32_t groups = voices ? (voices + 7) / 8 : 1;
  const g::Schedule sched = scheduleOf(text);
  e::InterpretOptions eo;
  eo.maxBlockFrames = kBlock;
  eo.maxVoiceGroups = groups;
  auto interp = e::buildInterpreted(sched, eo);
  if (!interp) std::exit(5);
  jit::CompileOptions jo;
  jo.maxBlockFrames = kBlock;
  jo.maxVoiceGroups = groups;
  jo.optLevel = optLevel;
  jo.contract = contract;
  jit::CompileStats cs;
  auto img = compilerAt(codeGenLevel).compile(sched, jo, &cs);
  if (!img) {
    std::fprintf(stderr, "%s\n", img.error().message.c_str());
    std::exit(7);
  }
  const bench::Stats si = runImage(**interp, voices);
  const bench::Stats sj = runImage(**img, voices);
  const double per = voices > 1 ? static_cast<double>(voices) : 1.0;
  const char* unit = voices > 1 ? "ns/voice-sample" : "ns/sample";
  char label[128];
  std::snprintf(label, sizeof label, "interp/%s (%zu ops)", name, sched.ops.size());
  bench::report(label, {si.medianNs / per, si.minNs / per}, unit);
  const bool cgDefault = codeGenLevel == jit::CompilerConfig::kDefaultCodeGenLevel;
  std::snprintf(label, sizeof label, "jit-O%u%s%s%s/%s", optLevel, contract ? "+contract" : "", cgDefault ? "" : "-cg",
                cgDefault ? "" : std::to_string(codeGenLevel).c_str(), name);
  bench::report(label, {sj.medianNs / per, sj.minNs / per}, unit);
  std::printf("      speed-up %.1fx; compile %.1f ms (IR %.1f, opt %.1f, machine code %.1f); %u ops inline, %u called\n",
              si.medianNs / sj.medianNs, cs.totalMs, cs.codegenMs, cs.optimiseMs, cs.machineCodeMs, cs.inlinedOps, cs.calledOps);
}

// FD.1: one patch, per sample and sub-blocked, interpreter and JIT. Returns the sub-blocked JIT's ns/sample (0: filtered
// out).
double runFd1(const char* name, const std::string& text, const char* family = "fd1") {
  if (!gFilter.empty() && (std::string(family) + "/" + name).find(gFilter) == std::string::npos) return 0.0;
  double ns[2][2] = {};
  uint32_t sub[2] = {};
  for (int mode = 0; mode < 2; ++mode) {
    g::ScheduleOptions so;
    so.maxLoopSubBlock = mode == 0 ? 1u : 0u;
    const g::Schedule sched = scheduleOf(text, so);
    for (const g::Region& r : sched.regions)
      if (r.kind == g::RegionKind::Loop) sub[mode] = r.subBlock;
    e::InterpretOptions eo;
    eo.maxBlockFrames = kBlock;
    auto interp = e::buildInterpreted(sched, eo);
    if (!interp) std::exit(5);
    jit::CompileOptions jo;
    jo.maxBlockFrames = kBlock;
    auto img = compiler().compile(sched, jo);
    if (!img) {
      std::fprintf(stderr, "%s\n", img.error().message.c_str());
      std::exit(7);
    }
    const bench::Stats si = runImage(**interp, 0);
    const bench::Stats sj = runImage(**img, 0);
    ns[mode][0] = si.medianNs, ns[mode][1] = sj.medianNs;
    char label[160];
    const char* how = mode == 0 ? "per-sample" : "sub-blocked";
    std::snprintf(label, sizeof label, "interp/%s/%s %s (sub-block %u, %zu ops)", family, name, how, sub[mode], sched.ops.size());
    bench::report(label, {si.medianNs, si.minNs}, "ns/sample");
    std::snprintf(label, sizeof label, "jit/%s/%s %s (sub-block %u)", family, name, how, sub[mode]);
    bench::report(label, {sj.medianNs, sj.minNs}, "ns/sample");
  }
  std::printf("      sub-blocked vs per-sample: interpreter %.1fx, JIT %.1fx\n", ns[0][0] / ns[1][0], ns[0][1] / ns[1][1]);
  return ns[1][1];
}

// FD.1b: one patch whose delay time has no compile-time floor, on three schedules — per sample (maxLoopSubBlock = 1),
// compile-time bounds only (FD.1: ScheduleOptions::runtimeLoopBounds = false) and run-time bounds (the default) —
// interpreter and JIT.
void runFd1b(const char* name, const std::string& text) {
  if (!gFilter.empty() && (std::string("fd1b/") + name).find(gFilter) == std::string::npos) return;
  double ns[3][2] = {};
  const char* const how[3] = {"per-sample", "compile-time bounds", "run-time bounds"};
  for (int mode = 0; mode < 3; ++mode) {
    g::ScheduleOptions so;
    so.maxLoopSubBlock = mode == 0 ? 1u : 0u;
    so.runtimeLoopBounds = mode == 2;
    const g::Schedule sched = scheduleOf(text, so);
    uint32_t sub = 0, bounds = 0;
    for (const g::Region& r : sched.regions)
      if (r.kind == g::RegionKind::Loop) sub = r.subBlock, bounds += r.numBounds;
    e::InterpretOptions eo;
    eo.maxBlockFrames = kBlock;
    auto interp = e::buildInterpreted(sched, eo);
    if (!interp) std::exit(5);
    jit::CompileOptions jo;
    jo.maxBlockFrames = kBlock;
    auto img = compiler().compile(sched, jo);
    if (!img) {
      std::fprintf(stderr, "%s\n", img.error().message.c_str());
      std::exit(7);
    }
    const bench::Stats si = runImage(**interp, 0);
    const bench::Stats sj = runImage(**img, 0);
    ns[mode][0] = si.medianNs, ns[mode][1] = sj.medianNs;
    char what[64];
    if (bounds != 0) std::snprintf(what, sizeof what, "%u delay line%s asked", bounds, bounds == 1 ? "" : "s");
    else std::snprintf(what, sizeof what, "sub-block %u", sub);
    char label[200];
    std::snprintf(label, sizeof label, "interp/fd1b/%s %s (%s, %zu ops)", name, how[mode], what, sched.ops.size());
    bench::report(label, {si.medianNs, si.minNs}, "ns/sample");
    std::snprintf(label, sizeof label, "jit/fd1b/%s %s (%s)", name, how[mode], what);
    bench::report(label, {sj.medianNs, sj.minNs}, "ns/sample");
  }
  std::printf("      run-time bounds vs per-sample: interpreter %.2fx, JIT %.2fx (%+.2f ns/sample on the JIT)\n",
              ns[0][0] / ns[2][0], ns[0][1] / ns[2][1], ns[2][1] - ns[0][1]);
}

// FD.4: the Matrix module's atoms in an N-lane loop (one width-N main delay line, a pack of N times · size, a loop
// gain): `stages` Mix stages of rotation butterflies (c, s from the Mix param, once per stage as the module computes
// them) with an allpass stage delay line between two (times: constants · Smear · 2^(k − 1)). stages 0: the loop alone.
std::string matrixLoop(int n, int stages) {
  const double ms[16] = {29.7, 37.1, 41.1, 43.7, 53.3, 59.9, 61.3, 67.1, 71.9, 73.3, 79.1, 83.9, 89.3, 97.7, 101.9, 107.3};
  auto id = [](const std::string& p, int i) { return p + std::to_string(i); };
  std::string t = "patch MatrixLoop {\n  in x : audio\n  param g = 0.4 [0..0.5]\n  param size = 1 [1..4]\n"
                  "  param mix = 1 [0..1]\n  param smear = 8ms [0ms..50ms]\n  out y : audio\n";
  std::string times, fb;
  for (int i = 0; i < n; ++i) {
    times += (i ? ", " : "") + std::to_string(ms[i]) + "ms";
    fb += (i ? ", " : "") + id("m", i);
  }
  t += "  d = delay((" + fb + "), (" + times + ") * size, 0.5s)\n";
  std::string cur = "v0_";
  for (int i = 0; i < n; ++i) t += "  " + id(cur, i) + " = d[" + std::to_string(i) + "]\n";
  int level = 0;
  for (int k = 1; k <= stages; ++k) {
    const std::string K = std::to_string(k);
    if (k > 1) {
      std::string in, fr;
      for (int i = 0; i < n; ++i) {
        in += (i ? ", " : "") + id(cur, i);
        fr += (i ? ", " : "") + std::to_string((((i * 5 + 3 * k) % n) + 0.37 + 0.031 * i) / n);
      }
      t += "  dl" + K + " = delay_whole((" + in + "), (" + fr + ") * (smear * " + std::to_string(1 << (k - 2)) + "), " +
           std::to_string(0.05 * (1 << (k - 2))) + "s)\n";
      cur = "v" + std::to_string(++level) + "_";
      for (int i = 0; i < n; ++i) t += "  " + id(cur, i) + " = dl" + K + "[" + std::to_string(i) + "]\n";
    }
    t += "  s" + K + " = sin(mix * 0.7853981633974483)\n  ns" + K + " = -s" + K + "\n  c" + K + " = sqrt(max(muladd(ns" + K +
         ", s" + K + ", 1), 0))\n";
    for (int span = 1; span < n; span *= 2) {
      const std::string out = "v" + std::to_string(++level) + "_";
      for (int i = 0; i < n; ++i)
        t += "  " + id(out, i) + " = " +
             ((i & span) == 0 ? "muladd(ns" + K + ", " + id(cur, i + span) + ", c" + K + " * " + id(cur, i) + ")"
                              : "muladd(s" + K + ", " + id(cur, i - span) + ", c" + K + " * " + id(cur, i) + ")") +
             "\n";
      cur = out;
    }
  }
  for (int i = 0; i < n; ++i) t += "  " + id("m", i) + " = x + " + id(cur, i) + " * g\n";
  t += "  y = v0_0";
  for (int i = 1; i < n; ++i) t += " + " + id("v0_", i);
  return t + "\n}\n";
}

// An N-lane feedback delay network on one width-N delay line (N a power of two ≤ 16): a pack of N times scaled by
// `size`, log2(N) add / sub butterfly stages, a loop gain; `stages`: a short stage delay per lane behind the matrix.
std::string fdn(int n, bool stages) {
  const double ms[16] = {29.7, 37.1, 41.1, 43.7, 53.3, 59.9, 61.3, 67.1, 71.9, 73.3, 79.1, 83.9, 89.3, 97.7, 101.9, 107.3};
  auto id = [](const std::string& p, int i) { return p + std::to_string(i); };
  std::string t = "patch Fdn {\n  in x : audio\n  param g = 0.4 [0..0.5]\n  param size = 1 [1..4]\n  out y : audio\n";
  std::string times, fb, st, stIn;
  for (int i = 0; i < n; ++i) {
    times += (i ? ", " : "") + std::to_string(ms[i]) + "ms";
    fb += (i ? ", " : "") + id("m", i);
  }
  t += "  d = delay((" + fb + "), (" + times + ") * size, 0.5s)\n";
  for (int i = 0; i < n; ++i) t += "  " + id("h0_", i) + " = d[" + std::to_string(i) + "]\n";
  int stage = 0;
  for (int span = 1; span < n; span *= 2, ++stage) {
    const std::string in = "h" + std::to_string(stage) + "_", out = "h" + std::to_string(stage + 1) + "_";
    for (int i = 0; i < n; ++i)
      t += "  " + id(out, i) + " = " +
           ((i / span) % 2 == 0 ? id(in, i) + " + " + id(in, i + span) : id(in, i - span) + " - " + id(in, i)) + "\n";
  }
  const std::string last = "h" + std::to_string(stage) + "_";
  if (stages) {
    for (int i = 0; i < n; ++i) {
      stIn += (i ? ", " : "") + id(last, i);
      st += (i ? ", " : "") + std::to_string((3 + 2 * i) / 48.0) + "ms";
    }
    t += "  st = delay((" + stIn + "), (" + st + "), 2ms)\n";
  }
  t += "  k = g * " + std::to_string(1.0 / std::sqrt(static_cast<double>(n))) + "\n";
  for (int i = 0; i < n; ++i)
    t += "  " + id("m", i) + " = x + " + (stages ? "st[" + std::to_string(i) + "]" : id(last, i)) + " * k\n";
  t += "  y = h0_0";
  for (int i = 1; i < n; ++i) t += " + " + id("h0_", i);
  return t + "\n}\n";
}

const char* const kTapLerp = R"(patch Tap {
  in x : audio
  param time = 250ms [10ms..5s]
  param sync = 0.5 [0..1]
  param mode = 0 [0..1]
  param fb = 0.5 [0..0.95]
  out y : audio
  synced = min(max(sync * 2, 20ms), 5)
  d = delay_fade(x + gain(d, fb), lerp(time, synced, mode), 5s)
  y = d
}
)";

const char* const kTapMod = R"(patch Tap {
  in x : audio
  param time = 30ms [10ms..1s]
  param fb = 0.5 [0..0.95]
  out y : audio
  d = delay_cubic(x + fb * d, time * (1 + 0.01 * sine_hz(3)), 2s)
  y = d
}
)";

// FD.1b: the stock Delay Tap's circuit (doc::delayTapBlocks: Time 0 … 5 s, a sync time that divides by the tempo,
// lerp by Mode) through a smoothed gain. `ms`: where the Time knob sits (0: the 1-sample tap — the loop has to run per
// sample, so the run-time schedule's cost over the per-sample one is the bound's overhead).
std::string rtTap(double ms) {
  return "patch Tap {\n  in x : audio\n  param time = " + std::to_string(ms) +
         "ms [0s..5s]\n  param beats = 0.5 [0.0104..6]\n  param mode = 0 [0..1]\n  param fb = 0.5 [0..0.95]\n  out y : audio\n"
         "  synced = min(beats * 60 / max(transport.bpm, 20), 5)\n  d = delay_fade(x + gain(d, fb), lerp(time, synced, mode), 5s)\n"
         "  y = d\n}\n";
}

std::string chain32(bool fast) {
  std::string t = "patch Chain {\n  in x : audio\n  out y : audio\n  a0 = x\n";
  const char* ops[] = {"$ * 0.99 + 0.01", fast ? "fast_tanh($)" : "tanh($)", "min($, 0.9)", "$ * $ - 0.1", "max($, -0.9)",
                       "abs($) * 0.5", "$ + 0.25", fast ? "fast_sin($)" : "sin($)"};
  for (int i = 1; i <= 32; ++i) {
    std::string ex = ops[(i - 1) % 8];
    const std::string prev = "a" + std::to_string(i - 1);
    for (size_t k; (k = ex.find('$')) != std::string::npos;) ex.replace(k, 1, prev);
    t += "  a" + std::to_string(i) + " = " + ex + "\n";
  }
  t += "  y = a32\n}\n";
  return t;
}

const char* kFmVoice = R"(
patch FmVoice {
  param ratio = 2.0 [0.25..16]
  param index = 1.0 [0..20]
  param attack  = 5ms   [0ms..10s]
  param release = 300ms [1ms..30s]
  out   out : audio voice mono
  mod = sine(phasor(voice.hz * ratio))
  car = sine(phasor(voice.hz + mod * index * voice.hz))
  env = adsr(voice.gate, a: attack, d: 200ms, s: 0.7, r: release)
  out = car * env
}
patch adsr {
  in    gate : bool audio voice mono
  param a = 5ms   [0ms..10s]
  param d = 200ms [1ms..10s]
  param s = 0.7   [0..1]
  param r = 300ms [1ms..30s]
  out   out : audio voice mono
  attacking = srff(rise(gate), level >= 0.999 || !gate)
  target    = attacking ? 1.0 : gate ? s : 0.0
  time      = attacking ? a : gate ? d : r
  coef      = 1 - exp(-1 / max(time * sr, 1))
  level     = z1(level + (target - level) * coef)
  out = level
}
)";

const char* kFmOsc = R"(patch FmOsc {
  param ratio = 2.0 [0.25..16]
  param index = 1.0 [0..20]
  out   out : audio voice mono
  mod = sine(phasor(voice.hz * ratio))
  car = sine(phasor(voice.hz + mod * index * voice.hz))
  out = car * gate_to_real(voice.gate)
})";

// T1b.2: an oscillator + filter voice: a phasor saw and a sine (block region) into a TPT state-variable low-pass
// (a per-sample feedback loop through two z1s) with param-rate coefficients.
const char* kOscFilter = R"(patch OscFilter {
  param cutoff = 1500Hz [20Hz..20kHz]
  param res = 0.4 [0..1]
  out   out : audio voice mono
  saw = phasor(voice.hz) * 2 - 1
  sub = sine(phasor(voice.hz * 0.5))
  x   = saw + 0.5 * sub
  g   = tan(3.141592653589793 * cutoff / sr)
  k   = 2 - 2 * res
  a1  = 1 / (1 + g * (g + k))
  a2  = g * a1
  a3  = g * a2
  v3  = x - ic2
  v1  = a1 * ic1 + a2 * v3
  v2  = ic2 + a2 * ic1 + a3 * v3
  ic1 = z1(2 * v1 - ic1)
  ic2 = z1(2 * v2 - ic2)
  out = v2 * gate_to_real(voice.gate)
})";

// docs/reviews/M1/probes/proto_operator.pqp (the M1 review's SPEC §13 calibration probe). Its LFO is global (one LFO
// for all voices) as in the review: since T1.3-fix1 that is written shared(…); the probe's text without it, now
// a per-voice LFO restarting at each note-on, is kProtoOperatorVoiceLfo.
const char* kProtoOperator = R"(patch ProtoOperator {
  param r2 = 2.0 [0.25..16]
  param r3 = 3.0 [0.25..16]
  param r4 = 0.5 [0.25..16]
  param i2 = 1.0 [0..20]
  param i3 = 0.7 [0..20]
  param i4 = 0.4 [0..20]
  param cutoff = 2000Hz [20Hz..20kHz]
  param res = 0.3 [0..1]
  out   out : audio voice mono

  e1 = adsr(voice.gate, a: 2ms, d: 300ms, s: 0.6, r: 200ms)
  e2 = adsr(voice.gate, a: 1ms, d: 150ms, s: 0.3, r: 150ms)
  e3 = adsr(voice.gate, a: 5ms, d: 500ms, s: 0.5, r: 300ms)
  e4 = adsr(voice.gate, a: 1ms, d: 80ms,  s: 0.0, r: 100ms)

  o4 = sine(phasor(voice.hz * r4)) * e4 * i4
  o3 = sine(phasor(voice.hz * r3 + o4 * voice.hz)) * e3 * i3
  o2 = sine(phasor(voice.hz * r2 + o3 * voice.hz)) * e2 * i2
  o1 = sine(phasor(voice.hz + o2 * voice.hz)) * e1

  lfo = shared(sine(phasor(0.5Hz)))
  g   = tan(3.141592653589793 * min(cutoff * (1 + 0.3 * lfo), 18000) / sr)
  k   = 2 - 2 * res
  a1  = 1 / (1 + g * (g + k))
  a2  = g * a1
  a3  = g * a2
  v3  = o1 - ic2
  v1  = a1 * ic1 + a2 * v3
  v2  = ic2 + a2 * ic1 + a3 * v3
  ic1 = z1(2 * v1 - ic1)
  ic2 = z1(2 * v2 - ic2)
  out = v2 * voice.velocity
}

patch adsr {
  in    gate : bool audio voice mono
  param a = 5ms   [0ms..10s]
  param d = 200ms [1ms..10s]
  param s = 0.7   [0..1]
  param r = 300ms [1ms..30s]
  out   out : audio voice mono

  attacking = srff(rise(gate), level >= 0.999 || !gate)
  target    = attacking ? 1.0 : gate ? s : 0.0
  time      = attacking ? a : gate ? d : r
  coef      = 1 - exp(-1 / max(time * sr, 1))
  level     = z1(level + (target - level) * coef)
  out = level
}
)";

std::string protoOperatorVoiceLfo() {
  std::string t = kProtoOperator;
  const std::string from = "shared(sine(phasor(0.5Hz)))";
  t.replace(t.find(from), from.size(), "sine(phasor(0.5Hz))");
  return t;
}

const char* kComb = R"(patch Comb {
  in x : audio
  param fb = 0.7 [0..0.95]
  out y : audio
  c = delay(x + c * fb, 2.5ms, 10ms)
  y = c
})";

const char* kLoopZ1 = R"(patch OnePole {
  in x : audio
  out y : audio
  lp = z1(lp + (x - lp) * 0.1)
  y = lp
})";

const char* kZdf = R"(patch TanhOnePole {
  in x : audio
  param cutoff = 3kHz [20Hz..20kHz]
  out y : audio
  g = tan(3.141592653589793 * cutoff / sr)
  s = z1(s2)
  solve(iterations: 6) {
    unknown v = s
    v == s + g * (tanh(x) - tanh(v))
  }
  s2 = 2 * v - s
  y = v
})";

std::string mixedChain(int n) {
  std::string t = "patch Chain {\n  in x : audio\n  param p = 0.5 [0..1]\n  out y : audio\n  a0 = x\n";
  for (int i = 1; i <= n; ++i) {
    const std::string prev = "a" + std::to_string(i - 1), cur = "a" + std::to_string(i);
    switch (i % 10) {
      case 0: t += "  " + cur + " = z1(" + cur + " + (" + prev + " - " + cur + ") * 0.1)\n"; break;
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
  }
  return t + "  y = a" + std::to_string(n) + "\n}\n";
}

// docs/reviews/M1/probes/mux1200.pqp
std::string bigMux(int n) {
  std::string t = "patch BigMux {\n  out y : audio\n  p = phasor(3Hz)\n  x = sine(phasor(220Hz))\n";
  std::string args;
  for (int i = 0; i < n; ++i) {
    t += "  d" + std::to_string(i) + " = x * " + std::to_string(1.0 - i / static_cast<double>(n)) + "\n";
    args += ", d" + std::to_string(i);
  }
  return t + "  y = mux(p * " + std::to_string(n) + args + ")\n}\n";
}

void compileTimeCg(const char* name, const std::string& text) {
  const g::Schedule s = scheduleOf(text);
  for (uint32_t cg = 0; cg <= 3; ++cg) {
    jit::CompileStats best;
    best.totalMs = 1e30;
    for (int rep = 0; rep < 5; ++rep) {
      jit::CompileStats cs;
      auto img = compilerAt(cg).compile(s, {}, &cs);
      if (!img) std::exit(8);
      if (cs.totalMs < best.totalMs) best = cs;
    }
    std::printf("BENCH jit-compile/%s (%zu ops) cg%u   total %8.1f ms (machine code %.1f), %llu B code, stack probes %d\n", name,
                s.ops.size(), cg, best.totalMs, best.machineCodeMs, static_cast<unsigned long long>(best.objectBytes),
                best.stackProbes ? 1 : 0);
  }
}

void compileTime(int n) {
  const g::Schedule s = scheduleOf(mixedChain(n));
  for (uint32_t level : {1u, 2u, 3u}) {
    jit::CompileOptions jo;
    jo.optLevel = level;
    jit::CompileStats best;
    best.totalMs = 1e30;
    for (int rep = 0; rep < 5; ++rep) {
      jit::CompileStats cs;
      auto img = compiler().compile(s, jo, &cs);
      if (!img) std::exit(8);
      if (cs.totalMs < best.totalMs) best = cs;
    }
    std::printf("BENCH jit-compile/%d-step chain (%zu ops) O%u   total %8.1f ms (host %.2f, IR %.1f, opt %.1f, machine code %.1f), %u IR instructions\n",
                n, s.ops.size(), level, best.totalMs, best.hostMs, best.codegenMs, best.optimiseMs, best.machineCodeMs,
                best.irInstructions);
  }
}

}  // namespace

int main(int argc, char** argv) {
  const bool compileOnly = argc > 1 && std::string(argv[1]) == "--compile";
  if (argc > 1 && !compileOnly) gFilter = argv[1];
  std::printf("T1b.1 JIT vs interpreter, block %u frames, 48 kHz; JIT target %s\n", kBlock, compiler().hostCpu().c_str());
  if (!compileOnly) {
    // Per-block fixed cost of an image (host begin/run/output copies + one stage call): a pass-through patch.
    runBench("empty (y = x)", "patch E {\n  in x : audio\n  out y : audio\n  y = x\n}\n", 0, 1);
    runBench("empty_voice x8", "patch E {\n  out y : audio voice\n  y = gate_to_real(voice.gate)\n}\n", 8, 1);
    for (uint32_t level : {0u, 1u, 2u, 3u}) {
      runBench("chain32", chain32(false), 0, level);
      runBench("chain32_fast", chain32(true), 0, level);
      runBench("fm_voice x8", kFmVoice, 8, level);
      runBench("fm_voice x64", kFmVoice, 64, level);
      runBench("fm_osc x8 (no envelope)", kFmOsc, 8, level);
      runBench("comb_delay", kComb, 0, level);
      runBench("loop_z1", kLoopZ1, 0, level);
      runBench("zdf_tanh", kZdf, 0, level);
    }
    // TMM.6: the oversample(n) region: a shaper at 1× and inside regions of 2… 16×, mono and 8 voices (the region's
    // ops run on n·frames; the cost is the converters plus n times the shaper).
    {
      auto mono = [](uint32_t n) {
        const std::string body = "y = tanh(x * 8)";
        if (n == 1) return "patch S {\n  in x : audio\n  out y : audio\n  " + body + "\n}\n";
        return "patch S {\n  in x : audio\n  out y : audio\n  oversample(" + std::to_string(n) + ") {\n    " + body +
               "\n  }\n}\n";
      };
      auto voice = [](uint32_t n) {
        const std::string body = "y = tanh(sine(phasor(voice.hz)) * 4)";
        if (n == 1) return "patch V {\n  out y : audio voice\n  " + body + "\n}\n";
        return "patch V {\n  out y : audio voice\n  oversample(" + std::to_string(n) + ") {\n    " + body + "\n  }\n}\n";
      };
      for (uint32_t n : {1u, 2u, 4u, 8u, 16u}) {
        runBench(("oversample x" + std::to_string(n) + " tanh(x*8)").c_str(), mono(n), 0, 1);
        runBench(("oversample x" + std::to_string(n) + " voice osc+tanh x8").c_str(), voice(n), 8, 1);
      }
    }
    // MX.15: a Math module's delay of 16 samples — before, a chain of 16 z1 (one per delay module); now one delay_whole
    // of a constant time (max 0: the ring from the constant) — feed-forward and in a feedback loop (16 z1: per sample;
    // the delay_whole: sub-blocks of 16).
    {
      std::string chain = "x", loop = "c";
      for (int i = 0; i < 16; ++i) chain = "z1(" + chain + ")", loop = "z1(" + loop + ")";
      runBench("mx15 ff z1 x16", "patch F {\n  in x : audio\n  out y : audio\n  y = " + chain + "\n}\n", 0);
      runBench("mx15 ff delay_whole 16", "patch F {\n  in x : audio\n  out y : audio\n  y = delay_whole(x, 16smp, 0)\n}\n", 0);
      runBench("mx15 fb z1 x16", "patch B {\n  in x : audio\n  out y : audio\n  c = x + 0.5 * " + loop + "\n  y = c\n}\n", 0);
      runBench("mx15 fb delay_whole 16", "patch B {\n  in x : audio\n  out y : audio\n  c = x + 0.5 * delay_whole(c, 16smp, 0)\n  y = c\n}\n", 0);
      runBench("mx15 fb delay_whole 65536", "patch B {\n  in x : audio\n  out y : audio\n  c = x + 0.5 * delay_whole(c, 65536smp, 0)\n  y = c\n}\n", 0);
      runBench("mx15 ff z1 x1", "patch F {\n  in x : audio\n  out y : audio\n  y = z1(x)\n}\n", 0);
      runBench("mx15 ff delay_whole 1", "patch F {\n  in x : audio\n  out y : audio\n  y = delay_whole(x, 1smp, 0)\n}\n", 0);
    }
    // PF.9: small constant delays, both forms, to place the scheduler's threshold (optimise() turns a constant
    // delay_whole of up to graph::kSmallDelayChain samples into z1s, so the "delay_whole" rows here measure the chain
    // up to that length; tools A/B with OptimiseOptions::smallDelayChains = false), and the hand-built band-pass's
    // recursion (bug 2026-12-08_20-53-17) with its two-sample delays written as z1(z1(·)) and as delay_whole(·, 2smp).
    for (const int n : {2, 3, 4, 8}) {
      std::string chain = "x", loop = "c";
      for (int i = 0; i < n; ++i) chain = "z1(" + chain + ")", loop = "z1(" + loop + ")";
      const std::string N = std::to_string(n);
      runBench(("pf9 ff z1 x" + N).c_str(), "patch F {\n  in x : audio\n  out y : audio\n  y = " + chain + "\n}\n", 0);
      runBench(("pf9 ff delay_whole " + N).c_str(), "patch F {\n  in x : audio\n  out y : audio\n  y = delay_whole(x, " + N + "smp, 0)\n}\n", 0);
      runBench(("pf9 fb z1 x" + N).c_str(), "patch B {\n  in x : audio\n  out y : audio\n  c = x + 0.5 * " + loop + "\n  y = c\n}\n", 0);
      runBench(("pf9 fb delay_whole " + N).c_str(), "patch B {\n  in x : audio\n  out y : audio\n  c = x + 0.5 * delay_whole(c, " + N + "smp, 0)\n  y = c\n}\n", 0);
    }
    runBench("pf9 biquad z1",
             "patch Q {\n  in x : audio\n  out y : audio\n  c = 0.9 * x + -1.8 * z1(x) + z1(z1(x)) - -1.8 * z1(c) - 0.9 * z1(z1(c))\n  y = c\n}\n", 0);
    runBench("pf9 biquad delay_whole",
             "patch Q {\n  in x : audio\n  out y : audio\n  c = 0.9 * x + -1.8 * z1(x) + delay_whole(x, 2smp, 0) - -1.8 * z1(c) - 0.9 * "
             "delay_whole(c, 2smp, 0)\n  y = c\n}\n", 0);
    // FD.1: delay bounds and the cut choice.
    runFd1("tap_lerp", kTapLerp);
    runFd1("tap_mod", kTapMod);
    runFd1("fdn8", fdn(8, false));
    runFd1("fdn16", fdn(16, false));
    runFd1("fdn8_stages", fdn(8, true));
    // FD.1b: run-time bounds. The Delay Tap's echo loop at 250 ms and 20 ms; N-lane FDNs of glided taps whose Size
    // reaches 0 (FD.1's fdn with delay_fade taps and size 0 … 4), with and without stage delays; and the same loops
    // with the tap at its 1-sample floor (they have to run per sample: the bound's overhead).
    {
      auto rtFdn = [](int n, bool stages, const char* size) {
        std::string t = fdn(n, stages);
        auto swap = [&t](const std::string& a, const std::string& b) {
          const size_t at = t.find(a);
          if (at == std::string::npos) std::exit(8);
          t.replace(at, a.size(), b);
        };
        swap("param size = 1 [1..4]", std::string("param size = ") + size + " [0..4]");
        swap("d = delay((", "d = delay_fade((");
        return t;
      };
      // What one question costs (dsp::findDelayAge on a line at rest): a pattern time, and a 64-frame audio-rate time.
      if (gFilter.empty() || std::string("fd1b/query").find(gFilter) != std::string::npos) {
        for (const dsp::Atom read : {dsp::Atom::DelayReadFade, dsp::Atom::DelayReadCubic}) {
          dsp::StateInit init;
          init.lanes = 1;
          init.maxDelayFrames = 240000;
          AlignedBuffer<float> st(dsp::stateBytes(read, init) / 4);
          dsp::initState(read, st.data(), init);
          std::vector<float> time(kBlock, 12000.0f);
          const float fade = 1440.0f, xf = 1.0f;
          const float* ins[3] = {time.data(), &fade, &xf};
          const bool isFade = read == dsp::Atom::DelayReadFade;
          const dsp::DelayAgeFn age = dsp::findDelayAge(read);
          {  // one frame read: the line has started (delay_fade's head is at its time)
            float y = 0.0f;
            float* outs[1] = {&y};
            const uint32_t m = 1u | (isFade ? 0b110u : 0u);
            dsp::findKernel(read, 1, m)(dsp::KernelArgs{ins, outs, st.data(), nullptr, 1, static_cast<uint16_t>(isFade ? 3 : 1), 1, m});
          }
          for (const bool spl : {true, false}) {
            const dsp::KernelArgs a{ins, nullptr, st.data(), nullptr, kBlock, static_cast<uint16_t>(isFade ? 3 : 1), 0,
                                    (spl ? 1u : 0u) | (isFade ? 0b110u : 0u)};
            uint32_t sum = 0;
            const bench::Stats q = bench::measure([&] { sum += age(a); }, 1);
            bench::doNotOptimize(sum);
            char label[160];
            std::snprintf(label, sizeof label, "fd1b/query %s, %s", isFade ? "delay_fade" : "delay_cubic",
                          spl ? "pattern time" : "64-frame audio-rate time");
            bench::report(label, {q.medianNs, q.minNs}, "ns/query");
          }
        }
      }
      runFd1b("tap_250ms", rtTap(250.0));
      runFd1b("tap_20ms", rtTap(20.0));
      runFd1b("tap_0 (per sample: the overhead)", rtTap(0.0));
      // Short taps: sub-blocks of a few frames (the JIT's slices from 2 frames on, pq/jit/codegen.h kMinBoundSlice).
      runFd1b("tap_0.07ms (sub-block 2)", rtTap(0.07));
      runFd1b("tap_0.2ms (sub-block 8)", rtTap(0.2));
      runFd1b("fdn8 at size 0.005 (sub-block 6)", rtFdn(8, false, "0.005"));
      runFd1b("fdn8", rtFdn(8, false, "1"));
      runFd1b("fdn16", rtFdn(16, false, "1"));
      runFd1b("fdn8_stages", rtFdn(8, true, "1"));
      runFd1b("fdn8 at size 0 (per sample: the overhead)", rtFdn(8, false, "0"));
      runFd1b("fdn16 at size 0 (per sample: the overhead)", rtFdn(16, false, "0"));
    }
    // FD.4: the Matrix's atoms in a sub-blocked loop.
    for (const int n : {8, 16}) {
      const std::string N = std::to_string(n);
      const double loop = runFd1(("loop" + N).c_str(), matrixLoop(n, 0), "fd4");
      for (const int stages : {1, 2, 4}) {
        const double with = runFd1(("matrix" + N + "_s" + std::to_string(stages)).c_str(), matrixLoop(n, stages), "fd4");
        if (loop > 0.0 && with > 0.0)
          std::printf("      Matrix %d lanes, %d stage(s): %.2f ns/sample over the loop alone (JIT, sub-blocked)\n", n, stages, with - loop);
      }
    }
    // T1b.2: the voice codes.
    for (uint32_t voices : {8u, 64u}) {
      runVoiceCodes("osc_filter", kOscFilter, voices);
      runVoiceCodes("fm_voice", kFmVoice, voices);
      runVoiceCodes("proto_operator", kProtoOperator, voices);
      runVoiceCodes("proto_operator_voice_lfo", protoOperatorVoiceLfo(), voices);
    }
    // T1b.1-fix1: opt-in contraction, and the machine-code levels, at the default IR level.
    for (const auto& [name, text, voices] : {std::tuple<const char*, std::string, uint32_t>{"chain32", chain32(false), 0},
                                            {"chain32_fast", chain32(true), 0}, {"fm_voice x64", kFmVoice, 64},
                                            {"comb_delay", kComb, 0}, {"loop_z1", kLoopZ1, 0}, {"zdf_tanh", kZdf, 0}}) {
      runBench(name, text, voices, 1, true);
      for (uint32_t cg = 1; cg <= 3; ++cg)
        if (cg != jit::CompilerConfig::kDefaultCodeGenLevel) runBench(name, text, voices, 1, false, cg);
    }
  }
  if (gFilter.empty()) {
    compileTime(100);
    compileTime(1000);
    compileTimeCg("100-step chain", mixedChain(100));
    compileTimeCg("mux1200", bigMux(1200));
  }
  return 0;
}
