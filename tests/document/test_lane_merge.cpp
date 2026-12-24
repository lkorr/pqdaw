// BR25.A (ticket 2026-12-23_23-39-19: three mono delays through an "All" frame into a Stereo Imager, refused; pq/document/lanes.h
// "MERGED cables", lower.h "Lane cables" MERGE): lanes that end where one stereo signal is taken are merged there.
//   patch       laneMergePatch(W): what a Merge module of W lanes computes, as many operations, stereo out, for every W
//   estimate    a cable of 3 mono lanes into every catalogue module that takes a left / right pair is merged, the module is
//               not bound and not on the cable, and nothing after it is; a module that runs per lane is not merged
//   sidechain   a cable into the Sidechain input of such a module is merged too
//   engines     merged at a bare engine's and a plugin's input, not at an engine's or a value block's control
//   ends        merged at the mixer of the own track, another track's, an Audio In; never where a stereo cable arrives
//   groups      a user's group that only passes its In on: the lanes go in and are merged where they are read, once each;
//               its Mix has the lanes merged for the dry signal (`narrowed`); switched off, it passes the lanes
//   kinds       stereo lanes run per lane where that works and are merged where it does not; both kinds into one device
//   lowering    one LanesMerge3 before ONE Stereo Imager, no bound variant; the Merge put there by hand gives as many
//   compiled    the compiler, which refused these cables, takes each of them, straight into the mixer too; a sample costs as
//               many operations as with the Merge put there by hand
//   refused     a lane module set to another number, two counts at one block, a block that computes on one channel
#include <doctest/doctest.h>

#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/audio_in.h"
#include "pq/document/commands.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/lanes.h"
#include "pq/document/lower.h"
#include "pq/document/model.h"
#include "pq/document/modules.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/plugin_devices.h"
#include "pq/document/store.h"
#include "pq/engine/project_compile.h"
#include "pq/graph/atoms.h"
#include "pq/graph/schedule.h"

using namespace pq::doc;
namespace graph = pq::graph;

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
    track = newTrack("A");
  }
  const Project& doc() const { return *store.current(); }
  ops::Edit edit(const pq::Result<ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    const pq::Status st = store.dispatch(e->command);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    return *e;
  }
  TrackId newTrack(const char* name) { return edit(ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, name)).tracks.at(0); }
  // A lane module (its group), off the path.
  DeviceId lanes(LaneModule kind, uint32_t n, bool stereo = false) {
    IdSource local;
    LaneModuleOptions o;
    o.lanes = n;
    o.stereo = stereo;
    return edit(ops::pasteBlocks(doc(), store.ids(), track, laneModuleBlocks(local, kind, o))).devices.at(0);
  }
  DeviceId module(std::string_view key) { return test_blocks::addModule(store, track, key, ops::kOffPath); }
  DeviceId block(std::string_view patch) {
    return edit(ops::addDevice(doc(), store.ids(), track, std::string(patch), DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  }
  WireId wire(DeviceId from, std::string_view port, DeviceId to, std::string_view param) {
    Wire w;
    w.from = from;
    w.port = std::string(port);
    w.to = to;
    w.param = std::string(param);
    return add(std::move(w));
  }
  WireId add(Wire w) {
    w.id = store.ids().wire();
    w.law = WireLaw::Raw;
    const pq::Status st = store.dispatch(AddWire{w});
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    return w.id;
  }
  // The group of a block set pasted off the path that holds nothing: a user's group ("Rack").
  DeviceId group() {
    IdSource local;
    BlockSet set;
    auto g = std::make_shared<Device>(*makeGroup(local.device()));
    g->name = "Rack";
    set.devices.push_back(std::move(g));
    return edit(ops::pasteBlocks(doc(), store.ids(), track, set)).devices.at(0);
  }
  void into(DeviceId d, DeviceId g) { REQUIRE(store.dispatch(SetDeviceGroup{d, g}).ok()); }
  LoweredProject lowered() const {
    LowerOptions lo;
    lo.library = &library().library();
    lo.devices = &library();
    lo.clipSlotOf = [](TrackId) { return 0u; };
    lo.pluginSlotOf = [](DeviceId) { return 1u; };
    auto low = lower(doc(), lo);
    REQUIRE_MESSAGE(low.ok(), (low.ok() ? std::string() : low.error().message));
    return std::move(*low);
  }
  std::map<std::string, uint32_t> calls() const {  // the subcircuit calls of every track's patch, by callee
    std::map<std::string, uint32_t> n;
    for (const auto& lp : lowered().patches)
      for (graph::NodeIndex i = 0; i < lp->patch.nodeCount(); ++i)
        if (lp->patch.node(i).kind == graph::NodeKind::Subcircuit) ++n[lp->patch.subcircuit(i).patch];
    return n;
  }
};
uint32_t merges(const std::map<std::string, uint32_t>& calls) {
  uint32_t n = 0;
  for (const auto& [name, count] : calls)
    if (name.starts_with("LanesMerge")) n += count;
  return n;
}
uint32_t boundVariants(const std::map<std::string, uint32_t>& calls) {
  uint32_t n = 0;
  for (const auto& [name, count] : calls)
    if (name.starts_with("GroupIn")) n += count;
  return n;
}

// Every unit compiled: the error ("": none) and the operations of all their schedules.
struct Compiled {
  std::string error;
  size_t ops = 0;
};
Compiled compiled(const Doc& d) {
  const LoweredProject low = d.lowered();
  pq::engine::ProjectCompileOptions co;
  co.sampleRate = 48000.0;
  co.maxBlockFrames = 1024;
  pq::engine::ProjectCompiler compiler(co);
  auto build = compiler.build(low.graph);
  Compiled c;
  if (!build.ok()) {
    c.error = build.error().message;
    return c;
  }
  for (uint32_t u = 0; u < compiler.numUnits(); ++u) c.ops += compiler.unit(u).schedule->ops.size();
  return c;
}
// On the path: a Lanes module of 3, a Merge of 3 when `byHand`, the module `key` ("": none).
void onPath(Doc& d, bool byHand, std::string_view key) {
  const DeviceId fan = test_blocks::addModule(d.store, d.track, "lanes", 0);
  d.edit(ops::setLaneCount(d.doc(), d.store.ids(), fan, 3));
  if (byHand) {
    const DeviceId merge = test_blocks::addModule(d.store, d.track, "merge", 1);
    if (laneModuleInfo(d.doc(), merge)->lanes != 3) d.edit(ops::setLaneCount(d.doc(), d.store.ids(), merge, 3));
  }
  if (!key.empty()) (void)test_blocks::addModule(d.store, d.track, key, byHand ? 2 : 1);
}

}  // namespace

TEST_CASE("BR25.A laneMergePatch: the Merge module's operations for every number of lanes") {
  for (uint16_t w = 3; w <= 16; ++w) {
    CAPTURE(w);
    const graph::Patch& p = laneMergePatch(w);
    CHECK(&laneMergePatch(w) == &p);
    CHECK(p.name() == "LanesMerge" + std::to_string(w));
    CHECK(library().library().find(p.name()) == &p);  // (no lowering needs a library of its own for it)
    std::map<std::string, uint32_t> patch, module;
    for (graph::NodeIndex i = 0; i < p.nodeCount(); ++i)
      if (p.node(i).kind == graph::NodeKind::Atom) ++patch[std::string(graph::atomSignature(p.node(i).atom).name)];
    IdSource ids;
    LaneModuleOptions o;
    o.lanes = w;
    for (const DevicePtr& d : laneModuleBlocks(ids, LaneModule::Merge, o).devices)
      if (isAtomDevice(*d)) ++module[std::string(atomDeviceName(*d))];
    for (const char* op : {"add", "mul"}) {
      CAPTURE(op);
      CHECK(patch[op] == module[op]);
    }
    CHECK(patch["add"] == static_cast<uint32_t>(w % 2 == 0 ? w - 2 : w - 1));
    CHECK(patch["mul"] == static_cast<uint32_t>(w % 2 == 0 ? 2 : 3));
  }
  // Stereo lanes: the same W, the same circuit.
  CHECK(laneMergePatch(64).name() == "LanesMerge64");
}

TEST_CASE("BR25.A laneWidths: 3 mono lanes into every module that takes a left / right pair are merged before it") {
  for (const char* key : {"stereo_imager", "convolution", "chorus", "phaser", "utility", "compressor", "limiter", "envelope_follower", "auto_pan",
                          "auto_filter", "eq_three", "transient_detector", "multiband_split", "reverb", "lanes"}) {
    CAPTURE(key);
    Doc d;
    const DeviceId pack = d.lanes(LaneModule::Pack, 3);
    const DeviceId m = d.module(key), next = d.module("utility");
    const WireId in = d.wire(pack, kMainPort, m, kMainPort);
    const WireId after = d.wire(m, kMainPort, next, kMainPort);
    const LaneWidths w = laneWidths(d.doc());
    CHECK(w.of(in) == 3);
    CHECK(w.mergeOf(in) == 3);
    CHECK(w.boundOf(m) == 0);
    CHECK(w.onOf(m) == 0);
    CHECK(w.replicatedOf(m) == 0);
    CHECK(w.conflicts.empty());
    const uint16_t out = std::string_view(key) == "lanes" ? uint16_t{8} : uint16_t{0};  // (a Lanes module makes 8 of them again)
    CHECK(w.of(after) == out);
    CHECK(w.mergeOf(after) == out);
  }
  // The Sidechain input of such a module takes a pair as well.
  for (const char* key : {"compressor", "envelope_follower", "auto_filter", "transient_detector"}) {
    CAPTURE(key);
    Doc d;
    const DeviceId m = d.module(key), side = test_blocks::member(d.doc(), m, "Sidechain");
    DeviceId group;  // (the value block that switches it on has the same name)
    for (const Device* x : groupMembersDeep(findDevice(d.doc(), m).track->devices, m))
      if (isGroupDevice(*x) && x->name == "Sidechain") group = x->id;
    REQUIRE(side.valid());
    REQUIRE(group.valid());
    d.wire(d.module("utility"), kMainPort, m, kMainPort);
    const WireId in = d.wire(d.lanes(LaneModule::Pack, 3), kMainPort, group, kMainPort);
    const WireId after = d.wire(m, kMainPort, d.module("utility"), kMainPort);
    const LaneWidths w = laneWidths(d.doc());
    CHECK(w.mergeOf(in) == 3);
    CHECK(w.merged.size() == 1);
    CHECK(w.of(after) == 0);
    CHECK(w.bound.empty());
    Wire end;
    end.from = m;
    end.mixer = d.track;
    d.add(std::move(end));
    d.edit(ops::setDeviceParam(d.doc(), side, std::string(kValueParam), 1.0));  // Sidechain on
    CHECK(compiled(d).error == "");
  }
  // Modules that take any width run per lane: nothing merged.
  for (const char* key : {"delay_tap", "saturator", "eq", "vca", "spectrum"}) {
    CAPTURE(key);
    Doc d;
    const DeviceId m = d.module(key);
    const WireId in = d.wire(d.lanes(LaneModule::Pack, 3), kMainPort, m, kMainPort);
    const WireId after = d.wire(m, kMainPort, d.lanes(LaneModule::Merge, 3), kMainPort);
    const LaneWidths w = laneWidths(d.doc());
    CHECK(w.mergeOf(in) == 0);
    CHECK(w.onOf(m) == 3);
    CHECK(w.of(after) == 3);
    CHECK(w.merged.empty());
  }
  // A stereo cable: nothing at all (a project without lane cables lowers to what it did).
  Doc d;
  d.wire(d.module("utility"), kMainPort, d.module("stereo_imager"), kMainPort);
  CHECK(laneWidths(d.doc()).empty());
}

TEST_CASE("BR25.A laneWidths: merged at an engine's and a plugin's input, a mixer, an Audio In; never into a control") {
  Doc d;
  const DeviceId pack = d.lanes(LaneModule::Pack, 3);
  const DeviceId noise = d.block("meta:noise");
  const DeviceId value = d.block(kValueDevice);
  PluginRef ref;
  ref.format = "vst3", ref.uid = "test", ref.name = "Test";
  const DeviceId plugin = d.edit(ops::addPluginDevice(d.doc(), d.store.ids(), d.track, ref, false, ops::kOffPath)).devices.at(0);
  const WireId intoNoise = d.wire(pack, kMainPort, noise, kMainPort);
  const WireId intoPlugin = d.wire(pack, kMainPort, plugin, kMainPort);
  const WireId intoValue = d.wire(pack, kMainPort, value, kValueParam);
  auto end = [&](TrackId mixer, TrackId record) {
    Wire w;
    w.from = pack;
    w.mixer = mixer;
    w.recordInput = record;
    return d.add(std::move(w));
  };
  const TrackId other = d.newTrack("B");
  const WireId intoOwn = end(d.track, {}), intoOther = end(other, {}), intoRecord = end({}, other);
  const LaneWidths w = laneWidths(d.doc());
  for (const WireId x : {intoNoise, intoPlugin, intoOwn, intoOther, intoRecord}) {
    CAPTURE(x.value);
    CHECK(w.of(x) == 3);
    CHECK(w.mergeOf(x) == 3);
  }
  CHECK(w.of(intoValue) == 3);
  CHECK(w.mergeOf(intoValue) == 0);
  CHECK(w.bound.empty());
  // Every one of them lowers, and compiles.
  CHECK(compiled(d).error == "");
  const std::map<std::string, uint32_t> calls = d.calls();
  CHECK(calls.count("LanesMerge3") == 1);
  CHECK(boundVariants(calls) == 0);
  for (const WireState& s : wireStates(d.doc(), library())) {
    CAPTURE(s.id.value);
    CHECK(s.status != WireStatus::Refused);
  }
}

TEST_CASE("BR25.A groups: one that only passes its In on lets the lanes in, each reader merges its own; switched off it passes them") {
  Doc d;
  const DeviceId pack = d.lanes(LaneModule::Pack, 3), rack = d.group();
  const DeviceId imager = d.module("stereo_imager"), tap = d.module("delay_tap"), util = d.module("utility");
  for (const DeviceId x : {imager, tap}) d.into(x, rack);
  const WireId in = d.wire(pack, kMainPort, rack, kMainPort);
  const WireId a = d.wire(rack, kGroupInPort, tap, kMainPort);
  const WireId b = d.wire(tap, kMainPort, imager, kMainPort);
  d.wire(imager, kMainPort, rack, kGroupOutPort);
  const WireId out = d.wire(rack, kMainPort, util, kMainPort);
  {
    const LaneWidths w = laneWidths(d.doc());
    CHECK(w.mergeOf(in) == 0);   // the Delay Tap in it runs per lane
    CHECK(w.of(a) == 3);
    CHECK(w.mergeOf(b) == 3);    // the Stereo Imager after it takes them merged
    CHECK(w.merged.size() == 1);
    CHECK(w.boundOf(rack) == 0);
    CHECK(w.of(out) == 0);
    CHECK(w.narrowOf(rack) == 3);  // its Mix: the dry signal has to be merged too
    CHECK(w.narrowOf(tap) == 0);
    Wire end;
    end.from = util;
    end.mixer = d.track;
    d.add(std::move(end));
    CHECK(compiled(d).error == "");
    d.edit(ops::addGroupMix(d.doc(), d.store.ids(), rack, 0.5));
    CHECK(laneWidths(d.doc()).narrowOf(rack) == 3);
    CHECK(compiled(d).error == "");
  }
  REQUIRE(d.store.dispatch(SetDeviceActive{rack, false}).ok());
  {
    const LaneWidths w = laneWidths(d.doc());
    CHECK(w.of(out) == 3);  // it passes the lanes: merged by the Utility after it
    CHECK(w.mergeOf(out) == 3);
    CHECK(w.narrowOf(rack) == 0);
  }
  // A module that takes a pair, switched off: the same.
  Doc e;
  const DeviceId m = e.module("stereo_imager");
  const WireId i = e.wire(e.lanes(LaneModule::Pack, 3), kMainPort, m, kMainPort);
  const WireId o = e.wire(m, kMainPort, e.module("utility"), kMainPort);
  CHECK(laneWidths(e.doc()).mergeOf(i) == 3);
  REQUIRE(e.store.dispatch(SetDeviceActive{m, false}).ok());
  CHECK(laneWidths(e.doc()).mergeOf(i) == 0);
  CHECK(laneWidths(e.doc()).mergeOf(o) == 3);
}

TEST_CASE("BR25.A kinds: stereo lanes run per lane where that works, else they are merged; both kinds meet in one stereo device") {
  Doc d;
  const DeviceId stereo = d.lanes(LaneModule::Pack, 4, true);
  const DeviceId imager = d.module("stereo_imager"), reverb = d.module("reverb");
  const WireId a = d.wire(stereo, kMainPort, imager, kMainPort), b = d.wire(stereo, kMainPort, reverb, kMainPort);
  {
    const LaneWidths w = laneWidths(d.doc());
    CHECK(w.replicatedOf(imager) == 4);
    CHECK(w.mergeOf(a) == 0);
    CHECK(w.mergeOf(b) == 8);  // (the Reverb has a number of lanes of its own: once, on the sum)
    CHECK(w.boundOf(reverb) == 0);
  }
  // Mono lanes into the same Reverb as well: two merged signals, summed as two stereo cables are.
  const WireId c = d.wire(d.lanes(LaneModule::Pack, 3), kMainPort, reverb, kMainPort);
  const LaneWidths w = laneWidths(d.doc());
  CHECK(w.mergeOf(b) == 8);
  CHECK(w.mergeOf(c) == 3);
  CHECK(w.conflicts.empty());
  for (const DeviceId x : {imager, reverb}) {
    Wire end;
    end.from = x;
    end.mixer = d.track;
    d.add(std::move(end));
  }
  CHECK(compiled(d).error == "");
}

TEST_CASE("BR25.A lowering: one merge and ONE Stereo Imager for three lanes, as with a Merge put there by hand") {
  auto build = [](bool byHand, const char* key) {
    Doc d;
    onPath(d, byHand, key);
    return d.calls();
  };
  for (const char* key : {"stereo_imager", "chorus"}) {
    CAPTURE(key);
    const std::map<std::string, uint32_t> own = build(false, key), hand = build(true, key);
    REQUIRE(own.count("LanesMerge3") == 1);
    CHECK(own.at("LanesMerge3") == 1);
    CHECK(merges(own) == 1);
    CHECK(boundVariants(own) == 0);
    CHECK(merges(hand) == 0);
    // Every block of the device is called as often as behind the Merge (once), none per lane. (By the callee's name without
    // its digits: one made for a block has the block's id in it.)
    auto kinds = [](const std::map<std::string, uint32_t>& calls) {
      std::map<std::string, uint32_t> n;
      for (const auto& [name, count] : calls) {
        if (name.starts_with("LanesMerge")) continue;
        std::string kind;
        for (const char ch : name)
          if (ch < '0' || ch > '9') kind += ch;
        n[kind] += count;
      }
      return n;
    };
    std::map<std::string, uint32_t> behind = kinds(hand);
    for (const auto& [kind, n] : kinds(own)) {
      CAPTURE(kind);
      CHECK(n <= behind[kind]);
    }
  }
}

TEST_CASE("BR25.A compiled: every stereo device after three lanes compiles and costs what it does behind a Merge") {
  for (const char* key : {"", "stereo_imager", "convolution", "chorus", "phaser", "utility", "compressor", "limiter", "envelope_follower", "auto_pan",
                          "auto_filter", "eq_three", "transient_detector", "multiband_split", "reverb", "noise"}) {
    CAPTURE(key);
    Doc own, hand;
    onPath(own, false, key);
    onPath(hand, true, key);
    const Compiled a = compiled(own), b = compiled(hand);
    CHECK(a.error == "");
    CHECK(b.error == "");
    CHECK(a.ops == b.ops);
    CHECK(a.ops > 0);
  }
}

TEST_CASE("BR25.A what stays refused: a lane module set to another number, two counts at one block, a block on one channel") {
  Doc d;
  const DeviceId pack = d.lanes(LaneModule::Pack, 3), merge = d.lanes(LaneModule::Merge, 2);
  const WireId a = d.wire(pack, kMainPort, merge, kMainPort);
  const LaneWidths w = laneWidths(d.doc());
  CHECK(w.boundOf(merge) == 2);
  CHECK(w.mergeOf(a) == 0);
  Wire end;
  end.from = merge;
  end.mixer = d.track;
  d.add(std::move(end));
  CHECK(compiled(d).error.find("ch(3) into stereo input") != std::string::npos);  // the compiler still says no here
  const LaneRefusalCable c = laneRefusalCable(d.doc(), w, a);
  CHECK((c.laneModule && !c.stereoLanes));
  CHECK(laneRefusal("width mismatch: ch(3) into stereo input 'x' of 'd3'", c) == "3 lanes into a module set to 2 lanes: set its lane count to 3");
  CHECK(laneRefusal("width mismatch: ch(3) into mono input 'x' of 'd3' (atom widen, #5)", {}) ==
        "3 lanes into a mono input: take one of them first (an Unpack module)");
}
