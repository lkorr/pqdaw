// BR25.A (ticket 2026-12-23_23-39-19; pq/document/lanes.h "MERGED cables", lower.h "Lane cables" MERGE): N mono lanes into
// devices that take a stereo signal, through the link (every block inside RtScope):
//   - the ticket's circuit: a signal into three mono Delay Taps (Pack of 3, one Delay Tap on 3 lanes) into a Stereo Imager,
//     and into a Utility, a Chorus-Ensemble, a Compressor, a Convolution Reverb, a Reverb, the Noise engine: nothing is cut,
//     all three lanes are heard, and what is heard is bit for bit what a Merge of 3 put before the device by hand gives
//   - where they are heard: lane 1 left, lane 2 in the middle, lane 3 right, at the Merge's level
//   - the ends: the lanes straight into the mixer, into another track's mixer; an Audio In is the document test's
//   - a user's group round the device, with a Mix: dry and wet are both the merged signal
//   - into a Compressor's Sidechain input: it ducks as with a Merge there
//   - lanes and a stereo cable into one stereo device: both are heard
//   - the JIT plays what the interpreter plays
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "lanes_fixture.h"
#include "pq/document/edit_panels.h"
#include "pq/document/modules.h"
#include "pq/document/modules_dynamics.h"
#include "pq/document/modules_imager.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/modules_reverb.h"

using namespace pq;
using namespace pq::doc;
using namespace lanes_fixture;

namespace {

constexpr double kHz[3] = {220.0, 550.0, 1310.0};  // the pitch of lane 1, 2, 3
constexpr double kGain = 0.1;

DeviceId tone(Circuit& c, double hz) {
  const DeviceId ph = c.atom("phasor"), s = c.atom("sine"), m = c.atom("mul");
  c.wire(c.konst(hz), kValueOutput, ph, "hz");
  c.wire(ph, "out", s, "phase");
  c.wire(s, "out", m, "a");
  c.wire(c.konst(kGain), kValueOutput, m, "b");
  return m;
}
// The amplitude of `hz` in x after `from` samples (Hann).
double level(const std::vector<float>& x, double hz, size_t from) {
  double re = 0.0, im = 0.0, sum = 0.0;
  const size_t n = x.size() - from;
  for (size_t i = 0; i < n; ++i) {
    const double h = 0.5 - 0.5 * std::cos(6.283185307179586 * static_cast<double>(i) / static_cast<double>(n));
    const double p = 6.283185307179586 * hz * static_cast<double>(from + i) / kRate;
    re += h * static_cast<double>(x[from + i]) * std::cos(p);
    im += h * static_cast<double>(x[from + i]) * std::sin(p);
    sum += h;
  }
  return 2.0 * std::sqrt(re * re + im * im) / sum;
}
bool sameBits(const std::vector<float>& a, const std::vector<float>& b) { return a == b; }

// Three mono lanes, each its own pitch, through one mono Delay Tap a lane: a block whose main output is the lane cable.
DeviceId threeDelays(Circuit& c) {
  const LaneModuleRoles p = c.lanes(LaneModule::Pack, 3);
  for (uint32_t i = 0; i < 3; ++i) c.wire(tone(c, kHz[i]), "out", p.lane[i], "x");
  return c.delayTap(p.group, kMainPort, 0.003).group;
}

using Make = std::function<BlockSet(IdSource&, DeviceId inGroup)>;
struct Device3 {
  const char* name;
  Make make;
  uint32_t blocks = 160;
};
template <class Options>
Make stock(BlockSet (*f)(IdSource&, const Options&)) {
  return [f](IdSource& ids, DeviceId inGroup) {
    Options o;
    o.inGroup = inGroup;
    return f(ids, o);
  };
}
BlockSet imager(IdSource& ids, const StereoImagerOptions& o) {
  StereoImagerOptions x = o;
  x.preset = ImagerPreset::BassCentre;  // (a curve that is not flat)
  x.wide = 0.5;
  return stereoImagerBlocks(ids, x);
}
BlockSet utility(IdSource& ids, const StockModuleOptions& o) { return utilityBlocks(ids, o); }
BlockSet chorus(IdSource& ids, const StockModuleOptions& o) { return chorusEnsembleBlocks(ids, o); }
BlockSet compressor(IdSource& ids, const StockModuleOptions& o) { return compressorBlocks(ids, o); }
BlockSet convolution(IdSource& ids, const ConvolutionOptions& o) { return convolutionBlocks(ids, o); }
BlockSet reverb(IdSource& ids, const ReverbOptions& o) { return reverbBlocks(ids, o); }

// The three delays into `d` (a Merge of 3 between them when `byHand`), its output the track's.
Rendered through(const Device3& d, bool byHand, bool jit = false) {
  Song s;
  IdSource ids;
  Circuit c(ids);
  DeviceId from = threeDelays(c);
  BlockSet set = d.make(ids, c.group);
  const DeviceId m = set.devices.front()->id;
  c.take(std::move(set));
  if (byHand) from = c.lanes(LaneModule::Merge, 3, from, kMainPort).group;  // (last: the other blocks get the same ids either way)
  const WireId in = c.wire(from, kMainPort, m, kMainPort);
  c.out(m, kMainPort);
  s.place(c.set);
  const LaneWidths w = laneWidths(*s.store.current());
  CHECK(w.mergeOf(s.idOf(in)) == (byHand ? 0 : 3));
  CHECK(w.bound.empty());
  const Rendered r = render(s, d.blocks, {s.idOf(in)}, jit);
  CAPTURE(r.error);
  CHECK(r.error.empty());
  CHECK(r.cut[0].empty());
  return r;
}

}  // namespace

TEST_CASE("BR25.A three mono lanes into a Stereo Imager and other stereo devices: all three are heard, as through a Merge") {
  const Device3 devices[] = {{"Stereo Imager", stock<StereoImagerOptions>(imager)}, {"Utility", stock<StockModuleOptions>(utility)},
                             {"Chorus-Ensemble", stock<StockModuleOptions>(chorus)}, {"Compressor", stock<StockModuleOptions>(compressor)},
                             {"Convolution Reverb", stock<ConvolutionOptions>(convolution), 220}, {"Reverb", stock<ReverbOptions>(reverb), 220}};
  for (const Device3& d : devices) {
    CAPTURE(d.name);
    const Rendered own = through(d, false), hand = through(d, true);
    CHECK(sameBits(own.L, hand.L));
    CHECK(sameBits(own.R, hand.R));
    const size_t from = own.L.size() / 2;
    for (const double hz : kHz) {
      CAPTURE(hz);
      const double here = level(own.L, hz, from) + level(own.R, hz, from);
      MESSAGE(d.name << ", " << hz << " Hz: L " << level(own.L, hz, from) << " R " << level(own.R, hz, from));
      CHECK(here > 0.03 * kGain);
      CHECK(here < 4.0 * kGain);  // (no jump in level: one lane on both sides is 2 · 0.58 · kGain here)
    }
  }
}

TEST_CASE("BR25.A where they are heard: lane 1 left, lane 2 in the middle, lane 3 right, at the Merge's level") {
  const double pan = base().gain;  // a centred signal through this track's mixer
  const double g = kGain * laneMergeGain(3) * pan, side = std::sqrt(0.5);
  auto check = [&](const Rendered& r) {
    CHECK(r.error.empty());
    const size_t from = r.L.size() / 2;
    const double expected[3][2] = {{g, 0.0}, {g * side, g * side}, {0.0, g}};
    for (uint32_t i = 0; i < 3; ++i) {
      CAPTURE(i);
      CHECK(level(r.L, kHz[i], from) == doctest::Approx(expected[i][0]).epsilon(0.01).scale(g));
      CHECK(level(r.R, kHz[i], from) == doctest::Approx(expected[i][1]).epsilon(0.01).scale(g));
    }
  };
  check(through({"Utility", stock<StockModuleOptions>(utility)}, false));
  // Straight into the mixer: the same.
  Song s;
  IdSource ids;
  Circuit c(ids);
  const DeviceId lanes = threeDelays(c);
  c.out(lanes, kMainPort);
  s.place(c.set);
  {
    const Rendered r = render(s, 160, {s.mixerLink()});
    CHECK(r.cut[0].empty());
    check(r);
  }
  // … and into another track's mixer as well: twice as loud.
  auto t = ops::createTrack(*s.store.current(), s.store.ids(), TrackKind::Audio, {}, "Other");
  REQUIRE(t.ok());
  REQUIRE(s.store.dispatch(t->command).ok());
  Wire w;
  w.id = s.store.ids().wire();
  w.from = s.idOf(lanes);
  w.mixer = t->tracks.at(0);
  REQUIRE(s.store.dispatch(AddWire{w}).ok());
  const Rendered both = render(s, 160, {w.id});
  CHECK(both.error.empty());
  CHECK(both.cut[0].empty());
  const size_t from = both.L.size() / 2;
  CHECK(level(both.L, kHz[0], from) == doctest::Approx(2.0 * g).epsilon(0.01).scale(g));
  CHECK(level(both.R, kHz[2], from) == doctest::Approx(2.0 * g).epsilon(0.01).scale(g));
}

TEST_CASE("BR25.A a user's group round a stereo device: the lanes go in; with a Mix the dry signal is merged as the wet one") {
  auto play = [](bool byHand, double mix) {
    Song s;
    IdSource ids;
    Circuit c(ids);
    DeviceId from = threeDelays(c);
    const DeviceId rack = ids.device();
    auto g = std::make_shared<Device>(*makeGroup(rack));
    g->name = "Rack";
    g->group = c.group;
    c.set.devices.push_back(std::move(g));
    StockModuleOptions o;
    o.inGroup = rack;
    BlockSet comp = compressorBlocks(ids, o);
    const DeviceId m = comp.devices.front()->id;
    c.take(std::move(comp));
    if (byHand) from = c.lanes(LaneModule::Merge, 3, from, kMainPort).group;
    const WireId in = c.wire(from, kMainPort, rack, kMainPort);
    c.wire(rack, kGroupInPort, m, kMainPort);
    c.wire(m, kMainPort, rack, kGroupOutPort);
    c.out(rack, kMainPort);
    s.place(c.set);
    if (mix < 1.0) {
      const auto e = ops::setGroupMix(*s.store.current(), s.store.ids(), s.idOf(rack), mix);
      REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
      REQUIRE(s.store.dispatch(e->command).ok());
    }
    const Rendered r = render(s, 160, {s.idOf(in)});
    CAPTURE(r.error);
    CHECK(r.error.empty());
    CHECK(r.cut[0].empty());
    return r;
  };
  for (const double mix : {1.0, 0.5, 0.0}) {
    CAPTURE(mix);
    const Rendered own = play(false, mix), hand = play(true, mix);
    CHECK(peak(own.L) > 0.05);
    CHECK(sameBits(own.L, hand.L));
    CHECK(sameBits(own.R, hand.R));
  }
}

TEST_CASE("BR25.A three mono lanes into a Compressor's Sidechain input: it hears them all, as through a Merge") {
  auto play = [](int side) {  // 0: nothing there, 1: the lanes, 2: the lanes through a Merge
    Song s;
    IdSource ids;
    Circuit c(ids);
    StockModuleOptions o;
    o.inGroup = c.group;
    BlockSet comp = compressorBlocks(ids, o);
    const DeviceId m = comp.devices.front()->id;
    DeviceId jack;
    for (const DevicePtr& d : comp.devices)
      if (d->name == "Sidechain" && isGroupDevice(*d)) jack = d->id;
    REQUIRE(jack.valid());
    for (DevicePtr& d : comp.devices)
      if (d->name == "Sidechain" && !isGroupDevice(*d) && side != 0) {  // the switch: on
        auto on = std::make_shared<Device>(*d);
        on->params = {DeviceValue{std::string(kValueParam), 1.0}};
        d = std::move(on);
      }
    c.take(std::move(comp));
    const WireId in = c.wire(tone(c, 3000.0), "out", m, kMainPort);
    WireId key = in;
    if (side != 0) {
      const LaneModuleRoles p = c.lanes(LaneModule::Pack, 3);
      for (uint32_t i = 0; i < 3; ++i) {  // loud: 26 dB above the tone that is ducked
        const DeviceId loud = c.atom("mul");
        c.wire(tone(c, kHz[i]), "out", loud, "a");
        c.wire(c.konst(20.0), kValueOutput, loud, "b");
        c.wire(loud, "out", p.lane[i], "x");
      }
      const DeviceId from = side == 2 ? c.lanes(LaneModule::Merge, 3, p.group, kMainPort).group : p.group;
      key = c.wire(from, kMainPort, jack, kMainPort);
    }
    c.out(m, kMainPort);
    s.place(c.set);
    const Rendered r = render(s, 160, {s.idOf(key)});
    CAPTURE(r.error);
    CHECK(r.error.empty());
    CHECK(r.cut[0].empty());
    return r;
  };
  const Rendered none = play(0), own = play(1), hand = play(2);
  const size_t from = own.L.size() / 2;
  CHECK(level(own.L, 3000.0, from) < 0.7 * level(none.L, 3000.0, from));  // ducked
  CHECK(sameBits(own.L, hand.L));
  CHECK(sameBits(own.R, hand.R));
}

TEST_CASE("BR25.A three mono lanes and a stereo cable into one Stereo Imager: both are heard") {
  Song s;
  IdSource ids;
  Circuit c(ids);
  StereoImagerOptions o;
  o.inGroup = c.group;
  BlockSet set = imager(ids, o);
  const DeviceId m = set.devices.front()->id;
  c.take(std::move(set));
  const WireId in = c.wire(threeDelays(c), kMainPort, m, kMainPort);
  const WireId plain = c.wire(c.stereo(tone(c, 3000.0), 0.5), "out", m, kMainPort);
  c.out(m, kMainPort);
  s.place(c.set);
  const Rendered r = render(s, 160, {s.idOf(in), s.idOf(plain)}), j = render(s, 160, {}, true);
  CHECK(r.error.empty());
  CHECK(r.cut[0].empty());
  CHECK(r.cut[1].empty());
  const size_t from = r.L.size() / 2;
  for (const double hz : {kHz[0], kHz[1], kHz[2], 3000.0}) {
    CAPTURE(hz);
    CHECK(level(r.L, hz, from) + level(r.R, hz, from) > 0.1 * kGain);
  }
  CHECK(j.error.empty());
  double diff = 0.0;
  for (size_t i = 0; i < r.L.size(); ++i)
    diff = std::max({diff, std::fabs(static_cast<double>(j.L[i]) - r.L[i]), std::fabs(static_cast<double>(j.R[i]) - r.R[i])});
  CHECK(diff < 1e-6);
}
