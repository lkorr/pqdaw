// BP.1 (docs/plans/TD.md "BP.1"; lower.h "Free devices"): a bypassed (switched-off) module in a CIRCUIT passes its main
// input to its main output when the two have the same signal shape; every other output, and a module whose main input
// is not that shape (an oscillator's phase), gives the inactive default. Through the real lowering and the link
// (dynamics_fixture.h render: every block under RtScope), an audio track playing a 1 kHz sine staircase or an impulse.
//   compressor  inside a group (a circuit): bypassed = the source bit for bit, with a 10 ms lookahead too (no latency
//               reported); nested one level deeper, the module and the group around it bypassed alike
//   oscillator  a Wavetable module inside a group fed the source: bypassed, the group's Out is silent
//   multiband   inside a group: bypassed, Out = the source bit for bit; its band jack's cable is Inactive
//   note device an Arpeggiator switched off = the same render as without it
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "dynamics_fixture.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_eq.h"
#include "pq/document/lower.h"
#include "pq/document/note_devices.h"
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

double maxDiff(const golden::Channels& a, const golden::Channels& b) {
  REQUIRE(a.size() == b.size());
  double d = 0.0;
  for (size_t c = 0; c < a.size(); ++c) {
    REQUIRE(a[c].size() == b[c].size());
    for (size_t i = 0; i < a[c].size(); ++i) d = std::max(d, std::fabs(static_cast<double>(a[c][i]) - b[c][i]));
  }
  return d;
}
double peak(const golden::Channels& a) { return std::max(peakOf(a[0], 0, a[0].size()), peakOf(a[1], 0, a[1].size())); }

void setActive(DocumentStore& s, DeviceId d, bool on) {
  const DeviceId one[] = {d};
  run(s, ops::setDevicesActive(*s.current(), one, on));
}
DeviceId groupOf(DocumentStore& s, std::vector<DeviceId> sel) {
  const ops::Edit e = run(s, ops::groupInCircuit(s.current(), s.ids(), library(), sel));
  REQUIRE(e.devices.size() == 1);
  return e.devices.front();
}

// An audio track: a 1 kHz sine staircase (−30 → −6 dB) on its path, then module `key` on the path.
struct Rig {
  DocumentStore store;
  TrackId track;
  DeviceId mod;
  explicit Rig(std::string_view key) {
    store.setDeviceLibrary(&library());
    track = run(store, ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0);
    const std::vector<Step> steps = {{0.5, std::pow(10.0, -6.0 / 20.0)}};
    const DeviceId src =
        run(store, ops::pasteBlocks(*store.current(), store.ids(), track, sourceBlocks(store.ids(), std::pow(10.0, -30.0 / 20.0), steps, true)))
            .devices.at(0);
    run(store, ops::insertOnPath(*store.current(), store.ids(), src, 0));
    mod = test_blocks::addModule(store, track, key);
  }
  void set(std::string_view name, double value) {
    const DeviceId v = test_blocks::member(*store.current(), mod, name);
    REQUIRE_MESSAGE(v.valid(), std::string(name));
    const dsp::Curve& c = *findDevice(*store.current(), v).device->curve(kValueParam);
    REQUIRE(store.dispatch(SetDeviceParam{v, std::string(kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, value), 0.0)}).ok());
  }
  // The source alone: the module switched off on the path (a chain skips it).
  golden::Channels source(uint32_t frames) {
    setActive(store, mod, false);
    const golden::Channels out = render(store.current(), frames);
    setActive(store, mod, true);
    return out;
  }
};

constexpr uint32_t kFrames = static_cast<uint32_t>(kBeat);  // half a second: both stairs

}  // namespace

TEST_CASE("BP.1 bypass: a Compressor in a circuit passes its input bit for bit (lookahead too: no latency); nested") {
  Rig r("compressor");
  r.set("Threshold", -40.0);
  r.set("Ratio", 8.0);
  const golden::Channels src = r.source(kFrames);
  REQUIRE(peak(src) > 0.4);
  const golden::Channels on = render(r.store.current(), kFrames);
  CHECK(maxDiff(on, src) > 0.05);  // it compresses
  const DeviceId g = groupOf(r.store, {r.mod});
  setActive(r.store, r.mod, false);
  CHECK(maxDiff(render(r.store.current(), kFrames), src) == 0.0);
  // A 10 ms lookahead: on, the link reports it; bypassed, nothing (and the same bits).
  setActive(r.store, r.mod, true);
  r.set("Lookahead", 0.010);
  uint32_t latency = 0;
  (void)render(r.store.current(), kFrames, false, &latency);
  CHECK(latency > 0);
  setActive(r.store, r.mod, false);
  CHECK(maxDiff(render(r.store.current(), kFrames, false, &latency), src) == 0.0);
  CHECK(latency == 0);
  CHECK(maxDiff(render(r.store.current(), kFrames, true), src) == 0.0);  // JIT alike
  // Nested: the group in a group; the Compressor bypassed in there, then the group around it.
  (void)groupOf(r.store, {g});
  CHECK(maxDiff(render(r.store.current(), kFrames), src) == 0.0);
  setActive(r.store, r.mod, true);
  CHECK(maxDiff(render(r.store.current(), kFrames), src) > 0.05);
  setActive(r.store, g, false);
  CHECK(maxDiff(render(r.store.current(), kFrames), src) == 0.0);
}

TEST_CASE("BP.1 bypass: an oscillator (its main input a phase) in a circuit gives its default: silence") {
  Rig r("wavetable");
  const golden::Channels src = r.source(kFrames);
  (void)groupOf(r.store, {r.mod});
  CHECK(peak(render(r.store.current(), kFrames)) > 0.01);  // on: it plays the source as its phase
  setActive(r.store, r.mod, false);
  CHECK(peak(render(r.store.current(), kFrames)) == 0.0);
  CHECK(peak(src) > 0.4);
}

TEST_CASE("BP.1 bypass: a Multiband Split in a circuit passes Out; its band jacks are Inactive") {
  Rig r("multiband_split");
  const golden::Channels src = r.source(kFrames);
  const DeviceId util = test_blocks::addModule(r.store, r.track, "utility", ops::kOffPath);
  const std::optional<MultibandInfo> info = multibandInfo(*r.store.current(), r.mod);
  REQUIRE(info.has_value());
  const ops::Edit cable =
      run(r.store, ops::connectWire(*r.store.current(), r.store.ids(), info->band[0].group, std::string(kMainPort), util, std::string(kMainPort)));
  REQUIRE(cable.wires.size() == 1);
  auto status = [&] {
    for (const WireState& s : wireStates(*r.store.current(), library()))
      if (s.id == cable.wires.front()) return s.status;
    return WireStatus::Invalid;
  };
  (void)groupOf(r.store, {r.mod});
  CHECK(status() == WireStatus::Lowered);
  setActive(r.store, r.mod, false);
  CHECK(maxDiff(render(r.store.current(), kFrames), src) == 0.0);
  CHECK(status() == WireStatus::Inactive);
}

TEST_CASE("BP.1 bypass: a note device switched off passes the notes (the render without it)") {
  NoteRig r("utility", {{0, kPpq / 2}, {kPpq, kPpq / 2}});
  const uint32_t frames = static_cast<uint32_t>(kBeat * 2);
  const golden::Channels without = render(r.store.current(), frames);
  REQUIRE(peak(without) > 0.01);
  const DeviceId arp =
      run(r.store, ops::addDevice(*r.store.current(), r.store.ids(), r.track, noteDevicePatch("arpeggiator"), DeviceKind::AudioEffect)).devices.at(0);
  CHECK(maxDiff(render(r.store.current(), frames), without) > 0.0);  // on, the arp changes what plays
  setActive(r.store, arp, false);
  CHECK(maxDiff(render(r.store.current(), frames), without) == 0.0);
}
