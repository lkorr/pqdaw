// BR25.A3 (pq/document/src/lane_replicate.h "Shared, not copied"; lower.h "Group Mix"): what an analyser (Stereo Image, Phase
// Scope, Spectrum …) INSIDE a module that is played once per lane shows, through the link (every block inside RtScope). It is one
// engine for all lanes; it shows what one at the same place outside shows, behind a Merge where the lanes differ. At 1, 2 and 3
// lanes, sample by sample (the rings of the two are compared):
//   - lanes on a control (a Utility's Gain, a Stereo Imager's Wide): at the module's input the signal that goes in, whatever the
//     number of lanes (it was N times as large); at its output the lanes merged
//   - N stereo lanes in the module's main input: at its input and at its output the lanes merged
//   - the module's Mix below 100 %, and lanes on the Mix: at its output the lanes after the Mix, merged
//   - a display put inside changes nothing that is heard
//   - three equal lanes: 10 log10 3 = 4.8 dB over one, in the display as in the mixer
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "lanes_fixture.h"
#include "pq/document/modules.h"
#include "pq/document/modules_effects.h"
#include "pq/document/modules_imager.h"
#include "pq/document/modules_lanes.h"

using namespace pq;
using namespace pq::doc;
using namespace lanes_fixture;

namespace {

constexpr uint32_t kFrames = 2048;  // compared, at the end
constexpr double kSame = 1e-6;      // of the peak

DeviceId tone(Circuit& c, double hz, double gain) {
  const DeviceId ph = c.atom("phasor"), s = c.atom("sine"), m = c.atom("mul");
  c.wire(c.konst(hz), kValueOutput, ph, "hz");
  c.wire(ph, "out", s, "phase");
  c.wire(s, "out", m, "a");
  c.wire(c.konst(gain), kValueOutput, m, "b");
  return m;
}
// Signal i: its own pitches and levels, left and right different.
DeviceId stereoTone(Circuit& c, uint32_t i) {
  const double hz = 170.0 * std::pow(1.7, static_cast<double>(i));
  const DeviceId p = c.atom("pack");
  c.wire(tone(c, hz, 0.3 / (1.0 + i)), "out", p, "in0");
  c.wire(tone(c, hz * 1.37, 0.2 / (1.0 + 0.6 * i)), "out", p, "in1");
  return p;
}
LaneModuleRoles stereoLanes(Circuit& c, LaneModule kind, uint32_t n) {
  LaneModuleOptions o;
  o.inGroup = c.group;
  o.lanes = n;
  o.stereo = true;
  LaneModuleRoles r;
  c.take(laneModuleBlocks(c.ids, kind, o, &r));
  return r;
}
DeviceId analyser(Circuit& c, DeviceId inGroup) {
  const DeviceId id = c.ids.device();
  auto d = std::make_shared<Device>(*makeDevice(id, std::string(kMetaDevicePrefix) + "stereo_image", DeviceKind::AudioEffect));
  d->name = "Stereo Image";
  d->group = inGroup;
  c.set.devices.push_back(std::move(d));
  return id;
}

enum class Which { Utility, Imager };
struct Module {
  DeviceId group, in, out, knob, mix;  // in / out: analysers put before everything and after everything inside
};
const DevicePtr& blockOf(const BlockSet& s, DeviceId id) {
  const auto it = std::find_if(s.devices.begin(), s.devices.end(), [&](const DevicePtr& d) { return d->id == id; });
  REQUIRE(it != s.devices.end());
  return *it;
}
Module place(Circuit& c, Which which, bool displays) {
  BlockSet s;
  if (which == Which::Utility) {
    StockModuleOptions o;
    o.inGroup = c.group;
    s = utilityBlocks(c.ids, o);
  } else {
    StereoImagerOptions o;
    o.inGroup = c.group;
    s = stereoImagerBlocks(c.ids, o);
  }
  Module m;
  m.group = s.devices.front()->id;
  const std::string_view knob = which == Which::Utility ? "Gain" : "Wide";
  for (const DevicePtr& d : s.devices) {
    if (!isValueDevice(*d)) continue;
    if (!m.knob.valid() && d->name == knob) m.knob = d->id;
    if (!m.mix.valid() && d->name == "Mix") m.mix = d->id;
  }
  REQUIRE(m.knob.valid());
  REQUIRE(m.mix.valid());
  if (!displays) {
    c.take(std::move(s));
    return m;
  }
  m.in = analyser(c, m.group), m.out = analyser(c, m.group);
  for (Wire& w : s.wires) {
    if (w.from == m.group && w.port == kGroupInPort) w.from = m.in, w.port = "out";
    if (w.to == m.group && w.param == kGroupOutPort) w.to = m.out, w.param = "in";
  }
  c.take(std::move(s));
  c.wire(m.group, kGroupInPort, m.in, "in");
  c.wire(m.out, "out", m.group, kGroupOutPort);
  return m;
}
// What a raw cable brings to move `knob` by `travel` of its range: on a linear curve it adds in the knob's units (lower.h).
double rawFor(const Device& knob, double travel) {
  const dsp::Curve& c = *knob.curve(kValueParam);
  const double at = knob.param(kValueParam)->value;
  return dsp::curveIsLinear(c) ? dsp::evalCurve(c, at + travel) - dsp::evalCurve(c, at) : travel;
}

struct Case {
  Which which = Which::Utility;
  uint32_t n = 1;
  bool inLanes = false;   // the lanes are in the main input (else on a control)
  bool onMix = false;     // … on the Mix (else on the module's knob)
  double mix = 1.0;       // where the Mix stands
  bool displays = true;   // the analysers inside are there
  std::vector<double> travel{-0.12, 0.0, -0.05};
};
struct Seen {
  std::vector<float> l, r;
};
struct Heard {
  Seen in, out;            // the analysers inside
  Seen inWant, outWant;    // those outside, at the same places
  std::vector<float> L;    // the mixer's left
};
Heard hear(const Case& k) {
  Song s;
  IdSource ids;
  Circuit c(ids);
  const Module m = place(c, k.which, k.displays);
  for (DevicePtr& d : c.set.devices)
    if (d->id == m.mix) {
      auto x = std::make_shared<Device>(*d);
      x->params = {DeviceValue{std::string(kValueParam), k.mix}};
      d = std::move(x);
    }
  auto merged = [&](DeviceId from, std::string_view port) {  // (behind a Merge where there are lanes)
    const DeviceId a = analyser(c, c.group);
    if (k.n == 1) {
      c.wire(from, port, a, "in");
    } else {
      const DeviceId g = stereoLanes(c, LaneModule::Merge, k.n).group;
      c.wire(from, port, g, kMainPort);
      c.wire(g, kMainPort, a, "in");
    }
    return a;
  };
  DeviceId inWant;
  if (k.inLanes && k.n > 1) {
    const LaneModuleRoles p = stereoLanes(c, LaneModule::Pack, k.n);
    for (uint32_t i = 0; i < k.n; ++i) c.wire(stereoTone(c, i), "out", p.lane[i], kMainPort);
    c.wire(p.group, kMainPort, m.group, kMainPort);
    inWant = merged(p.group, kMainPort);
  } else {
    const DeviceId src = stereoTone(c, 0);
    c.wire(src, "out", m.group, kMainPort);
    c.wire(src, "out", inWant = analyser(c, c.group), "in");
  }
  if (!k.inLanes) {
    const DeviceId knob = k.onMix ? m.mix : m.knob;
    std::vector<double> v;
    for (uint32_t i = 0; i < k.n; ++i) v.push_back(rawFor(*blockOf(c.set, knob), k.travel[i]));
    if (k.n == 1) {
      c.wire(c.konst(v[0]), kValueOutput, knob, kValueParam);
    } else if (k.n == 2) {  // (two mono lanes are a stereo cable like any, which gives a control its left: two STEREO lanes)
      const LaneModuleRoles p = stereoLanes(c, LaneModule::Pack, k.n);
      for (uint32_t i = 0; i < k.n; ++i) c.wire(c.konst(v[i]), kValueOutput, p.lane[i], kMainPort);
      c.wire(p.group, kMainPort, knob, kValueParam);
    } else {
      c.wire(c.laneValues(v), kMainPort, knob, kValueParam);
    }
  }
  const DeviceId outWant = merged(m.group, kMainPort);
  c.out(outWant, "out");
  s.place(c.set);

  Player player(s.store.current());
  auto ring = [&](DeviceId was) {
    std::shared_ptr<TapRing> t = player.link->deviceAnalysisTap(s.idOf(was));
    REQUIRE(t != nullptr);
    t->addReader();
    return t;
  };
  std::vector<std::shared_ptr<TapRing>> rings;
  if (k.displays) rings = {ring(m.in), ring(m.out), ring(inWant), ring(outWant)};
  Heard h;
  std::vector<float> R;
  player.run(100, h.L, R);
  CHECK(player.link->lastError() == "");
  Seen* seen[4] = {&h.in, &h.out, &h.inWant, &h.outWant};
  for (size_t i = 0; i < rings.size(); ++i) {
    seen[i]->l.resize(kFrames), seen[i]->r.resize(kFrames);
    REQUIRE(rings[i]->written() >= kFrames);
    const uint64_t from = rings[i]->written() - kFrames;
    REQUIRE(rings[i]->read(0, from, kFrames, seen[i]->l.data()) == kFrames);
    REQUIRE(rings[i]->read(1, from, kFrames, seen[i]->r.data()) == kFrames);
    rings[i]->removeReader();
  }
  return h;
}
double worst(const Seen& a, const Seen& b) {
  double m = 0.0;
  for (size_t i = 0; i < a.l.size(); ++i)
    m = std::max({m, std::fabs(static_cast<double>(a.l[i]) - b.l[i]), std::fabs(static_cast<double>(a.r[i]) - b.r[i])});
  return m;
}
double level(const std::vector<float>& x) {  // dB, of the last kFrames
  double e = 0.0;
  for (size_t i = x.size() - kFrames; i < x.size(); ++i) e += static_cast<double>(x[i]) * x[i];
  return 10.0 * std::log10(e / kFrames + 1e-30);
}
void same(const std::string& at, const Seen& shown, const Seen& want) {
  CAPTURE(at);
  const double top = std::max(peak(want.l), peak(want.r));
  CHECK(top > 0.02);
  CHECK(worst(shown, want) <= kSame * top);
}

}  // namespace

TEST_CASE("BR25.A3 lanes on a control: an analyser at the module's input shows what goes in, one at its output the lanes merged") {
  for (const Which which : {Which::Utility, Which::Imager}) {
    CAPTURE(static_cast<int>(which));
    double one = 0.0;
    for (const uint32_t n : {1u, 2u, 3u}) {
      CAPTURE(n);
      Case k;
      k.which = which, k.n = n;
      if (which == Which::Imager) k.travel = {-0.3, 0.1, 0.4};
      const Heard h = hear(k);
      same("input", h.in, h.inWant);
      same("output", h.out, h.outWant);
      if (n == 1) one = level(h.in.l);
      CHECK(level(h.in.l) == doctest::Approx(one).epsilon(1e-4));
    }
  }
}

TEST_CASE("BR25.A3 stereo lanes in the main input: the analysers at the module's input and output show them merged") {
  for (const Which which : {Which::Utility, Which::Imager})
    for (const uint32_t n : {1u, 2u, 3u}) {
      CAPTURE(static_cast<int>(which));
      CAPTURE(n);
      Case k;
      k.which = which, k.n = n, k.inLanes = true;
      const Heard h = hear(k);
      same("input", h.in, h.inWant);
      same("output", h.out, h.outWant);
    }
}

TEST_CASE("BR25.A3 a Mix below 100 %, and lanes on the Mix: the analyser at the module's output shows the lanes after it, merged") {
  for (const bool inLanes : {false, true})
    for (const bool onMix : {false, true})
      for (const uint32_t n : {1u, 2u, 3u}) {
        if (inLanes && onMix) continue;
        CAPTURE(inLanes);
        CAPTURE(onMix);
        CAPTURE(n);
        Case k;
        k.n = n, k.inLanes = inLanes, k.onMix = onMix, k.mix = onMix ? 0.9 : 0.25;
        if (onMix) k.travel = {-0.8, -0.1, -0.4};
        const Heard h = hear(k);
        same("input", h.in, h.inWant);
        same("output", h.out, h.outWant);
      }
}

TEST_CASE("BR25.A3 a display put inside a module changes nothing that is heard: it still runs per lane") {
  // (its In read by an analyser as well: the estimate took it for a module that takes any width, and played it once, the lanes'
  // lefts before their rights; lanes.cpp groupTakes)
  for (const bool inLanes : {false, true})
    for (const uint32_t n : {1u, 2u, 3u}) {
      CAPTURE(inLanes);
      CAPTURE(n);
      Case k;
      k.n = n, k.inLanes = inLanes;
      const Heard with = hear(k);
      k.displays = false;
      const Heard without = hear(k);
      double m = 0.0;
      for (size_t i = 0; i < with.L.size(); ++i) m = std::max(m, std::fabs(static_cast<double>(with.L[i]) - without.L[i]));
      CHECK(peak(without.L) > 0.02);
      CHECK(m <= kSame * peak(without.L));
    }
}

TEST_CASE("BR25.A3 equal lanes: the display at the output rises as the mixer does, the one at the input stays") {
  Case k;
  k.travel = {0.0, 0.0, 0.0};
  const Heard one = hear(k);
  for (const uint32_t n : {2u, 3u}) {
    CAPTURE(n);
    k.n = n;
    const Heard h = hear(k);
    const double up = 10.0 * std::log10(static_cast<double>(n));
    CHECK(level(h.out.l) - level(one.out.l) == doctest::Approx(up).epsilon(1e-3));
    CHECK(level(h.L) - level(one.L) == doctest::Approx(up).epsilon(1e-3));
    CHECK(std::fabs(level(h.in.l) - level(one.in.l)) < 1e-3);
  }
}
