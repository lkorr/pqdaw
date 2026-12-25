// MC.1: the Multiband Compressor module (pq/document/modules_eq.h "the Multiband Compressor", pq/dsp/level_gain.h) through the
// real lowering and the link, every block under RtScope (dynamics_fixture.h render).
//   at rest    a new one is a Multiband Split: the same impulse response, flat; interpreter == JIT
//   law        a 1 kHz sine through its soloed Mid band comes out at the level the formula says, over and under both thresholds;
//              Output, Gain, Input and Amount where they belong; interpreter == JIT with everything at work
//   cost       a band whose Active is off has no level_gain (nor its pack and channels); two bands have two
//   presets    every factory row names a control its module has and gives its value; OTT and Flatline are Ableton's numbers
//   bands      removeMultibandBand: the lowest, a middle and the highest band go, the rest keeps group, values and crossovers; one
//              undo step; refused at two bands; the Split too. setMultibandBands keeps the module's own controls and its Mix
//   sleep      with upward compression at work every unit is idle between two notes
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "../support/blocks.h"
#include "dynamics_fixture.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_eq.h"
#include "pq/document/panel.h"
#include "pq/document/store.h"

using namespace pq;
using namespace pq::doc;
using namespace dynamics_fixture;

namespace {

ops::Edit run(DocumentStore& s, const ops::EditResult& e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(s.dispatch(e->command).ok());
  return *e;
}
double units(const DocumentStore& s, DeviceId v) {
  const Device* d = findDevice(*s.current(), v).device;
  REQUIRE(d != nullptr);
  return valueBlockUnits(*d);
}
void setUnits(DocumentStore& s, DeviceId v, double value) {
  REQUIRE(v.valid());
  const dsp::Curve& c = *findDevice(*s.current(), v).device->curve(kValueParam);
  REQUIRE(s.dispatch(SetDeviceParam{v, std::string(kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, value), 0.0)}).ok());
  CHECK(units(s, v) == doctest::Approx(value).epsilon(1e-4));
}
MultibandInfo infoOf(const DocumentStore& s, DeviceId module) {
  const std::optional<MultibandInfo> i = multibandInfo(*s.current(), module);
  REQUIRE(i.has_value());
  return *i;
}

// An audio track playing `source` (made by the caller) into module `key`.
struct Rig {
  DocumentStore store;
  TrackId track;
  DeviceId mb;
  template <class F>
  Rig(std::string_view key, F&& source) {
    store.setDeviceLibrary(&library());
    track = run(store, ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0);
    const DeviceId src = run(store, ops::pasteBlocks(*store.current(), store.ids(), track, source(store.ids()))).devices.at(0);
    run(store, ops::insertOnPath(*store.current(), store.ids(), src, 0));
    mb = test_blocks::addModule(store, track, key);
  }
  MultibandInfo info() const { return infoOf(store, mb); }
  void set(DeviceId v, double value) { setUnits(store, v, value); }
};

BlockSet impulse(IdSource& ids) {  // one frame at beat 1, the right channel half
  SourceKit k(ids);
  const SourceKit::Ref beat = k.op("transport.beat", {});
  const SourceKit::Ref imp = k.sub(k.from(beat, 1.0), k.from(beat, 1.0 + 1.0 / kBeat));
  return k.finish(imp, k.mul(imp, k.V(0.5)));
}
double worstDiff(const golden::Channels& a, const golden::Channels& b) {
  REQUIRE(a[0].size() == b[0].size());
  double d = 0.0;
  for (size_t c = 0; c < 2; ++c)
    for (size_t i = 0; i < a[c].size(); ++i) d = std::max(d, static_cast<double>(std::fabs(a[c][i] - b[c][i])));
  return d;
}

// The control a preset's row names: the module's own value blocks first, then those of the band group before the '/'.
DeviceId control(const DocumentStore& s, DeviceId module, std::string_view path) {
  const DeviceLoc at = findDevice(*s.current(), module);
  DeviceId in = module;
  if (const size_t cut = path.find('/'); cut != std::string_view::npos) {
    in = {};
    for (const Device* d : groupMembersDeep(at.track->devices, module))
      if (d->group == module && isGroupDevice(*d) && d->name == path.substr(0, cut)) in = d->id;
    path.remove_prefix(cut + 1);
  }
  if (!in.valid()) return {};
  for (const Device* d : groupMembersDeep(at.track->devices, in))
    if (d->group == in && isValueDevice(*d) && d->name == path) return d->id;
  if (in == module) return {};
  for (const Device* d : groupMembersDeep(at.track->devices, in))
    if (isValueDevice(*d) && d->name == path) return d->id;
  return {};
}
void apply(DocumentStore& s, DeviceId module, const MultibandPreset& preset) {
  run(s, ops::setMultibandBands(*s.current(), s.ids(), module, preset.bands));
  for (const MultibandPresetValue& v : preset.values) {
    CAPTURE(std::string(v.control));
    const DeviceId d = control(s, module, v.control);
    REQUIRE(d.valid());
    setUnits(s, d, v.value);
  }
}
const MultibandPreset& preset(std::string_view name) {
  for (const MultibandPreset& p : multibandCompressorPresets())
    if (p.name == name) return p;
  FAIL("no preset " << std::string(name));
  return multibandCompressorPresets().front();
}

double kneed(double over, double width) {
  if (over >= 0.5 * width) return over;
  if (over <= -0.5 * width) return 0.0;
  return (over + 0.5 * width) * (over + 0.5 * width) / (2.0 * width);
}

}  // namespace

TEST_CASE("MC.1 module: a new Multiband Compressor is a Multiband Split; interpreter == JIT") {
  const Rig split("multiband_split", impulse);
  const Rig mc("multiband_compressor", impulse);
  CHECK(mc.info().bands == 3);
  CHECK(mc.info().dynamics);
  CHECK_FALSE(split.info().dynamics);
  uint32_t latency = 1;
  const auto frames = static_cast<uint32_t>(2 * kBeat);
  const golden::Channels a = render(split.store.current(), frames), b = render(mc.store.current(), frames, false, &latency);
  CHECK(latency == 0);
  CHECK(peakOf(b[0], 0, b[0].size()) > 0.1);
  CHECK(worstDiff(a, b) <= 1e-6);
  CHECK(worstDiff(b, render(mc.store.current(), frames, true)) <= 1e-6);
}

TEST_CASE("MC.1 module: a sine through one band comes out at the level the law gives, over and under both thresholds") {
  const auto frames = static_cast<uint32_t>(1.5 * kRate);
  auto level = [&](const Rig& r) {  // the settled output's peak, dB
    const golden::Channels o = render(r.store.current(), frames);
    return db(peakOf(o[0], o[0].size() - 9600, o[0].size()));
  };
  for (const double in : {-6.0, -20.0, -33.0, -50.0}) {
    CAPTURE(in);
    Rig r("multiband_compressor", [&](IdSource& ids) { return sourceBlocks(ids, std::pow(10.0, in / 20.0), {}, true); });
    const MultibandInfo i = r.info();
    const MultibandBand& mid = i.band[1];  // 200 Hz … 2 kHz: the sine is at 1 kHz
    r.set(mid.solo, 1.0);
    const double rest = level(r);
    CHECK(std::fabs(rest - in) < 0.7);  // (-0.55 dB: the band's own response there)
    auto law = [&](double input) {
      const double l = rest - 3.0103 + input;  // RMS
      return -0.75 * kneed(l + 24.0, 6.0) + 0.5 * kneed(-36.0 - l, 6.0);
    };
    r.set(mid.above, -24.0);
    r.set(mid.aboveRatio, -0.75);  // 4 : 1
    r.set(mid.below, -36.0);
    r.set(mid.belowRatio, 0.5);  // 1 : 2
    CHECK(std::fabs(level(r) - (rest + law(0.0))) < 0.15);
    r.set(mid.input, 6.0);
    CHECK(std::fabs(level(r) - (rest + 6.0 + law(6.0))) < 0.15);
    r.set(i.amount, 0.5);
    CHECK(std::fabs(level(r) - (rest + 6.0 + 0.5 * law(6.0))) < 0.15);
    r.set(mid.gain, 3.0);
    r.set(i.output, -5.0);
    CHECK(std::fabs(level(r) - (rest + 6.0 + 0.5 * law(6.0) - 2.0)) < 0.15);
    // Off: neither the law nor Input; Gain and Output stay.
    r.set(mid.active, 0.0);
    CHECK(std::fabs(level(r) - (rest - 2.0)) < 0.05);
  }
}

TEST_CASE("MC.1 module: with OTT's values the JIT gives the interpreter's samples") {
  Rig r("multiband_compressor", [](IdSource& ids) { return sourceBlocks(ids, 0.02, {{0.5, 0.7}, {1.0, 0.01}, {1.5, 0.3}}, true); });
  apply(r.store, r.mb, preset("OTT"));
  const auto frames = static_cast<uint32_t>(2 * kBeat);
  const golden::Channels a = render(r.store.current(), frames), b = render(r.store.current(), frames, true);
  CHECK(peakOf(a[0], 0, a[0].size()) > 0.05);
  CHECK(worstDiff(a, b) <= 1e-5);
}

TEST_CASE("MC.1 module: what is off is not compiled") {
  Rig r("multiband_compressor", impulse);
  const MultibandInfo i = r.info();
  std::map<std::string, int> all = atomsOf(r.store.current());
  CHECK(all["level_gain"] == 3);
  CHECK(all["crossover"] == 1);
  r.set(i.band[0].active, 0.0);
  std::map<std::string, int> two = atomsOf(r.store.current());
  CHECK(two["level_gain"] == 2);
  CHECK(two["mul"] <= all["mul"]);
  r.set(i.band[1].active, 0.0);
  r.set(i.band[2].active, 0.0);
  std::map<std::string, int> none = atomsOf(r.store.current());
  CHECK(none["level_gain"] == 0);
  // All off: the Multiband Split's atoms, and per band what Output adds.
  std::map<std::string, int> split = atomsOf(Rig("multiband_split", impulse).store.current());
  for (const char* atom : {"crossover", "gain", "pack", "channel"}) {
    CAPTURE(atom);
    CHECK(none[atom] == split[atom]);
  }
  Rig small("multiband_compressor", impulse);
  run(small.store, ops::setMultibandBands(*small.store.current(), small.store.ids(), small.mb, 2));
  CHECK(atomsOf(small.store.current())["level_gain"] == 2);
}

TEST_CASE("MC.1 presets: every row fits the module; OTT and Flatline hold Ableton's numbers") {
  std::set<std::string_view> names;
  for (const MultibandPreset& p : multibandCompressorPresets()) {
    CAPTURE(std::string(p.name));
    CHECK(names.insert(p.name).second);
    Rig r("multiband_compressor", impulse);
    apply(r.store, r.mb, p);
    CHECK(r.info().bands == p.bands);
  }
  CHECK(names == std::set<std::string_view>{"OTT", "Flatline", "Gentle Glue", "De-Esser", "Multiband Gate"});

  struct Want {
    double input, above, aboveRatio, below, belowRatio, attackMs, releaseMs, gain;
  };
  auto check = [](std::string_view name, std::vector<double> splits, const std::vector<Want>& bands) {
    Rig r("multiband_compressor", impulse);
    apply(r.store, r.mb, preset(name));
    const MultibandInfo i = r.info();
    CAPTURE(std::string(name));
    REQUIRE(i.bands == bands.size());
    auto is = [&](DeviceId v, double want) { CHECK(units(r.store, v) == doctest::Approx(want).epsilon(1e-4)); };
    for (size_t c = 0; c < splits.size(); ++c) is(i.crossover[c], splits[c]);
    is(i.amount, 1.0);
    is(i.time, 1.0);
    is(i.knee, 6.0);
    is(i.detector, 1.0);  // RMS
    is(i.output, 0.0);
    for (size_t b = 0; b < bands.size(); ++b) {
      CAPTURE(b);
      const MultibandBand& x = i.band[b];
      const Want& w = bands[b];
      is(x.active, 1.0);
      is(x.input, w.input);
      is(x.above, w.above);
      is(x.aboveRatio, w.aboveRatio);
      is(x.below, w.below);
      is(x.belowRatio, w.belowRatio);
      is(x.attack, w.attackMs / 1000.0);
      is(x.release, w.releaseMs / 1000.0);
      is(x.gain, w.gain);
    }
  };
  check("OTT", {88.2818, 2500.0},
        {{5.2, -33.75, -0.985, -40.75, 0.76, 47.85, 282.36, 10.3},
         {5.2, -30.25, -0.985, -41.75, 0.76, 22.36, 282.36, 5.7},
         {5.2, -35.5, -1.0, -40.75, 0.76, 13.465, 131.95, 10.3}});
  check("Flatline", {66.202},
        {{0.0, -23.75, -0.825, -33.0, 1.0, 238.44, 1188.2, 8.0}, {0.0, -24.25, -0.845, -29.25, 1.0, 13.465, 430.88, 10.0}});
}

TEST_CASE("MC.1 bands: any band can go, its neighbour takes its range; the others and the module's own controls stay") {
  for (const char* key : {"multiband_compressor", "multiband_split"}) {
    CAPTURE(key);
    for (uint32_t gone = 0; gone < 3; ++gone) {
      CAPTURE(gone);
      Rig r(key, impulse);
      const MultibandInfo was = r.info();
      for (uint32_t b = 0; b < 3; ++b) r.set(was.band[b].gain, 1.0 + b);
      if (was.dynamics) {
        for (uint32_t b = 0; b < 3; ++b) r.set(was.band[b].above, -10.0 - b);
        r.set(was.amount, 0.25);
      }
      run(r.store, ops::removeMultibandBand(*r.store.current(), r.store.ids(), r.mb, gone));
      const MultibandInfo now = r.info();
      REQUIRE(now.bands == 2);
      CHECK(now.dynamics == was.dynamics);
      CHECK(now.slope == was.slope);
      CHECK(now.crossover[0] == was.crossover[gone == 0 ? 1 : 2 - gone]);
      uint32_t at = 0;
      for (uint32_t b = 0; b < 3; ++b) {
        if (b == gone) {
          CHECK(findDevice(*r.store.current(), was.band[b].group).device == nullptr);
          continue;
        }
        CHECK(now.band[at].group == was.band[b].group);
        CHECK(units(r.store, now.band[at].gain) == doctest::Approx(1.0 + b));
        if (was.dynamics) CHECK(units(r.store, now.band[at].above) == doctest::Approx(-10.0 - b));
        CHECK(findDevice(*r.store.current(), now.band[at].group).device->name == (at == 0 ? "Low" : "High"));
        ++at;
      }
      if (was.dynamics) {
        CHECK(now.amount == was.amount);
        CHECK(units(r.store, now.amount) == doctest::Approx(0.25));
      }
      const Device* g = findDevice(*r.store.current(), r.mb).device;
      CHECK(bindingsProblem(findTrackPtr(*r.store.current(), r.track)->devices, r.mb, *g->panel) == "");
      uint32_t mixes = 0;
      for (const Device* d : groupMembersDeep(findTrackPtr(*r.store.current(), r.track)->devices, r.mb)) mixes += isGroupMixBlock(*d) ? 1u : 0u;
      CHECK(mixes == (was.dynamics ? 1u : 0u));
      CHECK(peakOf(render(r.store.current(), static_cast<uint32_t>(2 * kBeat))[0], 0, static_cast<size_t>(2 * kBeat)) > 0.1);
      CHECK_FALSE(ops::removeMultibandBand(*r.store.current(), r.store.ids(), r.mb, 0).ok());  // two are left
      REQUIRE(r.store.undo());
      CHECK(r.info().bands == 3);
      CHECK(units(r.store, r.info().band[gone].gain) == doctest::Approx(1.0 + gone));
    }
  }
}

TEST_CASE("MC.1 bands: up to five and back, a new band at rest, the sum still flat") {
  Rig r("multiband_compressor", impulse);
  const MultibandInfo three = r.info();
  r.set(three.band[1].aboveRatio, -0.5);
  r.set(three.time, 2.0);
  run(r.store, ops::setMultibandBands(*r.store.current(), r.store.ids(), r.mb, 5));
  const MultibandInfo five = r.info();
  REQUIRE(five.bands == 5);
  CHECK(five.time == three.time);
  uint32_t kept = 0;
  for (uint32_t b = 0; b < 5; ++b) {
    REQUIRE(five.band[b].dynamics.valid());
    if (five.band[b].group == three.band[1].group) {
      ++kept;
      CHECK(units(r.store, five.band[b].aboveRatio) == doctest::Approx(-0.5));
      r.set(five.band[b].aboveRatio, 0.0);
    } else {
      CHECK(units(r.store, five.band[b].aboveRatio) == doctest::Approx(0.0));
    }
  }
  CHECK(kept == 1);
  Rig split("multiband_split", impulse);
  run(split.store, ops::setMultibandBands(*split.store.current(), split.store.ids(), split.mb, 5));
  const auto frames = static_cast<uint32_t>(2 * kBeat);
  CHECK(worstDiff(render(r.store.current(), frames), render(split.store.current(), frames)) <= 1e-6);
  run(r.store, ops::setMultibandBands(*r.store.current(), r.store.ids(), r.mb, 3));
  CHECK(r.info().bands == 3);
  CHECK(r.info().time == three.time);
}

TEST_CASE("MC.1 sleep: with quiet parts lifted every unit still rests between two notes") {
  NoteRig r("multiband_compressor", {{0, kPpq / 4}, {8 * kPpq, kPpq / 4}});
  apply(r.store, r.mod, preset("OTT"));
  (void)checkSleeps(r.store.current(), 8.0, 3.6);
}
