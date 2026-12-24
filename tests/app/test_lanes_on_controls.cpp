// BR25.A2 (ticket 2026-12-23_23-39-19; pq/document/lanes.h "REPLICATED GROUPS"): N lanes on a CONTROL of a module that takes its
// signal apart into left and right (a Utility's Gain), through the link (every block inside RtScope):
//   - lane k of the module IS a module of its own with lane k's value: a Utility (Gain), a Stereo Imager (Wide), a Convolution
//     Reverb (Low Cut); on a stereo signal, on three stereo lanes with their own left and right, on three mono lanes
//   - an Auto Filter (Env Amount), a Chorus (Feedback): what no lane reaches is played once and sounds the same; lanes on the Auto
//     Filter's Frequency, which also takes its LFO's two sides: once, on three channels
//   - lanes on its Mix: lane k has its own share of dry and wet
//   - into the mixer: left stays left. A tone on the left only, three lanes on Gain: the right is silent, the left the sum of
//     the three / sqrt(3), as a Merge of three stereo lanes gives it (three equal lanes: + 4.8 dB)
//   - the same lanes into the Utility's Gain and into the Drive of a Saturator behind it: lane k is the two of them with value k
//   - the Utility's own output on its Gain beside the lanes: lane k is one Utility with that loop
//   - 9 lanes: the cable is refused with its reason, and the Utility plays as without it
//   - the JIT plays what the interpreter plays
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "lanes_fixture.h"
#include "pq/document/modules.h"
#include "pq/document/modules_effects.h"
#include "pq/document/modules_imager.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/modules_reverb.h"

using namespace pq;
using namespace pq::doc;
using namespace lanes_fixture;

namespace {

constexpr double kSame = 1e-6;  // of the peak
constexpr uint32_t kN = 3;

DeviceId tone(Circuit& c, double hz, double gain) {
  const DeviceId ph = c.atom("phasor"), s = c.atom("sine"), m = c.atom("mul");
  c.wire(c.konst(hz), kValueOutput, ph, "hz");
  c.wire(ph, "out", s, "phase");
  c.wire(s, "out", m, "a");
  c.wire(c.konst(gain), kValueOutput, m, "b");
  return m;
}
DeviceId pairOf(Circuit& c, DeviceId l, DeviceId r) {
  const DeviceId p = c.atom("pack");
  c.wire(l, "out", p, "in0");
  c.wire(r, "out", p, "in1");
  return p;
}
double hzOf(uint32_t i) { return 170.0 * std::pow(1.7, static_cast<double>(i)); }
// Signal i: its own pitches and levels, left and right different.
DeviceId stereoTone(Circuit& c, uint32_t i) { return pairOf(c, tone(c, hzOf(i), 0.3 / (1.0 + i)), tone(c, hzOf(i) * 1.37, 0.2 / (1.0 + 0.6 * i))); }
DeviceId channelOf(Circuit& c, DeviceId from, std::string_view port, uint32_t index) {
  const DeviceId ch = c.atom("channel");
  if (index != 0)
    for (DevicePtr& d : c.set.devices)
      if (d->id == ch) {
        auto n = std::make_shared<Device>(*d);
        n->settings.push_back(DeviceValue{"index", static_cast<double>(index)});
        d = std::move(n);
      }
  c.wire(from, port, ch, "x");
  return ch;
}
LaneModuleRoles lanesOf(Circuit& c, LaneModule kind, uint32_t n, bool stereo) {
  LaneModuleOptions o;
  o.inGroup = c.group;
  o.lanes = n;
  o.stereo = stereo;
  LaneModuleRoles r;
  c.take(laneModuleBlocks(c.ids, kind, o, &r));
  return r;
}

using Make = std::function<BlockSet(IdSource&, DeviceId inGroup)>;
struct Module {
  const char* name;
  Make make;
  const char* knob;
  std::vector<double> travel;  // how far each lane moves the knob (1: its whole range)
  uint32_t blocks = 150;
  const char* other = nullptr;  // another knob, moved by `otherTravel`
  double otherTravel = 0.0;
};
template <class Options, class F>
Make stock(F blocks, Options o = {}) {
  return [blocks, o](IdSource& ids, DeviceId inGroup) {
    Options x = o;
    x.inGroup = inGroup;
    return blocks(ids, x);
  };
}
Module utility(std::vector<double> travel = {0.0, -0.05, -0.12}) {
  return {"Utility", stock<StockModuleOptions>([](IdSource& i, const StockModuleOptions& o) { return utilityBlocks(i, o); }), "Gain", std::move(travel)};
}
Module imager() {
  return {"Stereo Imager", stock<StereoImagerOptions>([](IdSource& i, const StereoImagerOptions& o) { return stereoImagerBlocks(i, o); }), "Wide",
          {-0.3, 0.1, 0.4}};
}
Module convolution() {
  return {"Convolution Reverb", stock<ConvolutionOptions>([](IdSource& i, const ConvolutionOptions& o) { return convolutionBlocks(i, o); }), "Low Cut",
          {0.0, 0.35, 0.6}, 220};
}
// Its Envelope Follower hears the input, which is the same for every lane: played once (lane_replicate.h), the filter per lane.
Module autoFilter(const char* knob, std::vector<double> travel) {
  return {knob, stock<StockModuleOptions>([](IdSource& i, const StockModuleOptions& o) { return autoFilterBlocks(i, o); }), knob, std::move(travel)};
}
Module chorus() {
  return {"Chorus-Ensemble", stock<StockModuleOptions>([](IdSource& i, const StockModuleOptions& o) { return chorusEnsembleBlocks(i, o); }), "Feedback",
          {0.0, 0.3, 0.6}};
}
// Its Mix, with the module's Gain turned down: the lanes differ in their share of dry and wet.
Module utilityMix() {
  Module m = utility({0.0, -0.4, -0.9});
  m.name = "Utility, Mix", m.knob = "Mix", m.other = "Gain", m.otherTravel = -0.2;
  return m;
}
struct Placed {
  DeviceId group, knob, other;
  std::vector<double> values;  // what a cable has to bring for Module::travel
};
// What a raw cable brings to move `knob` by `travel`: on a linear curve it adds in the knob's units, else in travel (lower.h).
double rawFor(const Device& knob, double travel) {
  const dsp::Curve& c = *knob.curve(kValueParam);
  const DeviceValue* knobAt = knob.param(kValueParam);
  const double at = knobAt != nullptr ? knobAt->value : knob.defaultPosition.value_or(0.0);
  return dsp::curveIsLinear(c) ? dsp::evalCurve(c, at + travel) - dsp::evalCurve(c, at) : travel;
}
Placed place(Circuit& c, const Module& m) {
  BlockSet s = m.make(c.ids, c.group);
  Placed p;
  p.group = s.devices.front()->id;
  double other = 0.0;
  for (const DevicePtr& d : s.devices)
    if (isValueDevice(*d)) {
      if (!p.knob.valid() && d->name == m.knob) {
        p.knob = d->id;
        for (const double t : m.travel) p.values.push_back(rawFor(*d, t));
      }
      if (m.other != nullptr && !p.other.valid() && d->name == m.other) p.other = d->id, other = rawFor(*d, m.otherTravel);
    }
  REQUIRE(p.knob.valid());
  c.take(std::move(s));
  if (m.other != nullptr) {
    REQUIRE(p.other.valid());
    c.wire(c.konst(other), kValueOutput, p.other, kValueParam);
  }
  return p;
}

Rendered play(Circuit& c, uint32_t blocks, bool jit = false) {
  Song s;
  s.place(c.set);
  Rendered r = render(s, blocks, {}, jit);
  CAPTURE(r.error);
  REQUIRE(r.error.empty());
  return r;
}

enum class In { Stereo, StereoLanes, MonoLanes };
struct Chain {
  std::vector<Module> modules;
  In in = In::Stereo;
  bool loop = false;  // the first one's output on its own knob
};
void connect(Circuit& c, const Chain& k, std::vector<Placed>& placed, const std::function<DeviceId(Circuit&, const std::vector<double>&)>& source,
             std::string_view port) {
  DeviceId from;  // one cable's lanes (one lane's value) for every knob: what moves the first as its module says
  for (const Module& m : k.modules) {
    placed.push_back(place(c, m));
    if (!from.valid()) from = source(c, placed.front().values);
    c.wire(from, port, placed.back().knob, kValueParam);
    if (placed.size() > 1) c.wire(placed[placed.size() - 2].group, kMainPort, placed.back().group, kMainPort);
  }
  if (k.loop) c.wire(placed.front().group, kMainPort, placed.front().knob, kValueParam);
}
// The chain once, one cable of kN lanes on every knob: lane `lane` of what comes out.
Rendered onLanes(const Chain& k, uint32_t lane, bool jit = false) {
  IdSource ids;
  Circuit c(ids);
  std::vector<Placed> placed;
  connect(c, k, placed, [](Circuit& x, const std::vector<double>& v) { return x.laneValues(v); }, kMainPort);
  if (k.in == In::Stereo) {
    c.wire(stereoTone(c, 0), "out", placed.front().group, kMainPort);
  } else {
    const bool stereo = k.in == In::StereoLanes;
    const LaneModuleRoles p = lanesOf(c, LaneModule::Pack, kN, stereo);
    for (uint32_t i = 0; i < kN; ++i)
      c.wire(stereo ? stereoTone(c, i) : tone(c, hzOf(i), 0.2), "out", p.lane[i], stereo ? kMainPort : std::string_view("x"));
    c.wire(p.group, kMainPort, placed.front().group, kMainPort);
  }
  const LaneModuleRoles u = lanesOf(c, LaneModule::Unpack, kN, true);
  c.wire(placed.back().group, kMainPort, u.group, kMainPort);
  c.out(u.lane[lane], "out");
  return play(c, k.modules.front().blocks, jit);
}
// The chain with lane `lane`'s value and signal alone.
Rendered alone(const Chain& k, uint32_t lane) {
  IdSource ids;
  Circuit c(ids);
  std::vector<Placed> placed;
  connect(c, k, placed, [&](Circuit& x, const std::vector<double>& v) { return x.konst(v[lane]); }, kValueOutput);
  c.wire(k.in == In::MonoLanes ? tone(c, hzOf(lane), 0.2) : stereoTone(c, k.in == In::Stereo ? 0 : lane), "out", placed.front().group, kMainPort);
  c.out(pairOf(c, channelOf(c, placed.back().group, kMainPort, 0), channelOf(c, placed.back().group, kMainPort, 1)), "out");
  return play(c, k.modules.front().blocks);
}
double maxDiff(const std::vector<float>& a, const std::vector<float>& b, double scale = 1.0) {
  REQUIRE(a.size() == b.size());
  double m = 0.0;
  for (size_t i = 0; i < a.size(); ++i) m = std::max(m, std::fabs(static_cast<double>(a[i]) - scale * static_cast<double>(b[i])));
  return m;
}
void perLane(const Chain& k) {
  CAPTURE(k.modules.front().name);
  CAPTURE(static_cast<int>(k.in));
  std::vector<float> first;
  double worst = 0.0;
  for (uint32_t lane = 0; lane < kN; ++lane) {
    CAPTURE(lane);
    const Rendered a = onLanes(k, lane), b = alone(k, lane);
    const double p = std::max(peak(b.L), peak(b.R));
    CHECK(p > 1e-3);  // (it sounds)
    CHECK(maxDiff(a.L, b.L) <= kSame * p);
    CHECK(maxDiff(a.R, b.R) <= kSame * p);
    worst = std::max({worst, maxDiff(a.L, b.L) / p, maxDiff(a.R, b.R) / p});
    if (lane == 0) first = a.L;
    else CHECK(maxDiff(a.L, first) > 1e-3);  // (a lane of its own)
  }
  MESSAGE(k.modules.front().name << ": largest difference / peak = " << worst);
}

// A tone on the left only → a Utility whose Gain gets lanes that move it by `travel` (one: a plain cable; none: no cable) → the mixer.
Rendered hardLeft(const std::vector<double>& travel, std::string* refused = nullptr) {
  IdSource ids;
  Circuit c(ids);
  const Placed u = place(c, utility(travel));
  const DeviceId p = c.atom("pack");
  c.wire(tone(c, 330.0, 0.2), "out", p, "in0");
  c.wire(c.konst(0.0), kValueOutput, p, "in1");
  c.wire(p, "out", u.group, kMainPort);
  WireId cable;
  if (travel.size() == 1) (void)c.wire(c.konst(u.values[0]), kValueOutput, u.knob, kValueParam);
  if (travel.size() > 1) cable = c.wire(c.laneValues(u.values), kMainPort, u.knob, kValueParam);
  c.out(u.group, kMainPort);
  Song s;
  s.place(c.set);
  Rendered r = render(s, 150, cable.valid() ? std::vector<WireId>{s.idOf(cable)} : std::vector<WireId>{});
  CAPTURE(r.error);
  if (refused != nullptr) *refused = r.cut.at(0);
  else REQUIRE((r.cut.empty() || r.cut[0].empty()));
  return r;
}

}  // namespace

TEST_CASE("BR25.A2 three lanes on a Utility's Gain: lane k is a Utility of its own, for a stereo signal, stereo lanes and mono lanes") {
  for (const In in : {In::Stereo, In::StereoLanes, In::MonoLanes}) perLane({{utility()}, in});
}

TEST_CASE("BR25.A2 lanes on a Stereo Imager's Wide and on a Convolution Reverb's Low Cut: lane k is one of its own") {
  perLane({{imager()}, In::Stereo});
  perLane({{convolution()}, In::Stereo});
  perLane({{imager()}, In::StereoLanes});
}

TEST_CASE("BR25.A2 lanes on an Auto Filter's Env Amount and a Chorus's Feedback: what no lane reaches is played once, lane k sounds the same") {
  perLane({{autoFilter("Env Amount", {0.1, -0.3, 0.45})}, In::Stereo});
  perLane({{autoFilter("Env Amount", {0.1, -0.3, 0.45})}, In::StereoLanes});
  perLane({{chorus()}, In::Stereo});
}

TEST_CASE("BR25.A2 lanes on an Auto Filter's Frequency, which also takes its LFO's two sides: once on three channels, left, middle, right") {
  const std::vector<double> cutoffs = {-0.3, 0.0, 0.25};
  auto lane = [&](uint32_t k) {
    IdSource own;
    Circuit c(own);
    const Placed f = place(c, autoFilter("Frequency", cutoffs));
    c.wire(c.laneValues(f.values), kMainPort, f.knob, kValueParam);
    c.wire(stereoTone(c, 0), "out", f.group, kMainPort);
    const LaneModuleRoles u = lanesOf(c, LaneModule::Unpack, kN, false);
    c.wire(f.group, kMainPort, u.group, kMainPort);
    c.out(u.lane[k], "out");
    return play(c, 150);
  };
  const Chain k{{autoFilter("Frequency", cutoffs)}, In::Stereo};
  const Rendered first = lane(0), last = lane(2), left = alone(k, 0), right = alone(k, 2);
  REQUIRE(peak(left.L) > 1e-3);
  REQUIRE(peak(right.R) > 1e-3);
  CHECK(maxDiff(first.L, left.L) <= kSame * peak(left.L));
  CHECK(maxDiff(last.L, right.R) <= kSame * peak(right.R));
  CHECK(peak(lane(1).L) > 1e-3);
}

TEST_CASE("BR25.A2 lanes on the Mix: lane k has its own share of dry and wet") {
  for (const In in : {In::Stereo, In::StereoLanes, In::MonoLanes}) perLane({{utilityMix()}, in});
}

TEST_CASE("BR25.A2 into the mixer: left stays left, the lanes at the level of a Merge") {
  const Rendered plain = hardLeft({0.0}), lower = hardLeft({-0.05}), lowest = hardLeft({-0.12});
  const Rendered three = hardLeft({0.0, -0.05, -0.12}), equal = hardLeft({0.0, 0.0, 0.0});
  REQUIRE(peak(plain.L) > 0.05);
  CHECK(peak(three.R) == 0.0);
  CHECK(peak(equal.R) == 0.0);
  std::vector<float> sum(plain.L.size());
  for (size_t i = 0; i < sum.size(); ++i) sum[i] = plain.L[i] + lower.L[i] + lowest.L[i];
  CHECK(peak(lowest.L) < 0.9 * peak(plain.L));
  CHECK(maxDiff(three.L, sum, 1.0 / std::sqrt(3.0)) <= 1e-5 * peak(three.L));
  CHECK(maxDiff(equal.L, plain.L, std::sqrt(3.0)) <= 1e-5 * peak(equal.L));  // + 4.77 dB
}

TEST_CASE("BR25.A2 the same lanes into the Utility and into the Drive of a Saturator behind it: lane k is the two with value k") {
  Module sat{"Saturator", stock<StockModuleOptions>([](IdSource& i, const StockModuleOptions& o) { return saturatorBlocks(i, o); }), "Drive", {}};
  perLane({{utility({0.0, 0.05, 0.1}), sat}, In::Stereo});
}

TEST_CASE("BR25.A2 the Utility's output on its own Gain beside the lanes: lane k is a Utility with that loop") {
  perLane({{utility()}, In::Stereo, true});
}

TEST_CASE("BR25.A2 nine lanes on Gain: the cable is refused with its reason, the Utility plays as without it") {
  std::string why;
  const Rendered r = hardLeft(std::vector<double>(9, -0.05), &why), plain = hardLeft({});
  CHECK(why == std::string(kLaneControlRefusal));
  CHECK(maxDiff(r.L, plain.L) == 0.0);
}

TEST_CASE("BR25.A2 the JIT plays the lanes on a Utility's Gain as the interpreter does") {
  const Chain k{{utility()}, In::StereoLanes};
  const Rendered a = onLanes(k, 1, false), b = onLanes(k, 1, true);
  CHECK(maxDiff(a.L, b.L) <= kSame * peak(a.L));
  CHECK(maxDiff(a.R, b.R) <= kSame * peak(a.R));
}
