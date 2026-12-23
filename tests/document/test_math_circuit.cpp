// MX.9 (docs/plans/MX.md "MX.9 Equation ↔ circuit of single-op Math modules"; pq/document/modules.h "the Math module";
// pq/document/math_expr.h "one module per operation"):
//   modules     mathExprModules: one module per operation, letters in operand order, constants inlined, equal ones
//               shared, a leaf is not split, more operands than letters nest
//   round trip  every MX.6 equation set through ops::setMathEquation is stored as its canonical text and prints from
//               its circuit as that text (compile → print is the identity); a leaf holds atoms, anything larger child
//               Math modules (each a leaf with the compact face: no trace tap); lowers with every wire
//   scheduled   what the engine schedules for an equation (the flattened, optimised graph): the atoms the one-module
//               compiler placed before MX.9 for the equations whose operations the optimiser fuses, the children's
//               sides and jacks costing nothing; the equations that cost more now are listed with what they cost
//   inner edits rewire, typed values, two cables into one input, delete a child, add a child, a child's equation
//               (also into a nest), Tolerance through nested modules — the text follows in the same undo step, for
//               every Math group around the edit; a non-Math block in the way or nothing into Out → MX.10's
//               no-equation state (still a Math module; the text returns with the expression); undo restores each
//   face        MX.10: compact directly inside a Math module, full elsewhere (moved in / out, pasted)
//   delays      MX.10: z^-n / X[-n] / y as delay modules and a cable back; round trip; no automatic z1 on a loop that
//               holds one; scheduled atoms of a one-pole and a biquad
//   file        save / load keeps the circuit and its text
//   depth       a typed equation is two group levels deep whatever its length; the limit refuses cleanly
#include <doctest/doctest.h>

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/commands.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_math.h"
#include "pq/document/lower.h"
#include "pq/document/math_expr.h"
#include "pq/document/math_plot.h"
#include "pq/document/model.h"
#include "pq/document/panel.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "pq/dsp/curve.h"
#include "pq/engine/project_compile.h"
#include "pq/graph/atoms.h"
#include "pq/graph/schedule.h"

using namespace pq::doc;

namespace {

const DeviceLibrary& library() {
  static std::unique_ptr<DeviceLibrary> lib = [] {
    auto r = loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

MathExpr parsed(std::string_view text) {
  MathExprError err;
  const std::optional<MathExpr> e = parseMathExpr(text, &err);
  REQUIRE_MESSAGE(e.has_value(), std::string(text) << ": " << err.message << " at " << err.offset);
  return *e;
}
std::string canon(std::string_view text) { return mathExprText(parsed(text)); }

struct Doc {
  DocumentStore store;
  TrackId track;
  Doc() { track = edit(ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0); }
  const Project& doc() const { return *store.current(); }
  ops::Edit edit(const pq::Result<ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    const pq::Status st = store.dispatch(e->command);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    return *e;
  }
  void cmd(Command c) {
    const pq::Status st = store.dispatch(std::move(c));
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  }
  // `f` (edits of the store) as ONE undo step: undo gives back the project before, redo the one after.
  template <class F>
  void step(F&& f) {
    const Snapshot before = store.current();
    const size_t cursor = store.history().cursor();
    f();
    CHECK(store.history().cursor() == cursor + 1);
    const Snapshot after = store.current();
    REQUIRE(store.undo());
    CHECK(*store.current() == *before);
    REQUIRE(store.redo());
    CHECK(*store.current() == *after);
  }
  std::optional<MathInfo> math(DeviceId g) const { return mathInfo(doc(), g); }
  MathInfo info(DeviceId g) const {
    const std::optional<MathInfo> m = mathInfo(doc(), g);
    REQUIRE(m.has_value());
    return *m;
  }
  std::string text(DeviceId g) const { return info(g).equation; }
  const Device& dev(DeviceId d) const {
    const Device* x = findDevice(doc(), d).device;
    REQUIRE(x != nullptr);
    return *x;
  }
  DeviceId module(std::string_view equation, uint32_t slot = ops::kOffPath) {
    const DeviceId g = test_blocks::addModule(store, track, "math", slot);
    edit(ops::setMathEquation(doc(), store.ids(), g, equation));
    return g;
  }
  DeviceId block(std::string patch) {
    return edit(ops::addDevice(doc(), store.ids(), track, std::move(patch), DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  }
  WireId wire(DeviceId from, std::string_view port, DeviceId to, std::string_view param) {
    return edit(ops::connectWire(doc(), store.ids(), from, std::string(port), to, std::string(param))).wires.at(0);
  }
  // The child Math module of `g` whose equation is `equation`.
  DeviceId child(DeviceId g, std::string_view equation) const {
    DeviceId found;
    for (const DeviceId c : info(g).roles.op)
      if (const std::optional<MathInfo> m = mathInfo(doc(), c); m && m->equation == equation) {
        CHECK_FALSE(found.valid());
        found = c;
      }
    REQUIRE_MESSAGE(found.valid(), std::string(equation));
    return found;
  }
  // The cables (not normals) into `to`'s `param`.
  std::vector<Wire> cablesInto(DeviceId to, std::string_view param) const {
    std::vector<Wire> out;
    for (const Wire& w : wiresOf(doc()))
      if (w.to == to && w.param == param && !w.normal) out.push_back(w);
    return out;
  }
  void type(DeviceId value, double units) {
    const pq::dsp::Curve& c = *dev(value).curve(kValueParam);
    edit(ops::setDeviceParam(doc(), value, std::string(kValueParam), pq::dsp::curvePosition(c, pq::dsp::curveOutput(c, units), 0.5)));
  }
  LoweredProject lowered() const {
    LowerOptions lo;
    lo.library = &library().library();
    lo.devices = &library();
    lo.clipSlotOf = [](TrackId) { return 0u; };
    auto low = lower(doc(), lo);
    REQUIRE_MESSAGE(low.ok(), (low.ok() ? std::string() : low.error().message));
    return std::move(*low);
  }
  // How many groups deep the deepest block inside `g` sits below it.
  uint32_t depthBelow(DeviceId g) const {
    const DeviceLoc loc = findDevice(doc(), g);
    uint32_t most = 0;
    for (const Device* d : groupMembersDeep(loc.track->devices, g)) {
      uint32_t n = 0;
      for (DeviceId at = d->group; at.valid() && at != g; at = dev(at).group) ++n;
      most = std::max(most, n + 1);
    }
    return most;
  }
};

using Histogram = std::map<std::string, int>;

// The atoms the engine schedules for the project, by registry atom (param ramps and the like: "(kernel)"): one per
// node and channel — MX.10: a z1 inside a feedback loop runs as a split read / write pair of kernels on one state, one
// atom.
Histogram scheduled(const Doc& d) {
  const LoweredProject low = d.lowered();
  pq::engine::ProjectCompileOptions co;
  co.sampleRate = 48000.0;
  co.maxBlockFrames = 64;
  pq::engine::ProjectCompiler compiler(co);
  auto build = compiler.build(low.graph);
  REQUIRE_MESSAGE(build.ok(), (build.ok() ? std::string() : build.error().message));
  Histogram h;
  for (uint32_t u = 0; u < compiler.numUnits(); ++u) {
    std::set<std::pair<uint32_t, uint32_t>> seen;  // (node, channel)
    for (const pq::graph::Op& op : compiler.unit(u).schedule->ops) {
      if (op.kind != pq::graph::OpKind::Kernel) continue;
      if (op.node != pq::graph::kNone && !seen.insert({op.node, op.channel}).second) continue;  // (a split pair)
      ++h[op.atom == 0xFFFF ? std::string("(kernel)") : std::string(pq::graph::atomSignature(op.atom).name)];
    }
  }
  return h;
}

std::string shown(const Histogram& h) {
  std::string s;
  for (const auto& [k, n] : h)
    if (n != 0) s += (s.empty() ? "" : " ") + k + ":" + std::to_string(n);
  return s;
}

// What the engine schedules for a Math module with equation `text` — every letter it reads fed by its own audio-rate
// source (a sine: a sign the compiler does not know), its Out through a fast_tanh block into the mixer (a reader no
// rewrite absorbs anything into, and no atom of an equation) — beyond what it schedules for the same project with the
// equation `A` (A's source, the reader, the mixer); the other letters' sources and every param's ramp left out: the atoms the equation costs. gate_to_real (the
// conversion where a gate is read as a number) is counted apart: `conversions`.
Histogram cost(std::string_view text, int* conversions = nullptr) {
  auto build = [&](std::string_view eq) {
    Doc d;
    const DeviceId g = d.module(eq);
    const MathInfo mi = d.info(g);
    for (uint32_t l = 0; l < kMathLetters; ++l) {
      if (!mi.roles.sides[l].valid()) continue;
      const DeviceId osc = d.block(std::string(kAtomDevicePrefix) + "sine_hz");
      const DeviceId hz = d.block(std::string(kValueDevice));
      d.cmd(SetDeviceParam{hz, std::string(kValueParam), 0.1 + 0.02 * l});
      d.wire(hz, kValueOutput, osc, "hz");
      d.wire(osc, "out", l == 0 ? g : mi.roles.sides[l].in, kMainPort);
    }
    const DeviceId reader = d.block(std::string(kAtomDevicePrefix) + "fast_tanh");
    d.wire(g, kMainPort, reader, "x");
    Wire w;
    w.from = reader;
    w.port = "out";
    w.mixer = d.track;
    d.edit(ops::connect(d.doc(), d.store.ids(), w));
    return scheduled(d);
  };
  static const Histogram base = build("A");
  Histogram with = build(text), out;
  for (const auto& [k, n] : base) with[k] -= n;
  for (const auto& [k, n] : with) {
    // (The sources and the params' ramps; the reader: a constant result folds it, a mux of constants takes it in.)
    // (JF.2: fast_tanh is the reader's in the base — subtracted above; a constant result folds the reader away: −1 —
    // and the audio-rate tier's form of tanh here.)
    if (k == "sine_hz" || k == "(kernel)" || n == 0 || (k == "fast_tanh" && n < 0)) continue;
    if (k == "gate_to_real") {
      if (conversions != nullptr) *conversions = n;
      continue;
    }
    out[k] = n;
  }
  return out;
}

// The atoms of the equation compiled as ONE module (mathExprCompile: what the module placed before MX.9, and still
// places for a leaf).
Histogram program(std::string_view text) {
  Histogram h;
  const MathProgram prog = mathExprCompile(parsed(text));
  for (const MathAtom& a : prog.nodes) {
    // (MX.15: a delay's time n / sr is a constant the compiler folds — sr and its div schedule nothing)
    const auto isSr = [&](int32_t i) { return i >= 0 && prog.nodes[static_cast<size_t>(i)].atom == "sr"; };
    if (a.kind == MathAtom::Kind::Atom && (a.atom == "sr" || (a.atom == "div" && isSr(a.in[1])))) continue;
    // (MO.2c, pq/graph/optimise.h: a mux whose index is a comparison read as a number — Math's if and its division
    // guard — schedules as a select on the comparison, the same count)
    const bool gateIndex = a.atom == "mux" && a.in[0] >= 0 && prog.nodes[static_cast<size_t>(a.in[0])].gate;
    // (JF.2, pq/graph/optimise.h "Transcendental tiers": the inputs here are audio rate, so tanh schedules as
    // fast_tanh and sin(x) as sine(x / 2π) — a multiply by 1 / 2π, or none where x is a product with a literal factor,
    // which is divided by 2π instead)
    if (a.kind == MathAtom::Kind::Atom && a.atom == "tanh") {
      ++h["fast_tanh"];
      continue;
    }
    if (a.kind == MathAtom::Kind::Atom && a.atom == "sin") {
      ++h["sine"];
      const MathAtom* x = a.in[0] >= 0 ? &prog.nodes[static_cast<size_t>(a.in[0])] : nullptr;
      const auto literal = [&](int32_t i) { return i >= 0 && prog.nodes[static_cast<size_t>(i)].kind == MathAtom::Kind::Constant; };
      if (!(x != nullptr && x->kind == MathAtom::Kind::Atom && x->atom == "mul" && (literal(x->in[0]) || literal(x->in[1]))))
        ++h["mul"];
      continue;
    }
    if (a.kind == MathAtom::Kind::Atom) ++h[gateIndex ? std::string("select") : std::string(a.atom)];
    if (a.kind == MathAtom::Kind::SoftClip) {
      h["clip"] += 1, h["sub"] += 1, h["abs"] += 1, h["div"] += 1, h["add"] += 2;
    }
  }
  return h;
}

// The MX.6 equation set (tests/document/test_math_expr.cpp "the atoms compute the reference").
std::vector<std::string> equationSet() {
  std::vector<std::string> out;
  for (const MathTemplate& t : mathTemplates()) out.emplace_back(t.equation);
  for (const MathFunction& f : mathFunctions()) {
    std::string call = std::string(f.name) + "(";
    for (uint8_t i = 0; i < f.minArgs; ++i) call += (i ? ", " : "") + std::string(1, static_cast<char>('A' + i));
    out.push_back(call + ")");
  }
  for (const char* s : {
           "A", "-A", "7", "A + 0", "A * 1", "A * 0", "A - A", "--A", "A * -1", "0 - A", "A / 2", "A / 0", "A / 1e-12", "2 / A", "A / (1 + abs(B))",
           "A * (1 - B)", "A * B + C", "C + A * B", "A * B - C", "A * B + C * D", "A - 2B", "2A + 1", "(A + 1) * 2", "2 * A * 3", "-A * -B", "A + -B", "-A + B", "A - -B",
           "A ^ 2", "A ^ 3", "A ^ 4", "A ^ 5", "A ^ 6", "A ^ 7", "A ^ 8", "A ^ 9", "A ^ 10", "A ^ 0", "A ^ 1", "A ^ -1", "A ^ -2", "A ^ -3", "A ^ 0.5", "A ^ B", "2 ^ A", "(A*A + 1) ^ B", "pow(A, 2)",
           "A % 2", "A % -2", "A % 0", "2 % A", "mod(A, B) + 1",
           "log(A * A + 1)", "log(abs(A))", "sqrt(A * A + B * B)", "sqrt(abs(A))", "sqrt(A - B)", "exp(A / 100)", "exp(A)", "db(A)", "todb(A - B)",
           "sinh(A)", "cosh(A)", "sinh(A) + cosh(A)", "sinh(A / 100) * B", "asin(A)", "acos(A)", "asin(A / 4)", "acos(A * B)", "atan(A)", "atan(A / B)",
           "ln(A)", "log2(A)", "log10(A)", "log2(abs(A) + 1)", "exp2(A)", "exp2(A * B)", "trunc(A)", "trunc(A / 3)", "cbrt(A)", "cbrt(A - B)",
           "2.718281828459045 ^ A", "A * 2.718281828459045", "6.283185307179586 * A", "sin(6.283185307179586 * A)", "1.618 * A + 2.718", "A ^ 2.718", "2 * 3.14 + 2.718 + 1.618 + 6.28",
           "sin(A) + cos(B)", "cos(A + 3.141592653589793 / 2)", "tan(A / 10)", "tanh(A) * tanh(B)", "sin(2 * 3.141592653589793 * A)",
           "A < B", "not (A < B)", "not (A <= B)", "not (A == B)", "not (A != B)", "not not A", "not A and not B", "A and B and C", "A or B or C", "(A > 0) and (B > 0)",
           "A > 0 or B < 0", "(A < B) xor (A > 0)", "A xor 1", "A xor 0", "A and 1", "A and 0", "A or 1", "A or 0", "nand(A, 1)", "nor(A, 0)", "xnor(A, 1)", "xnor(A, 0)",
           "A * (B > 0.5)", "(A > B) + (A < B)", "(A > B) * 2 - 1", "-(A > B)", "abs(A > B)", "(A == B) + 1", "A == 1", "A != B or C > 0",
           "if(A > B, A, B)", "if(A, B, C)", "if(1, A, B)", "if(0, A, B)", "if(A, B, B)", "if(not A, B, C)", "if(A == B, 1, -1)", "if(A and B, C, D)",
           "min(A, B, C)", "max(A, B, C, D)", "min(A, A)", "clip(A, -1, 1)", "clip(A, B, C)", "clip(A, 0)", "clip(A, 2)", "clip(A, B) * 2",
           "wrap(A, 1)", "wrap(A, 2.5)", "wrap(A, 0)", "fold(A, 1)", "fold(A, 0.5)", "fold(A, 0)", "wrap(A, -B)", "fold(2A, B)",
           "lerp(A, B, 0)", "lerp(A, B, 1)", "lerp(A, B, C)", "avg(A, 1)", "absdiff(A, 1)", "hypot(A, 1)", "atan2(A, 1)", "softclip(A * B)", "softclip(2)",
           "ceil(A / 2)", "round(A * B)", "floor(A) + frac(A)", "sign(A) * abs(A)", "abs(-A)", "abs(abs(A))", "abs(A * A)",
           "A * B + A * B", "(A + B) * (A + B)", "sin(A) * sin(A)", "A * (1 - B) + B * C",
           "Z + C", "(A > B) == (C > D)", "1 == 1", "A * (1 - B) + sin(C)", "softclip(softclip(A) + B)", "min(Z, Y, X) - max(F, G)",
       })
    out.emplace_back(s);
  return out;
}

}  // namespace

TEST_CASE("MX.9 modules: one per operation, letters in operand order, constants inlined, equal ones shared; a leaf is "
          "not split; more operands than letters nest") {
  auto texts = [](const MathModules& m) {
    std::vector<std::string> out;
    for (const MathModule& x : m.nodes) out.push_back(mathExprText(x.equation));
    return out;
  };
  using Ops = std::vector<MathOperand>;
  const MathOperand A{false, 0}, B{false, 1}, C{false, 2};
  auto mod = [](uint32_t i) { return MathOperand{true, i}; };
  {
    const MathModules m = mathExprModules(parsed("A * (1 - B) + sin(C)"));
    // BR22.C (ticket 2026-12-21_22-14-19): an inner module names an input of the equation as the equation does; another
    // module's result has a letter the equation does not use (it was A, B … in operand order, whatever they read).
    CHECK(texts(m) == std::vector<std::string>{"1 - B", "A * D", "sin(C)", "D + F"});
    REQUIRE(m.nodes.size() == 4);
    CHECK(m.nodes[0].inputs == Ops{B});
    CHECK(m.nodes[1].inputs == Ops{A, mod(0)});
    CHECK(m.nodes[2].inputs == Ops{C});
    CHECK(m.nodes[3].inputs == Ops{mod(1), mod(2)});
    CHECK_FALSE(m.leaf());
  }
  {
    const MathModules t = mathExprModules(parsed("x * (b - 1)"));  // the ticket's, as typed
    CHECK(texts(t) == std::vector<std::string>{"b - 1", "x * a"});
    CHECK(t.nodes[1].inputs == Ops{MathOperand{false, 'X' - 'A'}, mod(0)});
    CHECK(t.nodes[1].letters == std::vector<uint32_t>{'X' - 'A', 0});
    CHECK(texts(mathExprModules(parsed("sin(2 * x)"))) == std::vector<std::string>{"2 * x", "sin(a)"});
  }
  // A leaf: no operation, or one whose operands are letters and constants (a constant subtree is a constant).
  for (const char* s : {"A", "7", "2 * 3 + 1", "3.5 * 2"}) {
    CAPTURE(s);
    CHECK(mathExprModules(parsed(s)).nodes.empty());
  }
  for (const char* s : {"A * B", "B * C", "A ^ 2", "clip(A, -1, 1)", "2 * 3.5 * A", "A * (2 - 1)", "-A", "not A", "1 - A", "A == B", "1 == 1",
                        "min(A, B, C, D)", "if(A, 1, -1)", "lerp(A, B, 0.5)", "A / (2 * 3)", "softclip(A)", "A * A"}) {
    CAPTURE(s);
    const MathModules m = mathExprModules(parsed(s));
    CHECK(m.nodes.size() == 1);
    CHECK(m.leaf());
  }
  // The one module of a single operation keeps the equation's letters.
  {
    const MathModules m = mathExprModules(parsed("C * B"));
    REQUIRE(m.nodes.size() == 1);
    CHECK(mathExprText(m.nodes[0].equation) == "C * B");
    CHECK(m.nodes[0].inputs == Ops{C, B});
  }
  // Equal subexpressions are one module; the same operand twice is one letter.
  {
    const MathModules m = mathExprModules(parsed("(A + B) * (A + B)"));
    CHECK(texts(m) == std::vector<std::string>{"A + B", "C * C"});
    CHECK(m.nodes[1].inputs == Ops{mod(0)});
    const MathModules s = mathExprModules(parsed("A * B + A * B + sin(A * B)"));
    CHECK(texts(s) == std::vector<std::string>{"A * B", "C + C", "sin(C)", "C + D"});
    CHECK(s.nodes[3].inputs == Ops{mod(1), mod(2)});
  }
  // Constants stay as written, inside the operation that reads them.
  CHECK(texts(mathExprModules(parsed("sin(2 * 3.5 * A) + 2 ^ -B"))) == std::vector<std::string>{"2 * 3.5 * A", "sin(C)", "-B", "2 ^ C", "C + D"});
  CHECK(texts(mathExprModules(parsed("clip(A * B, -1, 2 - 1)"))) == std::vector<std::string>{"A * B", "clip(C, -1, 2 - 1)"});
  // Operand letters skip E (the constant).
  {
    const MathModules m = mathExprModules(parsed("max(T + 1, U + 1, V + 1, W + 1, X + 1, Z + 1)"));
    REQUIRE(m.nodes.size() == 7);
    CHECK(mathExprText(m.nodes.back().equation) == "max(A, B, C, D, F, G)");
    CHECK(m.nodes.back().equation.uses(4) == false);
  }
  // More different operands than letters (25): nested.
  {
    std::string text = "min(";
    for (int i = 1; i <= 30; ++i) text += (i > 1 ? ", " : "") + std::string("A + ") + std::to_string(i);
    const MathModules m = mathExprModules(parsed(text + ")"));
    REQUIRE(m.nodes.size() == 32);
    CHECK(m.nodes[30].inputs.size() == 25);  // min of the first 25
    CHECK(m.nodes[31].inputs.size() == 6);   // min(that, the other five)
    CHECK(m.nodes[31].inputs[0] == mod(30));
  }
  // The builders: a negative number is -x, a copy substitutes its letters.
  {
    MathExpr e;
    const int32_t half = mathExprAddNumber(e, -0.5), b = mathExprAddVariable(e, 1);
    std::array<int32_t, kMathLetters> letters;
    letters.fill(-1);
    letters[0] = half;
    letters[1] = mathExprAddSum(e, b, b);
    mathExprSetRoot(e, mathExprAddCopy(e, parsed("A ^ 2 * B"), letters));
    CHECK(mathExprText(e) == "(-0.5) ^ 2 * (B + B)");
    CHECK(e.variables == 2u);
    CHECK(mathExprText(parsed(mathExprText(e))) == mathExprText(e));
  }
}

TEST_CASE("MX.9 round trip: every equation of the MX.6 set is stored canonical and prints from its circuit as itself; a "
          "leaf holds atoms, anything larger child Math modules (leaves, compact, no trace tap); every wire lowers") {
  Doc d;
  const DeviceId g = test_blocks::addModule(d.store, d.track, "math", 0);
  CHECK(mathCircuitEquation(d.doc(), g) == std::optional<std::string>("X"));  // (as spawned: MX.24 / BR17.F, the identity)
  size_t leaves = 0, nested = 0;
  for (const std::string& text : equationSet()) {
    CAPTURE(text);
    const MathExpr e = parsed(text);
    const std::string want = mathExprText(e);
    d.step([&] { d.edit(ops::setMathEquation(d.doc(), d.store.ids(), g, text)); });
    const MathInfo mi = d.info(g);
    CHECK(mi.equation == want);
    CHECK(mathCircuitEquation(d.doc(), g) == std::optional<std::string>(want));
    CHECK(mi.roles.toleranceIn.valid() == e.tolerance);
    for (uint32_t l = 0; l < kMathLetters; ++l) CHECK(mi.roles.sides[l].valid() == e.uses(l));
    const MathModules modules = mathExprModules(e);
    if (modules.leaf()) {
      ++leaves;
      size_t atoms = 0;
      for (const DeviceId x : mi.roles.op) {
        CHECK_FALSE(isGroupDevice(d.dev(x)));
        atoms += isAtomDevice(d.dev(x)) ? 1 : 0;
      }
      CHECK(atoms == mathExprCompile(e).atomCount());
      CHECK(d.depthBelow(g) <= 1);
    } else {
      ++nested;
      REQUIRE(mi.roles.op.size() == modules.nodes.size());
      for (size_t i = 0; i < modules.nodes.size(); ++i) {
        const Device& c = d.dev(mi.roles.op[i]);
        REQUIRE(isGroupDevice(c));
        const MathInfo ci = d.info(c.id);
        CHECK(ci.equation == mathExprText(modules.nodes[i].equation));
        CHECK(mathExprModules(parsed(ci.equation)).leaf());
        for (const DeviceId x : ci.roles.op) CHECK_FALSE(isGroupDevice(d.dev(x)));
        REQUIRE(c.hasPanel());
        CHECK(mathPanelCompact(*c.panel));
        CHECK(mathPanelOp(*c.panel) == mathSingleOp(parsed(ci.equation)).has_value());  // MX.18: one operation: round
        CHECK(panelTaps(*c.panel).empty());
        CHECK(checkPanel(*c.panel).ok());
        CHECK(bindingsProblem(findDevice(d.doc(), g).track->devices, c.id, *c.panel) == "");
        // Inside a module the Tolerance is the enclosing one's.
        if (modules.nodes[i].equation.tolerance) {
          const std::vector<Wire> t = d.cablesInto(ci.roles.toleranceIn, kMainPort);
          REQUIRE(t.size() == 1);
          CHECK(t[0].from == mi.roles.toleranceIn);
        }
      }
      CHECK(d.depthBelow(g) == 2);  // a child, its sides: whatever the equation's length
    }
    // The module's own face, every binding alive: one operation the round face (MX.18b: on a track too, no tap), anything
    // more the full face with its one trace tap.
    const bool round = mathSingleOp(e).has_value() && modules.leaf();
    CHECK(mathPanelOp(*d.dev(g).panel) == round);
    CHECK(mathPanelCompact(*d.dev(g).panel) == round);
    CHECK(panelTaps(*d.dev(g).panel).size() == (round ? 0u : 1u));
    CHECK(checkPanel(*d.dev(g).panel).ok());
    CHECK(bindingsProblem(findDevice(d.doc(), g).track->devices, g, *d.dev(g).panel) == "");
    for (const WireState& s : wireStates(d.doc(), library())) {
      const Wire* w = findWire(d.doc(), s.id);
      REQUIRE(w != nullptr);
      CHECK(s.status == (normalOverridden(d.doc(), *w) ? WireStatus::Inactive : WireStatus::Lowered));
    }
    d.lowered();
  }
  CHECK(leaves > 60);
  CHECK(nested > 80);
  // More operands than letters: the text that comes back is the nested one, and it is stable.
  std::string wide = "min(";
  for (int i = 1; i <= 30; ++i) wide += (i > 1 ? ", " : "") + std::string("A + ") + std::to_string(i);
  d.edit(ops::setMathEquation(d.doc(), d.store.ids(), g, wide + ")"));
  const std::string nestedText = d.text(g);
  CHECK(nestedText.rfind("min(min(A + 1, A + 2,", 0) == 0);
  CHECK(mathCircuitEquation(d.doc(), g) == std::optional<std::string>(nestedText));
  d.edit(ops::setMathEquation(d.doc(), d.store.ids(), g, nestedText));
  CHECK(d.text(g) == nestedText);
}

TEST_CASE("MX.9 scheduled atoms: what the engine runs for an equation split into modules is what the one-module compile "
          "placed — sides, jacks and typed values cost nothing, x * y + z is one muladd across two modules — but for the "
          "listed equations") {
  // (rule 1) Per equation: the kernel ops of the flattened, optimised, scheduled graph beyond the module's sources
  // (cost() above) against the atoms of mathExprCompile's program — what one module placed for the whole equation
  // before MX.9, guards elided by what it knew of its operands. What reaches across two operations is the optimiser's
  // now (pq/graph/optimise.h), and the optimiser is value-exact for every input, NaN and −0 included.
  // The ones named in docs/plans/MX.md and tests/document/test_math_expr.cpp "atom counts", spelled out:
  struct Row {
    const char* equation;
    const char* atoms;
  };
  for (const Row& r : std::initializer_list<Row>{
           {"A * B", "mul:1"},
           {"A * (1 - B)", "mul:1 sub:1"},
           {"A / 2", "mul:1"},
           {"A * 1", ""},
           {"A + 0", ""},
           {"--A", ""},
           {"A * (2 - 1)", ""},
           {"A * B + C", "muladd:1"},  // two modules, one fused atom
           {"C + A * B", "muladd:1"},
           {"2A + 1", "muladd:1"},
           {"A * (1 - B) + B * C", "mul:1 muladd:1 sub:1"},
           // (JF.2: an audio-rate sin is sine(x · 1/2π): one more multiply, the tier's — optimise.h)
           {"A * (1 - B) + sin(C)", "mul:1 muladd:1 sine:1 sub:1"},  // four modules (the plan's example): three atoms + the tier's
           {"(A + B) * (A + B)", "add:1 mul:1"},               // the shared module is one add
           {"sin(A) * sin(A)", "mul:2 sine:1"},
           {"A ^ 3", "mul:2"},
           {"A / B", "abs:1 div:1 lt:1 select:1"},
           {"A / (1 + abs(B))", "abs:1 add:1 div:1"},   // the divisor's bound is known across the modules: no guard
           {"sqrt(abs(A))", "abs:1 sqrt:1"},              // sqrt's max(0, ·) of a value never below 0 goes
           {"sqrt(A * A + B * B)", "mul:1 muladd:1 sqrt:1"},
           {"log(A * A + 1)", "log:1 muladd:1"},          // log's guard too
           {"A + -B", "sub:1"},
           {"-A + B", "sub:1"},
           {"A - -B", "add:1"},
           {"-A * -B", "mul:1"},
           {"abs(-A)", "abs:1"},
           {"abs(abs(A))", "abs:1"},
           {"abs(A * A)", "mul:1"},
           {"if(A > B, A, B)", "gt:1 select:1"},             // the gate is tested once
           {"if(A == B, 1, -1)", "abs:1 le:1 select:1 sub:1"},
           {"if(A and B, C, D)", "gt:1 min:1 select:1"},
           {"A * (B > 0.5)", "gt:1 mul:1"},
           {"(A > B) * 2 - 1", "gt:1 muladd:1"},
           {"softclip(softclip(A) + B)", "abs:2 add:5 clip:2 div:2 sub:2"},
       }) {
    CAPTURE(r.equation);
    CHECK(shown(cost(r.equation)) == r.atoms);
    CHECK(cost(r.equation) == program(r.equation));
  }
  // The whole MX.6 set: every equation that reads A schedules exactly its one-module program, but these. Costlier
  // where the one-module compiler rewrote ACROSS two operations in a way that is not value-exact for every input, so
  // no general pass may do it (QUESTIONS Q?-MX.9-a):
  //   constants of two operations joined (2 · A · 3 → A · 6; (A + 1) · 2 as one muladd): rounding (MX.10: A − 2B is
  //   the fusion pass's now, c − x·K → muladd(x, −K, c), the same contract as x·y + z)
  //   `not` of a comparison flipped (not (A < B) → A ≥ B: differs for a NaN), a gate's truth test merged into the
  //   and / or of the next operation (A and B and C), pow's sign · |x|^y of a base known positive (differs for a NaN)
  const std::map<std::string, std::string> differs = {
      {"(A + 1) * 2", "add:1 mul:1"},                             // 2 (1, a muladd)
      {"2 * A * 3", "mul:2"},                                     // 2 (1)
      {"(A*A + 1) ^ B", "min:1 mul:1 muladd:1 pow:1 sign:1"},     // 5 (3)
      {"not (A < B)", "lt:1 not:1"},                              // 2 (1: ge)
      {"not (A <= B)", "le:1 not:1"},                             // 2 (1: gt)
      {"not (A == B)", "abs:1 le:1 not:1 sub:1"},                 // 4 (3)
      {"not (A != B)", "abs:1 gt:1 not:1 sub:1"},                 // 4 (3)
      {"not not A", "le:1 not:1"},                                // 2 (1: gt)
      {"A and B and C", "gt:2 min:2"},                            // 4 (3)
      {"A or B or C", "gt:2 max:2"},                              // 4 (3)
      {"(A > 0) and (B > 0)", "and:1 gt:2"},                      // 3 (2: min, gt)
      // As many atoms, other ones:
      {"A > 0 or B < 0", "gt:1 lt:1 or:1"},                       // 3 (3: gt, lt, max — the max is an or of the gates)
      {"A != B or C > 0", "abs:1 gt:2 or:1 sub:1"},               // 5 (5)
      {"A * B + A * B", "add:1 mul:1"},                           // 2 (2: mul, muladd — the shared product is not fused)
      // Cheaper:
      {"not A and not B", "and:1 le:2"},                          // 3 (4: le, le, min, gt)
  };
  size_t same = 0, seen = 0;
  int more = 0;
  for (const std::string& text : equationSet()) {
    if (!parsed(text).uses(0)) continue;  // (the baseline's source is A's)
    CAPTURE(text);
    const Histogram got = cost(text), want = program(text);
    const auto it = differs.find(text);
    if (it == differs.end()) {
      CHECK_MESSAGE(got == want, shown(got) << " scheduled, the one-module program is " << shown(want));
      ++same;
      continue;
    }
    ++seen;
    CHECK(shown(got) == it->second);
    CHECK(got != want);
    for (const auto& [k, n] : got) more += n;
    for (const auto& [k, n] : want) more -= n;
  }
  CHECK(seen == differs.size());
  CHECK(same >= 240);
  CHECK(more == 11);  // atoms a sample over the 15 listed equations together
}

TEST_CASE("MX.9 inner edits: a child's equation (also into a nest), a cable taken away, a typed value, a cable added, two "
          "cables into one input, a child deleted, a child added and cabled in — the text follows in the same undo "
          "step, for every Math group around the edit") {
  Doc d;
  IdSource& ids = d.store.ids();
  const DeviceId g = d.module("A * (1 - B) + sin(C)", 0);
  const MathInfo gi = d.info(g);
  const DeviceId sideA = gi.roles.sides[0].in, sideB = gi.roles.sides[1].in, sideC = gi.roles.sides[2].in;
  const DeviceId one = d.child(g, "1 - B"), prod = d.child(g, "A * D"), sine = d.child(g, "sin(C)"), sum = d.child(g, "D + F");
  // As compiled: B → `1 - B`; A and that → `A * D`; C → `sin(C)`; the product and the sine → `D + F` → Out. A child's
  // first operand is its main input (its chain input), its other letters their jacks.
  auto from = [&](DeviceId to) {
    const std::vector<Wire> w = d.cablesInto(to, kMainPort);
    REQUIRE(w.size() == 1);
    return w[0].from;
  };
  CHECK(from(one) == sideB);
  CHECK(from(prod) == sideA);
  CHECK(from(d.info(prod).roles.sides[3].in) == one);
  CHECK(from(sine) == sideC);
  CHECK(from(sum) == prod);
  CHECK(from(d.info(sum).roles.sides[5].in) == sine);
  {
    const std::vector<Wire> out = d.cablesInto(g, kGroupOutPort);
    REQUIRE(out.size() == 1);
    CHECK(out[0].from == sum);
  }

  // ---- A child's equation: the outer text follows, one step.
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, sine, "cos(c)")); });
  CHECK(d.text(sine) == "cos(c)");  // (BR21.C: as typed)
  CHECK(d.text(g) == "A * (1 - B) + cos(C)");
  CHECK(mathPanelCompact(*d.dev(sine).panel));  // (a module inside a module keeps the compact face)
  CHECK_FALSE(mathPanelCompact(*d.dev(g).panel));
  CHECK(from(sine) == sideC);  // (its letters keep their cables)
  // Into a nest: the child holds children of its own; both texts follow.
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, one, "1 - B * B")); });
  CHECK(d.text(one) == "1 - B * B");
  CHECK(d.text(g) == "A * (1 - B * B) + cos(C)");
  CHECK(d.depthBelow(g) == 3);
  // An edit two levels down: every Math group around it prints again, in the one step.
  const DeviceId square = d.child(one, "B * B");
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, square, "abs(B)")); });
  CHECK(d.text(one) == "1 - abs(B)");
  CHECK(d.text(g) == "A * (1 - abs(B)) + cos(C)");
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, one, "1 - B")); });
  CHECK(d.text(g) == "A * (1 - B) + cos(C)");
  CHECK(d.depthBelow(g) == 2);

  // ---- A cable taken away: the input's typed value prints (0 as built).
  {
    const std::vector<Wire> in = d.cablesInto(one, kMainPort);
    REQUIRE(in.size() == 1);
    const WireId gone[] = {in[0].id};
    d.step([&] { d.edit(ops::deleteWires(d.doc(), gone)); });
  }
  CHECK(d.text(g) == "A * (1 - 0) + cos(C)");
  // The typed value of a module inside: a param change (no recompile), and the text follows it in the same step.
  const DeviceId oneValue = d.info(one).roles.sides[1].value;
  d.step([&] { d.type(oneValue, 0.25); });
  CHECK_FALSE(d.store.lastChanges().structural());
  CHECK(d.text(g) == "A * (1 - 0.25) + cos(C)");
  d.step([&] { d.type(oneValue, -1.5); });
  CHECK(d.text(g) == "A * (1 - -1.5) + cos(C)");
  CHECK(mathExprText(parsed(d.text(g))) == d.text(g));
  // The module's own letters are its inputs: typing one changes no text (and makes no second change).
  {
    const std::string was = d.text(g);
    d.step([&] { d.type(gi.roles.sides[1].value, 0.5); });
    CHECK(d.text(g) == was);
    CHECK(d.store.lastChanges().devices.size() == 1);
  }
  // ---- A cable added: C into `1 - B`. B's side stays (its jack reads nothing now).
  d.step([&] { d.wire(sideC, kMainPort, one, kMainPort); });
  CHECK(d.text(g) == "A * (1 - C) + cos(C)");
  CHECK(d.info(g).roles.sides[1].valid());
  // Two cables into one input are their sum, as the engine adds them.
  d.step([&] { d.wire(sideB, kMainPort, one, kMainPort); });
  CHECK(d.text(g) == "A * (1 - (C + B)) + cos(C)");
  CHECK(mathCircuitEquation(d.doc(), g) == std::optional<std::string>(d.text(g)));

  // ---- A child deleted: what read it reads its typed value.
  {
    const DeviceId gone[] = {sine};
    d.step([&] { d.edit(ops::deleteDevices(d.doc(), gone)); });
  }
  CHECK(d.text(g) == "A * (1 - (C + B)) + 0");

  // ---- A child added (a fresh Math module: A, MX.24): nothing changes until Out reads it.
  const DeviceId extra = test_blocks::addModule(d.store, d.track, "math", ops::kOffPath);
  d.step([&] { d.edit(ops::setDeviceGroup(d.doc(), ids, &library(), extra, g)); });
  CHECK(d.text(g) == "A * (1 - (C + B)) + 0");
  CHECK(mathPanelCompact(*d.dev(extra).panel));  // (MX.10: inside a Math module, the compact face)
  d.step([&] { d.wire(sideA, kMainPort, extra, kMainPort); });
  CHECK(d.text(g) == "A * (1 - (C + B)) + 0");
  const DeviceId sumB = d.info(sum).roles.sides[5].in;
  d.step([&] { d.wire(extra, kMainPort, sumB, kMainPort); });
  CHECK(d.text(g) == "A * (1 - (C + B)) + A");
  // Typed `A * B` (B starts at 0), then its B typed: the text has the number.
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, extra, "A * B")); });
  CHECK(d.text(g) == "A * (1 - (C + B)) + A * 0");
  d.step([&] { d.type(d.info(extra).roles.sides[1].value, 0.5); });
  CHECK(d.text(g) == "A * (1 - (C + B)) + A * 0.5");
  // The circuit lowers with every wire; the file keeps circuit and text.
  d.lowered();
  {
    pq::Result<std::string> text = serializeProject(d.doc());
    REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
    pq::Result<LoadedProject> back = parseProject(*text);
    REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
    CHECK(*back->project == d.doc());
    CHECK(mathCircuitEquation(*back->project, g) == std::optional<std::string>("A * (1 - (C + B)) + A * 0.5"));
    const std::optional<MathInfo> mi = mathInfo(*back->project, g);
    REQUIRE(mi.has_value());
    CHECK(mi->equation == "A * (1 - (C + B)) + A * 0.5");
  }
  // Typing the printed text rebuilds the circuit from it: the same text, the typed 0.5 now a constant of `A * 0.5`.
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, g, d.text(g))); });
  CHECK(d.text(g) == "A * (1 - (C + B)) + A * 0.5");
  CHECK(d.child(g, "A * 0.5").valid());
  CHECK(d.child(g, "1 - D").valid());
  CHECK(d.info(g).roles.op.size() == 5);  // + `A * D`, `C + B` and the sum
}

TEST_CASE("MX.10 no equation: a non-Math block on the way to Out, nothing into Out, a switched-off child, an "
          "edited leaf — the module stays a Math module with no text and a reason, everything else stays; the text "
          "comes back when the inside is an expression again; undo / redo through both") {
  Doc d;
  IdSource& ids = d.store.ids();
  const DeviceId g = d.module("A * (1 - B) + sin(C)", 0);
  const MathInfo gi = d.info(g);
  const DeviceId sideC = gi.roles.sides[2].in;
  const DeviceId one = d.child(g, "1 - B"), sum = d.child(g, "D + F"), sine = d.child(g, "sin(C)");
  const std::string text = d.text(g);
  auto equationElements = [&](DeviceId x) {
    size_t n = 0;
    if (d.dev(x).hasPanel())
      for (const PanelElement& e : d.dev(x).panel->elements) n += e.kind == kMathEquationKind ? 1 : 0;
    return n;
  };
  auto reasonOnFace = [&](DeviceId x) {
    for (const PanelElement& e : d.dev(x).panel->elements)
      if (e.kind == kMathEquationKind) return std::string(e.text(kMathReasonField, ""));
    return std::string();
  };
  // The no-equation state, reached in one step (undo / redo checked by step()); `says` is part of the reason. The
  // module is still Math: its marker, sides and face stay, an equation can be typed into it.
  auto noEquation = [&](auto&& edit, std::string_view says) {
    const size_t elements = d.dev(g).panel->elements.size();
    const size_t members = groupMembersDeep(findDevice(d.doc(), g).track->devices, g).size();
    d.step(edit);
    const std::optional<MathInfo> mi = d.math(g);
    REQUIRE(mi.has_value());
    CHECK(mi->equation.empty());
    CHECK_MESSAGE(mi->reason.find(says) != std::string::npos, mi->reason);
    CHECK(reasonOnFace(g) == mi->reason);
    std::string why;
    CHECK(mathCircuitEquation(d.doc(), g, &why) == std::nullopt);
    CHECK(why == mi->reason);
    CHECK(equationElements(g) == 1);
    // The face stays (no Tolerance on either) but for the function plot: MX.12 — the reason is what it shows instead.
    CHECK(d.dev(g).panel->elements.size() == elements - 1);
    CHECK(std::none_of(d.dev(g).panel->elements.begin(), d.dev(g).panel->elements.end(),
                       [](const PanelElement& e) { return e.kind == kMathPlotKind; }));
    CHECK_FALSE(mathPanelCompact(*d.dev(g).panel));
    CHECK(checkPanel(*d.dev(g).panel).ok());
    CHECK(mathRole(d.dev(gi.roles.tolerance)) == kMathToleranceRole);  // the marker
    for (uint32_t l = 0; l < 3; ++l) CHECK(mathRole(d.dev(gi.roles.sides[l].in)) == l + 1);  // the sides stay
    CHECK(ops::setMathEquation(d.doc(), ids, g, "A + B").ok());  // still a Math module (not applied)
    CHECK(d.math(one).has_value());  // the modules inside are what they were
    d.lowered();
    return groupMembersDeep(findDevice(d.doc(), g).track->devices, g).size() - members;
  };
  // And back: the text is the circuit's again.
  auto back = [&](auto&& edit, const std::string& want) {
    d.step(edit);
    CHECK(d.text(g) == want);
    CHECK(d.info(g).reason.empty());
    CHECK(reasonOnFace(g).empty());
    CHECK(mathCircuitEquation(d.doc(), g) == std::optional<std::string>(want));
  };
  // An atom added inside and cabled from a letter: Out does not read it, nothing changes.
  const DeviceId neg = d.block(std::string(kAtomDevicePrefix) + "neg");
  d.step([&] { d.edit(ops::setDeviceGroup(d.doc(), ids, &library(), neg, g)); });
  d.step([&] { d.wire(sideC, kMainPort, neg, "x"); });
  CHECK(d.text(g) == text);
  CHECK(mathCircuitEquation(d.doc(), g) == std::optional<std::string>(text));
  // … cabled into a module Out reads: a block that is no Math module is on the way; its cable taken out again: back.
  const DeviceId sumB = d.info(sum).roles.sides[5].in;
  WireId foreign;
  CHECK(noEquation([&] { foreign = d.wire(neg, "out", sumB, kMainPort); }, "no Math module") == 0);
  {
    const WireId gone[] = {foreign};
    back([&] { d.edit(ops::deleteWires(d.doc(), gone)); }, text);
  }
  // … or straight into Out (beside the sum).
  {
    noEquation([&] { foreign = d.wire(neg, "out", g, kGroupOutPort); }, "no Math module");
    const WireId gone[] = {foreign};
    back([&] { d.edit(ops::deleteWires(d.doc(), gone)); }, text);
  }
  // The foreign block moved out of the module (its cables into the circuit go with it, as across a group's border).
  d.step([&] { d.edit(ops::setDeviceGroup(d.doc(), ids, &library(), neg, DeviceId{})); });
  CHECK(d.text(g) == text);
  // Nothing into Out: the cable taken off, then put back — two commands, as the circuit area makes them.
  {
    const std::vector<Wire> out = d.cablesInto(g, kGroupOutPort);
    REQUIRE(out.size() == 1);
    const WireId gone[] = {out[0].id};
    noEquation([&] { d.edit(ops::deleteWires(d.doc(), gone)); }, "nothing reaches Out");
    back([&] { d.wire(sum, kMainPort, g, kGroupOutPort); }, text);
  }
  // A half-wired state: Out cabled from `1 - A` instead (two edits): an expression at every step.
  {
    const std::vector<Wire> out = d.cablesInto(g, kGroupOutPort);
    REQUIRE(out.size() == 1);
    const WireId gone[] = {out[0].id};
    noEquation([&] { d.edit(ops::deleteWires(d.doc(), gone)); }, "nothing reaches Out");
    back([&] { d.wire(one, kMainPort, g, kGroupOutPort); }, "1 - B");
    REQUIRE(d.store.undo());
    REQUIRE(d.store.undo());
    CHECK(d.text(g) == text);
  }
  // Typing an equation into the field in that state rebuilds the inside as usual.
  {
    const std::vector<Wire> out = d.cablesInto(g, kGroupOutPort);
    const WireId gone[] = {out.at(0).id};
    noEquation([&] { d.edit(ops::deleteWires(d.doc(), gone)); }, "nothing reaches Out");
    d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, g, "A * (1 - B) + sin(C)")); });
    CHECK(d.text(g) == text);
    CHECK(d.info(g).roles.op.size() == 4);
    REQUIRE(d.store.undo());
    REQUIRE(d.store.undo());
    CHECK(d.text(g) == text);
  }
  // The module Out reads deleted (Out reads nothing).
  {
    const DeviceId gone[] = {sum};
    noEquation([&] { d.edit(ops::deleteDevices(d.doc(), gone)); }, "nothing reaches Out");
    REQUIRE(d.store.undo());
  }
  // The sum back into `1 - A`, which it reads through the product: the sum IS what Out reads, so this is y — without a
  // delay of its own; lowering delays the cable by a sample and (BR17.F, ticket 2026-12-17_23-30-27) the text says so.
  {
    WireId loop;
    d.step([&] { loop = d.wire(sum, kMainPort, one, kMainPort); });
    CHECK(d.text(g) == "A * (1 - (B + y[-1])) + sin(C)");
    const WireId gone[] = {loop};
    back([&] { d.edit(ops::deleteWires(d.doc(), gone)); }, text);
  }
  // … and one between two modules Out reads through: `sin(A)` into `1 - A` and `1 - A` into `sin(A)` — a loop that
  // does not run through Out: BR17.F, a program whose two lines read each other, the later cable a sample late.
  {
    WireId loop;
    d.step([&] { loop = d.wire(one, kMainPort, sine, kMainPort); });
    CHECK(d.text(g) == "A * (1 - B) + sin(C + (1 - B))");
    d.step([&] { d.wire(sine, kMainPort, one, kMainPort); });
    const std::string printed = d.text(g);
    MESSAGE(printed);
    CHECK(d.info(g).reason.empty());
    CHECK(parseMathScript(printed).has_value());
    CHECK(printed.find("[-1]") != std::string::npos);
    REQUIRE(d.store.undo());
    REQUIRE(d.store.undo());
    CHECK(d.text(g) == text);
  }
  // A switched-off module on the way.
  {
    const DeviceId off[] = {sine};
    noEquation([&] { d.edit(ops::setDevicesActive(d.doc(), off, false)); }, "switched-off");
    back([&] { d.edit(ops::setDevicesActive(d.doc(), off, true)); }, text);
  }
  // A cable from outside the group into a module inside.
  const DeviceId outside = d.block(std::string(kValueDevice));
  {
    WireId in;
    noEquation([&] { in = d.wire(outside, kValueOutput, sumB, kMainPort); }, "outside");
    const WireId gone[] = {in};
    back([&] { d.edit(ops::deleteWires(d.doc(), gone)); }, text);
  }
  // Something modulating a typed value the text would print: `sin(A)`'s input uncabled, a cable into its value.
  {
    const std::vector<Wire> in = d.cablesInto(sine, kMainPort);
    REQUIRE(in.size() == 1);
    const WireId gone[] = {in[0].id};
    d.edit(ops::deleteWires(d.doc(), gone));
    CHECK(d.text(g) == "A * (1 - B) + sin(0)");
    const DeviceId value = d.info(sine).roles.sides[2].value;
    const std::string was = d.text(g);
    const Snapshot before = d.store.current();
    d.wire(outside, kValueOutput, value, kValueParam);
    CHECK(d.math(g).has_value());
    CHECK(d.text(g).empty());
    CHECK(d.info(g).reason.find("modulated") != std::string::npos);
    REQUIRE(d.store.undo());
    CHECK(*d.store.current() == *before);
    CHECK(d.text(g) == was);
    REQUIRE(d.store.undo());
    CHECK(d.text(g) == text);
  }
  // A module inside with no equation: the one around it has none either; both come back together.
  {
    DeviceId sub;  // inside the leaf `1 - A`: its sub atom
    for (const DeviceId x : d.info(one).roles.op)
      if (isAtomDevice(d.dev(x))) sub = x;
    REQUIRE(sub.valid());
    const std::vector<Wire> in = d.cablesInto(sub, "b");
    REQUIRE(in.size() == 1);
    const Wire cut = in[0];
    const WireId gone[] = {cut.id};
    d.step([&] { d.edit(ops::deleteWires(d.doc(), gone)); });
    CHECK(d.text(one).empty());  // the leaf's blocks are no longer its equation's
    CHECK(d.info(one).reason.find("no Math module") != std::string::npos);
    CHECK(mathPanelCompact(*d.dev(one).panel));  // (inside a Math module: still the compact face)
    CHECK(d.text(g).empty());  // and the module around it reads a module with no equation
    CHECK(d.info(g).reason.find("a module inside has no equation") != std::string::npos);
    CHECK(d.text(sum) == "D + F");
    d.step([&] { d.wire(cut.from, cut.port, sub, "b"); });
    CHECK(d.text(one) == "1 - B");
    CHECK(d.text(g) == text);
  }
  // A leaf: a block added inside and not read changes nothing; its own blocks edited leave it without an equation.
  const DeviceId leaf = d.module("A * B");
  const MathInfo li = d.info(leaf);
  REQUIRE(li.roles.op.size() == 1);
  const DeviceId extra = d.block(std::string(kAtomDevicePrefix) + "neg");
  d.step([&] { d.edit(ops::setDeviceGroup(d.doc(), ids, &library(), extra, leaf)); });
  d.step([&] { d.wire(li.roles.sides[1].in, kMainPort, extra, "x"); });
  CHECK(d.text(leaf) == "A * B");
  d.step([&] { d.wire(extra, "out", li.roles.op[0], "b"); });  // (a second cable into the mul's b)
  CHECK(d.math(leaf).has_value());
  CHECK(d.text(leaf).empty());
  {  // (no equation: the face's circuit area shows what is inside, so it can be mended there — Q?-MX.11-c)
    size_t areas = 0;
    for (const PanelElement& e : d.dev(leaf).panel->elements) areas += e.kind == kCircuitKind ? 1 : 0;
    CHECK(areas == 1);
  }
  REQUIRE(d.store.undo());
  CHECK(d.text(leaf) == "A * B");
  // The same text typed again rebuilds the leaf (the extra block goes).
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, leaf, "A * B")); });
  CHECK(findDevice(d.doc(), extra).device == nullptr);
  CHECK(d.info(leaf).roles.op.size() == 1);
  // The Tolerance block taken out by hand: no Math module any more, and its face shows no equation (the one way out).
  {
    const DeviceId gone[] = {li.roles.tolerance};
    d.step([&] { d.edit(ops::deleteDevices(d.doc(), gone)); });
    CHECK_FALSE(d.math(leaf).has_value());
    CHECK(equationElements(leaf) == 0);
    CHECK(d.dev(leaf).hasPanel());
    REQUIRE(d.store.undo());
    CHECK(d.text(leaf) == "A * B");
  }
}

TEST_CASE("MX.10 face follows context: a Math module directly inside a Math module has the compact face, anywhere else "
          "the full one — moved in, moved out, pasted inside; the same undo step") {
  Doc d;
  IdSource& ids = d.store.ids();
  const DeviceId g = d.module("A * (1 - B) + sin(C)", 0);
  const DeviceId sine = d.child(g, "sin(C)");
  CHECK(mathPanelCompact(*d.dev(sine).panel));
  CHECK(mathPanelOp(*d.dev(sine).panel));  // (MX.18: one operation inside a Math module — the round face)
  CHECK_FALSE(mathPanelCompact(*d.dev(g).panel));
  // A fresh module (MX.24: `A`, the full face); one operation is round on the track too (MX.18b); typed to two
  // operations there: the full face, with its trace tap.
  const DeviceId fresh = test_blocks::addModule(d.store, d.track, "math", ops::kOffPath);
  CHECK_FALSE(mathPanelOp(*d.dev(fresh).panel));
  CHECK(d.text(fresh) == "X");
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, fresh, "A * B")); });
  CHECK(mathPanelOp(*d.dev(fresh).panel));
  CHECK(panelTaps(*d.dev(fresh).panel).empty());
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, fresh, "A - B * B")); });
  CHECK_FALSE(mathPanelCompact(*d.dev(fresh).panel));
  CHECK_FALSE(mathPanelOp(*d.dev(fresh).panel));
  CHECK(panelTaps(*d.dev(fresh).panel).size() == 1);
  // Moved in: compact, in the one step.
  d.step([&] { d.edit(ops::setDeviceGroup(d.doc(), ids, &library(), fresh, g)); });
  CHECK(mathPanelCompact(*d.dev(fresh).panel));
  CHECK_FALSE(mathPanelOp(*d.dev(fresh).panel));
  CHECK(d.text(fresh) == "A - B * B");
  // Its equation typed there (setMathEquation applies the same rule): one operation round, two the compact face.
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, fresh, "A - B")); });
  CHECK(mathPanelOp(*d.dev(fresh).panel));
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, fresh, "A - B * B")); });
  CHECK(mathPanelCompact(*d.dev(fresh).panel));
  CHECK_FALSE(mathPanelOp(*d.dev(fresh).panel));
  // Dragged out: the full face again (with its trace tap).
  d.step([&] { d.edit(ops::setDeviceGroup(d.doc(), ids, &library(), fresh, DeviceId{})); });
  CHECK_FALSE(mathPanelCompact(*d.dev(fresh).panel));
  CHECK_FALSE(mathPanelOp(*d.dev(fresh).panel));
  CHECK(panelTaps(*d.dev(fresh).panel).size() == 1);
  CHECK(d.text(fresh) == "A - B * B");
  // A one-operation child of the equation dragged out: round on the track as well; back in: round. The outer text
  // follows the circuit meanwhile.
  d.step([&] { d.edit(ops::setDeviceGroup(d.doc(), ids, &library(), sine, DeviceId{})); });
  CHECK(mathPanelOp(*d.dev(sine).panel));
  CHECK(panelTaps(*d.dev(sine).panel).empty());
  CHECK(d.text(g) == "A * (1 - B) + C");  // (BR.K: a block leaving a group, its cable in → out rejoins)
  d.step([&] { d.edit(ops::setDeviceGroup(d.doc(), ids, &library(), sine, g)); });
  CHECK(mathPanelOp(*d.dev(sine).panel));
  // A module inside a plain group inside a Math module: not DIRECTLY inside — full.
  const DeviceId plain = d.block(std::string(kGroupDevice));
  d.edit(ops::setDeviceGroup(d.doc(), ids, &library(), plain, g));
  d.step([&] { d.edit(ops::setDeviceGroup(d.doc(), ids, &library(), fresh, plain)); });
  CHECK_FALSE(mathPanelCompact(*d.dev(fresh).panel));
  // A copy of a top-level module (full face) pasted inside: compact; pasted at the top level: full.
  {
    const DeviceId top = d.module("A * 2 + 1");  // (two operations: one would be round everywhere)
    CHECK_FALSE(mathPanelCompact(*d.dev(top).panel));
    const DeviceId copied[] = {top};
    const pq::Result<BlockSet> set = ops::copyBlocks(d.doc(), copied);
    REQUIRE(set.ok());
    auto pasted = [&](const ops::Edit& e, DeviceId into) {
      for (const DeviceId x : e.devices)
        if (d.dev(x).group == into && mathInfo(d.doc(), x).has_value()) return x;
      FAIL("no pasted module");
      return DeviceId{};
    };
    ops::Edit in;
    d.step([&] { in = d.edit(ops::pasteBlocks(d.doc(), ids, d.track, *set, g)); });
    CHECK(mathPanelCompact(*d.dev(pasted(in, g)).panel));
    ops::Edit out = d.edit(ops::pasteBlocks(d.doc(), ids, d.track, *set));
    CHECK_FALSE(mathPanelCompact(*d.dev(pasted(out, DeviceId{})).panel));
  }
}

TEST_CASE("MX.9 Tolerance: one control for the whole equation — a module inside reads the enclosing one's through its "
          "jack, also when == is typed into a module inside later") {
  Doc d;
  IdSource& ids = d.store.ids();
  auto toleranceControl = [&](DeviceId x) {
    for (const PanelElement& e : d.dev(x).panel->elements)
      if (e.id == 5) return true;
    return false;
  };
  const DeviceId g = d.module("if(A > B, 1, -1)");
  CHECK_FALSE(d.info(g).roles.toleranceIn.valid());
  CHECK_FALSE(toleranceControl(g));
  const DeviceId cmp = d.child(g, "A > B");
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, cmp, "A == B")); });
  CHECK(d.text(g) == "if(A == B, 1, -1)");
  const MathInfo gi = d.info(g), ci = d.info(cmp);
  REQUIRE(gi.roles.toleranceIn.valid());
  REQUIRE(ci.roles.toleranceIn.valid());
  CHECK(toleranceControl(g));
  {
    const std::vector<Wire> t = d.cablesInto(ci.roles.toleranceIn, kMainPort);
    REQUIRE(t.size() == 1);
    CHECK(t[0].from == gi.roles.toleranceIn);
    // The jack's normal is the module's own Tolerance block.
    size_t normals = 0;
    for (const Wire& w : wiresOf(d.doc())) normals += w.normal && w.to == gi.roles.toleranceIn && w.from == gi.roles.tolerance ? 1 : 0;
    CHECK(normals == 1);
  }
  for (const WireState& s : wireStates(d.doc(), library())) {
    const Wire* w = findWire(d.doc(), s.id);
    REQUIRE(w != nullptr);
    CHECK(s.status == (normalOverridden(d.doc(), *w) ? WireStatus::Inactive : WireStatus::Lowered));
  }
  // Two levels down: the cable is made at every level on the way up.
  const DeviceId pick = d.child(g, "if(C, 1, -1)");
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, pick, "if(C, 1, B != 2)")); });
  CHECK(d.text(g) == "if(A == B, 1, 0 != 2)");
  {
    const DeviceId inner = d.child(pick, "B != 2");
    const std::vector<Wire> t = d.cablesInto(d.info(inner).roles.toleranceIn, kMainPort);
    REQUIRE(t.size() == 1);
    CHECK(t[0].from == d.info(pick).roles.toleranceIn);
    const std::vector<Wire> up = d.cablesInto(d.info(pick).roles.toleranceIn, kMainPort);
    REQUIRE(up.size() == 1);
    CHECK(up[0].from == gi.roles.toleranceIn);
  }
  // Back to comparisons without a tolerance: the outer text and face follow.
  d.edit(ops::setMathEquation(d.doc(), ids, pick, "if(C, 1, -1)"));
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, cmp, "A > B")); });
  CHECK(d.text(g) == "if(A > B, 1, -1)");
  CHECK_FALSE(toleranceControl(g));
  CHECK_FALSE(d.info(cmp).roles.toleranceIn.valid());
}

TEST_CASE("MX.9 depth: a typed equation is two group levels deep whatever its length; nesting by hand ends at the group "
          "limit with a refusal that changes nothing") {
  // 80 operations: one child each, all direct members of the module (a child, its sides: two levels).
  Doc d;
  IdSource& ids = d.store.ids();
  std::string text = "A";
  for (int i = 0; i < 40; ++i) text = "sin(" + text + " * B)";
  const DeviceId g = d.module(text);
  CHECK(d.info(g).roles.op.size() == 80);
  CHECK(d.depthBelow(g) == 2);
  CHECK(d.text(g) == canon(text));
  d.lowered();
  // Each equation typed into a module INSIDE adds one level. The worst case is the group limit (model.h
  // kMaxGroupDepth = 16 groups around a block): the edit that would pass it is refused, nothing changed.
  const DeviceId top = d.module("sin(A) + 1");
  DeviceId at = top;
  uint32_t levels = 0;
  std::string want = "sin(A) + 1";
  for (;; ++levels) {
    const DeviceId inner = d.child(at, "sin(A)");
    const Snapshot before = d.store.current();
    const auto e = ops::setMathEquation(d.doc(), ids, inner, "sin(A) + 1");
    if (!e.ok()) {
      CHECK(e.error().message.find("groups nest at most") != std::string::npos);
      CHECK(d.store.current() == before);
      break;
    }
    d.edit(e);
    want += " + 1";
    CHECK(d.text(top) == want);
    at = inner;
    REQUIRE(levels < 2 * kMaxGroupDepth);
  }
  MESSAGE("levels nested by hand before the refusal: " << levels << "; deepest block " << d.depthBelow(top) << " groups below the module");
  CHECK(d.depthBelow(top) == kMaxGroupDepth);  // (model.h: groups nest kMaxGroupDepth deep)
  CHECK(levels == kMaxGroupDepth - 2);         // (a typed equation is 2 deep; each equation typed into a module inside adds one)
  CHECK(mathCircuitEquation(d.doc(), top) == std::optional<std::string>(want));
  d.lowered();
}

// ---- MX.10: delays ----------------------------------------------------------------------------------------------------

TEST_CASE("MX.15 delay modules: X[-n] is ONE module `A[-n]` (a z1 for one sample, a delay_whole of n samples), shared; y "
          "reads the last module") {
  {
    const MathModules m = mathExprModules(parsed("A[-1] + A[-2]"));
    REQUIRE(m.nodes.size() == 3);
    CHECK(mathExprText(m.nodes[0].equation) == "A[-1]");
    CHECK(m.nodes[0].inputs == std::vector<MathOperand>{{false, 0}});
    CHECK(mathExprText(m.nodes[1].equation) == "A[-2]");
    CHECK(m.nodes[1].inputs == std::vector<MathOperand>{{false, 0}});  // (no chain: both read A)
    CHECK(mathExprText(m.nodes[2].equation) == "B + C");
    CHECK(mathExprCompile(m.nodes[0].equation).count("z1") == 1);
    CHECK(mathExprCompile(m.nodes[0].equation).atomCount() == 1);
    const MathProgram two = mathExprCompile(m.nodes[1].equation);
    CHECK(two.count("z1") == 0);
    CHECK(two.count("delay_whole") == 1);
  }
  {
    const MathModules m = mathExprModules(parsed("A[-1000] + A[-1000] * B"));  // (equal delays: one module)
    size_t delays = 0;
    for (const MathModule& x : m.nodes) delays += mathExprText(x.equation) == "A[-1000]" ? 1 : 0;
    CHECK(delays == 1);
  }
  {
    const MathModules m = mathExprModules(parsed("A * B + y[-1] * (1 - B)"));
    REQUIRE(m.nodes.size() == 5);
    size_t delays = 0;
    for (const MathModule& x : m.nodes) {
      if (mathExprText(x.equation) != "C[-1]") continue;
      ++delays;
      CHECK(x.inputs == std::vector<MathOperand>{{false, 0, true}});  // y: the last module's output
    }
    CHECK(delays == 1);
    CHECK(mathExprText(m.nodes.back().equation) == "C + D");
  }
  {
    const MathModules m = mathExprModules(parsed("y[-1]"));  // one delay module reading itself
    REQUIRE(m.nodes.size() == 1);
    CHECK(m.nodes[0].inputs == std::vector<MathOperand>{{false, 0, true}});
  }
  const MathModules d = mathExprModules(parsed("(C * A)[-2]"));
  REQUIRE(d.nodes.size() == 2);
  CHECK(mathExprText(d.nodes[0].equation) == "C * A");
  CHECK(mathExprText(d.nodes[1].equation) == "B[-2]");
}

TEST_CASE("MX.15 a long delay: A[-1000] is one module (one delay_whole, its time 1000 / sr), prints back; its n typed with "
          "its equation rewrites the equation around it (two-way); the cap refuses 65537; delays in a row past the cap "
          "print no equation") {
  Doc d;
  IdSource& ids = d.store.ids();
  const DeviceId g = d.module("A + 0.5 * y[-1000]");
  CHECK(d.text(g) == "A + 0.5 * y[-1000]");
  CHECK(mathCircuitEquation(d.doc(), g) == std::optional<std::string>("A + 0.5 * y[-1000]"));
  // The delay module: a leaf `B[-1000]`, one delay_whole (x from its A, time from a div of the constant 1000 by sr).
  DeviceId delay;
  for (const DeviceId c : d.info(g).roles.op)
    if (const std::optional<MathInfo> ci = mathInfo(d.doc(), c); ci && ci->equation == "B[-1000]") delay = c;
  REQUIRE(delay.valid());
  int whole = 0, z1 = 0;
  for (const DeviceId c : d.info(delay).roles.op) {
    whole += isAtomDevice(d.dev(c)) && atomDeviceName(d.dev(c)) == "delay_whole" ? 1 : 0;
    z1 += isAtomDevice(d.dev(c)) && atomDeviceName(d.dev(c)) == "z1" ? 1 : 0;
  }
  CHECK(whole == 1);
  CHECK(z1 == 0);
  // Its face (MX.18: a single operation, so the round one): z with −1000 raised; n is typed with its equation.
  const Panel& face = *d.dev(delay).panel;
  REQUIRE(mathPanelOp(face));
  const PanelElement* n = face.find(2);
  REQUIRE(n != nullptr);
  CHECK(n->kind == kMathEquationKind);
  CHECK(n->text(kMathOpField, "") == "z");
  CHECK(n->text(kMathOpAfterField, "") == "-1000");
  CHECK(n->text(kMathEquationField, "") == "B[-1000]");
  // Typing another n is the module's equation edit: the one around it follows (finishMath), one undo step.
  d.edit(ops::setMathEquation(d.doc(), ids, delay, "B[-250]"));
  CHECK(d.text(g) == "A + 0.5 * y[-250]");
  for (const WireState& s : wireStates(d.doc(), library())) CHECK(s.status != WireStatus::Delayed);  // (no automatic z1)
  REQUIRE(d.store.undo());
  CHECK(d.text(g) == "A + 0.5 * y[-1000]");
  // The cap.
  MathExprError err;
  CHECK_FALSE(parseMathExpr("A[-65537]", &err).has_value());
  CHECK(err.message.find("at most 65536") != std::string::npos);
  CHECK_FALSE(ops::setMathEquation(d.doc(), ids, g, "A[-65537]").ok());
  CHECK(parseMathExpr("A[-65536]").has_value());
  // Two delay modules in a row print as one delay of the sum — past the cap, no equation.
  const DeviceId row = d.module("A[-40000] + B");
  const DeviceId first = d.child(row, "A[-40000]");
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, first, "A[-30000]")); });
  CHECK(d.text(row) == "A[-30000] + B");
  const std::vector<Wire> old = d.cablesInto(first, kMainPort);  // (A's cable)
  REQUIRE(old.size() == 1);
  const DeviceId inner = d.module("A[-40000]");
  d.step([&] { d.edit(ops::setDeviceGroup(d.doc(), ids, &library(), inner, row)); });
  d.step([&] { d.wire(old[0].from, old[0].port, inner, kMainPort); });
  {
    const WireId gone[] = {old[0].id};
    d.step([&] { d.edit(ops::deleteWires(d.doc(), gone)); });
  }
  d.step([&] { d.wire(inner, kMainPort, first, kMainPort); });  // A → 40000 → 30000: two in a row
  CHECK(d.text(row).empty());
  CHECK(d.info(row).reason.find("longer than 65536") != std::string::npos);
}

TEST_CASE("MX.10 delays round trip: typed with delays and y, stored canonical, printed back from the circuit (y[-n] for "
          "the cable back); lowering puts no automatic z1 on a loop that holds a delay module; save / load") {
  const char* equations[] = {
      "A[-1]", "A[-3]", "A + A[-1]", "A[-1] * A[-2]", "(A * B)[-1]", "C*A*z^-1", "y[-1]", "y[-2] + A", "(A + y[-1])[-1]",
      "A * B + y[-1] * (1 - B)", "0.2 * A + 0.3 * A[-1] + 0.2 * A[-2] + 0.5 * y[-1] - 0.25 * y[-2]", "sin(A[-1]) + y[-1] * 0.5",
      "(A > y[-1]) * 2",
  };
  Doc d;
  std::vector<std::pair<DeviceId, std::string>> made;
  for (const char* text : equations) {
    CAPTURE(text);
    const DeviceId g = d.module(text);
    const std::string want = canon(text);
    CHECK(d.text(g) == want);
    CHECK(mathCircuitEquation(d.doc(), g) == std::optional<std::string>(want));
    // The delay modules: equation A[-n], one z1 atom (n = 1) or one delay_whole (MX.15), one per delay.
    const MathExpr e = parsed(want);
    size_t delays = 0;
    auto delayAtom = [&](DeviceId c) {
      return isAtomDevice(d.dev(c)) && (atomDeviceName(d.dev(c)) == "z1" || atomDeviceName(d.dev(c)) == "delay_whole") ? 1u : 0u;
    };
    for (const DeviceId c : d.info(g).roles.op) {
      const std::optional<MathInfo> ci = mathInfo(d.doc(), c);
      if (!ci) {
        delays += delayAtom(c);  // (a leaf: A[-n] itself)
        continue;
      }
      if (mathDelayLetter(*parseMathExpr(ci->equation)) < 0) continue;
      size_t in = 0;
      for (const DeviceId x : ci->roles.op) in += delayAtom(x);
      CHECK(in == 1);
      delays += in;
    }
    CHECK(delays == mathExprCompile(e).count("z1") + mathExprCompile(e).count("delay_whole"));
    made.emplace_back(g, want);
  }
  // No wire is delayed by lowering: every loop holds its z1.
  for (const WireState& s : wireStates(d.doc(), library())) {
    const Wire* w = findWire(d.doc(), s.id);
    REQUIRE(w != nullptr);
    CHECK(s.status == (normalOverridden(d.doc(), *w) ? WireStatus::Inactive : WireStatus::Lowered));
  }
  d.lowered();
  pq::Result<std::string> file = serializeProject(d.doc());
  REQUIRE(file.ok());
  pq::Result<LoadedProject> back = parseProject(*file);
  REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
  CHECK(*back->project == d.doc());
  for (const auto& [g, want] : made) CHECK(mathCircuitEquation(*back->project, g) == std::optional<std::string>(want));
}

TEST_CASE("MX.10 delays by hand: a delay module wired into a loop prints y[-1]; a delay-free loop prints the engine's "
          "automatic delay (BR17.F); "
          "taking the delay out and putting it back") {
  Doc d;
  IdSource& ids = d.store.ids();
  // (Off the main path: mono. On it the track's stereo reaches A and every atom runs per channel — two z1 a delay.)
  const DeviceId g = d.module("A + sin(B)");
  const DeviceId sum = d.child(g, "A + C"), sine = d.child(g, "sin(B)");
  {  // (its Out into the mixer: read, so scheduled)
    Wire w;
    w.from = g;
    w.port = std::string(kMainPort);
    w.mixer = d.track;
    d.edit(ops::connect(d.doc(), d.store.ids(), w));
  }
  const int base = scheduled(d)["z1"];  // (what the project schedules without a delay of ours)
  // A delay module (typed A[-1] at the top, a leaf: one z1) moved in.
  const DeviceId delay = d.module("A[-1]");
  d.step([&] { d.edit(ops::setDeviceGroup(d.doc(), ids, &library(), delay, g)); });
  CHECK(d.text(g) == "A + sin(B)");  // (Out does not read it yet)
  // The sum (what Out reads) into the delay, the delay into the sine instead of B: y[-1].
  d.step([&] { d.wire(sum, kMainPort, delay, kMainPort); });
  const std::vector<Wire> b = d.cablesInto(sine, kMainPort);
  REQUIRE(b.size() == 1);
  {
    const WireId gone[] = {b[0].id};
    d.step([&] { d.edit(ops::deleteWires(d.doc(), gone)); });
  }
  CHECK(d.text(g) == "A + sin(0)");
  WireId in;
  d.step([&] { in = d.wire(delay, kMainPort, sine, kMainPort); });
  CHECK(d.text(g) == "A + sin(y[-1])");
  // Lowered without an automatic z1: the loop holds the delay module's.
  for (const WireState& s : wireStates(d.doc(), library())) CHECK(s.status != WireStatus::Delayed);
  CHECK(scheduled(d)["z1"] == base + 1);
  // Typing what it prints rebuilds the same circuit.
  {
    const Snapshot before = d.store.current();
    d.edit(ops::setMathEquation(d.doc(), ids, g, d.text(g)));
    CHECK(d.text(g) == "A + sin(y[-1])");
    CHECK(scheduled(d)["z1"] == base + 1);
    REQUIRE(d.store.undo());
    CHECK(*d.store.current() == *before);
  }
  // The delay's cable taken: a loop without a delay of its own — lowering delays the wire that closes it by one sample,
  // and (BR17.F, ticket 2026-12-17_23-30-27) the face prints what plays: that cable read as y[-1].
  {
    const WireId gone[] = {in};
    d.step([&] { d.edit(ops::deleteWires(d.doc(), gone)); });
    CHECK(d.text(g) == "A + sin(0)");
    WireId back;
    d.step([&] { back = d.wire(sum, kMainPort, sine, kMainPort); });  // the sum straight back: delay-free
    CHECK(d.math(g).has_value());
    CHECK(d.text(g) == "A + sin(y[-1])");
    CHECK(d.info(g).reason.empty());
    size_t delayed = 0;
    for (const WireState& s : wireStates(d.doc(), library())) {
      delayed += s.status == WireStatus::Delayed ? 1 : 0;
      if (s.status == WireStatus::Delayed) CHECK(s.id == back);  // (the cable the face prints as y[-1])
    }
    CHECK(delayed == 1);  // (the engine's rule for a delay-free loop: one automatic z1)
    d.lowered();
    REQUIRE(d.store.undo());
    CHECK(d.text(g) == "A + sin(0)");
  }
}

// BR17.F (ticket 2026-12-17_23-30-27): a loop patched by hand between two modules inside — not through what Out reads,
// with no delay of its own — played (lowering delays the cable that closes it by one sample) but the face showed "?"
// ("a loop that does not run through Out"). It prints as a program now: the modules on the loop are lines, the delayed
// cable read [-1]; typing that text back builds the same loop with the delay explicit (no automatic one left).
TEST_CASE("BR17.F Math: a delay-free loop between modules inside prints as a program with the engine's automatic delay; "
          "typed back it plays the same loop with an explicit delay") {
  Doc d;
  IdSource& ids = d.store.ids();
  const DeviceId g = d.module("A * cos(X + C)");
  const DeviceId add = d.child(g, "X + C");
  CHECK(d.text(g) == "A * cos(X + C)");
  // A module moved in, fed by the sum, feeding the sum back (the ticket's 5152: A + B, its B the outer A).
  const DeviceId k = d.module("A + B");
  d.edit(ops::setDeviceGroup(d.doc(), ids, &library(), k, g));
  d.wire(add, kMainPort, k, kMainPort);
  d.wire(d.info(g).roles.sides[0].in, kMainPort, d.info(k).roles.sides[1].in, kMainPort);
  WireId back;
  d.step([&] { back = d.wire(k, kMainPort, add, kMainPort); });
  size_t delayed = 0;
  for (const WireState& st : wireStates(d.doc(), library()))
    if (st.status == WireStatus::Delayed) {
      ++delayed;
      CHECK(st.id == back);
    }
  CHECK(delayed == 1);
  const std::string printed = d.text(g);
  MESSAGE("the loop prints as:\n" << printed);
  CHECK(d.info(g).reason.empty());
  REQUIRE_FALSE(printed.empty());
  MathExprError err;
  const std::optional<MathScript> program = parseMathScript(printed, &err);
  REQUIRE_MESSAGE(program.has_value(), err.message);
  CHECK(program->lines.size() >= 2);
  CHECK(printed.find("[-1]") != std::string::npos);
  // Typed back: the same text, the delay a module of its own, no automatic one.
  d.edit(ops::setMathEquation(d.doc(), ids, g, printed));
  CHECK(d.text(g) == printed);
  for (const WireState& st : wireStates(d.doc(), library())) CHECK(st.status != WireStatus::Delayed);
}

TEST_CASE("MX.10 scheduled atoms: a delay module costs exactly one z1 / delay_whole (MX.15; PF.9: n z1 for a delay of n ≤ "
          "graph::kSmallDelayChain samples) and feedback no hidden atom — the one-pole and the biquad schedule what the "
          "one-module compile places") {
  struct Want {
    const char* text;
    Histogram atoms;
    int small = 0;  // PF.9: the samples of its one small delay_whole (optimise() schedules that many z1 for it)
  };
  // What the one-module compile places, with each of its `lines` delay lines of `n` samples written as n z1.
  auto chained = [](Histogram h, int lines, int n) {
    if (lines == 0) return h;
    h["delay_whole"] -= lines;
    if (h["delay_whole"] == 0) h.erase("delay_whole");
    h["z1"] += lines * n;
    return h;
  };
  const Want wants[] = {
      {"A * B + y[-1] * (1 - B)", {{"muladd", 1}, {"mul", 1}, {"sub", 1}, {"z1", 1}}},
      {"A[-1]", {{"z1", 1}}},
      {"A[-3]", {{"z1", 3}}, 3},
      {"A[-4]", {{"z1", 4}}, 4},
      {"A[-5]", {{"delay_whole", 1}}},
      {"A[-1000]", {{"delay_whole", 1}}},
      {"A + 0.5 * y[-100]", {{"muladd", 1}, {"delay_whole", 1}}},
      {"y[-1] + A", {{"add", 1}, {"z1", 1}}},
  };
  for (const Want& w : wants) {
    CAPTURE(w.text);
    const Histogram got = cost(w.text);
    CHECK_MESSAGE(got == w.atoms, shown(got));
    const Histogram one = chained(program(w.text), w.small != 0 ? 1 : 0, w.small);
    CHECK_MESSAGE(got == one, shown(got) << " vs the one-module compile " << shown(program(w.text)));
  }
  // The biquad: 2 z1 (A[-1], y[-1]) and 2 delays of two samples (A[-2], y[-2]: two z1 each, PF.9 — no ring, no kernel
  // call in the loop) and the arithmetic the one-module compile places.
  const char* biquad = "0.2 * A + 0.3 * A[-1] + 0.2 * A[-2] + 0.5 * y[-1] - 0.25 * y[-2]";
  const Histogram got = cost(biquad);
  MESSAGE("biquad scheduled: " << shown(got) << "; one-module compile: " << shown(program(biquad)));
  CHECK(got.at("z1") == 6);
  CHECK(got.count("delay_whole") == 0);
  CHECK(program(biquad).at("delay_whole") == 2);
  CHECK(got == chained(program(biquad), 2, 2));
}

// ---- MX.16: programs (several lines) ---------------------------------------------------------------------------------
namespace {
// The band-pass of bug 2026-12-08_20-51-34 as a program.
constexpr const char* kBandpassProgram =
    "W = 6.283185307179586 * A / sr\n"
    "alpha = sin(W) / (2 * Q)\n"
    "b1 = -2 * cos(W) / (1 + alpha)\n"
    "a2 = (1 - alpha) / (1 + alpha)\n"
    "ap = a2 * X + b1 * X[-1] + X[-2] - b1 * ap[-1] - a2 * ap[-2]\n"
    "X - ap";
// The child of `g` named `name`.
DeviceId named(const Doc& d, DeviceId g, std::string_view name) {
  DeviceId found;
  for (const DeviceId c : d.info(g).roles.op)
    if (d.dev(c).name == name) {
      CHECK_FALSE(found.valid());
      found = c;
    }
  REQUIRE_MESSAGE(found.valid(), std::string(name));
  return found;
}
bool hasElement(const Device& g, std::string_view kind) {
  return g.hasPanel() && std::any_of(g.panel->elements.begin(), g.panel->elements.end(), [&](const PanelElement& e) { return e.kind == kind; });
}
}  // namespace

TEST_CASE("MX.16 programs: a text of several lines is a container of one child Math module per line, named by its "
          "variable and cabled as the lines read each other; it prints back from its circuit as the text typed; one "
          "undo step; lowers") {
  Doc d;
  IdSource& ids = d.store.ids();
  const DeviceId g = test_blocks::addModule(d.store, d.track, "math", 0);
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, g, kBandpassProgram)); });
  CHECK(d.text(g) == std::string(kBandpassProgram));
  const std::optional<std::string> printed = mathCircuitEquation(d.doc(), g);
  REQUIRE(printed.has_value());
  CHECK(*printed == std::string(kBandpassProgram));
  const MathInfo gi = d.info(g);
  // The inputs: A, Q, X (W is a line; B went with the default equation).
  for (uint32_t l = 0; l < kMathLetters; ++l) CHECK(gi.roles.sides[l].valid() == (l == 0 || l == 'Q' - 'A' || l == 'X' - 'A'));
  CHECK(gi.roles.children);
  CHECK(gi.roles.op.size() == 6);
  const DeviceId w = named(d, g, "W"), alpha = named(d, g, "alpha"), b1 = named(d, g, "b1"), a2 = named(d, g, "a2"),
                 ap = named(d, g, "ap"), out = named(d, g, "out");
  CHECK(d.text(w) == "6.283185307179586 * A / sr");
  CHECK(d.text(alpha) == "sin(W) / (2 * Q)");
  CHECK(d.text(b1) == "-2 * cos(W) / (1 + A)");
  CHECK(d.text(a2) == "(1 - A) / (1 + A)");
  CHECK(d.text(ap) == "A * X + B * X[-1] + X[-2] - B * y[-1] - A * y[-2]");
  CHECK(d.text(out) == "X - A");
  for (const DeviceId c : gi.roles.op) CHECK(mathPanelCompact(*d.dev(c).panel));
  auto from = [&](DeviceId to) {
    const std::vector<Wire> x = d.cablesInto(to, kMainPort);
    REQUIRE(x.size() == 1);
    return x[0].from;
  };
  CHECK(from(w) == gi.roles.sides[0].in);                                  // A: the cutoff
  CHECK(from(d.info(alpha).roles.sides['W' - 'A'].in) == w);
  CHECK(from(alpha) == gi.roles.sides['Q' - 'A'].in);  // (BR17.F: Q, alpha's first letter, is its chain input)
  CHECK(from(b1) == alpha);                                                // alpha is b1's A
  CHECK(from(d.info(b1).roles.sides['W' - 'A'].in) == w);
  CHECK(from(a2) == alpha);
  // (BR17.F: a line's letters in letter order — A first: A through ap's and out's main inputs, X through its jack)
  CHECK(from(ap) == a2);
  CHECK(from(d.info(ap).roles.sides[1].in) == b1);
  CHECK(from(d.info(ap).roles.sides['X' - 'A'].in) == gi.roles.sides['X' - 'A'].in);
  CHECK(from(out) == ap);
  CHECK(from(d.info(out).roles.sides['X' - 'A'].in) == gi.roles.sides['X' - 'A'].in);
  {
    const std::vector<Wire> o = d.cablesInto(g, kGroupOutPort);
    REQUIRE(o.size() == 1);
    CHECK(o[0].from == out);
  }
  // The face: the program in the equation element, the circuit area, and (MX.17) the plot — its `equation` the program's
  // text (a line feeds back: no single expression; H is solved over the lines).
  CHECK(hasElement(d.dev(g), kCircuitKind));
  REQUIRE(hasElement(d.dev(g), kMathPlotKind));
  for (const PanelElement& e : d.dev(g).panel->elements)
    if (e.kind == kMathPlotKind) CHECK(e.text("equation", "") == std::string(kBandpassProgram));
  (void)d.lowered();
  // Typed again as printed: nothing changes. A one-line equation after it: the lines' modules go.
  d.edit(ops::setMathEquation(d.doc(), ids, g, *printed));
  CHECK(d.text(g) == std::string(kBandpassProgram));
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, g, "A * B")); });
  CHECK(d.text(g) == "A * B");
  CHECK_FALSE(d.info(g).roles.children);
  // Refused with the parser's message and place; nothing changes.
  const auto bad = ops::setMathEquation(d.doc(), ids, g, "u = A * 2\nfoo + u");
  REQUIRE_FALSE(bad.ok());
  CHECK(bad.error().message.find("'foo' is not defined") != std::string::npos);
  CHECK(d.text(g) == "A * B");
}

TEST_CASE("MX.16 programs printed from a circuit made by hand (bug 2026-12-08_20-51-34: \"a module inside feeds back on "
          "itself (y)\"): unnamed inner modules that feed back, or are circuits read in more than one place, are lines "
          "with made-up names; the text typed again is the same circuit's text") {
  Doc d;
  IdSource& ids = d.store.ids();
  const DeviceId g = d.module(kBandpassProgram, 0);
  // As a user builds it: every inner module is just "Math".
  for (const DeviceId c : d.info(g).roles.op) d.edit(ops::renameDevice(d.doc(), c, "Math"));
  const std::string byHand =
      "W = 6.283185307179586 * A / sr\n"                                          // every reader has it as W, and W is no input
      "m2 = sin(W) / (2 * Q)\n"                                        // its readers have it as A, an input's letter
      "B = -2 * cos(W) / (1 + m2)\n"
      "m4 = (1 - m2) / (1 + m2)\n"
      "m5 = m4 * X + B * X[-1] + X[-2] - B * m5[-1] - m4 * m5[-2]\n"   // feeds back on itself: a line
      "X - m5";
  CHECK(d.text(g) == byHand);
  CHECK(d.info(g).reason.empty());
  // Typed as printed: the lines' modules are named now; the text stays.
  d.edit(ops::setMathEquation(d.doc(), ids, g, byHand));
  CHECK(d.text(g) == byHand);
  CHECK(d.dev(named(d, g, "m5")).name == "m5");
  // A single-use circuit inside stays part of the text of what reads it (as before MX.16) …
  const DeviceId h = d.module("A * (1 - B) + sin(C)");
  const DeviceId one = d.child(h, "1 - B");
  d.edit(ops::setMathEquation(d.doc(), ids, one, "1 - B * B"));
  CHECK(d.text(h) == "A * (1 - B * B) + sin(C)");
  // … until it is named: then it is a line.
  d.step([&] { d.edit(ops::renameDevice(d.doc(), one, "inv")); });
  CHECK(d.text(h) == "inv = 1 - B * B\nA * inv + sin(C)");
  d.step([&] { d.edit(ops::renameDevice(d.doc(), one, "Math")); });
  CHECK(d.text(h) == "A * (1 - B * B) + sin(C)");
  // A name that is no usable variable (a space; a function's name): the letter its reader reads it by (BR22.C: that is one
  // no input has; it was the input B's, and the line a made-up m1).
  d.edit(ops::renameDevice(d.doc(), one, "my filter"));
  CHECK(d.text(h) == "D = 1 - B * B\nA * D + sin(C)");
  d.edit(ops::renameDevice(d.doc(), one, "sin"));
  CHECK(d.text(h) == "D = 1 - B * B\nA * D + sin(C)");
}

TEST_CASE("MX.16 programs: a feed-forward program's plot has its lines; lines that read each other delayed (the "
          "trapezoidal SVF: a loop across lines) lower and print back") {
  Doc d;
  IdSource& ids = d.store.ids();
  const DeviceId g = d.module("g = A * 2\ng + B[-1]", 0);
  CHECK(d.text(g) == "g = A * 2\ng + B[-1]");  // (BR21.C: names as typed)
  REQUIRE(hasElement(d.dev(g), kMathPlotKind));
  for (const PanelElement& e : d.dev(g).panel->elements)
    if (e.kind == kMathPlotKind) CHECK(e.text("equation", "") == "g = A * 2\ng + B[-1]");  // (the plot flattens it itself)
  const std::string svf =
      "G = tan(3.141592653589793 * A / sr)\n"
      "K = 1 / Q\n"
      "D = 1 / (1 + G * (G + K))\n"
      "v3 = X - s2[-1]\n"
      "v1 = D * (s1[-1] + G * v3)\n"
      "v2 = s2[-1] + G * v1\n"
      "s1 = 2 * v1 - s1[-1]\n"
      "s2 = 2 * v2 - s2[-1]\n"
      "v1";
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, g, svf)); });
  CHECK(d.text(g) == svf);
  (void)d.lowered();
  // The delay is in the reading line's module: v3's reads s2 through an A[-1] module of its own.
  const DeviceId v3 = named(d, g, "v3");
  CHECK(d.text(v3) == "X - S[-1]");
  // Save / load keeps the program.
  const auto file = serializeProject(d.doc());
  REQUIRE(file.ok());
  const auto loaded = parseProject(*file);
  REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error().message));
  CHECK(mathInfo(*loaded->project, g)->equation == svf);
  CHECK(mathCircuitEquation(*loaded->project, g) == std::optional<std::string>(svf));
}

// ---- MX.17: a new input by a cable (ops::addMathInput) ----------------------------------------------------------------
TEST_CASE("MX.17 addMathInput: the next free letter (never E, no input's, no line's) with its jack and typed value, "
          "cabled into an input inside; the text and the face follow in the one undo step; an input nothing reads "
          "stays until the text is typed again; refusals") {
  Doc d;
  IdSource& ids = d.store.ids();
  const DeviceId g = d.module("A * (1 - B) + sin(C)", 0);
  const DeviceId sine = d.child(g, "sin(C)"), one = d.child(g, "1 - B");
  CHECK(ops::mathFreeLetter(d.doc(), g) == std::optional<uint32_t>(3));
  uint32_t letter = 99;
  WireId cable;
  d.step([&] { cable = d.edit(ops::addMathInput(d.doc(), ids, g, sine, kMainPort, &letter)).wires.at(0); });
  CHECK(letter == 3);
  CHECK(d.text(g) == "A * (1 - B) + sin(C + D)");
  const MathInfo gi = d.info(g);
  REQUIRE(gi.roles.sides[3].valid());
  CHECK(valueBlockUnits(d.dev(gi.roles.sides[3].value)) == doctest::Approx(0.0));
  {
    // Its row on the face: the jack (element 10 + 3 * letter) bound to its side.
    bool jack = false;
    for (const PanelElement& e : d.dev(g).panel->elements) jack = jack || (e.id == 10 + 3 * 3 && e.kind == "jack");
    CHECK(jack);
  }
  (void)d.lowered();
  // The next: F (E is the constant), here into a side jack's module input.
  d.edit(ops::addMathInput(d.doc(), ids, g, one, kMainPort, &letter));
  CHECK(letter == 5);
  CHECK(d.text(g) == "A * (1 - (B + F)) + sin(C + D)");
  // A line's single-letter name is no free letter.
  const DeviceId p = d.module("C = A * 2\nC + B");
  CHECK(ops::mathFreeLetter(d.doc(), p) == std::optional<uint32_t>(3));
  // An input nothing reads any more (its cable taken away): it stays an input — until the text is typed again.
  d.cmd(RemoveWire{cable});
  CHECK(d.text(g) == "A * (1 - (B + F)) + sin(C)");
  CHECK(d.info(g).roles.sides[3].valid());
  d.edit(ops::setMathEquation(d.doc(), ids, g, "A * (1 - (B + F)) + sin(C) + 0"));
  CHECK_FALSE(d.info(g).roles.sides[3].valid());
  // Refused: a target outside the module; no Math module.
  const DeviceId other = d.module("A * B");
  CHECK_FALSE(ops::addMathInput(d.doc(), ids, g, other, kMainPort).ok());
  CHECK_FALSE(ops::addMathInput(d.doc(), ids, d.info(g).roles.sides[0].value, sine, kMainPort).ok());
}

// ---- MX.18: a single operation and its round face ----------------------------------------------------------------------

TEST_CASE("MX.18 mathSingleOp: one operation node whose operands are inputs or literals — the table") {
  struct Row {
    const char* text;
    const char* glyph;  // nullptr: not a single operation
    const char* before = "";
    const char* after = "";
    uint32_t inputs = 0;
  };
  const Row rows[] = {
      {"A * B", "*", "", "", 2},
      {"A + B", "+", "", "", 2},
      {"A - B", "-", "", "", 2},
      {"A / B", "/", "", "", 2},
      {"A * A", "*", "", "", 1},
      {"sin(A)", "sin", "", "", 1},
      {"tanh(A)", "tanh", "", "", 1},
      {"abs(A)", "abs", "", "", 1},
      {"min(A, B)", "min", "", "", 2},
      {"max(A, B, C)", "max", "", "", 3},
      {"A * 0.5", "*", "", "0.5", 1},
      {"0.5 * A", "*", "0.5", "", 1},
      {"A + 1", "+", "", "1", 1},
      {"1 - A", "-", "1", "", 1},
      {"1 / A", "/", "1", "", 1},
      {"A ^ 2", "^", "", "2", 1},
      {"2 ^ A", "^", "2", "", 1},
      {"A % 2", "mod", "", "2", 1},
      {"-A", "neg", "", "", 1},
      {"A < B", "<", "", "", 2},
      {"A >= 0.5", ">=", "", "0.5", 1},
      {"A == B", "==", "", "", 2},
      {"A != 0", "!=", "", "0", 1},
      {"clip(A, -1, 1)", "clip", "", "-1, 1", 1},
      {"A * -1", "*", "", "-1", 1},
      {"2 * 0.5 * A", "*", "2 * 0.5", "", 1},
      {"A[-1]", "z", "", "-1", 1},
      {"A[-4]", "z", "", "-4", 1},
      {"B[-1000]", "z", "", "-1000", 1},
      // Not one operation.
      {"A", nullptr},
      {"2", nullptr},
      {"2 * 0.5", nullptr},
      {"A * (1 - B)", nullptr},
      {"sin(2 * A)", nullptr},
      {"2 * A * 0.5", nullptr},  // (2 * A) * 0.5: an operation under the operation
      {"sin(A) + B", nullptr},
      {"A + B + C", nullptr},
      {"-sin(A)", nullptr},
      {"A[-1] + B", nullptr},
      {"A[-1][-1]", nullptr},  // (one delay of 2: of A — see below)
      {"y[-1]", nullptr},
      {"A + y[-1]", nullptr},
  };
  for (const Row& r : rows) {
    CAPTURE(r.text);
    const std::optional<MathExpr> e = parseMathExpr(r.text);
    REQUIRE(e.has_value());
    const std::optional<MathSingleOp> op = mathSingleOp(*e);
    if (std::string_view(r.text) == "A[-1][-1]") {  // a delay of a delay is one delay of the sum
      REQUIRE(op.has_value());
      CHECK(op->glyph == "z");
      CHECK(op->after == "-2");
      continue;
    }
    if (r.glyph == nullptr) {
      CHECK_FALSE(op.has_value());
      continue;
    }
    REQUIRE(op.has_value());
    CHECK(op->glyph == r.glyph);
    CHECK(op->before == r.before);
    CHECK(op->after == r.after);
    CHECK(op->inputs == r.inputs);
    // A single operation is never split into modules.
    CHECK(mathExprModules(*e).leaf());
  }
  CHECK_FALSE(mathSingleOp(MathExpr{}).has_value());
}

TEST_CASE("MX.18 the round face follows the equation both ways inside a Math module, in the edit's undo step; MX.18b: on a "
          "track a single operation is round too") {
  Doc d;
  IdSource& ids = d.store.ids();
  auto jacks = [&](DeviceId g) {
    size_t n = 0;
    for (const PanelElement& e : d.dev(g).panel->elements) n += e.kind == "jack" ? 1 : 0;
    return n;
  };
  auto has = [&](DeviceId g, std::string_view kind) {
    for (const PanelElement& e : d.dev(g).panel->elements)
      if (e.kind == kind) return true;
    return false;
  };
  // On a track (MX.18b, Q?-MX.18-a): one operation is the round face (no tap); typed to two, the full face; back: round.
  const DeviceId top = d.module("A * B", 0);
  CHECK(mathPanelOp(*d.dev(top).panel));
  CHECK(panelTaps(*d.dev(top).panel).empty());
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, top, "A * B + 1")); });
  CHECK_FALSE(mathPanelOp(*d.dev(top).panel));
  CHECK(panelTaps(*d.dev(top).panel).size() == 1);
  REQUIRE(d.store.undo());
  CHECK(mathPanelOp(*d.dev(top).panel));
  CHECK(d.text(top) == "A * B");
  // Inside a Math module: a single operation is the round face — the circle, the equation (with its glyph), the jacks.
  const DeviceId g = d.module("A * (1 - B)", 0);
  const DeviceId one = d.child(g, "A * C");
  REQUIRE(mathPanelOp(*d.dev(one).panel));
  CHECK(d.dev(one).panel->elements.size() == 5);  // circle, equation, Out, A, C
  CHECK(jacks(one) == 3);
  CHECK_FALSE(has(one, "scope"));
  CHECK_FALSE(has(one, std::string(kCircuitKind)));
  CHECK(d.dev(one).panel->height == kMathOpLabelH + kMathOpDiameter);  // (MX.24: the label strip over the circle)
  CHECK(d.dev(one).panel->width == kMathOpDiameter + 2.0f * kMathOpMargin);
  {
    const PanelElement* eq = d.dev(one).panel->find(2);
    REQUIRE(eq != nullptr);
    CHECK(eq->kind == kMathEquationKind);
    CHECK(eq->text(kMathOpField, "") == "*");
    CHECK(eq->text(kMathEquationField, "") == "A * C");
    CHECK(eq->bindings.size() == 3);  // the group, A's and C's typed values
  }
  // A constant operand: one jack, the constant on the element.
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, one, "A * 0.5")); });
  REQUIRE(mathPanelOp(*d.dev(one).panel));
  CHECK(jacks(one) == 2);
  CHECK(d.dev(one).panel->find(2)->text(kMathOpAfterField, "") == "0.5");
  // Something more: the compact face with its own circuit, in the same step; undo: round again.
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, one, "A * (1 - B)")); });
  CHECK_FALSE(mathPanelOp(*d.dev(one).panel));
  CHECK(mathPanelCompact(*d.dev(one).panel));
  CHECK(has(one, std::string(kCircuitKind)));
  REQUIRE(d.store.undo());
  CHECK(mathPanelOp(*d.dev(one).panel));
  CHECK(d.text(one) == "A * 0.5");
  REQUIRE(d.store.redo());
  CHECK_FALSE(mathPanelOp(*d.dev(one).panel));
  // Its children are single operations: round.
  for (const DeviceId c : d.info(one).roles.op) {
    CAPTURE(d.text(c));
    CHECK(mathPanelOp(*d.dev(c).panel));
  }
  // Back to one operation: round.
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, one, "sin(A)")); });
  CHECK(mathPanelOp(*d.dev(one).panel));
  CHECK(jacks(one) == 2);
  // More inputs than two: a larger circle, a jack each.
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, one, "max(A, B, C, D)")); });
  REQUIRE(mathPanelOp(*d.dev(one).panel));
  CHECK(jacks(one) == 5);
  CHECK(d.dev(one).panel->height == kMathOpLabelH + kMathOpDiameter + 2.0f * kMathOpPitch);
  // A delay module is one: z with its n.
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, one, "A[-7]")); });
  REQUIRE(mathPanelOp(*d.dev(one).panel));
  CHECK(d.dev(one).panel->find(2)->text(kMathOpField, "") == "z");
  CHECK(d.dev(one).panel->find(2)->text(kMathOpAfterField, "") == "-7");
  // Dragged out onto the track: round there too (MX.18b; the same face, no tap); back in: round.
  d.step([&] { d.edit(ops::setDeviceGroup(d.doc(), ids, &library(), one, DeviceId{})); });
  CHECK(mathPanelOp(*d.dev(one).panel));
  CHECK(panelTaps(*d.dev(one).panel).empty());
  CHECK(d.text(one) == "A[-7]");
  d.step([&] { d.edit(ops::setDeviceGroup(d.doc(), ids, &library(), one, g)); });
  CHECK(mathPanelOp(*d.dev(one).panel));
}

TEST_CASE("MX.23 the ticket's program: `y =` on a middle line feeds Out, the lines after it read y; it prints back from "
          "its circuit as typed; no more atoms than the hand-expanded line; lowers") {
  Doc d;
  IdSource& ids = d.store.ids();
  auto atomsIn = [&](DeviceId g) {
    size_t n = 0;
    for (const Device* x : groupMembersDeep(findDevice(d.doc(), g).track->devices, g)) n += isAtomDevice(*x) ? 1 : 0;
    return n;
  };
  const DeviceId g = test_blocks::addModule(d.store, d.track, "math", 0);
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, g, "w = 2 * 3.14159 * a / b\ny = (a*x + a*x[-1] + a*y[-1]) * w")); });
  // (BR21.C: as typed — lower-case names and inputs stay so, also printed back from the circuit)
  const std::string typed = "w = 2 * 3.14159 * a / b\n(a * x + a * x[-1] + a * y[-1]) * w";  // (y = as the last line: bare)
  CHECK(d.text(g) == typed);
  CHECK(mathCircuitEquation(d.doc(), g) == std::optional<std::string>(typed));
  const MathInfo gi = d.info(g);
  for (uint32_t l = 0; l < kMathLetters; ++l) CHECK(gi.roles.sides[l].valid() == (l == 0 || l == 1 || l == 'X' - 'A'));
  const size_t program = atomsIn(g);
  (void)d.lowered();
  const DeviceId h = test_blocks::addModule(d.store, d.track, "math", 1);
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, h, "(A * X + A * X[-1] + A * y[-1]) * (2 * 3.14159 * A / B)")); });
  CHECK(program <= atomsIn(h));
  MESSAGE("ticket program atoms " << program << ", hand-expanded line " << atomsIn(h));
  // y above a line that reads it: Out is the y line's child; printed back in place.
  const std::string mid = "G = A * 2\ny = G + S[-1]\nS = y * 0.5";
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, g, mid)); });
  CHECK(d.text(g) == mid);
  CHECK(mathCircuitEquation(d.doc(), g) == std::optional<std::string>(mid));
  const std::vector<Wire> o = d.cablesInto(g, kGroupOutPort);
  REQUIRE(o.size() == 1);
  CHECK(d.text(o[0].from) == "G + S[-1]");
  (void)d.lowered();
}

TEST_CASE("MX.24 a single operation opened (setMathOpen): the full face with its circuit area — the operation one child "
          "module inside — and the collapse control, wherever it is; one undo step; saved; closed: round again, its atom "
          "back; the plot's zoom is a field") {
  Doc d;
  IdSource& ids = d.store.ids();
  auto has = [&](DeviceId g, std::string_view kind) {
    for (const PanelElement& e : d.dev(g).panel->elements)
      if (e.kind == kind) return true;
    return false;
  };
  auto field = [&](DeviceId g, std::string_view kind, std::string_view name) {
    for (const PanelElement& e : d.dev(g).panel->elements)
      if (e.kind == kind) return e.text(name, "");
    return std::string_view();
  };
  const DeviceId one = d.module("A * B", 0);
  REQUIRE(mathPanelOp(*d.dev(one).panel));
  REQUIRE(d.info(one).roles.op.size() == 1);
  CHECK_FALSE(d.info(one).roles.children);  // (its mul atom)
  d.step([&] { d.edit(ops::setMathOpen(d.doc(), ids, one, true)); });
  CHECK_FALSE(mathPanelOp(*d.dev(one).panel));
  CHECK_FALSE(mathPanelCompact(*d.dev(one).panel));
  CHECK(has(one, std::string(kCircuitKind)));  // the operation inside, in the area
  CHECK(has(one, "scope"));
  CHECK(has(one, std::string(kMathPlotKind)));
  CHECK(field(one, kMathEquationKind, kMathCollapseField) == "on");
  CHECK(panelTaps(*d.dev(one).panel).size() == 1);
  // Inside: one child Math module, round, holding the operation (the area draws modules' faces, not atom blocks).
  REQUIRE(d.info(one).roles.op.size() == 1);
  CHECK(d.info(one).roles.children);
  CHECK(d.text(d.info(one).roles.op[0]) == "A * B");
  CHECK(mathPanelOp(*d.dev(d.info(one).roles.op[0]).panel));
  CHECK(d.text(one) == "A * B");
  CHECK(mathCircuitEquation(d.doc(), one) == std::optional<std::string>("A * B"));
  // Saved and loaded: still open.
  {
    pq::Result<std::string> text = serializeProject(d.doc());
    REQUIRE(text.ok());
    pq::Result<LoadedProject> back = parseProject(*text);
    REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
    CHECK(*back->project == d.doc());
  }
  (void)d.lowered();
  // Typed to two operations: the ordinary full face (no collapse); back to one: still open.
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, one, "A * B + 1")); });
  CHECK(field(one, kMathEquationKind, kMathCollapseField).empty());
  d.step([&] { d.edit(ops::setMathEquation(d.doc(), ids, one, "A - B")); });
  CHECK_FALSE(mathPanelOp(*d.dev(one).panel));
  CHECK(field(one, kMathEquationKind, kMathCollapseField) == "on");
  // The plot's zoom: a field of the plot element while not 0.
  d.step([&] { d.edit(ops::setDeviceSetting(d.doc(), one, std::string(kMathPlotZoomSetting), 2.0)); });
  {
    double zoom = 0.0;
    for (const PanelElement& e : d.dev(one).panel->elements)
      if (e.kind == kMathPlotKind) zoom = e.number(kMathPlotZoomField, 0.0);
    CHECK(zoom == 2.0);
  }
  {
    const auto bad = ops::setDeviceSetting(d.doc(), one, std::string(kMathPlotZoomSetting), 0.5);  // (whole steps only)
    CHECK((!bad.ok() || !d.store.dispatch(bad->command).ok()));
  }
  // Closed: round again, its atom back.
  d.step([&] { d.edit(ops::setMathOpen(d.doc(), ids, one, false)); });
  CHECK(mathPanelOp(*d.dev(one).panel));
  CHECK(panelTaps(*d.dev(one).panel).empty());
  CHECK_FALSE(d.info(one).roles.children);
  CHECK(d.text(one) == "A - B");
  // Inside a Math module too: open → the full face there (not the compact one).
  const DeviceId g = d.module("A * (1 - B)", 1);
  const DeviceId inner = d.child(g, "1 - B");
  REQUIRE(mathPanelOp(*d.dev(inner).panel));
  d.step([&] { d.edit(ops::setMathOpen(d.doc(), ids, inner, true)); });
  CHECK_FALSE(mathPanelOp(*d.dev(inner).panel));
  CHECK_FALSE(mathPanelCompact(*d.dev(inner).panel));
  CHECK(d.text(g) == "A * (1 - B)");
  (void)d.lowered();
}

// document-13: the face wrote the program out as one expression (k reads per line over n lines: k^n), which hung the app.
TEST_CASE("MX.16 programs: lines that read earlier ones several times make their panel at once, their text as typed; a "
          "circuit whose equation would be too long to write says so") {
  Doc d;
  std::string text = "l1 = A * A + A / 3";
  for (int i = 2; i <= 12; ++i) {
    const std::string p = "l" + std::to_string(i - 1);
    text += "\nl" + std::to_string(i) + " = " + p + " * " + p + " + " + p + " / 3";
  }
  text += "\nl12 * 0.5";
  const DeviceId g = d.module(text);
  CHECK(d.text(g) == text);
  size_t size = 0;
  for (const PanelElement& e : d.dev(g).panel->elements) {
    size += e.text("equation", "").size() + e.text(kMathEquationField, "").size();
    if (e.kind == kMathPlotKind) CHECK(e.text("equation", "") == text);
  }
  CHECK(size < 4 * text.size());
  CHECK(hasElement(d.dev(g), kMathPlotKind));
  // What the plot element does with that text: one pass over the shared nodes per point.
  MathExprError err;
  const std::optional<MathScript> s = parseMathScript(text, &err);
  REQUIRE(s.has_value());
  const std::optional<MathExpr> flat = mathScriptFlatten(*s);
  REQUIRE(flat.has_value());
  const MathPlotSetup setup = mathPlotSetup(*flat);
  REQUIRE(setup.mode == MathPlotMode::Static);
  std::vector<MathPlotPoint> points;
  mathPlotStatic(*flat, setup, {}, 0.0, 256, points);
  CHECK(points.size() >= 256);
  // The same doubling by hand: single operations that are no lines (just "Math"), each read twice by the next.
  std::string sums = "l1 = A + A";
  for (int i = 2; i <= 40; ++i) {
    const std::string p = "l" + std::to_string(i - 1);
    sums += "\nl" + std::to_string(i) + " = " + p + " + " + p;
  }
  const DeviceId h = d.module(sums + "\nl40 + A");
  for (const DeviceId c : d.info(h).roles.op) d.edit(ops::renameDevice(d.doc(), c, "Math"));
  CHECK(d.text(h).empty());
  CHECK(d.info(h).reason == "too long to write out as an equation");
}
