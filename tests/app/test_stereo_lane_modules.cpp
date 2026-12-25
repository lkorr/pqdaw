// SL.3 (docs/plans/SL.md "SL.3"; pq/document/lower.h "Replicated groups"): a module bound to a left / right pair on a
// cable of STEREO LANES runs once per lane. Through the link (the interpreter, every block inside RtScope; two cases
// also through the JIT), for the Utility, the Compressor, the Limiter, the Envelope Follower, an EQ in L/R and in M/S
// mode, the Stereo Imager (a curve, Wide ≠ 0; Linear and Minimum) and the Convolution Reverb:
//   - N = 4 stereo lanes in, each its own signal → lane k out IS the plain stereo module run on lane k's signal alone
//     (measured: the same bits; asserted within kSame of the peak)
//   - a lane value on lane k changes lane k — to what the plain module gives with its knob there — and no other lane
//   - a lane mask on the module: the lanes it leaves out pass their input, the others are processed
//   - the JIT renders it to the interpreter's bits
//   - a Convolution Reverb / a Stereo Imager on 8 stereo lanes: 8 engines, each its own history, ONE prepared IR
//   - mono lanes are merged before it (BR25.A: tests/app/test_lane_merge.cpp)
// SL.5 (docs/plans/SL.md "SL.5"; lanes.h "Lane data"): the Stereo Imager's DATA per lane —
//   - own curves on lanes 1 and 3: lane k IS the plain Imager with lane k's curve (Linear and Minimum); the others All's
//   - a Scale spread (Even; BR.AA: the Scale value block's) over 4 lanes: lane k is the plain Imager at the scale the
//     spread gives it (between the family's grid scales: the blend); a Boost lane value
//     moves that lane only
//   - the JIT renders lane data to the interpreter's bits
//   - 8 engines: lanes with equal records share ONE prepared kernel; a lane's data edit (no compile) re-prepares it
#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <functional>

#include "lanes_fixture.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/modules.h"
#include "pq/document/modules_dynamics.h"
#include "pq/document/modules_effects.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_imager.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/modules_reverb.h"
#include "pq/meta/imager.h"

using namespace pq;
using namespace pq::doc;
using namespace lanes_fixture;

namespace {

constexpr uint32_t kN = 4;
constexpr double kSame = 1e-6;  // of the peak (measured: 0)

DeviceId op2(Circuit& c, const char* name, DeviceId a, DeviceId b, std::string_view portA = "out", std::string_view portB = "out") {
  const DeviceId o = c.atom(name);
  c.wire(a, portA, o, "a");
  c.wire(b, portB, o, "b");
  return o;
}
void setting(Circuit& c, DeviceId id, const char* name, double v) {
  for (DevicePtr& d : c.set.devices)
    if (d->id == id) {
      auto n = std::make_shared<Device>(*d);
      n->settings.push_back(DeviceValue{name, v});
      std::sort(n->settings.begin(), n->settings.end(), [](const DeviceValue& a, const DeviceValue& b) { return a.name < b.name; });
      d = std::move(n);
    }
}
DeviceId channel(Circuit& c, DeviceId from, std::string_view port, uint32_t index) {
  const DeviceId ch = c.atom("channel");
  if (index != 0) setting(c, ch, "index", static_cast<double>(index));
  c.wire(from, port, ch, "x");
  return ch;
}
DeviceId pair(Circuit& c, DeviceId l, DeviceId r) {
  const DeviceId p = c.atom("pack");
  c.wire(l, "out", p, "in0");
  c.wire(r, "out", p, "in1");
  return p;
}
LaneModuleRoles lanes(Circuit& c, LaneModule kind, uint32_t n, bool stereo, DeviceId in = {}, std::string_view port = "out") {
  LaneModuleOptions o;
  o.inGroup = c.group;
  o.lanes = n;
  o.stereo = stereo;
  LaneModuleRoles r;
  c.take(laneModuleBlocks(c.ids, kind, o, &r));
  if (in.valid()) c.wire(in, port, r.group, kMainPort);
  return r;
}

// A deterministic signal (phasors start at 0 whatever the blocks' ids): gain · sin(2π hz t) · (0.25 + 0.75 |sin(2π lfo t)|).
DeviceId tone(Circuit& c, double hz, double lfo, double gain) {
  auto osc = [&](double f) {
    const DeviceId ph = c.atom("phasor"), s = c.atom("sine");
    c.wire(c.konst(f), kValueOutput, ph, "hz");
    c.wire(ph, "out", s, "phase");
    return s;
  };
  const DeviceId mag = c.atom("abs");
  c.wire(osc(lfo), "out", mag, "x");
  const DeviceId env = op2(c, "add", op2(c, "mul", mag, c.konst(0.75), "out", kValueOutput), c.konst(0.25), "out", kValueOutput);
  return op2(c, "mul", op2(c, "mul", osc(hz), env), c.konst(gain), "out", kValueOutput);
}
// Lane i's stereo signal: its own pitches, its own movement, its own level (lane 0 the loudest: above 0 dBFS).
DeviceId source(Circuit& c, uint32_t i) {
  const double f = 140.0 * std::pow(1.6, static_cast<double>(i));
  return pair(c, tone(c, f, 3.0 + i, 1.5 / (1.0 + i)), tone(c, f * 1.37, 4.3 + 1.7 * i, 1.1 / (1.0 + 0.7 * i)));
}

using Make = std::function<DeviceId(Circuit&)>;       // the module, made in the case (not wired): its group
using Edit = std::function<void(Song&, DeviceId)>;    // edits once it is placed (the module's pasted id)
struct Case {
  std::string name;
  Make make;
  Edit edit;
  uint32_t blocks = 150;
  // MB.1: the block whose main output is read (null: the module's): a Multiband Split's band jack.
  std::function<DeviceId(const Circuit&, DeviceId)> output;
};

void run(Song& s, const ops::EditResult& e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  const Status st = s.store.dispatch(e->command);
  REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
}
// The placed block that was `was` in the set (through a cable of the set that ends on it).
DeviceId pastedOf(const Song& s, const Circuit& c, DeviceId was) {
  for (const Wire& w : c.set.wires) {
    if (w.to != was && w.from != was) continue;
    const Wire* now = findWire(*s.store.current(), s.idOf(w.id));
    REQUIRE(now != nullptr);
    return w.to == was ? now->to : now->from;
  }
  FAIL("no wire of the set ends on the block");
  return {};
}
// The block of the placed case whose name is `name` (the first in the set's order).
DeviceId named(const Song& s, const Circuit& c, std::string_view name) {
  for (const DevicePtr& d : c.set.devices)
    if (d->name == name) return pastedOf(s, c, d->id);
  FAIL("no block of that name");
  return {};
}

struct Out {
  Rendered r;
  DeviceId module;  // pasted
};
// The N lanes → the module → lane `lane`'s pair.
Out onLanes(const Case& k, uint32_t lane, const std::function<void(Song&, const Circuit&, DeviceId)>& extra = {}, bool jit = false,
            uint32_t n = kN) {
  Song s;
  IdSource ids;
  Circuit c(ids);
  const LaneModuleRoles p = lanes(c, LaneModule::Pack, n, true);
  for (uint32_t i = 0; i < n; ++i) c.wire(source(c, i), "out", p.lane[i], kMainPort);
  const DeviceId m = k.make(c);
  const WireId in = c.wire(p.group, kMainPort, m, kMainPort);
  const LaneModuleRoles u = lanes(c, LaneModule::Unpack, n, true, k.output ? k.output(c, m) : m, kMainPort);
  c.out(u.lane[lane], "out");
  s.place(c.set);
  Out o;
  o.module = pastedOf(s, c, m);
  if (k.edit) k.edit(s, o.module);
  if (extra) extra(s, c, o.module);
  o.r = render(s, k.blocks, {s.idOf(in)}, jit);
  CAPTURE(o.r.error);
  REQUIRE(o.r.error.empty());
  REQUIRE(o.r.cut[0].empty());
  return o;
}
// Lane `lane`'s signal alone → the module → its output as a pair (a mono output on both channels, as a lane gives it).
Out alone(const Case& k, uint32_t lane, const std::function<void(Song&, const Circuit&, DeviceId)>& extra = {}) {
  Song s;
  IdSource ids;
  Circuit c(ids);
  const DeviceId m = k.make(c);
  c.wire(source(c, lane), "out", m, kMainPort);
  const DeviceId o0 = k.output ? k.output(c, m) : m;
  c.out(pair(c, channel(c, o0, kMainPort, 0), channel(c, o0, kMainPort, 1)), "out");
  s.place(c.set);
  Out o;
  o.module = pastedOf(s, c, m);
  if (k.edit) k.edit(s, o.module);
  if (extra) extra(s, c, o.module);
  o.r = render(s, k.blocks);
  CAPTURE(o.r.error);
  REQUIRE(o.r.error.empty());
  return o;
}

double maxDiff(const std::vector<float>& a, const std::vector<float>& b) {
  REQUIRE(a.size() == b.size());
  double m = 0.0;
  for (size_t i = 0; i < a.size(); ++i) m = std::max(m, std::fabs(static_cast<double>(a[i]) - b[i]));
  return m;
}
bool sameBits(const std::vector<float>& a, const std::vector<float>& b) {
  return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

template <class Options, class F>
Make stock(F blocks, Options o = {}) {
  return [blocks, o](Circuit& c) mutable {
    Options x = o;
    x.inGroup = c.group;
    BlockSet m = blocks(c.ids, x);
    const DeviceId g = m.devices.front()->id;
    c.take(std::move(m));
    return g;
  };
}
// A knob of the placed case at `position` (its value block by name).
void knob(Song& s, const Circuit& c, std::string_view name, double position) {
  run(s, ops::setDeviceParam(*s.store.current(), named(s, c, name), std::string(kValueParam), position));
}

Case utilityCase() {
  return Case{"Utility", stock<StockModuleOptions>([](IdSource& i, const StockModuleOptions& o) { return utilityBlocks(i, o); }), {}};
}
Case compressorCase() {
  return Case{"Compressor", stock<StockModuleOptions>([](IdSource& i, const StockModuleOptions& o) { return compressorBlocks(i, o); }), {}};
}
Case limiterCase() {
  return Case{"Limiter", stock<StockModuleOptions>([](IdSource& i, const StockModuleOptions& o) { return limiterBlocks(i, o); }), {}};
}
Case followerCase() {
  return Case{"Envelope Follower",
              stock<StockModuleOptions>([](IdSource& i, const StockModuleOptions& o) { return envelopeFollowerBlocks(i, o); }), {}};
}
Case eqCase(EqMode mode) {
  Case k{mode == EqMode::LeftRight ? "EQ L/R" : "EQ M/S",
         stock<StockModuleOptions>([](IdSource& i, const StockModuleOptions& o) { return eqBlocks(i, o); }), {}};
  k.edit = [mode](Song& s, DeviceId eq) {
    // Two bands on A, the mode (B = a copy of A), then B made different: left ≠ right, mid ≠ side.
    run(s, ops::addBand(*s.store.current(), s.store.ids(), eq, 0, 4, 400.0, 9.0));
    run(s, ops::addBand(*s.store.current(), s.store.ids(), eq, 0, 4, 3000.0, -6.0));
    run(s, ops::setEqMode(*s.store.current(), s.store.ids(), eq, mode));
    run(s, ops::addBand(*s.store.current(), s.store.ids(), eq, 1, 4, 900.0, 12.0));
  };
  return k;
}
// VS.11: an EQ in `mode` with three dynamic bands (a cut, a boost, a shelf) and a static one: each lane's bands hear that lane.
Case dynamicEqCase(EqMode mode) {
  Case k{mode == EqMode::Stereo ? "EQ, dynamic bands" : "EQ M/S, dynamic bands",
         stock<StockModuleOptions>([](IdSource& i, const StockModuleOptions& o) { return eqBlocks(i, o); }), {}};
  k.edit = [mode](Song& s, DeviceId eq) {
    const std::vector<BandInfo> made = eqInfo(*s.store.current(), eq)->bands[0];
    run(s, ops::setBandDynamic(*s.store.current(), s.store.ids(), made[0].group, true, -36.0));
    run(s, ops::setDeviceParam(*s.store.current(), made[0].gain, std::string(kValueParam), 0.8));
    auto add = [&](double hz, double gain, std::optional<double> threshold) {
      const ops::EditResult e = ops::addBand(*s.store.current(), s.store.ids(), eq, 0, 4, hz, gain);
      run(s, e);
      if (threshold) run(s, ops::setBandDynamic(*s.store.current(), s.store.ids(), e->devices.front(), true, threshold));
    };
    add(300.0, -18.0, -30.0);
    add(700.0, 12.0, -24.0);
    add(1500.0, -6.0, {});
    if (mode != EqMode::Stereo) run(s, ops::setEqMode(*s.store.current(), s.store.ids(), eq, mode));
  };
  return k;
}
Case imagerCase(dsp::ImagerMode mode) {
  StereoImagerOptions o;
  o.preset = ImagerPreset::BassCentre;  // (a curve that is not flat)
  o.mode = mode;
  o.wide = 0.8;
  o.pan = -0.2;
  return Case{mode == dsp::ImagerMode::Linear ? "Stereo Imager (Linear)" : "Stereo Imager (Minimum)",
              stock<StereoImagerOptions>([](IdSource& i, const StereoImagerOptions& x) { return stereoImagerBlocks(i, x); }, o), {}};
}
Case convolutionCase() {
  return Case{"Convolution Reverb",
              stock<ConvolutionOptions>([](IdSource& i, const ConvolutionOptions& x) { return convolutionBlocks(i, x); }), {}, 220};
}

// MB.1: a Multiband Split (3 bands) with Mid soloed and High at +6 dB: its Out is Mid alone — the crossover tree, the
// band groups and the solo logic per lane.
Case multibandCase() {
  Case k{"Multiband Split", stock<StockModuleOptions>([](IdSource& i, const StockModuleOptions& o) { return multibandSplitBlocks(i, o); }), {}};
  k.edit = [](Song& s, DeviceId mb) {
    const std::optional<MultibandInfo> info = multibandInfo(*s.store.current(), mb);
    REQUIRE(info.has_value());
    run(s, ops::setDeviceParam(*s.store.current(), info->band[1].solo, std::string(kValueParam), 1.0));  // Mid
    run(s, ops::setDeviceParam(*s.store.current(), info->band[2].gain, std::string(kValueParam), 0.75));  // High
  };
  return k;
}
// Its Low band's jack read instead of Out (lane_replicate gathers every band output per lane).
Case multibandJackCase() {
  Case k = multibandCase();
  k.name = "Multiband Split (Low jack)";
  k.edit = [](Song& s, DeviceId mb) {  // (no solo: Low at +12 dB; the lanes' tones are 140 … 785 Hz)
    const std::optional<MultibandInfo> info = multibandInfo(*s.store.current(), mb);
    REQUIRE(info.has_value());
    run(s, ops::setDeviceParam(*s.store.current(), info->band[0].gain, std::string(kValueParam), 0.75));
  };
  k.output = [](const Circuit& c, DeviceId m) {
    for (const DevicePtr& d : c.set.devices)
      if (d->group == m && isGroupDevice(*d))
        if (const DeviceValue* v = d->setting(kMultibandRoleSetting); v != nullptr && v->value == 20.0) return d->id;  // Low
    FAIL("no Low band");
    return DeviceId{};
  };
  return k;
}

// MC.1: a Multiband Compressor, both stages of every band at work: each lane its own levels.
Case multibandCompressorCase() {
  Case k{"Multiband Compressor", stock<StockModuleOptions>([](IdSource& i, const StockModuleOptions& o) { return multibandCompressorBlocks(i, o); }), {}};
  k.edit = [](Song& s, DeviceId mb) {
    const std::optional<MultibandInfo> info = multibandInfo(*s.store.current(), mb);
    REQUIRE(info.has_value());
    for (uint32_t b = 0; b < info->bands; ++b) {
      run(s, ops::setDeviceParam(*s.store.current(), info->band[b].aboveRatio, std::string(kValueParam), 0.3));  // -0.8
      run(s, ops::setDeviceParam(*s.store.current(), info->band[b].belowRatio, std::string(kValueParam), 0.7));  // 0.8
    }
  };
  return k;
}

// Lane k of the module on N lanes against the module alone on lane k's signal.
void perLane(const Case& k) {
  CAPTURE(k.name);
  double worst = 0.0, loudest = 0.0;
  std::vector<float> first;
  for (uint32_t lane = 0; lane < kN; ++lane) {
    CAPTURE(lane);
    const Rendered a = onLanes(k, lane).r, b = alone(k, lane).r;
    const double p = std::max(peak(b.L), peak(b.R));
    CHECK(p > 1e-3);  // (it sounds)
    CHECK(maxDiff(a.L, b.L) <= kSame * p);
    CHECK(maxDiff(a.R, b.R) <= kSame * p);
    worst = std::max({worst, maxDiff(a.L, b.L) / p, maxDiff(a.R, b.R) / p});
    loudest = std::max(loudest, p);
    // Every lane its own signal: lane 1 … are not lane 0's output.
    if (lane == 0) first = a.L;
    else CHECK(maxDiff(a.L, first) > 1e-3);
  }
  MESSAGE(k.name << ": lane k on 4 stereo lanes vs the module alone, largest difference / peak = " << worst);
}

}  // namespace

TEST_CASE("SL.3 per lane: a Utility, a Compressor and a Limiter on 4 stereo lanes — lane k is the module alone on lane k") {
  perLane(utilityCase());
  perLane(compressorCase());
  perLane(limiterCase());
}

TEST_CASE("MB.1 per lane: a Multiband Split (Mid soloed) on 4 stereo lanes — lane k is the module alone on lane k") {
  perLane(multibandCase());
  perLane(multibandJackCase());
}

TEST_CASE("MC.1 per lane: a Multiband Compressor on 4 stereo lanes — lane k is the module alone on lane k") { perLane(multibandCompressorCase()); }

TEST_CASE("SL.3 per lane: an Envelope Follower on 4 stereo lanes follows each lane (its Env on both channels of the lane)") {
  perLane(followerCase());
}

// modules-at-rest-4: the Auto Filter's Frequency is a stereo control: on lanes too each ear has its own cutoff.
TEST_CASE("SL.3 per lane: an Auto Filter with its LFO at Stereo Phase 1/4 on 4 stereo lanes — lane k is the filter alone on lane k") {
  Case k{"Auto Filter", stock<StockModuleOptions>([](IdSource& i, const StockModuleOptions& o) { return autoFilterBlocks(i, o); }), {}};
  k.edit = [](Song& s, DeviceId filter) {
    const Track* t = findDevice(*s.store.current(), filter).track;
    REQUIRE(t != nullptr);
    for (const Device* d : groupMembersDeep(t->devices, filter)) {
      if (d->name == "LFO Amount") run(s, ops::setDeviceParam(*s.store.current(), d->id, std::string(kValueParam), 1.0));
      if (d->name == "Stereo Phase") run(s, ops::setDeviceParam(*s.store.current(), d->id, std::string(kValueParam), 0.25));
    }
  };
  perLane(k);
}
TEST_CASE("SL.3 per lane: an EQ in L/R and in M/S mode on 4 stereo lanes — lane k is the EQ alone on lane k") {
  perLane(eqCase(EqMode::LeftRight));
  perLane(eqCase(EqMode::MidSide));
}

TEST_CASE("VS.11 per lane: an EQ with dynamic bands (Stereo and M/S) on 4 stereo lanes — lane k is the EQ alone on lane k") {
  perLane(dynamicEqCase(EqMode::Stereo));
  perLane(dynamicEqCase(EqMode::MidSide));
}

TEST_CASE("SL.3 per lane: a Stereo Imager (a curve, Wide 80 %, Pan) on 4 stereo lanes, Linear and Minimum") {
  perLane(imagerCase(dsp::ImagerMode::Linear));
  perLane(imagerCase(dsp::ImagerMode::Minimum));
}

TEST_CASE("SL.3 per lane: a Convolution Reverb on 4 stereo lanes — lane k is the reverb alone on lane k") {
  perLane(convolutionCase());
}

TEST_CASE("SL.3 lane values: a lane value on lane k of a Compressor / a Utility / a Stereo Imager changes lane k only") {
  struct Knob {
    Case k;
    std::string name;
    double position;  // lane kLane's
  };
  constexpr uint32_t kLane = 2;
  const Knob knobs[] = {{compressorCase(), "Threshold", 0.15}, {utilityCase(), "Gain", 0.2}, {imagerCase(dsp::ImagerMode::Minimum), "Wide", 0.05}};
  for (const Knob& kn : knobs) {
    CAPTURE(kn.k.name);
    auto offset = [&](Song& s, const Circuit& c, DeviceId) {
      run(s, ops::setLaneParam(*s.store.current(), named(s, c, kn.name), kLane, kn.position));
    };
    auto moved = [&](Song& s, const Circuit& c, DeviceId) { knob(s, c, kn.name, kn.position); };
    for (uint32_t lane = 0; lane < kN; ++lane) {
      CAPTURE(lane);
      const Rendered was = onLanes(kn.k, lane).r, now = onLanes(kn.k, lane, offset).r;
      const double p = std::max(peak(was.L), peak(was.R));
      if (lane != kLane) {
        // (not the same bits: a control with a lane value is computed in the patch, in float, no longer by the link)
        CHECK(maxDiff(now.L, was.L) <= 1e-5 * p);
        CHECK(maxDiff(now.R, was.R) <= 1e-5 * p);
        continue;
      }
      CHECK(std::max(maxDiff(now.L, was.L), maxDiff(now.R, was.R)) > 1e-2 * p);  // lane k moved …
      const Rendered want = alone(kn.k, lane, moved).r;                          // … to the plain module's sound there
      const double q = std::max(peak(want.L), peak(want.R));
      CHECK(maxDiff(now.L, want.L) <= 1e-4 * q);
      CHECK(maxDiff(now.R, want.R) <= 1e-4 * q);
    }
  }
}

TEST_CASE("SL.3 lane mask: a Compressor that leaves lane 1 out passes lane 1's input and compresses the others") {
  const Case k = compressorCase();
  auto mask = [](Song& s, const Circuit&, DeviceId module) {
    run(s, ops::setLaneMask(*s.store.current(), module, uint32_t{1} << 1));
  };
  // Lane 1: the source itself, bit for bit.
  {
    const Rendered a = onLanes(k, 1, mask).r;
    Song s;
    IdSource ids;
    Circuit c(ids);
    c.out(source(c, 1), "out");
    s.place(c.set);
    const Rendered b = render(s, k.blocks);
    REQUIRE(b.error.empty());
    CHECK(sameBits(a.L, b.L));
    CHECK(sameBits(a.R, b.R));
  }
  // Lane 0: compressed as without the mask.
  {
    const Rendered a = onLanes(k, 0, mask).r, b = onLanes(k, 0).r;
    CHECK(sameBits(a.L, b.L));
    CHECK(sameBits(a.R, b.R));
  }
}

TEST_CASE("SL.3 JIT: a Compressor and a Stereo Imager on 4 stereo lanes render to the interpreter's bits") {
  for (const Case& k : {compressorCase(), imagerCase(dsp::ImagerMode::Linear)}) {
    CAPTURE(k.name);
    for (const uint32_t lane : {0u, 3u}) {
      CAPTURE(lane);
      const Rendered a = onLanes(k, lane).r, b = onLanes(k, lane, {}, true).r;
      CHECK(peak(a.L) > 1e-3);
      CHECK(sameBits(a.L, b.L));
      CHECK(sameBits(a.R, b.R));
    }
  }
}

TEST_CASE("SL.3 memory: a Convolution Reverb / a Stereo Imager on 8 stereo lanes is 8 engines on ONE prepared IR") {
  for (const bool imager : {false, true}) {
    CAPTURE(imager);
    Song s;
    IdSource ids;
    Circuit c(ids);
    const LaneModuleRoles p = lanes(c, LaneModule::Pack, 8, true);
    for (uint32_t i = 0; i < 8; ++i) c.wire(source(c, i % 4), "out", p.lane[i], kMainPort);
    DeviceId engine, m;
    if (imager) {
      StereoImagerOptions o;
      o.inGroup = c.group;
      o.preset = ImagerPreset::Tilt;
      StereoImagerRoles r;
      c.take(stereoImagerBlocks(ids, o, &r));
      engine = r.eq, m = r.group;
    } else {
      ConvolutionOptions o;
      o.inGroup = c.group;
      ConvolutionRoles r;
      c.take(convolutionBlocks(ids, o, &r));
      engine = r.convolver, m = r.group;
    }
    c.wire(p.group, kMainPort, m, kMainPort);
    c.out(lanes(c, LaneModule::Merge, 8, true, m, kMainPort).group, kMainPort);
    s.place(c.set);
    Player player(s.store.current());
    std::vector<float> L, R;
    player.run(40, L, R);
    CHECK(player.link->lastError().empty());
    CHECK(peak(L) > 1e-3);
    const app::ProjectLink::ConvolverMemory mem = player.link->convolverMemory(pastedOf(s, c, engine));
    CHECK(mem.engines == 8);
    CHECK(mem.kernels == 1);
    CHECK(mem.kernelBytes > 0);
    CHECK(mem.historyBytes > 0);
    // One IR + 8 histories, against 8 × (an IR + a history) for 8 separate modules.
    const size_t shared = mem.kernelBytes + mem.historyBytes, apart = 8 * mem.kernelBytes + mem.historyBytes;
    MESSAGE(std::string(imager ? "Stereo Imager" : "Convolution Reverb") << " on 8 stereo lanes: IR " << mem.kernelBytes << " B once, histories "
                                                                 << mem.historyBytes << " B (" << mem.historyBytes / 8 << " B a lane); "
                                                                 << shared << " B against " << apart << " B unshared");
    CHECK(shared < apart);
  }
}

// BR22.F: on stereo lanes the one display engine shows the lanes merged, after the Mix as on a plain cable (their level:
// test_lane_meters.cpp).
TEST_CASE("BR22.F lanes: a Stereo Imager's displays on 4 stereo lanes read the lanes merged, after Mix") {
  for (const double mix : {1.0, 0.25}) {
    CAPTURE(mix);
    Song s;
    IdSource ids;
    Circuit c(ids);
    const LaneModuleRoles p = lanes(c, LaneModule::Pack, 4, true);
    for (uint32_t i = 0; i < 4; ++i) c.wire(source(c, i), "out", p.lane[i], kMainPort);
    StereoImagerOptions o;
    o.inGroup = c.group;
    o.pan = 1.0;
    StereoImagerRoles r;
    c.take(stereoImagerBlocks(ids, o, &r));
    c.wire(p.group, kMainPort, r.group, kMainPort);
    c.out(lanes(c, LaneModule::Merge, 4, true, r.group, kMainPort).group, kMainPort);
    s.place(c.set);
    const DeviceId placed = pastedOf(s, c, r.group);
    DeviceId knobId;
    for (const TrackPtr& t : s.store.current()->tracks)
      if (const Device* m = groupMixBlockOf(*t, placed)) knobId = m->id;
    REQUIRE(knobId.valid());
    run(s, ops::setDeviceParam(*s.store.current(), knobId, std::string(kValueParam), mix));
    Player player(s.store.current());
    const std::shared_ptr<TapRing> tap = player.link->deviceAnalysisTap(pastedOf(s, c, r.scope));
    REQUIRE(tap != nullptr);
    tap->addReader();
    std::vector<float> L, R;
    player.run(100, L, R);
    CHECK(player.link->lastError().empty());
    const uint32_t n = 2048;
    std::vector<float> l(n), rr(n);
    REQUIRE(tap->read(0, tap->written() - n, n, l.data()) == n);
    REQUIRE(tap->read(1, tap->written() - n, n, rr.data()) == n);
    // (the merge and the mixer have a gain of their own, the same for both channels: the shape is compared)
    double num = 0.0, den = 0.0, worst = 0.0, top = 0.0;
    for (uint32_t i = 0; i < n; ++i) num += static_cast<double>(rr[i]) * R[R.size() - n + i], den += static_cast<double>(rr[i]) * rr[i];
    REQUIRE(den > 0.0);
    const double g = num / den;
    for (uint32_t i = 0; i < n; ++i) {
      worst = std::max({worst, std::fabs(g * l[i] - L[L.size() - n + i]), std::fabs(g * rr[i] - R[R.size() - n + i])});
      top = std::max(top, static_cast<double>(std::fabs(R[R.size() - n + i])));
    }
    MESSAGE("Mix " << mix << ": gain " << g << ", worst " << worst << " of " << top);
    CHECK(worst <= 1e-4 * top);
    tap->removeReader();
  }
}

TEST_CASE("BR25.A mono lanes into a Stereo Imager, a Convolution Reverb, a Compressor are merged before it (SL.3 refused them)") {
  for (const int which : {0, 1, 2}) {
    CAPTURE(which);
    Song s;
    IdSource ids;
    Circuit c(ids);
    const LaneModuleRoles fan = lanes(c, LaneModule::Lanes, 8, false, c.impulse());
    const Case k = which == 0 ? imagerCase(dsp::ImagerMode::Minimum) : which == 1 ? convolutionCase() : compressorCase();
    const DeviceId m = k.make(c);
    const WireId in = c.wire(fan.group, kMainPort, m, kMainPort);
    c.out(m, kMainPort);
    s.place(c.set);
    const Rendered r = render(s, 70, {s.idOf(in)});
    CAPTURE(r.error);
    CHECK(r.error.empty());
    CHECK(r.cut[0].empty());
    CHECK(peak(r.L) > 1e-3);
  }
}

// ---- SL.5 (docs/plans/SL.md "SL.5"; lanes.h "Lane data"): the Stereo Imager's DATA per lane -----------------------------

namespace {

std::vector<dsp::ImagerNode> curveA() { return {{150.0, -0.9}, {1200.0, 0.4}, {7000.0, 0.8}}; }
std::vector<dsp::ImagerNode> curveB() { return {{300.0, 0.7}, {3000.0, -0.6}}; }
DeviceId engineOf(const Song& s, DeviceId module) {
  const std::optional<StereoImagerInfo> info = stereoImagerInfo(*s.store.current(), module);
  REQUIRE(info);
  return info->roles.eq;
}
// All's record of the placed Imager with one data knob set to `v`.
void setKnob(Song& s, DeviceId module, const char* field, double v) {
  const DeviceId eq = engineOf(s, module);
  const MetaInstance* in = findDevice(*s.store.current(), eq).device->metaAt("");
  meta::DataValue rec = *in->data;
  for (auto& [k, f] : rec.fields)
    if (k == field) f = meta::DataValue::num(v);
  run(s, ops::setMetaData(*s.store.current(), eq, "", std::string(meta::kImagerType), std::make_shared<const meta::DataValue>(std::move(rec))));
}
// BR.AA: the Imager's Scale value block (a runtime value: its spread is a value block's, lanes.h "Lane tabs").
DeviceId scaleOf(const Song& s, DeviceId module) { return stereoImagerInfo(*s.store.current(), module)->roles.scale; }
// The Scale value block at `units` (its curve: linear −2 … +2).
void setScale(Song& s, DeviceId module, double units) {
  const DeviceId b = scaleOf(s, module);
  const dsp::Curve& c = *findDevice(*s.store.current(), b).device->curve(kValueParam);
  REQUIRE(s.store.dispatch(SetDeviceParam{b, std::string(kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, units), 0.0)}).ok());
}
// Lane `lane` of the Imager on 4 lanes with `onLanes` edits against the plain Imager with `plain` edits.
void sameAsPlain(const Case& k, uint32_t lane, const std::function<void(Song&, const Circuit&, DeviceId)>& onLaneEdits,
                 const std::function<void(Song&, const Circuit&, DeviceId)>& plain, double* moved = nullptr) {
  CAPTURE(lane);
  const Rendered a = onLanes(k, lane, onLaneEdits).r, b = alone(k, lane, plain).r;
  const double p = std::max(peak(b.L), peak(b.R));
  CHECK(p > 1e-3);
  CHECK(maxDiff(a.L, b.L) <= kSame * p);
  CHECK(maxDiff(a.R, b.R) <= kSame * p);
  if (moved != nullptr) {  // how far the lane is from the module without lane data (that it changed at all)
    const Rendered was = onLanes(k, lane).r;
    *moved = std::max(maxDiff(a.L, was.L), maxDiff(a.R, was.R)) / p;
  }
}

}  // namespace

TEST_CASE("SL.5 per-lane curves: a Stereo Imager on 4 stereo lanes with its own curves on lanes 1 and 3 — lane k is the plain "
          "Imager with lane k's curve (Linear and Minimum)") {
  for (const dsp::ImagerMode mode : {dsp::ImagerMode::Minimum, dsp::ImagerMode::Linear}) {
    const Case k = imagerCase(mode);
    CAPTURE(k.name);
    auto curves = [](Song& s, const Circuit&, DeviceId m) {
      run(s, ops::setImagerCurve(*s.store.current(), m, curveA(), 1u));
      run(s, ops::setImagerCurve(*s.store.current(), m, curveB(), 3u));
    };
    for (uint32_t lane = 0; lane < kN; ++lane) {
      double moved = 0.0;
      if (lane == 1)
        sameAsPlain(k, lane, curves, [](Song& s, const Circuit&, DeviceId m) { run(s, ops::setImagerCurve(*s.store.current(), m, curveA())); }, &moved);
      else if (lane == 3)
        sameAsPlain(k, lane, curves, [](Song& s, const Circuit&, DeviceId m) { run(s, ops::setImagerCurve(*s.store.current(), m, curveB())); }, &moved);
      else
        sameAsPlain(k, lane, curves, {}, &moved);
      if (lane == 1 || lane == 3) CHECK(moved > 1e-2);  // (its own curve is heard)
      else CHECK(moved == 0.0);                          // (All's: untouched)
    }
  }
}

TEST_CASE("SL.5 Scale spread Even over 4 stereo lanes (BR.AA: the Scale value block's): lane k is the plain Imager at the scale "
          "its spread gives; a Boost lane value is that lane's only") {
  const Case k = imagerCase(dsp::ImagerMode::Minimum);
  constexpr double kLo = -0.2, kHi = 0.2;
  auto spread = [](Song& s, const Circuit&, DeviceId m) {
    ops::LaneSpreadChange c;
    c.lo = kLo, c.hi = kHi;
    run(s, ops::setLaneSpread(*s.store.current(), scaleOf(s, m), c));
  };
  for (uint32_t lane = 0; lane < kN; ++lane) {
    // Scale's knob: linear over −2 … +2 (All at 100 %: position 0.75); lane k at All's position + lo + (hi − lo) · t_k.
    auto plain = [lane](Song& s, const Circuit&, DeviceId m) {
      const double pos = std::clamp(0.75 + kLo + (kHi - kLo) * spreadFraction(SpreadShape::Even, kN, kLaneSpreadSeed, lane), 0.0, 1.0);
      setScale(s, m, -2.0 + 4.0 * pos);
    };
    double moved = 0.0;
    sameAsPlain(k, lane, spread, plain, &moved);
    CHECK(moved > 1e-3);  // (every lane of an Even spread of ±0.2 around 100 % is off 100 %)
  }
  // Boost off on lane 2 only.
  auto boost = [](Song& s, const Circuit&, DeviceId m) { run(s, ops::setMetaLaneField(*s.store.current(), engineOf(s, m), "boost", 2, 0.0)); };
  for (uint32_t lane = 0; lane < kN; ++lane) {
    double moved = 0.0;
    if (lane == 2) sameAsPlain(k, lane, boost, [](Song& s, const Circuit&, DeviceId m) { setKnob(s, m, "boost", 0.0); }, &moved);
    else sameAsPlain(k, lane, boost, {}, &moved);
    if (lane == 2) CHECK(moved > 1e-3);
    else CHECK(moved == 0.0);
  }
}

TEST_CASE("SL.5 JIT: a Stereo Imager with per-lane curves and a Scale spread renders to the interpreter's bits") {
  const Case k = imagerCase(dsp::ImagerMode::Linear);
  auto edits = [](Song& s, const Circuit&, DeviceId m) {
    run(s, ops::setImagerCurve(*s.store.current(), m, curveA(), 2u));
    ops::LaneSpreadChange c;
    c.lo = 0.1, c.hi = -0.15;
    run(s, ops::setLaneSpread(*s.store.current(), scaleOf(s, m), c));
  };
  for (const uint32_t lane : {0u, 2u}) {
    CAPTURE(lane);
    const Rendered a = onLanes(k, lane, edits).r, b = onLanes(k, lane, edits, true).r;
    CHECK(peak(a.L) > 1e-3);
    CHECK(sameBits(a.L, b.L));
    CHECK(sameBits(a.R, b.R));
  }
}

TEST_CASE("SL.5 kernels: a Stereo Imager on 8 stereo lanes — lanes with the same record share one prepared kernel; a lane edit "
          "re-prepares that lane only") {
  Song s;
  IdSource ids;
  Circuit c(ids);
  const LaneModuleRoles p = lanes(c, LaneModule::Pack, 8, true);
  for (uint32_t i = 0; i < 8; ++i) c.wire(source(c, i % 4), "out", p.lane[i], kMainPort);
  StereoImagerOptions o;
  o.inGroup = c.group;
  o.preset = ImagerPreset::Tilt;
  StereoImagerRoles r;
  c.take(stereoImagerBlocks(ids, o, &r));
  c.wire(p.group, kMainPort, r.group, kMainPort);
  c.out(lanes(c, LaneModule::Merge, 8, true, r.group, kMainPort).group, kMainPort);
  s.place(c.set);
  const DeviceId g = pastedOf(s, c, r.group), eq = engineOf(s, g);
  // Lanes 1 and 5 the same own curve, lane 6 another: three records (All's, A, B) over eight engines.
  run(s, ops::setImagerCurve(*s.store.current(), g, curveA(), 1u));
  run(s, ops::setImagerCurve(*s.store.current(), g, curveA(), 5u));
  run(s, ops::setImagerCurve(*s.store.current(), g, curveB(), 6u));
  Player player(s.store.current());
  std::vector<float> L, R;
  player.run(40, L, R);
  CHECK(player.link->lastError().empty());
  CHECK(peak(L) > 1e-3);
  app::ProjectLink::ConvolverMemory mem = player.link->convolverMemory(eq);
  CHECK(mem.engines == 8);
  CHECK(mem.kernels == 3);
  // Lane 6 given curve A too (a data edit: no compile): two kernels — lane 6 re-prepared onto A's.
  [[maybe_unused]] const ListenerId sub = s.store.subscribe([&](const StoreEvent& e) { player.link->onDocumentChange(e); });
  player.link->flush();
  const uint64_t compiles = player.link->stats().compiles;
  run(s, ops::setImagerCurve(*s.store.current(), g, curveA(), 6u));
  player.link->flush();
  CHECK(player.link->stats().compiles == compiles);
  player.run(40, L, R);
  CHECK(player.link->lastError().empty());
  mem = player.link->convolverMemory(eq);
  CHECK(mem.engines == 8);
  CHECK(mem.kernels == 2);
}
