// EF.1: the Envelope Follower module (pq/document/modules.h "the Envelope Follower") through the real lowering and the
// link, every block under RtScope (dynamics_fixture.h render). Env is read through a Raw cable from the module's "Env"
// block into a probe group after it on the path (Out = Env on both channels), or does its job: a Depth cable into a
// Utility's Gain.
//   times      a DC step 0 → 0.8 → 0: Env reaches 63 % one attack (10 ms) after the step up and falls to 37 % one release
//              (100 ms) after the step down; with +24 dB of Gain it stops at exactly 1 (0 … 1 always)
//   detector   a 0.5 sine: Peak reads 0.5, RMS 0.5 / √2; Scale dB reads 1 + dB / 60
//   source     Env is declared 0 … 1 (a new cable from it into a knob is a unipolar Depth cable)
//   sidechain  a burst on a Kick track cabled (the cablesource pick) into the follower on a Pad track, Env → the Gain of a
//              Utility after it at depth −1: the pad ducks. Lookahead 10 ms: 480 frames reported and the pad is already
//              silent at the first sample of the burst in the rendered output; Lookahead 0: no latency and the duck
//              starts with the burst. Interpreter == JIT
//   CPU        nothing reads Env: no follower compiled; the switches lower as literals (only the chosen paths)
//   sleep      a track that falls silent sleeps with the follower ducking it (through a stateless VCA) and wakes
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "../golden/golden_audio.h"
#include "../support/blocks.h"
#include "dynamics_fixture.h"
#include "playback_fixture.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_dynamics.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_math.h"
#include "pq/document/panel.h"
#include "pq/document/store.h"
#include "pq/document/wire_depth.h"

using namespace pq;
using namespace pq::doc;
using namespace dynamics_fixture;

namespace {

ops::Edit run(DocumentStore& s, const ops::EditResult& e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(s.dispatch(e->command).ok());
  return *e;
}

// Value block `name` of module `mod` set to `value` in its curve's units.
void setValue(DocumentStore& s, DeviceId mod, std::string_view name, double value) {
  const DeviceId v = test_blocks::member(*s.current(), mod, name);
  REQUIRE_MESSAGE(v.valid(), std::string(name));
  const dsp::Curve& c = *findDevice(*s.current(), v).device->curve(kValueParam);
  REQUIRE(s.dispatch(SetDeviceParam{v, std::string(kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, value), 0.0)}).ok());
  CHECK(valueBlockUnits(*findDevice(*s.current(), v).device) == doctest::Approx(value).epsilon(1e-6));
}

// A group whose Out is 0 + (what is cabled into its `add` block, input b) on both channels.
BlockSet probeBlocks(IdSource& ids) {
  SourceKit k(ids);
  const SourceKit::Ref x = k.op("add", {{"a", k.V(0.0)}});
  return k.finish(x, x);
}

// The atom block `atom` of the pasted group `group` (a paste gives its blocks new ids).
DeviceId atomIn(const Project& p, TrackId track, DeviceId group, std::string_view atom) {
  for (const Device* d : groupMembers(findTrackPtr(p, track)->devices, group))
    if (d->patch == std::string(kAtomDevicePrefix) + std::string(atom)) return d->id;
  FAIL("no atom block " << std::string(atom));
  return {};
}

// An audio track: the source group (a level schedule times DC or a 1 kHz sine), the Envelope Follower (wired onto the path: added there it
// stands beside it), the probe.
struct Rig {
  DocumentStore store;
  TrackId track;
  DeviceId mod, env;
  Rig(double a0, const std::vector<Step>& steps, bool sine) {
    store.setDeviceLibrary(&library());
    track = run(store, ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0);
    const DeviceId src = run(store, ops::pasteBlocks(*store.current(), store.ids(), track, sourceBlocks(store.ids(), a0, steps, sine))).devices.at(0);
    run(store, ops::insertOnPath(*store.current(), store.ids(), src, 0));
    mod = test_blocks::appendAfter(store, track, "module:envelope_follower");
    env = test_blocks::member(*store.current(), mod, "Env");
    REQUIRE(env.valid());
    const DeviceId probe = run(store, ops::pasteBlocks(*store.current(), store.ids(), track, probeBlocks(store.ids()))).devices.at(0);
    run(store, ops::insertOnPath(*store.current(), store.ids(), probe, 2));
    run(store, ops::connectWire(*store.current(), store.ids(), env, "out", atomIn(*store.current(), track, probe, "add"), "b"));
  }
  void set(std::string_view name, double value) { setValue(store, mod, name, value); }
};

int countOf(const Snapshot& s, const char* atom) {
  const std::map<std::string, int> m = atomsOf(s);
  const auto it = m.find(atom);
  return it == m.end() ? 0 : it->second;
}

}  // namespace

TEST_CASE("EF.1 attack and release: Env reaches 63 % of a DC step after the attack, 37 % after the release; 0 … 1") {
  Rig r(0.0, {{1.0, 0.8}, {2.0, 0.0}}, false);
  r.set("Attack", 0.010);
  r.set("Release", 0.100);
  const golden::Channels out = render(r.store.current(), static_cast<uint32_t>(3 * kBeat));
  const std::vector<float>& e = out[0];
  size_t up = 0;
  while (up < e.size() && e[up] <= 0.0f) ++up;
  REQUIRE(up < e.size());
  CHECK(std::fabs(static_cast<double>(up) - kBeat) <= 1.0);
  size_t n63 = up;
  while (n63 < e.size() && e[n63] < 0.632 * 0.8) ++n63;
  MESSAGE("attack: 63 % after " << n63 - up << " frames");
  CHECK(std::fabs(static_cast<double>(n63 - up) - 480.0) <= 3.0);
  CHECK(e[up + static_cast<size_t>(kBeat) - 100] == doctest::Approx(0.8).epsilon(1e-3));  // settled on the level
  const size_t down = up + static_cast<size_t>(kBeat);
  size_t n37 = down;
  while (n37 < e.size() && e[n37] > 0.368 * 0.8) ++n37;
  MESSAGE("release: 37 % after " << n37 - down << " frames");
  CHECK(std::fabs(static_cast<double>(n37 - down) - 4800.0) <= 6.0);
  for (const float v : e) REQUIRE((v >= 0.0f && v <= 1.0f));
  CHECK(out[1] == out[0]);
  // +24 dB of Gain: the level is 12.7; Env stops at exactly 1.
  r.set("Gain", 24.0);
  const golden::Channels hot = render(r.store.current(), static_cast<uint32_t>(2 * kBeat));
  for (const float v : hot[0]) REQUIRE((v >= 0.0f && v <= 1.0f));
  CHECK(hot[0][static_cast<size_t>(2 * kBeat) - 100] == 1.0f);
}

TEST_CASE("EF.1 Attack and Release at 0 ms: Env is the level itself, frame by frame; interpreter == JIT") {
  Rig r(0.5, {}, true);
  r.set("Attack", 0.0);
  r.set("Release", 0.0);
  const uint32_t frames = 96 * kBlock;  // (render gives whole blocks)
  const std::vector<float> e = render(r.store.current(), frames)[0], j = render(r.store.current(), frames, true)[0];
  REQUIRE(e.size() == frames);
  // |0.5 sin| of a 1 kHz tone: every half wave (24 frames) from its peak to near 0, and the same again.
  float worst = 0.0f;
  for (size_t i = frames - 480; i + 24 < frames; i += 24) {
    const auto [lo, hi] = std::minmax_element(e.begin() + static_cast<std::ptrdiff_t>(i), e.begin() + static_cast<std::ptrdiff_t>(i + 24));
    CHECK(*hi == doctest::Approx(0.5).epsilon(0.005));
    CHECK(*lo < 0.04f);
  }
  for (size_t i = 0; i < e.size(); ++i) {
    REQUIRE((e[i] >= 0.0f && e[i] <= 1.0f));
    worst = std::max(worst, std::fabs(e[i] - j[i]));
  }
  CHECK(worst <= 1e-5f);
}

TEST_CASE("EF.1 detector: Peak reads a sine's peak, RMS its peak / sqrt 2; Scale dB maps -60 … 0 dB to 0 … 1") {
  Rig r(0.5, {}, true);
  r.set("Attack", 0.00001);
  r.set("Release", 3.0);
  const uint32_t frames = static_cast<uint32_t>(kBeat);
  const size_t at = frames - 100;
  const float peak = render(r.store.current(), frames)[0][at];
  CHECK(peak == doctest::Approx(0.5).epsilon(0.005));
  r.set("Detector", 1.0);
  const float rms = render(r.store.current(), frames)[0][at];
  MESSAGE("a 0.5 sine: Peak " << peak << ", RMS " << rms);
  CHECK(rms == doctest::Approx(0.5 * std::sqrt(0.5)).epsilon(0.005));
  r.set("Scale", 1.0);
  const float rmsDb = render(r.store.current(), frames)[0][at];
  CHECK(rmsDb == doctest::Approx(1.0 + db(0.5 * std::sqrt(0.5)) / kEnvelopeFollowerDbRange).epsilon(0.002));
  // The gain is ahead of the follower: +6.02 dB doubles the level.
  r.set("Scale", 0.0);
  r.set("Detector", 0.0);
  r.set("Gain", 20.0 * std::log10(1.5));
  CHECK(render(r.store.current(), frames)[0][at] == doctest::Approx(0.75).epsilon(0.005));
}

namespace {

// MX.5: what the panel's Env element is bound to (the drag-for-depth source): the module's output block.
DeviceId envSource(const Project& p, DeviceId mod) {
  const Device& g = *findDevice(p, mod).device;
  REQUIRE(g.hasPanel());
  for (const PanelElement& e : g.panel->elements)
    if (e.kind == "modsource") return e.binding(0)->device;
  FAIL("no Env element");
  return {};
}

// A Kick track (silence left, a burst of `level` from beat 1 to 1.5 right) cabled into the Sidechain of the follower on
// a Pad track (0.5 left, silence right), Env → the Gain of a Utility after the follower at depth −1.
struct Duck {
  DocumentStore store;
  TrackId kick, pad;
  DeviceId mod, util, math;
  WireId cable;
  // math (MX.5): instead of the Utility, a Math module with `equation` on the pad's path, the follower's OUTPUT cabled
  // into its B jack; B typed 1 (MX.6: a letter starts at 0), what B is while nothing is cabled.
  explicit Duck(bool withMath = false, std::string_view equation = "A * B") {
    store.setDeviceLibrary(&library());
    auto track = [&](const char* name, bool burst) {
      const TrackId t = run(store, ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, name)).tracks.at(0);
      SourceKit k(store.ids());
      const SourceKit::Ref beat = k.op("transport.beat", {});
      const SourceKit::Ref zero = k.V(0.0);
      const SourceKit::Ref x = burst ? k.mul(k.sub(k.from(beat, 1.0), k.from(beat, 1.5)), k.V(0.8)) : k.V(0.5);
      const DeviceId src = run(store, ops::pasteBlocks(*store.current(), store.ids(), t, burst ? k.finish(zero, x) : k.finish(x, zero))).devices.at(0);
      run(store, ops::insertOnPath(*store.current(), store.ids(), src, 0));
      return t;
    };
    kick = track("Kick", true);
    pad = track("Pad", false);
    mod = test_blocks::addModule(store, pad, "envelope_follower", ops::kOffPath);  // MX.5: its output is Env, no audio
    if (withMath) {
      math = test_blocks::addModule(store, pad, "math");
      run(store, ops::setMathEquation(*store.current(), store.ids(), math, equation));
      const DeviceId b = mathInfo(*store.current(), math)->roles.sides[1].value;
      const dsp::Curve& c = *findDevice(*store.current(), b).device->curve(kValueParam);
      REQUIRE(store.dispatch(SetDeviceParam{b, std::string(kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, 1.0), 0.5)}).ok());
      CHECK(valueBlockUnits(*findDevice(*store.current(), b).device) == doctest::Approx(1.0).epsilon(1e-6));
    } else {
      util = test_blocks::addModule(store, pad, "utility");
    }
    setValue(store, mod, "Attack", 0.001);
    setValue(store, mod, "Release", 0.030);
    // The pick: the Kick's Post FX into the Sidechain group's input, the Sidechain switch on.
    DeviceId on, scGroup;
    for (const Device* d : groupMembers(findTrackPtr(*store.current(), pad)->devices, mod)) {
      if (d->name == "Sidechain" && isValueDevice(*d)) on = d->id;
      if (d->name == "Sidechain" && isGroupDevice(*d)) scGroup = d->id;
    }
    REQUIRE(on.valid());
    REQUIRE(scGroup.valid());
    std::optional<Wire> post;
    for (const ops::CableSource& s : ops::cableSources(*store.current(), pad))
      if (s.track == kick && s.post) post = s.ends;
    REQUIRE(post.has_value());
    run(store, ops::setCableSource(*store.current(), store.ids(), &library(), scGroup, std::string(kMainPort), post, on, std::string(kValueParam)));
    CHECK(valueBlockUnits(*findDevice(*store.current(), on).device) == 1.0);
    if (withMath) {
      const std::optional<MathInfo> mi = mathInfo(*store.current(), math);
      REQUIRE(mi.has_value());
      cable = run(store, ops::connectWire(*store.current(), store.ids(), mod, std::string(kMainPort), mi->roles.sides[1].in, std::string(kMainPort))).wires.at(0);
      return;
    }
    // Env → the Utility's Gain: the user's cable from the Env element (its binding: the module's output, the `lead` of
    // Lookahead; ops::connect: a unipolar Depth cable), then its depth −1.
    Wire w;
    w.from = envSource(*store.current(), mod);
    w.port = "out";
    w.to = test_blocks::member(*store.current(), util, "Gain");
    w.param = std::string(kValueParam);
    cable = run(store, ops::connect(*store.current(), store.ids(), w)).wires.at(0);
    run(store, ops::setWireAmount(*store.current(), cable, -1.0));
  }
  const Wire& wire() const {
    for (const Wire& w : wiresOf(*store.current()))
      if (w.id == cable) return w;
    FAIL("no cable");
    return wiresOf(*store.current()).front();
  }
};

size_t onsetOf(const std::vector<float>& c) {
  size_t n = 0;
  while (n < c.size() && std::fabs(c[n]) < 0.1f) ++n;
  return n;
}

}  // namespace

TEST_CASE("EF.1 source: Env is declared 0 … 1, so a new cable from it into a knob is a unipolar Depth cable") {
  Duck d;
  const Wire& w = d.wire();
  CHECK(declaredRange(*d.store.current(), w) == SourceRange{0.0, 1.0});
  CHECK(w.law == WireLaw::Depth);
  CHECK_FALSE(w.bipolar);
  CHECK(w.amount == -1.0);
}

TEST_CASE("EF.1 sidechain: a burst on another track ducks the pad; Lookahead 10 ms: ducked from the burst's first sample") {
  Duck d;
  const uint32_t frames = static_cast<uint32_t>(2 * kBeat);
  // Lookahead 0: no latency; the duck starts with the burst (nothing before it), is deep under it, and lets go after.
  {
    uint32_t latency = 99;
    const golden::Channels out = render(d.store.current(), frames, false, &latency);
    CHECK(latency == 0);
    CHECK(countOf(d.store.current(), "latency") == 0);  // the audio path is a wire
    const size_t n0 = onsetOf(out[1]);
    CHECK(std::fabs(static_cast<double>(n0) - kBeat) <= 1.0);
    CHECK(out[0][n0 - 1000] == doctest::Approx(0.5).epsilon(1e-4));
    CHECK(out[0][n0 - 1] == doctest::Approx(0.5).epsilon(1e-4));
    CHECK(db(std::fabs(out[0][n0]) / 0.5) > -3.0);  // barely begun: the follower hears the burst only now (per sample)
    CHECK(db(std::fabs(out[0][n0 + 2400]) / 0.5) < -40.0);
    CHECK(out[0][frames - 100] == doctest::Approx(0.5).epsilon(1e-3));  // 0.5 beat after the burst: released
  }
  // Lookahead 10 ms: 480 frames reported (the Kick is delayed by them, the pad's audio after the follower too), and the
  // pad is already ducked when the burst's first sample plays; 20 ms before that it was untouched.
  setValue(d.store, d.mod, "Lookahead", 0.010);
  {
    uint32_t latency = 0;
    const golden::Channels out = render(d.store.current(), frames, false, &latency);
    CHECK(latency == 480);
    CHECK(countOf(d.store.current(), "latency") == 1);
    const size_t n0 = onsetOf(out[1]);
    CHECK(std::fabs(static_cast<double>(n0) - (kBeat + 480.0)) <= 1.0);
    CHECK(out[0][n0 - 960] == doctest::Approx(0.5).epsilon(1e-4));
    const double at = db(std::fabs(out[0][n0]) / 0.5), before = db(std::fabs(out[0][n0 - 240]) / 0.5);
    MESSAGE("Lookahead 10 ms: the pad at the burst's first sample " << at << " dB, 5 ms before it " << before << " dB");
    CHECK(at < -40.0);
    CHECK(before < -6.0);
    const golden::Channels jit = render(d.store.current(), frames, true);
    double diff = 0.0;
    for (size_t c = 0; c < 2; ++c)
      for (size_t i = 0; i < out[c].size(); ++i) diff = std::max(diff, std::fabs(static_cast<double>(out[c][i]) - jit[c][i]));
    MESSAGE("max |interpreter - JIT| = " << diff);
    CHECK(diff <= 1e-5);
  }
  // Every Lookahead reports round(la · sr).
  for (const double la : {0.001, 0.005, 0.020}) {
    setValue(d.store, d.mod, "Lookahead", la);
    uint32_t latency = 0;
    (void)render(d.store.current(), 64, false, &latency);
    CHECK(latency == static_cast<uint32_t>(std::lround(la * kRate)));
  }
}

TEST_CASE("MX.5 Env as a cable: the follower's output into Math In B, the pad into In A, x: A x Env (the cable replaces B's "
          "value); Lookahead 10 ms: the pad is open from the burst's first sample") {
  Duck d(true);
  const uint32_t frames = static_cast<uint32_t>(2 * kBeat);
  {
    uint32_t latency = 99;
    const golden::Channels out = render(d.store.current(), frames, false, &latency);
    CHECK(latency == 0);
    const size_t n0 = onsetOf(out[1]);
    CHECK(std::fabs(static_cast<double>(n0) - kBeat) <= 1.0);
    CHECK(peakOf(out[0], 0, n0) == 0.0f);  // Env 0 before the burst: A x 0 (not A x (1 + Env): B's typed 1 is replaced)
    const double open = peakOf(out[0], n0, n0 + 2400);
    MESSAGE("Lookahead 0: the pad under the burst peaks at " << open);
    CHECK(open > 0.35);
    CHECK(open <= 0.5 * 1.0001);  // A x Env, Env <= 1
    CHECK(std::fabs(out[0][n0]) < 0.1f);  // barely begun at the burst's first sample
  }
  setValue(d.store, d.mod, "Lookahead", 0.010);
  {
    uint32_t latency = 0;
    const golden::Channels out = render(d.store.current(), frames, false, &latency);
    CHECK(latency == 480);  // the pad's cable into the Math is delayed by the lead (lower.h "Aligned cables")
    CHECK(countOf(d.store.current(), "latency") == 1);
    const size_t n0 = onsetOf(out[1]);
    CHECK(std::fabs(static_cast<double>(n0) - (kBeat + 480.0)) <= 1.0);
    MESSAGE("Lookahead 10 ms: the pad at the burst's first sample " << out[0][n0] << ", 10 ms before " << out[0][n0 - 480]);
    CHECK(std::fabs(out[0][n0]) > 0.35f);         // open when the burst is heard
    CHECK(peakOf(out[0], 0, n0 - 490) == 0.0f);  // and not before the lead
    const golden::Channels jit = render(d.store.current(), frames, true);
    double diff = 0.0;
    for (size_t c = 0; c < 2; ++c)
      for (size_t i = 0; i < out[c].size(); ++i) diff = std::max(diff, std::fabs(static_cast<double>(out[c][i]) - jit[c][i]));
    CHECK(diff <= 1e-5);
  }
  // Nothing into In B: B is its typed value again (1) and the pad passes.
  REQUIRE(d.store.dispatch(RemoveWire{d.cable}).ok());
  setValue(d.store, d.mod, "Lookahead", 0.0);
  const golden::Channels out = render(d.store.current(), frames);
  CHECK(out[0][static_cast<size_t>(kBeat / 2)] == doctest::Approx(0.5).epsilon(1e-5));  // (past the knobs' start ramp)
}

TEST_CASE("MX.6 the sidechain duck as an equation: A * (1 - B), the follower's output into B — the pad passes while the "
          "kick is silent, ducks under the burst by its level, comes back after; two atoms; interpreter and JIT agree") {
  Duck d(true, "A*(1-B)");
  const MathInfo mi = *mathInfo(*d.store.current(), d.math);
  CHECK(mi.equation == "A * (1 - B)");
  // MX.9: two operations, two child modules (`1 - A`, `A * B`) — and all the atoms inside the module, at any depth:
  CHECK(mi.roles.op.size() == 2);
  std::vector<std::string> atoms;
  for (const Device* x : groupMembersDeep(findDevice(*d.store.current(), d.math).track->devices, d.math))
    if (isAtomDevice(*x)) atoms.emplace_back(atomDeviceName(*x));
  std::sort(atoms.begin(), atoms.end());
  CHECK(atoms == std::vector<std::string>{"mul", "sub"});  // (rule 1) the duck is a subtract and a multiply
  const uint32_t frames = static_cast<uint32_t>(2 * kBeat);
  const golden::Channels out = render(d.store.current(), frames);
  const size_t n0 = onsetOf(out[1]);
  CHECK(std::fabs(static_cast<double>(n0) - kBeat) <= 1.0);
  CHECK(out[0][n0 - 1000] == doctest::Approx(0.5).epsilon(1e-4));  // Env 0: A * (1 - 0)
  CHECK(out[0][n0 - 1] == doctest::Approx(0.5).epsilon(1e-4));
  // Under the burst Env is its level (0.8: peak, gain 0 dB, linear): the pad at 0.5 * (1 - 0.8).
  MESSAGE("the pad 50 ms into the burst: " << out[0][n0 + 2400]);
  CHECK(out[0][n0 + 2400] == doctest::Approx(0.1).epsilon(0.05));
  CHECK(out[0][frames - 100] == doctest::Approx(0.5).epsilon(1e-3));  // 0.5 beat after the burst: released
  const golden::Channels jit = render(d.store.current(), frames, true);
  double diff = 0.0;
  for (size_t c = 0; c < 2; ++c)
    for (size_t i = 0; i < out[c].size(); ++i) diff = std::max(diff, std::fabs(static_cast<double>(out[c][i]) - jit[c][i]));
  CHECK(diff <= 1e-5);
  // The cable pulled: B is its typed 1 and the pad is silent (A * (1 - 1)).
  REQUIRE(d.store.dispatch(RemoveWire{d.cable}).ok());
  const golden::Channels off = render(d.store.current(), frames);
  CHECK(std::fabs(off[0][static_cast<size_t>(kBeat / 2)]) < 1e-6f);
}

TEST_CASE("EF.1 CPU: nothing reads Env: no follower; the switches lower as literals") {
  // MX.5: the module off the path with nothing reading its output: nothing of it is compiled; the track plays on.
  {
    DocumentStore store;
    store.setDeviceLibrary(&library());
    const TrackId t = run(store, ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0);
    const DeviceId src = run(store, ops::pasteBlocks(*store.current(), store.ids(), t, sourceBlocks(store.ids(), 0.5, {}, true))).devices.at(0);
    run(store, ops::insertOnPath(*store.current(), store.ids(), src, 0));
    (void)test_blocks::addModule(store, t, "envelope_follower", ops::kOffPath);
    CHECK(countOf(store.current(), "follow") == 0);
    CHECK(countOf(store.current(), "abs") == 0);
    CHECK(countOf(store.current(), "latency") == 0);
    const golden::Channels out = render(store.current(), 4800);
    CHECK(peakOf(out[0], 0, 4800) == doctest::Approx(0.5).epsilon(1e-3));
  }
  Rig r(0.5, {}, false);
  auto count = [&](const char* atom) { return countOf(r.store.current(), atom); };
  // Default (Peak, Lin, no sidechain): one follower, no window / dB / lerp / svf / mux.
  CHECK(count("follow") == 1);
  CHECK(count("window") == 0);
  CHECK(count("sqrt") == 0);
  CHECK(count("fast_gain_to_db") == 0);
  CHECK(count("lerp") == 0);
  CHECK(count("svf") == 0);
  CHECK(count("mux") == 0);
  r.set("Detector", 1.0);
  r.set("Scale", 1.0);
  r.set("Sidechain", 1.0);
  r.set("EQ On", 1.0);
  CHECK(count("follow") == 1);
  CHECK(count("window") == 1);
  CHECK(count("sqrt") == 1);
  CHECK(count("fast_gain_to_db") == 1);
  CHECK(count("lerp") == 1);
  CHECK(count("svf") == 1);
  CHECK(count("mux") == 0);
}

namespace {

// A hand-made VCA for the path: Out = In · (1 − what is cabled into its block "sub", input b). Stateless, so the
// track's unit sleeps exactly when the follower's region does.
BlockSet duckBlocks(IdSource& ids) {
  SourceKit k(ids);
  const SourceKit::Ref m = k.op("mul", {{"b", k.op("sub", {{"a", k.V(1.0)}})}});
  k.wire(k.g, std::string(kGroupInPort), m.first, "a");
  k.wire(m.first, "out", k.g, std::string(kGroupOutPort));
  return std::move(k.s);
}

}  // namespace

// (Env into a KNOB — a Utility's Gain — ducks too, but that track's unit then never goes idle: the knob's smoothed gain
// has a target made of a signal, which the sleep plan does not take as settled (graph/src/sleep_plan.cpp: a Smoother's
// target must be K); the same holds for the Compressor's GR jack into a knob. The follower itself decays and sleeps.)
TEST_CASE("EF.1 sleep: a track that falls silent sleeps with a follower ducking it, and wakes (Peak, RMS, dB)") {
  struct Case {
    const char* name;
    double detector, scale;
  };
  for (const Case& c : {Case{"Peak", 0, 0}, Case{"RMS", 1, 0}, Case{"Peak dB", 0, 1}}) {
    CAPTURE(std::string(c.name));
    // MX.5: the follower off the path (its output is Env), the instrument's audio cabled into it.
    NoteRig r("envelope_follower", {{0, kPpq / 4}, {8 * kPpq, kPpq / 4}}, ops::kOffPath);
    const DeviceId synth = findTrackPtr(*r.store.current(), r.track)->devices.front()->id;
    run(r.store, ops::connectWire(*r.store.current(), r.store.ids(), synth, std::string(kMainPort), r.mod, std::string(kMainPort)));
    r.set("Release", 0.02);
    r.set("Detector", c.detector);
    r.set("Scale", c.scale);
    r.set("Gain", -12.0);  // (the duck leaves the second note audible)
    const DeviceId duck = run(r.store, ops::pasteBlocks(*r.store.current(), r.store.ids(), r.track, duckBlocks(r.store.ids()))).devices.at(0);
    run(r.store, ops::insertOnPath(*r.store.current(), r.store.ids(), duck, 1));
    const DeviceId sub = atomIn(*r.store.current(), r.track, duck, "sub");
    run(r.store, ops::connectWire(*r.store.current(), r.store.ids(), r.mod, std::string(kMainPort), sub, "b"));
    CHECK(countOf(r.store.current(), "follow") == 1);
    checkSleeps(r.store.current(), 8.0, 3.0);
  }
}
