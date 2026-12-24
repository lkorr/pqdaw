// TMM.6: the `oversample(n) { … }` region in the language and the compiler front end: parse → print → parse round
// trips (phase inputs, outputs inside, inlined expressions), the checker's errors (factor, nesting, declarations,
// phase inputs, the converters are not callable), infer()'s rate converters (which values, which kind, shared per
// value and region, none for params), sr = n·sr inside, n = 1 = the plain nodes, regions through subcircuits, and the
// scheduler (regions and buffers at n×, the state tags, a loop across the boundary, buffer reuse replayed).
#include <doctest/doctest.h>

#include "doctest_string_view.h"

#include <map>
#include <string>
#include <vector>

#include "pq/graph/infer.h"
#include "pq/graph/latency.h"
#include "pq/graph/optimise.h"
#include "pq/graph/parse.h"
#include "pq/graph/schedule.h"
#include "sched_replay.h"

using namespace pq::graph;

namespace {

std::string diagText(const std::vector<Diagnostic>& ds, std::string_view src) {
  std::string s;
  for (const Diagnostic& d : ds) s += formatDiagnostic(src, d) + "\n";
  return s;
}

ParseResult parseOk(const std::string& src) {
  ParseResult r = parseDetailed(src, "os.pqp");
  REQUIRE_MESSAGE(r.ok(), diagText(r.diagnostics, src));
  return r;
}

std::string parseErrors(const std::string& src) {
  ParseResult r = parseDetailed(src, "os.pqp");
  REQUIRE_FALSE(r.ok());
  return diagText(r.diagnostics, src);
}

struct Front {
  ParseResult parsed;
  PatchLibrary lib;
  TypedPatch typed;
};

// parse → infer → optimise (48 kHz) of the first patch.
void front(Front& f, const std::string& src, bool voiceContext = false) {
  f.parsed = parseOk(src);
  f.lib.add(f.parsed.file);
  InferOptions io;
  io.library = &f.lib;
  io.voiceContext = voiceContext;
  InferResult inf = inferDetailed(f.parsed.file.patches[0], io);
  REQUIRE_MESSAGE(inf.ok(), diagText(inf.diagnostics, src));
  OptimiseOptions oo;
  oo.sampleRate = 48000.0;
  auto opt = optimise(std::move(inf.typed), oo);
  REQUIRE_MESSAGE(opt.ok(), (opt.ok() ? std::string() : opt.error().message));
  f.typed = std::move(opt.value());
}

std::string inferErrors(const std::string& src) {
  ParseResult pr = parseOk(src);
  PatchLibrary lib;
  lib.add(pr.file);
  InferOptions io;
  io.library = &lib;
  InferResult inf = inferDetailed(pr.file.patches[0], io);
  REQUIRE_FALSE(inf.ok());
  return diagText(inf.diagnostics, src);
}

std::map<std::string, int> atomCounts(const TypedPatch& tp) {
  std::map<std::string, int> m;
  for (NodeIndex n = 0; n < tp.patch.nodeCount(); ++n)
    if (tp.patch.node(n).kind == NodeKind::Atom) ++m[std::string(atomSignature(tp.patch.node(n).atom).name)];
  return m;
}

const char* kTanh = R"(
patch Tanh {
  in    x : audio
  param drive = 8 [1..32]
  out   y : audio
  oversample(4) {
    y = tanh(x * drive)
  }
}
)";

}  // namespace

TEST_CASE("oversample: parse → print → parse round trip") {
  const std::string src = R"(
patch P {
  param k = 2 [1..8]
  in    x : audio
  in    hz : audio
  out   y : audio
  out   z : audio

  ph = phasor(hz)
  pair = svf2(x)
  oversample(8, phase: ph, pair.hp) {
    a = tanh(x * k) + sine(ph) + pair.hp
    b = z1(a) * 0.5
    y = a - b
  }
  oversample(2) {
    w = sr * 1
  }
  z = w * x
}

patch svf2 {
  in  x : audio
  out lp : audio
  out hp : audio
  l = x * 0.5
  lp = l
  hp = x - l
}
)";
  const ParseResult first = parseOk(src);
  const Patch& p = first.file.patches[0];
  REQUIRE(p.regions().size() == 2);
  CHECK(p.regions()[0].factor == 8);
  CHECK(p.regions()[0].phase == std::vector<std::string>{"ph", "pair.hp"});
  CHECK(p.regions()[1].factor == 2);
  // Every node a region's bindings create is in it; declarations and outer bindings are not.
  CHECK(p.node(*p.findByName("a")).region == 1);
  CHECK(p.node(*p.findByName("b")).region == 1);
  CHECK(p.node(*p.findByName("w")).region == 2);
  CHECK(p.node(*p.findByName("ph")).region == 0);
  CHECK(p.node(*p.findByName("z")).region == 0);
  CHECK(p.node(*p.findByName("y")).region == 0);  // the output itself
  const std::string printed = print(first.file);
  CAPTURE(printed);
  CHECK(printed.find("  oversample(8, phase: ph, pair.hp) {\n") != std::string::npos);
  CHECK(printed.find("    y = a - b\n") != std::string::npos);  // an output's statement goes where it is computed
  const ParseResult second = parseOk(printed);
  CHECK(second.file.patches[0] == p);
  CHECK(print(second.file) == printed);
  // An alias as the phase input resolves to the value it names.
  const ParseResult alias = parseOk(R"(
patch A {
  in hz : audio
  out y : audio
  acc = phasor(hz)
  p = acc
  oversample(4, phase: p) {
    y = sine(p)
  }
}
)");
  CHECK(alias.file.patches[0].regions()[0].phase == std::vector<std::string>{"acc"});
}

TEST_CASE("oversample: checker errors") {
  CHECK(parseErrors("patch P {\n  out y : audio\n  oversample(3) {\n    y = 1\n  }\n}\n")
            .find("the oversampling factor must be 1, 2, 4, 8 or 16") != std::string::npos);
  CHECK(parseErrors("patch P {\n  out y : audio\n  oversample(2) {\n    oversample(2) {\n      y = 1\n    }\n  }\n}\n")
            .find("oversample regions cannot be nested") != std::string::npos);
  CHECK(parseErrors("patch P {\n  out y : audio\n  oversample(2) {\n    param k = 1\n    y = k\n  }\n}\n")
            .find("only bindings") != std::string::npos);
  CHECK(parseErrors("patch P {\n  in x : audio\n  out y : audio\n  oversample(2, phase: q) {\n    y = x\n  }\n}\n")
            .find("unknown phase input 'q'") != std::string::npos);
  CHECK(parseErrors("patch P {\n  in x : audio\n  out y : audio\n  oversample(2, phase: q) {\n    q = phasor(x)\n    y = q\n  }\n}\n")
            .find("is computed inside its oversample region") != std::string::npos);
  CHECK(parseErrors("patch P {\n  in x : audio\n  out y : audio\n  y = oversample_up(x, 2)\n}\n")
            .find("unknown function 'oversample_up'") != std::string::npos);
  // A region inside a callee that is called inside a region.
  CHECK(inferErrors(R"(
patch P {
  in x : audio
  out y : audio
  oversample(2) {
    y = inner(x)
  }
}
patch inner {
  in x : audio
  out y : audio
  oversample(4) {
    y = tanh(x)
  }
}
)")
            .find("oversample regions cannot be nested") != std::string::npos);
}

// BR.B: a feedback loop through a region's boundary runs whole inside the region (a loop runs at one rate): infer()
// moves its outside nodes in, so the converters sit where the signals leave and enter the loop — exactly the patch
// with the loop written inside the region. (Before, the scheduler refused it and the playback link cut its wire.)
TEST_CASE("oversample (BR.B): a feedback loop across the boundary joins the region; it schedules as the loop inside") {
  auto build = [](Front& f, const char* src) {
    front(f, src);
    const ScheduleResult s = scheduleDetailed(f.typed, ScheduleOptions{});
    REQUIRE_MESSAGE(s.ok(), diagText(s.diagnostics, ""));
    return s;
  };
  Front across, inside;
  const ScheduleResult a = build(across, R"(
patch L {
  in x : audio
  out y : audio
  fb = z1(v) * 0.5
  oversample(2) {
    v = tanh(x + fb)
  }
  y = v
}
)");
  const ScheduleResult b = build(inside, R"(
patch L {
  in x : audio
  out y : audio
  oversample(2) {
    fb = z1(v) * 0.5
    v = tanh(x + fb)
  }
  y = v
}
)");
  // One converter in (x), one out (v), none inside the loop; every loop node at 2× (the z1 and the gain too).
  auto m = atomCounts(across.typed);
  CHECK(m["oversample_up"] == 1);
  CHECK(m["oversample_down"] == 1);
  CHECK(atomCounts(inside.typed) == m);
  for (const TypedPatch* tp : {&across.typed, &inside.typed})
    for (NodeIndex n = 0; n < tp->patch.nodeCount(); ++n) {
      const Node& nd = tp->patch.node(n);
      if (nd.kind != NodeKind::Atom) continue;
      const std::string_view name = atomSignature(nd.atom).name;
      if (name == "z1" || name == "tanh" || name == "mul" || name == "add") CHECK_MESSAGE(tp->factorOf(tp->origin[n].region) == 2, name);
    }
  CHECK(a.schedule.ops.size() == b.schedule.ops.size());
  CHECK(a.schedule.regions.size() == b.schedule.regions.size());
  // Two regions (2× and 4×) in one loop: the loop runs in the faster one.
  Front two;
  (void)build(two, R"(
patch T {
  in x : audio
  out y : audio
  oversample(2) {
    u = tanh(x + w * 0.5)
  }
  oversample(4) {
    w = z1(u) * 0.9
  }
  y = u
}
)");
  for (NodeIndex n = 0; n < two.typed.patch.nodeCount(); ++n) {
    const Node& nd = two.typed.patch.node(n);
    if (nd.kind == NodeKind::Atom && (atomSignature(nd.atom).name == "z1" || atomSignature(nd.atom).name == "tanh"))
      CHECK(two.typed.factorOf(two.typed.origin[n].region) == 4);
  }
}

TEST_CASE("oversample: infer inserts one converter per value and region; params, constants and n = 1 get none") {
  Front f;
  front(f, kTanh);
  auto m = atomCounts(f.typed);
  CHECK(m["oversample_up"] == 1);
  CHECK(m["oversample_down"] == 1);
  CHECK(m["oversample_phase"] == 0);
  REQUIRE(f.typed.oversample.size() == 1);
  CHECK(f.typed.oversample[0].factor == 4);
  for (NodeIndex n = 0; n < f.typed.patch.nodeCount(); ++n) {
    const Node& nd = f.typed.patch.node(n);
    if (nd.kind != NodeKind::Atom) continue;
    const std::string_view name = atomSignature(nd.atom).name;
    if (name == "tanh" || name == "mul" || name.starts_with("oversample_")) CHECK(f.typed.origin[n].region == 1);
  }
  // The same value read twice inside: one up converter; a phase input: oversample_phase; a bool: hold / any.
  Front g;
  front(g, R"(
patch P {
  in x : audio
  in hz : audio
  in gate : bool
  out y : audio
  out g2 : bool
  ph = phasor(hz)
  oversample(2, phase: ph) {
    y = tanh(x) * x + sine(ph)
    g2 = rise(gate)
  }
}
)");
  m = atomCounts(g.typed);
  CHECK(m["oversample_up"] == 1);
  CHECK(m["oversample_phase"] == 1);
  CHECK(m["oversample_hold"] == 1);
  CHECK(m["oversample_any"] == 1);
  CHECK(m["oversample_down"] == 1);
  // n = 1: the plain nodes.
  Front one;
  front(one, "patch P {\n  in x : audio\n  out y : audio\n  oversample(1) {\n    y = tanh(x)\n  }\n}\n");
  CHECK(one.typed.oversample.empty());
  for (const auto& [name, count] : atomCounts(one.typed)) CHECK_FALSE(name.starts_with("oversample_"));
}

TEST_CASE("oversample: sr inside is n·sr; durations count the region's samples") {
  Front f;
  front(f, R"(
patch P {
  in x : audio
  out y : audio
  out s : audio
  oversample(4) {
    y = x * sr
  }
  s = x * sr
}
)");
  // Optimised: the two products have literals 192000 and 48000.
  std::vector<double> lits;
  for (NodeIndex n = 0; n < f.typed.patch.nodeCount(); ++n)
    if (f.typed.patch.node(n).kind == NodeKind::Const) lits.push_back(f.typed.patch.constant(n).value());
  CHECK(std::find(lits.begin(), lits.end(), 192000.0) != lits.end());
  CHECK(std::find(lits.begin(), lits.end(), 48000.0) != lits.end());
  // A delay line inside: its ring is sized at the region's rate.
  Front d;
  front(d, R"(
patch D {
  in x : audio
  out y : audio
  oversample(2) {
    y = delay(x, 1ms, 10ms)
  }
}
)");
  const ScheduleResult s = scheduleDetailed(d.typed, ScheduleOptions{});
  REQUIRE(s.ok());
  bool found = false;
  for (const StateEntry& e : s.schedule.state.entries)
    if (e.tag.kernel == static_cast<uint16_t>(pq::dsp::Atom::DelayLinear)) {
      CHECK(e.init.maxDelayFrames == 960);  // 10 ms at 96 kHz
      CHECK(e.tag.factor == 2);
      found = true;
    }
  CHECK(found);
}

TEST_CASE("oversample: regions through subcircuits; voice regions") {
  Front f;
  front(f, R"(
patch P {
  in x : audio
  out y : audio
  oversample(4) {
    y = shape(x)
  }
}
patch shape {
  in x : audio
  out y : audio
  y = tanh(x * 3) + z1(x)
}
)");
  auto m = atomCounts(f.typed);
  CHECK(m["oversample_up"] == 1);
  CHECK(m["oversample_down"] == 1);
  for (NodeIndex n = 0; n < f.typed.patch.nodeCount(); ++n)
    if (f.typed.patch.node(n).kind == NodeKind::Atom && atomSignature(f.typed.patch.node(n).atom).name == "z1")
      CHECK(f.typed.origin[n].region == 1);
  // A per-voice region: the converters run per voice (voice.hz is an engine source: it is upsampled).
  Front v;
  front(v, R"(
patch V {
  out y : audio voice
  oversample(2) {
    y = tanh(sine(phasor(voice.hz)) * 4)
  }
}
)",
        true);
  const ScheduleResult s = scheduleDetailed(v.typed, ScheduleOptions{});
  REQUIRE_MESSAGE(s.ok(), diagText(s.diagnostics, ""));
  bool voiceRegion = false;
  for (const Region& r : s.schedule.regions)
    if (r.factor == 2) {
      CHECK(r.poly == Poly::Voice);
      voiceRegion = true;
    }
  CHECK(voiceRegion);
}

TEST_CASE("oversample: the schedule runs the region at n× (regions, buffers, state tags, buffer reuse)") {
  Front f;
  front(f, kTanh);
  const ScheduleResult s = scheduleDetailed(f.typed, ScheduleOptions{});
  REQUIRE(s.ok());
  const Schedule& sc = s.schedule;
  uint32_t oversampled = 0, rampRegions = 0;
  for (const Region& r : sc.regions) {
    if (r.factor == 1) continue;
    // TX.smooth: a param read inside the region gets its param_ramp at the region's rate (its own region first).
    if (r.numOps > 0 && sc.ops[r.firstOp].kernel == pq::dsp::Atom::ParamRamp) {
      ++rampRegions;
      CHECK(r.factor == 4);
      for (uint32_t i = r.firstOp; i < r.firstOp + r.numOps; ++i) {
        CHECK(sc.ops[i].kernel == pq::dsp::Atom::ParamRamp);
        CHECK(sc.buffers[sc.outputsOf(sc.ops[i])[0].index].factor == 4);
      }
      continue;
    }
    ++oversampled;
    CHECK(r.factor == 4);
    CHECK(r.kind != RegionKind::Control);
    // Every op of the region: its block operands hold 4 samples per frame, except the converters' base-rate side.
    for (uint32_t i = r.firstOp; i < r.firstOp + r.numOps; ++i) {
      const Op& op = sc.ops[i];
      const bool up = op.kernel == pq::dsp::Atom::OversampleUp, down = op.kernel == pq::dsp::Atom::OversampleDown;
      for (const Operand& o : sc.inputs(op))
        if (o.kind == Operand::Kind::Buffer && sc.buffers[o.index].cls == Buffer::Class::Block)
          CHECK(sc.buffers[o.index].factor == (up ? 1 : 4));
      for (const Operand& o : sc.outputsOf(op))
        if (o.kind == Operand::Kind::Buffer) CHECK(sc.buffers[o.index].factor == (down ? 1 : 4));
    }
  }
  CHECK(oversampled == 1);  // up, the region's ops and down stay together
  CHECK(rampRegions == 1);  // drive's
  for (const StateEntry& e : sc.state.entries)
    if (e.tag.kernel == static_cast<uint16_t>(pq::dsp::Atom::OversampleUp)) CHECK(e.tag.factor == 4);
  for (const OutputRef& o : sc.outputs)
    if (o.value.kind == Operand::Kind::Buffer) CHECK(sc.buffers[o.value.index].factor == 1);
  CHECK(dump(sc, f.typed).find("oversampled x4") != std::string::npos);
  CHECK(sched_replay::check(f.typed, ScheduleOptions{}) == "");
  // AQ.23: the region sleeps in silence (tanh(0) = 0, the converters' histories decay), with its converters: they are in it.
  REQUIRE(sc.sleep.regions.size() == sc.regions.size());
  for (uint32_t r = 0; r < sc.regions.size(); ++r)
    if (sc.regions[r].factor > 1 && sc.regions[r].numOps > 0 && sc.ops[sc.regions[r].firstOp].kernel != pq::dsp::Atom::ParamRamp)
      CHECK(sc.sleep.regions[r].segment != kNone);
}

TEST_CASE("oversample: a setting names the factor (TMM.12) — per instance, round trip, 1 = no region, errors") {
  const std::string src = R"(
patch P {
  in    x  : audio
  in    hq : real const = 1
  out   y  : audio
  oversample(hq) {
    y = tanh(x * 4)
  }
}

patch Twice {
  in  x : audio
  out y : audio
  out z : audio
  a = P(x, hq: 2)
  b = P(x)
  y = a
  z = b
}

patch Forward {
  in  x : audio
  in  q : real const = 4
  out y : audio
  y = P(x, hq: q)
}
)";
  const ParseResult first = parseOk(src);
  const Patch& p = first.file.patches[0];
  REQUIRE(p.regions().size() == 1);
  CHECK(p.regions()[0].factorFrom == "hq");
  const std::string printed = print(first.file);
  CAPTURE(printed);
  CHECK(printed.find("  oversample(hq) {\n") != std::string::npos);
  const ParseResult second = parseOk(printed);
  CHECK(second.file.patches[0] == p);
  CHECK(print(second.file) == printed);
  // Alone: the default 1 is the plain nodes.
  Front alone;
  front(alone, src);
  CHECK(alone.typed.oversample.empty());
  // Two instances: hq 2 gets a region of factor 2, the default none.
  PatchLibrary lib;
  lib.add(first.file);
  InferOptions io;
  io.library = &lib;
  InferResult two = inferDetailed(first.file.patches[1], io);
  REQUIRE_MESSAGE(two.ok(), diagText(two.diagnostics, src));
  REQUIRE(two.typed.oversample.size() == 1);
  CHECK(two.typed.oversample[0].factor == 2);
  auto m = atomCounts(two.typed);
  CHECK(m["oversample_up"] == 1);
  CHECK(m["oversample_down"] == 1);
  CHECK(m["tanh"] == 2);
  // Through the caller's own setting.
  InferResult fwd = inferDetailed(first.file.patches[2], io);
  REQUIRE_MESSAGE(fwd.ok(), diagText(fwd.diagnostics, src));
  REQUIRE(fwd.typed.oversample.size() == 1);
  CHECK(fwd.typed.oversample[0].factor == 4);
  // Errors: not a const input; a value that is no factor.
  CHECK(parseErrors("patch P {\n  in x : audio\n  out y : audio\n  oversample(x) {\n    y = x\n  }\n}\n")
            .find("must be a `real const` input of the patch") != std::string::npos);
  CHECK(inferErrors("patch P {\n  in x : audio\n  in hq : real const = 3\n  out y : audio\n  oversample(hq) {\n    y = x\n  }\n}\n")
            .find("must be a literal 1, 2, 4, 8 or 16") != std::string::npos);
}

// OS.1: a region with a loop factor (`loop: n`, a module's automatic oversampling: the lowering writes the project's
// feedback-loop oversampling there) runs at min(factor, n) when a feedback loop runs through it — the whole region —,
// n = 1 dissolves it (the loop at the base rate, no converters); without a loop through it, or without `loop:`, the
// factor is kept; the text form round-trips.
TEST_CASE("oversample (AQ.13): any number of phase accumulators in a region schedules (45, 58 and 59 were refused)") {
  // The rewrite of frac(z1 + x) appends nodes to the array it held a reference into: with some counts the array grew in
  // the middle of one rewrite, the new nodes got a freed node's origin (no region), and the loop "crossed the boundary".
  for (int n = 2; n < 60; ++n) {
    CAPTURE(n);
    std::string body, sum = "0";
    for (int k = 0; k < n; ++k) {
      const std::string p = "ph" + std::to_string(k);
      body += "    " + p + " = frac(z1(" + p + ") + x * 0.00" + std::to_string(1 + k) + ")\n";
      sum = "(" + sum + " + " + p + ")";
    }
    Front f;
    front(f, "patch P { in x : audio\n  out y : audio\n  oversample(4) {\n" + body + "    s = " + sum + "\n  }\n  y = s\n}\n");
    auto s = schedule(std::move(f.typed), {});
    CHECK_MESSAGE(s.ok(), (s.ok() ? std::string() : s.error().message));
  }
}

TEST_CASE("oversample (WV.1): a live Wavetable in a feedback loop runs without strides, one outside a loop keeps them") {
  auto mode = [](const std::string& phase) {
    Front f;
    front(f, R"(
patch W {
  in x : audio
  out y : audio
  ph = )" + phase + R"(
  oversample(16, phase: ph) {
    v = wavetable_live(ph, 0, 0.3, 0, 0, 0, 0, 0, 0, 1.25, 1)
  }
  y = v
}
)");
    const Patch& p = f.typed.patch;
    for (const Wire& w : p.wires())
      if (p.node(w.to.node).kind == NodeKind::Atom && p.node(w.to.node).atom == atomId("wavetable_live") &&
          p.inputName(w.to.node, w.to.port) == "mode") {
        REQUIRE(p.node(w.from.node).kind == NodeKind::Const);
        return p.constant(w.from.node).value();
      }
    return -1.0;
  };
  CHECK(mode("frac(x)") == 1.25);
  CHECK(mode("frac(x + z1(v) * 0.1)") == 1.0);              // a frame a call
  CHECK(mode("frac(x + delay(v, 100, 200) * 0.1)") == 1.0);  // sub-blocks
}

TEST_CASE("oversample (WV.1): a live Wavetable with corrections reports what it holds its output back by") {
  // The latency at `out`, less the same region's without corrections (its converters).
  auto late = [](uint32_t factor, const std::string& mode, const std::string& phase = "frac(x)") {
    double at[2] = {};
    for (int corr = 0; corr < 2; ++corr) {
      Front f;
      front(f, "patch W {\n  in x : audio\n  out y : audio\n  ph = " + phase + "\n  oversample(" + std::to_string(factor) +
                   ", phase: ph) {\n    v = wavetable_live(ph, 0, 0.3, 0, 0, 0, 0, 0, 0, " + mode + ", " + std::to_string(corr) +
                   ")\n  }\n  y = v\n}\n");
      const std::vector<double> lat = pathLatency(f.typed);
      for (NodeIndex n = 0; n < f.typed.patch.nodeCount(); ++n)
        if (f.typed.patch.node(n).kind == NodeKind::Output) at[corr] = arrivalLatency(f.typed, lat, n);
    }
    return at[1] - at[0];
  };
  CHECK(late(2, "1") == doctest::Approx(2.0));
  CHECK(late(4, "1.25") == doctest::Approx(1.0));  // (no strides at x4)
  CHECK(late(8, "1") == doctest::Approx(0.5));
  CHECK(late(8, "1.25") == doctest::Approx(1.0));
  CHECK(late(16, "1") == doctest::Approx(0.25));
  CHECK(late(16, "1.25") == doctest::Approx(1.0));
}

TEST_CASE("oversample (OS.1): the loop factor caps a region a feedback loop runs through") {
  auto loopSrc = [](const std::string& head) {
    return std::string(R"(
patch L {
  in x : audio
  out y : audio
  out s : audio
  fb = z1(v) * 0.5
  )") + head + R"( {
    v = tanh(x + fb)
    s = tanh(x * 2)
  }
  y = v
}
)";
  };
  auto factors = [](const TypedPatch& tp, std::string_view atom) {
    std::vector<uint32_t> out;
    for (NodeIndex n = 0; n < tp.patch.nodeCount(); ++n) {
      const Node& nd = tp.patch.node(n);
      if (nd.kind != NodeKind::Atom) continue;
      const std::string_view name = atomSignature(nd.atom).name;
      // "*": every atom but the converters (the optimiser may rewrite tanh into another atom)
      if (atom == "*" ? !name.starts_with("oversample_") : name == atom) out.push_back(tp.factorOf(tp.origin[n].region));
    }
    return out;
  };
  {  // round trip
    const ParseResult first = parseOk(loopSrc("oversample(16, loop: 4)"));
    REQUIRE(first.file.patches[0].regions().size() == 1);
    CHECK(first.file.patches[0].regions()[0].loop == 4);
    const std::string printed = print(first.file);
    CAPTURE(printed);
    CHECK(printed.find("  oversample(16, loop: 4) {\n") != std::string::npos);
    CHECK(parseOk(printed).file.patches[0] == first.file.patches[0]);
    CHECK(parseErrors(loopSrc("oversample(16, loop: 3)")).find("the feedback-loop factor must be 1, 2, 4, 8 or 16") != std::string::npos);
  }
  for (const uint32_t n : {16u, 8u, 4u, 2u}) {  // capped: the loop's nodes and the region's other node at min(16, n)
    CAPTURE(n);
    Front f;
    front(f, loopSrc("oversample(16, loop: " + std::to_string(n) + ")"));
    CHECK(factors(f.typed, "z1") == std::vector<uint32_t>{n});
    for (const uint32_t g : factors(f.typed, "*")) CHECK(g == n);
    CHECK(atomCounts(f.typed)["oversample_up"] == 1);  // x, shared by both tanh
    CHECK(scheduleDetailed(f.typed, ScheduleOptions{}).ok());
  }
  {  // loop: 1 — no region: the loop at the base rate, no converters
    Front f;
    front(f, loopSrc("oversample(16, loop: 1)"));
    CHECK(factors(f.typed, "z1") == std::vector<uint32_t>{1});
    for (const uint32_t g : factors(f.typed, "*")) CHECK(g == 1);
    auto m = atomCounts(f.typed);
    CHECK(m["oversample_up"] == 0);
    CHECK(m["oversample_down"] == 0);
    CHECK(scheduleDetailed(f.typed, ScheduleOptions{}).ok());
  }
  {  // no `loop:` (a factor the user chose): BR.B's join at the region's own factor
    Front f;
    front(f, loopSrc("oversample(16)"));
    CHECK(factors(f.typed, "z1") == std::vector<uint32_t>{16});
  }
  {  // no loop through the region: its factor is kept
    Front f;
    front(f, R"(
patch N {
  in x : audio
  out y : audio
  oversample(16, loop: 2) {
    y = tanh(x)
  }
}
)");
    CHECK_FALSE(factors(f.typed, "*").empty());
    for (const uint32_t g : factors(f.typed, "*")) CHECK(g == 16);
  }
  {  // a loop through a capped region and a chosen one: the chosen factor stays; the loop joins the faster region
    Front f;
    front(f, R"(
patch T {
  in x : audio
  out y : audio
  oversample(16, loop: 1) {
    u = tanh(x + w * 0.5)
  }
  oversample(4) {
    w = z1(u) * 0.9
  }
  y = u
}
)");
    CHECK(factors(f.typed, "z1") == std::vector<uint32_t>{4});
    for (const uint32_t g : factors(f.typed, "*")) CHECK(g == 4);
  }
}
