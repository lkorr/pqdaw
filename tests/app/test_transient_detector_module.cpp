// TD.1: the Transient Detector module (pq/document/modules.h "the Transient Detector") through the real lowering and the
// link, every block under RtScope (dynamics_fixture.h render). An audio track plays a DC burst on its LEFT channel from
// beat 1 to beat 1.25 (right silent) into a Math module on its path, equation A + B; the source is also cabled into the
// detector (off the path), the detector's Bang into the gate of an Envelope (Mode Trigger, off the path), the
// Envelope's output into the Math's B. So the right channel is the envelope alone and left − right the aligned audio.
//   lookahead  Lookahead 2 ms (set; BR17.G's default is 0): 96 frames reported, the audio delayed by them at the Math (aligned
//              cables), and the envelope starts at or before the burst's first sample (never more than the Lookahead
//              before it); Lookahead 0: no latency, the envelope starts after the burst by the detection delay only;
//              10 ms: 480 frames. Interpreter == JIT
//   outputs    Out is the Bang (a Bool), Amount on the panel (modsource + jack) is declared 0 … 1
//   one shot   the envelope (Trigger; decay 50 ms, release 100 ms) plays attack → decay → release from the one-sample
//              bang: back under −80 dB before the render's end
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <vector>

#include "../golden/golden_audio.h"
#include "../support/blocks.h"
#include "dynamics_fixture.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_math.h"
#include "pq/document/math_expr.h"
#include "pq/document/panel.h"
#include "pq/document/store.h"
#include "pq/document/wire_depth.h"
#include "pq/dsp/transient.h"

using namespace pq;
using namespace pq::doc;
using namespace dynamics_fixture;

namespace {

ops::Edit run(DocumentStore& s, const ops::EditResult& e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(s.dispatch(e->command).ok());
  return *e;
}

void setValue(DocumentStore& s, DeviceId mod, std::string_view name, double value) {
  const DeviceId v = test_blocks::member(*s.current(), mod, name);
  REQUIRE_MESSAGE(v.valid(), std::string(name));
  const dsp::Curve& c = *findDevice(*s.current(), v).device->curve(kValueParam);
  REQUIRE(s.dispatch(SetDeviceParam{v, std::string(kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, value), 0.0)}).ok());
  CHECK(valueBlockUnits(*findDevice(*s.current(), v).device) == doctest::Approx(value).epsilon(1e-6));
}

// The Envelope module's engine (its meta device).
DeviceId engineOf(const Project& p, DeviceId group) {
  for (const Device* d : groupMembersDeep(findDevice(p, group).track->devices, group))
    if (isMetaDevice(*d) && metaDeviceType(*d) == "envelope") return d->id;
  FAIL("no envelope engine");
  return {};
}

struct Rig {
  DocumentStore store;
  TrackId track;
  DeviceId src, td, env, engine, math;
  Rig() {
    store.setDeviceLibrary(&library());
    track = run(store, ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "Drums")).tracks.at(0);
    SourceKit k(store.ids());
    const SourceKit::Ref beat = k.op("transport.beat", {});
    const SourceKit::Ref burst = k.mul(k.sub(k.from(beat, 1.0), k.from(beat, 1.25)), k.V(0.8));
    src = run(store, ops::pasteBlocks(*store.current(), store.ids(), track, k.finish(burst, k.V(0.0)))).devices.at(0);
    run(store, ops::insertOnPath(*store.current(), store.ids(), src, 0));
    math = test_blocks::addModule(store, track, "math");
    run(store, ops::setMathEquation(*store.current(), store.ids(), math, "A + B"));
    td = test_blocks::addModule(store, track, "transient_detector", ops::kOffPath);
    env = test_blocks::addModule(store, track, "envelope", ops::kOffPath);
    engine = engineOf(*store.current(), env);
    run(store, ops::setMetaSetting(*store.current(), engine, "", "envelope", "mode", 1.0));  // Trigger
    run(store, ops::setMetaParamValue(*store.current(), engine, "", "envelope", "decay", 0.05));
    run(store, ops::setMetaParamValue(*store.current(), engine, "", "envelope", "release", 0.1));
    run(store, ops::connectWire(*store.current(), store.ids(), src, std::string(kMainPort), td, std::string(kMainPort)));
    run(store, ops::connectWire(*store.current(), store.ids(), td, std::string(kMainPort), engine, "gate"));
    const std::optional<MathInfo> mi = mathInfo(*store.current(), math);
    REQUIRE(mi.has_value());
    run(store, ops::connectWire(*store.current(), store.ids(), env, std::string(kMainPort), mi->roles.sides[1].in, std::string(kMainPort)));
  }
};

struct Played {
  size_t burst = 0, envStart = 0;  // the first sample of left − right, of right
  uint32_t latency = 0;
  golden::Channels out;
};
Played play(const Rig& r, bool jit = false) {
  Played res;
  res.out = render(r.store.current(), static_cast<uint32_t>(2 * kBeat), jit, &res.latency);
  const std::vector<float>&L = res.out[0], &R = res.out[1];
  while (res.burst < L.size() && std::fabs(L[res.burst] - R[res.burst]) < 0.1f) ++res.burst;
  while (res.envStart < R.size() && R[res.envStart] <= 0.0f) ++res.envStart;
  return res;
}

}  // namespace

TEST_CASE("TD.1 module: Bang → Envelope (Trigger) → the track's aligned audio; the envelope starts at or before the hit") {
  Rig r;
  // Lookahead 2 ms (BR17.G: chosen; the default is 0): the audio is delayed by 96 frames at the Math; the envelope leads it.
  setValue(r.store, r.td, "Lookahead", 0.002);
  {
    const Played a = play(r);
    CHECK(a.latency == 96);
    REQUIRE(a.burst < a.out[0].size());
    REQUIRE(a.envStart < a.out[1].size());
    CHECK(std::fabs(static_cast<double>(a.burst) - (kBeat + 96.0)) <= 1.0);
    MESSAGE("Lookahead 2 ms: the envelope starts " << static_cast<long>(a.burst) - static_cast<long>(a.envStart) << " frames before the hit");
    CHECK(a.envStart <= a.burst);
    CHECK(a.envStart + 96 >= a.burst);
    // One shot: the peak (attack 5 ms), and back under −80 dB well before the render's end (decay 50 ms to 0.6, release
    // 100 ms) although the bang lasted one sample.
    CHECK(*std::max_element(a.out[1].begin(), a.out[1].end()) == doctest::Approx(1.0).epsilon(0.01));
    CHECK(a.out[1][a.out[1].size() - 10] < 1e-4f);
    // Before the hit nothing: no bang on silence.
    CHECK(*std::max_element(a.out[1].begin(), a.out[1].begin() + static_cast<long>(a.envStart)) == 0.0f);
    const Played j = play(r, true);
    CHECK(j.latency == 96);
    double diff = 0.0;
    for (size_t c = 0; c < 2; ++c)
      for (size_t i = 0; i < a.out[c].size(); ++i) diff = std::max(diff, std::fabs(static_cast<double>(a.out[c][i]) - j.out[c][i]));
    MESSAGE("max |interpreter - JIT| = " << diff);
    CHECK(diff <= 1e-5);
  }
  // Lookahead 0: no latency; the envelope starts after the hit by the detector's delay only.
  setValue(r.store, r.td, "Lookahead", 0.0);
  {
    const Played a = play(r);
    CHECK(a.latency == 0);
    CHECK(std::fabs(static_cast<double>(a.burst) - kBeat) <= 1.0);
    MESSAGE("Lookahead 0: the envelope starts " << static_cast<long>(a.envStart) - static_cast<long>(a.burst) << " frames after the hit");
    CHECK(a.envStart >= a.burst);
    CHECK(a.envStart <= a.burst + 96);
  }
  // Every Lookahead reports round(la · sr).
  for (const double la : {0.001, 0.005, 0.010}) {
    setValue(r.store, r.td, "Lookahead", la);
    uint32_t latency = 0;
    (void)render(r.store.current(), 64, false, &latency);
    CHECK(latency == static_cast<uint32_t>(std::lround(la * kRate)));
  }
}

TEST_CASE("TD.1 module: Out is the Bang (a Bool); the Amount element and jack carry the atom's output, declared 0 … 1") {
  DocumentStore store;
  store.setDeviceLibrary(&library());
  const TrackId t = run(store, ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0);
  const DeviceId td = test_blocks::addModule(store, t, "transient_detector", ops::kOffPath);
  const Project& p = *store.current();
  const Device& g = *findDevice(p, td).device;
  REQUIRE(g.hasPanel());
  DeviceId atom;
  for (const Device* d : groupMembers(findTrackPtr(p, t)->devices, td))
    if (d->patch == std::string(kAtomDevicePrefix) + "transient") atom = d->id;
  REQUIRE(atom.valid());
  int modsources = 0, jacks = 0, inputs = 0;
  for (const PanelElement& e : g.panel->elements) {
    if (e.kind == "modsource") {
      ++modsources;
      CHECK(e.binding(0)->device == atom);
      CHECK(e.binding(0)->name == "out");
    }
    if (e.kind == "jack" && e.binding(0)->kind == BindingKind::Input) {  // BR21.G: the sidechain's, on its fold header
      ++inputs;
      continue;
    }
    if (e.kind == "jack") {
      ++jacks;
      CHECK(((e.binding(0)->device == atom && e.binding(0)->name == "out") || (e.binding(0)->device == td && e.binding(0)->name == "y")));
    }
  }
  CHECK(modsources == 1);
  CHECK(jacks == 2);
  CHECK(inputs == 1);
  // Out = the atom's bang.
  bool outIsBang = false;
  for (const Wire& w : wiresOf(p))
    if (w.to == td && w.param == kGroupOutPort) outIsBang = w.from == atom && w.port == "bang";
  CHECK(outIsBang);
  // A cable from Amount into a knob: unipolar Depth (0 … 1).
  Wire w;
  w.from = atom;
  w.port = "out";
  w.to = test_blocks::member(p, td, "Threshold");
  CHECK(declaredRange(p, w) == SourceRange{0.0, 1.0});
  // The defaults (pq/dsp/transient.h).
  CHECK(valueBlockUnits(*findDevice(p, test_blocks::member(p, td, "Threshold")).device) == doctest::Approx(dsp::kTransientThreshold));
  CHECK(valueBlockUnits(*findDevice(p, test_blocks::member(p, td, "Retrigger")).device) == doctest::Approx(0.03));
  CHECK(valueBlockUnits(*findDevice(p, test_blocks::member(p, td, "Focus")).device) == doctest::Approx(1000.0));
  CHECK(valueBlockUnits(*findDevice(p, test_blocks::member(p, td, "Lookahead")).device) == doctest::Approx(0.0));  // (BR17.G: no latency by default)
}
