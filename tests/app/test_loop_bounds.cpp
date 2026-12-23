// FD.1b (pq/graph/schedule.h "Run-time bounds"): feedback loops through the STOCK Delay Tap, built through the document
// as the node menu builds them and played through the link. The Tap's Time reaches 0 and its sync time divides by the
// tempo, so the compiler has no bound for it; the loop asks the Tap's delay line for its tap age while it runs.
//   - Delay Tap → VCA → back: the unit's loop is run-time bounded, and renders bit for bit what the per-sample schedule
//     of the same project renders (LinkConfig::maxLoopSubBlock = 1), on the interpreter and on the JIT, at blocks of
//     1 / 37 / 64 / 1024, while Time is swept 500 ms → 0 → 500 ms, in both Glide modes;
//   - a mode switch (ms ↔ sync), sync steps and tempo changes in sync mode, through delay_fade's crossfade and glide;
//   - an 8-lane FDN: Lanes 8 → Delay Tap (a Spread into Time) → Matrix (2 stages) → VCA → back, its Spread, Time and
//     Smear moved while it plays;
//   - a slow modulator (an LFO-rate sine from outside the loop) on Time; a Time driven by the loop's own signal stays
//     per sample.
// Every block is processed inside RtScope (no allocation on the audio thread).
#include <doctest/doctest.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <map>

#include "lanes_fixture.h"
#include "pq/document/lower.h"
#include "pq/engine/project_compile.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/modules.h"
#include "pq/document/modules_effects.h"
#include "pq/document/modules_lanes.h"

using namespace pq;
using namespace pq::doc;
using namespace lanes_fixture;

namespace {

// What a case's script moves.
struct Roles {
  DelayTapRoles tap;
  VcaRoles vca;
  SpreadRoles spread;
  MatrixRoles matrix;
};
using Build = std::function<void(Circuit&, Roles&)>;
// The fixture's song, and the names of the block set it was pasted from (by the set's ids).
struct NamedSong : lanes_fixture::Song {
  std::map<uint64_t, std::string> names;
  void placeNamed(const BlockSet& set) {
    for (const DevicePtr& d : set.devices) names[d->id.value] = d->name;
    place(set);
  }
};
struct Step {
  size_t frame;  // applied before the first block that starts at or after it
  std::function<void(NamedSong&, const Roles&)> edit;
};

// The pasted value block that `was` (a role of the case's block set) became: the one with its name (the cases have one
// Delay Tap, VCA, Spread and Matrix each, so a role's name is unique among the value blocks).
DeviceId pastedValue(const NamedSong& s, DeviceId was) {
  REQUIRE(s.names.count(was.value) == 1);
  const std::string& name = s.names.at(was.value);
  DeviceId found;
  uint32_t n = 0;
  forEachDevice(*s.store.current(), [&](const Device& d, const Track&) {
    if (d.patch == kValueDevice && d.name == name) {
      found = d.id;
      ++n;
    }
  });
  REQUIRE_MESSAGE(n == 1, name << ": " << n << " value blocks");
  return found;
}
// Writes a value block's knob so that it gives `value` (its curve's units).
void setValue(NamedSong& s, DeviceId was, double value) {
  const DeviceId v = pastedValue(s, was);
  const Device& d = *findDevice(*s.store.current(), v).device;
  const dsp::Curve* c = d.curve(kValueParam);
  REQUIRE(c != nullptr);
  REQUIRE(s.store.dispatch(SetDeviceParam{v, std::string(kValueParam), dsp::curvePosition(*c, dsp::curveOutput(*c, value), 0.0)}).ok());
}
void setKnob(NamedSong& s, DeviceId was, double position) {
  REQUIRE(s.store.dispatch(SetDeviceParam{pastedValue(s, was), std::string(kValueParam), position}).ok());
}
void setTempo(NamedSong& s, double bpm) { REQUIRE(s.store.dispatch(SetTempoMap{{TempoPoint{0, bpm}}}).ok()); }

struct Played {
  std::vector<float> L, R;
  app::JitStats jit;
};

// A fresh song of `build`, played `frames` in blocks of `block` with `steps` applied on the way.
Played play(const Build& build, const std::vector<Step>& steps, size_t frames, uint32_t block, bool jit, bool perSample) {
  NamedSong s;
  IdSource ids;
  Circuit c(ids);
  Roles roles;
  build(c, roles);
  s.placeNamed(c.set);
  setTempo(s, 120.0);
  app::LinkConfig cfg;
  cfg.compileThread = false;
  cfg.sleepAfterMs = 0.0f;
  cfg.jit = jit;
  cfg.idleUnits = false;
  cfg.sampleRate = kRate;
  cfg.blockFrames = block;
  cfg.maxLoopSubBlock = perSample ? 1u : 0u;
  auto l = app::ProjectLink::create(cfg, s.store.current());
  REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
  std::unique_ptr<app::ProjectLink> link = std::move(*l);
  const ListenerId sub = s.store.subscribe([&](const StoreEvent& e) { link->onDocumentChange(e); });
  link->play(0);
  if (jit) REQUIRE(link->waitForJit());
  Played out;
  std::vector<float> lb(block), rb(block);
  size_t next = 0;
  for (size_t t = 0; t < frames; t += block) {
    bool edited = false;
    for (; next < steps.size() && steps[next].frame <= t; ++next) {
      steps[next].edit(s, roles);
      edited = true;
    }
    if (edited) link->flush();
    const auto n = static_cast<uint32_t>(std::min<size_t>(block, frames - t));
    float* ch[2] = {lb.data(), rb.data()};
    {
      RtScope rt;
      DenormalGuard dg;
      link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, n, static_cast<int64_t>(t)});
    }
    out.L.insert(out.L.end(), lb.begin(), lb.begin() + n);
    out.R.insert(out.R.end(), rb.begin(), rb.begin() + n);
  }
  CHECK(link->lastError().empty());
  out.jit = link->jitStats();
  s.store.unsubscribe(sub);
  return out;
}

bool sameBits(const Played& a, const Played& b) {
  return a.L.size() == b.L.size() && std::memcmp(a.L.data(), b.L.data(), a.L.size() * sizeof(float)) == 0 &&
         std::memcmp(a.R.data(), b.R.data(), a.R.size() * sizeof(float)) == 0;
}
double energy(const Played& p) {
  double e = 0.0;
  for (size_t i = 0; i < p.L.size(); ++i) e += static_cast<double>(p.L[i]) * p.L[i] + static_cast<double>(p.R[i]) * p.R[i];
  return e;
}

// The Loop regions of every unit of `build`'s project as the link compiles it: (sub-block, delay lines asked).
struct LoopInfo {
  uint32_t subBlock = 0, bounds = 0;
};
std::vector<LoopInfo> loopsOf(const Build& build, bool runtimeBounds = true) {
  NamedSong s;
  IdSource ids;
  Circuit c(ids);
  Roles roles;
  build(c, roles);
  s.placeNamed(c.set);
  LowerOptions lo;
  lo.library = &playback_fixture::unitsLibrary().library();
  lo.devices = &playback_fixture::unitsLibrary();
  lo.slotOf = [](TrackId) { return 0u; };
  lo.clipSlotOf = [](TrackId) { return 0u; };
  auto low = lower(*s.store.current(), lo);
  REQUIRE_MESSAGE(low.ok(), (low.ok() ? std::string() : low.error().message));
  engine::ProjectCompileOptions co;
  co.sampleRate = kRate;
  co.maxBlockFrames = 1024;
  co.runtimeLoopBounds = runtimeBounds;
  engine::ProjectCompiler compiler(co);
  auto built = compiler.build(low->graph);
  REQUIRE_MESSAGE(built.ok(), (built.ok() ? std::string() : built.error().message));
  std::vector<LoopInfo> loops;
  for (uint32_t u = 0; u < compiler.numUnits(); ++u)
    for (const graph::Region& r : compiler.unit(u).schedule->regions)
      if (r.kind == graph::RegionKind::Loop) loops.push_back({r.subBlock, r.numBounds});
  return loops;
}

// The run-time bounded schedule against the per-sample one, on both backends, at every block size; the interpreter
// against the JIT.
void checkCase(const Build& build, const std::vector<Step>& steps, size_t frames, std::initializer_list<uint32_t> blocks = {1024u, 64u, 37u, 1u}) {
  for (const uint32_t block : blocks) {
    CAPTURE(block);
    const Played ref = play(build, steps, frames, block, false, true);
    REQUIRE(energy(ref) > 1e-3);
    const Played interp = play(build, steps, frames, block, false, false);
    CHECK(sameBits(ref, interp));
    const Played jit = play(build, steps, frames, block, true, false);
    CHECK(jit.jit.published >= 1);
    CHECK(jit.jit.errors == 0);
    CHECK(sameBits(ref, jit));
    const Played jitRef = play(build, steps, frames, block, true, true);
    CHECK(sameBits(ref, jitRef));
  }
}

// A source: a 220 Hz sine plus a little noise.
DeviceId source(Circuit& c) {
  const DeviceId ph = c.atom("phasor"), sine = c.atom("sine"), noise = c.atom("noise"), quiet = c.atom("mul"), sum = c.atom("add");
  const DeviceId level = c.atom("mul");
  c.wire(c.konst(220.0), kValueOutput, ph, "hz");
  c.wire(ph, "out", sine, "phase");
  c.wire(noise, "out", quiet, "a");
  c.wire(c.konst(0.2), kValueOutput, quiet, "b");
  c.wire(sine, "out", sum, "a");
  c.wire(quiet, "out", sum, "b");
  c.wire(sum, "out", level, "a");
  c.wire(c.konst(0.25), kValueOutput, level, "b");
  return level;
}

// source → (+) → Delay Tap → out, Delay Tap → VCA (× 0.6) → back into the sum.
Build tapLoop(uint32_t glide, double seconds = 0.5, uint32_t mode = 0) {
  return [=](Circuit& c, Roles& r) {
    const DeviceId sum = c.atom("add");
    c.wire(source(c), "out", sum, "a");
    DelayTapOptions to;
    to.inGroup = c.group;
    to.time = dsp::curvePosition(delayTimeCurve(), seconds, 0.0);
    to.glide = glide;
    to.mode = mode;
    c.take(delayTapBlocks(c.ids, to, &r.tap));
    c.wire(sum, "out", r.tap.group, kMainPort);
    VcaOptions vo;
    vo.inGroup = c.group;
    vo.value = dsp::curvePosition(vcaCurve(), 0.6, 0.6);
    c.take(vcaBlocks(c.ids, vo, &r.vca));
    c.wire(r.tap.group, kMainPort, r.vca.group, kMainPort);
    c.wire(r.vca.group, kMainPort, sum, "b");
    c.out(r.tap.group, kMainPort);
  };
}

constexpr size_t kSeg = 2048;

}  // namespace

TEST_CASE("loop bounds: the stock Delay Tap → VCA loop asks its delay line while it runs (no compile-time bound)") {
  for (const uint32_t glide : {0u, 1u}) {
    CAPTURE(glide);
    const std::vector<LoopInfo> loops = loopsOf(tapLoop(glide));
    REQUIRE(loops.size() == 1);
    CHECK(loops[0].bounds == 1);
    CHECK(loops[0].subBlock == (1u << 20));  // nothing known at compile time caps it
    // On compile-time bounds alone (FD.1) it was a per-sample loop.
    const std::vector<LoopInfo> before = loopsOf(tapLoop(glide), false);
    REQUIRE(before.size() == 1);
    CHECK(before[0].bounds == 0);
    CHECK(before[0].subBlock == 1);
  }
}

TEST_CASE("loop bounds: Delay Tap → VCA, Time swept 500 ms → 0 → 500 ms — the per-sample schedule's bits, interpreter and JIT, every block size") {
  // 14 steps down to 0, four at 0 (the 1-sample loop), 14 back up: a new Time every 2048 frames.
  std::vector<Step> steps;
  for (size_t k = 0; k < 32; ++k) {
    const double x = k < 14 ? 1.0 - static_cast<double>(k + 1) / 14.0 : k < 18 ? 0.0 : static_cast<double>(k - 17) / 14.0;
    steps.push_back({(k + 1) * kSeg, [x](NamedSong& s, const Roles& r) { setValue(s, r.tap.time, 0.5 * x); }});
  }
  for (const uint32_t glide : {1u, 0u}) {  // Crossfade, Repitch
    CAPTURE(glide);
    checkCase(tapLoop(glide), steps, 34 * kSeg, glide == 1 ? std::initializer_list<uint32_t>{1024u, 64u, 37u, 1u} : std::initializer_list<uint32_t>{1024u, 37u});
  }
}

TEST_CASE("loop bounds: Delay Tap → VCA — a mode switch, sync steps and tempo changes in sync mode go through the crossfade bit for bit") {
  const std::vector<Step> steps = {
      {2 * kSeg, [](NamedSong& s, const Roles& r) { setKnob(s, r.tap.mode, 1.0); }},                                // ms → sync (1/4 at 120: 0.5 s … the same time)
      {3 * kSeg, [](NamedSong& s, const Roles& r) { setKnob(s, r.tap.sync, 10.0 / 20.0); }},                       // 1/8: 0.25 s (a jump: a crossfade)
      {4 * kSeg, [](NamedSong& s, const Roles&) { setTempo(s, 90.0); }},                                            // 1/3 s
      {5 * kSeg, [](NamedSong& s, const Roles&) { setTempo(s, 174.0); }},
      {6 * kSeg, [](NamedSong& s, const Roles& r) { setKnob(s, r.tap.sync, 0.0); }},                                // 1/64T: 3.6 ms at 174
      {7 * kSeg, [](NamedSong& s, const Roles&) { setTempo(s, 999.0); }},                                           // a few samples
      {8 * kSeg, [](NamedSong& s, const Roles& r) { setKnob(s, r.tap.sync, 13.0 / 20.0); }},
      {9 * kSeg, [](NamedSong& s, const Roles&) { setTempo(s, 60.0); }},
      {10 * kSeg, [](NamedSong& s, const Roles& r) { setValue(s, r.tap.time, 0.004); setKnob(s, r.tap.mode, 0.0); }},  // back to ms: 4 ms
      {11 * kSeg, [](NamedSong& s, const Roles& r) { setKnob(s, r.tap.glide, 0.0); setValue(s, r.tap.time, 0.03); }},  // Repitch, and a move
      {12 * kSeg, [](NamedSong& s, const Roles& r) { setKnob(s, r.tap.mode, 1.0); }},
      {12 * kSeg + 512, [](NamedSong& s, const Roles& r) { setKnob(s, r.tap.glide, 1.0); }},                        // mid-glide: back to Crossfade
      {13 * kSeg, [](NamedSong& s, const Roles& r) { setValue(s, r.vca.value, 0.9); }},                             // (the feedback knob: its gain ramps)
  };
  checkCase(tapLoop(1), steps, 15 * kSeg, {1024u, 64u, 37u});
}

TEST_CASE("loop bounds: an 8-lane FDN of Delay Taps (a Spread into Time, a Matrix with two stages, a VCA) — the taps are asked, the stage delays stay inside") {
  const Build fdn = [](Circuit& c, Roles& r) {
    const LaneModuleRoles fan = c.lanes(LaneModule::Lanes, 8, source(c));
    const DeviceId sum = c.atom("add");
    c.wire(fan.group, kMainPort, sum, "a");
    DelayTapOptions to;
    to.inGroup = c.group;
    to.time = 0.0;
    to.glide = 1;
    c.take(delayTapBlocks(c.ids, to, &r.tap));
    c.wire(sum, "out", r.tap.group, kMainPort);
    SpreadOptions so;  // seconds: 7 … 37 ms over the lanes
    so.inGroup = c.group;
    so.lanes = 8;
    so.shape = SpreadShape::Scatter;
    so.seed = 3;
    so.minCurve = so.maxCurve = dsp::curvePreset(dsp::CurvePreset::Linear, 0.0, 0.1);
    so.min = 0.007;
    so.max = 0.037;
    c.take(spreadBlocks(c.ids, so, &r.spread));
    c.addAfter(r.spread.group, "y", r.tap.time);
    MatrixOptions mo;
    mo.inGroup = c.group;
    mo.lanes = 8;
    mo.stages = 2;
    mo.guard = true;
    c.take(matrixBlocks(c.ids, mo, &r.matrix));
    c.wire(r.tap.group, kMainPort, r.matrix.group, kMainPort);
    VcaOptions vo;
    vo.inGroup = c.group;
    vo.value = dsp::curvePosition(vcaCurve(), 0.7, 0.7);
    c.take(vcaBlocks(c.ids, vo, &r.vca));
    c.wire(r.matrix.group, kMainPort, r.vca.group, kMainPort);
    c.wire(r.vca.group, kMainPort, sum, "b");
    c.out(c.lanes(LaneModule::Merge, 8, r.tap.group, kMainPort).group, kMainPort);
  };
  // One loop, its eight taps asked; the Matrix's stage delays (a few samples, allpass) are not cut.
  const std::vector<LoopInfo> loops = loopsOf(fdn);
  REQUIRE(loops.size() == 1);
  CHECK(loops[0].bounds == 8);
  CHECK(loops[0].subBlock == (1u << 20));
  const std::vector<LoopInfo> before = loopsOf(fdn, false);
  REQUIRE(before.size() == 1);
  CHECK(before[0].bounds == 0);
  CHECK(before[0].subBlock == 1);
  const std::vector<Step> steps = {
      {2 * kSeg, [](NamedSong& s, const Roles& r) { setKnob(s, r.spread.max, 0.6); }},     // the long lanes longer (crossfades)
      {3 * kSeg, [](NamedSong& s, const Roles& r) { setKnob(s, r.spread.min, 0.0); setKnob(s, r.spread.max, 0.0); }},  // every lane at 0: per sample
      {4 * kSeg, [](NamedSong& s, const Roles& r) { setValue(s, r.tap.time, 0.012); setKnob(s, r.spread.max, 0.25); }},  // 12 … 37 ms: recovered
      {5 * kSeg, [](NamedSong& s, const Roles& r) { setKnob(s, r.matrix.smear, 0.9); }},
      {6 * kSeg, [](NamedSong& s, const Roles& r) { setKnob(s, r.tap.glide, 0.0); setKnob(s, r.spread.max, 0.3); }},  // Repitch: every lane bends
      {7 * kSeg, [](NamedSong& s, const Roles& r) { setValue(s, r.tap.time, 0.0); setKnob(s, r.spread.min, 0.05); }},
  };
  checkCase(fdn, steps, 9 * kSeg, {1024u, 64u, 37u});
}

TEST_CASE("loop bounds: a slow modulator on Time from outside the loop is followed block by block; a Time the loop drives itself stays per sample") {
  // A 3 Hz sine × 1 ms into Time (a Units wire): an audio-rate time, complete before the loop runs.
  const Build wobble = [](Circuit& c, Roles& r) {
    tapLoop(1, 0.02)(c, r);
    const DeviceId ph = c.atom("phasor"), sine = c.atom("sine"), depth = c.atom("mul");
    c.wire(c.konst(3.0), kValueOutput, ph, "hz");
    c.wire(ph, "out", sine, "phase");
    c.wire(sine, "out", depth, "a");
    c.wire(c.konst(0.001), kValueOutput, depth, "b");
    c.addAfter(depth, "out", r.tap.time);
  };
  const std::vector<LoopInfo> loops = loopsOf(wobble);
  REQUIRE(loops.size() == 1);
  CHECK(loops[0].bounds == 1);
  const std::vector<Step> steps = {
      {2 * kSeg, [](NamedSong& s, const Roles& r) { setValue(s, r.tap.time, 0.25); }},
      {3 * kSeg, [](NamedSong& s, const Roles& r) { setValue(s, r.tap.time, 0.0005); }},   // the modulator takes it through the 1-sample floor
      {4 * kSeg, [](NamedSong& s, const Roles& r) { setValue(s, r.tap.time, 0.05); }},
      {5 * kSeg, [](NamedSong& s, const Roles& r) { setKnob(s, r.tap.glide, 0.0); }},      // Repitch with an audio-rate time: no bound while it moves
  };
  checkCase(wobble, steps, 7 * kSeg, {1024u, 64u, 37u});
  // The VCA's output (the loop's own signal) into Time: nothing outside the loop knows that time before the loop runs.
  const Build self = [](Circuit& c, Roles& r) {
    tapLoop(1, 0.02)(c, r);
    const DeviceId depth = c.atom("mul");
    c.wire(r.vca.group, kMainPort, depth, "a");
    c.wire(c.konst(0.001), kValueOutput, depth, "b");
    c.addAfter(depth, "out", r.tap.time);
  };
  const std::vector<LoopInfo> own = loopsOf(self);
  REQUIRE(own.size() == 1);
  CHECK(own[0].bounds == 0);
  CHECK(own[0].subBlock == 1);
}

// FD.10 / FD.11 (lanes.h "Lane tabs"): lanes of a block of the set (before it is placed) at knob positions (lane →
// position), each stored as its offset from the block's All.
void setLanes(Circuit& c, DeviceId block, const std::vector<std::pair<uint32_t, double>>& lanes) {
  for (DevicePtr& d : c.set.devices) {
    if (d->id != block) continue;
    auto n = std::make_shared<Device>(*d);
    const DeviceValue* all = d->param(kValueParam);
    for (const auto& [lane, pos] : lanes)
      n->params.push_back(DeviceValue{laneParamName(kValueParam, lane), pos - (all != nullptr ? all->value : 0.0)});
    std::sort(n->params.begin(), n->params.end(), [](const DeviceValue& a, const DeviceValue& b) { return a.name < b.name; });
    d = std::move(n);
    return;
  }
  FAIL("no such block in the set");
}
void setLane(NamedSong& s, DeviceId was, uint32_t lane, double seconds) {
  const DeviceId v = pastedValue(s, was);
  const dsp::Curve c = delayTimeCurve();
  auto e = ops::setLaneParam(*s.store.current(), v, lane, dsp::curvePosition(c, dsp::curveOutput(c, seconds), 0.0));
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(s.store.dispatch(e->command).ok());
}

TEST_CASE("loop bounds: FD.10 an 8-lane FDN whose per-lane delay times are the Tap's own lane offsets still runs on run-time bounds") {
  const Build fdn = [](Circuit& c, Roles& r) {
    const LaneModuleRoles fan = c.lanes(LaneModule::Lanes, 8, source(c));
    const DeviceId sum = c.atom("add");
    c.wire(fan.group, kMainPort, sum, "a");
    DelayTapOptions to;
    to.inGroup = c.group;
    to.time = dsp::curvePosition(delayTimeCurve(), 0.011, 0.0);
    to.glide = 1;
    c.take(delayTapBlocks(c.ids, to, &r.tap));
    // Lanes 1 … 7 their own time (lane 0 follows All: 11 ms): 13 … 37 ms.
    std::vector<std::pair<uint32_t, double>> lanes;
    for (uint32_t i = 1; i < 8; ++i) lanes.emplace_back(i, dsp::curvePosition(delayTimeCurve(), 0.013 + 0.004 * (i - 1), 0.0));
    setLanes(c, r.tap.time, lanes);
    c.wire(sum, "out", r.tap.group, kMainPort);
    MatrixOptions mo;
    mo.inGroup = c.group;
    mo.lanes = 8;
    mo.stages = 1;
    c.take(matrixBlocks(c.ids, mo, &r.matrix));
    c.wire(r.tap.group, kMainPort, r.matrix.group, kMainPort);
    VcaOptions vo;
    vo.inGroup = c.group;
    vo.value = dsp::curvePosition(vcaCurve(), 0.7, 0.7);
    c.take(vcaBlocks(c.ids, vo, &r.vca));
    c.wire(r.matrix.group, kMainPort, r.vca.group, kMainPort);
    c.wire(r.vca.group, kMainPort, sum, "b");
    c.out(c.lanes(LaneModule::Merge, 8, r.tap.group, kMainPort).group, kMainPort);
  };
  // The same loop as with one time for all: its eight taps asked, sub-blocked at run time (FD.1b).
  const std::vector<LoopInfo> loops = loopsOf(fdn);
  REQUIRE(loops.size() == 1);
  CHECK(loops[0].bounds == 8);
  CHECK(loops[0].subBlock == (1u << 20));
  // An offset and All moved while it plays (a param write each: no compile), a lane taken to 0 and back.
  const std::vector<Step> steps = {
      {2 * kSeg, [](NamedSong& s, const Roles& r) { setLane(s, r.tap.time, 5, 0.050); }},
      {3 * kSeg, [](NamedSong& s, const Roles& r) { setValue(s, r.tap.time, 0.020); }},  // All: every lane moves (FD.11)
      {4 * kSeg, [](NamedSong& s, const Roles& r) { setLane(s, r.tap.time, 3, 0.0); }},  // lane 3 at 0: per sample
      {5 * kSeg, [](NamedSong& s, const Roles& r) { setLane(s, r.tap.time, 3, 0.017); }},
  };
  checkCase(fdn, steps, 7 * kSeg, {1024u, 64u, 37u});
}

// AQ.23: a loop in a group with an OS setting (or with one module above 1x in it) runs oversampled, and no oversampled
// region had a sleep segment: its unit never reported a tail in progress (ProjectProgram::quiet), so after Stop the engine
// fell asleep in the first gap between two echoes that was longer than LinkConfig::sleepAfterMs, and the rest of them came
// at the next Play.
TEST_CASE("loop bounds (AQ.23): after Stop the echoes of an oversampled loop play to their end, then the track and the engine sleep") {
  DocumentStore store;
  store.setDeviceLibrary(&playback_fixture::unitsLibrary());
  auto run = [&](const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    const Status st = store.dispatch(e->command);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  };
  const ops::EditResult made = ops::createTrack(*store.current(), store.ids(), TrackKind::Midi, {}, "Synth");
  run(made);
  const TrackId track = made->tracks.at(0);
  REQUIRE(store.dispatch(AddClip{track, playback_fixture::clip(store.ids(), 0, 4 * kPpq, {playback_fixture::note(store.ids(), 0, kPpq / 4, 0)}, "Note")}).ok());
  // The instrument → (+) → Delay Tap (1 s) → out, the Tap → VCA (× 0.15) → back into the sum.
  IdSource ids;
  Circuit c(ids);
  Roles r;
  const DeviceId sum = c.atom("add");
  c.wire(c.group, kGroupInPort, sum, "a");
  DelayTapOptions to;
  to.inGroup = c.group;
  to.time = dsp::curvePosition(delayTimeCurve(), 1.0, 0.0);
  c.take(delayTapBlocks(c.ids, to, &r.tap));
  c.wire(sum, "out", r.tap.group, kMainPort);
  VcaOptions vo;
  vo.inGroup = c.group;
  vo.value = dsp::curvePosition(vcaCurve(), 0.15, 0.15);
  c.take(vcaBlocks(c.ids, vo, &r.vca));
  c.wire(r.tap.group, kMainPort, r.vca.group, kMainPort);
  c.wire(r.vca.group, kMainPort, sum, "b");
  c.out(r.tap.group, kMainPort);
  const ops::EditResult pasted = ops::pasteBlocks(*store.current(), store.ids(), track, c.set);
  run(pasted);
  run(ops::insertOnPath(*store.current(), store.ids(), pasted->devices.at(0), 1));
  REQUIRE(store.dispatch(SetDeviceSetting{pasted->devices.at(0), std::string(kGroupOversample), 3.0}).ok());  // 8x

  struct Run {
    std::vector<float> out;
    int64_t asleep = -1;  // the first frame the engine's idle gate was shut
  };
  auto play = [&](bool gate) {
    constexpr uint32_t kFrames = 256;
    app::LinkConfig cfg;
    cfg.compileThread = false;
    cfg.jit = false;
    cfg.sampleRate = kRate;
    cfg.blockFrames = kFrames;
    cfg.sleepAfterMs = gate ? 250.0f : 0.0f;
    cfg.idleUnits = gate;
    auto l = app::ProjectLink::create(cfg, store.current());
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    app::ProjectLink& link = **l;
    REQUIRE(link.waitForMetaTables());
    link.play(0);
    Run res;
    std::vector<float> L(kFrames), R(kFrames);
    for (int64_t t = 0; t < static_cast<int64_t>(16 * kRate); t += kFrames) {
      if (t / kFrames == 60) link.stop();  // 0.32 s
      float* ch[2] = {L.data(), R.data()};
      {
        RtScope rt;
        DenormalGuard dg;
        link.engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kFrames, t});
      }
      res.out.insert(res.out.end(), L.begin(), L.end());
      if (res.asleep < 0 && link.engine().asleep()) res.asleep = t;
    }
    CHECK(link.lastError().empty());
    return res;
  };
  const Run whole = play(false), gated = play(true);
  size_t gap = 0, longest = 0, echoes = 0;
  bool heard = false;
  for (const float x : whole.out) {
    if (std::fabs(x) <= 1e-6f) {  // (−120 dBFS: silence to the gate)
      ++gap;
      continue;
    }
    if (heard) longest = std::max(longest, gap);
    if (gap > static_cast<size_t>(0.3 * kRate)) ++echoes;
    heard = true;
    gap = 0;
  }
  CAPTURE(longest);
  REQUIRE(echoes >= 4);  // each after more silence than the gate waits for
  float worst = 0.0f;
  for (size_t i = 0; i < whole.out.size(); ++i) worst = std::max(worst, std::fabs(whole.out[i] - gated.out[i]));
  CHECK(worst <= 2e-6f);
  CHECK(whole.asleep == -1);
  CHECK(gated.asleep > static_cast<int64_t>(5 * kRate));  // and once they are over, it does sleep
}
