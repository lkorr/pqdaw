// BR21.B (docs/plans/BR21.md "BR21.B"; lower.h "Group Mix"; panel.h "The strip"): the strip every group face shows — a
// Mix bar (the group's Mix block) and an OS selector (its oversample setting) — through the real lowering and the link.
//   zero       a module at the strip's defaults (Mix 100 %, OS 1x) compiles exactly the atoms of the module without its Mix
//              block (nothing added); Mix below 100 % or driven (an automation lane) adds the crossfade (a latency, a sub,
//              a muladd); OS 2x puts the module in a region (the converters)
//   law        Mix 0 = the input, Mix 1 = the module, Mix 1/2 = their mean, sample for sample (a latency-free Saturator);
//              a Compressor with 10 ms Lookahead: Mix 0 = the input 480 frames late (the dry aligned to the latency)
//   strip      every stock module that reads its In has a Mix block (with the old dry / wet's default where it had one) and
//              no dry / wet knob of its own; sources (the LFO) have none; withStrip draws Mix + OS under the panel, OS alone
//              without a Mix block, both under every fold
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "../golden/golden_audio.h"
#include "../support/blocks.h"
#include "dynamics_fixture.h"
#include "effect_fixture.h"
#include "playback_fixture.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_reverb.h"
#include "pq/document/note_devices.h"
#include "pq/document/panel.h"

using namespace pq;
using namespace pq::doc;

namespace {

ops::Edit run(DocumentStore& s, const ops::EditResult& e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(s.dispatch(e->command).ok());
  return *e;
}

// An audio track: an effect_fixture source (noise from kStart) → module `key`.
struct Rig {
  DocumentStore store;
  TrackId track;
  DeviceId mod;
  explicit Rig(const char* key, effect_fixture::Source src = effect_fixture::Source::Noise) {
    store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    track = run(store, ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0);
    IdSource local;
    effect_fixture::SourceKit kit(local);
    const DeviceId s = run(store, ops::pasteBlocks(*store.current(), store.ids(), track, kit.finish(src))).devices.at(0);
    run(store, ops::insertOnPath(*store.current(), store.ids(), s, 0));
    mod = test_blocks::addModule(store, track, key);
  }
  const Track& trackOf() const { return *findTrackPtr(*store.current(), track); }
  DeviceId mixBlock() const {
    const Device* m = groupMixBlockOf(trackOf(), mod);
    return m != nullptr ? m->id : DeviceId{};
  }
  void set(DeviceId v, double value) {
    const dsp::Curve& c = *findDevice(*store.current(), v).device->curve(kValueParam);
    REQUIRE(store.dispatch(SetDeviceParam{v, std::string(kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, value), 0.0)}).ok());
  }
  void set(std::string_view name, double value) { set(test_blocks::member(*store.current(), mod, name), value); }
  void mix(double value) { set(mixBlock(), value); }
  std::map<std::string, int> atoms() const { return dynamics_fixture::atomsOf(store.current()); }
};

int count(const std::map<std::string, int>& m, const char* atom) {
  const auto it = m.find(atom);
  return it == m.end() ? 0 : it->second;
}

}  // namespace

TEST_CASE("BR21.B zero cost: a module at Mix 100 % / OS 1x compiles exactly what it does without its Mix block") {
  for (const char* key : {"phaser", "saturator", "compressor", "reverb", "utility", "eq"}) {
    CAPTURE(key);
    Rig r(key);
    REQUIRE(r.mixBlock().valid());
    if (std::string(key) == "reverb" || std::string(key) == "chorus") r.mix(1.0);  // (their defaults are below 100 %)
    const std::map<std::string, int> with = r.atoms();
    const DeviceId gone[] = {r.mixBlock()};
    run(r.store, ops::deleteDevices(*r.store.current(), gone));
    REQUIRE_FALSE(r.mixBlock().valid());
    CHECK(r.atoms() == with);
  }
  // Below 100 %: the crossfade (a sub, a muladd; the dry's latency when the module has one); at 100 % with an automation lane: the same.
  Rig r("phaser");
  const std::map<std::string, int> base = r.atoms();
  r.mix(0.5);
  const std::map<std::string, int> half = r.atoms();
  // (the dry's `latency` is 0 frames here — the Phaser reports none — and optimised to a wire)
  CHECK(count(half, "sub") == count(base, "sub") + 1);
  CHECK(count(half, "muladd") == count(base, "muladd") + 1);
  r.mix(1.0);
  CHECK(r.atoms() == base);
  auto lane = std::make_shared<AutomationLane>();
  lane->id = r.store.ids().lane();
  lane->param = ParamRef::device(r.mixBlock(), kValueParam);
  lane->paramName = std::string(kValueParam);
  lane->points.push_back(Breakpoint{0, 1.0f, 0.0f, r.store.ids().breakpoint()});
  REQUIRE(r.store.dispatch(AddAutomationLane{r.track, lane}).ok());
  CHECK(count(r.atoms(), "muladd") == count(base, "muladd") + 1);
}

TEST_CASE("BR21.B OS: the strip's 2x puts a Phaser in an oversample region") {
  Rig r("phaser");
  const int up = count(r.atoms(), "oversample_up");
  run(r.store, ops::setDeviceSetting(*r.store.current(), r.mod, std::string(kGroupOversample), 1.0));
  CHECK(count(r.atoms(), "oversample_up") > up);
}

TEST_CASE("BR21.B law: Mix 0 = the input, 1 = the module, 1/2 = their mean (Saturator); a Compressor's dry is aligned") {
  for (const bool jit : {false, true}) {
    CAPTURE(jit);
    Rig r("saturator");
    r.set("Drive", 18.0);
    auto out = [&](double m) {
      r.mix(m);
      return dynamics_fixture::render(r.store.current(), 9600, jit);
    };
    const golden::Channels wet = out(1.0), dry = out(0.0), half = out(0.5);
    Rig plain("utility");  // the input itself: a Utility at its defaults passes it
    const golden::Channels in = dynamics_fixture::render(plain.store.current(), 9600, jit);
    double eDry = 0.0, eHalf = 0.0, diff = 0.0;
    for (size_t c = 0; c < 2; ++c)
      for (size_t i = effect_fixture::kStart; i < wet[c].size(); ++i) {
        eDry = std::max(eDry, static_cast<double>(std::fabs(dry[c][i] - in[c][i])));
        eHalf = std::max(eHalf, std::fabs(static_cast<double>(half[c][i]) - 0.5 * (static_cast<double>(wet[c][i]) + dry[c][i])));
        diff = std::max(diff, static_cast<double>(std::fabs(wet[c][i] - dry[c][i])));
      }
    MESSAGE("Mix 0 vs the input " << eDry << ", Mix 1/2 vs the mean " << eHalf << " (wet - dry up to " << diff << ")");
    CHECK(diff > 0.05);
    CHECK(eDry <= 1e-6);
    CHECK(eHalf <= 1e-6);
  }
  // The Compressor with 10 ms Lookahead (latency 480 frames): Mix 0 is the input, aligned — what the module outputs at
  // Mix 1 with no reduction (Threshold at the top) — not the input 480 frames early.
  Rig r("compressor");
  r.set("Lookahead", 0.010);
  r.set("Threshold", 0.0);
  const golden::Channels wet = dynamics_fixture::render(r.store.current(), 9600, false);
  r.mix(0.0);
  const golden::Channels dry = dynamics_fixture::render(r.store.current(), 9600, false);
  double e = 0.0, pk = 0.0;
  for (size_t i = effect_fixture::kStart; i < wet[0].size(); ++i) {
    e = std::max(e, static_cast<double>(std::fabs(dry[0][i] - wet[0][i])));
    pk = std::max(pk, static_cast<double>(std::fabs(wet[0][i])));
  }
  MESSAGE("Compressor, Lookahead 10 ms: Mix 0 vs Mix 1 (no reduction) " << e << " (peak " << pk << ")");
  CHECK(pk > 0.1);
  CHECK(e <= 1e-3 * pk);
}

TEST_CASE("BR21.B strip: every stock audio effect has a Mix block and no dry / wet knob; sources, analysers, lane utilities none") {
  DocumentStore s;
  s.setDeviceLibrary(&playback_fixture::unitsLibrary());
  const TrackId t = run(s, ops::createTrack(*s.current(), s.ids(), TrackKind::Audio, {}, "A")).tracks.at(0);
  const std::map<std::string, double> defaults = {{"chorus", 0.5}, {"reverb", 0.3}, {"convolution", kConvDefaultMix}};
  int round = 0;
  for (const ModuleInfo& m : moduleInfos()) {
    if (m.instrument) continue;
    CAPTURE(m.key);
    const DeviceId g = test_blocks::addModule(s, t, m.key);
    const Track& tr = *findTrackPtr(*s.current(), t);
    static const std::set<std::string> effects = {"utility", "saturator", "eq_band", "eq", "delay_tap", "compressor", "limiter",
                                                  "reverb", "convolution", "stereo_imager", "auto_pan", "auto_filter", "chorus",
                                                  "phaser", "eq_three", "math", "multiband_compressor"};
    const Device* mix = groupMixBlockOf(tr, g);
    CHECK((mix != nullptr) == (effects.count(std::string(m.key)) != 0));
    if (mix != nullptr) {
      const auto it = defaults.find(std::string(m.key));
      const double want = it != defaults.end() ? it->second : 1.0;
      CHECK(dsp::evalCurve(*mix->curve(kValueParam), mix->param(kValueParam)->value) == doctest::Approx(want));
    }
    for (const Device* d : groupMembersDeep(tr.devices, g)) CHECK(d->name != "Dry/Wet");
    const Device& gd = *findDevice(*s.current(), g).device;
    if (!gd.hasPanel()) continue;
    const Panel q = facePanel(*s.current(), tr, gd);
    if (roundFace(*gd.panel, &tr.devices)) {  // a round face: none
      ++round;
      CHECK(q == *gd.panel);
      continue;
    }
    int sliders = 0, menus = 0;
    for (const PanelElement& e : q.elements) {
      if (e.number(kStripField, 0.0) != 1.0) continue;
      if (e.kind == "slider") {
        ++sliders;
        CHECK(e.binding()->device == mix->id);
      }
      if (e.kind == "menu") {
        ++menus;
        CHECK(e.binding()->name == kGroupOversample);
      }
    }
    CHECK(sliders == (mix != nullptr ? 1 : 0));
    CHECK(menus == 1);
    CHECK(q.height == gd.panel->height + kStripH);
    CHECK(checkPanel(q).ok());
  }
  CHECK(round >= 2);  // the Phase Accumulator, the VCA (its dial)
  CHECK(groupMixBlockOf(*findTrackPtr(*s.current(), t), test_blocks::addModule(s, t, "lfo")) == nullptr);
  // A Math module (it reads its In: A) has one too.
  CHECK(groupMixBlockOf(*findTrackPtr(*s.current(), t), test_blocks::addModule(s, t, "math")) != nullptr);
}

TEST_CASE("BR21.B strip: under every fold (a folded section above it never hides it)") {
  Panel p;
  p.width = 200.0f;
  p.height = 100.0f;
  p.fit = true;
  PanelElement f;
  f.id = 1;
  f.kind = std::string(kFoldKind);
  f.x = 0, f.y = 40, f.w = 200, f.h = 12;
  f.setField(styleNumber("open", 0.0));
  p.elements.push_back(f);
  const Panel q = withStrip(p, DeviceId{7}, DeviceId{8});
  const FoldLayout l = foldLayout(q, [](const PanelElement& e) { return e.number("open", 1.0) != 0.0; });
  for (size_t i = 0; i < q.elements.size(); ++i)
    if (q.elements[i].number(kStripField, 0.0) == 1.0) {
      CHECK(l.hidden[i] == 0);
      CHECK(l.y[i] == doctest::Approx(52.0f + 3.0f));  // right under the folded header
    }
  CHECK(l.height == doctest::Approx(52.0f + kStripH));
}

// BR22.B (ticket 2026-12-21_22-04-16): a user's own group is offered the Mix; the block is made only for a value below 100 %.
TEST_CASE("BR22.B user group: offered a Mix, its block made off 100 % only; at 100 % it compiles what it did; the crossfade is the modules'") {
  Rig r("saturator");
  r.set("Drive", 18.0);
  const DeviceId members[] = {r.mod};
  const DeviceId g = run(r.store, ops::groupInCircuit(r.store.current(), r.store.ids(), playback_fixture::unitsLibrary(), members)).devices.at(0);
  auto dev = [&](DeviceId d) -> const Device& { return *findDevice(*r.store.current(), d).device; };
  REQUIRE(isGroupDevice(dev(g)));
  REQUIRE(dev(g).module.empty());
  CHECK(offersGroupMix(*r.store.current(), r.trackOf(), dev(g)));
  CHECK_FALSE(offersGroupMix(*r.store.current(), r.trackOf(), dev(r.mod)));  // a module: its builder decides
  const std::map<std::string, int> plain = r.atoms();
  const golden::Channels wet = dynamics_fixture::render(r.store.current(), 9600, false);
  // 100 %: nothing to do, no block.
  const ops::EditResult none = ops::setGroupMix(*r.store.current(), r.store.ids(), g, 1.0);
  REQUIRE(none.ok());
  CHECK(none->empty());
  // 0 %: the block, and the group's input comes out.
  run(r.store, ops::setGroupMix(*r.store.current(), r.store.ids(), g, 0.0));
  const Device* mix = groupMixBlockOf(r.trackOf(), g);
  REQUIRE(mix != nullptr);
  CHECK(mix->group == g);
  CHECK(count(r.atoms(), "muladd") == count(plain, "muladd") + 1);
  const golden::Channels dry = dynamics_fixture::render(r.store.current(), 9600, false);
  Rig through("utility");
  const golden::Channels in = dynamics_fixture::render(through.store.current(), 9600, false);
  double eDry = 0.0, eWet = 0.0;
  for (size_t i = effect_fixture::kStart; i < in[0].size(); ++i) eDry = std::max(eDry, static_cast<double>(std::fabs(dry[0][i] - in[0][i])));
  CHECK(eDry <= 1e-6);
  // Back to 100 %: the block stays (its knob), and compiles to nothing.
  const DeviceId id = mix->id;
  run(r.store, ops::setGroupMix(*r.store.current(), r.store.ids(), g, 1.0));
  CHECK(groupMixBlockOf(r.trackOf(), g)->id == id);
  CHECK(r.atoms() == plain);
  const golden::Channels again = dynamics_fixture::render(r.store.current(), 9600, false);
  for (size_t i = 0; i < wet[0].size(); ++i) eWet = std::max(eWet, static_cast<double>(std::fabs(again[0][i] - wet[0][i])));
  CHECK(eWet == 0.0);
  // An instrument group: OS alone.
  const TrackId midi = run(r.store, ops::createTrack(*r.store.current(), r.store.ids(), TrackKind::Midi, {}, "M")).tracks.at(0);
  const Track& mt = *findTrackPtr(*r.store.current(), midi);
  int groups = 0;
  for (const DevicePtr& d : mt.devices)
    if (isGroupDevice(*d) && !d->group.valid()) {
      ++groups;
      CHECK_FALSE(offersGroupMix(*r.store.current(), mt, *d));
    }
  CHECK(groups >= 1);
}

// One pass over the project answers for every group what offersGroupMix and groupMixBlockOf answer for one.
TEST_CASE("group Mix index: the same answers as asking each group, nested, fed notes, off and on") {
  Rig r("saturator");
  const DeviceId inner[] = {r.mod};
  const DeviceId a = run(r.store, ops::groupInCircuit(r.store.current(), r.store.ids(), playback_fixture::unitsLibrary(), inner)).devices.at(0);
  const DeviceId outer[] = {a};
  const DeviceId b = run(r.store, ops::groupInCircuit(r.store.current(), r.store.ids(), playback_fixture::unitsLibrary(), outer)).devices.at(0);
  const TrackId midi = run(r.store, ops::createTrack(*r.store.current(), r.store.ids(), TrackKind::Midi, {}, "M")).tracks.at(0);
  run(r.store, ops::addDevice(*r.store.current(), r.store.ids(), midi, noteDevicePatch("arpeggiator"), DeviceKind::AudioEffect));
  const DeviceId fx = test_blocks::addModule(r.store, midi, "utility");
  const DeviceId last[] = {fx};
  (void)run(r.store, ops::groupInCircuit(r.store.current(), r.store.ids(), playback_fixture::unitsLibrary(), last));
  size_t offered = 0;
  const auto same = [&] {
    const Project& p = *r.store.current();
    const GroupMixIndex index(p);
    size_t groups = 0;
    offered = 0;
    forEachTrack(p, [&](const Track& t, const Track*) {
      for (const DevicePtr& d : t.devices) {
        CAPTURE(d->id.value);
        CHECK(index.find(d->id).device == d.get());
        CHECK(index.find(d->id).track == &t);
        CHECK(index.offers(*d) == offersGroupMix(p, t, *d));
        CHECK(index.mixBlock(d->id) == groupMixBlockOf(t, d->id));
        if (!isGroupDevice(*d)) continue;
        ++groups;
        offered += index.offers(*d) ? 1 : 0;
        CHECK(facePanel(index, t, *d) == facePanel(p, t, *d));
      }
    });
    CHECK(index.find(DeviceId{}).device == nullptr);
    CHECK(groups >= 5);
  };
  same();
  CHECK(offered >= 2);  // a and b
  run(r.store, ops::setGroupMix(*r.store.current(), r.store.ids(), b, 0.5));
  same();
  CHECK(GroupMixIndex(*r.store.current()).mixBlock(b) != nullptr);
}
