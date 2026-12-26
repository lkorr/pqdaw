// TX.all-free (SPEC §15 2026-11-03 "everything is free; the chain is just cables"): a track's main path
// (pq/document/main_path.h), the edit builders that rewire it (insert, move, dissolve, splice, take off), and what the
// lowering makes of the wiring (one rule: a broken path is
// silent, the mixer sums the other wires into it, a track's own signal feeds a block off the path).
#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_imager.h"
#include "pq/document/note_devices.h"
#include "pq/document/racks.h"
#include "pq/document/instrument_groups.h"
#include "pq/document/lower.h"
#include "pq/document/main_path.h"
#include "pq/document/meta.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "pq/document/wire_depth.h"
#include "../../src/document/src/edit_paths.h"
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

TEST_CASE("VS.27 main path: the blocks in no group, as Track::deviceIndex says it, without a search for each") {
  const auto device = [](uint32_t id, uint32_t group) {
    auto d = std::make_shared<Device>();
    d->id = DeviceId{id}, d->group = DeviceId{group};
    return d;
  };
  const auto ids = [](const std::vector<const Device*>& of) {
    std::vector<uint32_t> out;
    for (const Device* d : of) out.push_back(d->id.value);
    return out;
  };
  Track t;
  CHECK(topLevelBlocks(t).empty());
  t.devices = {device(7, 0), device(3, 0)};
  CHECK(ids(topLevelBlocks(t)) == std::vector<uint32_t>{7, 3});
  // A member before its group, a group in a group, a member of a group that is on no such track (it is drawn by itself).
  t.devices = {device(12, 40), device(7, 0), device(40, 0), device(5, 41), device(41, 40), device(9, 99), device(3, 0), device(6, 41)};
  CHECK(ids(topLevelBlocks(t)) == std::vector<uint32_t>{7, 40, 9, 3});

  std::mt19937 random{27};
  for (int round = 0; round < 50; ++round) {
    const uint32_t n = 1 + random() % 60;
    t.devices.clear();
    for (uint32_t i = 0; i < n; ++i) t.devices.push_back(device(i + 1, random() % 3 == 0 ? 0 : 1 + random() % (n + n / 4)));
    std::shuffle(t.devices.begin(), t.devices.end(), random);
    std::vector<uint32_t> one;
    for (const DevicePtr& d : t.devices)
      if (!d->group.valid() || t.deviceIndex(d->group) < 0) one.push_back(d->id.value);
    const uint64_t from = deviceIndexSteps();
    CHECK(ids(topLevelBlocks(t)) == one);
    CHECK(deviceIndexSteps() == from);
  }
  // What is counted.
  t.devices = {device(7, 0), device(3, 0), device(4, 0), device(8, 0)};
  uint64_t from = deviceIndexSteps();
  CHECK(t.deviceIndex(DeviceId{4}) == 2);
  CHECK(deviceIndexSteps() == from + 3);
  from = deviceIndexSteps();
  CHECK(t.deviceIndex(DeviceId{5}) == -1);
  CHECK(deviceIndexSteps() == from + 4);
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

// CD.1: blocks put down in the signal path (ops::placeInSeries).
namespace {

// Every cable as "from.port>to.param" (blocks by the names given; src / mix: a track's source and mixer), sorted.
std::vector<std::string> cables(const Project& p, std::initializer_list<std::pair<DeviceId, const char*>> names) {
  auto name = [&](DeviceId d) {
    for (const auto& [id, n] : names)
      if (id == d) return std::string(n);
    return std::string();
  };
  std::vector<std::string> v;
  for (const Wire& w : wiresOf(p)) {
    std::string a = w.fromNoteSource() ? "src" : name(w.from), b = w.toMixer() ? "mix" : name(w.to);
    if (a.empty() || b.empty() || (a == "src" && b == "mix")) continue;  // a cable of something the test does not name
    if (!w.port.empty()) a += "." + w.port;
    if (!w.param.empty()) b += "." + w.param;
    v.push_back(a + ">" + b);
  }
  std::sort(v.begin(), v.end());
  return v;
}
using Cables = std::vector<std::string>;

ops::SeriesPlace before(DeviceId b) {
  ops::SeriesPlace at;
  at.kind = ops::SeriesPlace::Kind::Before;
  at.block = b;
  return at;
}
ops::SeriesPlace after(DeviceId b) {
  ops::SeriesPlace at = before(b);
  at.kind = ops::SeriesPlace::Kind::After;
  return at;
}
ops::SeriesPlace into(WireId w, bool guessed = false) {
  ops::SeriesPlace at;
  at.wire = w;
  at.guessed = guessed;
  return at;
}
Result<ops::Edit> put(Doc& d, std::vector<DeviceId> blocks, const ops::SeriesPlace& at) {
  return ops::placeInSeries(d.doc(), d.store.ids(), &library(), blocks, at);
}
DeviceId tanhBlock(Doc& d, TrackId t = {}) {
  return d.edit(ops::addDevice(d.doc(), d.store.ids(), t.valid() ? t : d.keys, "atom:tanh", DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
}
WireId between(const Project& p, DeviceId from, DeviceId to) {
  for (const Wire& w : wiresOf(p))
    if (w.from == from && w.to == to && !w.toMixer()) return w.id;
  FAIL("no such cable");
  return {};
}

}  // namespace

TEST_CASE("CD.1: a block goes before or after another: the path closes behind it and opens there, one undo step") {
  Doc d;
  const DeviceId u = d.add("utility"), s = d.add("saturator"), v = d.add("vca");
  using Names = std::vector<std::string>;
  REQUIRE(d.path(d.keys) == Names{"Basic Synth", "Utility", "Saturator", "VCA"});
  d.edit(put(d, {v}, before(u)));
  CHECK(d.path(d.keys) == Names{"Basic Synth", "VCA", "Utility", "Saturator"});
  d.edit(put(d, {v}, after(u)));
  CHECK(d.path(d.keys) == Names{"Basic Synth", "Utility", "VCA", "Saturator"});
  d.edit(put(d, {u}, after(s)));
  CHECK(d.path(d.keys) == Names{"Basic Synth", "VCA", "Saturator", "Utility"});
  // Before the mixer: the end of the path.
  ops::SeriesPlace mix;
  mix.kind = ops::SeriesPlace::Kind::Before;
  mix.mixer = d.keys;
  d.edit(put(d, {v}, mix));
  CHECK(d.path(d.keys) == Names{"Basic Synth", "Saturator", "Utility", "VCA"});
  CHECK(d.complete(d.keys));
  // Nothing else is wired to them: one cable in, one out, each.
  CHECK(cables(d.doc(), {{d.inst, "i"}, {u, "u"}, {s, "s"}, {v, "v"}}) == Cables{"i>s", "s>u", "src>i", "u>v", "v>mix"});
  // Where they are already: no edit.
  CHECK(put(d, {v}, mix)->empty());
  CHECK(put(d, {u}, after(s))->empty());
  CHECK(put(d, {s}, before(u))->empty());
  // Itself, after a mixer: refused.
  CHECK_FALSE(put(d, {u}, after(u)).ok());
  mix.kind = ops::SeriesPlace::Kind::After;
  CHECK_FALSE(put(d, {u}, mix).ok());
}

TEST_CASE("CD.1: before a block takes over every cable into it, after it every cable out of it") {
  Doc d;
  const DeviceId a = tanhBlock(d), b = tanhBlock(d), m = tanhBlock(d), x = tanhBlock(d), y = tanhBlock(d), n = tanhBlock(d);
  for (const auto& [f, t] : {std::pair{a, m}, {b, m}, {m, x}, {m, y}}) d.wire(link(f, t));
  auto now = [&] { return cables(d.doc(), {{a, "a"}, {b, "b"}, {m, "m"}, {x, "x"}, {y, "y"}, {n, "n"}}); };
  REQUIRE(now() == Cables{"a>m", "b>m", "m>x", "m>y"});
  d.edit(put(d, {n}, before(m)));
  CHECK(now() == Cables{"a>n", "b>n", "m>x", "m>y", "n>m"});
  d.edit(put(d, {n}, after(m)));
  CHECK(now() == Cables{"a>m", "b>m", "m>n", "n>x", "n>y"});
  // Beside an end nothing is wired to: only the cable between the two.
  const DeviceId l = tanhBlock(d);
  d.edit(put(d, {n}, before(l)));
  CHECK(now() == Cables{"a>m", "b>m", "m>x", "m>y"});
  CHECK(between(d.doc(), n, l).valid());
}

TEST_CASE("CD.1: a block of a group's circuit moves within it, out of it and into it: no cable of its old place stays") {
  Doc d;
  const DeviceId u = d.add("utility");
  const DeviceId a = tanhBlock(d), b = tanhBlock(d), c = tanhBlock(d);
  d.edit(put(d, {a}, after(u)));
  d.edit(put(d, {b}, after(a)));
  d.edit(put(d, {c}, after(b)));
  const DeviceId g = d.edit(ops::groupInCircuit(d.store.current(), d.store.ids(), library(), std::vector<DeviceId>{a, b, c})).devices.at(0);
  auto now = [&] { return cables(d.doc(), {{d.inst, "i"}, {u, "u"}, {a, "a"}, {b, "b"}, {c, "c"}, {g, "g"}}); };
  const std::string in = "g." + std::string(kGroupInPort), out = "g." + std::string(kGroupOutPort);
  auto plain = [&] {  // (Ctrl+G's chain links name the ports: written as main ports here)
    Cables v = now();
    for (std::string& s : v)
      for (const char* p : {".out", ".x"})
        for (size_t at = s.find(p); at != std::string::npos; at = s.find(p))
          if (const size_t after = at + std::string(p).size(); after == s.size() || s[after] == '>') s.erase(at, after - at);
          else break;
    std::sort(v.begin(), v.end());
    return v;
  };
  auto sorted = [](Cables v) {
    std::sort(v.begin(), v.end());
    return v;
  };
  REQUIRE(plain() == sorted({"src>i", "i>u", "u>g", in + ">a", "a>b", "b>c", "c>" + out, "g>mix"}));
  // Reordered inside, by a block's side and by a cable (the leftover cables: b fed c and a fed b still).
  d.edit(put(d, {c}, before(a)));
  CHECK(plain() == sorted({"src>i", "i>u", "u>g", in + ">c", "c>a", "a>b", "b>" + out, "g>mix"}));
  d.edit(ops::spliceIntoWire(d.doc(), d.store.ids(), &library(), c, between(d.doc(), a, b)));
  CHECK(plain() == sorted({"src>i", "i>u", "u>g", in + ">a", "a>c", "c>b", "b>" + out, "g>mix"}));
  // Out of the group, onto the path; and a block of the path into the group.
  d.edit(put(d, {c}, before(g)));
  CHECK(plain() == sorted({"src>i", "i>u", "u>c", "c>g", in + ">a", "a>b", "b>" + out, "g>mix"}));
  CHECK_FALSE(findDevice(d.doc(), c).device->group.valid());
  d.edit(put(d, {u}, into(between(d.doc(), a, b))));
  CHECK(plain() == sorted({"src>i", "i>c", "c>g", in + ">a", "a>u", "u>b", "b>" + out, "g>mix"}));
  CHECK(findDevice(d.doc(), u).device->group == g);
  // A group does not go into itself.
  CHECK_FALSE(put(d, {g}, after(a)).ok());
  CHECK_FALSE(put(d, {g}, into(between(d.doc(), a, u))).ok());
}

TEST_CASE("CD.1: a cable keeps its depth, polarity and reducer through a block put into it and out of it again") {
  Doc d;
  const DeviceId e = d.add("vca");
  const DeviceId ev = test_blocks::member(d.doc(), e, kVcaValueName);
  const DeviceId lfo = d.add("lfo", ops::kOffPath);
  const DeviceId x = tanhBlock(d);
  const WireId mod = d.edit(ops::connectWire(d.doc(), d.store.ids(), lfo, std::string(kMainPort), ev, std::string(kValueParam))).wires.at(0);
  REQUIRE(d.store.dispatch(SetWireLaw{mod, WireLaw::Depth, -0.3, true}).ok());
  auto kept = [&](const Wire& c) { return c.depth() && c.amount == doctest::Approx(-0.3) && c.bipolar; };
  REQUIRE(kept(*findWire(d.doc(), mod)));
  d.edit(put(d, {x}, into(mod)));
  CHECK(findWire(d.doc(), mod) == nullptr);
  const Wire in = *findWire(d.doc(), between(d.doc(), lfo, x));
  CHECK(in.mainLink());
  CHECK(in.raw());
  CHECK(kept(*findWire(d.doc(), between(d.doc(), x, ev))));
  // Away again (onto the path): the LFO reaches the value as it did.
  d.edit(put(d, {x}, after(e)));
  CHECK(kept(*findWire(d.doc(), between(d.doc(), lfo, ev))));
  CHECK(cables(d.doc(), {{x, "x"}, {e, "e"}}) == Cables{"e>x", "x>mix"});
}

TEST_CASE("CD.1: several blocks go as one by the one input and the one output they have together") {
  Doc d;
  const DeviceId u = d.add("utility"), s = d.add("saturator"), v = d.add("vca");
  const DeviceId lfo = d.add("lfo", ops::kOffPath);
  const DeviceId sv = test_blocks::member(d.doc(), v, kVcaValueName);
  d.edit(ops::connectWire(d.doc(), d.store.ids(), lfo, std::string(kMainPort), sv, std::string(kValueParam)));
  auto ends = [&](std::vector<DeviceId> b) { return ops::seriesEnds(d.doc(), &library(), b); };
  REQUIRE(ends({s, v}).has_value());
  CHECK(ends({v, s})->in == s);
  CHECK(ends({v, s})->out == v);
  CHECK(ends({s, sv, v})->out == v);  // a block inside another of them comes with it
  CHECK(ends({u})->in == u);
  CHECK_FALSE(ends({lfo}).has_value());   // no input to process
  CHECK_FALSE(ends({u, v}).has_value());  // two loose blocks: which goes first is not said
  CHECK_FALSE(ends({}).has_value());
  auto now = [&] { return cables(d.doc(), {{d.inst, "i"}, {u, "u"}, {s, "s"}, {v, "v"}, {lfo, "l"}}); };
  d.edit(put(d, {v, s}, before(u)));
  CHECK(now() == Cables{"i>s", "s>v", "src>i", "u>mix", "v>u"});
  CHECK(between(d.doc(), lfo, sv).valid());  // what modulates one of them stays on it
  // Into another group, with the cable between them.
  const DeviceId a = tanhBlock(d);
  d.edit(put(d, {a}, after(u)));
  const DeviceId g = d.edit(ops::groupInCircuit(d.store.current(), d.store.ids(), library(), std::vector<DeviceId>{a})).devices.at(0);
  d.edit(put(d, {s, v}, before(a)));
  CHECK(findDevice(d.doc(), s).device->group == g);
  CHECK(findDevice(d.doc(), v).device->group == g);
  CHECK(now() == Cables{"i>u", "s>v", "src>i"});
  CHECK(between(d.doc(), g, s).valid());
  CHECK(between(d.doc(), v, a).valid());
  CHECK(between(d.doc(), u, g).valid());
}

TEST_CASE("CD.1: the cables of the rest of the song cost a move no search of it (a drag in a large one took seconds a step)") {
  Doc d;
  (void)d.add("saturator");
  const DeviceId a = d.add("utility"), g = d.edit(ops::pasteBlocks(d.doc(), d.store.ids(), d.keys, moduleBlocks(ModuleKind::Vca))).devices.at(0);
  const DeviceId first = mainPath(d.doc(), d.track(d.keys)).blocks.at(0)->id;
  const auto searches = [&](std::vector<DeviceId> blocks) {
    const uint64_t from = deviceSearches();
    REQUIRE(put(d, std::move(blocks), after(first)).ok());
    return deviceSearches() - from;
  };
  const uint64_t alone[2] = {searches({a}), searches({g})};  // (a block; a group with what is in it)
  const size_t cables = wiresOf(d.doc()).size();
  const TrackId other = d.edit(ops::createTrack(d.doc(), d.store.ids(), TrackKind::Midi, {}, "Other")).tracks.at(0);
  for (int i = 0; i < 60; ++i) (void)d.edit(ops::addDevice(d.doc(), d.store.ids(), other, "atom:tanh", DeviceKind::AudioEffect));
  REQUIRE(wiresOf(d.doc()).size() >= cables + 60);
  CHECK(searches({a}) <= alone[0] + 10);
  CHECK(searches({g}) <= alone[1] + 10);
}

TEST_CASE("CD.1: a block goes to another track with the place it is put; the one it left closes") {
  Doc d;
  const TrackId bass = d.edit(ops::createTrack(d.doc(), d.store.ids(), TrackKind::Midi, {}, "Bass")).tracks.at(0);
  const TrackId audio = d.edit(ops::createTrack(d.doc(), d.store.ids(), TrackKind::Audio, {}, "Vox")).tracks.at(0);
  const DeviceId u = d.add("utility"), s = d.add("saturator");
  ops::SeriesPlace mix;
  mix.kind = ops::SeriesPlace::Kind::Before;
  mix.mixer = bass;
  d.edit(put(d, {u}, mix));
  CHECK(d.path(d.keys) == std::vector<std::string>{"Basic Synth", "Saturator"});
  CHECK(d.path(bass) == std::vector<std::string>{"Basic Synth", "Utility"});
  CHECK(d.complete(d.keys));
  CHECK(d.complete(bass));
  d.edit(put(d, {s}, after(u)));
  CHECK(d.path(bass) == std::vector<std::string>{"Basic Synth", "Utility", "Saturator"});
  // The instrument stays where notes are.
  mix.mixer = audio;
  CHECK_FALSE(put(d, {d.inst}, mix).ok());
  d.edit(put(d, {s}, mix));
  CHECK(d.path(audio) == std::vector<std::string>{"Saturator"});
}

TEST_CASE("CD.1: what does not belong there is refused: its own cables, notes into an effect, a signal into an oscillator") {
  Doc d;
  const DeviceId u = d.add("utility"), s = d.add("saturator");
  const MainPath p = mainPath(d.doc(), d.track(d.keys));
  REQUIRE(p.links.size() == 4);  // notes > synth > utility > saturator > mixer
  CHECK_FALSE(put(d, {u}, into(p.links[1])).ok());
  CHECK_FALSE(put(d, {u}, into(p.links[2])).ok());
  // Notes: an effect neither into their cable nor before the instrument; the instrument not among the effects.
  CHECK_FALSE(put(d, {s}, into(p.links[0])).ok());
  CHECK_FALSE(put(d, {s}, before(d.inst)).ok());
  CHECK_FALSE(put(d, {d.inst}, into(p.links[2])).ok());
  CHECK_FALSE(put(d, {d.inst}, after(u)).ok());
  // An oscillator (its main input is a phase) near a signal's cable is not put into it; pointed at the cable, it is.
  const DeviceId osc = d.edit(ops::addMetaDevice(d.doc(), d.store.ids(), d.keys, "wavetable", ops::kOffPath)).devices.at(0);
  CHECK_FALSE(put(d, {osc}, into(p.links[2], true)).ok());
  CHECK_FALSE(put(d, {osc}, before(s)).ok());
  CHECK_FALSE(put(d, {osc}, after(u)).ok());
  CHECK(put(d, {osc}, into(p.links[2])).ok());
  // An effect near a cable that carries a phase: a signal goes through it (a phase bent by a shaper is a sound of its own).
  const DeviceId osc2 = d.edit(ops::addMetaDevice(d.doc(), d.store.ids(), d.keys, "wavetable", ops::kOffPath)).devices.at(0);
  const DeviceId lfo = d.add("lfo", ops::kOffPath);
  const WireId phase = d.wire(link(lfo, osc2));
  CHECK(put(d, {tanhBlock(d)}, into(phase, true)).ok());
  CHECK_FALSE(put(d, {osc}, into(phase, true)).ok());
  // Beside an end nothing is wired to nothing is replaced: the oscillator feeds an effect, the LFO feeds the oscillator.
  const DeviceId loose = tanhBlock(d);
  CHECK(put(d, {osc}, before(loose)).ok());
  CHECK(put(d, {osc}, after(d.add("lfo", ops::kOffPath))).ok());
  // An effect into the cable of a signal: guessed or pointed at.
  CHECK(put(d, {tanhBlock(d)}, into(p.links[2], true)).ok());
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

// AU.8b: a block on a synth's pitch goes: what is behind it gets the notes of the group's In again, whatever it is.
TEST_CASE("dissolve (AU.8b): an Envelope deleted from the Basic Synth's pitch: the In feeds what was behind it again") {
  Doc d;
  const auto in = [&] {  // what the synth's In feeds (once each)
    std::vector<uint32_t> out;
    for (const Wire& w : wiresOf(d.doc()))
      if (!w.fromNoteSource() && w.from == d.inst && w.port == kGroupInPort && !w.toMixer()) out.push_back(w.to.value);
    return out;
  };
  const auto onPitch = [&](DeviceId block) {  // right behind the In
    WireId pitch;
    for (const Wire& w : wiresOf(d.doc()))
      if (!w.fromNoteSource() && w.from == d.inst && w.port == kGroupInPort && !w.toMixer()) pitch = w.id;
    d.edit(ops::spliceIntoWire(d.doc(), d.store.ids(), &library(), block, pitch));
    REQUIRE(findDevice(d.doc(), block).device->group == d.inst);
    REQUIRE(in() == std::vector<uint32_t>{block.value});
  };
  REQUIRE(in().size() == 1);
  DeviceId behind{in().front()};
  REQUIRE(findDevice(d.doc(), behind).device->name == "Phase Accumulator");
  SUBCASE("the oscillator") {}
  SUBCASE("a Math") {
    behind = d.add("math", ops::kOffPath);
    d.edit(ops::setMathEquation(d.doc(), d.store.ids(), behind, "A * 2"));
    onPitch(behind);
  }
  SUBCASE("a multiply atom in a group") {
    const DeviceId mul = d.edit(ops::addDevice(d.doc(), d.store.ids(), d.keys, "atom:mul", DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
    onPitch(mul);
    d.edit(ops::groupInCircuit(d.store.current(), d.store.ids(), library(), std::vector<DeviceId>{mul}));
    REQUIRE(findDevice(d.doc(), mul).device->group != d.inst);
    behind = mul;  // (a group takes cables as they are: the In goes on feeding the block in it)
    REQUIRE(in() == std::vector<uint32_t>{behind.value});
  }
  const DeviceId env = d.add("envelope", ops::kOffPath);
  onPitch(env);
  d.edit(ops::dissolveDevices(d.doc(), d.store.ids(), &library(), std::vector<DeviceId>{env}));
  CHECK(in() == std::vector<uint32_t>{behind.value});
  REQUIRE(d.store.undo());
  CHECK(in() == std::vector<uint32_t>{env.value});
  REQUIRE(d.store.redo());
  CHECK(in() == std::vector<uint32_t>{behind.value});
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
    WireVec wires;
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
          wires.push_back(w);
        }
      }
      t->devices.push_back(std::make_shared<const Device>(std::move(d)));
    }
    std::shuffle(t->devices.begin(), t->devices.end(), rng);  // (a member may be listed before its group)
    p.tracks = {t};
    p.wires = std::make_shared<const WireList>(std::move(wires));
    const auto group = [&](const Device& d) -> const Device* {
      const int32_t i = d.group.valid() ? t->deviceIndex(d.group) : -1;
      return i >= 0 ? t->devices[static_cast<size_t>(i)].get() : nullptr;
    };
    const std::function<bool(const Device&)> instrument = [&](const Device& d) {
      if (!isGroupDevice(d) || !d.active) return false;
      if (std::none_of(p.wires->begin(), p.wires->end(), [&](const Wire& w) { return w.to == d.id; })) return false;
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

// BR25-C2: a panel's tap on a block that plays the notes asked for an id one of the block's own nodes had: the song stopped
// compiling.
TEST_CASE("node ids: a tap's stand-in has a range of its own, above every other node's; an id that does not fit is 0") {
  uint32_t entity = 0, slot = 0;
  // (Its range ends where the pool goes on that constants take when the first one is spent: VS.49.)
  constexpr uint32_t kFit = (kMorePoolBase - kTapNodeBase) / kTapNodeSlots;  // so many ids have all their places in it
  for (const uint32_t e : {1u, 4711u, 18335u, kFit - 1u})
    for (const uint32_t k : {0u, 6u, 15u, 16u, 31u}) {
      const uint32_t id = nodeIdFor(NodeRole::Tap, e, k);
      CHECK(id >= kTapNodeBase);
      CHECK(id < kMorePoolBase);
      REQUIRE(nodeEntity(id, entity, slot));
      CHECK(entity == e);
      CHECK(slot == k);  // (as the place it stands in for)
      const uint32_t old = nodeIdFor(k < 16 ? NodeRole::TuningNode : NodeRole::SendInput, e, k % 16);
      REQUIRE(nodeEntity(old, entity, slot));
      CHECK(entity == e);
      CHECK(slot == k);
    }
  CHECK(nodeIdFor(NodeRole::Tap, 1, kTapNodeSlots - 1) < nodeIdFor(NodeRole::Tap, 2, 0));
  CHECK(nodeIdFor(NodeRole::Tap, kFit, 0) == 0);
  CHECK(nodeIdFor(NodeRole::Tap, 34'000'000, 0) == 0);
  for (const NodeRole r : {NodeRole::TuningNode, NodeRole::SendInput, NodeRole::Device}) {
    const uint32_t last = nodeIdFor(r, 67'400'000, kEntityNodeSlots - 1);
    CHECK(last > 0);
    CHECK(last < kTapNodeBase);
    CHECK(nodeIdFor(r, 67'500'000, 0) == 0);
  }
}

TEST_CASE("instrument groups: behind a switched-off instrument only an instrument is fed notes; what is none lets them pass") {
  const auto heads = [](const Doc& d) {
    std::vector<DeviceId> v;
    for (const VoiceContext& c : voiceContexts(d.doc()).list) v.push_back(c.block->id);
    return v;
  };
  const auto off = [](Doc& d, DeviceId x, bool on = false) { d.edit(ops::setDevicesActive(d.doc(), std::vector<DeviceId>{x}, on)); };
  const auto second = [](Doc& d, const char* module, uint32_t slot) {  // (an instrument added to the path takes the first one's place)
    const DeviceId x = d.add(module, ops::kOffPath);
    d.edit(ops::insertOnPath(d.doc(), d.store.ids(), x, slot));
    return x;
  };
  Doc d;
  const DeviceId util = second(d, "utility", 1);
  CHECK(heads(d) == std::vector<DeviceId>{d.inst});
  off(d, d.inst);
  CHECK(heads(d).empty());
  const DeviceId op = second(d, "operator", 2);
  CHECK(heads(d).empty());  // (the Utility's signal reaches it, not the notes)
  off(d, util);
  CHECK(heads(d) == std::vector<DeviceId>{op});
  off(d, op);
  CHECK(heads(d).empty());
  off(d, util, true);
  CHECK(heads(d).empty());
  off(d, d.inst, true);
  CHECK(heads(d) == std::vector<DeviceId>{d.inst});
  // No instrument on the track at all: the first block that plays takes the notes, past what is switched off.
  Doc e;
  const DeviceId first = second(e, "utility", 1), eq = second(e, "eq", 2);
  e.edit(ops::dissolveDevices(e.doc(), e.store.ids(), &library(), std::vector<DeviceId>{e.inst}));
  CHECK(heads(e).empty());  // (deleted: its notes go with it)
  Wire w;
  w.id = e.store.ids().wire();
  w.noteSource = e.keys;
  w.to = first;
  REQUIRE(e.store.dispatch(AddWire{w}).ok());  // drawn by hand
  CHECK(heads(e) == std::vector<DeviceId>{first});
  off(e, first);
  CHECK(heads(e) == std::vector<DeviceId>{eq});
}

TEST_CASE("instrument groups: switched-off blocks that all hear each other before an instrument are asked once each") {
  // (Asked anew on every way through the loops, eight of them never came to an end.)
  Doc d;
  std::vector<DeviceId> net;
  for (size_t k = 0; k < 8; ++k) net.push_back(d.add("utility", ops::kOffPath));
  const DeviceId op = d.add("operator", ops::kOffPath);
  const auto cable = [&](DeviceId from, TrackId notes, DeviceId to) {
    Wire w;
    w.id = d.store.ids().wire();
    w.from = from;
    w.noteSource = notes;
    w.to = to;
    REQUIRE(d.store.dispatch(AddWire{w}).ok());
    return w.id;
  };
  for (const DeviceId a : net)
    for (const DeviceId b : net)
      if (a != b) cable(a, {}, b);
  cable(net.front(), {}, op);
  d.edit(ops::setDevicesActive(d.doc(), net, false));
  CHECK(voiceContexts(d.doc()).blockOf(op) == nullptr);  // no notes reach the net
  const WireId notes = cable({}, d.keys, net.back());
  const VoiceContexts vc = voiceContexts(d.doc());
  REQUIRE(vc.blockOf(op) != nullptr);
  CHECK(vc.blockOf(op)->source == d.keys);
  REQUIRE(d.store.dispatch(RemoveWire{notes}).ok());
  CHECK(voiceContexts(d.doc()).blockOf(op) == nullptr);
}

// ---- audit 12-25: the voice contexts, asked less and told with fewer walks ---------------------------------------------

namespace {

// notesPastOff as it was: a search through the project for each cable, every cable read for each step back.
std::vector<Wire> pastOffTheSlowWay(const Project& p, const WireList& cables) {
  std::vector<Wire> out;
  const auto midi = [&](TrackId t) {
    const Track* x = findTrackPtr(p, t);
    return x != nullptr && x->kind == TrackKind::Midi;
  };
  const auto off = [&](DeviceId id) {
    const Device* d = findDevice(p, id).device;
    return d != nullptr && !d->active && !isNoteDevice(*d);
  };
  const auto intoMain = [](const Wire& w) { return !w.toMixer() && (w.param.empty() || w.param == "x"); };
  const auto outOfMain = [](const Wire& w) { return !w.fromNoteSource() && (w.port.empty() || w.port == "y"); };
  std::vector<DeviceId> asked;
  const std::function<const Wire*(DeviceId)> notesInto = [&](DeviceId d) -> const Wire* {
    if (std::find(asked.begin(), asked.end(), d) != asked.end()) return nullptr;
    asked.push_back(d);
    for (const Wire& w : cables) {
      if (w.to != d || !intoMain(w)) continue;
      if (w.fromNoteSource()) {
        if (w.port.empty() && midi(w.noteSource)) return &w;
      } else if (w.port == kGroupInPort) {
        if (notesInto(w.from) != nullptr) return &w;
      } else if (outOfMain(w) && off(w.from)) {
        if (const Wire* x = notesInto(w.from)) return x;
      }
    }
    return nullptr;
  };
  for (const Wire& w : cables) {
    if (!outOfMain(w) || !intoMain(w) || !off(w.from)) continue;
    const DeviceLoc to = findDevice(p, w.to);
    if (to.device == nullptr || !to.device->active || !playsBehind(p, *to.track, *to.device)) continue;
    asked.clear();
    const Wire* notes = notesInto(w.from);
    if (notes == nullptr) continue;
    Wire x = w;
    x.from = notes->from;
    x.noteSource = notes->noteSource;
    x.port = notes->port;
    out.push_back(std::move(x));
  }
  return out;
}

}  // namespace

TEST_CASE("instrument groups: the notes past switched-off blocks are those of the slow way, and a voice context is where notes may reach, "
          "in random nested groups over three tracks") {
  std::mt19937 rng(1225);
  const auto pick = [&](size_t n) { return static_cast<size_t>(rng() % n); };
  size_t past = 0, contexts = 0, spared = 0;
  for (int round = 0; round < 1000; ++round) {
    CAPTURE(round);
    Project p;
    uint32_t id = 1;
    std::vector<std::shared_ptr<Track>> tracks;
    for (const TrackKind k : {TrackKind::Midi, TrackKind::Audio, TrackKind::Midi})
      tracks.push_back(std::make_shared<Track>(makeTrack(TrackId{id++}, k, "T")));
    std::vector<DeviceId> all;
    for (const auto& t : tracks) {
      std::vector<std::pair<uint32_t, uint32_t>> groups;  // id, depth
      for (size_t i = 0, n = 2 + pick(7); i < n; ++i) {
        Device d;
        d.id = DeviceId{id++};
        switch (pick(6)) {
          case 0:
          case 1: d.patch = std::string(kGroupDevice); break;
          case 2: d.patch = "meta:envelope"; break;
          case 3: d.patch = pick(3) == 0 ? "note:arpeggiator" : "atom:phasor"; break;
          default:
            d.patch = "synth";
            d.kind = DeviceKind::Instrument;
        }
        d.active = pick(5) > 1;
        uint32_t depth = 0;
        if (!groups.empty() && pick(2) == 0) {
          const auto [g, above] = groups[pick(groups.size())];
          if (above + 1 < kMaxGroupDepth) d.group = DeviceId{g}, depth = above + 1;
        }
        if (isGroupDevice(d)) groups.emplace_back(d.id.value, depth);
        all.push_back(d.id);
        t->devices.push_back(std::make_shared<const Device>(std::move(d)));
      }
      p.tracks.push_back(t);
    }
    WireVec wires;
    for (size_t i = 0, n = all.size() + pick(all.size()); i < n; ++i) {
      Wire w;
      w.id = WireId{1000 + static_cast<uint32_t>(i)};
      if (pick(3) == 0) w.noteSource = tracks[pick(tracks.size())]->id;
      else w.from = all[pick(all.size())];
      if (w.from.valid() && pick(3) == 0) w.port = pick(2) == 0 ? std::string(kGroupInPort) : "y";
      w.to = all[pick(all.size())];
      if (pick(4) == 0) w.param = pick(2) == 0 ? "x" : "y";
      wires.push_back(std::move(w));
    }
    p.wires = std::make_shared<const WireList>(std::move(wires));

    const std::vector<Wire> got = notesPastOff(p, *p.wires), want = pastOffTheSlowWay(p, *p.wires);
    CHECK((got == want));
    past += want.size();
    const VoiceContexts vc = voiceContexts(p);
    contexts += vc.list.size();
    for (const auto& t : tracks) {
      const std::vector<DeviceId> reach = notesMayReach(p, *t);
      for (const DevicePtr& d : t->devices) {
        if (!isGroupDevice(*d)) continue;
        const bool may = std::any_of(reach.begin(), reach.end(),
                                     [&](DeviceId r) { return r == d->id || groupContains(t->devices, d->id, r); });
        CAPTURE(d->id.value);
        if (!may) CHECK(vc.blockOf(d->id) == nullptr);
        spared += may ? 0 : 1;
      }
    }
  }
  CHECK(past > 20);
  CHECK(contexts > 100);
  CHECK(spared > 100);
}

TEST_CASE("instrument groups: more switched-off blocks are no more searches through the project") {
  const auto searches = [](int blocks) {
    Doc d;
    std::vector<DeviceId> utils;
    for (int i = 0; i < blocks; ++i) utils.push_back(d.add("utility"));
    d.edit(ops::setDevicesActive(d.doc(), utils, false));
    const uint64_t from = deviceSearches();
    CHECK(notesPastOff(d.doc(), wiresOf(d.doc())).empty());
    CHECK(voiceContexts(d.doc()).blockOf(d.inst) != nullptr);
    return deviceSearches() - from;
  };
  CHECK(searches(3) == searches(12));
}

TEST_CASE("racks: whether a block added to a chain runs per voice is asked when it matters, with the answer of asking at once") {
  Doc d;
  const auto rack = [&](TrackId t, bool instrument) { return d.edit(ops::addRack(d.doc(), d.store.ids(), t, instrument)).devices.at(0); };
  const auto nested = [&](TrackId t, DeviceId chain) {
    const DeviceId in = rack(t, false);
    d.edit(ops::moveIntoChain(d.doc(), d.store.ids(), in, kAppend, chain));
    REQUIRE(findDevice(d.doc(), in).device->group == chain);
    return in;
  };
  const DeviceId played = rack(d.keys, true);
  d.edit(ops::addToChain(d.doc(), d.store.ids(), played, "module:operator", DeviceKind::Instrument));
  const DeviceId inPlayed = nested(d.keys, played);
  const TrackId audio = d.edit(ops::createTrack(d.doc(), d.store.ids(), TrackKind::Audio, {}, "Audio")).tracks.at(0);
  const DeviceId plain = rack(audio, false);
  const DeviceId inPlain = nested(audio, plain);

  size_t mattered = 0, beside = 0;
  const std::pair<TrackId, std::vector<DeviceId>> places[] = {{d.keys, {played, inPlayed}}, {audio, {plain, inPlain}}};
  for (const auto& [track, chains] : places)
    for (const ModuleInfo& m : moduleInfos()) {
      if (m.instrument) continue;
      CAPTURE(std::string(m.key));
      const DeviceId block = d.edit(ops::addDevice(d.doc(), d.store.ids(), track, std::string(kModuleItemPrefix) + std::string(m.key),
                                                   DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
      const Project& p = d.doc();
      bool asked = false;
      const std::optional<SourceRange> range = rangeFromSound(p, block, true, &asked);
      if (!asked) CHECK((range == rangeFromSound(p, block, false)));
      mattered += asked ? 1 : 0;
      for (const DeviceId chain : chains) {
        const ops::detail::Arrival late = ops::detail::arrivesInChain(p, chain, kAppend);
        ops::detail::Arrival atOnce = late;
        atOnce.voices = voiceContexts(p).of(chain) != nullptr;
        CHECK(ops::detail::passesSound(p, nullptr, block, late) == ops::detail::passesSound(p, nullptr, block, atOnce));
        const bool stays = ops::detail::staysBeside(p, nullptr, atOnce, block);
        CHECK(ops::detail::staysBeside(p, nullptr, late, block) == stays);
        CHECK(late.perVoice() == atOnce.perVoice());
        CHECK(late.perVoice() == (track == d.keys));
        beside += stays ? 1 : 0;
      }
    }
  CHECK(mattered > 0);
  CHECK(beside > 0);

  // Whether a rack is an instrument's, told with the look-up and without.
  forEachTrack(d.doc(), [&](const Track& t, const Track*) {
    std::optional<VoiceContexts> voices = voiceContexts(d.doc());
    const std::vector<RackInfo> want = findRacks(d.doc(), t, voices), got = findRacks(d.doc(), t);
    REQUIRE(got.size() == want.size());
    for (size_t i = 0; i < got.size(); ++i) CHECK(got[i].instrument == want[i].instrument);
  });
}

TEST_CASE("racks: an effect put into a chain does not walk the project for its voice contexts") {
  Doc d;
  const TrackId audio = d.edit(ops::createTrack(d.doc(), d.store.ids(), TrackKind::Audio, {}, "Audio")).tracks.at(0);
  const DeviceId plain = d.edit(ops::addRack(d.doc(), d.store.ids(), audio, false)).devices.at(0);
  const DeviceId behind = d.edit(ops::addRack(d.doc(), d.store.ids(), d.keys, false)).devices.at(0);  // (after the track's instrument)
  for (const DeviceId chain : {plain, behind}) {
    CAPTURE(chain.value);
    for (int i = 0; i < 4; ++i) {
      const uint64_t from = voiceContextWalks();
      const auto e = ops::addToChain(d.doc(), d.store.ids(), chain, "module:utility", DeviceKind::AudioEffect);
      CHECK(voiceContextWalks() == from);
      const DeviceId added = d.edit(e).devices.at(0);
      CHECK(findDevice(d.doc(), added).device->group == chain);
    }
  }
}
