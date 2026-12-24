// TMM.5: the Wavetable meta module — its data codec and validation, the expansion (own phasor when x is unwired in a
// voice context; TMM.8: the live path for modulated fold / warp / sync, Shape mode, the os setting), the table job
// (identity keys, one dense frame for one keyframe, the warp mode only with a warp; TMM.8: live params unbaked, Shape
// mode's antiderivative), the off-thread TableBuilder (newest wins, identical specs shared), and a standalone .pqp
// through pqc, bit-identical to the hand-written atoms.
#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <thread>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <vector>

#include "pq/engine/offline_render.h"
#include "pq/meta/registry.h"
#include "pq/meta/table_builder.h"
#include "pq/meta/wavetable.h"
#include "pq/dsp/tables.h"
#include "pq/dsp/wave_live.h"
#include "pq/dsp/wave_warp.h"
#include "pq/pqc/pqc.h"

using namespace pq;
using namespace pq::meta;

namespace {

std::vector<float> cycleOf(dsp::BasicCycle c) {
  const AlignedBuffer<float> b = dsp::basicCycle(c);
  return {b.span().begin(), b.span().end()};
}

WavetableData sawToSquare(uint32_t frames = kWtDefaultFrames) {
  WavetableData d;
  d.frames = frames;
  d.keyframes.push_back({0.0f, cycleOf(dsp::BasicCycle::Saw)});
  d.keyframes.push_back({1.0f, cycleOf(dsp::BasicCycle::Square)});
  d.gaps = {dsp::GapMode::Crossfade};
  return d;
}

TableJob jobFor(const DataPtr& data, std::vector<double> params, std::vector<double> settings = {}, double sr = 48000) {
  TableSource s;
  s.data = data;
  s.dataHash = data ? dataHash(*data) : 0;
  s.params = params;
  s.settings = settings;
  s.sampleRate = sr;
  TableJob j;
  REQUIRE(wavetableType().frameTable(s, 0, j).ok());
  return j;
}

}  // namespace

TEST_CASE("wavetable: registered; controls, inputs, settings as planned") {
  const Type& t = wavetableType();
  CHECK(findType("wavetable") == &t);
  CHECK(callName(t) == "meta_wavetable");
  CHECK(t.inputIndex("x") == kWtInX);
  CHECK(t.inputIndex("pos") == kWtInPos);
  CHECK(t.paramIndex("phase") == kWtPhase);
  CHECK(t.paramIndex("position") == kWtPosition);
  CHECK(t.paramIndex("fold") == kWtFold);
  CHECK(t.paramIndex("warp") == kWtWarp);
  CHECK(t.paramIndex("sync") == kWtSync);
  CHECK(t.params[kWtFold].bakeable);
  CHECK(t.params[kWtWarp].bakeable);
  CHECK(t.params[kWtSync].bakeable);
  CHECK_FALSE(t.params[kWtPosition].bakeable);
  CHECK(t.liveBakeable);  // TMM.8: the live path; TX.mod-all: in Shape mode too (no bakedOnly refusal)
  CHECK(t.bakedOnly == nullptr);
  CHECK(t.settingIndex("mode") == kWtMode);
  CHECK(t.settingIndex("warpMode") == kWtWarpMode);
  CHECK(t.settingIndex("os") == kWtOversampling);
  CHECK(t.chainInput == static_cast<int32_t>(kWtInX));  // TMM.10-fix1: the chain feeds x in every form
  CHECK(t.inputs[kWtInX].reads == Reads::Phase);           // the note source gives it the note's phase
  CHECK(prelude()->find("wavetable") != nullptr);
}

TEST_CASE("wavetable (bug-wavetable): fold's knob — 0 is the identity, half the travel is the old full range (θ = 4π), "
          "the top 12π") {
  const ParamSpec& f = wavetableType().params[kWtFold];
  CHECK(paramCurve(f).preset == dsp::CurvePreset::Exponential);
  CHECK(travelToValue(f, 0.0) == 0.0);
  CHECK(travelToValue(f, 1.0) == doctest::Approx(1.0));
  CHECK(travelToValue(f, 0.5) == doctest::Approx(1.0 / 3.0).epsilon(1e-9));  // TMM.1's fold 1
  CHECK(valueToTravel(f, 1.0 / 3.0) == doctest::Approx(0.5).epsilon(1e-9));
  CHECK(dsp::foldShape(travelToValue(f, 0.5)).theta == doctest::Approx(4.0 * 3.14159265358979323846).epsilon(1e-9));
  CHECK(dsp::foldShape(1.0).theta == doctest::Approx(12.0 * 3.14159265358979323846));
  // The lower half is the old range on half the travel, finest at the start: the slope at 0 is 2·ln 2 / 3 ≈ 0.46 of
  // the range per travel (the old linear knob, in these units: 1/3), 0.92 at the middle; no step of 5 % jumps.
  double prev = 0.0;
  for (int i = 1; i <= 10; ++i) {
    const double v = travelToValue(f, 0.05 * i);
    CHECK(v > prev);
    CHECK(v - prev <= 0.05);
    if (i == 1) CHECK(v <= 0.025);
    prev = v;
  }
  for (const double v : {-1.0, -0.4, 0.0, 0.3, 1.0}) CHECK(dsp::foldValue(v, 0.0) == v);
}

TEST_CASE("wavetable (bug-wavetable): a keyframe's nodes — stored with it, validated, read back; never part of the table") {
  WavetableData d;
  const AlignedBuffer<float> sine = dsp::basicCycle(dsp::BasicCycle::Sine);
  d.keyframes.push_back({0.0f, std::vector<float>(sine.span().begin(), sine.span().end())});
  dsp::Curve c;
  c.min = -1.0;
  c.max = 1.0;
  c.segments = 2;
  c.points[0] = {0.0, 0.5};
  c.points[1] = {0.3, 1.0};
  c.points[2] = {1.0, 0.5};
  c.shapes[0] = {dsp::CurveShape::Power, 1.0};
  c.shapes[1] = {dsp::CurveShape::SCurve, -2.0};
  d.keyframes[0].nodes = wavetableNodeData(c);
  const DataPtr v = wavetableData(d);
  CHECK(wavetableDataProblem(*v).empty());
  auto back = parseWavetableData(*v);
  REQUIRE(back.ok());
  CHECK((*back).keyframes[0].nodes == d.keyframes[0].nodes);
  const std::optional<dsp::Curve> r = wavetableNodeCurve((*back).keyframes[0].nodes);
  REQUIRE(r.has_value());
  CHECK(r->segments == 2);
  CHECK(r->shapes[1].shape == dsp::CurveShape::SCurve);
  CHECK(r->points[1].t == doctest::Approx(0.3));
  // Without nodes the field is absent (the same data as before the field existed).
  WavetableData plain = d;
  plain.keyframes[0].nodes.clear();
  CHECK(wavetableData(plain)->field("keyframes")->items[0].fields.size() == 2u);
  // Malformed nodes are refused.
  WavetableData bad = d;
  bad.keyframes[0].nodes.resize(6);
  CHECK_FALSE(wavetableDataProblem(*wavetableData(bad)).empty());
  // The table job's cycles are the same with and without (WS.1: polynomial nodes also pass as an exact form, which
  // the builder checks against the cycle; these have an S-curve, so none).
  const TableJob a = jobFor(v, {}), b = jobFor(wavetableData(plain), {});
  REQUIRE(a.keys.size() == 1u);
  CHECK(std::equal(a.keys[0].cycle.begin(), a.keys[0].cycle.end(), b.keys[0].cycle.begin(), b.keys[0].cycle.end()));
  CHECK(a.keys[0].exact == nullptr);
}

TEST_CASE("wavetable (WS.1): Shape mode's table — basic cycles found exact, node curves passed as exact forms") {
  // A saw keyframe in Shape mode: an exact (closed-form) curve; in Phase mode no exact data (no antiderivative).
  WavetableData d;
  d.keyframes.push_back({0.0f, cycleOf(dsp::BasicCycle::Saw)});
  const DataPtr saw = wavetableData(d);
  dsp::FrameTableBuilder b;
  const TableJob shape = jobFor(saw, {}, {1.0});
  CHECK(b.build(shape.spec).value().view().exact != nullptr);
  CHECK(b.build(jobFor(saw, {}).spec).value().view().exact == nullptr);
  // A node-drawn keyframe whose segments are polynomials (straight, q = 2) carries its exact form to the builder; the
  // builder verifies it against the cycle and, the polygon having interior kinks, keeps it on the table.
  dsp::Curve c;
  c.min = -1.0;
  c.max = 1.0;
  c.preset = dsp::CurvePreset::Custom;
  c.segments = 3;
  c.points[0] = {0.0, 0.5};
  c.points[1] = {0.25, 0.9};
  c.points[2] = {0.7, 0.2};
  c.points[3] = {1.0, 0.5};
  c.shapes[1] = {dsp::CurveShape::Power, 1.0};
  const std::optional<dsp::Curve> stored = wavetableNodeCurve(wavetableNodeData(c));
  REQUIRE(stored.has_value());
  WavetableData n;
  n.keyframes.push_back({0.0f, std::vector<float>(dsp::kKeyframeCycle)});
  for (uint32_t i = 0; i < dsp::kKeyframeCycle; ++i)
    n.keyframes[0].cycle[i] = static_cast<float>(dsp::evalCurveUnits(*stored, static_cast<double>(i) / dsp::kKeyframeCycle));
  n.keyframes[0].nodes = wavetableNodeData(c);
  const TableJob nj = jobFor(wavetableData(n), {}, {1.0});
  REQUIRE(nj.keys.size() == 1u);
  REQUIRE(nj.keys[0].exact != nullptr);
  CHECK(nj.keys[0].exact->pieces == 3u);
  CHECK(dsp::exactCycleValue(*nj.keys[0].exact, 0.5) == doctest::Approx(dsp::evalCurveUnits(*stored, 0.5)).epsilon(1e-12));
  CHECK(b.build(nj.spec).value().view().exact == nullptr);
  // Moving the job keeps the pointer valid (it points into the job's own forms).
  TableJob moved = jobFor(wavetableData(n), {}, {1.0});
  const TableJob m2 = std::move(moved);
  CHECK(m2.keys[0].exact == &m2.exact[0]);
}

TEST_CASE("wavetable: data round trip, validation, the default") {
  WavetableData d = sawToSquare();
  d.frames = 32;
  d.removeDc = true;
  const DataPtr v = wavetableData(d);
  CHECK(wavetableDataProblem(*v).empty());
  CHECK(dataProblem(*v).empty());
  auto back = parseWavetableData(*v);
  REQUIRE(back.ok());
  REQUIRE(back->keyframes.size() == 2);
  CHECK(back->keyframes[1].position == 1.0f);
  CHECK(back->keyframes[0].cycle == d.keyframes[0].cycle);
  CHECK(back->gaps == d.gaps);
  CHECK(back->frames == 32);
  CHECK(back->removeDc);
  CHECK_FALSE(back->normalise);
  CHECK(dataEqual(wavetableData(*back), v));
  // The default: one sine keyframe, valid.
  const DataPtr def = wavetableDefaultData();
  CHECK(wavetableDataProblem(*def).empty());
  CHECK(def == wavetableDefaultData());  // one shared value (its hash is computed once by the link)
  CHECK(parseWavetableData(*def)->keyframes.size() == 1);
  // Problems.
  WavetableData bad = sawToSquare();
  bad.keyframes[1].cycle.resize(100);
  CHECK_FALSE(wavetableDataProblem(*wavetableData(bad)).empty());
  bad = sawToSquare();
  bad.keyframes[0].position = 0.8f;
  bad.keyframes[1].position = 0.2f;
  CHECK_FALSE(wavetableDataProblem(*wavetableData(bad)).empty());
  bad = sawToSquare();
  bad.frames = 0;
  CHECK_FALSE(wavetableDataProblem(*wavetableData(bad)).empty());
  CHECK_FALSE(wavetableDataProblem(DataValue::num(1)).empty());
  CHECK_FALSE(wavetableDataProblem(DataValue::record({{"keyframes", DataValue::list({})}})).empty());
  CHECK_FALSE(wavetableDataProblem(DataValue::record({{"keyframes", *def->field("keyframes")},
                                                      {"gaps", DataValue::list({DataValue::str("spectral")})}}))
                   .empty());  // one keyframe has no gap
  CHECK(wavetableType().dataProblem(*def).empty());
}

TEST_CASE("wavetable: expansion — x unwired is phase 0 (no implicit note); refusals") {
  const Type& t = wavetableType();
  ExpandContext c;
  const std::vector<uint32_t> slots{7};
  c.slots = slots;
  auto e = expand(t, c, "wt");
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(e->resources.size() == 1);
  CHECK(e->resources[0].kind == ResourceKind::FrameTable);
  auto has = [&](const graph::Patch& p, std::string_view atom) {
    for (graph::NodeIndex n = 0; n < p.nodeCount(); ++n)
      if (p.node(n).kind == graph::NodeKind::Atom && p.node(n).atom == graph::atomId(atom)) return true;
    return false;
  };
  // TMM.10-fix1 (SPEC §15 2026-11-01 "notes are a signal"): x unwired is phase 0 in a voice context too — no phasor of
  // its own, no implicit note (the note's phase arrives by a wire: phasor(voice.hz), or the chain's note source).
  CHECK_FALSE(has(e->patch, "phasor"));
  CHECK(has(e->patch, "wavetable_pos"));
  CHECK_FALSE(has(e->patch, "voice.hz"));
  c.voice = false;
  auto g = expand(t, c, "wt");
  REQUIRE(g.ok());
  CHECK_FALSE(has(g->patch, "phasor"));
  CHECK(g->key != e->key);
  // TMM.8: Shape mode expands to wavetable_shape in an oversample(2) region (auto); a modulated fold / warp / sync in
  // Phase mode expands onto the live path (wavetable_live in an oversample region, ×8 auto for fold, ×16 with a moving
  // read phase: warp or sync). TX.mod-all: in Shape mode too — the curve's read phase u = frac(clip((x + 1)/2)) is formed
  // inside the region and read by wavetable_live (no wavetable_shape), at the same factors.
  auto regionFactor = [&](const graph::Patch& p) -> uint32_t { return p.regions().empty() ? 0u : p.regions()[0].factor; };
  c.voice = true;
  const std::vector<double> shape{1.0, 0.0};
  c.settings = shape;
  auto s = expand(t, c, "wt");
  REQUIRE_MESSAGE(s.ok(), (s.ok() ? std::string() : s.error().message));
  CHECK(has(s->patch, "wavetable_shape"));
  CHECK(regionFactor(s->patch) == 2);
  for (const uint32_t i : {kWtFold, kWtWarp, kWtSync}) {
    std::vector<uint8_t> mod(t.params.size(), 0);
    mod[i] = 1;
    c.modulated = mod;
    c.settings = {};
    auto m = expand(t, c, "wt");
    REQUIRE_MESSAGE(m.ok(), (m.ok() ? std::string() : m.error().message));
    CHECK(has(m->patch, "wavetable_live"));
    CHECK_FALSE(has(m->patch, "wavetable_pos"));
    CHECK(regionFactor(m->patch) == (i == kWtFold ? 8u : 16u));
    CHECK(m->key != e->key);
    c.settings = shape;
    auto ms = expand(t, c, "wt");
    REQUIRE_MESSAGE(ms.ok(), (ms.ok() ? std::string() : ms.error().message));
    CHECK(has(ms->patch, "wavetable_live"));
    CHECK_FALSE(has(ms->patch, "wavetable_shape"));
    CHECK(has(ms->patch, "clip"));
    CHECK(regionFactor(ms->patch) == (i == kWtFold ? 8u : 16u));
    CHECK(ms->key != m->key);
    CHECK(wavetableLiveControls(shape, mod) == wavetableLiveControls({}, mod));
    CHECK(wavetableLiveControls(shape, mod) != 0);
  }
  // WV.1: the kernel may skip region frames (wave_live.h "Stride") at an automatic factor in Phase mode only: a chosen
  // factor and Shape mode run every frame.
  {
    std::vector<uint8_t> mod(t.params.size(), 0);
    mod[kWtWarp] = 1;
    c.modulated = mod;
    auto modeConst = [&](const std::vector<double>& settings) {
      c.settings = settings;
      auto m = expand(t, c, "wt");
      REQUIRE(m.ok());
      const graph::Patch& p = m->patch;
      for (const graph::Wire& w : p.wires())
        if (p.node(w.to.node).kind == graph::NodeKind::Atom && p.node(w.to.node).atom == graph::atomId("wavetable_live") &&
            p.inputName(w.to.node, w.to.port) == "mode") {
          REQUIRE(p.node(w.from.node).kind == graph::NodeKind::Const);
          return p.constant(w.from.node).value();
        }
      return -1.0;
    };
    CHECK(modeConst({0.0, 2.0, 0.0}) == 2.0 + dsp::kLiveAutomatic);
    CHECK(modeConst({0.0, 2.0, 4.0}) == 2.0);
    CHECK(modeConst({1.0, 2.0, 0.0}) == 2.0);
  }
  // The os setting picks the factor (1 … 4 = ×2 … ×16).
  {
    std::vector<uint8_t> mod(t.params.size(), 0);
    mod[kWtFold] = 1;
    c.modulated = mod;
    const std::vector<double> os4{0.0, 0.0, 2.0};
    c.settings = os4;
    auto m = expand(t, c, "wt");
    REQUIRE(m.ok());
    CHECK(regionFactor(m->patch) == 4);
    // OS.1: a chosen factor gets no loop factor, whatever the project's feedback-loop oversampling.
    c.loopOversample = 2;
    auto chosen = expand(t, c, "wt");
    REQUIRE(chosen.ok());
    CHECK(chosen->patch.regions()[0].loop == 0);
    c.loopOversample = 0;
  }
  // OS.1: an automatic factor carries the context's loop oversampling as its loop factor (none: 0); it is in the key.
  {
    std::vector<uint8_t> mod(t.params.size(), 0);
    mod[kWtWarp] = 1;
    c.modulated = mod;
    c.settings = {};
    auto none = expand(t, c, "wt");
    REQUIRE(none.ok());
    CHECK(none->patch.regions()[0].loop == 0);
    c.loopOversample = 4;
    auto four = expand(t, c, "wt");
    REQUIRE(four.ok());
    CHECK(regionFactor(four->patch) == 16);
    CHECK(four->patch.regions()[0].loop == 4);
    CHECK(four->key != none->key);
    c.settings = shape;  // Shape mode's automatic region too
    auto sh = expand(t, c, "wt");
    REQUIRE(sh.ok());
    CHECK(sh->patch.regions()[0].loop == 4);
    c.loopOversample = 0;
  }
  c.settings = {};
  // Modulated phase / position are fine (runtime params).
  std::vector<uint8_t> mod(t.params.size(), 0);
  mod[kWtPhase] = mod[kWtPosition] = 1;
  c.modulated = mod;
  CHECK(expand(t, c, "wt").ok());
  // At the note source the chain wire gives x the note's phase: phasor(voice.hz) per voice. TMM.10-fix1: nested and
  // unwired, x is 0 — no phasor, no implicit note.
  c.modulated = {};
  CHECK_FALSE(has(expand(t, c, "wt_nested")->patch, "phasor"));
  c.form = Form::ChainNotes;
  auto chain = expand(t, c, "wt_chain");
  REQUIRE(chain.ok());
  CHECK(has(chain->patch, "phasor"));
}

TEST_CASE("wavetable (AQ.11): one value control that only control signals drive is read off a table swept over it") {
  const Type& t = wavetableType();
  REQUIRE(t.sweep != nullptr);
  const std::vector<double> rest(t.params.size(), 0.0);
  // The hook's answer: the swept param, −1 = none (everything else comes back as it went in).
  auto swept = [&](std::initializer_list<std::pair<uint32_t, uint8_t>> driven, std::vector<double> values = {},
                   std::vector<double> settings = {}, bool posWired = false) {
    std::vector<uint8_t> mod(t.params.size(), kParamStatic);
    for (const auto& [i, how] : driven) mod[i] = how;
    const std::vector<uint8_t> asked = mod, wired{0, static_cast<uint8_t>(posWired ? 1 : 0)};
    if (values.empty()) values = rest;
    t.sweep(settings, values, wired, mod);
    for (size_t i = 0; i < mod.size(); ++i) CHECK((mod[i] == asked[i] || (mod[i] == kParamSwept && asked[i] == kParamControl)));
    return wavetableSwept(mod);
  };
  for (const uint32_t i : {kWtFold, kWtDrive, kWtBias}) {
    CHECK(swept({{i, kParamControl}}) == static_cast<int32_t>(i));
    CHECK(swept({{i, kParamDriven}}) == -1);  // audio may reach it: per sample, oversampled
  }
  CHECK(swept({}) == -1);
  // What is baked or read beside it does not matter: warp, sync, pd, the position's value, a driven phase, its own knob.
  std::vector<double> v = rest;
  v[kWtWarp] = 0.4, v[kWtSync] = 0.2, v[kWtPd] = -0.5, v[kWtPosition] = 0.3, v[kWtFold] = 0.185;
  CHECK(swept({{kWtFold, kParamControl}}, v) == static_cast<int32_t>(kWtFold));
  CHECK(swept({{kWtFold, kParamControl}, {kWtPhase, kParamDriven}}, v) == static_cast<int32_t>(kWtFold));
  // Another value control at work (static or driven): two axes. A driven position or read phase: the same.
  for (const uint32_t i : {kWtDrive, kWtBias}) {
    std::vector<double> w = rest;
    w[i] = 0.1;
    CHECK(swept({{kWtFold, kParamControl}}, w) == -1);
    CHECK(swept({{kWtFold, kParamControl}, {i, kParamControl}}) == -1);
  }
  CHECK(swept({{kWtDrive, kParamControl}}, v) == -1);  // (the fold is at 0.185)
  for (const uint32_t i : {kWtPosition, kWtWarp, kWtSync, kWtPd})
    CHECK(swept({{kWtFold, kParamControl}, {i, kParamControl}}) == -1);
  CHECK(swept({{kWtFold, kParamControl}}, {}, {}, true) == -1);  // the pos input is wired
  CHECK(swept({{kWtFold, kParamControl}}, {}, {1.0, 0.0, 0.0}) == -1);  // Shape mode
  CHECK(swept({{kWtFold, kParamControl}}, {}, {0.0, 0.0, 3.0}) == -1);  // a chosen oversampling is the live path's

  // The expansion: a table read at the base rate, its position the control; two tables, each with a slot of its own.
  auto has = [&](const graph::Patch& p, std::string_view atom) {
    for (graph::NodeIndex n = 0; n < p.nodeCount(); ++n)
      if (p.node(n).kind == graph::NodeKind::Atom && p.node(n).atom == graph::atomId(atom)) return true;
    return false;
  };
  const DataPtr two = wavetableData(sawToSquare());
  std::vector<uint64_t> keys;
  std::vector<uint32_t> variants{wavetableType().tableVariant({}, {})};
  for (const uint32_t i : {kWtFold, kWtDrive, kWtBias}) {
    CAPTURE(i);
    std::vector<uint8_t> mod(t.params.size(), 0), live = mod;
    mod[i] = kParamSwept;
    live[i] = kParamDriven;
    ExpandContext c;
    const std::vector<uint32_t> slots{7, 8};
    c.slots = slots;
    c.modulated = mod;
    auto e = expand(t, c, "wt");
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    CHECK(has(e->patch, "wavetable_pos"));
    CHECK_FALSE(has(e->patch, "wavetable_live"));
    CHECK(e->patch.regions().empty());
    REQUIRE(e->resources.size() == 2);
    CHECK((e->resources[0].index == 0 && e->resources[1].index == 1));
    c.modulated = live;
    auto l = expand(t, c, "wt");
    REQUIRE(l.ok());
    CHECK(l->resources.size() == 1);
    CHECK(l->key != e->key);
    for (const uint64_t k : keys) CHECK(k != e->key);
    keys.push_back(e->key);
    // Its slots are never the live path's or another control's (a table published into one must not reach the other).
    for (const std::vector<uint8_t>* m : {&mod, &live}) variants.push_back(wavetableType().tableVariant({}, *m));

    // Table 0: the sweep at the Position, whatever the control's own knob says; table 1: the live path's.
    TableSource src;
    src.data = two;
    src.dataHash = dataHash(*two);
    std::vector<double> params(t.params.size(), 0.0);
    params[kWtPosition] = 0.3, params[kWtWarp] = 0.5, params[i] = 0.4;
    src.params = params;
    src.sampleRate = 48000;
    src.modulated = mod;
    TableJob sweep, face, plain;
    REQUIRE(t.frameTable(src, 0, sweep).ok());
    REQUIRE(t.frameTable(src, 1, face).ok());
    CHECK_FALSE(t.frameTable(src, 2, plain).ok());
    const auto control = static_cast<dsp::SweepControl>(i == kWtFold ? 1 : i == kWtDrive ? 2 : 3);
    CHECK(sweep.spec.sweep.control == control);
    CHECK(sweep.spec.sweep.position == 0.3f);
    CHECK(sweep.spec.denseFrames == dsp::sweepFrames(control));
    CHECK(sweep.spec.bake.warp == 0.5f);
    CHECK((sweep.spec.bake.fold == 0.0f && sweep.spec.bake.drive == 0.0f && sweep.spec.bake.bias == 0.0f));
    src.modulated = live;
    REQUIRE(t.frameTable(src, 0, plain).ok());
    CHECK(face.key == plain.key);
    CHECK_FALSE(face.spec.sweep.active());
    CHECK(sweep.key != plain.key);
    src.modulated = mod;
    TableJob again;
    params[i] = 0.9;  // the driven control's knob is a param of the circuit, not of the table
    REQUIRE(t.frameTable(src, 0, again).ok());
    CHECK(again.key == sweep.key);
    params[kWtPosition] = 0.6;
    REQUIRE(t.frameTable(src, 0, again).ok());
    CHECK(again.key != sweep.key);
  }
  std::sort(variants.begin(), variants.end());
  // (the live path's slots are shared by every value control driven: static, live and three swept)
  CHECK(std::distance(variants.begin(), std::unique(variants.begin(), variants.end())) == 5);
  // One keyframe is the same everywhere: moving the position rebuilds nothing.
  {
    TableSource src;
    src.data = wavetableDefaultData();
    src.dataHash = dataHash(*src.data);
    std::vector<uint8_t> mod(t.params.size(), 0);
    mod[kWtFold] = kParamSwept;
    src.modulated = mod;
    std::vector<double> params(t.params.size(), 0.0);
    src.params = params;
    src.sampleRate = 48000;
    TableJob a, b;
    REQUIRE(t.frameTable(src, 0, a).ok());
    params[kWtPosition] = 0.7;
    REQUIRE(t.frameTable(src, 0, b).ok());
    CHECK(a.key == b.key);
  }
}

TEST_CASE("wavetable: table jobs — identity keys, dense frames, bake values, warp mode only with a warp") {
  const DataPtr one = wavetableDefaultData();
  const DataPtr two = wavetableData(sawToSquare());
  TableJob a = jobFor(one, {});
  CHECK(a.spec.denseFrames == 1);  // one keyframe: one frame
  CHECK_FALSE(a.spec.bake.active());
  CHECK(a.spec.keyframes.size() == 1);
  CHECK(a.spec.keyframes[0].cycle.data() == one->field("keyframes")->items[0].field("cycle")->floats.data());  // no copy
  TableJob b = jobFor(two, {});
  CHECK(b.spec.denseFrames == kWtDefaultFrames);
  REQUIRE(b.spec.gaps.size() == 1);
  CHECK(b.spec.gaps[0] == dsp::GapMode::Crossfade);
  CHECK(a.key != b.key);
  CHECK(jobFor(two, {}).key == b.key);                       // equal state, equal key
  CHECK(jobFor(wavetableData(sawToSquare()), {}).key == b.key);  // equal data in another value: equal key
  // Baked values (phase and position are not part of the table).
  TableJob f = jobFor(two, {0.3, 0.7, 0.25, 0.0, 0.0});
  CHECK(f.spec.bake.fold == 0.25f);
  CHECK(f.key != b.key);
  CHECK(jobFor(two, {0.9, 0.1, 0.0, 0.0, 0.0}).key == b.key);
  CHECK(jobFor(two, {0.0, 0.0, 5.0, 0.0, 0.0}).spec.bake.fold == 1.0f);  // clamped
  // The warp mode matters only with a warp.
  CHECK(jobFor(two, {}, {0.0, 2.0}).key == b.key);
  const TableJob w0 = jobFor(two, {0.0, 0.0, 0.0, 0.5, 0.0}, {0.0, 0.0});
  const TableJob w2 = jobFor(two, {0.0, 0.0, 0.0, 0.5, 0.0}, {0.0, 2.0});
  CHECK(w0.key != w2.key);
  CHECK(w2.spec.bake.warpMode == dsp::WarpMode::PulseWidth);
  // The sample rate.
  CHECK(jobFor(two, {}, {}, 44100.0).key != b.key);
  // TMM.8: a modulated control is not baked (its live path applies it); a live warp takes sync along; Shape mode bakes
  // all three and builds the antiderivative arrays.
  {
    TableSource src;
    src.data = two;
    src.dataHash = dataHash(*two);
    const std::vector<double> params{0.0, 0.0, 0.4, 0.5, 0.3};
    src.params = params;
    src.sampleRate = 48000;
    std::vector<uint8_t> mod(5, 0);
    mod[kWtWarp] = 1;
    src.modulated = mod;
    TableJob j;
    REQUIRE(wavetableType().frameTable(src, 0, j).ok());
    CHECK(j.spec.bake.fold == 0.4f);
    CHECK(j.spec.bake.warp == 0.0f);
    CHECK(j.spec.bake.sync == 0.0f);
    CHECK_FALSE(j.spec.antiderivative);
    const std::vector<double> shapeSettings{1.0, 0.0};
    src.settings = shapeSettings;
    // TX.mod-all: Shape mode with a live warp reads the live path's table (the same job as Phase mode's).
    TableJob js;
    REQUIRE(wavetableType().frameTable(src, 0, js).ok());
    CHECK(js.spec.bake.warp == 0.0f);
    CHECK_FALSE(js.spec.antiderivative);
    CHECK(js.key == j.key);
    CHECK(wavetableType().tableVariant(shapeSettings, mod) == wavetableType().tableVariant({}, mod));
    // Nothing modulated: Shape mode bakes all three and builds the antiderivative arrays.
    src.modulated = {};
    TableJob jb;
    REQUIRE(wavetableType().frameTable(src, 0, jb).ok());
    CHECK(jb.spec.bake.warp == 0.5f);
    CHECK(jb.spec.antiderivative);
    CHECK(jb.key != j.key);
    CHECK(wavetableType().tableVariant(shapeSettings, {}) == 8u);
  }
  // A moved job keeps its spans valid.
  TableJob moved = std::move(b);
  moved.finish();
  CHECK(moved.spec.keyframes.size() == 2);
  CHECK(moved.spec.keyframes[1].cycle.size() == dsp::kKeyframeCycle);
}

TEST_CASE("wavetable: TableBuilder — builds off-thread, newest wins per target, identical specs shared") {
  std::mutex m;
  std::vector<std::pair<uint32_t, uint64_t>> got;
  std::vector<std::shared_ptr<const dsp::FrameTable>> tables;
  TableBuilder tb([&](uint32_t target, uint64_t key, std::shared_ptr<const dsp::FrameTable> t) {
    std::lock_guard lock(m);
    got.emplace_back(target, key);
    tables.push_back(std::move(t));
  });
  const DataPtr two = wavetableData(sawToSquare());
  TableJob j = jobFor(two, {});
  const uint64_t key = j.key;
  tb.submit(1, std::move(j));
  REQUIRE(tb.waitIdle());
  REQUIRE(got.size() == 1);
  CHECK(got[0] == std::make_pair(1u, key));
  CHECK(tables[0]->frames() == kWtDefaultFrames);
  CHECK(tb.stats().built == 1);
  CHECK(tb.cached(key) == tables[0]);
  // The same spec for another target: shared, no build.
  tb.submit(2, jobFor(two, {}));
  REQUIRE(tb.waitIdle());
  REQUIRE(got.size() == 2);
  CHECK(tables[1] == tables[0]);
  CHECK(tb.stats().built == 1);
  CHECK(tb.stats().shared == 1);
  // A drag: many values for one target. The last one is always delivered last; queued ones are replaced.
  uint64_t last = 0;
  for (int i = 1; i <= 12; ++i) {
    TableJob d = jobFor(two, {0.0, 0.0, 0.05 * i, 0.0, 0.0});
    last = d.key;
    tb.submit(3, std::move(d));
  }
  REQUIRE(tb.waitIdle());
  CHECK(got.back() == std::make_pair(3u, last));
  const TableBuilder::Stats st = tb.stats();
  CHECK(st.submitted == 14);
  CHECK(st.built + st.shared + st.replaced == 14);
  MESSAGE("drag of 12 fold values: built " << st.built - 1 << ", replaced " << st.replaced << "; last bake build "
                                           << st.lastBuildMs << " ms");
  // A table nobody holds any more is built again (the cache keeps no table alive).
  tables.clear();
  tb.submit(1, jobFor(two, {}));
  REQUIRE(tb.waitIdle());
  CHECK(tb.stats().built == st.built + 1);
}

TEST_CASE("wavetable: TableBuilder keeps a 64x bake's arenas between the steps of a drag and frees them once idle") {
  const DataPtr two = wavetableData(sawToSquare());
  auto job = [&](uint64_t key) {
    TableJob j = jobFor(two, {});
    j.spec.bake.warp = 0.4f;  // read at M points: needs the arenas (fold alone does not)
    j.spec.bakeResolution = 64;
    j.key = key;  // the same table under another name: built, not shared
    return j;
  };
  REQUIRE_FALSE(TableBuilder::wantsPreview(job(1).spec));
  std::vector<std::shared_ptr<const dsp::FrameTable>> tables;  // (written by the worker, read after waitIdle)
  const TableBuilder::Done done = [&](uint32_t, uint64_t, std::shared_ptr<const dsp::FrameTable> t) {
    tables.push_back(std::move(t));
  };
  constexpr uint64_t kOne = 16'000'000;  // less than one builder's arenas at 64x
  {
    TableBuilder tb(done, true, 3600.0);  // never idle for that long: what lies between two steps
    CHECK(tb.stats().arenaBytes == 0);
    tb.submit(1, job(1));
    REQUIRE(tb.waitIdle());
    const uint64_t bytes = tb.stats().arenaBytes;
    CHECK(bytes > (tb.helpers() > 0 ? 2 : 1) * kOne);  // the worker's and the helpers'
    tb.submit(1, job(2));
    REQUIRE(tb.waitIdle());
    CHECK(tb.stats().built == 2);
    CHECK(tb.stats().arenaBytes == bytes);
  }  // (the threads leave their wait at once)
  {
    TableBuilder tb(done, true, 0.02);
    tb.submit(1, job(3));
    REQUIRE(tb.waitIdle());
    const auto t0 = std::chrono::steady_clock::now();
    while (tb.stats().arenaBytes > 0 && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(20))
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    REQUIRE(tb.stats().arenaBytes == 0);  // every thread's
    tb.submit(1, job(4));
    REQUIRE(tb.waitIdle());
    CHECK(tb.stats().built == 2);
  }
  REQUIRE(tables.size() == 4);
  size_t different = 0;
  for (size_t i = 1; i < tables.size(); ++i) {
    REQUIRE(tables[i]->frames() == tables[0]->frames());
    for (uint32_t d = 0; d < tables[0]->frames(); ++d)
      for (uint32_t l = 0; l < tables[0]->layout().levels; ++l) {
        const auto a = tables[0]->row(d, l), b = tables[i]->row(d, l);
        different += std::memcmp(a.data(), b.data(), a.size_bytes()) != 0;
      }
  }
  CHECK(different == 0);
}

// TMM.13-fix1 M2: the order and caching rules, without wall-clock: the steps arrive as fast as they are submitted, so
// any interleaving with the worker is possible; what must hold in every one of them is checked.
TEST_CASE("wavetable: TableBuilder previews — newest wins, the full table last, only full tables cached (any timing)") {
  std::mutex m;
  struct Got {
    uint64_t key;
    uint32_t frames;
  };
  std::vector<Got> got;
  std::vector<std::shared_ptr<const dsp::FrameTable>> keep;
  TableBuilder tb([&](uint32_t, uint64_t key, std::shared_ptr<const dsp::FrameTable> t) {
    std::lock_guard lock(m);
    got.push_back({key, t->frames()});
    keep.push_back(std::move(t));
  });
  // WT.1: a baked table of kPreviewMinBakedFrames frames or more is previewed (fewer build in full per step).
  const DataPtr two = wavetableData(sawToSquare(128));
  CHECK_FALSE(TableBuilder::wantsPreview(jobFor(two, {}).spec));
  CHECK(TableBuilder::wantsPreview(jobFor(two, {0.0, 0.0, 0.3, 0.0, 0.0}).spec));
  CHECK_FALSE(TableBuilder::wantsPreview(jobFor(wavetableData(sawToSquare()), {0.0, 0.0, 0.3, 0.0, 0.0}).spec));
  std::vector<uint64_t> sent;
  for (int i = 1; i <= 30; ++i) {
    TableJob j = jobFor(two, {0.0, 0.0, 0.02 * i, 0.0, 0.0});
    sent.push_back(j.key);
    tb.submit(7, std::move(j));
  }
  REQUIRE(tb.waitIdle());
  std::lock_guard lock(m);
  REQUIRE(!got.empty());
  CHECK(got.back().key == sent.back());
  CHECK(got.back().frames == 128u);               // the full table last
  CHECK(tb.cached(sent.back()) == keep.back());   // only full tables are cached
  size_t previews = 0, full = 0;
  for (const Got& g : got) {
    previews += g.frames == TableBuilder::kPreviewFrames ? 1u : 0u;
    full += g.frames == 128u ? 1u : 0u;
    CHECK(std::find(sent.begin(), sent.end(), g.key) != sent.end());
  }
  // Delivered in submission order (a key never comes back after a newer one).
  for (size_t i = 1; i < got.size(); ++i)
    CHECK(std::find(sent.begin(), sent.end(), got[i - 1].key) <= std::find(sent.begin(), sent.end(), got[i].key));
  CHECK(previews >= 1u);  // the last step is always previewed before its full build
  const TableBuilder::Stats st = tb.stats();
  CHECK(st.built == full);
  CHECK(st.built + st.shared + st.replaced == st.submitted);
  CHECK(st.previews == previews);
}

TEST_CASE("wavetable: TableBuilder forget drops a job still queued for the target (TMM.13-fix1 L18)") {
  // The worker is held inside target 1's delivery while target 2's job waits; forgetting 2 drops it, so a table for
  // the id's old user never reaches (or becomes the preview base of) the next one.
  std::mutex m;
  std::condition_variable cv;
  bool release = false, inDone = false;
  std::vector<uint32_t> delivered;
  TableBuilder tb([&](uint32_t target, uint64_t, std::shared_ptr<const dsp::FrameTable>) {
    std::unique_lock lock(m);
    delivered.push_back(target);
    inDone = true;
    cv.notify_all();
    cv.wait(lock, [&] { return release; });
  });
  const DataPtr two = wavetableData(sawToSquare());
  tb.submit(1, jobFor(two, {}));
  {
    std::unique_lock lock(m);
    REQUIRE(cv.wait_for(lock, std::chrono::seconds(30), [&] { return inDone; }));
  }
  tb.submit(2, jobFor(two, {0.0, 0.0, 0.0, 0.25, 0.0}));
  tb.submit(3, jobFor(two, {0.0, 0.0, 0.0, -0.25, 0.0}));
  const uint64_t replaced = tb.stats().replaced;
  tb.forget(2);
  CHECK(tb.stats().replaced == replaced + 1);
  {
    std::lock_guard lock(m);
    release = true;
  }
  cv.notify_all();
  REQUIRE(tb.waitIdle());
  std::lock_guard lock(m);
  CHECK(std::count(delivered.begin(), delivered.end(), 2u) == 0);  // 3 may come twice (a preview, then its full table)
  CHECK(delivered.front() == 1u);
  CHECK(std::count(delivered.begin(), delivered.end(), 3u) >= 1);
  const TableBuilder::Stats st = tb.stats();
  CHECK(st.built + st.shared + st.replaced == st.submitted);
}

TEST_CASE("wavetable: TableBuilder waitFor waits for the named targets' first tables only, built first (TMM.13-fix1 H4)") {
  // The compile path waits for a new instance's table. It used to wait for the whole builder (waitIdle): behind a drag
  // on another instance (whose deferred full builds it then forced) and every other queued bake.
  std::mutex m;
  std::condition_variable cv;
  bool release = false, inDone = false;
  struct Got {
    uint32_t target;
    uint32_t frames;
  };
  std::vector<Got> got;
  TableBuilder tb([&](uint32_t target, uint64_t, std::shared_ptr<const dsp::FrameTable> t) {
    std::unique_lock lock(m);
    got.push_back({target, t->frames()});
    if (target == 1) {
      inDone = true;
      cv.notify_all();
      cv.wait(lock, [&] { return release; });
    }
  });
  const DataPtr two = wavetableData(sawToSquare());
  CHECK(tb.waitFor(std::vector<uint32_t>{5}, 0.0));  // nothing submitted for it: nothing to wait for
  tb.submit(1, jobFor(two, {}));
  {
    std::unique_lock lock(m);
    REQUIRE(cv.wait_for(lock, std::chrono::seconds(30), [&] { return inDone; }));
  }
  // Queued while the worker is busy: a baked job for target 2 (an instance being dragged), then target 3's (new).
  tb.submit(2, jobFor(two, {0.0, 0.0, 0.4, 0.0, 0.0}));
  tb.submit(3, jobFor(wavetableData(sawToSquare()), {}));  // unbaked: one full build, no preview
  bool waited = false;
  std::thread waiter([&] { waited = tb.waitFor(std::vector<uint32_t>{3}, 30.0); });
  while (tb.stats().urgentWaits == 0) std::this_thread::yield();  // the wait is registered: release the worker
  {
    std::lock_guard lock(m);
    release = true;
  }
  cv.notify_all();
  waiter.join();
  CHECK(waited);
  {
    std::lock_guard lock(m);
    // Target 3 was built before target 2, which was queued first; 2's job had not run when the wait returned.
    REQUIRE(got.size() >= 2u);
    CHECK(got[0].target == 1u);
    CHECK(got[1].target == 3u);
    for (const Got& g : got) CHECK(g.target != 2u);
  }
  CHECK(tb.waitFor(std::vector<uint32_t>{3}, 0.0));  // delivered: returns at once
  REQUIRE(tb.waitIdle());
  std::lock_guard lock(m);
  CHECK(got.back().target == 2u);
  CHECK(got.back().frames == kWtDefaultFrames);
}

// The rate a drag is heard at, wall-clock: the perf tier (TMM.13-fix1 M2: it failed the default tier under suite load,
// 3 previews of 30 steps while the full bake took 956 ms).
TEST_CASE("wavetable: TableBuilder previews — a slow (baked) job is heard first as an 8-frame preview, the full table once the drag pauses" *
          doctest::test_suite("perf")) {
  using Clock = std::chrono::steady_clock;
  // SW.P4: the best of up to 3 drags. Each preview builds in 3 … 13 ms, so a quiet run hears all 30 steps; a run on a
  // shared machine once had one 895 ms stall (2 previews). A builder that does not preview fails every run.
  for (int attempt = 0; attempt < 3; ++attempt) {
    std::mutex m;
    struct Got {
      uint64_t key;
      uint32_t frames;
      Clock::time_point at;
    };
    std::vector<Got> got;
    std::vector<std::shared_ptr<const dsp::FrameTable>> keep;
    TableBuilder tb([&](uint32_t, uint64_t key, std::shared_ptr<const dsp::FrameTable> t) {
      std::lock_guard lock(m);
      got.push_back({key, t->frames(), Clock::now()});
      keep.push_back(std::move(t));
    });
    const DataPtr two = wavetableData(sawToSquare(128));
    // Policy: unbaked 128 frames is fast enough (≈ 20 ms) to build in full; a bake of ≥ 96 frames (WT.1) is previewed;
    // one keyframe never.
    CHECK_FALSE(TableBuilder::wantsPreview(jobFor(two, {}).spec));
    CHECK(TableBuilder::wantsPreview(jobFor(two, {0.0, 0.0, 0.3, 0.0, 0.0}).spec));
    // A fold drag at 60 Hz for ≈ 0.5 s: each step's preview arrives quickly; the full table follows the last step.
    std::vector<std::pair<uint64_t, Clock::time_point>> sent;
    const auto t0 = Clock::now();
    for (int i = 1; i <= 30; ++i) {
      TableJob j = jobFor(two, {0.0, 0.0, 0.02 * i, 0.0, 0.0});
      sent.emplace_back(j.key, Clock::now());
      tb.submit(7, std::move(j));
      std::this_thread::sleep_until(t0 + std::chrono::microseconds(16667 * i));
    }
    const uint64_t last = sent.back().first;
    // The full build waits for the pause (kPreviewSettle) and then arrives on its own (no waitIdle).
    for (int i = 0; i < 400; ++i) {
      {
        std::lock_guard lock(m);
        if (!got.empty() && got.back().key == last && got.back().frames == 128u) break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    std::lock_guard lock(m);
    REQUIRE(!got.empty());
    CHECK(got.back().key == last);
    CHECK(got.back().frames == 128u);  // the full table last
    CHECK(tb.cached(last) == keep.back());         // only full tables are cached
    // Latency per step: submit → first delivery of that key (a preview, or the full table).
    std::vector<double> lat;
    size_t previews = 0;
    for (const auto& [key, at] : sent)
      for (const Got& g : got)
        if (g.key == key) {
          lat.push_back(std::chrono::duration<double, std::milli>(g.at - at).count());
          break;
        }
    for (const Got& g : got) previews += g.frames == TableBuilder::kPreviewFrames ? 1u : 0u;
    if (previews < 5 && attempt < 2) {  // (a stalled run: tried again)
      MESSAGE("attempt " << attempt + 1 << ": " << previews << " previews; preview build max " << tb.stats().maxPreviewMs << " ms");
      continue;
    }
    std::sort(lat.begin(), lat.end());
    REQUIRE(!lat.empty());
    const TableBuilder::Stats st = tb.stats();
    MESSAGE("fold drag, 30 steps at 60 Hz: " << lat.size() << " steps heard (" << previews << " previews, " << st.built
                                             << " full builds), latency median " << lat[lat.size() / 2] << " ms, max "
                                             << lat.back() << " ms; preview build " << st.lastPreviewMs << " ms (max "
                                             << st.maxPreviewMs << "), full " << st.lastBuildMs << " ms");
    CHECK(st.built == 1);             // one full table: when the drag stopped
    CHECK(previews >= 5);
    CHECK(st.built + st.shared + st.replaced == st.submitted);
    break;
  }
}

TEST_CASE("wavetable: focused previews (TMM.16) — over the last table, the frames read and the keyframe redrawn equal the full table") {
  using Clock = std::chrono::steady_clock;
  std::mutex m;
  struct Got {
    uint64_t key;
    std::shared_ptr<const dsp::FrameTable> table;
  };
  std::vector<Got> got;
  TableBuilder tb([&](uint32_t, uint64_t key, std::shared_ptr<const dsp::FrameTable> t) {
    std::lock_guard lock(m);
    got.push_back({key, std::move(t)});
  });
  // Five keyframes, a baked fold and a Mirror warp (the bug report's setup), read at position 0.6.
  WavetableData d;
  const dsp::BasicCycle shapes[5] = {dsp::BasicCycle::Saw, dsp::BasicCycle::Square, dsp::BasicCycle::Triangle,
                                     dsp::BasicCycle::Pulse25, dsp::BasicCycle::Sine};
  for (int i = 0; i < 5; ++i) d.keyframes.push_back({0.25f * static_cast<float>(i), cycleOf(shapes[i])});
  d.frames = 128;  // WT.1: previews are for baked tables of kPreviewMinBakedFrames or more
  const std::vector<double> params{0.0, 0.6, 0.55, -0.45, 0.0};
  const std::vector<double> settings{0.0, 1.0, 0.0};  // Phase mode, Mirror
  TableJob j0 = jobFor(wavetableData(d), params, settings);
  CHECK(j0.focus == doctest::Approx(0.6f));
  REQUIRE(TableBuilder::wantsPreview(j0.spec));
  tb.submit(1, std::move(j0));
  REQUIRE(tb.waitIdle());  // the full table: what the next preview builds over
  // A stroke on keyframe 2 (at 0.5): the job's preview rebuilds the frames around 0.6 and around 0.5.
  WavetableData e = d;
  for (uint32_t i = 300; i < 1400; ++i) e.keyframes[2].cycle[i] = 0.8f - 0.001f * static_cast<float>(i - 300);
  const DataPtr de = wavetableData(e);
  TableJob j1 = jobFor(de, params, settings);
  TableJob j0again = jobFor(wavetableData(d), params, settings);
  std::vector<uint32_t> focus;
  TableBuilder::focusFrames(j1, &j0again, focus);
  // 0.6·127 = 76.2: the reader's pair 76, 77; keyframe 2 at 0.5 (63.5): 63, 64; one each side of the position: 75, 78.
  CHECK(focus == std::vector<uint32_t>{63, 64, 75, 76, 77, 78});
  const uint64_t key1 = j1.key;
  tb.submit(1, std::move(j1));
  std::shared_ptr<const dsp::FrameTable> preview;
  for (const auto until = Clock::now() + std::chrono::seconds(20); Clock::now() < until && !preview;) {
    {
      std::lock_guard lock(m);
      for (const Got& g : got)
        if (g.key == key1) preview = g.table;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  REQUIRE(preview != nullptr);
  CHECK(tb.stats().focused == 1u);
  CHECK(preview->frames() == 128u);
  // The full table of the new state, built directly.
  TableJob direct = jobFor(de, params, settings);
  dsp::FrameTableBuilder b;
  auto full = b.build(direct.spec);
  REQUIRE(full.ok());
  // Read where the voices read (0.6) and on the redrawn keyframe (0.5): the preview is the full table there.
  double worst = 0.0;
  for (const double u : {0.6, 0.5, 0.596, 0.604})  // (within the frame each side: 75.7, 76.7 of 127)
    for (uint32_t level : {0u, 5u})
      for (int i = 0; i < 64; ++i) {
        const double ph = (i + 0.37) / 64.0;
        worst = std::max(worst, std::fabs(dsp::readFrameTableReference(preview->view(), ph, u, level) -
                                          dsp::readFrameTableReference(full.value().view(), ph, u, level)));
      }
  MESSAGE("focused preview vs the full table where it is read: " << worst);
  CHECK(worst <= 1e-6);
  // The rest keeps the previous table until the full build (which follows once the drag pauses).
  REQUIRE(tb.waitIdle());
  {
    std::lock_guard lock(m);
    REQUIRE(!got.empty());
    CHECK(got.back().key == key1);
    CHECK(got.back().table->frames() == 128u);
    got.clear();
  }
  // forget(): a later preview for the target never builds over an earlier instance's table (none to build over:
  // TMM.9's 8-frame preview first).
  tb.forget(1);
  WavetableData f = e;
  f.keyframes[2].cycle[5] = 0.25f;
  tb.submit(1, jobFor(wavetableData(f), params, settings));
  REQUIRE(tb.waitIdle());
  std::lock_guard lock(m);
  REQUIRE(got.size() == 2u);
  CHECK(got[0].table->frames() == TableBuilder::kPreviewFrames);
  CHECK(got[1].table->frames() == 128u);
  CHECK(tb.stats().focused == 1u);
}

namespace {

namespace fs = std::filesystem;

fs::path writeTemp(const std::string& name, const std::string& text) {
  const fs::path p = fs::temp_directory_path() / ("pq_test_wt_" + name);
  std::ofstream(p, std::ios::binary) << text;
  return p;
}

std::vector<float> render(const fs::path& file) {
  pqc::RenderOptions o;
  o.notes = "60@0:0.4";
  o.seconds = 0.5;
  engine::BufferSink sink;
  auto r = pqc::renderFile(file, o, sink);
  REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
  REQUIRE(sink.channels.size() == 1);
  return sink.channels[0];
}

}  // namespace

TEST_CASE("wavetable: a standalone .pqp renders in pqc, bit-identical to the hand-written atoms") {
  // TMM.10-fix1: the note's phase is wired in (an unwired x is phase 0: no implicit note).
  const fs::path wt = writeTemp("wt.pqp",
                                "patch W {\n  out out : audio voice mono\n  wt1 = meta_wavetable(phasor(voice.hz))\n  out = wt1\n}\n");
  const fs::path ref = writeTemp("ref.pqp",
                                 "patch R {\n  out out : audio voice mono\n  out = wavetable_pos(phasor(voice.hz), 0)\n}\n");
  const std::vector<float> a = render(wt), b = render(ref);
  REQUIRE(a.size() == b.size());
  float peak = 0.0f;
  size_t diff = 0;
  for (size_t i = 0; i < a.size(); ++i) {
    peak = std::max(peak, std::fabs(a[i]));
    diff += a[i] != b[i] ? 1 : 0;
  }
  CHECK(peak > 0.9f);  // the engine's default table: a sine
  CHECK(diff == 0);
}

TEST_CASE("wavetable (WT.1): a bake built in parallel over the helpers equals the one-thread build") {
  std::mutex m;
  std::shared_ptr<const dsp::FrameTable> got;
  TableBuilder tb([&](uint32_t, uint64_t, std::shared_ptr<const dsp::FrameTable> t) {
    std::lock_guard lock(m);
    got = std::move(t);
  });
  WavetableData d;
  d.keyframes.push_back({0.0f, cycleOf(dsp::BasicCycle::Saw)});
  d.keyframes.push_back({0.6f, cycleOf(dsp::BasicCycle::Square)});
  d.keyframes.push_back({1.0f, cycleOf(dsp::BasicCycle::Triangle)});
  d.frames = 61;  // not a multiple of eight: the last run is short
  const DataPtr data = wavetableData(d);
  const std::vector<double> params{0.0, 0.37, 0.2, 0.3, 0.1};
  const std::vector<double> settings{0.0, 2.0, 0.0};  // Phase mode, pulse width
  TableJob j = jobFor(data, params, settings);
  REQUIRE(j.spec.bake.active());
  REQUIRE_FALSE(j.spec.antiderivative);
  REQUIRE_FALSE(TableBuilder::wantsPreview(j.spec));  // fewer than kPreviewMinBakedFrames: built in full per step
  tb.submit(1, std::move(j));
  REQUIRE(tb.waitIdle());
  TableJob direct = jobFor(data, params, settings);
  dsp::FrameTableBuilder b;
  auto one = b.build(direct.spec);
  REQUIRE(one.ok());
  std::lock_guard lock(m);
  REQUIRE(got != nullptr);
  REQUIRE(got->frames() == 61u);
  MESSAGE("helpers: " << tb.helpers());
  double worst = 0.0;
  const dsp::FrameTableLayout& L = got->layout();
  for (uint32_t f = 0; f < 61; ++f)
    for (uint32_t l = 0; l < L.levels; ++l) {
      const auto a = got->row(f, l), r = one.value().row(f, l);
      for (size_t i = 0; i < a.size(); ++i) worst = std::max(worst, static_cast<double>(std::fabs(a[i] - r[i])));
    }
  MESSAGE("parallel vs one thread, every row: " << worst);
  CHECK(worst <= 1e-6);
  CHECK_FALSE(got->isSine());
}

TEST_CASE("wavetable (WT.1): a fold drag on the ticket's table — every step a whole new table" * doctest::test_suite("perf")) {
  using Clock = std::chrono::steady_clock;
  // The ticket's instance (bug_reports 2026-12-09_17-16-07): two keyframes (saw at 0, a square at 0.6), 64 frames,
  // read at position 0.37, fold dragged.
  WavetableData d;
  d.keyframes.push_back({0.0f, cycleOf(dsp::BasicCycle::Saw)});
  d.keyframes.push_back({0.6f, cycleOf(dsp::BasicCycle::Square)});
  d.gaps = {dsp::GapMode::Spectral};
  const DataPtr data = wavetableData(d);
  auto ms = [](Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
  {  // One thread: the builder alone.
    dsp::FrameTableBuilder b;
    TableJob j = jobFor(data, {0.0, 0.37, 0.27, 0.0, 0.0});
    auto t = b.build(j.spec);
    REQUIRE(t.ok());
    const auto t0 = Clock::now();
    REQUIRE(b.buildInto(j.spec, t.value()).ok());
    MESSAGE("one thread: full 64-frame bake (fold 0.27) " << ms(t0, Clock::now()) << " ms");
  }
  std::mutex m;
  std::vector<std::pair<uint64_t, Clock::time_point>> got;
  std::vector<std::shared_ptr<const dsp::FrameTable>> keep;
  TableBuilder tb([&](uint32_t, uint64_t key, std::shared_ptr<const dsp::FrameTable> t) {
    std::lock_guard lock(m);
    CHECK(t->frames() == kWtDefaultFrames);  // never a preview: the whole table each time
    got.emplace_back(key, Clock::now());
    keep.push_back(std::move(t));
  });
  tb.submit(1, jobFor(data, {0.0, 0.37, 0.0, 0.0, 0.0}));
  REQUIRE(tb.waitIdle());
  std::vector<std::pair<uint64_t, Clock::time_point>> sent;
  const auto t0 = Clock::now();
  for (int i = 1; i <= 60; ++i) {
    TableJob j = jobFor(data, {0.0, 0.37, 0.005 * i, 0.0, 0.0});
    sent.emplace_back(j.key, Clock::now());
    tb.submit(1, std::move(j));
    std::this_thread::sleep_until(t0 + std::chrono::microseconds(16667 * i));
  }
  REQUIRE(tb.waitIdle());
  std::lock_guard lock(m);
  // Latency per step heard: submit → delivery of that key, or of a later step's (newest wins) for steps replaced.
  std::vector<double> lat;
  for (const auto& sn : sent)
    for (const auto& g : got)
      if (g.second >= sn.second) {
        lat.push_back(ms(sn.second, g.second));
        break;
      }
  std::sort(lat.begin(), lat.end());
  REQUIRE(!lat.empty());
  const TableBuilder::Stats st = tb.stats();
  MESSAGE("fold drag, 60 steps at 60 Hz, " << tb.helpers() << " helpers: " << st.built - 1 << " whole tables delivered, "
                                           << st.replaced << " steps replaced by a newer one; submit -> next table median "
                                           << lat[lat.size() / 2] << " ms, max " << lat.back() << " ms; full build "
                                           << st.lastBuildMs << " ms (max " << st.maxBuildMs << ")");
  CHECK(got.back().first == sent.back().first);
}

TEST_CASE("wavetable (WT.4): Print bakes the shaping into the frame the position reads; every other keyframe untouched") {
  // params: phase, position, fold, warp, sync (pd, drive, bias at 0). Tables built from (data, shaping), from (printed
  // data, the shaping reset) and from (data, the shaping reset), compared per frame and level.
  auto reset = [](std::vector<double> params) {
    params.resize(wavetableType().params.size(), 0.0);
    for (size_t i = 0; i < wavetableType().params.size(); ++i)
      if (wavetableType().params[i].bakeable) params[i] = wavetableType().params[i].def;
    return params;
  };
  auto tableOf = [](const DataPtr& data, const std::vector<double>& params, const std::vector<double>& settings) {
    const TableJob j = jobFor(data, params, settings);
    dsp::FrameTableBuilder b;
    auto t = b.build(j.spec);
    REQUIRE(t.ok());
    return std::move(t.value());
  };
  // max |a - b| over frame fa of `a` and fb of `b` at level l; the relative error energy in dB.
  auto diff = [](const dsp::FrameTable& a, uint32_t fa, const dsp::FrameTable& b, uint32_t fb, uint32_t l, double* relDb = nullptr) {
    const auto x = a.row(fa, l), y = b.row(fb, l);
    REQUIRE(x.size() == y.size());
    double worst = 0.0, se = 0.0, sr = 0.0;
    for (size_t i = 0; i < x.size(); ++i) {
      worst = std::max(worst, static_cast<double>(std::fabs(x[i] - y[i])));
      se += (x[i] - y[i]) * (x[i] - y[i]);
      sr += x[i] * x[i];
    }
    if (relDb != nullptr) *relDb = 10.0 * std::log10(std::max(se, 1e-30) / std::max(sr, 1e-30));
    return worst;
  };

  SUBCASE("the user's case: a sine at both ends, warp up, position at the far end -> the far end holds the warped sine, "
          "the near end is still a plain sine") {
    WavetableData w;
    w.keyframes.push_back({0.0f, cycleOf(dsp::BasicCycle::Sine)});
    w.keyframes.push_back({1.0f, cycleOf(dsp::BasicCycle::Sine)});
    w.gaps = {dsp::GapMode::Spectral};
    const DataPtr data = wavetableData(w);
    const std::vector<double> params{0.0, 1.0, 0.0, 0.7, 0.0};
    auto printed = wavetablePrint(data, params, {}, 48000.0);
    REQUIRE(printed.ok());
    const WavetableData& p = printed->data;
    // Data: still two keyframes; the far one printed (and the one reported), the near one bit for bit the sine it was.
    REQUIRE(p.keyframes.size() == 2u);
    CHECK(printed->keyframe == 1u);
    CHECK(p.keyframes[0].position == 0.0f);
    CHECK(p.keyframes[1].position == 1.0f);
    CHECK(p.keyframes[0].cycle == w.keyframes[0].cycle);
    CHECK(p.keyframes[1].cycle != w.keyframes[1].cycle);
    CHECK(p.gaps == w.gaps);
    CHECK(p.frames == w.frames);
    // The table built from it with the knobs at their defaults: its far end is the shaped table's far end.
    const dsp::FrameTable shaped = tableOf(data, params, {});
    const dsp::FrameTable after = tableOf(wavetableData(p), reset(params), {});
    const dsp::FrameTable plain = tableOf(data, reset(params), {});
    const uint32_t last = shaped.frames() - 1;
    REQUIRE(after.frames() == shaped.frames());
    for (uint32_t l = 0; l < shaped.layout().levels; ++l) CHECK(diff(after, last, shaped, last, l) <= 2e-5);  // WT.5
    // The warped sine is not a sine; the near end did not change: frame 0 is the plain sine table's (every level).
    CHECK(diff(after, last, plain, last, 0) > 0.05);
    for (uint32_t l = 0; l < plain.layout().levels; ++l) CHECK(diff(after, 0, plain, 0, l) <= 2e-6);
    MESSAGE("printed frame vs shaped (level 0): " << diff(after, last, shaped, last, 0)
                                                  << "; vs the plain sine: " << diff(after, last, plain, last, 0));
  }
  SUBCASE("position between keyframes: a keyframe inserted at the nearest dense frame, the gap's mode both sides") {
    const WavetableData w = sawToSquare();  // saw at 0, square at 1, Crossfade
    const DataPtr data = wavetableData(w);
    const std::vector<double> params{0.0, 0.37, 0.2, 0.4, 0.15};
    const std::vector<double> settings{0.0, 1.0, 0.0};
    auto printed = wavetablePrint(data, params, settings, 48000.0);
    REQUIRE(printed.ok());
    const WavetableData& p = printed->data;
    const auto f = static_cast<uint32_t>(std::lround(0.37 * (kWtDefaultFrames - 1)));  // 23
    REQUIRE(p.keyframes.size() == 3u);
    CHECK(printed->keyframe == 1u);
    CHECK(p.keyframes[1].position == static_cast<float>(static_cast<double>(f) / (kWtDefaultFrames - 1)));
    CHECK(p.keyframes[0].cycle == w.keyframes[0].cycle);
    CHECK(p.keyframes[2].cycle == w.keyframes[1].cycle);
    CHECK(p.gaps == std::vector<dsp::GapMode>{dsp::GapMode::Crossfade, dsp::GapMode::Crossfade});
    const dsp::FrameTable shaped = tableOf(data, params, settings);
    const dsp::FrameTable after = tableOf(wavetableData(p), reset(params), settings);
    const dsp::FrameTable plain = tableOf(data, reset(params), settings);
    for (uint32_t l = 0; l < shaped.layout().levels; ++l) CHECK(diff(after, f, shaped, f, l) <= 2e-5);  // WT.5: every level
    // The ends are the saw and the square as they were (unshaped).
    for (uint32_t l = 0; l < plain.layout().levels; ++l) {
      CHECK(diff(after, 0, plain, 0, l) <= 2e-6);
      CHECK(diff(after, kWtDefaultFrames - 1, plain, kWtDefaultFrames - 1, l) <= 2e-6);
    }
  }
  SUBCASE("Shape mode (the full-band bake): the printed frame equals the shaped one at every level") {
    const DataPtr data = wavetableData(sawToSquare());
    const std::vector<double> params{0.0, 0.0, 0.25, -0.3, 0.0};
    const std::vector<double> settings{1.0, 0.0, 0.0};
    auto printed = wavetablePrint(data, params, settings, 48000.0);
    REQUIRE(printed.ok());
    CHECK(printed->data.keyframes.size() == 2u);  // position 0: the saw keyframe replaced
    CHECK(printed->keyframe == 0u);
    CHECK(printed->data.keyframes[1].cycle == sawToSquare().keyframes[1].cycle);
    const dsp::FrameTable shaped = tableOf(data, params, settings);
    const dsp::FrameTable after = tableOf(wavetableData(printed->data), reset(params), settings);
    double worst = 0.0;
    for (uint32_t l = 0; l < shaped.layout().levels; ++l) worst = std::max(worst, diff(after, 0, shaped, 0, l));
    MESSAGE("Shape mode: worst over every level " << worst);
    CHECK(worst <= 2e-5);
  }
  SUBCASE("WT.5: Phase mode prints exactly at every level, rich sources included (Q?-WT.2-a)") {
    // A saw (and a saw -> square table read between its keyframes) shaped by each control; the printed table against
    // the shaped one, every mip level: the relative error energy ≤ −80 dB (float rounding: ≈ −130 dB).
    struct Case {
      const char* name;
      std::vector<double> params;  // phase, position, fold, warp, sync, pd, drive, bias
      double warpMode;
    };
    const Case cases[] = {
        {"fold 0.1", {0.0, 0.0, 0.1, 0.0, 0.0, 0.0, 0.0, 0.0}, 0.0},
        {"fold 0.6", {0.0, 0.0, 0.6, 0.0, 0.0, 0.0, 0.0, 0.0}, 0.0},
        {"sync 0.4", {0.0, 0.0, 0.0, 0.0, 0.4, 0.0, 0.0, 0.0}, 0.0},
        {"bend 0.5", {0.0, 0.0, 0.0, 0.5, 0.0, 0.0, 0.0, 0.0}, 0.0},
        {"pd 0.6", {0.0, 0.0, 0.0, 0.0, 0.0, 0.6, 0.0, 0.0}, 0.0},
        {"drive 0.5", {0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.5, 0.0}, 0.0},
        {"mirror 0.4 + fold 0.2 + bias 0.3, between keyframes", {0.0, 0.37, 0.2, 0.4, 0.0, 0.0, 0.0, 0.3}, 1.0},
    };
    WavetableData one;
    one.keyframes.push_back({0.0f, cycleOf(dsp::BasicCycle::Saw)});
    const DataPtr sawData = wavetableData(one), twoData = wavetableData(sawToSquare());
    for (const Case& c : cases) {
      const std::string name = c.name;
      CAPTURE(name);
      const DataPtr data = c.params[1] == 0.0 ? sawData : twoData;
      const std::vector<double> settings{0.0, c.warpMode, 0.0};
      auto printed = wavetablePrint(data, c.params, settings, 48000.0);
      REQUIRE(printed.ok());
      const dsp::FrameTable shaped = tableOf(data, c.params, settings);
      const dsp::FrameTable after = tableOf(wavetableData(printed->data), reset(c.params), settings);
      const uint32_t f = shaped.frames() > 1 ? static_cast<uint32_t>(std::lround(c.params[1] * (shaped.frames() - 1))) : 0u;
      double worst = -400.0, rel = 0.0;
      for (uint32_t l = 0; l < shaped.layout().levels; ++l) {
        (void)diff(after, f, shaped, f, l, &rel);
        worst = std::max(worst, rel);
      }
      MESSAGE("Phase mode Print, " << name << ": worst level " << worst << " dB");
      CHECK(worst <= -80.0);
    }
  }
  SUBCASE("WT.5: Print with Normalise on keeps the level heard (Q?-WT.4-a)") {
    // A quiet saw (peak 0.5) and a square, Normalise on; drive 0.4 lowers nothing but reshapes, fold 0.05 lowers the
    // peak (sin(θ·v)/sin θ) — either way the table built from the printed data is the shaped one.
    WavetableData w = sawToSquare();
    for (float& v : w.keyframes[0].cycle) v *= 0.5f;
    w.normalise = true;
    const DataPtr data = wavetableData(w);
    for (const std::vector<double>& params : {std::vector<double>{0.0, 0.5, 0.05, 0.0, 0.0, 0.0, 0.0, 0.0},
                                              std::vector<double>{0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.4, 0.0}}) {
      auto printed = wavetablePrint(data, params, {}, 48000.0);
      REQUIRE(printed.ok());
      CHECK_FALSE(printed->data.normalise);
      const dsp::FrameTable shaped = tableOf(data, params, {});
      const dsp::FrameTable after = tableOf(wavetableData(printed->data), reset(params), {});
      const dsp::FrameTable plain = tableOf(data, reset(params), {});
      // The printed frame is the shaped one; the ends (the other keyframes, scaled as Normalise scaled them) are the
      // unshaped table's.
      const uint32_t f = static_cast<uint32_t>(std::lround(params[1] * (kWtDefaultFrames - 1))), last = kWtDefaultFrames - 1;
      double worst = 0.0;
      for (uint32_t l = 0; l < shaped.layout().levels; ++l) {
        worst = std::max(worst, diff(after, f, shaped, f, l));
        if (f != 0) worst = std::max(worst, diff(after, 0, plain, 0, l));
        worst = std::max(worst, diff(after, last, plain, last, l));
      }
      MESSAGE("Normalise on, the printed frame and the ends, every level: " << worst);
      CHECK(worst <= 2e-5);
    }
  }
  SUBCASE("one sine keyframe folded (the WT.2 ticket's flow): its cycle replaced, the same table at level 0") {
    const DataPtr sine = wavetableDefaultData();
    for (const std::vector<double>& params : {std::vector<double>{0.0, 0.0, 0.3, 0.0, 0.0},
                                              std::vector<double>{0.0, 0.6, 0.6, 0.0, 0.0},
                                              std::vector<double>{0.0, 0.0, 0.2, 0.5, 0.0}}) {
      auto printed = wavetablePrint(sine, params, {}, 48000.0);
      REQUIRE(printed.ok());
      CHECK(printed->data.keyframes.size() == 1u);
      CHECK(printed->keyframe == 0u);
      CHECK(printed->data.keyframes[0].position == 0.0f);
      const dsp::FrameTable shaped = tableOf(sine, params, {});
      const dsp::FrameTable after = tableOf(wavetableData(printed->data), reset(params), {});
      CHECK(diff(after, 0, shaped, 0, 0) <= 2e-5);
    }
  }
  SUBCASE("nothing to print: the controls at their defaults") {
    const std::vector<double> rest{0.0, 0.5, 0.0, 0.0, 0.0};
    CHECK_FALSE(wavetablePrint(wavetableDefaultData(), rest, {}, 48000.0).ok());
  }
}
