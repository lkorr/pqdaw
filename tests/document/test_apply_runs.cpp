// FD.8 (apply.cpp "runs"; edit_paths.h Steps::addAll): a Batch applies a run of like steps — blocks appended to one
// track, cables between blocks, blocks removed — in one pass. The lane modules' chips (the Matrix's Stages and N, the
// Reverb's preset and N, Lanes / Merge / Unpack / Pack / Spread N) rebuild a module's inside: thousands of such steps.
//   same result   every chip's batch, a module's first insertion, a paste and a delete give the snapshot and the
//                 ChangeSet of the same steps applied ONE BY ONE (each step a Batch of its own: no run forms)
//   same refusal  a batch with a bad step — an id in use, a group that is not there (yet), a wire to a missing block,
//                 two wires on one pair of ports, a wire id in use, a block removed twice — is refused at the same step
//                 with the same words, wherever in a run the step sits
//   one undo      the chips' edits are one undo step each, and each builds the commands the store applies unchanged
//   finished once (document-12) grouping devices of the Device view runs what follows a command as often for 12 as for 3,
//                 and a block put into a group is refused as the check of the whole list refuses it
//   racks once    grouping and pasting index the track to find its racks as often for 12 devices as for 3; rackOfChain says
//                 what a search of all the racks says, for every block; steps taken at once are refused as one by one
//   contexts once the racks of several tracks ask for the voice contexts once; sameRackBlocks tells values from blocks
//   linear        (perf) the op and its dispatch at 16 lanes cost at most a few times the 8-lane ones, and stay within
//                 a frame's order of magnitude (they took 6 to 12 s)
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <functional>
#include <string>
#include <vector>

#include "pq/document/commands.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/instrument_groups.h"
#include "pq/document/main_path.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/modules_reverb.h"
#include "pq/document/racks.h"
#include "pq/document/model.h"
#include "pq/document/store.h"

using namespace pq::doc;

namespace {

const DeviceLibrary& library() {
  static std::unique_ptr<DeviceLibrary> lib = [] {
    auto r = loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

struct Doc {
  DocumentStore store;
  TrackId track;
  Doc() {
    store.setDeviceLibrary(&library());
    track = edit(ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0);
  }
  const Project& doc() const { return *store.current(); }
  ops::Edit edit(const pq::Result<ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    const pq::Status st = store.dispatch(e->command);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    return *e;
  }
  DeviceId module(const char* name) {
    return edit(ops::addDevice(doc(), store.ids(), track, std::string("module:") + name, DeviceKind::AudioEffect)).devices.at(0);
  }
};

// The same steps, each a Batch of its own: applied one by one (a Batch is no step of a run).
Command oneByOne(const Command& c) {
  const Batch* b = std::get_if<Batch>(&c.v);
  REQUIRE(b != nullptr);
  Batch out;
  out.label = b->label;
  for (const Command& step : b->commands) out.commands.push_back(Batch{"", {step}});
  return out;
}

void checkSame(const ChangeSet& a, const ChangeSet& b) {
  CHECK(a.flags == b.flags);
  CHECK(a.tracks == b.tracks);
  CHECK(a.devices == b.devices);
  CHECK(a.wires == b.wires);
  CHECK(a.lanes == b.lanes);
  CHECK(a.params == b.params);
}

// `c` on `s` in runs and one by one: the same snapshot and ChangeSet. Returns the snapshot.
Snapshot checkRuns(const Snapshot& s, const Command& c, size_t minSteps = 1) {
  const Batch* b = std::get_if<Batch>(&c.v);
  REQUIRE(b != nullptr);
  CHECK(b->commands.size() >= minSteps);
  ChangeSet fast, slow;
  auto a = apply(s, c, fast);
  auto ref = apply(s, oneByOne(c), slow);
  REQUIRE_MESSAGE(a.ok(), (a.ok() ? std::string() : a.error().message));
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? std::string() : ref.error().message));
  CHECK(**a == **ref);
  checkSame(fast, slow);
  return *a;
}

// The words of a refusal without its "label (step i of …): " prefixes, and the step the outermost prefix names.
struct Refusal {
  size_t step = 0;
  std::string words;
};
Refusal refusalOf(const pq::Error& e) {
  Refusal r;
  std::string m = e.message;
  const size_t at = m.find("(step ");
  REQUIRE(at != std::string::npos);
  r.step = static_cast<size_t>(std::stoul(m.substr(at + 6)));
  for (size_t p = m.find("): "); p != std::string::npos && m.find("(step ") < p; p = m.find("): ")) m = m.substr(p + 3);
  r.words = m;
  return r;
}

// `c` is refused in runs as it is one by one: at the same step, with the same words.
void checkRefused(const Snapshot& s, const Command& c, size_t step, std::string_view words) {
  ChangeSet fast, slow;
  auto a = apply(s, c, fast);
  auto ref = apply(s, oneByOne(c), slow);
  REQUIRE(!a.ok());
  REQUIRE(!ref.ok());
  const Refusal x = refusalOf(a.error()), y = refusalOf(ref.error());
  CHECK(x.step == y.step);
  CHECK(x.words == y.words);
  CHECK(x.step == step);
  CHECK_MESSAGE(x.words.find(words) != std::string::npos, x.words);
  CHECK(fast.empty());
}

DevicePtr atom(DeviceId id, DeviceId group = {}) {
  auto d = std::make_shared<Device>(*makeDevice(id, std::string(kAtomDevicePrefix) + "add", DeviceKind::AudioEffect));
  d->group = group;
  return d;
}
DevicePtr group(DeviceId id, DeviceId in = {}) {
  auto d = std::make_shared<Device>(*makeGroup(id));
  d->group = in;
  return d;
}
Wire wire(WireId id, DeviceId from, DeviceId to, std::string_view param) {
  Wire w;
  w.id = id;
  w.from = from;
  w.port = "out";
  w.to = to;
  w.param = std::string(param);
  return w;
}

}  // namespace

TEST_CASE("FD.8 runs: the lane modules' chips give the document of their steps one by one") {
  SUBCASE("Reverb: preset and N") {
    Doc d;
    const DeviceId r = d.module("reverb");
    ops::ReverbChange plate;
    plate.preset = ReverbPreset::Plate;
    auto e = ops::setReverb(d.doc(), d.store.ids(), r, plate);
    REQUIRE(e.ok());
    (void)checkRuns(d.store.current(), e->command, 500);
    d.edit(e);
    for (const uint32_t n : {16u, 2u}) {
      auto en = ops::setLaneCount(d.doc(), d.store.ids(), r, n);
      REQUIRE(en.ok());
      (void)checkRuns(d.store.current(), en->command, 100);
      d.edit(en);
      CHECK(reverbInfo(d.doc(), r)->lanes == n);
      CHECK(reverbInfo(d.doc(), r)->complete);
    }
  }
  SUBCASE("Matrix: Stages up and down, N, on a lane cable") {
    Doc d;
    const DeviceId lanes = d.module("lanes"), m = d.module("matrix"), merge = d.module("merge");
    for (const uint32_t stages : {2u, 4u, 3u, 1u}) {
      auto e = ops::setMatrixStages(d.doc(), d.store.ids(), m, stages);
      REQUIRE(e.ok());
      (void)checkRuns(d.store.current(), e->command);
      d.edit(e);
      CHECK(matrixInfo(d.doc(), m)->stages == stages);
    }
    d.edit(ops::setMatrixStages(d.doc(), d.store.ids(), m, 3));
    for (const DeviceId g : {lanes, m, merge}) {
      auto e = ops::setLaneCount(d.doc(), d.store.ids(), g, 16);
      REQUIRE(e.ok());
      (void)checkRuns(d.store.current(), e->command, 10);
      d.edit(e);
    }
    CHECK(matrixInfo(d.doc(), m)->lanes == 16);
    CHECK(matrixInfo(d.doc(), m)->complete);
  }
  SUBCASE("Unpack, Pack, Spread N; a Math op") {
    Doc d;
    for (const char* name : {"unpack", "lane_pack", "spread"}) {
      const DeviceId g = d.module(name);
      auto e = ops::setLaneCount(d.doc(), d.store.ids(), g, 16);
      REQUIRE(e.ok());
      (void)checkRuns(d.store.current(), e->command, 4);
      d.edit(e);
    }
  }
  SUBCASE("a module's first insertion, a copy of it pasted, both deleted") {
    Doc d;
    auto add = ops::addDevice(d.doc(), d.store.ids(), d.track, "module:reverb", DeviceKind::AudioEffect);
    REQUIRE(add.ok());
    (void)checkRuns(d.store.current(), add->command, 500);
    const DeviceId r = d.edit(add).devices.at(0);
    const DeviceId one[1] = {r};
    auto set = ops::copyBlocks(d.doc(), one);
    REQUIRE(set.ok());
    auto paste = ops::pasteBlocks(d.doc(), d.store.ids(), d.track, *set);
    REQUIRE(paste.ok());
    (void)checkRuns(d.store.current(), paste->command, 500);
    const DeviceId copy = d.edit(paste).devices.at(0);
    // Removed together: a group, a member of the other one (then that group itself), blocks of both.
    std::vector<Command> steps;
    const std::vector<const Device*> inside = groupMembers(findDevice(d.doc(), copy).track->devices, copy);
    REQUIRE(inside.size() >= 4);
    steps.push_back(RemoveDevice{r});
    for (size_t i = 0; i < 4; ++i) steps.push_back(RemoveDevice{inside[i]->id});
    steps.push_back(RemoveDevice{copy});
    const Snapshot after = checkRuns(d.store.current(), Batch{"Delete", steps}, 6);
    size_t left = 0;
    forEachDevice(*after, [&](const Device&, const Track&) { ++left; });
    CHECK(left == 0);
    for (const Wire& w : wiresOf(*after)) CHECK((!w.from.valid() && !w.to.valid()));  // (the track's own source → mixer)
  }
}

TEST_CASE("FD.8 runs: a bad step is refused where and as it is one by one") {
  Doc d;
  const Snapshot s = d.store.current();
  IdSource& ids = d.store.ids();
  const DeviceId g = ids.device(), a = ids.device(), b = ids.device(), c = ids.device(), e = ids.device(), f = ids.device();
  const WireId w1 = ids.wire(), w2 = ids.wire(), w3 = ids.wire(), w4 = ids.wire(), w5 = ids.wire();
  auto add = [&](DevicePtr dev) { return Command(AddDevice{d.track, std::move(dev), kAppend}); };
  const std::vector<Command> blocks = {add(group(g)), add(atom(a, g)), add(atom(b, g)), add(atom(c)), add(atom(e)), add(atom(f))};
  const std::vector<Command> wires = {AddWire{wire(w1, a, b, "a")}, AddWire{wire(w2, a, b, "b")}, AddWire{wire(w3, b, c, "a")},
                                      AddWire{wire(w4, c, e, "a")}, AddWire{wire(w5, e, f, "a")}};
  auto batch = [&](std::vector<Command> x, const std::vector<Command>& y = {}) {
    x.insert(x.end(), y.begin(), y.end());
    return Command(Batch{"Test", std::move(x)});
  };
  const Snapshot built = checkRuns(s, batch(blocks, wires), 11);

  SUBCASE("blocks: an id twice, an id in use, a member before its group, a group that is no group, no id") {
    std::vector<Command> x = blocks;
    x.push_back(add(atom(c)));
    checkRefused(s, batch(x), 7, "device id already in use");
    x = blocks;
    x[4] = add(atom(a));
    checkRefused(s, batch(x), 5, "device id already in use");
    x = blocks;
    std::swap(x[0], x[2]);  // b (in g) first, g third
    checkRefused(s, batch(x), 1, "a group member's group is not in its track");
    x = blocks;
    x[5] = add(atom(f, c));
    checkRefused(s, batch(x), 6, "a group member's group is not a group");
    x = blocks;
    x[3] = add(atom(DeviceId{}));
    checkRefused(s, batch(x), 4, "device has no id");
    x = blocks;
    x[1] = add(group(a, a));
    checkRefused(s, batch(x), 2, "a group cannot be inside itself");
  }
  SUBCASE("cables: a missing end, the same two ports, a wire id in use, an end added later in the batch") {
    std::vector<Command> x = wires;
    x[2] = AddWire{wire(w3, b, DeviceId{9999}, "a")};
    checkRefused(s, batch(blocks, x), 9, "wire target device not found");
    x = wires;
    x[3] = AddWire{wire(w4, DeviceId{9999}, e, "a")};
    checkRefused(s, batch(blocks, x), 10, "wire source device not found");
    x = wires;
    x[4] = AddWire{wire(w5, a, b, "b")};
    checkRefused(s, batch(blocks, x), 11, "these two ports are already wired");
    x = wires;
    x[4] = AddWire{wire(w2, e, f, "a")};
    checkRefused(s, batch(blocks, x), 11, "wire id already in use");
    x = wires;
    x[3] = AddWire{wire(w1, a, b, "a")};  // both an id in use and its ports wired: the id's wire comes first
    checkRefused(s, batch(blocks, x), 10, "wire id already in use");
    // Against wires that were there before the batch too.
    const std::vector<Command> again = {AddWire{wire(ids.wire(), c, e, "b")}, AddWire{wire(ids.wire(), e, f, "b")},
                                        AddWire{wire(ids.wire(), a, c, "a")}, AddWire{wire(ids.wire(), a, b, "a")}};
    checkRefused(built, batch(again), 4, "these two ports are already wired");
    const std::vector<Command> used = {AddWire{wire(ids.wire(), c, e, "b")}, AddWire{wire(ids.wire(), e, f, "b")},
                                       AddWire{wire(ids.wire(), a, c, "a")}, AddWire{wire(w3, a, f, "b")}};
    checkRefused(built, batch(used), 4, "wire id already in use");
    // A cable to a block the batch adds only after it.
    std::vector<Command> early = {blocks[0], blocks[1], blocks[2], blocks[3]};
    early.insert(early.end(), wires.begin(), wires.end());
    early.push_back(blocks[4]);
    early.push_back(blocks[5]);
    checkRefused(s, batch(early), 8, "wire target device not found");
  }
  SUBCASE("removals: a block twice, a member after its group, a block that is not there") {
    checkRefused(built, batch({RemoveDevice{c}, RemoveDevice{e}, RemoveDevice{f}, RemoveDevice{c}}), 4, "device not found");
    checkRefused(built, batch({RemoveDevice{c}, RemoveDevice{g}, RemoveDevice{e}, RemoveDevice{a}}), 4, "device not found");
    checkRefused(built, batch({RemoveDevice{c}, RemoveDevice{DeviceId{9999}}, RemoveDevice{e}, RemoveDevice{f}}), 2, "device not found");
    // A group with its members, the rest one by one: everything goes, the cables with their blocks.
    const Snapshot empty = checkRuns(built, batch({RemoveDevice{c}, RemoveDevice{e}, RemoveDevice{g}, RemoveDevice{f}}), 4);
    CHECK(findTrackPtr(*empty, d.track)->devices.empty());
    for (const Wire& w : wiresOf(*empty)) CHECK((!w.from.valid() && !w.to.valid()));  // (the track's own source → mixer)
  }
}

TEST_CASE("FD.8 runs: a chip's edit is one undo step, and the builder's commands are the ones the store applies") {
  Doc d;
  const DeviceId r = d.module("reverb");
  const Snapshot before = d.store.current();
  const size_t cursor = d.store.history().cursor();
  ops::ReverbChange room;
  room.preset = ReverbPreset::Room;
  room.lanes = 16;
  const ops::Edit e = d.edit(ops::setReverb(d.doc(), d.store.ids(), r, room));
  CHECK(d.store.history().cursor() == cursor + 1);
  const Snapshot after = d.store.current();
  CHECK(reverbInfo(*after, r)->preset == ReverbPreset::Room);
  CHECK(reverbInfo(*after, r)->lanes == 16);
  CHECK(reverbInfo(*after, r)->complete);
  REQUIRE(d.store.undo());
  CHECK(*d.store.current() == *before);
  REQUIRE(d.store.redo());
  CHECK(*d.store.current() == *after);
  // Every block the edit names is there (Edit::devices: what the views select).
  for (const DeviceId id : e.devices) CHECK(findDevice(*after, id).device != nullptr);
}

TEST_CASE("document-12: grouping devices looks the document over as often for 12 as for 3") {
  std::vector<uint64_t> passes;
  for (const size_t n : {size_t{3}, size_t{12}}) {
    Doc d;
    std::vector<DeviceId> devs;
    for (size_t i = 0; i < n; ++i) devs.push_back(d.module("utility"));
    const uint64_t from = followUpPasses();
    const auto e = ops::groupDevices(d.doc(), d.store.ids(), devs);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    passes.push_back(followUpPasses() - from);
    d.edit(e);
    const auto rack = rackOf(d.doc(), e->devices.at(0));
    REQUIRE(rack.has_value());
    REQUIRE(rack->chains.size() == 1);
    std::vector<DeviceId> inside;
    for (const Device* x : rack->chains[0].devices) inside.push_back(x->id);
    CHECK(inside == devs);
  }
  CHECK(passes[0] == passes[1]);
  CHECK(passes[1] <= 4);
}

TEST_CASE("document-12: a block put into a group is refused as the whole list is") {
  Doc d;
  IdSource& ids = d.store.ids();
  Batch b{"Test", {}};
  auto add = [&](DevicePtr x) {
    b.commands.push_back(AddDevice{d.track, x, kAppend});
    return x->id;
  };
  std::vector<DeviceId> nest;  // kMaxGroupDepth groups, one in the other
  for (uint32_t i = 0; i < kMaxGroupDepth; ++i) nest.push_back(add(group(ids.device(), nest.empty() ? DeviceId{} : nest.back())));
  const DeviceId leaf = add(atom(ids.device()));
  const DeviceId outer = add(group(ids.device())), inner = add(group(ids.device(), outer));
  const DeviceId deep = add(atom(ids.device(), inner));
  ChangeSet built;
  auto made = apply(d.store.current(), b, built);
  REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
  const Snapshot s = *made;
  auto put = [&](DeviceId x, DeviceId into) -> std::string {
    ChangeSet cs;
    auto r = apply(s, SetDeviceGroup{x, into}, cs);
    if (!r) return r.error().message;
    CHECK(findDevice(**r, x).device->group == into);
    return "";
  };
  const std::string tooDeep = "groups nest at most " + std::to_string(kMaxGroupDepth) + " deep";
  CHECK(put(leaf, nest.back()) == "");  // its 16th group
  CHECK(put(outer, nest[kMaxGroupDepth - 3]) == "");       // `deep` in 16 groups
  CHECK(put(outer, nest[kMaxGroupDepth - 2]) == tooDeep);  // `deep` in 17: the block two levels inside is what breaks it
  CHECK(put(outer, inner) == "a group cannot be inside itself");
  CHECK(put(outer, outer) == "a group cannot be inside itself");
  CHECK(put(leaf, deep) == "a group member's group is not a group");
  CHECK(put(leaf, DeviceId{999999}) == "a group member's group is not in its track");
  CHECK(put(inner, DeviceId{}) == "");
}

// A track with racks of every kind: two on the path one after the other, one of two chains (one of them without its mixer),
// a rack in a chain, plain modules around them, and two modules side by side (fed alike and summed alike).
TEST_CASE("racks: rackOfChain finds what a search of all the racks finds") {
  Doc d;
  auto chain = [&](DeviceId after) { return d.edit(ops::addChain(d.doc(), d.store.ids(), after)).devices.at(0); };
  auto rackAt = [&] { return d.edit(ops::addRack(d.doc(), d.store.ids(), d.track, false, kAppend)).devices.at(0); };
  d.module("utility");
  const DeviceId a = rackAt(), b = chain(a), c = rackAt();
  const DeviceId in = d.module("utility");
  d.edit(ops::moveIntoChain(d.doc(), d.store.ids(), in, kAppend, a));
  const DeviceId nested = rackAt();
  d.edit(ops::moveIntoChain(d.doc(), d.store.ids(), nested, kAppend, b));
  d.module("eq");
  const DeviceId left = d.module("utility"), right = d.module("utility");
  {  // `right` beside `left`: the cables of the one, doubled
    Batch side{"Test", {}};
    for (const Wire& w : wiresOf(d.doc()))
      if (w.mainLink() && (w.from == right || w.to == right)) side.commands.push_back(RemoveWire{w.id});
    for (const Wire& w : wiresOf(d.doc()))
      if (w.mainLink() && w.to == left) {
        Wire x = w;
        x.id = d.store.ids().wire();
        x.to = right;
        side.commands.push_back(AddWire{x});
      }
    for (const DeviceId from : {left, right}) {
      Wire x;
      x.id = d.store.ids().wire();
      x.from = from;
      x.mixer = d.track;
      side.commands.push_back(AddWire{x});
    }
    const pq::Status st = d.store.dispatch(side);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  }
  const RackInfo two = rackOf(d.doc(), b).value();
  for (const DevicePtr& x : findTrackPtr(d.doc(), d.track)->devices)
    if (x->group == a && rackRole(*x) == RackRole::Mixer) {
      d.edit(ops::deleteDevices(d.doc(), std::vector<DeviceId>{x->id}));
      break;
    }
  const Track& t = *findTrackPtr(d.doc(), d.track);
  const std::vector<RackInfo> racks = findRacks(d.doc(), t);
  CHECK(two.chains.size() == 2);
  size_t chains = 0;
  for (const DevicePtr& x : t.devices) {
    const RackInfo* want = nullptr;
    for (const RackInfo& r : racks)
      if (want == nullptr && r.findChain(x->id) != nullptr) want = &r;
    const std::optional<RackInfo> got = rackOfChain(d.doc(), t, x->id);
    CAPTURE(x->id.value);
    REQUIRE(got.has_value() == (want != nullptr));
    if (want == nullptr) continue;
    ++chains;
    CHECK(got->id == want->id);
    CHECK(got->parent == want->parent);
    CHECK(got->instrument == want->instrument);
    REQUIRE(got->chains.size() == want->chains.size());
    for (size_t i = 0; i < want->chains.size(); ++i) {
      CHECK(got->chains[i].id == want->chains[i].id);
      CHECK(got->chains[i].mixer == want->chains[i].mixer);
      CHECK(got->chains[i].devices == want->chains[i].devices);
    }
  }
  for (const DeviceId x : {a, b, c, nested, left, right}) {
    CAPTURE(x.value);
    CHECK(rackOfChain(d.doc(), t, x).has_value());
  }
  CHECK(chains == 6);
  CHECK_FALSE(rackOfChain(d.doc(), t, in).has_value());
  CHECK_FALSE(rackOfChain(d.doc(), t, DeviceId{999999}).has_value());
}

// `c` feeds `b` already, so putting it before `b` fails at its last cable; the frozen track refuses the first step.
TEST_CASE("racks: a device put on the path of a frozen track is refused for that, not for what a later step meets") {
  Doc d;
  d.module("utility");
  const DeviceId b = d.module("utility");
  const DeviceId c = d.edit(ops::addDevice(d.doc(), d.store.ids(), d.track, "module:utility", DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  d.edit(ops::connectWire(d.doc(), d.store.ids(), c, std::string(kMainPort), b, std::string(kMainPort)));
  const auto open = ops::insertOnPath(d.doc(), d.store.ids(), c, 1);
  REQUIRE(!open.ok());
  CHECK(open.error().message.find("already wired") != std::string::npos);
  REQUIRE(d.store.dispatch(SetTrackFrozen{d.track, true}).ok());
  const auto frozen = ops::insertOnPath(d.doc(), d.store.ids(), c, 1);
  REQUIRE(!frozen.ok());
  CHECK(frozen.error().message == kFrozenRefusal);
}

TEST_CASE("racks: the racks of several tracks ask for the voice contexts once, and are the same racks") {
  Doc d;
  std::vector<TrackId> tracks{d.track};
  for (const char* name : {"B", "C"}) tracks.push_back(d.edit(ops::createTrack(d.doc(), d.store.ids(), TrackKind::Audio, {}, name)).tracks.at(0));
  for (const TrackId t : tracks) {
    const DeviceId u = d.edit(ops::addDevice(d.doc(), d.store.ids(), t, "module:utility", DeviceKind::AudioEffect)).devices.at(0);
    d.edit(ops::groupDevices(d.doc(), d.store.ids(), std::vector<DeviceId>{u}));
  }
  std::optional<VoiceContexts> voices;
  const uint64_t from = voiceContextWalks();
  std::vector<std::vector<RackInfo>> got;
  for (const TrackId t : tracks) got.push_back(findRacks(d.doc(), *findTrackPtr(d.doc(), t), voices));
  CHECK(voiceContextWalks() - from == 1);
  for (size_t i = 0; i < tracks.size(); ++i) {
    const std::vector<RackInfo> want = findRacks(d.doc(), *findTrackPtr(d.doc(), tracks[i]));
    REQUIRE(want.size() == 1);
    REQUIRE(got[i].size() == 1);
    CHECK(got[i][0].id == want[0].id);
    CHECK(got[i][0].instrument == want[0].instrument);
    CHECK(got[i][0].chains.at(0).devices == want[0].chains.at(0).devices);
  }
}

TEST_CASE("racks: sameRackBlocks tells values from blocks: a knob, a cable's depth and a name are none; a role, a slot, a move are") {
  Doc d;
  const DeviceId u = d.module("utility"), other = d.module("utility");
  const DeviceId rack = d.edit(ops::groupDevices(d.doc(), d.store.ids(), std::vector<DeviceId>{u})).devices.at(0);
  DeviceId gain;
  for (const DevicePtr& x : findTrackPtr(d.doc(), d.track)->devices)
    if (x->name == "Gain" && groupContains(findTrackPtr(d.doc(), d.track)->devices, u, x->id)) gain = x->id;
  REQUIRE(gain.valid());
  d.edit(ops::mapMacro(d.doc(), d.store.ids(), rack, 0, gain, std::string(kValueParam)));
  const RackInfo r = rackOf(d.doc(), rack).value();
  REQUIRE(r.mappings.size() == 1);
  const Snapshot was = d.store.current();
  CHECK(sameRackBlocks(*was, *was));
  d.edit(ops::setMacroValue(d.doc(), rack, 0, 100.0));
  d.edit(ops::setWireAmount(d.doc(), r.mappings[0].wire, 0.25));
  REQUIRE(d.store.dispatch(RenameDevice{other, "Other"}).ok());
  CHECK(d.store.current() != was);
  CHECK(sameRackBlocks(*was, d.doc()));
  const Snapshot same = d.store.current();
  REQUIRE(d.store.dispatch(SetDeviceSetting{r.macros[0].block, std::string(kMacroSetting), 2.0}).ok());
  CHECK_FALSE(sameRackBlocks(*same, d.doc()));
  REQUIRE(d.store.undo());
  CHECK(sameRackBlocks(*same, d.doc()));
  d.edit(ops::moveIntoChain(d.doc(), d.store.ids(), other, kAppend, r.chains.at(0).id));
  CHECK_FALSE(sameRackBlocks(*same, d.doc()));
}

TEST_CASE("racks: grouping and pasting devices walk the track for its racks as often for 12 as for 3") {
  std::vector<uint64_t> grouped, pasted;
  for (const size_t n : {size_t{3}, size_t{12}}) {
    Doc d;
    std::vector<DeviceId> devs;
    for (size_t i = 0; i < n; ++i) devs.push_back(d.module("utility"));
    uint64_t from = rackWalks();
    const auto g = ops::groupDevices(d.doc(), d.store.ids(), devs);
    grouped.push_back(rackWalks() - from);
    REQUIRE_MESSAGE(g.ok(), (g.ok() ? std::string() : g.error().message));
    const auto set = ops::copyDevices(d.doc(), devs);
    REQUIRE(set.ok());
    from = rackWalks();
    const auto e = ops::pasteDevices(d.doc(), d.store.ids(), d.track, *set, kAppend);
    pasted.push_back(rackWalks() - from);
    d.edit(e);
    CHECK(mainPath(d.doc(), *findTrackPtr(d.doc(), d.track)).blocks.size() == 2 * n);
  }
  CHECK(grouped[0] == grouped[1]);
  CHECK(pasted[0] == pasted[1]);
}

namespace {
double msOf(const std::function<void()>& f) {
  const auto t0 = std::chrono::steady_clock::now();
  f();
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}
}  // namespace

// Wall-clock (perf tier). Before FD.8, in a release build: Hall → Plate at 16 lanes 6.5 s to build and 0.55 s to
// dispatch, N 8 → 16 12.6 s and 0.87 s (every AddDevice re-checked the whole list, pair by pair).
TEST_CASE("FD.8 runs: a Reverb's preset and N at 16 lanes build and dispatch within a few frames" * doctest::test_suite("perf")) {
  for (const bool lanesChange : {false, true}) {
    Doc d;
    const DeviceId r = d.module("reverb");
    ops::ReverbChange first;
    first.lanes = lanesChange ? 8 : 16;
    d.edit(ops::setReverb(d.doc(), d.store.ids(), r, first));
    ops::ReverbChange c;
    if (lanesChange) c.lanes = 16;
    else c.preset = ReverbPreset::Plate;
    pq::Result<ops::Edit> e = pq::Error{};
    const double build = msOf([&] { e = ops::setReverb(d.doc(), d.store.ids(), r, c); });
    REQUIRE(e.ok());
    const double dispatch = msOf([&] { REQUIRE(d.store.dispatch(e->command).ok()); });
    MESSAGE(std::string(lanesChange ? "N 8 -> 16" : "Hall -> Plate at 16 lanes") << ": the op " << build << " ms, its dispatch " << dispatch << " ms ("
                                                                    << std::get<Batch>(e->command.v).commands.size() << " steps)");
    CHECK(build < 60.0);
    CHECK(dispatch < 30.0);
  }
}
