// FD.1: value ranges (pq/graph/value_range.h) and what the scheduler does with them — delay bounds by interval
// analysis, the choice of cuts, loop sub-blocks (schedule.h "Loop").
//   - the rules: exact single values, each operation, per channel through pack / channel, what stays unknown;
//   - soundness by execution: random expressions over ranged params, run with the real kernels at random and extreme
//     param values, never leave their range; expressions of single values ARE their range, bit for bit;
//   - the bounded sources stay inside the range the analysis gives them;
//   - schedules: a tap behind lerp / min / max, a modulated tap, per-lane times, an unknown time, bounds exactly at a
//     sub-block edge (both sides, and a sub-block one frame too long is caught by the oracle), the cut choice (long
//     main taps cut, short stage delays fused), an 8-lane FDN; each executed against the per-sample oracle
//     (sched_exec.h Naive: every delay split, one sample at a time).

#include <doctest/doctest.h>

#include "doctest_string_view.h"

#include <cmath>
#include <random>
#include <string>
#include <vector>

#include "pq/core/fast_math.h"
#include "pq/graph/infer.h"
#include "pq/graph/optimise.h"
#include "pq/graph/parse.h"
#include "pq/graph/schedule.h"
#include "pq/graph/value_range.h"
#include "sched_exec.h"

using namespace pq::graph;
namespace dsp = pq::dsp;

namespace {

constexpr float kInf = std::numeric_limits<float>::infinity();

struct Built {
  std::string text;
  ParseResult parsed;
  PatchLibrary lib;
  TypedPatch typed;
  Adjacency adj;
  ScheduleResult sched;
};

std::string diags(const std::vector<Diagnostic>& ds, std::string_view src) {
  std::string s;
  for (const Diagnostic& d : ds) s += formatDiagnostic(src, d) + "\n";
  return s;
}

// Parse → infer (the LAST patch of the text; earlier ones are its subcircuits) → optimise (48 kHz) → schedule.
void build(Built& b, std::string_view src, ScheduleOptions so = {}) {
  b.text = std::string(src);
  b.parsed = parseDetailed(b.text, "test.pqp");
  REQUIRE_MESSAGE(b.parsed.ok(), diags(b.parsed.diagnostics, b.text));
  b.lib.add(b.parsed.file);
  InferOptions io;
  io.library = &b.lib;
  InferResult inf = inferDetailed(b.parsed.file.patches.back(), io);
  REQUIRE_MESSAGE(inf.ok(), diags(inf.diagnostics, b.text));
  OptimiseOptions oo;
  oo.sampleRate = 48000.0;
  auto opt = optimise(std::move(inf.typed), oo);
  REQUIRE_MESSAGE(opt.ok(), (opt.ok() ? std::string() : opt.error().message));
  b.typed = std::move(opt.value());
  b.adj = b.typed.patch.adjacency();
  so.paramRamps = false;  // the T1.5 schedule: sched_exec runs the ramp-free program
  b.sched = scheduleDetailed(b.typed, so);
  REQUIRE_MESSAGE(b.sched.ok(), diags(b.sched.diagnostics, b.text));
}

NodeIndex outNode(const Built& b, std::string_view name) {
  const Patch& p = b.typed.patch;
  for (NodeIndex n = 0; n < p.nodeCount(); ++n)
    if (p.node(n).kind == NodeKind::Output && p.nodeName(n) == name) return n;
  FAIL("no output " << name);
  return kNone;
}

// The range of output `name`, channel ch.
ValueRange rangeOf(const Built& b, std::string_view name, uint32_t ch = 0, bool trust = true) {
  ValueRangeOptions o;
  o.trustParamRanges = trust;
  ValueRanges r(b.typed, b.adj, o);
  return r.input(outNode(b, name), 0, ch);
}

// FD.1's schedule: compile-time bounds only (the cases below that are about the interval analysis itself).
ScheduleOptions compileTimeOnly() {
  ScheduleOptions so;
  so.runtimeLoopBounds = false;
  return so;
}
// FD.1b: per Loop region, how many delay lines bound it while it runs (0: a compile-time sub-block).
std::vector<uint32_t> loopBounds(const Schedule& s) {
  std::vector<uint32_t> v;
  for (const Region& r : s.regions)
    if (r.kind == RegionKind::Loop) v.push_back(r.numBounds);
  return v;
}
constexpr uint32_t kNoCap = 1u << 20;  // Region::subBlock of a run-time bounded loop that no compile-time line caps

std::vector<uint32_t> loopSubs(const Schedule& s) {
  std::vector<uint32_t> v;
  for (const Region& r : s.regions)
    if (r.kind == RegionKind::Loop) v.push_back(r.subBlock);
  return v;
}
uint32_t kernels(const Schedule& s, dsp::Atom k) {
  uint32_t n = 0;
  for (const Op& op : s.ops) n += op.kind == OpKind::Kernel && op.kernel == k;
  return n;
}

// The schedule against the per-sample oracle over several block sizes (the largest relative difference).
double worstVsOracle(const Built& b, const Schedule& s, std::initializer_list<uint32_t> frames = {64u, 37u, 1u, 4096u}) {
  REQUIRE(sched_exec::supported(b.typed));
  double worst = 0.0;
  for (uint32_t f : frames) worst = std::max(worst, sched_exec::compare(b.typed, s, f, f == 1 ? 300 : f >= 1024 ? 3 : 40, 48000.0));
  return worst;
}

const char* const kParams = R"(  param p = 2.5 [2..3]
  param q = 1 [-1..4]
  param r = 0.5 [0..1]
  param n = -2.5 [-3..-2]
  param u = 7
  param b : bool = false
)";

ValueRange exprRange(const std::string& expr, bool trust = true) {
  Built b;
  build(b, "patch R {\n  in x : audio\n" + std::string(kParams) + "  out y : audio\n  y = " + expr + "\n}\n");
  return rangeOf(b, "y", 0, trust);
}

}  // namespace

TEST_CASE("value range: a single value is the runtime's float32 value, bit for bit (M10)") {
  // float(0.02075) · 48000 = 995.99994 at runtime, 996 in double.
  Built b;
  build(b, R"(patch R {
  param t = 20.75ms [20.75ms..20.75ms]
  out y : audio
  y = t * sr
}
)");
  const ValueRange r = rangeOf(b, "y");
  CHECK(r.lo == static_cast<float>(0.02075) * 48000.0f);
  CHECK(r.hi == r.lo);
  CHECK(r.lo < 996.0f);
}

TEST_CASE("value range: the rules — arithmetic, min / max / clip, muladd, lerp, select, the bounded sources") {
  auto is = [](const std::string& expr, float lo, float hi) {
    INFO(expr);
    const ValueRange r = exprRange(expr);
    CHECK(r.lo == lo);
    CHECK(r.hi == hi);
  };
  is("p + q", 1.0f, 7.0f);
  is("p - q", -2.0f, 4.0f);
  is("p * q", -3.0f, 12.0f);
  is("n * q", -12.0f, 3.0f);
  is("p / n", -1.5f, 2.0f / -3.0f);
  is("-p", -3.0f, -2.0f);
  is("abs(q)", 0.0f, 4.0f);
  is("abs(n)", 2.0f, 3.0f);
  is("floor(q * 0.75)", -1.0f, 3.0f);  // FD.6: [−0.75, 3]
  is("floor(p * 1.5 + 0.5)", 3.0f, 5.0f);
  is("min(p, q)", -1.0f, 3.0f);
  is("max(p, q)", 2.0f, 4.0f);
  is("max(x, 3)", 3.0f, kInf);  // a floor under an unknown signal
  is("min(x, 3)", -kInf, 3.0f);
  is("clip(q, 0, 2)", 0.0f, 2.0f);
  is("clip(x, 0.5, 2)", 0.5f, 2.0f);
  is("clip(q, p, 10)", 2.0f, 4.0f);
  is("q * p + n", -6.0f, 10.0f);  // fused: muladd
  is("b ? p : q", -1.0f, 4.0f);
  is("lerp(p, q, 2)", -6.0f, 7.0f);  // t outside [0, 1]: by intervals, 2 · (q − p) + p
  is("phasor(100)", 0.0f, 1.0f);
  is("frac(x)", 0.0f, 1.0f);
  is("p * 0", 0.0f, 0.0f);
  // lerp with t in [0, 1]: the hull of a and b, widened by 2^-20 of the largest magnitude (not exactly the hull: the
  // kernel's fma(t, b − a, a) can pass an end by a rounding).
  {
    const ValueRange r = exprRange("lerp(p, q, r)");
    CHECK(r.lo < -1.0f);
    CHECK(r.lo > -1.00001f);
    CHECK(r.hi > 4.0f);
    CHECK(r.hi < 4.00001f);
  }
  // The sources of nominal range [−1, 1] are widened by 1e-6 (fast_sin's error, contraction).
  for (const char* e : {"sine(phasor(100))", "sine_hz(100)", "tanh(x)", "fast_tanh(x)", "sin(x)", "fast_sin(x)", "noise()",
                        "sine(x)"}) {
    INFO(e);
    const ValueRange r = exprRange(e);
    CHECK(r.lo == -1.000001f);
    CHECK(r.hi == 1.000001f);
  }
  // A modulated time factor: 1 + 0.01 · sine.
  {
    const ValueRange r = exprRange("1 + 0.01 * sine_hz(3)");
    CHECK(r.lo == std::fma(0.01f, -1.000001f, 1.0f));
    CHECK(r.hi == std::fma(0.01f, 1.000001f, 1.0f));
  }
}

TEST_CASE("value range: unknown stays unknown") {
  for (const char* e : {"x", "x * 2", "u", "u + p", "p / q", "p / x", "exp(p)", "x - x", "z1(p)", "transport.bpm",
                        "60 / transport.bpm", "gate_to_real(b) * x"}) {
    INFO(e);
    CHECK(exprRange(e).unknown());
  }
  // Half-known: a sum with an unknown has no bound on either side; |x| is at least 0 and a product keeps the sign.
  CHECK(exprRange("x + p").unknown());
  CHECK(exprRange("abs(x) + p") == ValueRange{2.0f, kInf});
  CHECK(exprRange("max(x, 0) * p") == ValueRange{0.0f, kInf});
  // Without trusting param ranges, params are unknown.
  CHECK(exprRange("p + 1", false).unknown());
  CHECK(exprRange("p + 1") == ValueRange{3.0f, 4.0f});
  // A value that depends on itself.
  Built b;
  build(b, R"(patch F {
  in x : audio
  out y : audio
  acc = z1(acc) * 0.5 + x
  y = max(acc, 1)
}
)");
  CHECK(rangeOf(b, "y") == ValueRange{1.0f, kInf});
  Built c;
  build(c, R"(patch F {
  in x : audio
  out y : audio
  acc = z1(acc) * 0.5 + 1
  y = acc
}
)");
  CHECK(rangeOf(c, "y").unknown());
}

TEST_CASE("value range: per channel through pack and channel; a subcircuit's input is its argument") {
  Built b;
  build(b, R"(patch H {
  in a : real
  out o : real
  o = a * 2
}
patch R {
  param p = 2.5 [2..3]
  param q = 1 [-1..4]
  param n = -2.5 [-3..-2]
  out y : audio ch(3)
  out one : audio
  out wide : audio ch(3)
  out sub : audio
  v = (p, q, n)
  y = v
  one = v[2]
  wide = v * (1, 2, p) + p
  sub = H(q)
}
)");
  CHECK(rangeOf(b, "y", 0) == ValueRange{2.0f, 3.0f});
  CHECK(rangeOf(b, "y", 1) == ValueRange{-1.0f, 4.0f});
  CHECK(rangeOf(b, "y", 2) == ValueRange{-3.0f, -2.0f});
  CHECK(rangeOf(b, "one") == ValueRange{-3.0f, -2.0f});
  // Each lane its own arithmetic; the mono p broadcasts.
  CHECK(rangeOf(b, "wide", 0) == ValueRange{4.0f, 6.0f});
  CHECK(rangeOf(b, "wide", 1) == ValueRange{0.0f, 11.0f});
  CHECK(rangeOf(b, "wide", 2) == ValueRange{-7.0f, -1.0f});
  CHECK(rangeOf(b, "sub") == ValueRange{-2.0f, 8.0f});
}

TEST_CASE("value range: the bounded sources stay inside the range the analysis gives them") {
  // sine(phase) = fast_sin(2π · (phase − round(phase))): every float within 1e-3 of the peaks, a grid elsewhere.
  float worst = 0.0f;
  const float halfPi = 1.57079637f;
  for (float c : {halfPi, -halfPi})
    for (float x = c - 1e-3f; x <= c + 1e-3f; x = std::nextafter(x, kInf)) worst = std::max(worst, std::fabs(pq::fastSin(x)));
  for (int i = -1000000; i <= 1000000; ++i) worst = std::max(worst, std::fabs(pq::fastSin(static_cast<float>(i) * 3.14159274e-6f)));
  CHECK(worst <= 1.000001f);
  for (float x : {-1e30f, -40.0f, -9.0f, -1.0f, 0.0f, 1.0f, 9.0f, 40.0f, 1e30f}) {
    CHECK(std::fabs(pq::fastTanh(x)) <= 1.0f);
    CHECK(std::fabs(std::tanh(x)) <= 1.0f);
  }
}

// Random expressions: `leaves` are the atoms of the grammar; every binary / ternary form the analysis has a rule for.
// `pure`: no product ever feeds a sum (sums and lerp ends are leaves), so no fma contraction is possible and every
// operation has exactly one rounding.
namespace {
std::string randomExpr(std::mt19937& rng, const std::vector<std::string>& leaves, int depth, bool pure = false) {
  auto pick = [&](uint32_t n) { return std::uniform_int_distribution<uint32_t>(0, n - 1)(rng); };
  auto leaf = [&] { return leaves[pick(static_cast<uint32_t>(leaves.size()))]; };
  if (depth == 0 || pick(6) == 0) return leaf();
  auto e = [&] { return randomExpr(rng, leaves, depth - 1, pure); };
  auto end = [&] { return pure ? leaf() : e(); };
  switch (pick(14)) {
    case 0: return "(" + end() + " + " + end() + ")";
    case 1: return "(" + end() + " - " + end() + ")";
    case 2: return "(" + e() + " * " + e() + ")";
    case 3: return pure ? "(" + e() + " * " + e() + ")" : "(" + e() + " * " + e() + " + " + e() + ")";  // muladd
    case 4: return pure ? "(" + e() + " / p)" : "(" + e() + " - " + e() + " * " + e() + ")";            // a − x·y
    case 5: return "min(" + e() + ", " + e() + ")";
    case 6: return "max(" + e() + ", " + e() + ")";
    case 7: return "clip(" + e() + ", " + e() + ", " + e() + ")";
    case 8: return "lerp(" + end() + ", " + end() + ", r)";
    case 9: return "lerp(" + end() + ", " + end() + ", " + e() + ")";
    case 10: return "abs(" + e() + ")";
    case 11: return "(-(" + e() + "))";
    case 12: return "(" + e() + " / " + (pick(2) ? "p" : "n") + ")";
    default: return "(b ? " + e() + " : " + e() + ")";
  }
}
}  // namespace

TEST_CASE("value range: random expressions never leave their range at random and extreme param values") {
  std::mt19937 rng(0xFD1u);
  const std::vector<std::string> leaves = {"p", "q", "r", "n", "0.3", "2", "(-1.5)", "100", "ph", "s", "1e-3"};
  const float lo[4] = {2.0f, -1.0f, 0.0f, -3.0f}, hi[4] = {3.0f, 4.0f, 1.0f, -2.0f};
  uint32_t bounded = 0, total = 0;
  for (int patch = 0; patch < 60; ++patch) {
    constexpr int kOuts = 6;
    std::string text = "patch R {\n" + std::string(kParams) + "  ph = phasor(997)\n  s = sine_hz(1234)\n";
    for (int o = 0; o < kOuts; ++o) text += "  out y" + std::to_string(o) + " : audio\n";
    for (int o = 0; o < kOuts; ++o) text += "  y" + std::to_string(o) + " = " + randomExpr(rng, leaves, 4) + "\n";
    text += "}\n";
    Built b;
    build(b, text);
    INFO(text);
    const Schedule& s = b.sched.schedule;
    std::vector<ValueRange> ranges;
    for (const OutputRef& o : s.outputs) {
      ValueRanges vr(b.typed, b.adj);
      ranges.push_back(vr.input(o.node, 0, 0));
      ++total;
      bounded += !ranges.back().unknown();
    }
    sched_exec::Executor ex(s, 64);
    for (int set = 0; set < 24; ++set) {
      for (uint32_t i = 0; i < s.params.size(); ++i) {
        const ParamSlot& ps = s.params[i];
        const std::string& name = b.typed.patch.nodeName(ps.node);
        if (ps.kind == Kind::Bool) {
          ex.setParam(i, dsp::boolMask((set & 1) != 0));
          continue;
        }
        const int k = name == "p" ? 0 : name == "q" ? 1 : name == "r" ? 2 : name == "n" ? 3 : -1;
        if (k < 0) continue;
        // The first 16 sets: every corner of the box; then random points.
        const float v = set < 16 ? ((set >> k) & 1 ? hi[k] : lo[k])
                                 : std::uniform_real_distribution<float>(lo[k], hi[k])(rng);
        ex.setParam(i, v);
      }
      const auto out = ex.block(static_cast<uint64_t>(set) * 64);
      for (size_t o = 0; o < out.size(); ++o)
        for (float v : out[o]) {
          if (std::isnan(v) || !(v >= ranges[o].lo && v <= ranges[o].hi)) {
            FAIL_CHECK("output " << o << " = " << v << " outside [" << ranges[o].lo << ", " << ranges[o].hi << "]");
            break;
          }
        }
    }
  }
  CHECK(bounded * 10 >= total * 9);  // the grammar has a rule for everything; only a few divide by a range with 0 … none do
}

TEST_CASE("value range: an expression of single values is its range, bit for bit") {
  // Every param is one value, so every range must collapse to the float the program computes (the rounding of each
  // operation as the kernels do it: mul, add, sub, div, lerp's fma(t, b − a, a)). Where a product feeds a sum the
  // range holds both roundings (the JIT may contract them into an fma), so the grammar here keeps products out of
  // sums; the value is inside its range either way.
  std::mt19937 rng(0x51D1u);
  const std::vector<std::string> leaves = {"p", "q", "r", "n", "0.3", "2", "(-1.5)", "100", "0.02075", "48000", "1e-3"};
  uint32_t exact = 0;
  for (int patch = 0; patch < 40; ++patch) {
    constexpr int kOuts = 6;
    std::string text = "patch R {\n  param p = 2.7 [2.7..2.7]\n  param q = -0.31 [-0.31..-0.31]\n  param r = 0.37 [0.37..0.37]\n"
                       "  param n = -2.2 [-2.2..-2.2]\n  param b : bool = true\n";
    for (int o = 0; o < kOuts; ++o) text += "  out y" + std::to_string(o) + " : audio\n";
    for (int o = 0; o < kOuts; ++o) text += "  y" + std::to_string(o) + " = " + randomExpr(rng, leaves, 4, true) + "\n";
    text += "}\n";
    Built b;
    build(b, text);
    INFO(text);
    const Schedule& s = b.sched.schedule;
    sched_exec::Executor ex(s, 8);
    const auto out = ex.block(0);
    for (size_t o = 0; o < out.size(); ++o) {
      ValueRanges vr(b.typed, b.adj);
      const ValueRange r = vr.input(s.outputs[o].node, 0, 0);
      INFO("output " << o);
      CHECK(out[o][0] >= r.lo);
      CHECK(out[o][0] <= r.hi);
      // A select keeps both sides (the hull); everything else is one value.
      if (text.find("? ") == std::string::npos) {
        CHECK(r.lo == r.hi);
        CHECK(r.lo == out[o][0]);
        ++exact;
      }
    }
  }
  CHECK(exact >= 60);
  // The fused product: one rounding.
  Built m;
  build(m, "patch R {\n  param p = 2.7 [2.7..2.7]\n  param q = -0.31 [-0.31..-0.31]\n  param n = -2.2 [-2.2..-2.2]\n"
           "  out y : audio\n  y = p * q + n\n}\n");
  CHECK(rangeOf(m, "y") == ValueRange{std::fma(2.7f, -0.31f, -2.2f), std::fma(2.7f, -0.31f, -2.2f)});
}

// ---- schedules ---------------------------------------------------------------------------------------------------

TEST_CASE("delay bounds: a tap whose time is lerp(time, min(sync, 5), mode) sub-blocks by its smallest time") {
  // The Delay Tap's time expression with a floor: ms / sync through lerp (Mode 0 … 1), the sync time clamped.
  Built b;
  build(b, R"(patch T {
  in x : audio
  param time = 250ms [10ms..5s]
  param sync = 0.5 [0..1]
  param mode = 0 [0..1]
  param fb = 0.5 [0..0.95]
  out y : audio
  synced = min(max(sync * 2, 20ms), 5)
  d = delay_cubic(x + fb * d, lerp(time, synced, mode), 5s)
  y = d
}
)");
  const Schedule& s = b.sched.schedule;
  // The hull's low end is 10 ms less lerp's rounding allowance (5 · 2^-20 s = 0.23 samples): 479.77 samples, a cubic
  // read's newest tap ⌊d⌋ − 1.
  CHECK(loopSubs(s) == std::vector<uint32_t>{478});
  CHECK(worstVsOracle(b, s) == 0.0);
  // The per-sample schedule of the same patch (the reference): the same samples.
  ScheduleOptions per;
  per.maxLoopSubBlock = 1;
  Built p;
  build(p, b.text, per);
  CHECK(loopSubs(p.sched.schedule) == std::vector<uint32_t>{1});
  CHECK(worstVsOracle(p, p.sched.schedule) == 0.0);
  // Without the floor (the Delay Tap as it is: Time 0 … 5 s, a sync time that depends on the tempo) there is no
  // compile-time bound; FD.1b: the loop asks its delay line while it runs (the run-time cases are further down).
  const char* const kTap = R"(patch T {
  in x : audio
  param time = 250ms [0s..5s]
  param beats = 0.5 [0.0104..6]
  param mode = 0 [0..1]
  out y : audio
  synced = min(beats * 60 / transport.bpm, 5)
  d = delay_fade(x + 0.5 * d, lerp(time, synced, mode), 5s)
  y = d
}
)";
  Built tap;
  build(tap, kTap, compileTimeOnly());
  CHECK(loopSubs(tap.sched.schedule) == std::vector<uint32_t>{1});
  CHECK(loopBounds(tap.sched.schedule) == std::vector<uint32_t>{0});
  Built rt;
  build(rt, kTap);
  CHECK(loopSubs(rt.sched.schedule) == std::vector<uint32_t>{kNoCap});
  CHECK(loopBounds(rt.sched.schedule) == std::vector<uint32_t>{1});
}

TEST_CASE("delay bounds: a modulated tap (time · (1 + 0.01 · sine)) keeps a sub-block") {
  Built b;
  build(b, R"(patch M {
  in x : audio
  param time = 10ms [10ms..1s]
  out y : audio
  d = delay_cubic(x + 0.6 * d, time * (1 + 0.01 * sine_hz(3)), 2s)
  y = d
}
)");
  const Schedule& s = b.sched.schedule;
  // 480.00003 · (1 − 0.01 · 1.000001) = 475.2: cubic 475 − 1.
  CHECK(loopSubs(s) == std::vector<uint32_t>{474});
  CHECK(kernels(s, dsp::Atom::DelayReadCubic) == 1);
  CHECK(worstVsOracle(b, s) == 0.0);
}

TEST_CASE("delay bounds: per-lane times through pack — the loop takes the smallest lane's bound") {
  Built b;
  build(b, R"(patch P {
  in x : audio
  param size = 1 [1..4]
  out y : audio ch(4)
  d = delay(x + 0.5 * d, (30ms, 12ms, 15ms, 21ms) * size, 1s)
  y = d
}
)");
  const Schedule& s = b.sched.schedule;
  CHECK(loopSubs(s) == std::vector<uint32_t>{static_cast<uint32_t>(std::floor(static_cast<float>(0.012) * 48000.0f))});
  CHECK(loopSubs(s).front() == 576);
  CHECK(kernels(s, dsp::Atom::DelayReadLinear) == 4);
  // One lane's time unknown: that lane is per sample on compile-time bounds, so the loop is.
  const char* const kUnknownLane = R"(patch P {
  in x : audio
  in t : audio
  out y : audio ch(3)
  d = delay(x + 0.5 * d, (30ms, t, 15ms), 1s)
  y = d
}
)";
  Built u;
  build(u, kUnknownLane, compileTimeOnly());
  CHECK(loopSubs(u.sched.schedule) == std::vector<uint32_t>{1});
  // FD.1b: asked while it runs, every lane (the two literal lanes answer what the compiler knew). Rendered by the
  // engine tests (the oracle here is mono).
  Built urt;
  build(urt, kUnknownLane);
  CHECK(loopBounds(urt.sched.schedule) == std::vector<uint32_t>{3});
}

TEST_CASE("delay bounds: an unknown time stays per sample") {
  for (const char* time : {"t", "abs(t)", "p", "10ms * t", "max(t, 0)", "10ms + t"}) {
    INFO(time);
    const std::string text = std::string("patch U {\n  in x : audio\n  in t : audio\n  param p = 0.1\n  out y : audio\n  d = delay(x + 0.5 * d, ") +
                             time + ", 1s)\n  y = d\n}\n";
    Built b;
    build(b, text, compileTimeOnly());
    CHECK(loopSubs(b.sched.schedule) == std::vector<uint32_t>{1});
    CHECK(loopBounds(b.sched.schedule) == std::vector<uint32_t>{0});
    CHECK(worstVsOracle(b, b.sched.schedule, {64u, 1u}) == 0.0);
    // FD.1b: unknown to the compiler, known to the loop when it runs (the time comes from outside the loop).
    Built rt;
    build(rt, text);
    CHECK(loopBounds(rt.sched.schedule) == std::vector<uint32_t>{1});
    CHECK(worstVsOracle(rt, rt.sched.schedule) == 0.0);
  }
  // A floor under the unknown is a bound.
  Built f;
  build(f, "patch U {\n  in x : audio\n  in t : audio\n  out y : audio\n  d = delay(x + 0.5 * d, max(t * 0.01, 2ms), 1s)\n  y = d\n}\n");
  CHECK(loopSubs(f.sched.schedule) == std::vector<uint32_t>{96});
  CHECK(worstVsOracle(f, f.sched.schedule) == 0.0);
}

TEST_CASE("delay bounds: a bound exactly at the sub-block edge — one frame more reads an unwritten frame") {
  // Each param sits at its range minimum, so the newest tap is exactly as old as the bound says. The sub-block must
  // be that age (not one less: no frame given away) and a schedule with one frame more must differ from the oracle
  // (the test would catch an optimistic bound; the difference is the unwritten tap's weight, 6e-5 of the signal at
  // 995.99994 samples, so any difference counts: the right schedule's is exactly 0).
  struct Case {
    std::string atom, ms;
    uint32_t sub;
  };
  const Case cases[] = {
      {"delay", "1", 48},           // float(0.001) · 48000 = 48.000002: linear ⌊d⌋
      {"delay", "0.9999", 47},      // 47.9952: one side
      {"delay", "20.75", 995},      // 995.99994 (996 in double): the other side
      {"delay", "0.5", 24},
      {"delay_cubic", "1", 47},     // cubic ⌊d⌋ − 1
      {"delay_cubic", "0.9999", 46},
      {"delay_allpass", "1", 47},   // fraction below 0.5: ⌊d⌋ − 1
      {"delay_allpass", "1.0105", 48},  // 48.504: fraction ≥ 0.5: ⌊d⌋
      {"delay_whole", "1", 48},         // FD.6: ⌊d + 0.5⌋
      {"delay_whole", "20.75", 996},    // 995.99994 reads 996
      {"delay_whole", "1.0105", 49},    // 48.504
      {"delay_whole", "1.01", 48},      // 48.48
  };
  for (const Case& c : cases) {
    INFO(c.atom << " " << c.ms << " ms");
    Built b;  // (compile-time bounds: FD.1b would ask the 0.5 ms tap, below kSufficientSubBlock, while it runs)
    build(b, "patch E {\n  in x : audio\n  param t = " + c.ms + "ms [" + c.ms +
                 "ms..1s]\n  out y : audio\n  d = " + c.atom + "(x + 0.5 * d, t, 1s)\n  y = d\n}\n", compileTimeOnly());
    const Schedule& s = b.sched.schedule;
    REQUIRE(loopSubs(s) == std::vector<uint32_t>{c.sub});
    CHECK(worstVsOracle(b, s, {64u, 37u, 2048u}) == 0.0);
    Schedule longer = s;
    for (Region& r : longer.regions)
      if (r.kind == RegionKind::Loop) ++r.subBlock;
    CHECK(sched_exec::compare(b.typed, longer, 2048, 3, 48000.0) > 0.0);
  }
  // delay_fade reads as cubic (the oracle has no kernel variant for it; its renders are the engine tests').
  Built f;
  build(f, "patch E {\n  in x : audio\n  param t = 1ms [1ms..1s]\n  out y : audio\n  d = delay_fade(x + 0.5 * d, t, 1s)\n  y = d\n}\n");
  CHECK(loopSubs(f.sched.schedule) == std::vector<uint32_t>{47});
}

TEST_CASE("delay bounds: the cut choice — long taps cut, short delays fused inside the sub-block") {
  // One loop through a long tap and a short stage delay in series: cutting the long one breaks the cycle, so the
  // 5-sample delay runs fused inside sub-blocks of 480 (cutting both, as before FD.1, gave sub-blocks of 5).
  Built a;
  build(a, R"(patch S {
  in x : audio
  out y : audio
  long = delay(x + 0.5 * short, 10ms, 1s)
  short = delay(long, 5smp, 64smp)
  y = short
}
)");
  CHECK(loopSubs(a.sched.schedule) == std::vector<uint32_t>{480});
  CHECK(kernels(a.sched.schedule, dsp::Atom::DelayReadLinear) == 1);
  CHECK(kernels(a.sched.schedule, dsp::Atom::DelayLinear) == 1);  // the short one, fused
  CHECK(worstVsOracle(a, a.sched.schedule) == 0.0);
  // A second cycle through the short delay alone: it must be cut, and bounds the loop.
  Built b;
  build(b, R"(patch S {
  in x : audio
  out y : audio
  long = delay(x + 0.5 * short, 10ms, 1s)
  short = delay(long + 0.3 * short, 5smp, 64smp)
  y = short
}
)");
  CHECK(loopSubs(b.sched.schedule) == std::vector<uint32_t>{5});
  CHECK(kernels(b.sched.schedule, dsp::Atom::DelayReadLinear) == 2);
  CHECK(worstVsOracle(b, b.sched.schedule) == 0.0);
  // Three delays in one ring: only the longest is cut.
  Built c;
  build(c, R"(patch S {
  in x : audio
  out y : audio
  d1 = delay(x + 0.5 * d3, 3ms, 1s)
  d2 = delay_cubic(d1, 7ms, 1s)
  d3 = delay(d2, 1ms, 1s)
  y = d3
}
)");
  CHECK(loopSubs(c.sched.schedule) == std::vector<uint32_t>{335});  // cubic 7 ms: 336 − 1
  CHECK(kernels(c.sched.schedule, dsp::Atom::DelayReadCubic) == 1);
  CHECK(kernels(c.sched.schedule, dsp::Atom::DelayLinear) == 2);
  CHECK(worstVsOracle(c, c.sched.schedule) == 0.0);
  // Two rings sharing a node, one through the 2 ms tap only: the cuts are every tap of at least 2 ms.
  Built d;
  build(d, R"(patch S {
  in x : audio
  out y : audio
  m = x + 0.4 * a + 0.4 * c
  a = delay(m, 2ms, 1s)
  b = delay(m, 9ms, 1s)
  c = delay(b, 20smp, 64smp)
  y = m
}
)");
  CHECK(loopSubs(d.sched.schedule) == std::vector<uint32_t>{96});
  CHECK(kernels(d.sched.schedule, dsp::Atom::DelayReadLinear) == 2);
  CHECK(kernels(d.sched.schedule, dsp::Atom::DelayLinear) == 1);
  CHECK(worstVsOracle(d, d.sched.schedule) == 0.0);
  // maxLoopSubBlock = 1: the per-sample reference of the same patch.
  ScheduleOptions per;
  per.maxLoopSubBlock = 1;
  Built r;
  build(r, d.text, per);
  CHECK(loopSubs(r.sched.schedule) == std::vector<uint32_t>{1});
  CHECK(worstVsOracle(r, r.sched.schedule) == 0.0);
  ScheduleOptions cap;
  cap.maxLoopSubBlock = 32;
  Built k;
  build(k, d.text, cap);
  CHECK(loopSubs(k.sched.schedule) == std::vector<uint32_t>{32});
  CHECK(worstVsOracle(k, k.sched.schedule) == 0.0);
}

namespace {
// An N-lane feedback delay network from graph atoms (N a power of two): N delay lines (times a pack of N, scaled by
// `size`), log2(N) add / sub butterfly stages (an unnormalised Hadamard), a loop gain, optionally a short per-lane
// stage delay behind the matrix (a diffuser's), and the input added to every lane. `packed`: one width-N delay line
// with a pack of times, the butterflies on its channels; else N mono delay lines.
std::string fdnText(int n, bool stages, bool packed) {
  const double ms[16] = {29.7, 37.1, 41.1, 43.7, 53.3, 59.9, 61.3, 67.1, 71.9, 73.3, 79.1, 83.9, 89.3, 97.7, 101.9, 107.3};
  std::string s = "patch Fdn {\n  in x : audio\n  param g = 0.4 [0..0.5]\n  param size = 1 [1..4]\n  out y : audio\n";
  auto id = [](const char* p, int i) { return std::string(p) + std::to_string(i); };
  if (packed) {
    std::string times, fb;
    for (int i = 0; i < n; ++i) {
      times += (i ? ", " : "") + std::to_string(ms[i]) + "ms";
      fb += (i ? ", " : "") + id("m", i);
    }
    s += "  d = delay((" + fb + "), (" + times + ") * size, 0.5s)\n";
    for (int i = 0; i < n; ++i) s += "  " + id("h0_", i) + " = d[" + std::to_string(i) + "]\n";
  } else {
    for (int i = 0; i < n; ++i)
      s += "  " + id("h0_", i) + " = delay(" + id("m", i) + ", " + std::to_string(ms[i]) + "ms * size, 0.5s)\n";
  }
  int stage = 0;
  for (int span = 1; span < n; span *= 2, ++stage) {
    const std::string in = "h" + std::to_string(stage) + "_", out = "h" + std::to_string(stage + 1) + "_";
    for (int i = 0; i < n; ++i) {
      const bool upper = (i / span) % 2 == 0;
      s += "  " + id(out.c_str(), i) + " = " +
           (upper ? id(in.c_str(), i) + " + " + id(in.c_str(), i + span) : id(in.c_str(), i - span) + " - " + id(in.c_str(), i)) + "\n";
    }
  }
  const std::string last = "h" + std::to_string(stage) + "_";
  const double norm = 1.0 / std::sqrt(static_cast<double>(n));
  for (int i = 0; i < n; ++i) {
    std::string v = id(last.c_str(), i);
    if (stages) {
      s += "  " + id("s", i) + " = delay(" + v + ", " + std::to_string(3 + 2 * i) + "smp, 64smp)\n";
      v = id("s", i);
    }
    s += "  " + id("m", i) + " = x + " + v + " * (g * " + std::to_string(norm) + ")\n";
  }
  s += "  y = h0_0";
  for (int i = 1; i < n; ++i) s += " + " + id("h0_", i);
  return s + "\n}\n";
}
}  // namespace

TEST_CASE("delay bounds: an 8-lane FDN (8 delays, add / sub butterflies, gain) runs in sub-blocks of its shortest main delay") {
  const auto shortest = static_cast<uint32_t>(std::floor(static_cast<float>(0.0297) * 48000.0f));
  CHECK(shortest == 1425);
  for (const bool stages : {false, true}) {
    INFO("stages " << stages);
    Built b;
    build(b, fdnText(8, stages, false));
    const Schedule& s = b.sched.schedule;
    CHECK(loopSubs(s) == std::vector<uint32_t>{shortest});
    CHECK(kernels(s, dsp::Atom::DelayReadLinear) == 8);            // the main taps are the cuts
    CHECK(kernels(s, dsp::Atom::DelayLinear) == (stages ? 8u : 0u));  // the stage delays (3 … 17 samples) run fused
    // Against the per-sample oracle, with blocks longer than the sub-block (several sub-blocks per block). The order
    // of the ops does not change a sample: bit-identical.
    CHECK(worstVsOracle(b, s, {64u, 37u, 4096u}) == 0.0);
    ScheduleOptions per;
    per.maxLoopSubBlock = 1;
    Built r;
    build(r, b.text, per);
    CHECK(loopSubs(r.sched.schedule) == std::vector<uint32_t>{1});
    CHECK(kernels(r.sched.schedule, dsp::Atom::DelayReadLinear) == (stages ? 16u : 8u));
    CHECK(worstVsOracle(r, r.sched.schedule, {64u, 4096u}) == 0.0);
  }
  // One width-8 delay line with a pack of times (a lane cable's Delay Tap): the same sub-block, 8 reads.
  for (const int n : {8, 16}) {
    Built p;
    build(p, fdnText(n, false, true));
    CHECK(loopSubs(p.sched.schedule) == std::vector<uint32_t>{shortest});
    CHECK(kernels(p.sched.schedule, dsp::Atom::DelayReadLinear) == static_cast<uint32_t>(n));
  }
}

// ---- FD.1b: run-time bounds ---------------------------------------------------------------------------------------

namespace {

// Runs `blocks` blocks of `frames` of the schedule and of the per-sample oracle, with `set(block, executor, naive)`
// called before each block; returns the largest difference and the run-time sub-blocks the loop took.
struct BoundRun {
  double worst = 0.0;
  uint32_t minBound = UINT32_MAX, maxBound = 0;
};
BoundRun runBounded(const Built& b, const Schedule& s, uint32_t frames, uint32_t blocks) {
  BoundRun r;
  r.worst = sched_exec::compare(b.typed, s, frames, blocks, 48000.0);
  sched_exec::Executor ex(s, frames);
  for (uint32_t k = 0; k < blocks; ++k) ex.block(static_cast<uint64_t>(k) * frames);
  r.minBound = ex.minBound(), r.maxBound = ex.maxBound();
  return r;
}

}  // namespace

TEST_CASE("run-time bounds: a time knob that reaches 0 — the loop runs in sub-blocks of the tap's age now") {
  // The three read kernels at 250 ms: linear ⌊d⌋, cubic ⌊d⌋ − 1, allpass ⌊d⌋ − 1 (fraction below 0.5).
  struct Case {
    const char* atom;
    uint32_t age;
  };
  for (const Case& c : {Case{"delay", 12000}, Case{"delay_cubic", 11999}, Case{"delay_allpass", 11999}}) {
    INFO(c.atom);
    Built b;
    build(b, std::string("patch T {\n  in x : audio\n  param time = 250ms [0s..5s]\n  out y : audio\n  d = ") + c.atom +
                 "(x + 0.5 * d, time, 5s)\n  y = d\n}\n");
    const Schedule& s = b.sched.schedule;
    REQUIRE(loopBounds(s) == std::vector<uint32_t>{1});
    CHECK(loopSubs(s) == std::vector<uint32_t>{kNoCap});
    REQUIRE(s.loopBounds.size() == 1);
    CHECK(dsp::findDelayAge(s.ops[s.loopBounds[0].op].kernel) != nullptr);
    for (uint32_t frames : {1u, 37u, 64u, 4096u}) {
      const BoundRun r = runBounded(b, s, frames, frames == 1 ? 300 : frames >= 1024 ? 8 : 40);
      CHECK(r.worst == 0.0);
      CHECK(r.minBound == c.age);
      CHECK(r.maxBound == c.age);
    }
  }
}

TEST_CASE("run-time bounds: the bound is exact — one frame more reads an unwritten frame (mutation)") {
  // 1 ms on a 0 … 1 s knob: the newest tap is 48 (linear), 47 (cubic, allpass) frames old; the loop runs in exactly
  // those sub-blocks, and with LoopBound::bias = 1 the render differs from the oracle.
  struct Case {
    const char* atom;
    const char* ms;
    uint32_t age;
  };
  for (const Case& c : {Case{"delay", "1", 48}, Case{"delay", "20.75", 995}, Case{"delay_cubic", "1", 47},
                        Case{"delay_allpass", "1", 47}, Case{"delay_allpass", "1.0105", 48}, Case{"delay", "0.03", 1}}) {
    INFO(c.atom << " " << c.ms << " ms");
    Built b;
    build(b, std::string("patch E {\n  in x : audio\n  param t = ") + c.ms + "ms [0ms..1s]\n  out y : audio\n  d = " +
                 c.atom + "(x + 0.5 * d, t, 1s)\n  y = d\n}\n");
    const Schedule& s = b.sched.schedule;
    REQUIRE(loopBounds(s) == std::vector<uint32_t>{1});
    const BoundRun r = runBounded(b, s, 2048, 3);
    CHECK(r.worst == 0.0);
    CHECK(r.minBound == c.age);
    CHECK(r.maxBound == c.age);
    Schedule longer = s;
    for (LoopBound& lb : longer.loopBounds) lb.bias = 1;
    CHECK(sched_exec::compare(b.typed, longer, 2048, 3, 48000.0) > 0.0);
  }
}

TEST_CASE("run-time bounds: an audio-rate time from outside the loop is bounded by the block's smallest value") {
  // t is the test input (a signal around 0, so the tap sits at its 1-sample floor in places): scaled and offset it is a
  // tap between 2 and 22 ms. The loop takes the smallest time of the frames left in the block, exactly.
  Built b;
  build(b, "patch A {\n  in x : audio\n  in t : audio\n  out y : audio\n  d = delay_cubic(x + 0.5 * d, 12ms + clip(t, -1, 1) * 10ms, 1s)\n  y = d\n}\n",
        compileTimeOnly());
  CHECK(loopSubs(b.sched.schedule) == std::vector<uint32_t>{95});  // 576 − 480 samples, cubic: the compile-time bound
  build(b, b.text);
  CHECK(loopBounds(b.sched.schedule) == std::vector<uint32_t>{0});  // (sufficient: kept, nothing asked)
  Built u;
  build(u, "patch A {\n  in x : audio\n  in t : audio\n  out y : audio\n  d = delay_cubic(x + 0.5 * d, abs(t) * 10ms, 1s)\n  y = d\n}\n");
  REQUIRE(loopBounds(u.sched.schedule) == std::vector<uint32_t>{1});
  for (uint32_t frames : {1u, 37u, 64u, 1024u}) {
    const BoundRun r = runBounded(u, u.sched.schedule, frames, frames == 1 ? 300 : 12);
    CHECK(r.worst == 0.0);
    CHECK(r.minBound >= 1);
  }
  Schedule longer = u.sched.schedule;
  for (LoopBound& lb : longer.loopBounds) lb.bias = 1;
  CHECK(sched_exec::compare(u.typed, longer, 1024, 12, 48000.0) > 0.0);
}

TEST_CASE("run-time bounds: a time the loop itself computes has no run-time bound — per sample unless the compiler bounds it") {
  // b has a cycle of its own, so it must be cut, and its time is the loop's own signal (a): nothing outside the loop
  // knows it before the loop runs. a alone could be asked (its time is a knob), but that gains nothing.
  Built b;
  build(b, R"(patch F {
  in x : audio
  param t = 100ms [0s..1s]
  out y : audio
  a = delay(x + 0.5 * b, t, 1s)
  b = delay(a + 0.3 * b, abs(a) * 100ms, 1s)
  y = b
}
)");
  CHECK(loopSubs(b.sched.schedule) == std::vector<uint32_t>{1});
  CHECK(loopBounds(b.sched.schedule) == std::vector<uint32_t>{0});
  CHECK(worstVsOracle(b, b.sched.schedule, {64u, 1u}) == 0.0);
  // With a floor under b's time its compile-time 96 frames cap the loop; a (cut too: a's signal reaches b's time
  // without passing b's cut) is asked.
  Built f;
  build(f, R"(patch F {
  in x : audio
  param t = 100ms [0s..1s]
  out y : audio
  a = delay(x + 0.5 * b, t, 1s)
  b = delay(a + 0.3 * b, 2ms + abs(a) * 100ms, 1s)
  y = b
}
)");
  CHECK(loopSubs(f.sched.schedule) == std::vector<uint32_t>{96});
  CHECK(loopBounds(f.sched.schedule) == std::vector<uint32_t>{1});
  CHECK(worstVsOracle(f, f.sched.schedule) == 0.0);
  CHECK(runBounded(f, f.sched.schedule, 4096, 3).maxBound == 96);
  // Without b's own cycle, cutting a breaks every cycle: a is asked, b (whatever its time does) runs inside the
  // sub-block as an ordinary delay line.
  Built g;
  build(g, R"(patch F {
  in x : audio
  param t = 100ms [0s..1s]
  out y : audio
  a = delay(x + 0.5 * b, t, 1s)
  b = delay(a, abs(a) * 100ms, 1s)
  y = b
}
)");
  CHECK(loopBounds(g.sched.schedule) == std::vector<uint32_t>{1});
  CHECK(kernels(g.sched.schedule, dsp::Atom::DelayReadLinear) == 1);
  CHECK(worstVsOracle(g, g.sched.schedule) == 0.0);
}

TEST_CASE("run-time bounds: where the compile-time bound suffices nothing is asked; a literal time is never asked") {
  // 10 ms floor: 480 ≥ kSufficientSubBlock, FD.1's schedule as it was.
  Built a;
  build(a, "patch K {\n  in x : audio\n  param t = 250ms [10ms..5s]\n  out y : audio\n  d = delay(x + 0.5 * d, t, 5s)\n  y = d\n}\n");
  CHECK(loopSubs(a.sched.schedule) == std::vector<uint32_t>{480});
  CHECK(loopBounds(a.sched.schedule) == std::vector<uint32_t>{0});
  CHECK(a.sched.schedule.loopBounds.empty());
  // A literal 5-sample delay: short, but a query could only say 5.
  Built l;
  build(l, "patch K {\n  in x : audio\n  out y : audio\n  d = delay(x + 0.5 * d, 5smp, 64smp)\n  y = d\n}\n");
  CHECK(loopSubs(l.sched.schedule) == std::vector<uint32_t>{5});
  CHECK(loopBounds(l.sched.schedule) == std::vector<uint32_t>{0});
  // maxLoopSubBlock = 1 (the per-sample reference) asks nothing either.
  ScheduleOptions per;
  per.maxLoopSubBlock = 1;
  Built p;
  build(p, "patch K {\n  in x : audio\n  param t = 250ms [0s..5s]\n  out y : audio\n  d = delay(x + 0.5 * d, t, 5s)\n  y = d\n}\n", per);
  CHECK(loopSubs(p.sched.schedule) == std::vector<uint32_t>{1});
  CHECK(loopBounds(p.sched.schedule) == std::vector<uint32_t>{0});
}

TEST_CASE("run-time bounds: the cut choice — the taps asked at run time are cut first, short stage delays stay fused") {
  // A tap with a 0 … 1 s knob and a 5-sample stage delay in series (an FDN lane with a diffuser stage). On compile-time
  // bounds the 5-sample line was the better cut (sub-block 5); now the tap alone is cut and asked.
  Built a;
  build(a, R"(patch S {
  in x : audio
  param t = 100ms [0s..1s]
  out y : audio
  long = delay(x + 0.5 * short, t, 1s)
  short = delay(long, 5smp, 64smp)
  y = short
}
)");
  const Schedule& s = a.sched.schedule;
  CHECK(loopBounds(s) == std::vector<uint32_t>{1});
  CHECK(loopSubs(s) == std::vector<uint32_t>{kNoCap});
  CHECK(kernels(s, dsp::Atom::DelayReadLinear) == 1);
  CHECK(kernels(s, dsp::Atom::DelayLinear) == 1);  // the short one, fused
  const BoundRun r = runBounded(a, s, 8192, 3);
  CHECK(r.worst == 0.0);
  CHECK(r.minBound == 4800);
  CHECK(worstVsOracle(a, s) == 0.0);
  // The compile-time schedule of the same patch cut the short line.
  Built ct;
  build(ct, a.text, compileTimeOnly());
  CHECK(loopSubs(ct.sched.schedule) == std::vector<uint32_t>{5});
  // A cycle through the short line alone: it has to be cut whatever the tap says, so nothing is gained by asking.
  Built b;
  build(b, R"(patch S {
  in x : audio
  param t = 100ms [0s..1s]
  out y : audio
  long = delay(x + 0.5 * short, t, 1s)
  short = delay(long + 0.3 * short, 5smp, 64smp)
  y = short
}
)");
  CHECK(loopSubs(b.sched.schedule) == std::vector<uint32_t>{5});
  CHECK(loopBounds(b.sched.schedule) == std::vector<uint32_t>{0});
  CHECK(worstVsOracle(b, b.sched.schedule) == 0.0);
  // Two lines that could both be asked, in series: a tap (0 … 1 s) and a stage delay on a live knob (0 … 5 ms). The one
  // whose range reaches further is cut; the stage delay runs inside the sub-block (cutting both would give the
  // shorter one's few samples).
  Built two;
  build(two, R"(patch S {
  in x : audio
  param t = 100ms [0s..1s]
  param smear = 1ms [0ms..5ms]
  out y : audio
  long = delay(x + 0.5 * stage, t, 1s)
  stage = delay_allpass(long, smear, 10ms)
  y = stage
}
)");
  CHECK(loopBounds(two.sched.schedule) == std::vector<uint32_t>{1});
  CHECK(kernels(two.sched.schedule, dsp::Atom::DelayReadLinear) == 1);
  CHECK(kernels(two.sched.schedule, dsp::Atom::DelayReadAllpass) == 0);
  CHECK(kernels(two.sched.schedule, dsp::Atom::DelayAllpass) == 1);
  CHECK(worstVsOracle(two, two.sched.schedule) == 0.0);
  CHECK(runBounded(two, two.sched.schedule, 8192, 3).minBound == 4800);
  // A compile-time line that has to be cut as well caps the asked one: both cut, at most its 12 frames per sub-block.
  Built c;
  build(c, R"(patch S {
  in x : audio
  param t = 100ms [0s..1s]
  param u = 0.25ms [0.25ms..0.25ms]
  out y : audio
  mid = delay(long + 0.3 * mid, u, 1s)
  long = delay(x + 0.5 * mid + 0.2 * long, t, 1s)
  short = delay(mid, 5smp, 64smp)
  y = short + long
}
)");
  CHECK(loopSubs(c.sched.schedule) == std::vector<uint32_t>{12});
  CHECK(loopBounds(c.sched.schedule) == std::vector<uint32_t>{1});
  CHECK(kernels(c.sched.schedule, dsp::Atom::DelayReadLinear) == 2);  // long and mid; the 5-sample line stays fused
  CHECK(worstVsOracle(c, c.sched.schedule) == 0.0);
  const BoundRun rc = runBounded(c, c.sched.schedule, 4096, 3);
  CHECK(rc.minBound == 12);
  CHECK(rc.maxBound == 12);
}

TEST_CASE("run-time bounds: an FDN of taps with per-lane times from one Size knob that reaches 0") {
  // FD.1's Fdn8 with a Size that goes down to 0: no compile-time bound; asked per lane, the loop runs in sub-blocks
  // of the shortest lane's tap (12 ms · size).
  Built b;
  build(b, R"(patch P {
  in x : audio
  param size = 1 [0..4]
  out y : audio ch(4)
  d = delay(x + 0.5 * d, (30ms, 12ms, 15ms, 21ms) * size, 1s)
  y = d
}
)");
  const Schedule& s = b.sched.schedule;
  REQUIRE(loopBounds(s) == std::vector<uint32_t>{4});  // (rendered by the engine tests: the oracle here is mono)
  CHECK(loopSubs(s) == std::vector<uint32_t>{kNoCap});
  CHECK(kernels(s, dsp::Atom::DelayReadLinear) == 4);
}

TEST_CASE("BR22.I delay lines: each lane's ring is as long as its own time can get, never longer than max") {
  // The state entries of the lines, by channel.
  auto frames = [](const Built& b) {
    std::vector<uint32_t> f;
    for (const StateEntry& e : b.sched.schedule.state.entries)
      if (e.tag.kernel == static_cast<uint16_t>(dsp::Atom::DelayWhole)) {
        if (f.size() <= e.channel) f.resize(e.channel + 1u);
        f[e.channel] = e.init.maxDelayFrames;
        CHECK(e.tag.extra == e.init.maxDelayFrames);
      }
    return f;
  };
  Built b;
  build(b, R"(patch P {
  in x : audio
  param size = 1 [0..2]
  out y : audio ch(4)
  y = delay_whole(x, (30ms, 12ms, 700ms, 1ms) * size, 1s)
}
)");
  const std::vector<uint32_t> f = frames(b);
  REQUIRE(f.size() == 4);
  // (The times are float products: up to one frame above the exact one.)
  const double want[] = {0.060, 0.024, 1.0, 0.002};
  for (uint32_t ch = 0; ch < 4; ++ch) {
    CAPTURE(ch);
    CHECK(f[ch] >= static_cast<uint32_t>(want[ch] * 48000.0));
    CHECK(f[ch] <= static_cast<uint32_t>(want[ch] * 48000.0) + 1);
  }
  Built k;  // 990 ms of 1 s: the same ring (65536 frames), so `max` stays and with it the state's tag
  build(k, R"(patch P {
  in x : audio
  param size = 1 [0..1]
  out y : audio ch(2)
  y = delay_whole(x, (990ms, 10ms) * size, 1s)
}
)");
  const std::vector<uint32_t> h = frames(k);
  REQUIRE(h.size() == 2);
  CHECK(h[0] == 48000);
  CHECK(h[1] <= 481);
  Built u;  // a time nothing bounds, and a literal one: max
  build(u, R"(patch P {
  in x : audio
  in t : audio
  out y : audio ch(2)
  y = delay_whole(x, (t, 10ms), 1s)
}
)");
  const std::vector<uint32_t> g = frames(u);
  REQUIRE(g.size() == 2);
  CHECK(g[0] == 48000);
  CHECK(g[1] == 48000);  // (one known value keeps max: an edit of the literal keeps the line's contents)
}
