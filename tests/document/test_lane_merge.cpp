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
// BR25.A2 (lanes.h "REPLICATED GROUPS"; the end of this file): N lanes on a CONTROL of a module that takes left and right apart run it
// once per lane (every such module of a list, both kinds, chains, loops, by way of a control inside, its Mix), or are refused
// with a reason; a Merge, an Unpack or a Matrix nobody has set or used takes the number of lanes of the cable wired into it.
// BR25.A3 (lane_replicate.h "Shared, not copied"): an analyser of any type put inside a module does not change how the module takes
// lanes; it reads one signal as it is (no operation for it) and lanes that differ merged.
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
#include "pq/document/scan_count.h"
#include "pq/document/store.h"
#include "pq/engine/project_compile.h"
#include "pq/graph/atoms.h"
#include "pq/graph/schedule.h"
#include "pq/meta/registry.h"
#include "pq/meta/type.h"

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
// On the path: a Lanes module of 3, a Merge of 3 when `byHand`, the module `key` ("": none), wired there whatever it gives.
void onPath(Doc& d, bool byHand, std::string_view key) {
  const DeviceId fan = test_blocks::addModule(d.store, d.track, "lanes", 0);
  d.edit(ops::setLaneCount(d.doc(), d.store.ids(), fan, 3));
  if (byHand) {
    const DeviceId merge = test_blocks::addModule(d.store, d.track, "merge", 1);
    if (laneModuleInfo(d.doc(), merge)->lanes != 3) d.edit(ops::setLaneCount(d.doc(), d.store.ids(), merge, 3));
  }
  if (!key.empty()) (void)test_blocks::appendAfter(d.store, d.track, std::string(kModuleItemPrefix) + std::string(key));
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
                          "auto_filter", "eq_three", "transient_detector", "multiband_split", "multiband_compressor", "reverb", "lanes"}) {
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
                          "auto_filter", "eq_three", "transient_detector", "multiband_split", "multiband_compressor", "reverb", "noise"}) {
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

// ---- BR25.A2: lanes on a CONTROL of a module that takes left and right apart (lanes.h LaneWidths::replicated, refused) ------

namespace {

// `in` (invalid: nothing) → the module `key`; `lanes` → its control `knob`; the module → its track's mixer.
struct Driven {
  DeviceId module, control;
  WireId in, lanes, out;
};
Driven driven(Doc& d, std::string_view key, std::string_view knob, DeviceId in, DeviceId lanes) {
  Driven x;
  x.module = d.module(key);
  x.control = test_blocks::member(d.doc(), x.module, std::string(knob));
  REQUIRE(x.control.valid());
  if (in.valid()) x.in = d.wire(in, kMainPort, x.module, kMainPort);
  x.lanes = d.wire(lanes, kMainPort, x.control, kValueParam);
  Wire end;
  end.from = x.module, end.mixer = d.track;
  x.out = d.add(std::move(end));
  return x;
}
WireRefusal refusalOf(const LoweredProject& low, WireId w) {
  for (const WireState& s : low.wires)
    if (s.id == w && s.status == WireStatus::Refused) return s.reason;
  return WireRefusal::None;
}
constexpr LaneShape kThree{3, true};

}  // namespace

TEST_CASE("BR25.A2 lanes on a control: a module that takes left and right apart runs once per lane") {
  for (const auto& [key, knob] : {std::pair{"utility", "Gain"}, {"utility", "Balance"}, {"stereo_imager", "Wide"}, {"convolution", "Low Cut"}, {"auto_pan", "Amount"}}) {
    CAPTURE(key);
    CAPTURE(knob);
    Doc d;
    const DeviceId pack = d.lanes(LaneModule::Pack, 3), stereo = d.module("utility");
    const Driven x = driven(d, key, knob, stereo, pack);
    const LaneWidths w = laneWidths(d.doc());
    CHECK(w.replicatedOf(x.module) == 3);
    CHECK(w.onShape(x.module) == kThree);
    CHECK(w.shapeOf(x.lanes) == LaneShape{3, false});  // (the cable is what it was)
    CHECK(w.fanOf(x.lanes) == 6);
    CHECK(w.fanOf(x.in) == 6);
    CHECK(w.shapeOf(x.out) == kThree);
    CHECK(w.mergeOf(x.out) == 6);
    CHECK(w.conflicts.empty());
    CHECK(w.refused.empty());
    CHECK(refusalOf(d.lowered(), x.lanes) == WireRefusal::None);
    const Compiled c = compiled(d);
    CHECK_MESSAGE(c.error.empty(), c.error);
  }
  // Modules that do not: once, on three channels, as before.
  for (const auto& [key, knob] : {std::pair{"saturator", "Drive"}, {"compressor", "Threshold"}}) {
    CAPTURE(key);
    Doc d;
    const DeviceId pack = d.lanes(LaneModule::Pack, 3), stereo = d.module("utility");
    const Driven x = driven(d, key, knob, stereo, pack);
    const LaneWidths w = laneWidths(d.doc());
    CHECK(w.replicated.empty());
    CHECK(w.shapeOf(x.out) == LaneShape{3, false});
    CHECK(w.fanOf(x.lanes) == 0);
    CHECK(compiled(d).error.empty());
  }
}

TEST_CASE("BR25.A2 what the main input gets: nothing, as many mono or stereo lanes, another number; lanes of either kind on the control") {
  for (const bool kind : {false, true})
    for (const int in : {0, 1, 2}) {
      CAPTURE(kind);
      CAPTURE(in);
      Doc d;
      const DeviceId lanes = d.lanes(LaneModule::Pack, 3, kind);
      const DeviceId from = in == 0 ? DeviceId{} : d.lanes(LaneModule::Pack, 3, in == 2);
      const Driven x = driven(d, "utility", "Gain", from, lanes);
      const LaneWidths w = laneWidths(d.doc());
      CHECK(w.replicatedOf(x.module) == 3);
      CHECK(w.shapeOf(x.out) == kThree);
      if (in != 0) CHECK(w.mergeOf(x.in) == 0);
      if (in != 0) CHECK(w.fanOf(x.in) == (in == 1 ? 6 : 0));  // mono lane k: run k's signal
      CHECK(w.conflicts.empty());
      CHECK(w.refused.empty());
      const Compiled c = compiled(d);
      CHECK_MESSAGE(c.error.empty(), c.error);
    }
  {  // four lanes at the input, three on the control: the control's cable is refused, the input is merged as without it
    Doc d;
    const DeviceId lanes = d.lanes(LaneModule::Pack, 3), four = d.lanes(LaneModule::Pack, 4);
    const Driven x = driven(d, "utility", "Gain", four, lanes);
    const LaneWidths w = laneWidths(d.doc());
    CHECK(w.refused == std::vector<WireId>{x.lanes});
    CHECK(w.replicated.empty());
    CHECK(w.mergeOf(x.in) == 4);
    CHECK(w.of(x.out) == 0);
    CHECK(refusalOf(d.lowered(), x.lanes) == WireRefusal::LaneControl);
    CHECK(compiled(d).error.empty());
  }
}

TEST_CASE("BR25.A2 the lanes go on: the next module runs per lane; the same mono lanes on its control are no conflict; a loop settles") {
  for (const auto& [key, knob] : {std::pair{"saturator", "Drive"}, {"utility", "Gain"}, {"stereo_imager", "Wide"}, {"compressor", "Threshold"}})
    for (const bool also : {false, true}) {
      CAPTURE(key);
      CAPTURE(also);
      Doc d;  // (no module of the project is set to stereo lanes: the kind starts at the first Utility)
      const DeviceId lanes = d.lanes(LaneModule::Pack, 3), stereo = d.module("utility"), next = d.module(key);
      const Driven x = driven(d, "utility", "Gain", stereo, lanes);
      const WireId mid = d.wire(x.module, kMainPort, next, kMainPort);
      const WireId control = also ? d.wire(lanes, kMainPort, test_blocks::member(d.doc(), next, knob), kValueParam) : WireId{};
      Wire end;
      end.from = next, end.mixer = d.track;
      const WireId out = d.add(std::move(end));
      const LaneWidths w = laneWidths(d.doc());
      CHECK(w.shapeOf(mid) == kThree);
      CHECK(w.shapeOf(out) == kThree);
      CHECK(w.onShape(next) == kThree);
      CHECK(w.replicatedOf(next) == (std::string_view(key) == "saturator" ? 0 : 3));
      if (also) CHECK(w.fanOf(control) == 6);
      CHECK(w.conflicts.empty());
      CHECK(w.refused.empty());
      const Compiled c = compiled(d);
      CHECK_MESSAGE(c.error.empty(), c.error);
    }
  for (const bool through : {false, true}) {  // its own output on the same Gain, straight or through a Saturator
    CAPTURE(through);
    Doc d;
    const DeviceId lanes = d.lanes(LaneModule::Pack, 3), stereo = d.module("utility"), sat = d.module("saturator");
    const Driven x = driven(d, "utility", "Gain", stereo, lanes);
    if (through) d.wire(x.module, kMainPort, sat, kMainPort);
    const WireId back = d.wire(through ? sat : x.module, kMainPort, x.control, kValueParam);
    const LaneWidths w = laneWidths(d.doc());
    CHECK(w.replicatedOf(x.module) == 3);
    CHECK(w.shapeOf(x.out) == kThree);
    CHECK(w.shapeOf(back) == kThree);
    CHECK(w.refused.empty());
    const Compiled c = compiled(d);
    CHECK_MESSAGE(c.error.empty(), c.error);
  }
}

TEST_CASE("BR25.A2 the lanes come by way of another control or of a module inside; a stereo cable beside them on a control for both sides") {
  {  // a control of the module drives its Gain (a macro inside it): the lanes on the first are the reason
    Doc d;
    const DeviceId pack = d.lanes(LaneModule::Pack, 3), stereo = d.module("utility");
    const Driven x = driven(d, "utility", "Balance", stereo, pack);
    (void)d.wire(x.control, kValueOutput, test_blocks::member(d.doc(), x.module, "Gain"), kValueParam);
    const LaneWidths w = laneWidths(d.doc());
    CHECK(w.replicatedOf(x.module) == 3);
    CHECK(w.refused.empty());
    CHECK(compiled(d).error.empty());
  }
  // the Auto Filter: lanes on its Envelope Follower's EQ switch (which runs per lane first) reach the cutoffs of its two sides
  for (const char* knob : {"EQ On", "Sidechain", "Attack"}) {
    CAPTURE(knob);
    Doc d;
    const DeviceId pack = d.lanes(LaneModule::Pack, 3), stereo = d.module("utility");
    const Driven x = driven(d, "auto_filter", knob, stereo, pack);
    const LaneWidths w = laneWidths(d.doc());
    CHECK(w.replicatedOf(x.module) == 3);
    CHECK(w.shapeOf(x.out) == kThree);
    const Compiled c = compiled(d);
    CHECK_MESSAGE(c.error.empty(), c.error);
  }
  {  // Its Frequency takes the LFO's two sides: given to the lanes, as Q does it once, on three channels
    Doc d;
    const DeviceId pack = d.lanes(LaneModule::Pack, 3), stereo = d.module("utility");
    const Driven x = driven(d, "auto_filter", "Frequency", stereo, pack);
    const LaneWidths w = laneWidths(d.doc());
    CHECK(w.replicated.empty());
    CHECK(w.shapeOf(x.out) == LaneShape{3, false});
    const Compiled c = compiled(d);
    CHECK_MESSAGE(c.error.empty(), c.error);
  }
}

TEST_CASE("BR25.A2 lanes on the Mix: a stereo module runs per lane, a stereo dry signal is given to the lanes of the wet") {
  auto mixOf = [](const Doc& d, DeviceId m) { return test_blocks::member(d.doc(), m, "Mix"); };
  for (const char* key : {"utility", "stereo_imager"}) {  // stereo dry and wet
    CAPTURE(key);
    Doc d;
    const DeviceId pack = d.lanes(LaneModule::Pack, 3), stereo = d.module("utility");
    const Driven x = driven(d, key, "Mix", stereo, pack);
    const LaneWidths w = laneWidths(d.doc());
    CHECK(w.replicatedOf(x.module) == 3);
    CHECK(w.shapeOf(x.out) == kThree);
    CHECK(w.refused.empty());
    CHECK(compiled(d).error.empty());
  }
  {  // three lanes come out of the module already: its Mix gives each its share, the stereo dry signal goes to them
    Doc d;
    const DeviceId pack = d.lanes(LaneModule::Pack, 3), stereo = d.module("utility");
    const Driven x = driven(d, "saturator", "Drive", stereo, pack);
    (void)d.edit(ops::setGroupMix(d.doc(), d.store.ids(), x.module, 0.5));
    const LaneWidths w = laneWidths(d.doc());
    CHECK(w.replicated.empty());
    CHECK(w.widenOf(x.module) == 3);
    CHECK(compiled(d).error.empty());
    REQUIRE(mixOf(d, x.module).valid());
    (void)d.wire(pack, kMainPort, mixOf(d, x.module), kValueParam);
    CHECK(laneWidths(d.doc()).replicated.empty());
    CHECK(compiled(d).error.empty());
  }
  {  // another number of lanes than the module's: refused at the Mix, the rest plays
    Doc d;
    const DeviceId pack = d.lanes(LaneModule::Pack, 3), stereo = d.module("utility");
    const Driven x = driven(d, "saturator", "Drive", stereo, pack);
    (void)d.edit(ops::setGroupMix(d.doc(), d.store.ids(), x.module, 0.5));
    const WireId odd = d.wire(d.lanes(LaneModule::Pack, 4), kMainPort, mixOf(d, x.module), kValueParam);
    CHECK(refusalOf(d.lowered(), odd) == WireRefusal::LaneControl);
    CHECK(refusalOf(d.lowered(), x.lanes) == WireRefusal::None);
    CHECK(compiled(d).error.empty());
  }
}

TEST_CASE("BR25.A2 refused with a reason where the module cannot run per lane: too many lanes, two numbers, a plugin inside") {
  {
    Doc d;
    const Driven x = driven(d, "utility", "Gain", d.module("utility"), d.lanes(LaneModule::Pack, 9));
    CHECK(laneWidths(d.doc()).refused == std::vector<WireId>{x.lanes});
    CHECK(refusalOf(d.lowered(), x.lanes) == WireRefusal::LaneControl);
    CHECK(compiled(d).error.empty());
  }
  {  // three lanes on Gain, four on Width: one of them plays
    Doc d;
    const Driven x = driven(d, "utility", "Gain", d.module("utility"), d.lanes(LaneModule::Pack, 3));
    const WireId other = d.wire(d.lanes(LaneModule::Pack, 4), kMainPort, test_blocks::member(d.doc(), x.module, "Width"), kValueParam);
    const LaneWidths w = laneWidths(d.doc());
    REQUIRE(w.refused.size() == 1);
    CHECK((w.refused[0] == x.lanes || w.refused[0] == other));
    CHECK(w.replicatedOf(x.module) == (w.refused[0] == x.lanes ? 4 : 3));
    CHECK(refusalOf(d.lowered(), w.refused[0]) == WireRefusal::LaneControl);
    CHECK(compiled(d).error.empty());
  }
  {
    Doc d;
    const Driven x = driven(d, "utility", "Gain", d.module("utility"), d.lanes(LaneModule::Pack, 3));
    PluginRef ref;
    ref.format = "vst3", ref.uid = "test", ref.name = "Test";
    d.into(d.edit(ops::addPluginDevice(d.doc(), d.store.ids(), d.track, ref, false, ops::kOffPath)).devices.at(0), x.module);
    CHECK(laneWidths(d.doc()).refused == std::vector<WireId>{x.lanes});
    CHECK(refusalOf(d.lowered(), x.lanes) == WireRefusal::LaneControl);
  }
}

TEST_CASE("BR25.A2 switched off: the lanes on its control do nothing, the module passes its input as it is (CP.8)") {
  for (const bool wide : {false, true}) {  // a stereo signal, three stereo lanes at its input
    CAPTURE(wide);
    Doc d;
    const DeviceId lanes = d.lanes(LaneModule::Pack, 3), from = wide ? d.lanes(LaneModule::Pack, 3, true) : d.module("utility");
    const Driven x = driven(d, "utility", "Gain", from, lanes);
    REQUIRE(d.store.dispatch(SetDeviceActive{x.module, false}).ok());
    LaneWidths w = laneWidths(d.doc());
    CHECK(w.replicated.empty());
    CHECK(w.refused.empty());
    CHECK(w.shapeOf(x.out) == (wide ? kThree : LaneShape{}));
    Compiled c = compiled(d);
    CHECK_MESSAGE(c.error.empty(), c.error);
    REQUIRE(d.store.dispatch(SetDeviceActive{x.module, true}).ok());  // on again: once per lane
    w = laneWidths(d.doc());
    CHECK(w.replicatedOf(x.module) == 3);
    c = compiled(d);
    CHECK_MESSAGE(c.error.empty(), c.error);
  }
}

TEST_CASE("BR25.A2 the lanes pulled out and put back: the module's own blocks keep their nodes (their state)") {
  Doc d;
  const Driven x = driven(d, "utility", "Gain", d.module("utility"), d.lanes(LaneModule::Pack, 3));
  auto nodes = [&] {
    std::map<uint32_t, std::string> found;  // node id → callee: every block of the document
    for (const auto& lp : d.lowered().patches)
      for (graph::NodeIndex i = 0; i < lp->patch.nodeCount(); ++i)
        if (lp->patch.node(i).kind == graph::NodeKind::Subcircuit) found[lp->patch.node(i).id.value] = lp->patch.subcircuit(i).patch;
    return found;
  };
  const auto with = nodes();
  const Wire cable = *findWire(d.doc(), x.lanes);
  REQUIRE(d.store.dispatch(RemoveWire{x.lanes}).ok());
  CHECK(laneWidths(d.doc()).replicated.empty());
  const auto without = nodes();
  size_t kept = 0;
  for (const auto& [id, callee] : without)
    if (const auto it = with.find(id); it != with.end() && it->second == callee) ++kept;
  CHECK(kept == without.size());
  REQUIRE(d.store.dispatch(AddWire{cable}).ok());
  CHECK(nodes() == with);
}

TEST_CASE("BR25.A2 a Merge, an Unpack or a Matrix at the number of lanes it was made with takes its cable's, in the same step") {
  auto shapeOf = [](const Doc& d, DeviceId m) {
    const Device* x = findDevice(d.doc(), m).device;
    return LaneShape{static_cast<uint16_t>(x->setting(kLaneCountSetting)->value), laneStereoOf(*x)};
  };
  for (const char* key : {"merge", "unpack", "matrix"})
    for (const LaneShape shape : {LaneShape{3, false}, LaneShape{4, true}, LaneShape{8, false}}) {
      CAPTURE(key);
      CAPTURE(shape.lanes);
      Doc d;
      const DeviceId pack = d.lanes(LaneModule::Pack, shape.lanes, shape.stereo), m = d.module(key);
      REQUIRE(shapeOf(d, m) == LaneShape{8, false});
      Wire w;
      w.from = pack, w.port = std::string(kMainPort), w.to = m, w.param = std::string(kMainPort);
      const WireId in = d.edit(ops::connect(d.doc(), d.store.ids(), w)).wires.at(0);
      CHECK(shapeOf(d, m) == shape);
      CHECK(shapeOf(d, pack) == shape);
      CHECK(laneWidths(d.doc()).bound.empty());
      CHECK(laneWidths(d.doc()).conflicts.empty());
      CHECK(findWire(d.doc(), in) != nullptr);
      REQUIRE(d.store.undo());
      CHECK(shapeOf(d, m) == LaneShape{8, false});
      CHECK(findWire(d.doc(), in) == nullptr);
    }
  Doc d;  // set by hand: it keeps its number, the cable is refused as before
  const DeviceId pack = d.lanes(LaneModule::Pack, 3), merge = d.lanes(LaneModule::Merge, 4);
  Wire w;
  w.from = pack, w.port = std::string(kMainPort), w.to = merge, w.param = std::string(kMainPort);
  d.edit(ops::connect(d.doc(), d.store.ids(), w));
  CHECK(shapeOf(d, merge) == LaneShape{4, false});
  CHECK(laneWidths(d.doc()).boundOf(merge) == 4);
  // In use already: an Unpack whose seventh lane is wired keeps its eight (and that cable), a Merge with a cable in it as well.
  const DeviceId unpack = d.module("unpack"), used = d.module("merge");
  const DeviceId seventh = laneModuleInfo(d.doc(), unpack)->roles.lane.at(6);
  const WireId out = d.wire(seventh, "out", d.module("utility"), kMainPort);
  (void)d.wire(d.lanes(LaneModule::Pack, 8), kMainPort, used, kMainPort);
  for (const DeviceId m : {unpack, used}) {
    w.to = m;
    d.edit(ops::connect(d.doc(), d.store.ids(), w));
    CHECK(shapeOf(d, m) == LaneShape{8, false});
  }
  CHECK(findWire(d.doc(), out) != nullptr);
}

TEST_CASE("BR25.A2 a module that takes its cable's lanes takes the ones after it along, and nothing that is in use goes for it") {
  auto shapeOf = [](const Doc& d, DeviceId m) {
    const Device* x = findDevice(d.doc(), m).device;
    return LaneShape{static_cast<uint16_t>(x->setting(kLaneCountSetting)->value), laneStereoOf(*x)};
  };
  auto connect = [](Doc& d, DeviceId from, DeviceId to) {
    Wire w;
    w.from = from, w.port = std::string(kMainPort), w.to = to, w.param = std::string(kMainPort);
    return d.edit(ops::connect(d.doc(), d.store.ids(), w)).wires.at(0);
  };
  constexpr LaneShape kUnset{8, false}, kMono{3, false};
  // A Matrix into an Unpack, neither ever set; `lane`: the Unpack's lane with a cable (kNoLane: none).
  constexpr size_t kNoLane = 99;
  for (const size_t lane : {kNoLane, size_t{1}, size_t{6}})
    for (const bool stereo : {false, true}) {
      CAPTURE(lane);
      CAPTURE(stereo);
      Doc d;
      const DeviceId pack = d.lanes(LaneModule::Pack, 3, stereo), matrix = d.module("matrix"), unpack = d.module("unpack");
      const WireId between = d.wire(matrix, kMainPort, unpack, kMainPort);
      const WireId out = lane == kNoLane ? WireId{} : d.wire(laneModuleInfo(d.doc(), unpack)->roles.lane.at(lane), "out", d.module("utility"), kMainPort);
      const size_t cables = wiresOf(d.doc()).size();
      const WireId in = connect(d, pack, matrix);
      const bool all = lane == kNoLane || (lane == 1 && !stereo);  // (another kind of lane is another jack: its cable would be made again)
      CHECK(shapeOf(d, matrix) == (all ? LaneShape{3, stereo} : kUnset));
      CHECK(shapeOf(d, unpack) == (all ? LaneShape{3, stereo} : kUnset));
      CHECK(findWire(d.doc(), in) != nullptr);
      CHECK(findWire(d.doc(), between) != nullptr);
      if (out.valid()) CHECK(findWire(d.doc(), out) != nullptr);
      CHECK(laneWidths(d.doc()).boundOf(matrix) == (all ? 0 : 8));  // (refused, as without this)
      REQUIRE(d.store.undo());
      CHECK(shapeOf(d, matrix) == kUnset);
      CHECK(shapeOf(d, unpack) == kUnset);
      CHECK(wiresOf(d.doc()).size() == cables);
      if (out.valid()) CHECK(findWire(d.doc(), out) != nullptr);
    }
  // A lane offset on a control between them: of a lane that stays it is no hindrance, of one that would go it is.
  for (const uint32_t lane : {1u, 6u}) {
    CAPTURE(lane);
    Doc d;
    const DeviceId pack = d.lanes(LaneModule::Pack, 3), matrix = d.module("matrix"), sat = d.module("saturator"), merge = d.module("merge");
    (void)d.wire(matrix, kMainPort, sat, kMainPort);
    (void)d.wire(sat, kMainPort, merge, kMainPort);
    const DeviceId drive = test_blocks::member(d.doc(), sat, "Drive");
    d.edit(ops::setLaneParam(d.doc(), drive, lane, 0.9));
    const uint32_t offsets = laneOffsetMask(*findDevice(d.doc(), drive).device);
    REQUIRE(offsets == 1u << lane);
    (void)connect(d, pack, matrix);
    for (const DeviceId m : {matrix, merge}) CHECK(shapeOf(d, m) == (lane == 1 ? kMono : kUnset));
    CHECK(laneOffsetMask(*findDevice(d.doc(), drive).device) == offsets);
  }
  // Modules that MAKE lanes on the same cable (a Lanes of eight that plays, a Pack) or one set by hand keep theirs: with another
  // number coming in, and with eight of the other kind.
  for (const auto& [other, count] : {std::pair{"lanes", 4u}, {"lanes", 8u}, {"lane_pack", 4u}, {"by hand", 4u}}) {
    CAPTURE(other);
    CAPTURE(count);
    Doc d;
    const bool byHand = std::string_view(other) == "by hand";
    const DeviceId pack = d.lanes(LaneModule::Pack, count, true), matrix = d.module("matrix"), sat = d.module("saturator");
    const DeviceId x = byHand ? d.lanes(LaneModule::Merge, 5) : d.module(other), merge = d.module("merge");
    (void)d.wire(matrix, kMainPort, sat, kMainPort);
    (void)d.wire(sat, kMainPort, merge, kMainPort);
    if (byHand) (void)d.wire(sat, kMainPort, x, kMainPort);
    else (void)d.wire(x, kMainPort, sat, kMainPort);
    (void)connect(d, pack, matrix);
    CHECK(shapeOf(d, matrix) == kUnset);
    CHECK(shapeOf(d, merge) == kUnset);
    CHECK(shapeOf(d, x) == (byHand ? LaneShape{5, false} : kUnset));
  }
  // Three mono lanes on a Utility's Gain come out as stereo lanes: a Merge takes those, the Pack stays what it is.
  Doc d;
  const DeviceId pack = d.lanes(LaneModule::Pack, 3), merge = d.module("merge");
  const Driven x = driven(d, "utility", "Gain", d.module("utility"), pack);
  const WireId in = connect(d, x.module, merge);
  CHECK(shapeOf(d, merge) == kThree);
  CHECK(shapeOf(d, pack) == kMono);
  const LaneWidths w = laneWidths(d.doc());
  CHECK(w.shapeOf(in) == kThree);
  CHECK((w.bound.empty() && w.conflicts.empty() && w.refused.empty()));
}

// ---- BR25.A3: analysers inside a module on lanes (lane_replicate.h "Shared, not copied", lanes.cpp groupTakes) ----------------

namespace {

// Analyser `type` put into `module`: in the cable at its In (`serial`: what read the In reads the analyser), or beside it.
void display(Doc& d, DeviceId module, const std::string& type, bool serial) {
  const DeviceId a = d.block(std::string(kMetaDevicePrefix) + type);
  d.into(a, module);
  std::vector<Wire> readers;
  for (const Wire& w : wiresOf(d.doc()))
    if (w.from == module && w.port == kGroupInPort) readers.push_back(w);
  REQUIRE(!readers.empty());
  if (serial)
    for (Wire w : readers) {
      REQUIRE(d.store.dispatch(RemoveWire{w.id}).ok());
      w.from = a, w.port = "out";
      (void)d.add(std::move(w));
    }
  (void)d.wire(module, kGroupInPort, a, "in");
}
// What drives the one engine of `type` in the track's patch: the operations (add, mul) right before it, from the last. Each
// runs at the engine's rate (its oversample region, or none: `region`).
std::string before(const Doc& d, const std::string& type, uint16_t* region = nullptr) {
  std::string found;
  uint32_t engines = 0;
  const LoweredProject low = d.lowered();
  for (const auto& lp : low.patches) {
    const graph::Patch& p = lp->patch;
    auto sourceOf = [&](graph::NodeIndex n) {
      for (const graph::Wire& w : p.wires())
        if (w.to == graph::PortRef{n, 0}) return w.from.node;
      return graph::NodeIndex{graph::kNone};
    };
    for (graph::NodeIndex n = 0; n < p.nodeCount(); ++n) {
      if (p.node(n).kind != graph::NodeKind::Subcircuit || !p.subcircuit(n).patch.starts_with("meta_" + type + "__")) continue;
      ++engines;
      if (region != nullptr) *region = p.node(n).region;
      for (graph::NodeIndex s = sourceOf(n); s != graph::kNone && p.node(s).kind == graph::NodeKind::Atom; s = sourceOf(s)) {
        if (p.node(s).atom == graph::atomId("mul")) found += "mul ";
        else if (p.node(s).atom == graph::atomId("add")) found += "add ";
        else break;
        CHECK(p.node(s).region == p.node(n).region);
      }
    }
  }
  CHECK(engines == 1);
  return found;
}

}  // namespace

TEST_CASE("BR25.A3 an analyser of any type at a module's input: the module takes lanes as without it; it reads one signal, or the lanes merged") {
  uint32_t types = 0;
  for (const pq::meta::Type* t : pq::meta::types()) {
    if (!t->analyser) continue;
    ++types;
    const std::string type(t->id);
    CAPTURE(type);
    for (const char* key : {"utility", "stereo_imager"})
      for (const bool serial : {false, true}) {
        if (type != "spectrum" && (serial || std::string_view(key) != "utility")) continue;  // (they are lowered alike)
        CAPTURE(key);
        CAPTURE(serial);
        {  // three lanes on a control: one signal at the input
          Doc d;
          const DeviceId pack = d.lanes(LaneModule::Pack, 3), stereo = d.module("utility");
          const Driven x = driven(d, key, std::string_view(key) == "utility" ? "Gain" : "Wide", stereo, pack);
          display(d, x.module, type, serial);
          const LaneWidths w = laneWidths(d.doc());
          CHECK(w.replicatedOf(x.module) == 3);
          CHECK(w.shapeOf(x.out) == kThree);
          CHECK(before(d, type) == "");
          CHECK(compiled(d).error == "");
        }
        {  // three stereo lanes into the module
          Doc d;
          const DeviceId pack = d.lanes(LaneModule::Pack, 3, true), m = d.module(key);
          (void)d.wire(pack, kMainPort, m, kMainPort);
          display(d, m, type, serial);
          CHECK(laneWidths(d.doc()).replicatedOf(m) == 3);
          CHECK(before(d, type) == "mul add add ");
          CHECK(compiled(d).error == "");
        }
        {  // three mono lanes: merged before it
          Doc d;
          const DeviceId pack = d.lanes(LaneModule::Pack, 3), m = d.module(key);
          const WireId in = d.wire(pack, kMainPort, m, kMainPort);
          display(d, m, type, serial);
          const LaneWidths w = laneWidths(d.doc());
          CHECK(w.replicated.empty());
          CHECK(w.mergeOf(in) == 3);
          CHECK(before(d, type) == "");
          CHECK(compiled(d).error == "");
        }
      }
  }
  CHECK(types >= 6);
}

TEST_CASE("BR25.A3 in an oversampled module the lanes are merged for a display where it runs: no rate converter for it") {
  Doc d;
  const DeviceId pack = d.lanes(LaneModule::Pack, 3, true), m = d.module("utility");
  (void)d.wire(pack, kMainPort, m, kMainPort);
  display(d, m, "spectrum", true);
  REQUIRE(d.store.dispatch(SetDeviceSetting{m, std::string(kGroupOversample), 1.0}).ok());
  REQUIRE(laneWidths(d.doc()).replicatedOf(m) == 3);
  uint16_t region = 0;
  CHECK(before(d, "spectrum", &region) == "mul add add ");
  CHECK(region != 0);
  CHECK(compiled(d).error == "");
}

// The groups' Mix blocks and what drives them are found in one pass over a track (it was one over its devices and one over the
// project's cables for each group: a quarter of the lowering of a song of 2,000 groups).
TEST_CASE("BR21.B lowering: every group finds its own Mix block, nested, full, driven or run per lane, in one pass per track") {
  // Each crossfade takes its dry signal, through a `latency` of its own, off the wet. (Other latencies align a cable with the
  // signal beside it, as the one into a Mix block here: they are not counted.)
  const auto fades = [](const Doc& d) {
    uint32_t n = 0;
    for (const auto& lp : d.lowered().patches) {
      const auto is = [&](graph::NodeIndex i, std::string_view name) {
        return lp->patch.node(i).kind == graph::NodeKind::Atom && graph::atomSignature(lp->patch.node(i).atom).name == name;
      };
      for (graph::WireIndex x = 0; x < lp->patch.wireCount(); ++x)
        if (const graph::Wire& w = lp->patch.wire(x); w.to.port == 1 && is(w.from.node, "latency") && is(w.to.node, "sub")) ++n;
    }
    return n;
  };
  const auto passes = [](const Doc& d) {
    const uint64_t from = scans(Scan::GroupMixes);
    (void)d.lowered();
    return scans(Scan::GroupMixes) - from;
  };
  std::vector<uint64_t> walked;
  for (const uint32_t groups : {2u, 8u}) {
    CAPTURE(groups);
    Doc d;
    std::vector<DeviceId> mods;
    for (uint32_t i = 0; i < groups; ++i) mods.push_back(test_blocks::addModule(d.store, d.track, "utility"));
    CHECK(fades(d) == 0);
    for (uint32_t i = 0; i < groups; ++i) {
      d.edit(ops::setGroupMix(d.doc(), d.store.ids(), mods[i], 0.5));
      CHECK(fades(d) == i + 1);
    }
    const DeviceId outer = d.edit(ops::groupDevices(d.doc(), d.store.ids(), std::vector<DeviceId>{mods[0]})).devices.at(0);
    d.edit(ops::setGroupMix(d.doc(), d.store.ids(), outer, 0.5));  // a group around a group: a Mix each
    CHECK(fades(d) == groups + 1);
    d.edit(ops::setGroupMix(d.doc(), d.store.ids(), mods[1], 1.0));  // full: nothing, till a cable goes into it
    CHECK(fades(d) == groups);
    const Device* mix = groupMixBlockOf(*findTrackPtr(d.doc(), d.track), mods[1]);
    REQUIRE(mix != nullptr);
    const DeviceId mixId = mix->id, source = d.block(kValueDevice);  // (`mix` is the old document's from here)
    d.edit(ops::connectDepthWire(d.doc(), d.store.ids(), source, std::string(kMainPort), mixId, std::string(kValueParam)));
    CHECK(fades(d) == groups + 1);
    walked.push_back(passes(d));
  }
  CHECK(walked[0] > 0);
  CHECK(walked[0] == walked[1]);
  Doc d;  // a module run once per lane: its Mix block sits in the first lane's instance, the crossfade is the module's
  const DeviceId pack = d.lanes(LaneModule::Pack, 3), stereo = d.module("utility");
  const Driven x = driven(d, "utility", "Gain", stereo, pack);
  REQUIRE(laneWidths(d.doc()).replicatedOf(x.module) == 3);
  const uint32_t before = fades(d);
  d.edit(ops::setGroupMix(d.doc(), d.store.ids(), x.module, 0.5));
  CHECK(fades(d) == before + 1);
  CHECK(compiled(d).error.empty());
}
