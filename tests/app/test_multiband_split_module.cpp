// MB.1: the Multiband Split module (pq/document/modules.h "the Multiband Split") through the real lowering and the link,
// every block under RtScope (dynamics_fixture.h render). An audio track plays a one-sample impulse at beat 1 (left 1,
// right 0.5) into the module on its path; the track's output is the module's Out (the sum of its bands), and a band's
// jack is cabled into a Utility off the path where a test needs one band.
//   sum       defaults (3 bands, 24 dB/oct), after setMultibandBands to 2 / 4 / 5 and Slope 12 / 6: Out's response
//             flat to ±0.01 dB over 20 Hz … 20 kHz; interpreter == JIT
//   bands     a band's jack alone: −6 dB at its crossovers, its pass band near 0 dB, far stop bands
//   controls  Solo (one, two), Mute, Gain: Out follows (1 − Mute) · (1 − any Solo · (1 − Solo)) · Gain per band
//   count     setMultibandBands 3 → 4 → 5 → 3: adding splits (every band keeps its group, cables, Gain / Mute, every
//             crossover its value), removing drops the top band and crossover; names follow positions; one undo step;
//             the panel's jacks follow the count; refused outside 2 … 5 and on another group
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "dynamics_fixture.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_eq.h"
#include "pq/document/panel.h"
#include "pq/document/store.h"
#include "pq/dsp/crossover.h"

using namespace pq;
using namespace pq::doc;
using namespace dynamics_fixture;

namespace {

ops::Edit run(DocumentStore& s, const ops::EditResult& e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(s.dispatch(e->command).ok());
  return *e;
}

void setUnits(DocumentStore& s, DeviceId v, double value) {
  REQUIRE(v.valid());
  const dsp::Curve& c = *findDevice(*s.current(), v).device->curve(kValueParam);
  REQUIRE(s.dispatch(SetDeviceParam{v, std::string(kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, value), 0.0)}).ok());
  CHECK(valueBlockUnits(*findDevice(*s.current(), v).device) == doctest::Approx(value).epsilon(1e-6));
}

struct Rig {
  DocumentStore store;
  TrackId track;
  DeviceId src, mb;
  Rig() {
    store.setDeviceLibrary(&library());
    track = run(store, ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "Impulse")).tracks.at(0);
    SourceKit k(store.ids());
    const SourceKit::Ref beat = k.op("transport.beat", {});
    const SourceKit::Ref imp = k.sub(k.from(beat, 1.0), k.from(beat, 1.0 + 1.0 / kBeat));  // one frame at beat 1
    src = run(store, ops::pasteBlocks(*store.current(), store.ids(), track, k.finish(imp, k.mul(imp, k.V(0.5))))).devices.at(0);
    run(store, ops::insertOnPath(*store.current(), store.ids(), src, 0));
    mb = test_blocks::addModule(store, track, "multiband_split");
  }
  MultibandInfo info() const {
    const std::optional<MultibandInfo> i = multibandInfo(*store.current(), mb);
    REQUIRE(i.has_value());
    return *i;
  }
  MultibandBand band(uint32_t b) const {
    return info().band[b];
  }
};

// The impulse response of the output's left channel from the impulse (beat 1) on; checks the right channel is half.
std::vector<double> response(const Rig& r, bool jit = false) {
  uint32_t latency = 0;
  const golden::Channels out = render(r.store.current(), static_cast<uint32_t>(2 * kBeat), jit, &latency);
  REQUIRE(latency == 0);
  const auto at = static_cast<size_t>(kBeat);
  for (size_t i = 0; i < at; ++i) REQUIRE(out[0][i] == 0.0f);
  std::vector<double> h(out[0].begin() + static_cast<std::ptrdiff_t>(at), out[0].end());
  for (size_t i = at; i < out[0].size(); ++i) CHECK(std::fabs(out[1][i] - 0.5f * out[0][i]) <= 1e-6f);
  return h;
}

double dbAt(const std::vector<double>& h, double hz) {
  const double w = 2.0 * std::numbers::pi * hz / kRate;
  std::complex<double> s{};
  for (size_t n = 0; n < h.size(); ++n) s += h[n] * std::polar(1.0, -w * static_cast<double>(n));
  return 20.0 * std::log10(std::max(std::abs(s), 1e-30));
}

double worstFlat(const std::vector<double>& h) {
  double worst = 0.0;
  for (int i = 0; i < 31; ++i) worst = std::max(worst, std::fabs(dbAt(h, 20.0 * std::pow(1000.0, i / 30.0))));
  return worst;
}

}  // namespace

TEST_CASE("MB.1 module: Out (the sum of the bands) is flat ±0.01 dB at every count and slope; interpreter == JIT") {
  Rig r;
  CHECK(r.info().bands == 3);
  const std::vector<double> h = response(r);
  CHECK(worstFlat(h) < 0.01);
  const std::vector<double> j = response(r, true);
  REQUIRE(j.size() == h.size());
  double diff = 0.0;
  for (size_t i = 0; i < h.size(); ++i) diff = std::max(diff, std::fabs(h[i] - j[i]));
  CHECK(diff <= 1e-6);
  for (const uint32_t n : {2u, 4u, 5u}) {
    run(r.store, ops::setMultibandBands(*r.store.current(), r.store.ids(), r.mb, n));
    CHECK(r.info().bands == n);
    CHECK_MESSAGE(worstFlat(response(r)) < 0.01, n << " bands");
  }
  for (const double slope : {12.0, 6.0}) {
    setUnits(r.store, r.info().slope, slope);
    CHECK_MESSAGE(worstFlat(response(r)) < 0.01, slope << " dB/oct");
  }
}

TEST_CASE("MB.1 module: Solo, Mute and Gain shape Out per band; a band's jack alone has its crossover points") {
  Rig r;  // 3 bands: Low < 200 Hz < Mid < 2 kHz < High
  const MultibandBand low = r.band(0), mid = r.band(1), high = r.band(2);
  REQUIRE((low.valid() && mid.valid() && high.valid()));
  CHECK(findDevice(*r.store.current(), mid.group).device->name == "Mid");
  // Solo Mid: Out is the Mid band — −6 dB at both crossovers, ~0 dB between, the far bands deep down.
  setUnits(r.store, mid.solo, 1.0);
  {
    const std::vector<double> h = response(r);
    CHECK(std::fabs(dbAt(h, 200.0) + 6.02) < 0.15);
    CHECK(std::fabs(dbAt(h, 2000.0) + 6.02) < 0.15);
    CHECK(std::fabs(dbAt(h, 632.0)) < 0.3);
    CHECK(dbAt(h, 30.0) < -40.0);
    CHECK(dbAt(h, 12000.0) < -40.0);
  }
  // Solo Low too: Low + Mid; High stays out.
  setUnits(r.store, low.solo, 1.0);
  {
    const std::vector<double> h = response(r);
    CHECK(std::fabs(dbAt(h, 30.0)) < 0.05);
    CHECK(std::fabs(dbAt(h, 632.0)) < 0.3);
    CHECK(dbAt(h, 12000.0) < -40.0);
  }
  // No solo, Mid muted: the Mid notch; the others pass.
  setUnits(r.store, low.solo, 0.0);
  setUnits(r.store, mid.solo, 0.0);
  setUnits(r.store, mid.mute, 1.0);
  {
    const std::vector<double> h = response(r);
    CHECK(dbAt(h, 632.0) < -12.0);
    CHECK(std::fabs(dbAt(h, 30.0)) < 0.05);
    CHECK(std::fabs(dbAt(h, 12000.0)) < 0.05);
  }
  // Unmuted, High +6 dB: the top 6 dB up, the bottom unchanged.
  setUnits(r.store, mid.mute, 0.0);
  setUnits(r.store, high.gain, 6.0);
  {
    const std::vector<double> h = response(r);
    CHECK(std::fabs(dbAt(h, 15000.0) - 6.0) < 0.1);
    CHECK(std::fabs(dbAt(h, 30.0)) < 0.05);
  }
}

TEST_CASE("MB.1 module: setMultibandBands 3 → 4 → 5 → 3 keeps every band's group, cables and values but the removed ones; crossovers kept; one undo step") {
  Rig r;
  const DeviceId util = test_blocks::addModule(r.store, r.track, "utility", ops::kOffPath);
  const Project* doc = nullptr;
  auto now = [&] { return doc = r.store.current().get(); };
  auto units = [&](DeviceId v) { return valueBlockUnits(*findDevice(*now(), v).device); };
  auto cabled = [&](DeviceId from) {
    for (const Wire& w : wiresOf(*now()))
      if (w.from == from && w.to == util) return true;
    return false;
  };
  auto jacks = [&] {
    uint32_t n = 0;
    for (const PanelElement& e : findDevice(*now(), r.mb).device->panel->elements) n += e.kind == "jack" ? 1u : 0u;
    return n;
  };
  auto crossovers = [&] {
    std::vector<double> f;
    const MultibandInfo i = r.info();
    for (uint32_t c = 0; c + 1 < i.bands; ++c) f.push_back(units(i.crossover[c]));
    return f;
  };
  // Each band its own cable into the Utility and its own Gain; Mid muted.
  const double gains[3] = {3.0, -4.0, 5.0};
  std::vector<MultibandBand> bands;
  for (uint32_t b = 0; b < 3; ++b) {
    bands.push_back(r.band(b));
    run(r.store, ops::connectWire(*r.store.current(), r.store.ids(), bands[b].group, std::string(kMainPort), util, std::string(kMainPort)));
    setUnits(r.store, bands[b].gain, gains[b]);
  }
  setUnits(r.store, bands[1].mute, 1.0);
  const std::vector<double> f3 = crossovers();
  // Each band of the old count is still there (in order), with its cable and values; the old crossovers too.
  auto keptAll = [&](const std::vector<MultibandBand>& old, const std::vector<double>& oldF, uint32_t n) {
    const MultibandInfo i = r.info();
    CHECK(i.bands == n);
    CHECK(jacks() == n);
    std::vector<DeviceId> groups;
    for (uint32_t b = 0; b < n; ++b) {
      groups.push_back(i.band[b].group);
      CHECK(findDevice(*now(), i.band[b].group).device->name == multibandName(multibandNameIndex(n, b)));
    }
    size_t at = 0;
    for (size_t b = 0; b < old.size(); ++b) {
      const auto it = std::find(groups.begin() + static_cast<std::ptrdiff_t>(at), groups.end(), old[b].group);
      REQUIRE_MESSAGE(it != groups.end(), "band " << b << " lost or out of order");
      at = static_cast<size_t>(it - groups.begin()) + 1;
      CHECK(cabled(old[b].group));
      if (b < 3) CHECK(units(old[b].gain) == doctest::Approx(gains[b]).epsilon(1e-6));
    }
    CHECK(units(old[1].mute) == 1.0);
    const std::vector<double> f = crossovers();
    for (size_t c = 0; c + 1 < f.size(); ++c) CHECK(f[c] < f[c + 1]);
    for (const double x : oldF) CHECK(std::find_if(f.begin(), f.end(), [&](double y) { return std::fabs(x - y) < 1e-6 * x; }) != f.end());
    return i;
  };
  // 3 → 4 → 5: splits; nothing lost.
  run(r.store, ops::setMultibandBands(*r.store.current(), r.store.ids(), r.mb, 4));
  keptAll(bands, f3, 4);
  const std::vector<double> f4 = crossovers();
  run(r.store, ops::setMultibandBands(*r.store.current(), r.store.ids(), r.mb, 5));
  const MultibandInfo i5 = keptAll(bands, f4, 5);
  const std::vector<double> f5 = crossovers();
  // 5 → 3 (two removals): the top two bands go with their cables and the two highest crossovers; the rest stays.
  run(r.store, ops::setMultibandBands(*r.store.current(), r.store.ids(), r.mb, 3));
  const MultibandInfo i3 = r.info();
  CHECK(i3.bands == 3);
  CHECK(jacks() == 3);
  for (uint32_t b = 0; b < 3; ++b) CHECK(i3.band[b].group == i5.band[b].group);
  for (uint32_t b = 3; b < 5; ++b) CHECK(findDevice(*now(), i5.band[b].group).device == nullptr);
  const std::vector<double> f3b = crossovers();
  REQUIRE(f3b.size() == 2);
  CHECK(f3b[0] == doctest::Approx(f5[0]));
  CHECK(f3b[1] == doctest::Approx(f5[1]));
  for (const MultibandBand& b : bands)
    if (findDevice(*now(), b.group).device != nullptr) CHECK(cabled(b.group));
  // One undo step: the five bands, their cables and crossovers are back.
  REQUIRE(r.store.undo());
  keptAll(bands, f5, 5);
  CHECK(crossovers() == f5);
  // The same count: nothing; out of range or not a Multiband Split: refused.
  const ops::EditResult same = ops::setMultibandBands(*r.store.current(), r.store.ids(), r.mb, 5);
  REQUIRE(same.ok());
  CHECK(same->devices.empty());
  CHECK_FALSE(ops::setMultibandBands(*r.store.current(), r.store.ids(), r.mb, 1).ok());
  CHECK_FALSE(ops::setMultibandBands(*r.store.current(), r.store.ids(), r.mb, 6).ok());
  CHECK_FALSE(ops::setMultibandBands(*r.store.current(), r.store.ids(), util, 3).ok());
  (void)doc;
}
