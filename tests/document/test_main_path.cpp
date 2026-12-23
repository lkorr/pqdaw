// TX.all-free (SPEC §15 2026-11-03 "everything is free; the chain is just cables"): a track's main path
// (pq/document/main_path.h), the edit builders that rewire it (insert, move, dissolve, splice, take off), and what the
// lowering makes of the wiring (one rule: a broken path is
// silent, the mixer sums the other wires into it, a track's own signal feeds a block off the path).
#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_imager.h"
#include "pq/document/instrument_groups.h"
#include "pq/document/lower.h"
#include "pq/document/main_path.h"
#include "pq/document/meta.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "../support/blocks.h"

using namespace pq::doc;
using pq::Result;

namespace {

std::string stdlibDir() { return std::string(PQ_TEST_DATA_DIR) + "/../stdlib"; }

const DeviceLibrary& library() {
  static std::unique_ptr<DeviceLibrary> lib = [] {
    auto r = loadDeviceLibrary(stdlibDir());
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

struct Doc {
  DocumentStore store;
  TrackId keys;
  DeviceId inst;
  Doc() {
    keys = edit(ops::createTrack(doc(), store.ids(), TrackKind::Midi, {}, "Keys")).tracks.at(0);
    inst = mainPath(doc(), track(keys)).blocks.at(0)->id;  // the default instrument group
  }
  const Project& doc() const { return *store.current(); }
  const Track& track(TrackId t) const { return *findTrackPtr(doc(), t); }
  // The main path of `t` by block name (a module group's is the module's; signal order) and whether it reaches the mixer.
  std::vector<std::string> path(TrackId t) const {
    std::vector<std::string> v;
    for (const Device* d : mainPath(doc(), track(t)).blocks) v.push_back(d->name.empty() ? d->patch : d->name);
    return v;
  }
  bool complete(TrackId t) const { return mainPath(doc(), track(t)).complete; }
  ops::Edit edit(const Result<ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    const size_t before = store.history().cursor();
    REQUIRE(store.dispatch(e->command).ok());
    CHECK(store.history().cursor() == before + (e->empty() ? 0u : 1u));  // one undo step
    return *e;
  }
  // A built-in module's group preset (GU.11: "utility", "saturator", "vca", "lfo" ...).
  DeviceId add(const char* module, uint32_t slot = kAppend) {
    return edit(ops::addDevice(doc(), store.ids(), keys, std::string(kModuleItemPrefix) + module, DeviceKind::AudioEffect, slot))
        .devices.at(0);
  }
  WireId wire(Wire w) { return edit(ops::connect(doc(), store.ids(), std::move(w))).wires.at(0); }
};

Wire link(DeviceId from, DeviceId to) {
  Wire w;
  w.from = from;
  w.to = to;
  return w;
}
Wire intoMixer(DeviceId from, TrackId t) {
  Wire w;
  w.from = from;
  w.mixer = t;
  return w;
}

LoweredProject lowered(const Project& p) {
  LowerOptions o;
  o.library = &library().library();
  o.devices = &library();
  o.slotOf = [](TrackId) { return 0u; };
  auto r = lower(p, o);
  REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
  return std::move(*r);
}
const pq::graph::Patch& patchOf(const LoweredProject& l, TrackId t) {
  for (size_t i = 0; i < l.trackIds.size(); ++i)
    if (l.trackIds[i] == t) return l.patches[i]->patch;
  FAIL("no such track");
  return l.patches[0]->patch;
}

}  // namespace

TEST_CASE("main path: a new track is wired source → instrument → mixer; the default project's master too") {
  Doc d;
  CHECK(d.path(d.keys) == std::vector<std::string>{"Basic Synth"});
  CHECK(d.complete(d.keys));
  const MainPath p = mainPath(d.doc(), d.track(d.keys));
  REQUIRE(p.links.size() == 2);
  const Wire* in = findWire(d.doc(), p.links[0]);
  const Wire* out = findWire(d.doc(), p.links[1]);
  // IG.1-2: through the instrument group (GU.10: In → Phase Accumulator → Wavetable → Envelope → Out inside it: its
  // inner wires, every one inside the group).
  const DeviceId g0 = d.inst;
  CHECK(isGroupDevice(*findDevice(d.doc(), g0).device));
  CHECK((in->fromNoteSource() && in->noteSource == d.keys && in->to == g0 && in->mainLink()));
  CHECK((out->from == g0 && out->toMixer() && out->mixer == d.keys && out->mainLink()));
  auto inside = [&](DeviceId x) { return x == g0 || groupContains(d.track(d.keys).devices, g0, x); };
  size_t inner = 0;
  for (const Wire& w : wiresOf(d.doc()))
    if (!w.mainLink() || (w.from.valid() && w.to.valid())) {
      ++inner;
      CHECK((inside(w.from) && inside(w.to)));
    }
  CHECK(inner >= 4);
  // Every other kind starts with its source straight into its mixer.
  const TrackId g = d.edit(ops::createTrack(d.doc(), d.store.ids(), TrackKind::Group)).tracks.at(0);
  CHECK(d.path(g).empty());
  CHECK(d.complete(g));
  CHECK(mainPath(d.doc(), *d.doc().master).complete);
  // A list position means nothing: the blocks' order in the track is not the path's.
  const DeviceId u = d.add("utility");
  const DeviceId s = d.add("saturator", 1);  // between the synth and the Utility on the path
  CHECK(d.path(d.keys) == std::vector<std::string>{"Basic Synth", "Saturator", "Utility"});
  CHECK(d.track(d.keys).deviceIndex(s) > d.track(d.keys).deviceIndex(u));  // appended to the set
  CHECK(flowOrder(d.track(d.keys), mainPath(d.doc(), d.track(d.keys))).at(1)->id == s);
  (void)u;
}

TEST_CASE("main path: branches, merges, a broken path, group members, loops") {
  Doc d;
  const DeviceId a = d.add("utility");
  const DeviceId b = d.add("saturator", ops::kOffPath);
  const DeviceId c = d.add("vca", ops::kOffPath);
  CHECK(d.path(d.keys) == std::vector<std::string>{"Basic Synth", "Utility"});
  // A branch: the Utility's main output also into the VCA, the VCA into the mixer — the path keeps its oldest link that
  // reaches the mixer (the Utility's own link into the mixer).
  d.wire(link(a, c));
  d.wire(intoMixer(c, d.keys));
  CHECK(d.path(d.keys) == std::vector<std::string>{"Basic Synth", "Utility"});
  // Its link into the mixer gone: the branch is the path now (it reaches the mixer).
  const MainPath p = mainPath(d.doc(), d.track(d.keys));
  d.edit(ops::deleteWires(d.doc(), std::vector<WireId>{p.links.back()}));
  CHECK(d.path(d.keys) == std::vector<std::string>{"Basic Synth", "Utility", "VCA"});
  CHECK(d.complete(d.keys));
  // Broken: the VCA's link into the mixer gone — the path is what is still on it, and it does not reach the mixer.
  const MainPath q = mainPath(d.doc(), d.track(d.keys));
  d.edit(ops::deleteWires(d.doc(), std::vector<WireId>{q.links.back()}));
  CHECK(d.path(d.keys) == std::vector<std::string>{"Basic Synth", "Utility", "VCA"});
  CHECK_FALSE(d.complete(d.keys));
  // A loop back into a block already on the path is not followed.
  d.wire(link(c, d.inst));
  CHECK(d.path(d.keys) == std::vector<std::string>{"Basic Synth", "Utility", "VCA"});
  // A group's member is never on the path (it is inside its group).
  const DeviceId g = d.edit(ops::addDevice(d.doc(), d.store.ids(), d.keys, std::string(kGroupDevice), DeviceKind::AudioEffect,
                                           ops::kOffPath)).devices.at(0);
  d.wire(intoMixer(c, d.keys));
  REQUIRE(d.complete(d.keys));
  d.edit(ops::setDeviceGroup(d.doc(), d.store.ids(), &library(), b, g));
  d.wire(link(c, b));  // a main link from the path into a member: the member stays off the path
  CHECK(d.path(d.keys) == std::vector<std::string>{"Basic Synth", "Utility", "VCA"});
}

TEST_CASE("main path: insert, move, dissolve, take off, splice — each one undo step, the path stays connected") {
  Doc d;
  const DeviceId u = d.add("utility");
  const DeviceId s = d.add("saturator");
  const DeviceId e = d.add("vca");
  const DeviceId ev = test_blocks::member(d.doc(), e, kVcaValueName);  // the VCA's control
  REQUIRE(ev.valid());
  CHECK(d.path(d.keys) == std::vector<std::string>{"Basic Synth", "Utility", "Saturator", "VCA"});
  // Move (the Device view's reorder): the VCA to slot 1 (counted with it in its old place).
  d.edit(ops::moveOnPath(d.doc(), d.store.ids(), &library(), e, d.keys, 1));
  CHECK(d.path(d.keys) == std::vector<std::string>{"Basic Synth", "VCA", "Utility", "Saturator"});
  CHECK(d.complete(d.keys));
  // Right by one (slot after its right neighbour).
  d.edit(ops::moveOnPath(d.doc(), d.store.ids(), &library(), e, d.keys, 3));
  CHECK(d.path(d.keys) == std::vector<std::string>{"Basic Synth", "Utility", "VCA", "Saturator"});
  // Where it is: no edit.
  CHECK(ops::moveOnPath(d.doc(), d.store.ids(), &library(), e, d.keys, 2)->empty());
  CHECK(ops::moveOnPath(d.doc(), d.store.ids(), &library(), e, d.keys, 3)->empty());
  // Dissolve (the Device view's Delete): it goes, the path closes up; its modulation wire goes with it.
  const DeviceId lfo = d.add("lfo", ops::kOffPath);
  d.edit(ops::connectWire(d.doc(), d.store.ids(), lfo, std::string(kMainPort), ev, std::string(kValueParam)));
  d.edit(ops::dissolveDevices(d.doc(), d.store.ids(), &library(), std::vector<DeviceId>{e}));
  CHECK(d.path(d.keys) == std::vector<std::string>{"Basic Synth", "Utility", "Saturator"});
  CHECK(d.complete(d.keys));
  for (const Wire& w : wiresOf(d.doc())) CHECK((w.from != e && w.to != e && w.from != ev && w.to != ev));
  REQUIRE(d.store.undo());
  CHECK(d.path(d.keys) == std::vector<std::string>{"Basic Synth", "Utility", "VCA", "Saturator"});
  // Take off the path: the block stays (with its other wires), its neighbours are joined.
  d.edit(ops::takeOffPath(d.doc(), d.store.ids(), &library(), std::vector<DeviceId>{u}));
  CHECK(d.path(d.keys) == std::vector<std::string>{"Basic Synth", "VCA", "Saturator"});
  CHECK(findDevice(d.doc(), u).device != nullptr);
  // Insert it back at the end (the free rack's block dropped onto the list).
  d.edit(ops::insertOnPath(d.doc(), d.store.ids(), u, kAppend));
  CHECK(d.path(d.keys) == std::vector<std::string>{"Basic Synth", "VCA", "Saturator", "Utility"});
  // Splice a block off the path into a link of it (the circuit's Shift-drag): the link into the Saturator.
  const DeviceId v = d.add("utility", ops::kOffPath);
  const MainPath p = mainPath(d.doc(), d.track(d.keys));
  d.edit(ops::spliceIntoWire(d.doc(), d.store.ids(), &library(), v, p.links[2]));
  CHECK(d.path(d.keys) == std::vector<std::string>{"Basic Synth", "VCA", "Utility", "Saturator", "Utility"});
  // Splicing a block of the path elsewhere moves it (it leaves its place first).
  const MainPath p2 = mainPath(d.doc(), d.track(d.keys));
  d.edit(ops::spliceIntoWire(d.doc(), d.store.ids(), &library(), s, p2.links[1]));
  CHECK(d.path(d.keys) == std::vector<std::string>{"Basic Synth", "Saturator", "VCA", "Utility", "Utility"});
  CHECK(d.complete(d.keys));
  // Into a modulation wire: the block goes between its ends (off the path).
  const WireId mod = findWire(d.doc(), [&] {
                       for (const Wire& w : wiresOf(d.doc()))
                         if (w.from == lfo) return w.id;
                       return WireId{};
                     }())->id;
  // (GU.4: the VCA module, a group, by its main ports.)
  const DeviceId vca = d.edit(ops::pasteBlocks(d.doc(), d.store.ids(), d.keys, moduleBlocks(ModuleKind::Vca))).devices.at(0);
  REQUIRE(mod.valid());
  d.edit(ops::spliceIntoWire(d.doc(), d.store.ids(), &library(), vca, mod));
  CHECK_FALSE(mainPath(d.doc(), d.track(d.keys)).contains(vca));
  bool lfoToVca = false, vcaToEq = false;
  for (const Wire& w : wiresOf(d.doc())) {
    lfoToVca = lfoToVca || (w.from == lfo && w.port.empty() && w.to == vca && w.param.empty());
    vcaToEq = vcaToEq || (w.from == vca && w.port.empty() && w.to == ev && w.param == kValueParam);
  }
  CHECK(lfoToVca);
  CHECK(vcaToEq);
}

TEST_CASE("main path: canonicalWire writes two main ports as kMainPort, so a hand-drawn cable joins the path") {
  Doc d;
  // (GU.11: two atom blocks; tanh's main ports are its `x` and `out`.)
  const DeviceId t = d.edit(ops::addDevice(d.doc(), d.store.ids(), d.keys, "atom:tanh", DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  const DeviceId u = d.edit(ops::addDevice(d.doc(), d.store.ids(), d.keys, "atom:tanh", DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  Wire w;
  w.from = t;
  w.port = "out";
  w.to = u;
  w.param = "x";
  const Wire c = canonicalWire(d.doc(), w, &library());
  CHECK(c.mainLink());
  Wire p = w;
  p.param = "gain";  // a param stays a param
  CHECK(canonicalWire(d.doc(), p, &library()).param == "gain");
  CHECK(canonicalWire(d.doc(), p, &library()).port.empty());
  CHECK(canonicalWire(d.doc(), w, nullptr).port == "out");  // without the library: as it is
}

TEST_CASE("main path: the lowering — a broken path is silent, the mixer sums the wires into it, a track's own signal "
          "feeds a block off the path, notes cabled into a block off it play it, a mixer takes other tracks' blocks") {
  Doc d;
  const DeviceId u = d.add("utility");
  const LoweredProject full = lowered(d.doc());
  const std::string playing = pq::graph::print(patchOf(full, d.keys));
  // Broken: the Utility's link into the mixer gone — nothing reaches the mixer (its input is a constant 0).
  const MainPath p = mainPath(d.doc(), d.track(d.keys));
  d.edit(ops::deleteWires(d.doc(), std::vector<WireId>{p.links.back()}));
  const LoweredProject broken = lowered(d.doc());
  for (const WireState& s : broken.wires) CHECK(s.status == WireStatus::Lowered);
  CHECK(pq::graph::print(patchOf(broken, d.keys)) != playing);
  // Wired into the mixer again, but from the instrument group directly (the Utility a dead end): the mixer hears it.
  d.wire(intoMixer(d.inst, d.keys));
  const LoweredProject dry = lowered(d.doc());
  for (const WireState& s : dry.wires) CHECK(s.status == WireStatus::Lowered);
  // The Utility back on the path as well: the path's end and the dry wire, summed (two adds into one mixer).
  d.wire(intoMixer(u, d.keys));
  REQUIRE(d.complete(d.keys));
  const LoweredProject both = lowered(d.doc());
  for (const WireState& s : both.wires) CHECK(s.status == WireStatus::Lowered);
  CHECK(pq::graph::print(patchOf(both, d.keys)) != playing);
  // A group track's own signal into a block off its path: lowered (the block reads the sum).
  const TrackId g = d.edit(ops::createTrack(d.doc(), d.store.ids(), TrackKind::Group)).tracks.at(0);
  const DeviceId side = d.edit(ops::addDevice(d.doc(), d.store.ids(), g, std::string(kModuleItemPrefix) + "utility",
                                              DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  Wire src;
  src.noteSource = g;
  src.to = side;
  const WireId sw = d.wire(src);
  Wire back = intoMixer(side, g);
  const WireId bw = d.wire(back);
  const LoweredProject gl = lowered(d.doc());
  for (const WireState& s : gl.wires)
    if (s.id == sw || s.id == bw) CHECK(s.status == WireStatus::Lowered);
  // A MIDI track's notes into a block off its path (TX.all-free-fix1; before it, Inactive: the notes reached a block only
  // along the path): lowered — the Wavetable's phase reads the note's phase (GU.4: was a Phase accumulator's Hz).
  const DeviceId pa = d.edit(ops::addMetaDevice(d.doc(), d.store.ids(), d.keys, "wavetable", ops::kOffPath)).devices.at(0);
  Wire notes;
  notes.noteSource = d.keys;
  notes.to = pa;
  const WireId nw = d.wire(notes);
  for (const WireState& s : lowered(d.doc()).wires)
    if (s.id == nw) CHECK(s.status == WireStatus::Lowered);
  // TX.all-free-fix1: a mixer takes another track's block too (a send-like route; before fix1 it was refused).
  Wire cross = intoMixer(u, g);
  auto crossEdit = ops::connect(d.doc(), d.store.ids(), cross);
  const bool made = crossEdit.ok() && d.store.dispatch(crossEdit->command).ok();
  CHECK(made);
  for (const WireState& s : lowered(d.doc()).wires)
    if (s.id == crossEdit->wires.at(0)) CHECK(s.status == WireStatus::Lowered);
}

// BR.K (bug 2026-11-28_00-43-14): a block crossing a group's boundary keeps its signal path through the group's ports.
// A Sampler right before the default instrument joins it at its head (the group's In feeds it, it feeds what the In
// fed); taken out again it plays before the group — the notes into it, its audio into the group (an audio group now,
// derived from what reaches it), the group's In into what it fed (its Phase Accumulator). The Envelope at the group's tail leaves after it and
// joins back at the tail. Each the exact inverse of the other; one undo step each.
TEST_CASE("BR.K into / out of a group at its head or tail: the wires go through the group's ports") {
  Doc d;
  auto has = [&](DeviceId from, std::string_view port, DeviceId to, std::string_view param) {
    const WireList& ws = wiresOf(d.doc());
    return std::any_of(ws.begin(), ws.end(), [&](const Wire& w) {
      return !w.fromNoteSource() && w.from == from && w.port == port && !w.toMixer() && w.to == to && w.param == param;
    });
  };
  auto notesInto = [&](DeviceId to) {
    const WireList& ws = wiresOf(d.doc());
    return std::count_if(ws.begin(), ws.end(), [&](const Wire& w) { return w.fromNoteSource() && !w.toMixer() && w.to == to; });
  };
  auto direct = [&](DeviceId g, const char* name) {
    for (const DevicePtr& x : d.track(d.keys).devices)
      if (x->group == g && x->name == name) return x->id;
    return DeviceId{};
  };
  // In → Phase Accumulator → Wavetable → Envelope → Out: `head` what the In feeds.
  DeviceId head;
  std::string in;  // the input of it the In feeds
  for (const Wire& w : wiresOf(d.doc()))
    if (!w.fromNoteSource() && w.from == d.inst && w.port == kGroupInPort && !w.toMixer()) head = w.to, in = w.param;
  const DeviceId env = direct(d.inst, "Envelope");
  REQUIRE(head.valid());
  REQUIRE(env.valid());
  REQUIRE(has(d.inst, kGroupInPort, head, in));
  REQUIRE(has(env, kMainPort, d.inst, kGroupOutPort));
  // The Sampler at the notes, before the instrument.
  // (Off the path, then spliced in at slot 0: an instrument added at the notes would replace the default one.)
  const DeviceId smp = d.edit(ops::addDevice(d.doc(), d.store.ids(), d.keys, std::string(kModuleItemPrefix) + "sampler",
                                             DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  d.edit(ops::insertOnPath(d.doc(), d.store.ids(), smp, 0));
  CHECK(d.path(d.keys) == std::vector<std::string>{"Sampler", "Basic Synth"});
  CHECK(isInstrumentGroup(d.doc(), smp));
  CHECK_FALSE(isInstrumentGroup(d.doc(), d.inst));
  // Into the group: at its head (the bug's shot 1).
  d.edit(ops::setDeviceGroup(d.doc(), d.store.ids(), &library(), smp, d.inst));
  CHECK(findDevice(d.doc(), smp).device->group == d.inst);
  CHECK(notesInto(d.inst) == 1);
  CHECK(notesInto(smp) == 0);
  CHECK(has(d.inst, kGroupInPort, smp, kMainPort));
  CHECK(has(smp, kMainPort, head, in));
  CHECK_FALSE(has(d.inst, kGroupInPort, head, in));
  CHECK(d.path(d.keys) == std::vector<std::string>{"Basic Synth"});
  CHECK(isInstrumentGroup(d.doc(), d.inst));
  // Take Out of Group (the bug: the wires crossed into the Wavetable's ports): it plays before the group again.
  d.edit(ops::setDeviceGroup(d.doc(), d.store.ids(), &library(), smp, {}));
  CHECK_FALSE(findDevice(d.doc(), smp).device->group.valid());
  CHECK(notesInto(smp) == 1);
  CHECK(notesInto(d.inst) == 0);
  CHECK(has(smp, kMainPort, d.inst, kMainPort));
  CHECK(has(d.inst, kGroupInPort, head, in));
  CHECK_FALSE(has(smp, kMainPort, head, in));
  CHECK_FALSE(has(d.inst, kGroupInPort, smp, kMainPort));
  CHECK(d.path(d.keys) == std::vector<std::string>{"Sampler", "Basic Synth"});
  CHECK(d.complete(d.keys));
  CHECK(isInstrumentGroup(d.doc(), smp));
  CHECK_FALSE(isInstrumentGroup(d.doc(), d.inst));  // its input is audio now: an audio group
  // The tail: the Envelope out plays after the group, and back in at the tail. `pre`: what feeds it (the Wavetable).
  DeviceId pre;
  for (const Wire& w : wiresOf(d.doc()))
    if (!w.fromNoteSource() && !w.toMixer() && w.to == env && w.param.empty()) pre = w.from;
  REQUIRE(pre.valid());
  d.edit(ops::setDeviceGroup(d.doc(), d.store.ids(), &library(), env, {}));
  CHECK(has(pre, kMainPort, d.inst, kGroupOutPort));
  CHECK(has(d.inst, kMainPort, env, kMainPort));
  CHECK_FALSE(has(env, kMainPort, d.inst, kGroupOutPort));
  CHECK(d.path(d.keys) == std::vector<std::string>{"Sampler", "Basic Synth", "Envelope"});
  CHECK(d.complete(d.keys));
  d.edit(ops::setDeviceGroup(d.doc(), d.store.ids(), &library(), env, d.inst));
  CHECK(has(pre, kMainPort, env, kMainPort));
  CHECK(has(env, kMainPort, d.inst, kGroupOutPort));
  CHECK_FALSE(has(pre, kMainPort, d.inst, kGroupOutPort));
  CHECK(d.path(d.keys) == std::vector<std::string>{"Sampler", "Basic Synth"});
  CHECK(d.complete(d.keys));
  // Every wire lowers (or is inactive): none left crossing into a port it cannot reach.
  for (const WireState& s : lowered(d.doc()).wires) CHECK((s.status == WireStatus::Lowered || s.status == WireStatus::Inactive));
}


// AQ.13: a block dropped on another track. A member of a group could not go: its group stays, and a block and its group are
// on one track.
TEST_CASE("AQ.13: blocks to another track: a member leaves its group first, a group takes its members, a selection goes as one step") {
  Doc d;
  auto direct = [&](const char* name) {
    for (const DevicePtr& x : d.track(d.keys).devices)
      if (x->group == d.inst && x->name == name) return x->id;
    return DeviceId{};
  };
  auto trackOf = [&](DeviceId x) { return findDevice(d.doc(), x).track->id; };
  auto linked = [&](DeviceId from, DeviceId to, std::string_view param) {
    const WireList& ws = wiresOf(d.doc());
    return std::any_of(ws.begin(), ws.end(), [&](const Wire& w) { return !w.fromNoteSource() && !w.toMixer() && w.from == from && w.to == to && w.param == param; });
  };
  auto sound = [&] {
    for (const WireState& s : lowered(d.doc()).wires) CHECK((s.status == WireStatus::Lowered || s.status == WireStatus::Inactive));
  };
  const TrackId bass = d.edit(ops::createTrack(d.doc(), d.store.ids(), TrackKind::Midi, {}, "Bass")).tracks.at(0);
  const DeviceId env = direct("Envelope"), wave = direct("Wavetable");
  REQUIRE((env.valid() && wave.valid()));
  REQUIRE(linked(env, d.inst, kGroupOutPort));
  const Snapshot start = d.store.current();
  // The group's last block: what fed it feeds the group's output, and it is on the other track, off its path, in no group.
  CHECK(d.edit(ops::moveDevicesToTrack(d.doc(), d.store.ids(), &library(), std::array{env}, bass)).devices == std::vector{env});
  CHECK(trackOf(env) == bass);
  CHECK_FALSE(findDevice(d.doc(), env).device->group.valid());
  CHECK_FALSE(mainPath(d.doc(), d.track(bass)).contains(env));
  CHECK(linked(wave, d.inst, kGroupOutPort));
  CHECK(d.complete(d.keys));
  sound();
  REQUIRE(d.store.undo());  // (one step)
  CHECK(d.store.current() == start);
  // Two members together.
  d.edit(ops::moveDevicesToTrack(d.doc(), d.store.ids(), &library(), std::array{wave, env}, bass));
  CHECK((trackOf(env) == bass && trackOf(wave) == bass));
  sound();
  REQUIRE(d.store.undo());
  CHECK(d.store.current() == start);
  // The group with one of its members picked too: both go, the member still in it.
  const size_t inside = d.track(d.keys).devices.size();
  CHECK(d.edit(ops::moveDevicesToTrack(d.doc(), d.store.ids(), &library(), std::array{d.inst, env}, bass)).devices == std::vector{d.inst});
  CHECK((trackOf(d.inst) == bass && trackOf(env) == bass && trackOf(wave) == bass));
  CHECK(findDevice(d.doc(), env).device->group == d.inst);
  CHECK(d.track(d.keys).devices.size() < inside);
  sound();
  // On that track already: nothing to do.
  const auto none = ops::moveDevicesToTrack(d.doc(), d.store.ids(), &library(), std::array{d.inst}, bass);
  REQUIRE(none.ok());
  CHECK(none->empty());
}

// BR.L (bug 2026-11-21_12-16-20: "this patch explodes when the delay line is inside the instrument group rather than
// outside of it"): a VCA after the instrument with a Delay Tap looped through it (VCA → Delay → VCA), both dropped into
// the instrument group together. Before the fix each went in on its own: the first one's path neighbours were joined
// round it — the loop partner's output onto its own input (DLY → DLY, or VCA → VCA in the report's build), a feedback wire
// nothing had — and the pair ended off the voices' path. Now the selection joins the group at its tail as one unit
// (Envelope → VCA → Out, the loop kept), and no block is ever wired onto itself.
TEST_CASE("BR.L a VCA ↔ Delay Tap loop dropped into the instrument together joins its tail; no self-wire is made") {
  auto has = [](const Project& p, DeviceId from, std::string_view port, DeviceId to, std::string_view param) {
    const WireList& ws = wiresOf(p);
    return std::any_of(ws.begin(), ws.end(), [&](const Wire& w) {
      return !w.fromNoteSource() && w.from == from && w.port == port && !w.toMixer() && w.to == to && w.param == param;
    });
  };
  auto selfWires = [](const Project& p) {
    const WireList& ws = wiresOf(p);
    return std::count_if(ws.begin(), ws.end(), [](const Wire& w) { return !w.fromNoteSource() && !w.toMixer() && w.from == w.to; });
  };
  for (const bool vcaFirst : {true, false}) {
    CAPTURE(vcaFirst);
    Doc d;
    const DeviceId vca = d.add("vca");  // Keys: Basic Synth → VCA → mixer
    const DeviceId dl = d.edit(ops::addDevice(d.doc(), d.store.ids(), d.keys, std::string(kModuleItemPrefix) + "delay_tap",
                                              DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
    d.wire(link(vca, dl));
    d.wire(link(dl, vca));
    REQUIRE(d.path(d.keys) == std::vector<std::string>{"Basic Synth", "VCA"});
    DeviceId env;  // what feeds the group's Out (the Envelope)
    for (const Wire& w : wiresOf(d.doc()))
      if (!w.toMixer() && w.to == d.inst && w.param == kGroupOutPort) env = w.from;
    REQUIRE(env.valid());
    const std::vector<DeviceId> sel = vcaFirst ? std::vector<DeviceId>{vca, dl} : std::vector<DeviceId>{dl, vca};
    d.edit(ops::setDevicesGroup(d.doc(), d.store.ids(), &library(), sel, d.inst));
    const Project& p = d.doc();
    CHECK(findDevice(p, vca).device->group == d.inst);
    CHECK(findDevice(p, dl).device->group == d.inst);
    CHECK(has(p, env, kMainPort, vca, kMainPort));
    CHECK(has(p, vca, kMainPort, d.inst, kGroupOutPort));
    CHECK_FALSE(has(p, env, kMainPort, d.inst, kGroupOutPort));
    CHECK(has(p, vca, kMainPort, dl, kMainPort));
    CHECK(has(p, dl, kMainPort, vca, kMainPort));
    CHECK(selfWires(p) == 0);
    CHECK(d.path(d.keys) == std::vector<std::string>{"Basic Synth"});
    CHECK(d.complete(d.keys));
  }
  // Where the selection cannot join as a unit (the instrument also plays straight to the mixer: g's output has two
  // readers), each goes in on its own: their loop is put back and still no block is wired onto itself.
  for (const bool vcaFirst : {true, false}) {
    CAPTURE(vcaFirst);
    Doc d;
    const DeviceId vca = d.add("vca");
    const DeviceId dl = d.edit(ops::addDevice(d.doc(), d.store.ids(), d.keys, std::string(kModuleItemPrefix) + "delay_tap",
                                              DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
    d.wire(link(vca, dl));
    d.wire(link(dl, vca));
    d.wire(intoMixer(d.inst, d.keys));
    const std::vector<DeviceId> sel = vcaFirst ? std::vector<DeviceId>{vca, dl} : std::vector<DeviceId>{dl, vca};
    d.edit(ops::setDevicesGroup(d.doc(), d.store.ids(), &library(), sel, d.inst));
    CHECK(findDevice(d.doc(), vca).device->group == d.inst);
    CHECK(findDevice(d.doc(), dl).device->group == d.inst);
    CHECK(has(d.doc(), vca, kMainPort, dl, kMainPort));
    CHECK(has(d.doc(), dl, kMainPort, vca, kMainPort));
    CHECK(selfWires(d.doc()) == 0);
  }
  // Taking a block of such a loop off the path joins its neighbours but not its partner onto itself.
  {
    Doc d;
    const DeviceId vca = d.add("vca");
    const DeviceId dl = d.edit(ops::addDevice(d.doc(), d.store.ids(), d.keys, std::string(kModuleItemPrefix) + "delay_tap",
                                              DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
    d.wire(link(vca, dl));
    d.wire(link(dl, vca));
    const DeviceId one[] = {vca};
    d.edit(ops::takeOffPath(d.doc(), d.store.ids(), &library(), one));
    CHECK(selfWires(d.doc()) == 0);
    CHECK(d.path(d.keys) == std::vector<std::string>{"Basic Synth"});
    CHECK(d.complete(d.keys));
  }
}

// AQ.6: the walk indexes a track's groups once instead of searching the list per device and level (34 ms a call on a
// saved project); this is the rule, said the slow way.
TEST_CASE("instrument groups (AQ.6): of nested groups the outermost one fed notes is the instrument, what is in it at any depth runs in it") {
  std::mt19937 rng(11);
  const auto pick = [&](size_t n) { return static_cast<size_t>(rng() % n); };
  uint32_t instruments = 0, members = 0, nested = 0;
  for (int round = 0; round < 300; ++round) {
    CAPTURE(round);
    Project p;
    uint32_t id = 1;
    auto t = std::make_shared<Track>(makeTrack(TrackId{id++}, TrackKind::Midi, "Keys"));
    auto wires = std::make_shared<WireList>();
    std::vector<std::pair<uint32_t, uint32_t>> groups;  // id, depth
    for (size_t i = 0, n = 2 + pick(24); i < n; ++i) {
      Device d;
      d.id = DeviceId{id++};
      d.patch = pick(3) != 0 ? std::string(kGroupDevice) : "meta:wavetable";
      d.active = pick(9) != 0;
      uint32_t depth = 0;
      if (!groups.empty() && pick(4) != 0) {
        const auto [g, above] = groups[pick(groups.size())];
        if (above + 1 < kMaxGroupDepth) d.group = DeviceId{g}, depth = above + 1;
      }
      if (isGroupDevice(d)) {
        groups.emplace_back(d.id.value, depth);
        if (pick(3) == 0) {
          Wire w;
          w.id = WireId{1000 + d.id.value};
          w.noteSource = t->id;
          w.to = d.id;
          wires->push_back(w);
        }
      }
      t->devices.push_back(std::make_shared<const Device>(std::move(d)));
    }
    std::shuffle(t->devices.begin(), t->devices.end(), rng);  // (a member may be listed before its group)
    p.tracks = {t};
    p.wires = wires;
    const auto group = [&](const Device& d) -> const Device* {
      const int32_t i = d.group.valid() ? t->deviceIndex(d.group) : -1;
      return i >= 0 ? t->devices[static_cast<size_t>(i)].get() : nullptr;
    };
    const std::function<bool(const Device&)> instrument = [&](const Device& d) {
      if (!isGroupDevice(d) || !d.active) return false;
      if (std::none_of(wires->begin(), wires->end(), [&](const Wire& w) { return w.to == d.id; })) return false;
      for (const Device* g = group(d); g != nullptr; g = group(*g))
        if (!g->active || instrument(*g)) return false;
      return true;
    };
    const VoiceContexts vc = voiceContexts(p);
    for (const DevicePtr& d : t->devices) {
      CAPTURE(d->id.value);
      CHECK((vc.blockOf(d->id) != nullptr) == instrument(*d));
      const Device* in = nullptr;
      for (const Device* g = group(*d); g != nullptr; g = group(*g))
        if (instrument(*g)) in = g;
      const VoiceContext* m = vc.memberOf(d->id);
      CHECK((m != nullptr ? m->block : nullptr) == in);
      instruments += instrument(*d) ? 1 : 0;
      nested += instrument(*d) && d->group.valid() ? 1 : 0;
      members += in != nullptr ? 1 : 0;
    }
  }
  CHECK(instruments > 300);
  CHECK(nested > 50);
  CHECK(members > 500);
}
