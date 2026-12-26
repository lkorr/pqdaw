// GU.1 (docs/plans/GU.md "Curves"; SPEC §15 2026-11-06 "built GUIs"): the document side of control curves — the curve a
// declaration gives (graph::declaredCurve; the knob curve menus' presets over it), a device's own curves (model.h
// ControlCurve: SetParamCurve keeps the knob position — the sound follows —, one undo step, Structural only when the
// class changes, the file, the checks), the wire laws a curve decides (an Add wire adds in position on a curved control,
// in units on a linear one: dB on a dB gain).
// GU.11: the controls are a native engine's (the Envelope: attack / decay curved, Exp0 in seconds; sustain / amount
// linear); the declared-curve cases read declarations of a small patch of their own (the retired EQ Eight's and
// Utility's params).
#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_imager.h"
#include "pq/document/lower.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "pq/graph/parse.h"
#include "../support/blocks.h"
#include "../project_text.h"

using namespace pq::doc;
using pq::Result;
namespace dsp = pq::dsp;

namespace {

std::string stdlibDir() { return std::string(PQ_TEST_DATA_DIR) + "/../stdlib"; }

DeviceLibrary& library() {
  static std::unique_ptr<DeviceLibrary> lib = [] {
    auto r = loadDeviceLibrary(stdlibDir());
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

// Declarations of the kinds the declared-curve cases need: an exponential cutoff in Hz, a dB gain, a stepped param, a
// bool (the retired EQ Eight's and Utility's).
const pq::graph::ParamDecl& declOf(const char* param) {
  static const pq::graph::PatchFile file = [] {
    auto f = pq::graph::parse("patch decls {\n"
                              "  param freq1 = 30Hz [10Hz..22kHz] @unit(Hz) @curve(exp) @label(\"1 Freq\")\n"
                              "  param gain1 = 0dB [-15dB..15dB] @unit(dB) @label(\"1 Gain\")\n"
                              "  param chan = 0 [0..3] @steps(4) @label(\"Channel Mode\")\n"
                              "  param mono = false @label(\"Mono\")\n"
                              "}\n",
                              "decls.pqp");
    REQUIRE_MESSAGE(f.ok(), (f.ok() ? std::string() : f.error().message));
    return std::move(*f);
  }();
  const pq::graph::ParamDecl* d = findAnyParamDecl(file.patches.at(0), param);
  REQUIRE(d != nullptr);
  return *d;
}

// The Envelope engine's declaration of `param` (what the library plays for a "meta:envelope" block).
const pq::graph::ParamDecl& envDecl(const char* param) {
  const DevicePtr env = makeDevice(DeviceId{1}, "meta:envelope", DeviceKind::AudioEffect);
  const pq::graph::Patch* p = library().patchOf(*env);
  REQUIRE(p != nullptr);
  const pq::graph::ParamDecl* d = findParamDecl(*p, param);
  REQUIRE(d != nullptr);
  return *d;
}

// A MIDI track: its instrument a Wavetable engine in an instrument group (inst; test_blocks::addEngineInstrument: no
// knob curves, so the project may be relabelled as an older schema), an oscillator off the path as the modulation
// source (osc, a Wavetable engine: its `out`) and an Envelope engine after the instrument (env: the curves under test).
struct Doc {
  DocumentStore store;
  TrackId keys;
  DeviceId inst, osc, env;
  Doc() {
    store.setDeviceLibrary(&library());
    auto t = ops::createTrack(*store.current(), store.ids(), TrackKind::Midi, {}, "Keys");
    REQUIRE(t.ok());
    REQUIRE(store.dispatch(t->command).ok());
    keys = t->tracks.at(0);
    inst = test_blocks::addEngineInstrument(store, keys, "wavetable", library());
    auto o = ops::addMetaDevice(*store.current(), store.ids(), keys, "wavetable", ops::kOffPath);
    REQUIRE(o.ok());
    REQUIRE(store.dispatch(o->command).ok());
    osc = o->devices.at(0);
    env = test_blocks::appendEngineAfter(store, keys, "envelope");
  }
  WireId run(const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    return e->wires.empty() ? WireId{} : e->wires.at(0);
  }
  // The oscillator's `out` into `param` of the Envelope (an Add wire).
  WireId lfoInto(const char* param) { return run(ops::connectWire(doc(), store.ids(), osc, "out", env, param)); }
  const Project& doc() const { return *store.current(); }
};

LoweredProject lowerDoc(const Project& p) {
  LowerOptions o;
  o.library = &library().library();
  o.devices = &library();
  o.slotOf = [](TrackId) { return 0u; };
  auto r = lower(p, o);
  REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
  return std::move(*r);
}

const ModulationTap* tapOf(const LoweredProject& l, DeviceId device, std::string_view param) {
  for (const ModulationTap& t : l.taps)
    if (t.device == device && t.param == param) return &t;
  return nullptr;
}

using Domain = ModulationTap::Domain;

}  // namespace

TEST_CASE("control curves: the declared curves, the presets each can take, every preset round-trips") {
  const dsp::Curve cutoff = declaredCurve(declOf("freq1"));  // 10 Hz … 22 kHz @curve(exp)
  const dsp::Curve gain = declaredCurve(declOf("gain1"));    // −15 … +15 dB (gains)
  CHECK(cutoff.preset == dsp::CurvePreset::Octave);
  CHECK(cutoff.unit == dsp::CurveUnit::Hz);
  CHECK(gain.preset == dsp::CurvePreset::Linear);
  CHECK(gain.output == dsp::CurveOutput::DbToGain);
  CHECK(gain.min == doctest::Approx(-15.0).epsilon(1e-12));
  CHECK_FALSE(addsInUnits(cutoff));  // curved: an Add wire adds in position
  CHECK(addsInUnits(gain));          // linear in dB: an Add wire adds dB
  const std::vector<dsp::CurvePreset> cp = curvePresets(cutoff), gp = curvePresets(gain);
  CHECK(cp.size() == 4);
  CHECK(std::find(gp.begin(), gp.end(), dsp::CurvePreset::Octave) == gp.end());  // equal ratios of dB mean nothing
  CHECK(std::find(gp.begin(), gp.end(), dsp::CurvePreset::Exponential) != gp.end());
  CHECK(curveWithPreset(cutoff, dsp::CurvePreset::Octave) == cutoff);  // the declared preset is the declared curve
  CHECK(addsInUnits(curveWithPreset(cutoff, dsp::CurvePreset::Linear)));
  CHECK_FALSE(addsInUnits(curveWithPreset(gain, dsp::CurvePreset::Logarithmic)));
  // Every preset maps [0, 1] onto the whole range monotonically, and back (gains in their DSP units).
  for (const dsp::Curve& d : {cutoff, gain})
    for (const dsp::CurvePreset c : curvePresets(d)) {
      const dsp::Curve t = curveWithPreset(d, c);
      CHECK(dsp::evalCurveUnits(t, 0.0) == doctest::Approx(d.min));
      CHECK(dsp::evalCurveUnits(t, 1.0) == doctest::Approx(d.max));
      double prev = -1e300;
      for (int i = 0; i <= 20; ++i) {
        const double p = i / 20.0, v = dsp::evalCurve(t, p);
        CHECK(v >= prev);
        prev = v;
        CHECK(dsp::curvePosition(t, v, 0.5) == doctest::Approx(p).epsilon(1e-9));
      }
    }
  // Exponential is fine at the low end (half the travel reaches less than the middle), Logarithmic at the high end.
  const double mid = 0.5 * (cutoff.min + cutoff.max);
  CHECK(dsp::evalCurve(curveWithPreset(cutoff, dsp::CurvePreset::Exponential), 0.5) < mid);
  CHECK(dsp::evalCurve(curveWithPreset(cutoff, dsp::CurvePreset::Logarithmic), 0.5) > mid);
  CHECK(dsp::evalCurve(curveWithPreset(cutoff, dsp::CurvePreset::Linear), 0.5) == doctest::Approx(mid));
  // A dB gain bent in dB: the middle of the travel is below 0 dB on Exponential.
  CHECK(dsp::evalCurve(curveWithPreset(gain, dsp::CurvePreset::Exponential), 0.5) < 1.0);
  // A stepped param has no curve to choose (and steps by 1).
  const dsp::Curve chan = declaredCurve(declOf("chan"));
  CHECK(chan.step == 1.0);
  CHECK(curvePresets(chan).empty());
  // A bool is a stepped 0 … 1.
  const dsp::Curve mono = declaredCurve(declOf("mono"));
  CHECK(dsp::evalCurve(mono, 1.0) == 1.0);
  CHECK(dsp::evalCurve(mono, 0.0) == 0.0);
  // A native engine's controls: the Envelope's attack is curved (Exp0, in seconds), its sustain linear.
  CHECK(declaredCurve(envDecl("attack")).preset == dsp::CurvePreset::Exp0);
  CHECK_FALSE(addsInUnits(declaredCurve(envDecl("attack"))));
  CHECK(addsInUnits(declaredCurve(envDecl("sustain"))));
}

TEST_CASE("control curves: SetParamCurve keeps the knob position (the sound follows), one undo step, groups refuse") {
  Doc d;
  const dsp::Curve attack = declaredCurve(envDecl("attack"));
  REQUIRE(d.run(ops::setDeviceParamValue(d.doc(), library(), d.env, "attack", 0.1)) == WireId{});
  const double pos = findDevice(d.doc(), d.env).device->param("attack")->value;
  CHECK(paramValue(*findDevice(d.doc(), d.env).device, "attack", envDecl("attack")) == doctest::Approx(0.1).epsilon(1e-12));
  const auto before = d.store.current();
  auto e = ops::setParamCurvePreset(d.doc(), library(), d.env, "attack", dsp::CurvePreset::Linear);
  REQUIRE(e.ok());
  REQUIRE(d.store.dispatch(e->command).ok());
  const Device* env = findDevice(d.doc(), d.env).device;
  REQUIRE(env != nullptr);
  REQUIRE(env->curve("attack") != nullptr);
  CHECK(env->curve("attack")->preset == dsp::CurvePreset::Linear);
  CHECK(env->curve("decay") == nullptr);
  CHECK(env->param("attack")->value == pos);  // the knob stays …
  const double now = paramValue(*env, "attack", envDecl("attack"));
  CHECK(now == doctest::Approx(attack.min + pos * (attack.max - attack.min)).epsilon(1e-12));  // … and the value follows
  CHECK(d.store.history().undoLabel() == "Knob Curve");
  // Exp0 → Linear changes the class (an Exp segment → a straight one): Structural.
  REQUIRE(std::holds_alternative<Batch>(e->command.v));
  const Batch& b = std::get<Batch>(e->command.v);
  REQUIRE(b.commands.size() == 1);
  CHECK(std::get<SetParamCurve>(b.commands[0].v).structural);
  auto same = ops::setParamCurvePreset(d.doc(), library(), d.env, "attack", dsp::CurvePreset::Linear);
  REQUIRE(same.ok());
  CHECK(same->empty());
  // Linear → Linear on a linear control with another range keeps the class: a Param change, no compile.
  Doc d2;
  dsp::Curve wider = declaredCurve(envDecl("sustain"));
  wider.max = 0.5;
  REQUIRE(dsp::validCurve(wider));
  auto ex = ops::setParamCurve(d2.doc(), library(), d2.env, "sustain", wider);
  REQUIRE(ex.ok());
  CHECK_FALSE(std::get<SetParamCurve>(std::get<Batch>(ex->command.v).commands.at(0).v).structural);
  bool paramOnly = false;
  const pq::doc::ListenerId sub = d2.store.subscribe([&](const StoreEvent& ev) { paramOnly = ev.changes.paramOnly(); });
  REQUIRE(d2.store.dispatch(ex->command).ok());
  d2.store.unsubscribe(sub);
  CHECK(paramOnly);
  // Another curve replaces it; the declared one removes the entry (sorted by param).
  REQUIRE(d.run(ops::setParamCurvePreset(d.doc(), library(), d.env, "attack", dsp::CurvePreset::Logarithmic)) == WireId{});
  REQUIRE(d.run(ops::setParamCurvePreset(d.doc(), library(), d.env, "sustain", dsp::CurvePreset::Exponential)) == WireId{});
  env = findDevice(d.doc(), d.env).device;
  REQUIRE(env->curves.size() == 2);
  CHECK(env->curves[0].param == "attack");
  REQUIRE(d.run(ops::setParamCurvePreset(d.doc(), library(), d.env, "sustain", dsp::CurvePreset::Linear)) == WireId{});
  CHECK(findDevice(d.doc(), d.env).device->curves.size() == 1);
  REQUIRE(d.store.undo());
  REQUIRE(d.store.undo());
  REQUIRE(d.store.undo());
  CHECK(findDevice(d.doc(), d.env).device->curve("attack")->preset == dsp::CurvePreset::Linear);
  REQUIRE(d.store.undo());
  CHECK(d.store.current() == before);
  REQUIRE(d.store.redo());
  CHECK(findDevice(d.doc(), d.env).device->curve("attack")->preset == dsp::CurvePreset::Linear);
  // An invalid curve and an unknown param are refused; a group has no knobs.
  dsp::Curve bad = curveWithPreset(attack, dsp::CurvePreset::Linear);
  bad.points[1].t = 0.5;
  CHECK_FALSE(ops::setParamCurve(d.doc(), library(), d.env, "attack", bad).ok());
  CHECK_FALSE(ops::setParamCurve(d.doc(), library(), d.env, "nope", std::nullopt).ok());
  CHECK_FALSE(ops::setParamCurve(d.doc(), library(), d.inst, "voices", std::nullopt).ok());
  // A knob position outside [0, 1] is refused by the store (a value in units: ops::setDeviceParamValue).
  CHECK_FALSE(d.store.dispatch(SetDeviceParam{d.env, "attack", 4.0}).ok());
}

TEST_CASE("control curves: the file — curve objects under \"curves\", read back equal, bad entries refused") {
  Doc d;
  d.run(ops::setParamCurvePreset(d.doc(), library(), d.env, "attack", dsp::CurvePreset::Linear));
  d.run(ops::setParamCurvePreset(d.doc(), library(), d.env, "sustain", dsp::CurvePreset::Logarithmic));
  Result<std::string> text = pq::test::spaced(serializeProject(d.doc()));
  REQUIRE(text.ok());
  CHECK(text->find("\"attack\": {\"min\": 0.0, \"max\": ") != std::string::npos);
  CHECK(text->find("\"preset\": \"linear\"") != std::string::npos);
  CHECK(text->find("\"sustain\": {\"min\": 0.0, \"max\": 1.0, \"preset\": \"logarithmic\"") != std::string::npos);
  Result<LoadedProject> back = parseProject(*text);
  REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
  CHECK(*back->project == d.doc());
  // Broken curves: a point out of order, a shape that is not one, a missing range.
  const std::string at0 = "\"sustain\": {\"min\": 0.0, ";
  for (const auto& [from, to] : std::vector<std::pair<std::string, std::string>>{
           {"[1.0, 1.0]]", "[0.0, 1.0]]"}, {"[\"linear\", 0.0]", "[\"steep\", 0.0]"}, {at0, "\"sustain\": {"}}) {
    std::string t = *text;
    const size_t at = t.find(from);
    REQUIRE(at != std::string::npos);
    t.replace(at, from.size(), to);
    CHECK_FALSE(parseProject(t).ok());
  }
}

TEST_CASE("control curves: detents (TX.detent) are saved with the curve — written as point indices, read back equal, "
          "a bad index refused") {
  Doc d;
  dsp::Curve c = dsp::curvePreset(dsp::CurvePreset::Linear, 0.0, 1.0);
  REQUIRE(dsp::setCurveDetent(c, 0.5));
  REQUIRE(dsp::splitCurveAt(c, 0.75));  // a plain point after it
  d.run(ops::setParamCurve(d.doc(), library(), d.env, "sustain", c));
  Result<std::string> text = pq::test::spaced(serializeProject(d.doc()));
  REQUIRE(text.ok());
  CHECK(text->find("\"detents\": [1]") != std::string::npos);
  Result<LoadedProject> back = parseProject(*text);
  REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
  CHECK(*back->project == d.doc());
  const Device* env = findDevice(*back->project, d.env).device;
  REQUIRE(env != nullptr);
  REQUIRE(env->curve("sustain") != nullptr);
  CHECK(env->curve("sustain")->points[1].detent);
  CHECK_FALSE(env->curve("sustain")->points[2].detent);
  // A curve without detents writes none; an end point or a point past the curve is not a detent.
  CHECK(text->find("\"detents\"", text->find("\"detents\"") + 1) == std::string::npos);
  for (const char* bad : {"\"detents\": [0]", "\"detents\": [3]", "\"detents\": [7]"}) {
    std::string t = *text;
    t.replace(t.find("\"detents\": [1]"), std::string_view("\"detents\": [1]").size(), bad);
    CHECK_FALSE(parseProject(t).ok());
  }
}

TEST_CASE("control curves: the built-in modules' neutral values are detents (TX.detent)") {
  // The Phase Accumulator: x1 amplitude at the centre (exactly 1.0), 0 cents.
  const dsp::Curve amp = phaseAccumulatorCurve(kPaAmplitude), pitch = phaseAccumulatorCurve(kPaPitch);
  std::array<double, dsp::kMaxCurveSegments + 1> at{};
  REQUIRE(dsp::curveDetents(amp, at) == 1);
  CHECK(at[0] == 0.5);
  CHECK(dsp::evalCurve(amp, 0.5) == 1.0);
  CHECK(dsp::curveIsLinear(amp));  // piecewise straight: a wire still adds in amplitude
  REQUIRE(dsp::curveDetents(pitch, at) == 1);
  CHECK(dsp::evalCurve(pitch, at[0]) == 0.0);
  CHECK(dsp::evalCurve(pitch, 0.25) == doctest::Approx(-1200.0));  // GU.5b's scale kept
  CHECK(dsp::evalCurve(pitch, 0.75) == doctest::Approx(1200.0));
  CHECK(dsp::evalCurve(pitch, 0.0) == doctest::Approx(-9600.0));  // bug-small-fixes: the ends at ±96 semitones
  CHECK(dsp::evalCurve(pitch, 1.0) == doctest::Approx(9600.0));
  CHECK(dsp::evalCurve(pitch, 0.5) == 0.0);
  // The VCA: x0, x1, x-1, x2, x-2 (TX.reset-default added x0 and x+-2), each exactly its value.
  {
    const dsp::Curve vca = vcaCurve();
    REQUIRE(dsp::curveDetents(vca, at) == 5);
    const std::array<double, 5> want = {-2.0, -1.0, 0.0, 1.0, 2.0};
    for (size_t i = 0; i < want.size(); ++i) {
      CAPTURE(i);
      CAPTURE(dsp::evalCurveUnits(vca, at[i]) - want[i]);
      CHECK(std::abs(dsp::evalCurveUnits(vca, at[i]) - want[i]) <= 1e-9);  // (the points hold their values as shares of ±20k)
    }
  }
  // TX.reset-default: the EQ band's Q at 0.7071 (Butterworth), its default.
  {
    const BlockSet set = moduleBlocks(ModuleKind::EqBand);
    const Device* q = nullptr;
    for (const DevicePtr& dv : set.devices)
      if (dv->name == "Q" && isValueDevice(*dv)) q = dv.get();
    REQUIRE(q != nullptr);
    REQUIRE(q->curve(kValueParam) != nullptr);
    REQUIRE(dsp::curveDetents(*q->curve(kValueParam), at) == 1);
    CHECK(dsp::evalCurveUnits(*q->curve(kValueParam), at[0]) == doctest::Approx(0.70710678118654752).epsilon(1e-12));
    REQUIRE(q->param(kValueParam) != nullptr);
    CHECK(q->param(kValueParam)->value == doctest::Approx(at[0]).epsilon(1e-12));
  }
  // The stock modules: each named control has one detent, at its neutral value (in its units).
  struct Want {
    ModuleKind kind;
    const char* control;
    double neutral;
  };
  for (const Want& w : {Want{ModuleKind::Utility, "Gain", 0.0}, Want{ModuleKind::Utility, "Balance", 0.0},
                        Want{ModuleKind::Utility, "Mid/Side", 0.0}, Want{ModuleKind::Utility, "Width", 1.0},
                        Want{ModuleKind::Saturator, "Drive", 0.0}, Want{ModuleKind::Saturator, "Output", 0.0},
                        Want{ModuleKind::Lfo, "Offset", 0.0}, Want{ModuleKind::EqBand, "Gain", 0.0},
                        Want{ModuleKind::Eq, "Output", 0.0}}) {
    CAPTURE(w.control);
    const BlockSet set = moduleBlocks(w.kind);
    const Device* found = nullptr;
    for (const DevicePtr& dv : set.devices)
      if (dv->name == w.control && isValueDevice(*dv) && found == nullptr) found = dv.get();
    REQUIRE(found != nullptr);
    const dsp::Curve* c = found->curve(kValueParam);
    REQUIRE(c != nullptr);
    REQUIRE(dsp::curveDetents(*c, at) == 1);
    CHECK(dsp::evalCurveUnits(*c, at[0]) == doctest::Approx(w.neutral).epsilon(1e-12).scale(1.0));
    CHECK(dsp::curveIsLinear(*c) == dsp::curveIsLinear(dsp::curvePreset(dsp::CurvePreset::Linear, c->min, c->max)));
  }
}

TEST_CASE("control curves: an Add wire adds in position on a curved control, in units on a linear one") {
  Doc d;
  d.lfoInto("attack");
  d.lfoInto("sustain");
  {
    const LoweredProject l = lowerDoc(d.doc());
    REQUIRE(tapOf(l, d.env, "attack") != nullptr);
    REQUIRE(tapOf(l, d.env, "sustain") != nullptr);
    CHECK(tapOf(l, d.env, "attack")->domain == Domain::Position);  // Exp0: in position
    CHECK(tapOf(l, d.env, "sustain")->domain == Domain::Curve);    // linear: in units
  }
  d.run(ops::setParamCurvePreset(d.doc(), library(), d.env, "attack", dsp::CurvePreset::Linear));
  d.run(ops::setParamCurvePreset(d.doc(), library(), d.env, "sustain", dsp::CurvePreset::Exponential));
  {
    const LoweredProject l = lowerDoc(d.doc());
    CHECK(tapOf(l, d.env, "attack")->domain == Domain::Curve);      // linear: in seconds
    CHECK(tapOf(l, d.env, "sustain")->domain == Domain::Position);  // bent: in position
  }
}

TEST_CASE("groups: a group has no knob curves; chain links join one in-series group's terminals and members") {
  Doc d;
  const DeviceId util = test_blocks::appendAfter(d.store, d.keys, std::string(kValueDevice));
  const DeviceId series[1] = {util};
  auto g = ops::groupInCircuit(d.store.current(), d.store.ids(), library(), series);
  REQUIRE_MESSAGE(g.ok(), (g.ok() ? std::string() : g.error().message));
  REQUIRE(d.store.dispatch(g->command).ok());
  const DeviceId group = findDevice(d.doc(), util).device->group;
  REQUIRE(group.valid());
  // Curves: refused by the store (there is no knob) and by the reader.
  CHECK_FALSE(d.store.dispatch(SetParamCurve{group, "gain", dsp::curvePreset(dsp::CurvePreset::Linear, 0, 1), true}).ok());
  // A chain link the user never draws, between devices of no group: refused.
  Wire stray;
  stray.id = d.store.ids().wire();
  stray.from = d.osc;
  stray.port = "out";
  stray.to = util;
  stray.param = std::string(kValueParam);
  stray.chain = true;
  CHECK_FALSE(d.store.dispatch(AddWire{stray}).ok());
  stray.chain = false;  // as an ordinary wire it is fine
  CHECK(d.store.dispatch(AddWire{stray}).ok());
  // In the file.
  Result<std::string> text = serializeProject(d.doc());
  REQUIRE(text.ok());
  REQUIRE(parseProject(*text).ok());
  nlohmann::json j = nlohmann::json::parse(*text);
  {
    nlohmann::json k = j;
    for (nlohmann::json& w : k["wires"])
      if (w["id"] == stray.id.value) w["chain"] = true;
    const Result<LoadedProject> r = parseProject(k.dump(2));
    REQUIRE_FALSE(r.ok());
    MESSAGE(r.error().message);
    CHECK(r.error().message.find(".chain") != std::string::npos);
  }
  {  // knob curves on the group
    nlohmann::json k = j;
    for (nlohmann::json& x : k["tracks"][0]["devices"])
      if (x["id"] == group.value)
        x["curves"] = nlohmann::json::parse(
            R"({"gain": {"min": 0.0, "max": 1.0, "preset": "linear", "points": [[0.0, 0.0], [1.0, 1.0]], "shapes": [["linear", 0.0]]}})");
    const Result<LoadedProject> r = parseProject(k.dump(2));
    REQUIRE_FALSE(r.ok());
    MESSAGE(r.error().message);
  }
}

TEST_CASE("value blocks: a default knob position (TX.reset-default) — made with the module's default, a reset returns "
          "there (one step), saved and read back, refused off a value block or outside [0, 1]") {
  Doc d;
  const DeviceId pa = test_blocks::addModule(d.store, d.keys, "phase_acc", ops::kOffPath);
  const DeviceId amp = test_blocks::member(d.doc(), pa, kPaAmplitude), pitch = test_blocks::member(d.doc(), pa, kPaPitch);
  const DeviceId eq = test_blocks::addModule(d.store, d.keys, "eq_band", ops::kOffPath);
  const DeviceId gain = test_blocks::member(d.doc(), eq, "Gain");
  REQUIRE(amp.valid());
  REQUIRE(pitch.valid());
  REQUIRE(gain.valid());
  // A value block the user places: no default of its own (made at 0, the declaration's).
  DeviceId user;
  {
    auto e = ops::addDevice(d.doc(), d.store.ids(), d.keys, std::string(kValueDevice), DeviceKind::AudioEffect, ops::kOffPath);
    REQUIRE(e.ok());
    REQUIRE(d.store.dispatch(e->command).ok());
    user = e->devices.at(0);
  }
  auto dev = [&](DeviceId id) -> const Device& { return *findDevice(d.doc(), id).device; };
  auto value = [&](DeviceId id) {
    const Device& x = dev(id);
    const DeviceValue* v = x.param(kValueParam);
    const double pos = v != nullptr ? v->value : 0.0;
    return x.curve(kValueParam) != nullptr ? dsp::evalCurveUnits(*x.curve(kValueParam), pos) : pos;
  };
  CHECK(dev(amp).defaultPosition == std::optional<double>(0.5));
  CHECK_FALSE(dev(user).defaultPosition.has_value());
  struct Want {
    DeviceId id;
    double value;  // in the curve's units
  };
  for (const Want& w : {Want{amp, 1.0}, Want{pitch, 0.0}, Want{gain, 0.0}, Want{user, 0.0}}) {
    CAPTURE(w.id.value);
    CHECK(value(w.id) == doctest::Approx(w.value).scale(1.0));
    d.run(ops::setDeviceParam(d.doc(), w.id, std::string(kValueParam), 0.83));
    CHECK(value(w.id) != doctest::Approx(w.value).scale(1.0));
    const size_t h = d.store.history().cursor();
    d.run(ops::setDeviceParam(d.doc(), w.id, std::string(kValueParam), std::nullopt));
    CHECK(d.store.history().cursor() == h + 1);
    CHECK(value(w.id) == doctest::Approx(w.value).epsilon(1e-12).scale(1.0));
  }
  // The file keeps it ("default": a value block's own); a module's blocks read back equal.
  Result<std::string> text = pq::test::spaced(serializeProject(d.doc()));
  REQUIRE(text.ok());
  CHECK(text->find("\"default\": 0.5") != std::string::npos);
  Result<LoadedProject> back = parseProject(*text);
  REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
  CHECK(*back->project == d.doc());
  CHECK(findDevice(*back->project, amp).device->defaultPosition == std::optional<double>(0.5));
  CHECK_FALSE(findDevice(*back->project, user).device->defaultPosition.has_value());
  // Refused: outside [0, 1]; on a block that is not a value block (the group).
  {
    std::string t = *text;
    t.replace(t.find("\"default\": 0.5"), std::string_view("\"default\": 0.5").size(), "\"default\": 1.5");
    CHECK_FALSE(parseProject(t).ok());
  }
  {
    auto g = std::make_shared<Device>(*makeGroup(d.store.ids().device()));
    g->defaultPosition = 0.5;
    CHECK_FALSE(d.store.dispatch(AddDevice{d.keys, g, kAppend}).ok());
  }
}

// ---- OPT H6: a curve is shared by all that are alike ----------------------------------------------------------------------

namespace {

struct CurveCount {
  size_t all = 0, held = 0, different = 0;  // the entries, the objects behind them, the values
};
template <class Devices>
void collectCurves(const Devices& devices, std::vector<const dsp::Curve*>& out) {
  for (const DevicePtr& d : devices)
    for (const ControlCurve& c : d->curves) {
      REQUIRE(c.curve != nullptr);
      out.push_back(c.curve.get());
    }
}
CurveCount counted(const std::vector<const dsp::Curve*>& all) {
  CurveCount n;
  n.all = all.size();
  std::vector<const dsp::Curve*> held, different;
  for (const dsp::Curve* c : all) {
    if (std::find(held.begin(), held.end(), c) == held.end()) held.push_back(c);
    if (std::none_of(different.begin(), different.end(), [&](const dsp::Curve* x) { return *x == *c; })) different.push_back(c);
  }
  n.held = held.size();
  n.different = different.size();
  return n;
}
CurveCount curvesOf(const Project& p) {
  std::vector<const dsp::Curve*> all;
  forEachTrack(p, [&](const Track& t, const Track*) { collectCurves(t.devices, all); });
  return counted(all);
}

}  // namespace

TEST_CASE("OPT H6: a module's blocks and a loaded project hold each different curve once") {
  for (const ModuleKind k : {ModuleKind::Eq, ModuleKind::WavetableSynth, ModuleKind::Operator}) {
    CAPTURE(static_cast<int>(k));
    std::vector<const dsp::Curve*> all;
    const BlockSet set = moduleBlocks(k);
    collectCurves(set.devices, all);
    const CurveCount n = counted(all);
    MESSAGE(n.all << " curves, " << n.different << " different");
    CHECK(n.held == n.different);
    CHECK(n.different < n.all);
  }
  Doc d;
  for (int i = 0; i < 3; ++i)
    d.run(ops::addDevice(d.doc(), d.store.ids(), d.keys, "module:eq", DeviceKind::AudioEffect, ops::kOffPath));
  const auto back = parseProject(serializeProject(d.doc()).value());
  REQUIRE(back.ok());
  const CurveCount n = curvesOf(*back->project);
  MESSAGE("loaded: " << n.all << " curves, " << n.different << " different");
  CHECK(n.held == n.different);
  CHECK(n.all > 2 * n.different);
  CHECK(*back->project == d.doc());  // (by value: they share none with it)
}

TEST_CASE("OPT H6: a knob keeps its curve, an edited curve is that block's own; -0.0 is another curve than 0.0") {
  Doc d;
  const dsp::Curve line = dsp::curvePreset(dsp::CurvePreset::Linear, 0.0, 1.0);
  CurveTable table;
  Device one = *findDevice(d.doc(), d.env).device, two = one;
  one.curves = {ControlCurve{"sustain", line}};
  two.curves = {ControlCurve{"sustain", line}};
  CHECK(one.curves == two.curves);
  CHECK(one.curves[0].curve != two.curves[0].curve);
  const DevicePtr a = table.shared(std::make_shared<const Device>(one)), b = table.shared(std::make_shared<const Device>(two));
  CHECK(a->curves[0].curve == b->curves[0].curve);
  CHECK(*b == two);
  CHECK(table.shared(a) == a);  // (nothing to change: the same device)
  dsp::Curve minus = line;
  minus.points[0].y = -0.0;
  CHECK(table.shared(minus) != table.shared(line));

  REQUIRE(d.store.dispatch(SetParamCurve{d.env, "sustain", line, true}).ok());
  const dsp::Curve* own = findDevice(d.doc(), d.env).device->curve("sustain");
  REQUIRE(own != nullptr);
  const Snapshot before = d.store.current();
  REQUIRE(d.store.dispatch(SetDeviceParam{d.env, "sustain", 0.25}).ok());
  CHECK(findDevice(d.doc(), d.env).device->curve("sustain") == own);  // the step copied the block, not the curve
  dsp::Curve half = line;
  half.max = 0.5;
  REQUIRE(d.store.dispatch(SetParamCurve{d.env, "sustain", half, false}).ok());
  CHECK(findDevice(d.doc(), d.env).device->curve("sustain")->max == 0.5);
  CHECK(findDevice(*before, d.env).device->curve("sustain") == own);
  CHECK(own->max == 1.0);
}
