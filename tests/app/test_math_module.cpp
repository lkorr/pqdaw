// MX.6 (docs/plans/MX.md "Semantics", "MX.6"; pq/document/modules.h "the Math module"; pq/document/math_expr.h):
//   old ops     every two-input op the module had before equations (MX.2), as its equation, plays mathExprReference over
//               every pair of 16 edge values for A and B (±0, ±1e-30, ±1e-9, ±1e18, …) on the interpreter and the JIT,
//               read back through the module's own trace tap (A, B and Out of the same samples): gates exactly,
//               arithmetic within float rounding, wrap / fold / mod in range where the quotient is past float resolution;
//               nothing non-finite ever leaves. Every block runs under RtScope (the allocation trap).
//   equations   every function, powers, guards, gates read by arithmetic, three and four inputs (C, D typed) over 16
//               everyday values, the same way
//   long delay  MX.15: a comb A + 0.5 · y[−n] plays its exact impulse response (one delay_whole, its ring from the constant)
//   oversample  the group's `oversample` setting puts the module into one oversample region at its factor
//   (perf)      an off-screen Math module (its trace tap unwatched) against a bare op and against the bare op plus an
//               off-screen Oscilloscope module
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <numbers>
#include <string>
#include <tuple>
#include <vector>

#include "pq/app/project_link.h"
#include "pq/compile/compile.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/core/tap_ring.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/modules_math.h"
#include "pq/document/lanes.h"
#include "pq/document/lower.h"
#include "pq/document/math_expr.h"
#include "pq/document/panel.h"
#include "pq/document/serialize.h"
#include "pq/dsp/curve.h"
#include "pq/engine/project_compile.h"
#include "playback_fixture.h"

using namespace pq;
using namespace pq::doc;

namespace {

constexpr uint32_t kBlock = 64;
constexpr double kRate = 48000.0;

const DeviceLibrary& library() { return playback_fixture::unitsLibrary(); }

struct Doc {
  DocumentStore store;
  TrackId track;
  Doc() {
    store.setDeviceLibrary(&library());
    track = edit(ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, "T")).tracks.at(0);
  }
  const Project& doc() const { return *store.current(); }
  ops::Edit edit(const Result<ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    return *e;
  }
  void cmd(Command c) {
    const Status st = store.dispatch(std::move(c));
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  }
  DeviceId block(std::string patch) {
    return edit(ops::addDevice(doc(), store.ids(), track, std::move(patch), DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  }
  DeviceId atom(std::string name) { return block(std::string(kAtomDevicePrefix) + name); }
  DeviceId constant(double v) {  // a value block giving v (a flat linear curve)
    const DeviceId d = block(std::string(kValueDevice));
    cmd(SetParamCurve{d, std::string(kValueParam), dsp::curvePreset(dsp::CurvePreset::Linear, v, v), true});
    return d;
  }
  void wire(DeviceId from, std::string port, DeviceId to, std::string param) {
    edit(ops::connectWire(doc(), store.ids(), from, std::move(port), to, std::move(param)));
  }
  void toMixer(DeviceId from, std::string port) {
    Wire w;
    w.from = from;
    w.port = std::move(port);
    w.mixer = track;
    edit(ops::connect(doc(), store.ids(), w));
  }
  DeviceId module(std::string_view key) {
    return edit(ops::addDevice(doc(), store.ids(), track, std::string(kModuleItemPrefix) + std::string(key), DeviceKind::AudioEffect,
                               ops::kOffPath)).devices.at(0);
  }
  // A Math module with equation `text` (its letters typed 0: the default).
  DeviceId math(std::string_view text) {
    const DeviceId g = module("math");
    edit(ops::setMathEquation(doc(), store.ids(), g, text));
    probe(g);
    return g;
  }
  // BR17.F (modules.h "ORDER"): module `g`'s letters in the order `letters` (ops::setMathOrder) — the first is its first
  // port, where a cable into the module goes. (A module starts as X and keeps X first when its equation is typed.)
  void order(DeviceId g, std::string_view letters) {
    std::vector<uint32_t> l;
    for (const char c : letters) l.push_back(static_cast<uint32_t>(c - 'A'));
    edit(ops::setMathOrder(doc(), store.ids(), g, l));
    probe(g);
    REQUIRE(mathLetterOrder(info(g).roles) == l);
  }
  // Value block `value` typed `units`.
  void type(DeviceId value, double units) {
    const pq::dsp::Curve& c = *findDevice(doc(), value).device->curve(kValueParam);
    edit(ops::setDeviceParam(doc(), value, std::string(kValueParam), pq::dsp::curvePosition(c, pq::dsp::curveOutput(c, units), 0.5)));
    REQUIRE(std::fabs(valueBlockUnits(*findDevice(doc(), value).device) - units) < 1e-6);
  }
  MathInfo info(DeviceId g) const {
    const std::optional<MathInfo> m = mathInfo(doc(), g);
    REQUIRE(m.has_value());
    return *m;
  }
  const Device& dev(DeviceId d) const { return *findDevice(doc(), d).device; }
  // MX.18b: a module of ONE operation has the round face everywhere — no scopes, so no trace tap. The sweeps read every
  // module through a tap laid out as the full face's (every letter's side in letter order, then Out), so such a module
  // gets one probe scope added to its face (a test probe: the face is unchanged otherwise, and finishMath keeps a round
  // face while its text stands). A module with a tap of its own is left alone.
  void probe(DeviceId g) {
    const Device& m = dev(g);
    REQUIRE(m.hasPanel());
    for (const PanelElement& e : m.panel->elements)
      if (!elementTraces(e).empty()) return;
    REQUIRE(mathPanelOp(*m.panel));
    const MathInfo mi = info(g);
    PanelElement scope;
    scope.id = 900;
    scope.kind = "scope";
    scope.w = 10;
    scope.h = 10;
    for (uint32_t l = 0; l < kMathLetters; ++l)
      if (mi.roles.sides[l].valid()) scope.bindings.push_back(signalBinding(mi.roles.sides[l].in, "y"));
    if (scope.bindings.empty()) scope.bindings.push_back(signalBinding(g, "y"));  // (as the full face: two signals or more)
    scope.bindings.push_back(signalBinding(g, "y"));
    Panel p = *m.panel;
    p.elements.push_back(std::move(scope));
    cmd(SetGroupPanel{g, std::make_shared<const Panel>(std::move(p))});
    REQUIRE(panelTaps(*dev(g).panel).size() == 1);
  }
  // A source stepping through `values` at audio rate: values[floor(phasor(hz) · n)] (a chain of two-input muxes).
  std::pair<DeviceId, std::string> stepper(double hz, const std::vector<double>& values) {
    const double n = static_cast<double>(values.size());
    const DeviceId ph = atom("phasor");
    wire(constant(hz), std::string(kValueOutput), ph, "hz");
    const DeviceId scaled = atom("mul");
    wire(ph, "out", scaled, "a");
    wire(constant(n), std::string(kValueOutput), scaled, "b");
    const DeviceId index = atom("floor");
    wire(scaled, "out", index, "x");
    std::pair<DeviceId, std::string> r{constant(values.back()), std::string(kValueOutput)};
    for (size_t i = values.size() - 1; i-- > 0;) {
      std::pair<DeviceId, std::string> at{index, "out"};
      if (i > 0) {
        const DeviceId s = atom("sub");
        wire(index, "out", s, "a");
        wire(constant(static_cast<double>(i)), std::string(kValueOutput), s, "b");
        at = {s, "out"};
      }
      const DeviceId m = atom("mux");
      wire(at.first, at.second, m, "index");
      wire(constant(values[i]), std::string(kValueOutput), m, "in0");
      wire(r.first, r.second, m, "in1");
      r = {m, "out"};
    }
    return r;
  }
};

// The module's trace scope element (the panel's "scope" bound to A, B and Out).
const PanelElement& traceElement(const Device& g) {
  REQUIRE(g.hasPanel());
  for (const PanelElement& e : g.panel->elements)
    if (!elementTraces(e).empty()) return e;
  FAIL("no trace scope");
  return g.panel->elements.front();
}

std::unique_ptr<app::ProjectLink> makeLink(const Snapshot& s, bool jit) {
  app::LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = jit;
  c.idleUnits = false;
  c.sampleRate = kRate;
  auto l = app::ProjectLink::create(c, s);
  REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
  REQUIRE((*l)->waitForMetaTables());
  if (jit) REQUIRE((*l)->waitForJit(180.0));
  return std::move(*l);
}

void process(app::ProjectLink& link, uint32_t blocks, int64_t& t) {
  std::vector<float> L(kBlock), R(kBlock);
  for (uint32_t b = 0; b < blocks; ++b) {
    float* ch[2] = {L.data(), R.data()};
    {
      RtScope rt;
      DenormalGuard dg;
      link.engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, t});
    }
    t += kBlock;
  }
}

// 16 edge values (A steps every sample, B every 16 samples: 256 samples hold every pair).
const std::vector<double> kEdges = {0.0, -0.0, 1e-30, -1e-30, 1e-9, -1e-9, 1e18, -1e18, 0.5, -0.5, 1.0, -1.0, 2.5, -3.0, 7.0, -0.25};
// 16 everyday values for the equations beyond the old two-input ops (functions, powers, mixes).
const std::vector<double> kValues = {0.0, 0.25, -0.25, 0.5, -0.5, 0.75, 1.0, -1.0, 1.5, -2.0, 2.5, -3.0, 7.0, 0.1, -0.3, 4.0};

struct Check {
  uint64_t frames = 0, bad = 0, nonFinite = 0;
  double worst = 0.0;
  std::string first;
};

// The two-input operations the module had before equations (MX.2), each as its equation: `key` picks the tolerance rule.
struct OldOp {
  const char* key;
  const char* equation;
};
constexpr OldOp kOldOps[] = {
    {"lt", "A < B"},        {"gt", "A > B"},          {"le", "A <= B"},           {"ge", "A >= B"},        {"eq", "A == B"},
    {"ne", "A != B"},       {"and", "A and B"},       {"or", "A or B"},           {"xor", "A xor B"},      {"nand", "nand(A, B)"},
    {"nor", "nor(A, B)"},   {"xnor", "xnor(A, B)"},   {"not", "not A"},           {"add", "A + B"},        {"sub", "A - B"},
    {"mul", "A * B"},       {"div", "A / B"},         {"mod", "A % B"},           {"pow", "pow(A, B)"},    {"avg", "avg(A, B)"},
    {"absdiff", "absdiff(A, B)"},                     {"min", "min(A, B)"},       {"max", "max(A, B)"},    {"clip", "clip(A, B)"},
    {"wrap", "wrap(A, B)"}, {"fold", "fold(A, B)"},   {"softclip", "softclip(A)"}, {"atan2", "atan2(A, B)"}, {"hypot", "hypot(A, B)"},
};

// One frame of an old op: Out against the reference (`ref`; `gate`: the equation gives a gate).
void checkFrame(std::string_view key, bool gate, double a, double b, double out, double ref, Check& c) {
  ++c.frames;
  if (!std::isfinite(out)) {
    ++c.nonFinite;
    return;
  }
  const double m = std::fabs(b);
  bool ok = true;
  double err = 0.0;
  if (gate) {
    ok = out == ref;
  } else if ((key == "wrap" || key == "fold") && m > 0.0 && std::fabs(a) / m > 1024.0) {
    ok = std::fabs(out) <= m * (1.0 + 1e-6);  // the quotient is past float resolution: any point of the range
  } else if (key == "mod" && b != 0.0 && std::fabs(a) / m > 1024.0) {
    ok = out >= std::min(b, 0.0) * (1.0 + 1e-6) && out <= std::max(b, 0.0) * (1.0 + 1e-6);
  } else {
    double scale = std::max({std::fabs(ref), 1e-28});
    if (key == "add" || key == "sub" || key == "avg" || key == "absdiff" || key == "hypot") scale = std::max({scale, std::fabs(a), std::fabs(b)});
    if (key == "wrap" || key == "fold" || key == "mod") scale = std::max(scale, m);  // the quotient's rounding × |B|
    // (+ 1e-20: products of ±1e-30 underflow to 0 under the audio thread's flush-to-zero)
    const double tolAbs = 1e-20 + (key == "atan2" ? 4e-6 : key == "wrap" || key == "fold" || key == "mod" ? 2e-3 * scale : 2e-6 * scale);
    err = std::fabs(out - ref);
    ok = err <= tolAbs;
  }
  if (!ok) {
    if (c.bad++ == 0) {
      char s[160];
      std::snprintf(s, sizeof s, "A %.9g B %.9g out %.9g ref %.9g", a, b, out, ref);
      c.first = s;
    }
    c.worst = std::max(c.worst, err);
  }
}

// A set of Math modules, one per equation, A and B stepping through `values` (A every sample, B every 16), C and D typed;
// each played on the interpreter and the JIT and read back through its own trace tap (A, B when it has one, and Out —
// the channel after its last letter's — of the same samples). `check(equation index, a, b, out, ref, Check&)` judges a frame.
struct Sweep {
  Doc d;
  struct Mod {
    std::string text;
    MathExpr expr;
    DeviceId group;
  };
  std::vector<Mod> mods;
  double c = 0.375, dv = -1.25, tol = 0.0;

  std::pair<DeviceId, std::string> srcA, srcB;
  void sources(const std::vector<double>& values) {
    REQUIRE(values.size() == 16);
    srcA = d.stepper(kRate / 16.0, values);   // a new A every sample
    srcB = d.stepper(kRate / 256.0, values);  // a new B every 16 samples
  }
  // Math module `g` joins the set as it is: its stored equation is what it has to play (MX.9: the text its circuit
  // prints). A and B from the sources, C and D typed.
  void add(DeviceId g) {
    const MathInfo mi = d.info(g);
    std::optional<MathExpr> e = parseMathExpr(mi.equation);
    REQUIRE(e.has_value());
    REQUIRE(e->uses(0));  // (the tap's first signal is A)
    d.wire(srcA.first, srcA.second, g, std::string(kMainPort));  // A: the group's In
    if (e->uses(1)) d.wire(srcB.first, srcB.second, mi.roles.sides[1].in, std::string(kMainPort));
    if (e->uses(2)) d.type(mi.roles.sides[2].value, c);
    if (e->uses(3)) d.type(mi.roles.sides[3].value, dv);
    REQUIRE(d.info(g).equation == mi.equation);  // (cables into a module's own letters change no text)
    d.probe(g);
    mods.push_back({mi.equation, std::move(*e), g});
  }
  void build(const std::vector<std::string>& equations, const std::vector<double>& values) {
    sources(values);
    for (const std::string& text : equations) {
      CAPTURE(text);
      const DeviceId g = d.math(text);
      std::optional<MathExpr> e = parseMathExpr(text);
      REQUIRE(e.has_value());
      REQUIRE(d.info(g).equation == mathExprText(*e));
      add(g);
    }
    finish();
  }
  void finish() {
    tol = valueBlockUnits(d.dev(d.info(mods.front().group).roles.tolerance));
    CHECK(tol == doctest::Approx(kMathDefaultTolerance).epsilon(1e-6));
    // (MX.5: the A / B values are normals, replaced by the cables into the inputs: Inactive.)
    for (const WireState& s : wireStates(d.doc(), library())) {
      const Wire* w = findWire(d.doc(), s.id);
      REQUIRE(w != nullptr);
      CHECK(s.status == (normalOverridden(d.doc(), *w) ? WireStatus::Inactive : WireStatus::Lowered));
    }
  }

  template <class F>
  void play(F&& check) {
    // C and D as the engine has them (a param is a float).
    const double cf = static_cast<float>(c), df = static_cast<float>(dv);
    for (const bool jit : {false, true}) {
      CAPTURE(jit);
      auto link = makeLink(d.store.current(), jit);
      std::vector<std::shared_ptr<TapRing>> rings;
      for (const Mod& m : mods) {
        const PanelElement& e = traceElement(d.dev(m.group));
        rings.push_back(link->metaSignalTap(e.binding(0)->device, traceTapPath(e), 0));
        REQUIRE_MESSAGE(rings.back() != nullptr, m.text);
        rings.back()->addReader();
      }
      int64_t t = 0;
      process(*link, 48, t);  // the last 512 frames (every (A, B) pair twice), past the typed values' start ramp
      CHECK(link->lastError().empty());
      for (size_t i = 0; i < mods.size(); ++i) {
        const Mod& m = mods[i];
        CAPTURE(m.text);
        TapRing& ring = *rings[i];
        const uint64_t written = ring.written();
        constexpr uint32_t n = 512;
        REQUIRE(written >= n);
        const uint64_t from = written - n;
        const bool hasB = m.expr.uses(1);
        std::vector<float> a(n), b(n, 0.0f), out(n);
        REQUIRE(ring.read(1, from, n, a.data()) == n);
        if (hasB) REQUIRE(ring.read(2, from, n, b.data()) == n);
        // MX.7: the face's one tap carries every letter in order, then Out (panel.h "Trace taps"). MX.9: every letter
        // the module HAS a side for — an equation its circuit prints may no longer read one of them.
        const MathInfo sides = d.info(m.group);
        uint32_t letters = 0;
        for (uint32_t l = 0; l < kMathLetters; ++l) letters += sides.roles.sides[l].valid() ? 1 : 0;
        REQUIRE(sides.roles.sides[0].valid());
        REQUIRE((!hasB || sides.roles.sides[1].valid()));
        REQUIRE(ring.channels() >= 2 + letters);
        REQUIRE(ring.read(1 + letters, from, n, out.data()) == n);
        Check k;
        std::map<std::pair<float, float>, int> pairs;
        std::array<double, kMathLetters> v{};
        v[2] = cf, v[3] = df;
        for (uint32_t f = 0; f < n; ++f) {
          v[0] = a[f], v[1] = b[f];
          check(i, static_cast<double>(a[f]), static_cast<double>(b[f]), static_cast<double>(out[f]), mathExprReference(m.expr, v, tol), k);
          ++pairs[{a[f], b[f]}];
        }
        CHECK_MESSAGE(k.bad == 0, k.bad << " frames off (worst " << k.worst << "), first: " << k.first);
        CHECK(k.nonFinite == 0);
        CHECK(pairs.size() >= (hasB ? 15u * 15u : 15u));  // (−0 and 0 compare equal as floats)
        ring.removeReader();
      }
    }
  }
};

}  // namespace

TEST_CASE("MX.6 Math: every old two-input op as its equation against the reference over the edge sweep, interpreter and "
          "JIT, read through its trace tap; nothing non-finite out; RT-safe") {
  std::vector<std::string> equations;
  for (const OldOp& o : kOldOps) {
    equations.emplace_back(o.equation);
    // (each is one pick away on the face: a template)
    const auto ts = mathTemplates();
    CHECK(std::any_of(ts.begin(), ts.end(), [&](const MathTemplate& t) { return t.equation == o.equation; }));
  }
  // + MX.7's Functions (12) and Patching (duck, crossfade, ring mod), MX.8's Trig (6) and Exp & Log (4)
  CHECK(mathTemplates().size() == std::size(kOldOps) + 12 + 3 + 6 + 4);
  Sweep s;
  s.build(equations, kEdges);
  s.play([&](size_t i, double a, double b, double out, double ref, Check& c) { checkFrame(kOldOps[i].key, s.mods[i].expr.gate, a, b, out, ref, c); });
}

TEST_CASE("MX.6 Math: equations — every function, powers, guards, gates in arithmetic, three and four inputs — against "
          "the reference, interpreter and JIT; nothing non-finite out; RT-safe") {
  const std::vector<std::string> equations = {
      "A * (1 - B)", "A / 2", "A", "-A", "A * B + C", "A - 2B", "2A + 1", "(A + B) * (A + B)", "A * B + A * B", "A * (B > 0.5)", "(A > B) + (A < B)",
      "(A > B) * 2 - 1", "A / (1 + abs(B))", "1 / A", "A % 2", "A % -1.5",
      "A ^ 2", "A ^ 3", "A ^ 4", "A ^ 7", "A ^ 8", "A ^ 0", "A ^ -1", "A ^ -2", "A ^ 0.5", "A ^ B", "2 ^ A", "(A * A + 1) ^ B", "A ^ 9", "A ^ 10",
      "sin(A)", "cos(A)", "tan(A)", "tanh(A)", "exp(A)", "exp(100A)", "log(A)", "log(A * A + 1)", "sqrt(A)", "sqrt(A * A + B * B)", "abs(A)", "sign(A)",
      "floor(A)", "ceil(A)", "round(A)", "frac(A)", "softclip(A * B)", "db(A)", "db(1000A)", "todb(A)", "todb(A - B)", "sin(2 * 3.141592653589793 * A) * cos(B)",
      "min(A, B, C)", "max(A, B, C, D)", "clip(A, -1, 1)", "clip(A, B, C)", "clip(A, 2)", "wrap(A, 1)", "fold(A, 0.5)", "wrap(A, 0)", "fold(2A, B)",
      "lerp(A, B, C)", "lerp(A, B, 0.25)", "if(A > B, A, -B)", "if(A, B, C)", "if(A == B, 1, -1)", "if(A and B, C, D)", "avg(A, 1)", "hypot(A, 1)", "atan2(A, 1)",
      "not (A < B)", "not A and not B", "A and B and C", "A or B or D", "(A > 0) and (B > 0)", "(A < B) xor (A > 0)", "A != B or C > 0", "(A > B) == (C > D)",
      "A * (1 - B) + B * C",
      // MX.8
      "sinh(A)", "cosh(A)", "sinh(4A)", "cosh(5A)", "sinh(100A)", "cosh(100A)", "asin(A)", "acos(A)", "asin(A / 4)", "acos(0.999A)", "atan(A)", "atan(A * B)", "ln(A)", "log2(A)",
      "log10(A)", "exp2(A)", "exp2(100A)", "trunc(A)", "trunc(2.5A)", "cbrt(A)", "cbrt(A - B)", "2.718281828459045 ^ A", "A * 2.718281828459045", "sin(6.283185307179586 * A)", "1.618 * A + 2.718",
      // MX.9: circuits of several modules — shared ones, what the optimiser rewrites between two operations (a negation
      // into the next add / mul, a gate tested by the next operation, guards a known bound removes), nesting
      "A * (1 - B) + sin(C)", "(A + B) * (A + B) + (A + B)", "softclip(softclip(A) + B)", "sqrt(abs(A)) + log(A * A + 1)", "sqrt(A * A + B * B) / (1 + abs(B))",
      "A + -B", "-A + B", "A - -B", "-A * -B", "-(A - B)", "abs(A * A) + abs(A > B)", "if(A > B and C > D, A, B)", "not (A > B) or (A == B)", "(A > 0) and (B > 0)",
      "A and B and C", "A or B or C", "not not A", "if(not (A < B), A, -B)", "max(A, B, C) - min(A, B, C)", "(A * A + 1) ^ B", "2 * A * 3 + (A + 1) * 2 + (A - 2B)",
      "sin(cos(tanh(A * B + C) - D) * 2) + A % 2", "if(A == B, C, D) + (A != B)",
  };
  Sweep s;
  s.build(equations, kValues);
  s.play([&](size_t i, double a, double b, double out, double ref, Check& c) {
    ++c.frames;
    if (!std::isfinite(out)) {
      ++c.nonFinite;
      return;
    }
    // Gates exactly; the rest within float rounding of the values the equation passes through (a few 1e-7 each).
    const double err = std::fabs(out - ref);
    const bool ok = s.mods[i].expr.gate ? out == ref : err <= 1e-5 * std::max({1.0, std::fabs(ref), std::fabs(a), std::fabs(b)});
    if (!ok) {
      if (c.bad++ == 0) {
        char t[160];
        std::snprintf(t, sizeof t, "A %.9g B %.9g out %.9g ref %.9g", a, b, out, ref);
        c.first = t;
      }
      c.worst = std::max(c.worst, err);
    }
  });
}

TEST_CASE("MX.9 Math: a circuit edited by hand plays the equation it prints — a child retyped (into a nest), a cable "
          "replaced by a typed value, two cables summed into one input, a module added and cabled in — against the "
          "reference, interpreter and JIT") {
  Sweep s;
  Doc& d = s.d;
  s.sources(kValues);
  IdSource& ids = d.store.ids();
  auto child = [&](DeviceId g, std::string_view equation) {
    for (const DeviceId x : d.info(g).roles.op)
      if (const std::optional<MathInfo> m = mathInfo(d.doc(), x); m && m->equation == equation) return x;
    FAIL("no child " << std::string(equation));
    return DeviceId{};
  };
  auto cableInto = [&](DeviceId to) {
    for (const Wire& w : wiresOf(d.doc()))
      if (w.to == to && w.param == kMainPort && !w.normal) return w.id;
    FAIL("no cable");
    return WireId{};
  };
  // 1: as typed (the control).
  const DeviceId plain = d.math("A * (1 - B) + sin(C)");
  // 2: a child retyped, another retyped into a nest of its own.
  const DeviceId retyped = d.math("A * (1 - B) + sin(C)");
  d.edit(ops::setMathEquation(d.doc(), ids, child(retyped, "sin(A)"), "tanh(2A)"));
  d.edit(ops::setMathEquation(d.doc(), ids, child(retyped, "1 - A"), "1 - abs(A) * A"));
  CHECK(d.info(retyped).equation == "A * (1 - abs(B) * B) + tanh(2 * C)");
  // 3: B's cable into `1 - A` taken away and its value typed; C cabled into the product's B beside what is there.
  const DeviceId rewired = d.math("A * (1 - B) + sin(C)");
  {
    const DeviceId one = child(rewired, "1 - A"), prod = child(rewired, "A * B");
    const WireId gone[] = {cableInto(one)};
    d.edit(ops::deleteWires(d.doc(), gone));
    d.type(d.info(one).roles.sides[0].value, 0.25);
    d.wire(d.info(rewired).roles.sides[2].in, std::string(kMainPort), d.info(prod).roles.sides[1].in, std::string(kMainPort));
    CHECK(d.info(rewired).equation == "A * (1 - 0.25 + C) + sin(C)");
  }
  // 4: a fresh module (MX.24: `A`; typed `A * B` here) added inside, fed A, summed into Out beside the result; its B typed.
  const DeviceId grown = d.math("A * (1 - B) + sin(C)");
  {
    const DeviceId extra = d.module("math");
    d.edit(ops::setMathEquation(d.doc(), ids, extra, "A * B"));
    d.edit(ops::setDeviceGroup(d.doc(), ids, &library(), extra, grown));
    d.wire(d.info(grown).roles.sides[0].in, std::string(kMainPort), extra, std::string(kMainPort));
    d.type(d.info(extra).roles.sides[1].value, -0.5);
    d.wire(extra, std::string(kMainPort), grown, std::string(kGroupOutPort));
    CHECK(d.info(grown).equation == "A * (1 - B) + sin(C) + A * -0.5");
  }
  for (const DeviceId g : {plain, retyped, rewired, grown}) {
    CHECK(mathCircuitEquation(d.doc(), g) == std::optional<std::string>(d.info(g).equation));
    s.add(g);
  }
  s.finish();
  s.play([&](size_t i, double a, double b, double out, double ref, Check& c) {
    ++c.frames;
    if (!std::isfinite(out)) {
      ++c.nonFinite;
      return;
    }
    const double err = std::fabs(out - ref);
    if (err > 1e-5 * std::max({1.0, std::fabs(ref), std::fabs(a), std::fabs(b)})) {
      if (c.bad++ == 0) {
        char t[200];
        std::snprintf(t, sizeof t, "%s: A %.9g B %.9g out %.9g ref %.9g", s.mods[i].text.c_str(), a, b, out, ref);
        c.first = t;
      }
      c.worst = std::max(c.worst, err);
    }
  });
}

// MX.10: equations with delays played from the first sample, read back through each module's trace tap (its letters and
// Out, every frame since the start), against MathExprSimulator fed the same recorded inputs: a one-pole and a biquad
// typed as difference equations, each over an impulse train and a sine sweep, on the interpreter and the JIT. Both
// links start fresh, so this is also the state's start (0, as every stateful atom's at an image's start). The decaying
// tails between the impulses pass through the subnormal range in double; on the audio thread (DenormalGuard: FTZ / DAZ,
// what the engine's threads and workers run under) no frame of Out is subnormal.
TEST_CASE("MX.10 Math: a one-pole and a biquad typed with delays and y play the stateful reference from the first "
          "sample — an impulse train and a stepped sine sweep, interpreter and JIT; no subnormal out; RT-safe") {
  const char* onePole = "A * B + y[-1] * (1 - B)";
  const char* biquad = "0.2 * A + 0.3 * A[-1] + 0.2 * A[-2] + 0.5 * y[-1] - 0.25 * y[-2]";
  for (const char* text : {onePole, biquad})
    for (const bool sweeping : {false, true}) {
      CAPTURE(std::string(text));
      CAPTURE(sweeping);
      // One module per project (a fresh link: the state starts at 0 with the image).
      Doc d;
      std::pair<DeviceId, std::string> src;
      if (!sweeping) {  // a one-sample 1 every 64 samples
        std::vector<double> pulse(64, 0.0);
        pulse[0] = 1.0;
        src = d.stepper(kRate / 64.0, pulse);
      } else {  // a sine stepping up through 16 frequencies, 50 Hz … 12 kHz, 256 samples each
        std::vector<double> hz(16);
        for (size_t i = 0; i < hz.size(); ++i) hz[i] = 50.0 * std::pow(240.0, static_cast<double>(i) / 15.0);
        const std::pair<DeviceId, std::string> f = d.stepper(kRate / 4096.0, hz);
        const DeviceId sine = d.atom("sine_hz");
        d.wire(f.first, f.second, sine, "hz");
        src = {sine, "out"};
      }
      const DeviceId g = d.math(text);
      d.wire(src.first, src.second, g, std::string(kMainPort));
      if (std::string_view(text) == onePole) d.type(d.info(g).roles.sides[1].value, sweeping ? 0.3 : 0.5);  // B
      REQUIRE(d.info(g).equation == mathExprText(*parseMathExpr(text)));
      const MathInfo mi = d.info(g);
      uint32_t letters = 0;
      for (uint32_t l = 0; l < kMathLetters; ++l) letters += mi.roles.sides[l].valid() ? 1 : 0;
      constexpr uint32_t kBlocks = 64;  // 4096 frames (the tap ring holds them all: compared from the first)
      const uint32_t n = kBlocks * kBlock;
      for (const bool jit : {false, true}) {
        CAPTURE(jit);
        auto link = makeLink(d.store.current(), jit);
        const PanelElement& e = traceElement(d.dev(g));
        const std::shared_ptr<TapRing> ring = link->metaSignalTap(e.binding(0)->device, traceTapPath(e), 0);
        REQUIRE(ring != nullptr);
        ring->addReader();
        int64_t t = 0;
        process(*link, kBlocks, t);
        CHECK(link->lastError().empty());
        REQUIRE(ring->written() == n);  // (every frame since the first)
        REQUIRE(ring->oldestReadable() == 0);
        std::vector<float> a(n), b(n, 0.0f), out(n);
        REQUIRE(ring->read(1, 0, n, a.data()) == n);
        if (letters > 1) REQUIRE(ring->read(2, 0, n, b.data()) == n);
        REQUIRE(ring->read(1 + letters, 0, n, out.data()) == n);
        ring->removeReader();
        MathExprSimulator sim(*parseMathExpr(text));
        std::array<double, kMathLetters> v{};
        double worst = 0.0, peak = 0.0, input = 0.0;
        uint32_t bad = 0, subnormal = 0, nonFinite = 0, ones = 0, firstBad = n;
        for (uint32_t f = 0; f < n; ++f) {
          v[0] = a[f], v[1] = b[f];
          const double want = sim.step(v, kMathDefaultTolerance);
          peak = std::max(peak, std::fabs(want));
          input = std::max(input, std::fabs(static_cast<double>(a[f])));
          ones += a[f] == 1.0f ? 1 : 0;
          if (!std::isfinite(out[f])) ++nonFinite;
          if (std::fpclassify(out[f]) == FP_SUBNORMAL) ++subnormal;
          const double err = std::fabs(static_cast<double>(out[f]) - want);
          worst = std::max(worst, err);
          if (err > 1e-5 * std::max(1.0, std::fabs(want))) {
            if (bad++ == 0) firstBad = f;
          }
        }
        CHECK_MESSAGE(bad == 0, bad << " frames off from frame " << firstBad << ", worst " << worst);
        CHECK(nonFinite == 0);
        CHECK(subnormal == 0);
        CHECK(input > 0.5);
        CHECK(peak > 0.05);
        if (!sweeping) CHECK(ones >= n / 64 - 2);  // (one 1 per 64 frames once the stepper's hz has ramped in)
      }
    }
}

// MX.15: a long delay is one delay_whole of n samples (its ring sized at link from the constant time, no automatic z1 on
// the loop): the comb A + 0.5 · y[−n] fed one impulse gives exactly 1 at 0, 0.5 at n, 0.25 at 2n … and 0 everywhere
// else, read back through the module's trace tap from the first frame — interpreter and JIT, every block under RtScope
// (process()), on the test builds' chaos pool.
TEST_CASE("MX.15 Math: a comb A + 0.5 * y[-n] (n = 100, 1000) plays its exact impulse response — interpreter and JIT; "
          "RT-safe") {
  for (const uint32_t n : {100u, 1000u}) {
    CAPTURE(n);
    Doc d;
    const DeviceId pulse = d.atom("pulse");
    d.wire(d.constant(4096.0 / kRate), std::string(kValueOutput), pulse, "period");  // (one pulse in the 4096 frames read)
    const std::string text = "A + 0.5 * y[-" + std::to_string(n) + "]";
    const DeviceId g = d.math(text);
    d.wire(pulse, "out", g, std::string(kMainPort));
    REQUIRE(d.info(g).equation == text);
    constexpr uint32_t kBlocks = 64;
    const uint32_t frames = kBlocks * kBlock;
    for (const bool jit : {false, true}) {
      CAPTURE(jit);
      auto link = makeLink(d.store.current(), jit);
      const PanelElement& e = traceElement(d.dev(g));
      const std::shared_ptr<TapRing> ring = link->metaSignalTap(e.binding(0)->device, traceTapPath(e), 0);
      REQUIRE(ring != nullptr);
      ring->addReader();
      int64_t t = 0;
      process(*link, kBlocks, t);
      CHECK(link->lastError().empty());
      REQUIRE(ring->written() == frames);
      std::vector<float> a(frames), out(frames);
      REQUIRE(ring->read(1, 0, frames, a.data()) == frames);
      REQUIRE(ring->read(2, 0, frames, out.data()) == frames);
      ring->removeReader();
      CHECK(a[0] == 1.0f);  // (the pulse at the first frame)
      uint32_t bad = 0, firstBad = frames;
      for (uint32_t f = 0; f < frames; ++f) {
        const float want = f % n == 0 ? std::ldexp(1.0f, -static_cast<int>(f / n)) : 0.0f;
        if (out[f] != want && bad++ == 0) firstBad = f;
      }
      CHECK_MESSAGE(bad == 0, bad << " frames off, the first " << firstBad << ": " << out[std::min(firstBad, frames - 1)]);
    }
  }
}

TEST_CASE("MX.2 Math: the oversample setting puts the module into one region at its factor (2x, 4x)") {
  Doc d;
  const auto srcA = d.stepper(kRate / 64.0, {0.25, -0.5, 1.0, 0.75});
  const DeviceId g = d.math("A + B");
  d.wire(srcA.first, srcA.second, g, std::string(kMainPort));
  d.toMixer(g, std::string(kMainPort));
  for (const uint32_t e : {1u, 2u}) {
    d.edit(ops::setDeviceSetting(d.doc(), g, std::string(kGroupOversample), static_cast<double>(e)));
    CHECK(d.store.lastChanges().structural());
    CHECK(groupOversampleFactor(d.dev(g)) == (1u << e));
    LowerOptions lo;
    lo.library = &library().library();
    lo.devices = &library();
    lo.slotOf = [](TrackId) { return 0u; };
    lo.clipSlotOf = [](TrackId) { return 0u; };
    auto low = lower(d.doc(), lo);
    REQUIRE_MESSAGE(low.ok(), (low.ok() ? std::string() : low.error().message));
    engine::ProjectCompileOptions co;
    co.sampleRate = kRate;
    co.maxBlockFrames = kBlock;
    engine::ProjectCompiler compiler(co);
    auto build = compiler.build(low->graph);
    REQUIRE_MESSAGE(build.ok(), (build.ok() ? std::string() : build.error().message));
    std::vector<uint32_t> factors;
    for (uint32_t u = 0; u < compiler.numUnits(); ++u)
      for (const graph::OversampleInfo& o : compiler.unit(u).typed->oversample) factors.push_back(o.factor);
    CHECK(factors == std::vector<uint32_t>{1u << e});
  }
}

TEST_CASE("MX.2 Math (perf): an off-screen Math module costs its arithmetic plus what an off-screen Oscilloscope "
          "costs" * doctest::test_suite("perf")) {
  constexpr uint32_t kN = 64;
  constexpr uint32_t kBlocks = 3000;
  // Projects with the same two audio-rate sources and kN instances, each output into the mixer. Every instance has its
  // own params (no two compute the same thing, so nothing is merged):
  //   0  Math modules, A + B (A + its value, B + its value, the sum; its trace tap unwatched)
  //   1  the same arithmetic as bare blocks: add(srcA, vA), add(srcB, vB), their sum
  //   2  1 plus an off-screen Oscilloscope module on the sum
  //   3  a bare op: add(srcA, v) alone
  auto build = [&](int variant) {
    auto d = std::make_unique<Doc>();
    const auto a = d->stepper(220.0, {0.1, -0.4, 0.8, 0.3});
    const auto b = d->stepper(330.0, {0.2, 0.5, -0.7});
    auto param = [&](uint32_t i) {  // a value block: a runtime param (its knob), distinct per instance
      const DeviceId v = d->block(std::string(kValueDevice));
      d->cmd(SetDeviceParam{v, std::string(kValueParam), 0.001 * (i + 1)});
      return v;
    };
    for (uint32_t i = 0; i < kN; ++i) {
      if (variant == 0) {
        const DeviceId g = d->math("A + B");
        const MathInfo mi = d->info(g);
        d->cmd(SetDeviceParam{mi.roles.sides[0].value, std::string(kValueParam), 0.5 + 0.001 * (i + 1)});
        d->wire(a.first, a.second, g, std::string(kMainPort));
        d->wire(b.first, b.second, mi.roles.sides[1].in, std::string(kMainPort));
        d->toMixer(g, std::string(kMainPort));
      } else if (variant == 3) {
        const DeviceId x = d->atom("add");
        d->wire(a.first, a.second, x, "a");
        d->wire(param(i), std::string(kValueOutput), x, "b");
        d->toMixer(x, "out");
      } else {
        const DeviceId sa = d->atom("add"), sb = d->atom("add"), x = d->atom("add");
        d->wire(a.first, a.second, sa, "a");
        d->wire(param(i), std::string(kValueOutput), sa, "b");
        d->wire(b.first, b.second, sb, "a");
        d->wire(param(i), std::string(kValueOutput), sb, "b");
        d->wire(sa, "out", x, "a");
        d->wire(sb, "out", x, "b");
        if (variant == 1) {
          d->toMixer(x, "out");
        } else {
          const DeviceId s = d->module("oscilloscope");
          d->wire(x, "out", s, std::string(kMainPort));
          d->toMixer(s, std::string(kMainPort));
        }
      }
    }
    return d;
  };
  const char* names[4] = {"Math module (A + B, off-screen)", "its arithmetic as bare blocks",
                          "bare blocks + Oscilloscope module (off-screen)", "one bare add"};
  double ns[4] = {};
  for (int v = 0; v < 4; ++v) {
    auto d = build(v);
    auto link = makeLink(d->store.current(), true);
    int64_t t = 0;
    process(*link, 200, t);
    double best = 1e30;
    for (int rep = 0; rep < 5; ++rep) {
      const auto t0 = std::chrono::steady_clock::now();
      process(*link, kBlocks, t);
      best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    }
    ns[v] = best * 1e9 / (static_cast<double>(kBlocks) * kBlock * kN);
    MESSAGE(std::string(names[v]) << ": " << ns[v] << " ns per instance per frame (" << kN << " instances, JIT)");
  }
  MESSAGE("Math over its bare arithmetic: " << ns[0] - ns[1] << " ns/frame; over arithmetic + Oscilloscope: " << ns[0] - ns[2]
                                            << " ns/frame; over one bare add: " << ns[0] - ns[3] << " ns/frame");
  CHECK(ns[0] <= ns[2] * 1.15 + 0.02);  // the module's trace tap costs no more than an off-screen Oscilloscope
}

// BR.Y (bug 2026-12-08_20-35-18: "when I audio rate modulate the cutoff of the bandpass filter it explodes (only when it
// goes really high) — mathematically correct behaviour or a bug?"). The user's circuit, module for module:
//   W = 6.283185307179586 * A / 48000        alpha = sin(W) / (2 * Q)        B = -2 * cos(W) / (1 + alpha)      A = (1 - alpha) / (1 + alpha)
//   allpass = A * X + B * X[-1] + X[-2] - B * y[-1] - A * y[-2]   band-pass = X - allpass
// The allpass's poles are inside the unit circle only while |A| < 1, i.e. alpha > 0, i.e. sin(W) > 0: a cutoff between 0
// and Nyquist (24 kHz). Past Nyquist (or under 0 Hz) sin(W) < 0, alpha < 0, |A| > 1: the poles leave the circle and the
// recursion grows without bound — in the reference (MathExprSimulator, double) exactly as in the engine. So: every
// module is checked against its equation's reference from its own tapped inputs, with the cutoff stepped at audio rate
//   - within 200 Hz … 18 kHz, a new cutoff every 64 samples: bounded, engine = reference;
//   - within the same range but a new cutoff EVERY sample (jumps across the whole band at Q 2): the reference explodes
//     too, with |A| < 1 on every frame — a direct form's two state values were made under the old coefficients, and a
//     string of large jumps can pump them faster than the stable poles let them decay (stable at each instant is not
//     stable while changing);
//   - half the steps past Nyquist: the coefficient reaching the filter exceeds 1 on exactly those frames, the REFERENCE
//     explodes, and the engine follows it (the maths, not a bug);
//   - the same wild cutoff with W typed as 6.283185307179586 * min(max(A, 20), 20000) / 48000 (the remedy): bounded again.
TEST_CASE("BR.Y Math (bug 2026-12-08_20-35-18): the hand-built RBJ band-pass with its cutoff stepped at audio rate — each "
          "module plays its equation's reference (interpreter and JIT); in range and stepped every 64 samples bounded; "
          "past Nyquist the reference itself explodes (|A| > 1 exactly while the cutoff is past it), and so it does in "
          "range when the cutoff jumps across the band every sample; the cutoff clamped in the equation: bounded") {
  const char* wPlain = "6.283185307179586 * A / 48000";
  const char* wClamped = "6.283185307179586 * min(max(A, 20), 20000) / 48000";
  const char* alphaEq = "sin(W) / (2 * Q)";
  const char* bEq = "-2 * cos(W) / (1 + A)";
  const char* aEq = "(1 - A) / (1 + A)";
  const char* filterEq = "A * X + B * X[-1] + X[-2] - B * y[-1] - A * y[-2]";
  const char* outEq = "A - B";
  const std::vector<double> inRange = {200.0, 9000.0, 1200.0, 18000.0, 450.0, 6000.0, 15000.0, 300.0,
                                       12000.0, 800.0, 17000.0, 2500.0, 10000.0, 250.0, 14000.0, 4000.0};
  const std::vector<double> wild = {200.0, 30000.0, 1200.0, 26000.0, 450.0, 41000.0, 15000.0, 25000.0,
                                    12000.0, 33000.0, 17000.0, 28000.0, 10000.0, 45000.0, 14000.0, 36000.0};
  struct Case {
    const char* name;
    const char* w;
    const std::vector<double>* cutoff;
    double stepHz;  // a new cutoff this often
    bool explodes;
  };
  const Case cases[] = {
      {"in range, a new cutoff every 64 samples", wPlain, &inRange, kRate / 64.0, false},
      {"in range, a new cutoff every sample", wPlain, &inRange, kRate, true},
      {"past Nyquist every other step", wPlain, &wild, kRate / 64.0, true},
      {"past Nyquist every other step, clamped in the W equation", wClamped, &wild, kRate / 64.0, false},
  };
  constexpr uint32_t kBlocks = 64;
  const uint32_t n = kBlocks * kBlock;
  for (const Case& c : cases) {
    CAPTURE(std::string(c.name));
    Doc d;
    const std::pair<DeviceId, std::string> cutoff = d.stepper(c.stepHz / 16.0, *c.cutoff);
    const DeviceId sine = d.atom("sine_hz");
    d.wire(d.constant(440.0), std::string(kValueOutput), sine, "hz");
    auto side = [&](DeviceId g, char letter) { return d.info(g).roles.sides[static_cast<size_t>(letter - 'A')]; };
    const DeviceId gW = d.math(c.w);
    d.wire(cutoff.first, cutoff.second, gW, std::string(kMainPort));
    const DeviceId gAlpha = d.math(alphaEq);
    d.wire(gW, std::string(kMainPort), side(gAlpha, 'W').in, std::string(kMainPort));
    d.type(side(gAlpha, 'Q').value, 2.0);
    const DeviceId gB = d.math(bEq);
    d.wire(gAlpha, std::string(kMainPort), gB, std::string(kMainPort));
    d.wire(gW, std::string(kMainPort), side(gB, 'W').in, std::string(kMainPort));
    const DeviceId gA = d.math(aEq);
    d.wire(gAlpha, std::string(kMainPort), gA, std::string(kMainPort));
    const DeviceId gF = d.math(filterEq);
    // BR17.F: A first in gF (it keeps the X it started with first otherwise): the cable into its main input is A's.
    d.order(gF, "ABX");
    for (const DeviceId m : {gB, gA}) CHECK(mathChainLetter(d.info(m).roles) == 0u);  // (X went: A, W in letter order)
    d.wire(gA, std::string(kMainPort), gF, std::string(kMainPort));
    d.wire(gB, std::string(kMainPort), side(gF, 'B').in, std::string(kMainPort));
    d.wire(sine, "out", side(gF, 'X').in, std::string(kMainPort));
    const DeviceId gOut = d.math(outEq);
    d.wire(sine, "out", gOut, std::string(kMainPort));
    d.wire(gF, std::string(kMainPort), side(gOut, 'B').in, std::string(kMainPort));
    struct Mod {
      DeviceId g;
      const char* text;
      std::vector<uint32_t> letters;        // the equation's, in order (the tap's slots 1 …; Out after them)
      std::shared_ptr<TapRing> ring;
      std::vector<std::vector<float>> in;   // by slot
      std::vector<float> out;
    };
    std::vector<Mod> mods;
    for (const auto& [g, text] : {std::pair{gW, c.w}, {gAlpha, alphaEq}, {gB, bEq}, {gA, aEq}, {gF, filterEq}, {gOut, outEq}}) {
      REQUIRE(d.info(g).equation == mathExprText(*parseMathExpr(text)));
      Mod m{g, text, {}, nullptr, {}, {}};
      const MathExpr e = *parseMathExpr(text);
      for (uint32_t l = 0; l < kMathLetters; ++l)
        if (e.uses(l)) m.letters.push_back(l);
      mods.push_back(std::move(m));
    }
    for (const bool jit : {false, true}) {
      CAPTURE(jit);
      auto link = makeLink(d.store.current(), jit);
      for (Mod& m : mods) {
        const PanelElement& e = traceElement(d.dev(m.g));
        m.ring = link->metaSignalTap(e.binding(0)->device, traceTapPath(e), 0);
        REQUIRE(m.ring != nullptr);
        m.ring->addReader();
      }
      int64_t t = 0;
      process(*link, kBlocks, t);
      CHECK(link->lastError().empty());
      for (Mod& m : mods) {
        REQUIRE(m.ring->written() == n);
        m.in.assign(m.letters.size(), std::vector<float>(n));
        m.out.assign(n, 0.0f);
        for (size_t s = 0; s < m.letters.size(); ++s) REQUIRE(m.ring->read(static_cast<uint32_t>(1 + s), 0, n, m.in[s].data()) == n);
        REQUIRE(m.ring->read(static_cast<uint32_t>(1 + m.letters.size()), 0, n, m.out.data()) == n);
        m.ring->removeReader();
      }
      // Every module against its equation's reference, from its own tapped inputs (compared while the reference is
      // under 1e6: past that a float has no digits left for the comparison's tolerance to mean anything).
      double filterPeak = 0.0, outPeak = 0.0;
      uint32_t blewAt = n;
      for (const Mod& m : mods) {
        CAPTURE(std::string(m.text));
        MathExprSimulator sim(*parseMathExpr(m.text));
        std::array<double, kMathLetters> v{};
        uint32_t bad = 0, firstBad = n;
        double worst = 0.0;
        for (uint32_t f = 0; f < n; ++f) {
          for (size_t s = 0; s < m.letters.size(); ++s) v[m.letters[s]] = m.in[s][f];
          const double want = sim.step(v, kMathDefaultTolerance);
          if (m.g == gF) {
            if (std::isfinite(want)) filterPeak = std::max(filterPeak, std::fabs(want));
            if (blewAt == n && !(std::fabs(want) < 1e6)) blewAt = f;
          }
          if (m.g == gOut && std::isfinite(want)) outPeak = std::max(outPeak, std::fabs(want));
          if (!(std::fabs(want) < 1e6)) break;
          const double err = std::fabs(static_cast<double>(m.out[f]) - want);
          worst = std::max(worst, err / std::max(1.0, std::fabs(want)));
          if (err > 2e-3 * std::max(1.0, std::fabs(want)) && bad++ == 0) firstBad = f;
        }
        CHECK_MESSAGE(bad == 0, bad << " frames off from frame " << firstBad << ", worst relative " << worst);
      }
      // The coefficient reaching the filter leaves (−1, 1) on exactly the frames whose cutoff is past Nyquist.
      const Mod& w = mods[0];
      const Mod& filt = mods[4];
      uint32_t past = 0, mismatched = 0;
      for (uint32_t f = 0; f < n; ++f) {
        const bool beyond = w.in[0][f] > 24000.0f, outside = std::fabs(filt.in[0][f]) > 1.0f;
        past += beyond ? 1 : 0;
        if (c.w == wPlain && beyond != outside) ++mismatched;
        if (c.w == wClamped) CHECK(std::fabs(filt.in[0][f]) < 1.0f);
      }
      CHECK(mismatched == 0);
      if (c.cutoff == &wild) CHECK(past > n / 3);
      else CHECK(past == 0);
      if (c.explodes) {
        REQUIRE(blewAt < n);                                // the REFERENCE passes 1e6 …
        CHECK(std::fabs(filt.out[blewAt]) > 1e5f);          // … and the engine is there with it (or already inf)
        MESSAGE(std::string(c.name) << ": the reference passes 1e6 at frame " << blewAt << " (" << blewAt / kRate * 1000.0 << " ms)");
      } else {
        CHECK(blewAt == n);
        CHECK(filterPeak < 8.0);
        CHECK(outPeak < 8.0);
        CHECK(outPeak > 0.05);
        MESSAGE(std::string(c.name) << ": peak of the allpass " << filterPeak << ", of the band-pass " << outPeak);
      }
    }
  }
}

// ---- MX.16: programs through the engine --------------------------------------------------------------------------------
namespace {
// A module's trace tap after `blocks` blocks: the signals of its letters in order, then Out.
struct Taps {
  std::vector<std::vector<float>> in;
  std::vector<float> out;
};
struct TapReader {
  std::shared_ptr<TapRing> ring;
  size_t letters = 0;
  TapReader(app::ProjectLink& link, const Device& g, size_t letterCount) : letters(letterCount) {
    const PanelElement& e = traceElement(g);
    ring = link.metaSignalTap(e.binding(0)->device, traceTapPath(e), 0);
    REQUIRE(ring != nullptr);
    ring->addReader();
  }
  Taps read(uint32_t n) {
    REQUIRE(ring->written() == n);
    Taps t;
    t.in.assign(letters, std::vector<float>(n));
    t.out.assign(n, 0.0f);
    for (size_t s = 0; s < letters; ++s) REQUIRE(ring->read(static_cast<uint32_t>(1 + s), 0, n, t.in[s].data()) == n);
    REQUIRE(ring->read(static_cast<uint32_t>(1 + letters), 0, n, t.out.data()) == n);
    ring->removeReader();
    return t;
  }
};
}  // namespace

// The acceptance case (bug 2026-12-08_20-51-34; tests/app/fixtures/mx16_bandpass: the report's project.pqd as filed).
// Its third track holds a Math module whose inside the user built by hand — W = 2 pi A / 48000, alpha = sin(W) / (2 Q),
// the two coefficients, the biquad allpass with y, X minus it — and whose face said "? — a module inside feeds back on
// itself (y)". Now it prints as a program; that program typed into a fresh module plays what the hand-built circuit
// plays, sample for sample, and both play the program's reference.
TEST_CASE("MX.16 (bug 2026-12-08_20-51-34): the hand-built band-pass of the report's project prints as a program; the "
          "program typed into a new module renders the same audio as the hand-built circuit — interpreter and JIT — and "
          "both the program's reference") {
  Doc d;
  REQUIRE(openProject((std::filesystem::path(PQ_TEST_DATA_DIR) / "app" / "fixtures" / "mx16_bandpass").string(), d.store).ok());
  d.store.setDeviceLibrary(&library());
  d.track = TrackId{7063};
  const DeviceId g{7110};
  const std::optional<std::string> printed = mathCircuitEquation(d.doc(), g);
  REQUIRE(printed.has_value());
  // As filed its text was "" ("a module inside feeds back on itself (y)"): opened now, the module shows its program.
  CHECK(d.info(g).equation == *printed);
  CHECK(d.info(g).reason.empty());
  MESSAGE("the hand-built circuit prints as:\n" << *printed);
  MathExprError err;
  const std::optional<MathScript> program = parseMathScript(*printed, &err);
  REQUIRE_MESSAGE(program.has_value(), err.message);
  CHECK(mathScriptText(*program) == *printed);
  REQUIRE(program->lines.size() == 6);
  CHECK(*printed == "W = 6.283185307179586 * A / 48000\n"
                    "m2 = sin(W) / (2 * B)\n"
                    "m3 = (1 - m2) / (1 + m2)\n"
                    "m4 = -2 * cos(W) / (1 + m2)\n"
                    "m5 = m3 * X + m4 * X[-1] + X[-2] - m4 * m5[-1] - m3 * m5[-2]\n"
                    "m5 - X");
  // Its inputs: A the cutoff (Hz), B the Q, X the signal. Their cables in the project go; test sources come: a cutoff
  // stepping through the band every 64 samples, Q 2, a 440 Hz sine.
  const MathInfo gi = d.info(g);
  for (const uint32_t l : {0u, 1u, static_cast<uint32_t>('X' - 'A')}) REQUIRE(gi.roles.sides[l].valid());
  REQUIRE(mathLetterOrder(gi.roles) == std::vector<uint32_t>{0u, 1u, 'X' - 'A'});  // BR17.F: A (the cutoff) is the first port
  {
    std::vector<WireId> gone;
    for (const Wire& w : wiresOf(d.doc())) {
      if (w.normal) continue;
      const bool intoA = w.to == g && w.param == kMainPort;
      const bool intoSide = (w.to == gi.roles.sides[1].in || w.to == gi.roles.sides['X' - 'A'].in || w.to == gi.roles.sides[0].in) &&
                            w.param == kMainPort && w.from != g;  // (a jack's cables; not the In terminal's cable into A's jack)
      if (intoA || intoSide) gone.push_back(w.id);
    }
    for (const WireId w : gone) d.cmd(RemoveWire{w});
  }
  const std::pair<DeviceId, std::string> cutoff =
      d.stepper(kRate / 1024.0, {200.0, 9000.0, 1200.0, 18000.0, 450.0, 6000.0, 15000.0, 300.0, 12000.0, 800.0, 17000.0, 2500.0, 10000.0, 250.0, 14000.0, 4000.0});
  const DeviceId sine = d.atom("sine_hz");
  d.wire(d.constant(440.0), std::string(kValueOutput), sine, "hz");
  const DeviceId q = d.constant(2.0);
  auto feed = [&](DeviceId m) {
    const MathInfo mi = d.info(m);
    d.wire(cutoff.first, cutoff.second, m, std::string(kMainPort));
    d.wire(q, std::string(kValueOutput), mi.roles.sides[1].in, std::string(kMainPort));
    d.wire(sine, "out", mi.roles.sides['X' - 'A'].in, std::string(kMainPort));
  };
  feed(g);
  CHECK(d.info(g).equation == *printed);  // (an edit at the module: its text is printed again and stored)
  // The program typed into a fresh module.
  const DeviceId typed = d.math(*printed);
  CHECK(d.info(typed).equation == *printed);
  d.order(typed, "ABX");  // BR17.F: as the hand-built module's (A, the cutoff, its first port; trace slots A, B, X)
  feed(typed);
  constexpr uint32_t kBlocks = 64;
  const uint32_t n = kBlocks * kBlock;
  for (const bool jit : {false, true}) {
    CAPTURE(jit);
    auto link = makeLink(d.store.current(), jit);
    TapReader byHand(*link, d.dev(g), 3), byText(*link, d.dev(typed), 3);
    int64_t t = 0;
    process(*link, kBlocks, t);
    CHECK(link->lastError().empty());
    const Taps a = byHand.read(n), b = byText.read(n);
    MathScriptSimulator sim(*program);
    std::array<double, kMathLetters> v{};
    uint32_t differ = 0, off = 0;
    double peak = 0.0, worst = 0.0;
    for (uint32_t f = 0; f < n; ++f) {
      v[0] = a.in[0][f], v[1] = a.in[1][f], v['X' - 'A'] = a.in[2][f];
      const double want = sim.step(v, kMathDefaultTolerance);
      peak = std::max(peak, std::fabs(want));
      worst = std::max(worst, std::fabs(static_cast<double>(a.out[f]) - want));
      if (std::fabs(static_cast<double>(a.out[f]) - want) > 2e-3 * std::max(1.0, std::fabs(want))) ++off;
      if (std::fabs(a.out[f] - b.out[f]) > 1e-5f * std::max(1.0f, std::fabs(a.out[f]))) ++differ;
      CHECK(a.in[0][f] == b.in[0][f]);  // (the same inputs)
    }
    CHECK(differ == 0);  // the typed program == the hand-built circuit
    CHECK(off == 0);     // … == the program's reference
    CHECK(peak > 0.2);
    CHECK(peak < 8.0);
    MESSAGE("band-pass peak " << peak << ", worst distance to the reference " << worst);
  }
}

// MX.16: a loop ACROSS lines (two states that feed each other: the trapezoidal state-variable filter) through the
// engine against the program's reference, under a cutoff jumping across the band every sample — which the direct form
// does not survive (bug 2026-12-08_20-35-18) — and sr at the module's Oversample setting.
TEST_CASE("MX.16 programs: the state-variable filter (lines reading each other delayed) plays its reference — interpreter "
          "and JIT — and stays bounded under every-sample cutoff jumps; sr is the rate the module runs at (Oversample)") {
  const char* svf = "g = tan(3.141592653589793 * A / sr)\n"
                    "k = 1 / Q\n"
                    "d = 1 / (1 + g * (g + k))\n"
                    "v3 = X - s2[-1]\n"
                    "v1 = d * (s1[-1] + g * v3)\n"
                    "v2 = s2[-1] + g * v1\n"
                    "s1 = 2 * v1 - s1[-1]\n"
                    "s2 = 2 * v2 - s2[-1]\n"
                    "v1";
  {
    Doc d;
    const std::pair<DeviceId, std::string> cutoff =
        d.stepper(kRate / 16.0, {200.0, 9000.0, 1200.0, 18000.0, 450.0, 6000.0, 15000.0, 300.0, 12000.0, 800.0, 17000.0, 2500.0, 10000.0, 250.0, 14000.0, 4000.0});
    const DeviceId sine = d.atom("sine_hz");
    d.wire(d.constant(440.0), std::string(kValueOutput), sine, "hz");
    const DeviceId g = d.math(svf);
    d.order(g, "AQX");  // BR17.F: A (the cutoff) the first port, the trace slots A, Q, X
    const MathInfo gi = d.info(g);
    d.wire(cutoff.first, cutoff.second, g, std::string(kMainPort));
    d.type(gi.roles.sides['Q' - 'A'].value, 4.0);
    d.wire(sine, "out", gi.roles.sides['X' - 'A'].in, std::string(kMainPort));
    const MathScript program = *parseMathScript(gi.equation);
    constexpr uint32_t kBlocks = 64;
    const uint32_t n = kBlocks * kBlock;
    for (const bool jit : {false, true}) {
      CAPTURE(jit);
      auto link = makeLink(d.store.current(), jit);
      TapReader tap(*link, d.dev(g), 3);  // A, Q, X
      int64_t t = 0;
      process(*link, kBlocks, t);
      CHECK(link->lastError().empty());
      const Taps a = tap.read(n);
      MathScriptSimulator sim(program);
      std::array<double, kMathLetters> v{};
      uint32_t off = 0;
      double peak = 0.0;
      for (uint32_t f = 0; f < n; ++f) {
        v[0] = a.in[0][f], v['Q' - 'A'] = a.in[1][f], v['X' - 'A'] = a.in[2][f];
        const double want = sim.step(v, kMathDefaultTolerance);
        peak = std::max(peak, std::fabs(want));
        if (std::fabs(static_cast<double>(a.out[f]) - want) > 2e-3 * std::max(1.0, std::fabs(want))) ++off;
      }
      CHECK(off == 0);
      CHECK(peak > 0.05);
      CHECK(peak < 8.0);
    }
  }
  {
    // sr: 96000 / sr is 2 at 48 kHz, 1 in a 2× module, 0.5 in a 4× one; nyquist half of sr.
    Doc d;
    const DeviceId g = d.math("A / sr + 0 * B");
    const DeviceId h = d.math("A / nyquist + 0 * B");
    const DeviceId probe = d.math("A / sr + 0 * B");  // … the same from a constant (a param-rate module)
    d.wire(d.constant(96000.0), std::string(kValueOutput), probe, std::string(kMainPort));
    const auto audio = d.stepper(kRate / 64.0, {96000.0, 96000.0, 96000.0, 96000.0});  // (an audio-rate A)
    d.wire(audio.first, audio.second, g, std::string(kMainPort));
    d.wire(audio.first, audio.second, h, std::string(kMainPort));
    for (const uint32_t e : {0u, 1u, 2u}) {
      CAPTURE(e);
      d.edit(ops::setDeviceSetting(d.doc(), g, std::string(kGroupOversample), static_cast<double>(e)));
      d.edit(ops::setDeviceSetting(d.doc(), h, std::string(kGroupOversample), static_cast<double>(e)));
      d.edit(ops::setDeviceSetting(d.doc(), probe, std::string(kGroupOversample), static_cast<double>(e)));
      for (const bool jit : {false, true}) {
        CAPTURE(jit);
        auto link = makeLink(d.store.current(), jit);
        TapReader tg(*link, d.dev(g), 2), th(*link, d.dev(h), 2), tp(*link, d.dev(probe), 2);
        int64_t t = 0;
        process(*link, 32, t);
        const Taps a = tg.read(32 * kBlock), b = th.read(32 * kBlock), c = tp.read(32 * kBlock);
        CHECK(c.out.back() == doctest::Approx(2.0 / static_cast<double>(1u << e)).epsilon(1e-3));  // (a constant A: a param-rate module)
        CHECK(a.out.back() == doctest::Approx(2.0 / static_cast<double>(1u << e)).epsilon(1e-3));
        CHECK(b.out.back() == doctest::Approx(4.0 / static_cast<double>(1u << e)).epsilon(1e-3));
      }
    }
  }
}

// ---- BR20.A (tickets 2026-12-20_13-23-44, 13-29-22): the note's Hz through a Math module into a Phase Accumulator ----
// The ticket's unison patch (tests/app/fixtures/br20a_math_hz): Basic Synth In → Math X, an 8-lane Spread → Math B,
// Math `X * B` → Phase Accumulator In → Wavetable → Envelope → Merge → Out. Math's X is a nested group whose In is wired
// straight to its own Out: the instrument's In saw only that Out terminal, made the cable Inactive and X fell back to its
// knob (0 Hz: silence). Now a pass-through means what its output reaches (the `mul` atom: a frequency), so each voice's
// Hz goes into Math and comes out as Hz × B, per lane, and keytracks into the Phase Accumulator.
namespace {

namespace fs = std::filesystem;

constexpr DeviceId kBr20Synth{5}, kBr20PhaseAcc{6}, kBr20Math{4817}, kBr20SpreadMin{4750}, kBr20SpreadMax{4751};
constexpr double kBr20RefHz = 261.626;  // the fixture's 12-EDO reference: degree 0

struct Br20 {
  DocumentStore store;
  explicit Br20(Snapshot s) : store(std::move(s)) { store.setDeviceLibrary(&library()); }
  const Project& doc() const { return *store.current(); }
  void must(const Command& c) {
    const Status st = store.dispatch(c);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  }
};

Snapshot loadBr20() {
  auto r = loadProject((fs::path(PQ_TEST_DATA_DIR) / "app" / "fixtures" / "br20a_math_hz").string());
  REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
  return r->project;
}

// One note (degree 0 of equave `equave`, 2 beats from tick 0) on the fixture's MIDI track, rendered 1 s: L + R.
std::vector<float> renderBr20Note(const Snapshot& base, int32_t equave) {
  DocumentStore s(base);
  s.setDeviceLibrary(&library());
  const TrackId track = base->tracks.at(0)->id;
  const std::vector<Note> ns = {playback_fixture::note(s.ids(), 0, 2 * kPpq, 0, equave)};
  REQUIRE(s.dispatch(AddClip{track, playback_fixture::clip(s.ids(), 0, 4 * kPpq, ns, "n")}).ok());
  auto link = makeLink(s.current(), false);
  link->play(0);
  std::vector<float> L(kBlock), R(kBlock), out;
  int64_t t = 0;
  for (uint32_t b = 0; b < static_cast<uint32_t>(kRate / kBlock); ++b) {
    float* ch[2] = {L.data(), R.data()};
    {
      RtScope rt;
      DenormalGuard dg;
      link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, t});
    }
    t += kBlock;
    link->collect();
    for (uint32_t i = 0; i < kBlock; ++i) out.push_back(L[i] + R[i]);
  }
  return out;
}

// The Hann-windowed power of `x` at `hz` over 0.25 … 0.95 s (past the attack, before the note-off at 1 s).
double powerAt(const std::vector<float>& x, double hz) {
  const size_t a = static_cast<size_t>(0.25 * kRate), n = static_cast<size_t>(0.7 * kRate);
  double re = 0.0, im = 0.0;
  for (size_t i = 0; i < n; ++i) {
    const double w = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(n - 1));
    const double ph = 2.0 * std::numbers::pi * hz * static_cast<double>(i) / kRate;
    re += w * x[a + i] * std::cos(ph);
    im -= w * x[a + i] * std::sin(ph);
  }
  return re * re + im * im;
}

}  // namespace

TEST_CASE("BR20.A (ticket 2026-12-20_13-29-22): Synth In → Math X * B (B an 8-lane Spread) → Phase Accumulator plays each "
          "voice's Hz × its lane's B, keytracked") {
  Br20 d(loadBr20());
  // The In cable into Math, Math's own In → X and X's In → its Out carry the note's Hz: none is Inactive.
  const std::vector<WireState> states = wireStates(d.doc(), library());
  for (const uint32_t w : {4834u, 4823u, 4821u}) {
    const auto it = std::find_if(states.begin(), states.end(), [&](const WireState& s) { return s.id.value == w; });
    REQUIRE(it != states.end());
    CHECK_MESSAGE(it->status == WireStatus::Lowered, "wire " << w);
  }
  // A cable from the In into something that reads no note signal (the Envelope module's `in`) carries nothing, and says
  // so: Inactive with the Notes reason (the views mark it, the status line names it).
  {
    Br20 e(loadBr20());
    Wire w;
    w.id = e.store.ids().wire();
    w.from = kBr20Synth;
    w.port = std::string(kGroupInPort);
    w.to = DeviceId{36};  // the Envelope module
    e.must(AddWire{w});
    const std::vector<WireState> st = wireStates(e.doc(), library());
    const auto it = std::find_if(st.begin(), st.end(), [&](const WireState& s) { return s.id == w.id; });
    REQUIRE(it != st.end());
    CHECK(it->status == WireStatus::Inactive);
    CHECK(it->reason == WireRefusal::Notes);
  }
  // The lanes' B: 0.5 + k / 14 (Spread 0.5 … 1 over 8 lanes). 0.75 lies between two lanes (no lane plays it).
  d.must(SetDeviceParam{kBr20SpreadMin, "value", 0.5});
  d.must(SetDeviceParam{kBr20SpreadMax, "value", 1.0});
  for (const int32_t equave : {0, 1}) {
    const double hz = kBr20RefHz * (equave == 0 ? 1.0 : 2.0);
    const std::vector<float> out = renderBr20Note(d.store.current(), equave);
    float peak = 0.0f;
    for (const float v : out) peak = std::max(peak, std::fabs(v));
    REQUIRE_MESSAGE(peak > 0.01f, "equave " << equave << ": silent (the note's Hz did not reach the Phase Accumulator)");
    const double off = powerAt(out, hz * 0.75);
    for (const double b : {0.5, 0.5 + 1.0 / 14.0, 0.5 + 3.0 / 14.0, 1.0}) {
      const double p = powerAt(out, hz * b);
      CHECK_MESSAGE(p > 50.0 * off, "equave " << equave << ", lane B " << b << ": " << p << " vs between lanes " << off);
    }
  }
}

TEST_CASE("BR20.A: a Math `y = X` between the instrument's In and the Phase Accumulator plays as In wired straight in") {
  Br20 viaMath(loadBr20());
  {
    auto e = ops::setMathEquation(viaMath.doc(), viaMath.store.ids(), kBr20Math, "X");
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    viaMath.must(e->command);
  }
  Br20 direct(loadBr20());
  direct.must(RemoveWire{WireId{4834}});
  direct.must(RemoveWire{WireId{4887}});
  {
    Wire w;
    w.id = direct.store.ids().wire();
    w.from = kBr20Synth;
    w.port = std::string(kGroupInPort);
    w.to = kBr20PhaseAcc;
    direct.must(AddWire{w});
  }
  for (const int32_t equave : {0, 1}) {
    const std::vector<float> a = renderBr20Note(viaMath.store.current(), equave);
    const std::vector<float> b = renderBr20Note(direct.store.current(), equave);
    float peak = 0.0f;
    double worst = 0.0;
    for (size_t i = 0; i < a.size(); ++i) {
      peak = std::max(peak, std::fabs(b[i]));
      worst = std::max(worst, static_cast<double>(std::fabs(a[i] - b[i])));
    }
    REQUIRE(peak > 0.01f);
    CHECK_MESSAGE(worst < 1e-4 * peak, "equave " << equave << ": differs by " << worst << " (peak " << peak << ")");
    const double hz = kBr20RefHz * (equave == 0 ? 1.0 : 2.0);
    CHECK(powerAt(a, hz) > 50.0 * powerAt(a, hz * 1.06));
  }
}

// BR20.B (ticket 2026-12-20_13-16-44): unison set up the intended way — Synth In → Lanes (8) → Phase Accumulator In, an
// Even spread on its Pitch (0 … +1200 cents): every lane plays the note's Hz × 2^(cents / 1200), keytracked.
TEST_CASE("BR20.B: unison — Lanes into the Phase Accumulator and a Spread on its Pitch play each lane at its own cents, "
          "keytracked") {
  constexpr DeviceId kPitch{10};
  Br20 d(loadBr20());
  d.must(RemoveWire{WireId{4834}});
  d.must(RemoveWire{WireId{4887}});
  {
    LaneModuleOptions o;
    o.inGroup = kBr20Synth;
    o.lanes = 8;
    LaneModuleRoles r;
    BlockSet set = laneModuleBlocks(d.store.ids(), LaneModule::Lanes, o, &r);
    Batch b;
    b.label = "Lanes";
    const TrackId track = d.doc().tracks.at(0)->id;
    for (DevicePtr& x : set.devices) b.commands.push_back(AddDevice{track, std::move(x)});
    for (Wire& x : set.wires) b.commands.push_back(AddWire{std::move(x)});
    for (const auto& [from, port, to] : {std::tuple{kBr20Synth, std::string(kGroupInPort), r.group},
                                         std::tuple{r.group, std::string(kMainPort), kBr20PhaseAcc}}) {
      Wire w;
      w.id = d.store.ids().wire();
      w.from = from;
      w.port = port;
      w.to = to;
      b.commands.push_back(AddWire{w});
    }
    d.must(b);
  }
  // The Phase Accumulator is on the 8 lanes: its Pitch has lane tabs.
  {
    const LaneWidths widths = laneWidths(d.doc());
    CHECK(widths.onOf(kBr20PhaseAcc) == 8);
  }
  {
    ops::LaneSpreadChange c;
    c.lo = 0.0;
    c.hi = 0.25;  // knob position: 0.5 (0 cents) … 0.75 (+1200 cents) on the Pitch curve
    auto e = ops::setLaneSpread(d.doc(), kPitch, c);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    d.must(e->command);
  }
  const Device& pitch = *findDevice(d.doc(), kPitch).device;
  const dsp::Curve& curve = *pitch.curve(kValueParam);
  const double all = pitch.param(kValueParam)->value;
  auto cents = [&](double lane) {  // (a fractional lane: between two lanes' cents)
    const uint32_t k = static_cast<uint32_t>(lane);
    const double c0 = dsp::evalCurveUnits(curve, lanePosition(pitch, k, all, 8));
    if (lane == static_cast<double>(k)) return c0;
    const double c1 = dsp::evalCurveUnits(curve, lanePosition(pitch, k + 1, all, 8));
    return c0 + (c1 - c0) * (lane - static_cast<double>(k));
  };
  REQUIRE(cents(0) == doctest::Approx(0.0).epsilon(1e-6));
  REQUIRE(cents(7) == doctest::Approx(1200.0).epsilon(1e-6));
  for (const int32_t equave : {0, 1}) {
    const double hz = kBr20RefHz * (equave == 0 ? 1.0 : 2.0);
    const std::vector<float> out = renderBr20Note(d.store.current(), equave);
    float peak = 0.0f;
    for (const float v : out) peak = std::max(peak, std::fabs(v));
    REQUIRE_MESSAGE(peak > 0.01f, "equave " << equave << ": silent");
    for (const double lane : {0.0, 2.0, 5.0}) {
      const double on = powerAt(out, hz * std::exp2(cents(lane) / 1200.0));
      const double between = powerAt(out, hz * std::exp2(cents(lane + 0.5) / 1200.0));
      CHECK_MESSAGE(on > 50.0 * between, "equave " << equave << ", lane " << lane << ": " << on << " vs " << between);
    }
  }
}
