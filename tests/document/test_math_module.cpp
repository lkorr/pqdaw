// MX.6 (docs/plans/MX.md "MX.6"; pq/document/modules.h "the Math module"; edit_ops.h setMathEquation):
//   group       its sides by letter (child group + value, the value the jack's normal), Tolerance, the equation's text
//               on the panel, the panel's one trace tap (A, B, Out), every wire lowered, spawned through `module:math`
//   equation    setMathEquation is one undo step that round-trips save / load; every template and function lowers and
//               places exactly the compiled program's atoms; a bad text or a non-Math group is refused
//   letters     a new letter adds its side, a letter no longer used loses its side and its cables, surviving letters
//               keep ids, values, cables; undo restores all; the face grows with the letters
//   trace tap   the lowering gives the trace element one signal_tap requested under traceTapPath (one resource)
#include <doctest/doctest.h>

#include <algorithm>
#include <set>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/change_set.h"
#include "pq/document/commands.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_math.h"
#include "pq/document/lower.h"
#include "pq/document/math_expr.h"
#include "pq/document/model.h"
#include "pq/document/panel.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "pq/dsp/curve.h"
#include "pq/graph/atoms.h"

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

struct Doc {
  DocumentStore store;
  TrackId track;
  Doc() { track = edit(ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0); }
  const Project& doc() const { return *store.current(); }
  ops::Edit edit(const pq::Result<ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    return *e;
  }
  // `e` as one undo step: undo gives back the project before, redo the one after, which saves and loads as itself.
  ops::Edit step(const pq::Result<ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    const Snapshot before = store.current();
    const size_t cursor = store.history().cursor();
    REQUIRE(store.dispatch(e->command).ok());
    CHECK(store.history().cursor() == cursor + 1);
    const Snapshot after = store.current();
    REQUIRE(store.undo());
    CHECK(*store.current() == *before);
    REQUIRE(store.redo());
    CHECK(*store.current() == *after);
    pq::Result<std::string> text = serializeProject(doc());
    REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
    pq::Result<LoadedProject> back = parseProject(*text);
    REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
    CHECK(*back->project == doc());
    return *e;
  }
  MathInfo info(DeviceId g) const {
    const std::optional<MathInfo> m = mathInfo(doc(), g);
    REQUIRE(m.has_value());
    return *m;
  }
  const Device& dev(DeviceId d) const { return *findDevice(doc(), d).device; }
  LoweredProject lowered(bool taps = false) const {
    LowerOptions lo;
    lo.library = &library().library();
    lo.devices = &library();
    lo.clipSlotOf = [](TrackId) { return 0u; };
    if (taps) lo.metaSlotOf = [](DeviceId, std::string_view, uint32_t) { return 7u; };
    auto low = lower(doc(), lo);
    REQUIRE_MESSAGE(low.ok(), (low.ok() ? std::string() : low.error().message));
    return std::move(*low);
  }
};

}  // namespace

TEST_CASE("MX.6 Math group: sides by letter, the stored equation, the panel's one trace tap, spawned by `module:math`, every wire lowered") {
  Doc d;
  const ModuleInfo* m = findModule("math");
  REQUIRE(m != nullptr);
  CHECK(m->kind == ModuleKind::Math);
  CHECK(m->name == "Math");
  CHECK(moduleEngineType(ModuleKind::Math).empty());
  const DeviceId g = test_blocks::addModule(d.store, d.track, "math", 0);
  {
    // MX.24 / BR17.F: spawned as the identity `X` (it passes its input), on the full face: no atom, X's side only, one tap.
    const MathInfo fresh = d.info(g);
    constexpr uint32_t kX = 'X' - 'A';
    CHECK(fresh.equation == kMathDefaultEquation);
    CHECK(fresh.equation == "X");
    REQUIRE(fresh.roles.sides[kX].valid());
    for (uint32_t l = 0; l < kMathLetters; ++l) CHECK(fresh.roles.sides[l].valid() == (l == kX));
    CHECK(valueBlockUnits(d.dev(fresh.roles.sides[kX].value)) == doctest::Approx(0.0).epsilon(1e-12));
    REQUIRE(d.dev(g).hasPanel());
    CHECK_FALSE(mathPanelOp(*d.dev(g).panel));
    CHECK(panelTaps(*d.dev(g).panel).size() == 1);
    d.lowered();
  }
  d.edit(ops::setMathEquation(d.doc(), d.store.ids(), g, "A * B"));
  const MathInfo mi = d.info(g);
  CHECK(mi.equation == "A * B");
  CHECK(d.dev(g).name == "Math");
  const MathSide a = mi.roles.sides[0], b = mi.roles.sides[1];
  REQUIRE(a.valid());
  REQUIRE(b.valid());
  for (uint32_t l = 2; l < kMathLetters; ++l) CHECK_FALSE(mi.roles.sides[l].valid());
  for (const MathSide& s : {a, b}) {
    CHECK(d.dev(s.in).group == g);
    CHECK(d.dev(s.value).group == g);  // MX.5: the sides' normals sit in the Math group
    // (a letter an equation adds starts at 0)
    CHECK(valueBlockUnits(d.dev(s.value)) == doctest::Approx(0.0).epsilon(1e-12));
    // MX.5: each value is its side's NORMAL (a normal cable into the child group's main input), no add atom.
    const auto n = std::find_if(wiresOf(d.doc()).begin(), wiresOf(d.doc()).end(), [&](const Wire& w) { return w.from == s.value; });
    REQUIRE(n != wiresOf(d.doc()).end());
    CHECK(n->normal);
    CHECK(n->to == s.in);
    CHECK(n->param == kMainPort);
  }
  CHECK(d.dev(a.in).name == "A");
  CHECK(d.dev(b.value).name == "B");
  CHECK(mathRole(d.dev(a.in)) == 1);
  CHECK(mathRole(d.dev(a.value)) == 1);
  CHECK(mathRole(d.dev(b.in)) == 2);
  CHECK(mathRole(d.dev(mi.roles.tolerance)) == kMathToleranceRole);
  CHECK(mathRole(d.dev(g)) == 0);
  CHECK(d.dev(mi.roles.tolerance).group == g);
  CHECK(valueBlockUnits(d.dev(mi.roles.tolerance)) == doctest::Approx(kMathDefaultTolerance).epsilon(1e-9));
  // A is the chain input: the group's In terminal feeds A's jack; B's jack has only its normal.
  CHECK(std::count_if(wiresOf(d.doc()).begin(), wiresOf(d.doc()).end(), [&](const Wire& w) { return w.from == g && w.to == a.in; }) == 1);
  CHECK(std::count_if(wiresOf(d.doc()).begin(), wiresOf(d.doc()).end(), [&](const Wire& w) { return w.to == b.in && w.from != b.in; }) == 1);
  REQUIRE(mi.roles.op.size() == 1);  // A * B: one mul atom
  CHECK(atomDeviceName(d.dev(mi.roles.op[0])) == "mul");
  // The panel: its bindings inside the group. MX.18b: A * B is one operation — the round face, on the track too: no
  // scope, so no tap.
  REQUIRE(d.dev(g).hasPanel());
  CHECK(checkPanel(*d.dev(g).panel).ok());
  CHECK(bindingsProblem(findDevice(d.doc(), g).track->devices, g, *d.dev(g).panel) == "");
  CHECK(mathPanelOp(*d.dev(g).panel));
  CHECK(panelTaps(*d.dev(g).panel).empty());
  // Two operations: the full face, its one tap — the trace of A, B and the group's Out (the sides kept).
  d.edit(ops::setMathEquation(d.doc(), d.store.ids(), g, "A * B + 1"));
  REQUIRE(d.info(g).roles.sides[0].in == a.in);
  REQUIRE(d.info(g).roles.sides[1].in == b.in);
  CHECK(checkPanel(*d.dev(g).panel).ok());
  CHECK(bindingsProblem(findDevice(d.doc(), g).track->devices, g, *d.dev(g).panel) == "");
  const std::vector<PanelTap> taps = panelTaps(*d.dev(g).panel);
  REQUIRE(taps.size() == 1);
  CHECK(taps[0].device == a.in);
  REQUIRE(taps[0].traces.size() == 2);
  CHECK(taps[0].traces[0].first == b.in);
  CHECK(taps[0].traces[1].first == g);
  CHECK(traceTapPath(taps[0]).rfind("#trace:y|", 0) == 0);
  // Every wire lowers, but a normal another cable replaces (A's: the module sits on the track, so its In is fed) is
  // Inactive — the document's rule and the lowering's agree.
  for (const WireState& s : wireStates(d.doc(), library())) {
    const Wire* w = findWire(d.doc(), s.id);
    REQUIRE(w != nullptr);
    CHECK(s.status == (normalOverridden(d.doc(), *w) ? WireStatus::Inactive : WireStatus::Lowered));
  }
  d.lowered();
  // mathBlocks with an equation and typed values: the sides it names, their values, the canonical text.
  IdSource ids;
  MathRoles r;
  MathOptions o;
  o.equation = "c*(1-x) + q";
  o.values = {{'C', 0.5}, {'x', -2.0}};
  const BlockSet set = mathBlocks(ids, o, &r);
  for (uint32_t l = 0; l < kMathLetters; ++l) CHECK(r.sides[l].valid() == (l == 2 || l == 16 || l == 23));
  for (const DevicePtr& x : set.devices) {
    if (x->id == r.sides[2].value) CHECK(valueBlockUnits(*x) == doctest::Approx(0.5).epsilon(1e-9));
    if (x->id == r.sides[23].value) CHECK(valueBlockUnits(*x) == doctest::Approx(-2.0).epsilon(1e-9));
    if (x->id == r.sides[16].value) CHECK(valueBlockUnits(*x) == doctest::Approx(0.0).epsilon(1e-12));
    if (x->id == r.group) {
      REQUIRE(x->hasPanel());
      bool found = false;
      for (const PanelElement& e : x->panel->elements)
        if (e.kind == kMathEquationKind) {
          found = true;
          CHECK(e.text(kMathEquationField, "") == "c * (1 - x) + q");  // (BR21.C: as typed)
        }
      CHECK(found);
    }
  }
  // BR17.F (modules.h "ORDER"): a fresh module's letters in letter order — C, Q, X — so C is the first port: the one
  // wire from the group's In goes into C's side.
  CHECK(mathLetterOrder(r) == std::vector<uint32_t>{2u, 'Q' - 'A', 'X' - 'A'});
  for (const Wire& w : set.wires)
    if (w.from == r.group && w.port == kGroupInPort) CHECK(w.to == r.sides[2].in);
  CHECK(std::count_if(set.wires.begin(), set.wires.end(), [&](const Wire& w) { return w.from == r.group && w.port == kGroupInPort; }) == 1);
  o.equation = "A +";  // one that does not parse: the default (MX.24 / BR17.F: `X`)
  const BlockSet def = mathBlocks(ids, o, &r);
  CHECK(r.sides[23].valid());
  CHECK_FALSE(r.sides[0].valid());
  CHECK_FALSE(r.sides[1].valid());
  CHECK(r.op.empty());
}

TEST_CASE("MX.6 setMathEquation: one undo step, save / load round trip; Tolerance, surviving letters and the outside wires "
          "stay; every template and function lowers; refusals") {
  Doc d;
  const DeviceId g = test_blocks::addModule(d.store, d.track, "math", 0);
  d.edit(ops::setMathEquation(d.doc(), d.store.ids(), g, "A * B"));  // (MX.24: spawned as `A`)
  const MathInfo before = d.info(g);
  // Outside wires: a value block into B's input, A's value block driven by another, the Out into a free VCA.
  const DeviceId src = d.edit(ops::addDevice(d.doc(), d.store.ids(), d.track, std::string(kValueDevice), DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  d.edit(ops::connectWire(d.doc(), d.store.ids(), src, std::string(kValueOutput), before.roles.sides[1].in, std::string(kMainPort)));
  d.edit(ops::connectWire(d.doc(), d.store.ids(), src, std::string(kValueOutput), before.roles.sides[0].value, std::string(kValueParam)));
  const DeviceId vca = test_blocks::addModule(d.store, d.track, "vca", ops::kOffPath);
  d.edit(ops::connectWire(d.doc(), d.store.ids(), g, std::string(kMainPort), vca, std::string(kMainPort)));
  const auto outside = [&] {
    std::vector<WireId> w;
    for (const Wire& x : wiresOf(d.doc()))
      if (x.from == src || (x.from == g && x.to == vca)) w.push_back(x.id);
    std::sort(w.begin(), w.end());
    return w;
  };
  const std::vector<WireId> kept = outside();
  REQUIRE(kept.size() == 3);

  const ops::Edit e = d.step(ops::setMathEquation(d.doc(), d.store.ids(), g, "hypot(a,b)"));
  CHECK(d.store.lastChanges().structural());
  MathInfo after = d.info(g);
  CHECK(after.equation == "hypot(a, b)");  // (BR21.C: as typed, never capitalised)
  CHECK(after.roles.sides[0].in == before.roles.sides[0].in);
  CHECK(after.roles.sides[1].in == before.roles.sides[1].in);
  CHECK(after.roles.sides[0].value == before.roles.sides[0].value);
  CHECK(after.roles.sides[1].value == before.roles.sides[1].value);
  CHECK(after.roles.tolerance == before.roles.tolerance);
  CHECK(findDevice(d.doc(), before.roles.op[0]).device == nullptr);  // the old mul atom is gone
  std::vector<DeviceId> fresh = after.roles.op, made = e.devices;
  std::sort(fresh.begin(), fresh.end());
  std::sort(made.begin(), made.end());
  CHECK(fresh == made);
  CHECK(outside() == kept);
  // hypot = sqrt(muladd(A, A, B · B)): three atoms.
  std::multiset<std::string> atoms;
  for (const DeviceId x : after.roles.op) atoms.insert(std::string(atomDeviceName(d.dev(x))));
  CHECK(atoms == std::multiset<std::string>{"mul", "muladd", "sqrt"});
  // Undo restores the old equation exactly (step() checked the whole project).
  REQUIRE(d.store.undo());
  CHECK(d.info(g).equation == "A * B");
  REQUIRE(d.store.redo());

  // Every template and every function: set in one step, lowered with every wire; the blocks placed are the program's.
  std::vector<std::string> equations;
  for (const MathTemplate& t : mathTemplates()) equations.emplace_back(t.equation);
  for (const MathFunction& f : mathFunctions()) {
    std::string call = std::string(f.name) + "(";
    for (uint8_t i = 0; i < f.minArgs; ++i) call += (i ? ", " : "") + std::string(1, static_cast<char>('A' + i));
    equations.push_back(call + ")");
  }
  for (const char* s : {"A * (1 - B)", "A / 2", "A * (B > 0.5)", "if(A == B, 1, -1)", "A ^ 3 + 2B", "(A > B) and not (A == B)", "7", "A"}) equations.emplace_back(s);
  bool intact = true;  // until an equation drops A or B (its side and the cables into it go)
  for (const std::string& text : equations) {
    CAPTURE(text);
    d.edit(ops::setMathEquation(d.doc(), d.store.ids(), g, text));
    const MathInfo mi = d.info(g);
    const std::optional<MathExpr> expr = parseMathExpr(text);
    REQUIRE(expr.has_value());
    CHECK(mi.equation == mathExprText(*expr));
    for (uint32_t l = 0; l < kMathLetters; ++l) CHECK(mi.roles.sides[l].valid() == expr->uses(l));
    // MX.9: a leaf (at most one operation) places the compiled program's atoms; anything larger one child Math
    // module per operation (tests/document/test_math_circuit.cpp).
    const MathModules modules = mathExprModules(*expr);
    size_t blocks = 0, groups = 0;
    for (const DeviceId x : mi.roles.op) {
      blocks += isAtomDevice(d.dev(x)) ? 1 : 0;
      groups += isGroupDevice(d.dev(x)) ? 1 : 0;
    }
    CHECK(blocks == (modules.leaf() ? mathExprCompile(*expr).atomCount() : 0));
    CHECK(groups == (modules.leaf() ? 0 : modules.nodes.size()));
    CHECK(checkPanel(*d.dev(g).panel).ok());
    CHECK(bindingsProblem(findDevice(d.doc(), g).track->devices, g, *d.dev(g).panel) == "");
    // MX.18b: one operation is the round face (no scopes, no tap) on the track too; more, the full face and its one tap.
    const bool round = mathSingleOp(*expr).has_value() && modules.leaf();
    CHECK(mathPanelOp(*d.dev(g).panel) == round);
    CHECK(panelTaps(*d.dev(g).panel).size() == (round ? 0u : 1u));
    intact = intact && expr->uses(0) && expr->uses(1);
    if (intact) CHECK(outside() == kept);
    CHECK(std::count_if(wiresOf(d.doc()).begin(), wiresOf(d.doc()).end(), [&](const Wire& w) { return w.from == g && w.to == vca; }) == 1);
    for (const WireState& s : wireStates(d.doc(), library())) {
      const Wire* w = findWire(d.doc(), s.id);
      REQUIRE(w != nullptr);
      CHECK(s.status == (normalOverridden(d.doc(), *w) ? WireStatus::Inactive : WireStatus::Lowered));
    }
    d.lowered();
  }
  // Refusals: a text that does not parse (the parser's message and position), a block that is no Math module.
  const Snapshot was = d.store.current();
  auto bad = ops::setMathEquation(d.doc(), d.store.ids(), g, "A + (B");
  REQUIRE_FALSE(bad.ok());
  CHECK(bad.error().message.find("')' expected") != std::string::npos);
  CHECK(bad.error().message.find("(at 7)") != std::string::npos);
  CHECK_FALSE(ops::setMathEquation(d.doc(), d.store.ids(), g, "AB").ok());
  CHECK_FALSE(ops::setMathEquation(d.doc(), d.store.ids(), g, "").ok());
  CHECK_FALSE(ops::setMathEquation(d.doc(), d.store.ids(), vca, "A + B").ok());
  CHECK(d.store.current() == was);
  // A hand-edited circuit (an extra block inside) is rebuilt by setting an equation again: the stored text is what the
  // face shows.
  const DeviceId extra = d.edit(ops::addDevice(d.doc(), d.store.ids(), d.track, std::string(kAtomDevicePrefix) + "neg", DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  REQUIRE(d.store.dispatch(SetDeviceGroup{extra, g}).ok());
  const std::vector<DeviceId> edited = d.info(g).roles.op;
  CHECK(std::count(edited.begin(), edited.end(), extra) == 1);
  d.step(ops::setMathEquation(d.doc(), d.store.ids(), g, "A + B"));
  CHECK(findDevice(d.doc(), extra).device == nullptr);
  CHECK(d.info(g).roles.op.size() == 1);
}

TEST_CASE("MX.6 letters: a new letter adds its side; a letter no longer used loses its side and the cables into it — the "
          "same undo step; surviving letters keep ids, values, cables and Depth cables; undo restores all") {
  Doc d;
  const DeviceId g = test_blocks::addModule(d.store, d.track, "math", 0);
  d.edit(ops::setMathEquation(d.doc(), d.store.ids(), g, "A * B"));  // (MX.24: spawned as `A`)
  const MathInfo ab = d.info(g);
  const MathSide a = ab.roles.sides[0], b = ab.roles.sides[1];
  // B typed 0.25; a cable into B's jack, a Depth cable into B's value, a Depth cable into A's value.
  const pq::dsp::Curve& curve = *d.dev(b.value).curve(kValueParam);
  d.edit(ops::setDeviceParam(d.doc(), b.value, std::string(kValueParam), pq::dsp::curvePosition(curve, pq::dsp::curveOutput(curve, 0.25), 0.5)));
  const DeviceId src = d.edit(ops::addDevice(d.doc(), d.store.ids(), d.track, std::string(kValueDevice), DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  d.edit(ops::connectWire(d.doc(), d.store.ids(), src, std::string(kValueOutput), b.in, std::string(kMainPort)));
  d.edit(ops::connectWire(d.doc(), d.store.ids(), src, std::string(kValueOutput), b.value, std::string(kValueParam)));
  d.edit(ops::connectWire(d.doc(), d.store.ids(), src, std::string(kValueOutput), a.value, std::string(kValueParam)));
  auto wiresFrom = [&](DeviceId from) {
    std::vector<WireId> w;
    for (const Wire& x : wiresOf(d.doc()))
      if (x.from == from) w.push_back(x.id);
    std::sort(w.begin(), w.end());
    return w;
  };
  auto wiresInto = [&](DeviceId to) {
    std::vector<WireId> w;
    for (const Wire& x : wiresOf(d.doc()))
      if (x.to == to && x.from != to) w.push_back(x.id);  // (not a child group's own In -> Out)
    std::sort(w.begin(), w.end());
    return w;
  };
  const std::vector<WireId> srcWires = wiresFrom(src), intoB = wiresInto(b.in), intoBValue = wiresInto(b.value), intoA = wiresInto(a.in);
  REQUIRE(srcWires.size() == 3);
  REQUIRE(intoB.size() == 2);  // the normal and the cable

  // + C: A and B untouched (ids, B's value, every cable), C a fresh side at 0 with its normal.
  d.step(ops::setMathEquation(d.doc(), d.store.ids(), g, "A*(1-B) + C"));
  MathInfo abc = d.info(g);
  CHECK(abc.equation == "A * (1 - B) + C");
  CHECK(abc.roles.sides[0].in == a.in);
  CHECK(abc.roles.sides[0].value == a.value);
  CHECK(abc.roles.sides[1].in == b.in);
  CHECK(abc.roles.sides[1].value == b.value);
  CHECK(valueBlockUnits(d.dev(b.value)) == doctest::Approx(0.25).epsilon(1e-6));
  CHECK(wiresFrom(src) == srcWires);
  CHECK(wiresInto(b.in) == intoB);
  CHECK(wiresInto(b.value) == intoBValue);
  CHECK(wiresInto(a.in) == intoA);
  const MathSide c = abc.roles.sides[2];
  REQUIRE(c.valid());
  CHECK(d.dev(c.in).name == "C");
  CHECK(mathRole(d.dev(c.value)) == 3);
  CHECK(valueBlockUnits(d.dev(c.value)) == doctest::Approx(0.0).epsilon(1e-12));
  const std::vector<WireId> intoC = wiresInto(c.in);
  REQUIRE(intoC.size() == 1);
  CHECK(findWire(d.doc(), intoC[0])->normal);
  // The panel grew a row: C's jack (its child group's main input) and its number box.
  auto binds = [&](DeviceId dev, BindingKind kind) {
    size_t n = 0;
    for (const PanelElement& e : d.dev(g).panel->elements)
      for (const Binding& x : e.bindings) n += x.device == dev && x.kind == kind ? 1 : 0;
    return n;
  };
  CHECK(binds(c.in, BindingKind::Input) == 1);
  CHECK(binds(c.value, BindingKind::Control) == 1);
  CHECK(binds(g, BindingKind::Input) == 1);  // A's jack: the group's main input
  CHECK(binds(b.in, BindingKind::Input) == 1);
  const float tall = d.dev(g).panel->height;

  // − B: its side is gone with the cable and the Depth cable into it; A and C stay; one step, undo restores all.
  const Snapshot withB = d.store.current();
  d.step(ops::setMathEquation(d.doc(), d.store.ids(), g, "A + C"));
  MathInfo ac = d.info(g);
  CHECK_FALSE(ac.roles.sides[1].valid());
  CHECK(findDevice(d.doc(), b.in).device == nullptr);
  CHECK(findDevice(d.doc(), b.value).device == nullptr);
  CHECK(wiresFrom(src).size() == 1);  // only the Depth cable into A's value is left
  CHECK(ac.roles.sides[0].in == a.in);
  CHECK(ac.roles.sides[2].in == c.in);
  CHECK(ac.roles.sides[2].value == c.value);
  CHECK(wiresInto(a.in) == intoA);
  CHECK(binds(b.in, BindingKind::Input) == 0);
  // (MX.18b: A + C — one operation — is the round face, its two jacks on the circle; the rows of the full face went with
  // the circuit)
  CHECK(mathPanelOp(*d.dev(g).panel));
  CHECK(d.dev(g).panel->height == kMathOpLabelH + kMathOpDiameter);  // (MX.24: the label strip)
  CHECK(d.dev(g).panel->height < tall);
  REQUIRE(d.store.undo());
  CHECK(*d.store.current() == *withB);
  CHECK(wiresFrom(src) == srcWires);
  CHECK(valueBlockUnits(d.dev(b.value)) == doctest::Approx(0.25).epsilon(1e-6));
  REQUIRE(d.store.redo());

  // − A (BR17.F): C, the letter left, is the first port (the group's In into its side, its jack the main input); + A
  // again: a fresh side, appended — C stays first (the wire from In stays on C's side).
  d.step(ops::setMathEquation(d.doc(), d.store.ids(), g, "C * 2"));
  CHECK_FALSE(d.info(g).roles.sides[0].valid());
  CHECK(std::count_if(wiresOf(d.doc()).begin(), wiresOf(d.doc()).end(), [&](const Wire& w) { return w.from == g && w.port == kGroupInPort; }) == 1);
  CHECK(std::count_if(wiresOf(d.doc()).begin(), wiresOf(d.doc()).end(), [&](const Wire& w) { return w.from == g && w.port == kGroupInPort && w.to == c.in; }) == 1);
  CHECK(binds(g, BindingKind::Input) == 1);
  d.step(ops::setMathEquation(d.doc(), d.store.ids(), g, "A * C"));
  const MathSide a2 = d.info(g).roles.sides[0];
  REQUIRE(a2.valid());
  CHECK(a2.in != a.in);
  CHECK(std::count_if(wiresOf(d.doc()).begin(), wiresOf(d.doc()).end(), [&](const Wire& w) { return w.from == g && w.port == kGroupInPort && w.to == c.in; }) == 1);
  CHECK(mathLetterOrder(d.info(g).roles) == std::vector<uint32_t>{2u, 0u});
  CHECK(std::count_if(wiresOf(d.doc()).begin(), wiresOf(d.doc()).end(), [&](const Wire& w) { return w.from == g && w.port == kGroupInPort; }) == 1);
  CHECK(d.info(g).roles.sides[2].in == c.in);

  // Many letters: the face grows with them; every jack and box bound; a constant equation has none.
  d.step(ops::setMathEquation(d.doc(), d.store.ids(), g, "a+b+c+d+f+g+h+i"));  // (not e: Euler's number, MX.8)
  CHECK(d.dev(g).panel->height > tall);
  CHECK(checkPanel(*d.dev(g).panel).ok());
  const MathInfo many = d.info(g);
  for (uint32_t l = 0; l < 9; ++l) {
    if (l == 4) continue;
    REQUIRE(many.roles.sides[l].valid());
    CHECK(binds(many.roles.sides[l].value, BindingKind::Control) == 1);
  }
  CHECK(many.roles.sides[2].in == c.in);
  d.lowered();
  d.step(ops::setMathEquation(d.doc(), d.store.ids(), g, "1 + 1"));
  const MathInfo none = d.info(g);
  for (uint32_t l = 0; l < kMathLetters; ++l) CHECK_FALSE(none.roles.sides[l].valid());
  CHECK(none.equation == "1 + 1");
  CHECK(panelTaps(*d.dev(g).panel).size() == 1);
  d.lowered();
  // Tolerance is on the face only while the equation reads it.
  auto toleranceShown = [&] { return binds(d.info(g).roles.tolerance, BindingKind::Control) == 1; };
  CHECK_FALSE(toleranceShown());
  // (MX.18b: A == B alone is one operation — the round face, which shows no Tolerance; a compare in a larger equation
  // has the full face.)
  d.step(ops::setMathEquation(d.doc(), d.store.ids(), g, "A == B"));
  CHECK(mathPanelOp(*d.dev(g).panel));
  CHECK_FALSE(toleranceShown());
  d.step(ops::setMathEquation(d.doc(), d.store.ids(), g, "(A == B) and (B > 0)"));
  CHECK_FALSE(mathPanelOp(*d.dev(g).panel));
  CHECK(toleranceShown());
  CHECK(d.info(g).roles.tolerance == ab.roles.tolerance);
  // The scope draws a gate while the equation gives one.
  auto scale = [&] {
    for (const PanelElement& e : d.dev(g).panel->elements)
      if (e.kind == "scope") return std::string(e.text("scale", ""));
    return std::string();
  };
  CHECK(scale() == "gate");
  d.step(ops::setMathEquation(d.doc(), d.store.ids(), g, "A * (A == B)"));
  CHECK(scale() == "auto");
  CHECK(toleranceShown());
}

TEST_CASE("MX.2 trace tap: the lowering gives the trace element one signal_tap under traceTapPath") {
  Doc d;
  const DeviceId g = test_blocks::addModule(d.store, d.track, "math", 0);
  // (MX.18b: the fresh A * B is round, with no tap; two operations have the full face and its tap)
  d.edit(ops::setMathEquation(d.doc(), d.store.ids(), g, "A * (1 - B)"));
  const MathInfo mi = d.info(g);
  const LoweredProject low = d.lowered(true);
  std::vector<std::string> paths;
  for (const LoweredProject::MetaResource& r : low.metaResources)
    if (r.device == mi.roles.sides[0].in) paths.push_back(r.path);
  REQUIRE(paths.size() == 1);
  const std::vector<PanelTap> taps = panelTaps(*d.dev(g).panel);
  REQUIRE(taps.size() == 1);
  CHECK(paths[0] == traceTapPath(taps[0]));
  CHECK(paths[0] == "#trace:y|" + std::to_string(mi.roles.sides[1].in.value) + ":y|" + std::to_string(g.value) + ":y");
  size_t sinks = 0;
  for (const auto& lp : low.patches)
    for (pq::graph::NodeIndex n = 0; n < lp->patch.nodeCount(); ++n)
      if (lp->patch.node(n).kind == pq::graph::NodeKind::Atom && pq::graph::atomSignature(lp->patch.node(n).atom).name == "signal_tap") ++sinks;
  CHECK(sinks == 1);
}

// BR21.D (ticket 2026-12-21_07-53-32): the LFO's plot gets a VOICE tap of each of its two signals where they run per
// voice (inside an instrument group), so it can draw one trace per voice instead of their sum; elsewhere none.
TEST_CASE("BR21.D plot voice taps: an LFO in an instrument group gets a voice tap of its plot's x and y; off a voice "
          "context, none") {
  Doc d;
  const PanelElement* plot = nullptr;
  auto voiceTaps = [&](DeviceId lfo) {
    plot = nullptr;
    for (const PanelElement& e : d.dev(lfo).panel->elements)
      if (e.kind == "plot") plot = &e;
    REQUIRE(plot != nullptr);
    REQUIRE(plot->binding(1) != nullptr);
    std::vector<std::string> out;
    for (const LoweredProject::MetaResource& r : d.lowered(true).metaResources)
      if (r.request.kind == pq::meta::ResourceKind::VoiceTap) {
        for (size_t slot = 0; slot < 2; ++slot)
          if (r.device == plot->binding(slot)->device && r.path == tapPath(ElementTap::Voice, plot->binding(slot)->name))
            out.push_back(r.path);
      }
    return out;
  };
  // Off any voice context (an audio track's block): the plot's trace tap only.
  const DeviceId plain = test_blocks::addModule(d.store, d.track, "lfo", ops::kOffPath);
  CHECK(voiceTaps(plain).empty());
  // Inside a MIDI track's instrument group: one voice tap each for x (Wave's In) and y (the output).
  const TrackId midi = d.edit(ops::createTrack(d.doc(), d.store.ids(), TrackKind::Midi, {}, "Keys")).tracks.at(0);
  DeviceId group;
  for (const DevicePtr& dv : findTrackPtr(d.doc(), midi)->devices)
    if (isGroupDevice(*dv) && !dv->group.valid() && !group.valid()) group = dv->id;
  REQUIRE(group.valid());
  const DeviceId voiced = test_blocks::addModule(d.store, midi, "lfo", ops::kOffPath);
  d.edit(ops::setDeviceGroup(d.doc(), d.store.ids(), &library(), voiced, group));
  REQUIRE(findDevice(d.doc(), voiced).device->group == group);
  CHECK(voiceTaps(voiced).size() == 2);
}

TEST_CASE("MX.11 the circuit area: a face of several operations has one (slot 0 the group, the letters' sides and values "
          "and Tolerance left out), on the full face and the compact one; one operation has none") {
  auto area = [](const Panel& p) -> const PanelElement* {
    for (const PanelElement& e : p.elements)
      if (e.kind == kCircuitKind) return &e;
    return nullptr;
  };
  for (const bool compact : {false, true}) {
    IdSource ids;
    MathOptions o;
    o.compact = compact;
    o.equation = "A * (1 - B) + sin(C)";
    MathRoles r;
    const BlockSet set = mathBlocks(ids, o, &r);
    const Device* g = nullptr;
    for (const DevicePtr& d : set.devices)
      if (d->id == r.group) g = d.get();
    REQUIRE(g != nullptr);
    REQUIRE(g->hasPanel());
    CHECK(checkPanel(*g->panel).ok());
    CHECK(mathPanelCompact(*g->panel) == compact);
    const PanelElement* e = area(*g->panel);
    REQUIRE(e != nullptr);
    CHECK(e->id == kMathCircuitId);
    CHECK(e->h == (compact ? kMathCompactCircuitH : kMathCircuitH));
    CHECK(e->x >= 0.0f);
    CHECK(e->x + e->w <= g->panel->width);
    CHECK(e->y + e->h <= g->panel->height);
    REQUIRE(e->binding(0) != nullptr);
    CHECK(e->binding(0)->kind == BindingKind::Data);
    CHECK(e->binding(0)->device == r.group);
    std::vector<DeviceId> left;
    for (size_t s = 1; s < e->bindings.size(); ++s) left.push_back(e->bindings[s].device);
    for (const uint32_t l : {0u, 1u, 2u}) {
      CHECK(std::count(left.begin(), left.end(), r.sides[l].in) == 1);
      CHECK(std::count(left.begin(), left.end(), r.sides[l].value) == 1);
    }
    CHECK(std::count(left.begin(), left.end(), r.tolerance) == 1);
    // The child modules (the circuit) are not left out.
    for (const DeviceId op : r.op) CHECK(std::count(left.begin(), left.end(), op) == 0);
    // One operation: no area (and the face as before).
    IdSource ids2;
    o.equation = "A * B";
    MathRoles r2;
    const BlockSet leaf = mathBlocks(ids2, o, &r2);
    for (const DevicePtr& d : leaf.devices)
      if (d->id == r2.group) CHECK(area(*d->panel) == nullptr);
  }
}

// BR17.F (ticket 2026-12-17_19-08-54 + the user's amendment 2026-12-18): the default letter is X; the letters are a
// user-ordered list whose first is the module's first port; a renamed letter keeps its place, typed value and cables; a
// new letter goes last; setMathOrder reorders (the cables follow their letters).
TEST_CASE("BR17.F Math: a new module is X; letters keep their order (renamed in place, new ones last); reordering moves "
          "the first port and the cables follow their letters; undo restores") {
  constexpr uint32_t kX = 'X' - 'A';
  auto into = [](const Project& p, DeviceId to, std::string_view param) {
    std::vector<DeviceId> from;
    for (const Wire& w : wiresOf(p))
      if (w.to == to && w.param == param && !w.normal && !w.fromNoteSource()) from.push_back(w.from);
    return from;
  };
  Doc d;
  const DeviceId g = test_blocks::addModule(d.store, d.track, "math", ops::kOffPath);
  CHECK(d.info(g).equation == "X");
  REQUIRE(d.info(g).roles.sides[kX].valid());
  CHECK(mathChainLetter(d.info(g).roles) == kX);
  const DeviceId xIn = d.info(g).roles.sides[kX].in, xValue = d.info(g).roles.sides[kX].value;
  CHECK(into(d.doc(), xIn, kMainPort) == std::vector<DeviceId>{g});  // the group's In
  // A cable into the module's first port (the X jack), X typed 0.5.
  const DeviceId src = d.edit(ops::addDevice(d.doc(), d.store.ids(), d.track, std::string(kValueDevice), DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  const WireId cable = d.edit(ops::connectWire(d.doc(), d.store.ids(), src, std::string(kValueOutput), g, std::string(kMainPort))).wires.at(0);
  const pq::dsp::Curve& curve = *d.dev(xValue).curve(kValueParam);
  d.edit(ops::setDeviceParam(d.doc(), xValue, std::string(kValueParam), pq::dsp::curvePosition(curve, pq::dsp::curveOutput(curve, 0.5), 0.5)));
  const double typed = d.dev(xValue).param(kValueParam)->value;

  // X → B: the same side under the new letter, in its place (first); the cable still feeds it.
  d.step(ops::setMathEquation(d.doc(), d.store.ids(), g, "tanh(B)"));
  {
    const MathInfo m = d.info(g);
    CHECK(m.equation == "tanh(B)");
    CHECK_FALSE(m.roles.sides[kX].valid());
    CHECK(m.roles.sides[1].in == xIn);
    CHECK(m.roles.sides[1].value == xValue);
    CHECK(d.dev(xIn).name == "B");
    CHECK(d.dev(xValue).name == "B");
    CHECK(d.dev(xValue).param(kValueParam)->value == typed);
    CHECK(mathChainLetter(m.roles) == 1u);
    CHECK(findWire(d.doc(), cable) != nullptr);
    CHECK(into(d.doc(), g, kMainPort) == std::vector<DeviceId>{src});
    CHECK(into(d.doc(), xIn, kMainPort) == std::vector<DeviceId>{g});
    CHECK(bindingsProblem(findTrackPtr(d.doc(), d.track)->devices, g, *d.dev(g).panel) == "");
  }
  // A second letter (last) with its own jack cable: B * C; then C → X: renamed in its place (second) — B stays first,
  // each cable stays with its letter.
  d.step(ops::setMathEquation(d.doc(), d.store.ids(), g, "B * C"));
  CHECK(mathLetterOrder(d.info(g).roles) == std::vector<uint32_t>{1u, 2u});
  const DeviceId cIn = d.info(g).roles.sides[2].in;
  const DeviceId src2 = d.edit(ops::addDevice(d.doc(), d.store.ids(), d.track, std::string(kValueDevice), DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  d.edit(ops::connectWire(d.doc(), d.store.ids(), src2, std::string(kValueOutput), cIn, std::string(kMainPort)));
  d.step(ops::setMathEquation(d.doc(), d.store.ids(), g, "B * X"));
  {
    const MathInfo m = d.info(g);
    CHECK(m.equation == "B * X");
    CHECK(m.roles.sides[kX].in == cIn);  // renamed, not rebuilt
    CHECK(mathLetterOrder(m.roles) == std::vector<uint32_t>{1u, kX});
    CHECK(into(d.doc(), g, kMainPort) == std::vector<DeviceId>{src});    // B's cable: the first port
    CHECK(into(d.doc(), cIn, kMainPort) == std::vector<DeviceId>{src2});  // X's cable: X's jack
  }
  // Reordered (the face's drag): X first — its cable is in the first port now, B's in B's jack; the face's rows follow.
  {
    const std::vector<uint32_t> xb{kX, 1u};
    d.step(ops::setMathOrder(d.doc(), d.store.ids(), g, xb));
    const MathInfo m = d.info(g);
    CHECK(mathLetterOrder(m.roles) == xb);
    CHECK(mathChainLetter(m.roles) == kX);
    CHECK(into(d.doc(), g, kMainPort) == std::vector<DeviceId>{src2});
    CHECK(into(d.doc(), cIn, kMainPort) == std::vector<DeviceId>{g});    // the In wire, nothing else
    CHECK(into(d.doc(), xIn, kMainPort) == std::vector<DeviceId>{src});  // B's cable: B's jack
    CHECK(bindingsProblem(findTrackPtr(d.doc(), d.track)->devices, g, *d.dev(g).panel) == "");
    CHECK(ops::setMathOrder(d.doc(), d.store.ids(), g, xb)->empty());  // the same order: nothing
    const std::vector<uint32_t> wrong{kX, 2u};
    CHECK_FALSE(ops::setMathOrder(d.doc(), d.store.ids(), g, wrong).ok());
  }
  // Two letters changed at once is no rename: the old sides go with their cables, nothing dangles.
  d.step(ops::setMathEquation(d.doc(), d.store.ids(), g, "C + D"));
  {
    const MathInfo m = d.info(g);
    CHECK(findDevice(d.doc(), cIn).device == nullptr);
    CHECK(findDevice(d.doc(), xIn).device == nullptr);
    CHECK(mathChainLetter(m.roles) == 2u);
    for (const Wire& w : wiresOf(d.doc())) {
      CHECK(w.to != cIn);
      CHECK(w.to != xIn);
    }
    // (the cable left in the first port now feeds C, the module's first letter)
    CHECK(into(d.doc(), g, kMainPort) == std::vector<DeviceId>{src2});
    CHECK(into(d.doc(), m.roles.sides[2].in, kMainPort) == std::vector<DeviceId>{g});
  }
  // The user's example: X with A added — A goes last; X removed — A is first; X added again — appended, A stays first.
  d.edit(ops::setMathEquation(d.doc(), d.store.ids(), g, "X"));
  d.edit(ops::setMathEquation(d.doc(), d.store.ids(), g, "X * A"));
  CHECK(mathLetterOrder(d.info(g).roles) == std::vector<uint32_t>{kX, 0u});
  d.edit(ops::setMathEquation(d.doc(), d.store.ids(), g, "A"));
  CHECK(mathChainLetter(d.info(g).roles) == 0u);
  d.edit(ops::setMathEquation(d.doc(), d.store.ids(), g, "A + X"));
  CHECK(mathLetterOrder(d.info(g).roles) == std::vector<uint32_t>{0u, kX});
  // A new input by cable: in an X module the next letters are Y, Z; it goes last.
  d.edit(ops::setMathEquation(d.doc(), d.store.ids(), g, "X"));
  CHECK(ops::mathFreeLetter(d.doc(), g) == kX + 1);
  d.edit(ops::setMathEquation(d.doc(), d.store.ids(), g, "C + D"));
  CHECK(ops::mathFreeLetter(d.doc(), g) == 0u);
}

