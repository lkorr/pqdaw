// RD.1 (docs/plans/RD.md "RD.1"; edit_ops.h resetModule; model.h Device::module): Reset to Default.
//   stamps      every module's builder stamps its group with its definition (nested modules too); the key saves and
//               loads; a freshly placed module resets to an empty edit
//   values      a stock module (Utility), a meta engine (Stereo Imager), a Math module (back to its default equation),
//               a group-made module with inner value blocks (Phase Accumulator) and a nested one (the Wavetable Synth's
//               Envelope: what a fresh Wavetable Synth has there) — after reset each equals a freshly placed module
//               (ids aside); cables into and out of it stay; one undo step restores everything exactly
//   cost        only knobs moved: param writes, no structural change; anything else: one structural step
//   absent      a user's own group (Ctrl+G), a block that is no group
#include <doctest/doctest.h>

#include <algorithm>
#include <memory>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/change_set.h"
#include "pq/document/commands.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_effects.h"
#include "pq/document/modules_imager.h"
#include "pq/document/modules_instruments.h"
#include "pq/document/modules_math.h"
#include "pq/document/model.h"
#include "pq/document/panel.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"

using namespace pq::doc;

namespace {

// A module's content independent of its ids: its blocks in place order (children in list order under each group,
// depth first), ids renumbered 1 … n in that order (group tags and panel bindings follow), the group's outer group,
// place and name cleared; the cables among them by their ends, without ids and routes.
struct Canon {
  std::vector<Device> devices;
  std::vector<Wire> wires;
  bool operator==(const Canon&) const = default;
};
Canon canon(const Project& p, DeviceId group) {
  const DeviceLoc l = findDevice(p, group);
  REQUIRE(l.device != nullptr);
  std::unordered_map<uint32_t, std::vector<const Device*>> kids;
  for (const DevicePtr& d : l.track->devices) kids[d->group.value].push_back(d.get());
  std::vector<const Device*> order;
  const auto walk = [&](const auto& self, const Device* d) -> void {
    order.push_back(d);
    if (const auto it = kids.find(d->id.value); it != kids.end())
      for (const Device* c : it->second) self(self, c);
  };
  walk(walk, l.device);
  std::vector<std::pair<DeviceId, DeviceId>> remap;
  std::unordered_map<uint32_t, uint32_t> to;
  for (size_t i = 0; i < order.size(); ++i) {
    remap.emplace_back(order[i]->id, DeviceId{static_cast<uint32_t>(i + 1)});
    to.emplace(order[i]->id.value, static_cast<uint32_t>(i + 1));
  }
  Canon c;
  for (const Device* d : order) {
    Device x = *d;
    x.id = DeviceId{to.at(d->id.value)};
    x.group = d == l.device ? DeviceId{} : DeviceId{to.at(d->group.value)};
    if (d == l.device) {
      x.name.clear();
      x.kind = DeviceKind::AudioEffect;
    }
    if (x.panel) x.panel = std::make_shared<const Panel>(remapPanel(*x.panel, remap));
    c.devices.push_back(std::move(x));
  }
  for (const Wire& w : wiresOf(p))
    if (to.count(w.from.value) != 0 && to.count(w.to.value) != 0) {
      Wire x = w;
      x.id = {};
      x.route.clear();
      x.tap.reset();
      x.from = DeviceId{to.at(w.from.value)};
      x.to = DeviceId{to.at(w.to.value)};
      c.wires.push_back(std::move(x));
    }
  std::sort(c.wires.begin(), c.wires.end(), [](const Wire& a, const Wire& b) {
    return std::tie(a.from, a.port, a.to, a.param) < std::tie(b.from, b.port, b.to, b.param);
  });
  return c;
}

// The cables touching the module from outside (by id, whole).
std::vector<Wire> outside(const Project& p, DeviceId group) {
  const DeviceLoc l = findDevice(p, group);
  std::vector<uint32_t> in{group.value};
  for (const Device* d : groupMembersDeep(l.track->devices, group)) in.push_back(d->id.value);
  const auto has = [&](DeviceId id) { return std::find(in.begin(), in.end(), id.value) != in.end(); };
  std::vector<Wire> out;
  for (const Wire& w : wiresOf(p))
    if (has(w.from) != has(w.to) || (w.fromNoteSource() && has(w.to)) || (w.toMixer() && has(w.from))) out.push_back(w);
  return out;
}

struct Doc {
  DocumentStore store;
  TrackId track;
  explicit Doc(TrackKind kind = TrackKind::Audio) {
    track = edit(ops::createTrack(doc(), store.ids(), kind, {}, "A")).tracks.at(0);
  }
  const Project& doc() const { return *store.current(); }
  ops::Edit edit(const pq::Result<ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    return *e;
  }
  DeviceId add(std::string_view key, uint32_t slot = kAppend) { return test_blocks::addModule(store, track, key, slot); }
  // A fresh module of `key` (off the path) for comparison: its canonical content, then it goes again.
  Canon fresh(std::string_view key) {
    const Snapshot before = store.current();
    const DeviceId g = add(key, ops::kOffPath);
    Canon c = canon(doc(), g);
    REQUIRE(store.undo());
    CHECK(store.current() == before);
    return c;
  }
  // Reset `g`: one undo step (undo gives back exactly the project before, redo the one after; the result saves and
  // loads as itself); `structural`: whether it was a structural change.
  void reset(DeviceId g, bool& structural) {
    REQUIRE(ops::canResetModule(doc(), g));
    const pq::Result<ops::Edit> e = ops::resetModule(doc(), store.ids(), g);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE_FALSE(e->empty());
    const Snapshot before = store.current();
    ChangeSet cs;
    REQUIRE(apply(before, e->command, cs).ok());
    structural = cs.structural();
    const size_t cursor = store.history().cursor();
    REQUIRE(store.dispatch(e->command).ok());
    CHECK(store.history().cursor() == cursor + 1);
    const Snapshot after = store.current();
    REQUIRE(store.undo());
    CHECK(*store.current() == *before);
    REQUIRE(store.redo());
    CHECK(*store.current() == *after);
    pq::Result<std::string> text = serializeProject(doc());
    REQUIRE(text.ok());
    pq::Result<LoadedProject> back = parseProject(*text);
    REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
    CHECK(*back->project == doc());
  }
  void param(DeviceId d, double pos) { edit(ops::setDeviceParam(doc(), d, std::string(kValueParam), pos)); }
  double knob(DeviceId d) const {
    const Device* x = findDevice(doc(), d).device;
    REQUIRE(x != nullptr);
    const DeviceValue* v = x->param(kValueParam);
    return v != nullptr ? v->value : -1.0;
  }
  // A cable from an LFO module (off the path) into block `to`'s value.
  WireId lfoInto(DeviceId to) {
    const DeviceId lfo = add("lfo", ops::kOffPath);
    Wire w;
    w.id = store.ids().wire();
    w.from = lfo;
    w.port = std::string(kMainPort);
    w.to = to;
    w.param = std::string(kValueParam);
    w.law = WireLaw::Depth;
    w.amount = 0.5;
    REQUIRE(store.dispatch(AddWire{w}).ok());
    return w.id;
  }
};

}  // namespace

TEST_CASE("RD.1 reset: every module's group carries its definition, nested modules too; a fresh module resets to nothing") {
  for (const ModuleInfo& m : moduleInfos()) {
    CAPTURE(m.key);
    const BlockSet set = moduleBlocks(m.kind);
    REQUIRE_FALSE(set.empty());
    CHECK(isGroupDevice(*set.devices.front()));
    CHECK(set.devices.front()->module == m.key);
    const std::optional<BlockSet> def = moduleDefinition(m.key);
    REQUIRE(def.has_value());
    CHECK(*def == set);
    Doc d(m.instrument ? TrackKind::Midi : TrackKind::Audio);
    const DeviceId g = d.add(m.key, ops::kOffPath);
    CHECK(ops::canResetModule(d.doc(), g));
    const pq::Result<ops::Edit> e = ops::resetModule(d.doc(), d.store.ids(), g);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    CHECK(e->empty());
  }
  // Nested: the Wavetable Synth's Phase Accumulator, Wavetable and Envelope are modules of their own.
  WavetableSynthRoles r;
  IdSource ids;
  const BlockSet ws = wavetableSynthBlocks(ids, {}, &r);
  std::unordered_map<uint32_t, std::string> key;
  for (const DevicePtr& d : ws.devices) key[d->id.value] = d->module;
  CHECK(key[r.osc.group.value] == "phase_acc");
  CHECK(key[r.wavetable.group.value] == "wavetable");
  CHECK(key[r.envelope.group.value] == "envelope");
  // The default instrument (no catalogue module) has its own definition.
  CHECK(moduleDefinition(kDefaultInstrumentKey).has_value());
  CHECK(moduleDefinition("no_such_module") == std::nullopt);
  Doc m(TrackKind::Midi);
  DeviceId basic;
  for (const DevicePtr& d : findTrackPtr(m.doc(), m.track)->devices)
    if (d->module == kDefaultInstrumentKey) basic = d->id;
  REQUIRE(basic.valid());
  CHECK(ops::resetModule(m.doc(), m.store.ids(), basic)->empty());
}

TEST_CASE("RD.1 reset: a stock module (Utility) — knobs back with param writes only (no compile), cables kept, one undo") {
  Doc d;
  const DeviceId u = d.add("utility");
  const Canon want = d.fresh("utility");
  const DeviceId gain = test_blocks::member(d.doc(), u, "Gain");
  REQUIRE(gain.valid());
  const double g0 = d.knob(gain);
  d.param(gain, 0.9);
  const WireId cable = d.lfoInto(gain);
  const std::vector<Wire> out0 = outside(d.doc(), u);
  REQUIRE(out0.size() >= 3);  // the path in and out, the LFO's cable
  CHECK_FALSE(canon(d.doc(), u) == want);
  bool structural = true;
  d.reset(u, structural);
  CHECK_FALSE(structural);
  CHECK(d.knob(gain) == g0);
  CHECK(canon(d.doc(), u) == want);
  CHECK(outside(d.doc(), u) == out0);
  CHECK(findWire(d.doc(), cable) != nullptr);
  // At its defaults again: nothing to do.
  CHECK(ops::resetModule(d.doc(), d.store.ids(), u)->empty());
}

TEST_CASE("RD.1 reset: a group-made module with inner values (Phase Accumulator) — a deleted block and a cable inside "
          "come back, a renamed block keeps its id, an added one goes; one structural step") {
  Doc d;
  const DeviceId pa = test_blocks::appendAfter(d.store, d.track, "module:phase_acc");  // (on the path, whatever it gives)
  const Canon want = d.fresh("phase_acc");
  const DeviceId freq = test_blocks::member(d.doc(), pa, std::string(kPaFrequency));
  const DeviceId pitch = test_blocks::member(d.doc(), pa, std::string(kPaPitch));
  const DeviceId phasor = test_blocks::member(d.doc(), pa, "phasor");
  REQUIRE(freq.valid());
  REQUIRE(pitch.valid());
  REQUIRE(phasor.valid());
  d.param(freq, 0.6);
  d.param(pitch, 0.1);
  d.edit(ops::renameDevice(d.doc(), pitch, "Detune"));
  const WireId cable = d.lfoInto(freq);
  {  // an atom deleted (its cables go with it), a block added inside
    const DeviceId one[1] = {phasor};
    d.edit(ops::deleteDevices(d.doc(), one));
    (void)d.add("vca", ops::kOffPath);
  }
  const DeviceId vca = [&] {
    for (const DevicePtr& x : findTrackPtr(d.doc(), d.track)->devices)
      if (x->module == "vca") return x->id;
    return DeviceId{};
  }();
  d.edit(ops::setDeviceGroup(d.doc(), d.store.ids(), nullptr, vca, pa));
  const std::vector<Wire> out0 = outside(d.doc(), pa);
  REQUIRE(out0.size() >= 3);  // the path in and out, the LFO's cable
  bool structural = false;
  d.reset(pa, structural);
  CHECK(structural);
  CHECK(canon(d.doc(), pa) == want);
  CHECK(findDevice(d.doc(), freq).device != nullptr);   // kept their ids
  CHECK(findDevice(d.doc(), pitch).device != nullptr);  // (renamed: matched by patch)
  CHECK(findDevice(d.doc(), pitch).device->name == kPaPitch);
  CHECK(findDevice(d.doc(), vca).device == nullptr);    // the block the definition lacks went
  CHECK(findWire(d.doc(), cable) != nullptr);
  for (const Wire& w : out0)
    if (findDevice(d.doc(), w.from).device != nullptr || w.fromNoteSource())
      if (findDevice(d.doc(), w.to).device != nullptr || w.toMixer()) {
        const Wire* now = findWire(d.doc(), w.id);
        REQUIRE(now != nullptr);
        CHECK(*now == w);
      }
}

TEST_CASE("RD.1 reset: a meta engine (Stereo Imager) — its curve data and knobs back, the path's cables kept") {
  Doc d;
  const DeviceId si = d.add("stereo_imager");
  const Canon want = d.fresh("stereo_imager");
  const std::optional<StereoImagerInfo> i0 = stereoImagerInfo(d.doc(), si);
  REQUIRE(i0.has_value());
  d.edit(ops::setImagerPreset(d.doc(), si, ImagerPreset::Alternating));
  d.param(i0->roles.wide, 0.9);
  CHECK_FALSE(stereoImagerInfo(d.doc(), si)->curve == i0->curve);
  const std::vector<Wire> out0 = outside(d.doc(), si);
  bool structural = false;
  d.reset(si, structural);
  CHECK(structural);  // (the engine's data: one structural step)
  CHECK(stereoImagerInfo(d.doc(), si)->curve == i0->curve);
  CHECK(stereoImagerInfo(d.doc(), si)->roles.eq == i0->roles.eq);
  CHECK(canon(d.doc(), si) == want);
  CHECK(outside(d.doc(), si) == out0);
}

TEST_CASE("SI.7 Stereo Imager: Mono Low and Mono High are value blocks on one octave law, off at its ends by default; the panel's two handles; reset writes params only") {
  Doc d;
  const DeviceId si = d.add("stereo_imager");
  const Canon want = d.fresh("stereo_imager");
  const std::optional<StereoImagerInfo> i = stereoImagerInfo(d.doc(), si);
  REQUIRE(i.has_value());
  CHECK(i->complete);
  const DeviceId low = i->roles.monoLow, high = i->roles.monoHigh;
  REQUIRE(low.valid());
  REQUIRE(high.valid());
  CHECK(imagerRole(*findDevice(d.doc(), low).device) == ImagerRole::MonoLow);
  CHECK(imagerRole(*findDevice(d.doc(), high).device) == ImagerRole::MonoHigh);
  CHECK(d.knob(low) == 0.0);
  CHECK(d.knob(high) == 1.0);
  for (const DeviceId b : {low, high}) {
    const pq::dsp::Curve* c = findDevice(d.doc(), b).device->curve(kValueParam);
    REQUIRE(c != nullptr);
    CHECK(pq::dsp::evalCurve(*c, 0.0) == doctest::Approx(kImagerMonoLowOffHz));
    CHECK(pq::dsp::evalCurve(*c, 0.5) == doctest::Approx(632.456).epsilon(1e-4));  // (the middle of the octaves)
    CHECK(pq::dsp::evalCurve(*c, 1.0) == doctest::Approx(kImagerMonoHighOffHz));
  }
  const Panel* panel = findDevice(d.doc(), si).device->panel.get();
  REQUIRE(panel != nullptr);
  uint32_t handles = 0;
  for (const PanelElement& x : panel->elements)
    if (x.kind == "monoedge") {
      const bool isLow = x.text("edge", "") == "low";
      ++handles;
      CHECK(x.id == (isLow ? kImagerMonoLowElement : kImagerMonoHighElement));
      REQUIRE(x.binding(0) != nullptr);
      REQUIRE(x.binding(3) != nullptr);
      CHECK(x.binding(0)->device == (isLow ? low : high));
      CHECK(x.binding(1) == nullptr);
      CHECK(x.binding(3)->device == (isLow ? high : low));
    }
  CHECK(handles == 2);
  for (const PanelElement& x : panel->elements)
    if (x.id == kImagerCurveElement) {  // (the pan curve draws what they leave of the side)
      REQUIRE(x.binding(3) != nullptr);
      REQUIRE(x.binding(4) != nullptr);
      CHECK(x.binding(3)->device == low);
      CHECK(x.binding(4)->device == high);
    }
  d.param(low, 0.3);
  d.param(high, 0.8);
  bool structural = true;
  d.reset(si, structural);
  CHECK_FALSE(structural);
  CHECK(canon(d.doc(), si) == want);
}

TEST_CASE("RD.1 reset: a Math module — back to its default equation, its cables kept") {
  Doc d;
  const DeviceId m = d.add("math");
  const Canon want = d.fresh("math");
  d.edit(ops::setMathEquation(d.doc(), d.store.ids(), m, "tanh(A * B) + C"));
  REQUIRE(mathInfo(d.doc(), m)->equation != kMathDefaultEquation);
  const std::vector<Wire> out0 = outside(d.doc(), m);
  bool structural = false;
  d.reset(m, structural);
  CHECK(structural);
  CHECK(mathInfo(d.doc(), m)->equation == kMathDefaultEquation);
  CHECK(canon(d.doc(), m) == want);
  CHECK(outside(d.doc(), m) == out0);
}

TEST_CASE("RD.1 reset: a module inside another goes back to what a fresh enclosing module has there") {
  Doc d(TrackKind::Midi);
  const DeviceId ws = d.add("wavetable_synth");
  const Canon want = d.fresh("wavetable_synth");
  // The synth's own Envelope (the one its In → … → Out run ends with): its first Envelope module.
  DeviceId env;
  for (const Device* x : groupMembersDeep(findTrackPtr(d.doc(), d.track)->devices, ws))
    if (x->module == "envelope" && x->group == ws && !env.valid()) env = x->id;
  REQUIRE(env.valid());
  const Canon envWant = canon(d.doc(), env);
  // Its engine's Attack and the envelope data moved.
  DeviceId engine;
  for (const Device* x : groupMembersDeep(findTrackPtr(d.doc(), d.track)->devices, env))
    if (metaDeviceType(*x) == "envelope") engine = x->id;
  REQUIRE(engine.valid());
  d.edit(ops::setMetaParam(d.doc(), engine, "", "envelope", "attack", 0.8));
  CHECK_FALSE(canon(d.doc(), env) == envWant);
  bool structural = true;
  d.reset(env, structural);
  CHECK(canon(d.doc(), env) == envWant);  // (as in the fresh synth, not a lone Envelope's)
  CHECK(canon(d.doc(), ws) == want);
}

TEST_CASE("RD.1 reset: absent on a user's own group and on a block that is no group") {
  Doc d;
  const DeviceId u = d.add("utility");
  const DeviceId gain = test_blocks::member(d.doc(), u, "Gain");
  CHECK_FALSE(ops::canResetModule(d.doc(), gain));
  CHECK_FALSE(ops::resetModule(d.doc(), d.store.ids(), gain).ok());
  // A user's group around the Utility: no definition holds it (the Utility inside still resets).
  const DeviceId mine = d.store.ids().device();
  REQUIRE(d.store.dispatch(Batch{"Group", {AddDevice{d.track, makeGroup(mine), kAppend}, SetDeviceGroup{u, mine}}}).ok());
  CHECK(findDevice(d.doc(), mine).device->module.empty());
  CHECK_FALSE(ops::canResetModule(d.doc(), mine));
  CHECK_FALSE(ops::resetModule(d.doc(), d.store.ids(), mine).ok());
  CHECK(ops::canResetModule(d.doc(), u));
}
