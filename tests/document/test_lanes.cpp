// FD.2 (docs/plans/FD.md "FD.2"; pq/document/lanes.h, modules.h "lane cables", edit_ops.h setLaneCount):
//   modules     Lanes / Merge / Unpack / Pack: catalogue keys, the blocks of every N (aliases only, Merge's N − 2 adds
//               and 2 multiplies), their settings and faces (the N chip, lane jacks bound to the lane blocks),
//               laneModuleInfo; spawned through `module:<key>` at 8 lanes
//   estimate    laneWidths: nothing without a pack block; pack sums, channel is 1, atoms and groups pass the widest
//               cable on, a lane cable into a control makes it per lane (a stereo one does not, nor one from another
//               track), a fixed-width engine's width, the Envelope and an analyser pass; a feedback loop converges; a stereo loop
//               through a pack (a Utility's output into its own Gain) stays stereo; the bound groups
//   N           setLaneCount is one undo step that round-trips save / load, keeps the lane blocks (and cables) of the
//               lanes that stay and the module's own cables, rebuilds the rest; refusals
//   lowering    a lane cable into a control keeps every lane (no channel pick), a stereo one its first; a lane cable at
//               the mixer or a module that takes a stereo signal is merged (BR25.A: tests/document/test_lane_merge.cpp);
//               a bound group plays its input-bound variant; a project without lane cables has neither
//   reasons     laneRefusal's words for the compiler's width errors
#include <bit>
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/commands.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/lanes.h"
#include "pq/document/lower.h"
#include "pq/document/model.h"
#include "pq/document/panel.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "pq/graph/atoms.h"

using namespace pq::doc;

namespace {

// VC.1: the one wire that is not lowered in a circuit holding a VCA — its DC block's normal while DC in is off (the
// block is switched off: modules.h "DC IN").
bool vcaDcOff(const Project& p, const WireState& s) {
  const Wire* w = findWire(p, s.id);
  const Device* from = w != nullptr && w->normal ? findDevice(p, w->from).device : nullptr;
  return s.status == WireStatus::Inactive && from != nullptr && !from->active && from->name == kVcaDcName;
}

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
  Doc() { track = edit(ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0); }
  const Project& doc() const { return *store.current(); }
  ops::Edit edit(const pq::Result<ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    const pq::Status st = store.dispatch(e->command);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    return *e;
  }
  // `e` as one undo step: undo gives back the project before, redo the one after, which saves and loads as itself.
  ops::Edit step(const pq::Result<ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    const Snapshot before = store.current();
    const size_t cursor = store.history().cursor();
    const pq::Status st = store.dispatch(e->command);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    CHECK(store.history().cursor() == cursor + 1);
    const Snapshot after = store.current();
    REQUIRE(store.undo());
    CHECK(*store.current() == *before);
    REQUIRE(store.redo());
    CHECK(*store.current() == *after);
    pq::Result<std::string> text = serializeProject(doc());
    REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
    pq::Result<LoadedProject> back = parseProject(*text);
    REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
    CHECK(*back->project == doc());
    return *e;
  }
  const Device& dev(DeviceId d) const { return *findDevice(doc(), d).device; }
  // A lane module of `n` lanes pasted off the path: its group.
  DeviceId lanes(LaneModule kind, uint32_t n, TrackId on = {}) {
    IdSource local;
    LaneModuleOptions o;
    o.lanes = n;
    return edit(ops::pasteBlocks(doc(), store.ids(), on.valid() ? on : track, laneModuleBlocks(local, kind, o))).devices.at(0);
  }
  DeviceId module(std::string_view key) { return test_blocks::addModule(store, track, key, ops::kOffPath); }
  DeviceId atom(std::string_view name) {
    return edit(ops::addDevice(doc(), store.ids(), track, std::string(kAtomDevicePrefix) + std::string(name), DeviceKind::AudioEffect,
                               ops::kOffPath))
        .devices.at(0);
  }
  WireId wire(DeviceId from, std::string_view port, DeviceId to, std::string_view param, WireLaw law = WireLaw::Raw) {
    Wire w;
    w.id = store.ids().wire();
    w.from = from;
    w.port = std::string(port);
    w.to = to;
    w.param = std::string(param);
    w.law = law;
    const pq::Status st = store.dispatch(AddWire{w});
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    return w.id;
  }
  LaneModuleInfo info(DeviceId g) const {
    const std::optional<LaneModuleInfo> m = laneModuleInfo(doc(), g);
    REQUIRE(m.has_value());
    return *m;
  }
  LoweredProject lowered(uint32_t ringSlotBase = 0) const {  // ringSlotBase: 0, the driven controls have no rings (AQ.8)
    LowerOptions lo;
    lo.library = &library().library();
    lo.devices = &library();
    lo.ringSlotBase = ringSlotBase;
    lo.clipSlotOf = [](TrackId) { return 0u; };
    auto low = lower(doc(), lo);
    REQUIRE_MESSAGE(low.ok(), (low.ok() ? std::string() : low.error().message));
    return std::move(*low);
  }
};

// The atom blocks of a block set by name.
std::multiset<std::string> atomsOf(const BlockSet& set) {
  std::multiset<std::string> a;
  for (const DevicePtr& d : set.devices)
    if (isAtomDevice(*d)) a.insert(std::string(atomDeviceName(*d)));
  return a;
}
std::multiset<std::string> many(std::initializer_list<std::pair<const char*, uint32_t>> counts) {
  std::multiset<std::string> a;
  for (const auto& [name, n] : counts)
    for (uint32_t i = 0; i < n; ++i) a.insert(name);
  return a;
}
uint32_t log2of(uint32_t n) {
  uint32_t k = 0;
  while ((1u << k) < n) ++k;
  return k;
}

// The subcircuit calls of every lowered track patch, by callee name.
std::map<std::string, uint32_t> callsOf(const LoweredProject& low) {
  std::map<std::string, uint32_t> calls;
  for (const auto& lp : low.patches)
    for (pq::graph::NodeIndex n = 0; n < lp->patch.nodeCount(); ++n)
      if (lp->patch.node(n).kind == pq::graph::NodeKind::Subcircuit) ++calls[lp->patch.subcircuit(n).patch];
  return calls;
}
// The `channel` atoms the lowering itself put in the track patches (the blocks' own are inside their callees).
uint32_t channelAtoms(const LoweredProject& low) {
  uint32_t count = 0;
  for (const auto& lp : low.patches)
    for (pq::graph::NodeIndex n = 0; n < lp->patch.nodeCount(); ++n)
      if (lp->patch.node(n).kind == pq::graph::NodeKind::Atom && pq::graph::atomSignature(lp->patch.node(n).atom).name == "channel") ++count;
  return count;
}

}  // namespace

TEST_CASE("FD.2 lane modules: catalogue keys, the blocks of every N, settings, faces, laneModuleInfo") {
  const std::pair<const char*, LaneModule> kinds[] = {
      {"lanes", LaneModule::Lanes}, {"merge", LaneModule::Merge}, {"unpack", LaneModule::Unpack}, {"lane_pack", LaneModule::Pack}};
  CHECK(laneMergeGain(2) == 1.0);
  CHECK(laneMergeGain(8) == 0.5);
  CHECK(laneMergeGain(16) == doctest::Approx(1.0 / std::sqrt(8.0)));
  for (const auto& [key, kind] : kinds) {
    CAPTURE(key);
    const ModuleInfo* m = findModule(key);
    REQUIRE(m != nullptr);
    CHECK(m->name == laneModuleName(kind));
    CHECK(findModule(m->name) == m);
    CHECK_FALSE(m->instrument);
    // Spawned through the catalogue key: 8 lanes.
    {
      Doc d;
      const DeviceId g = d.module(key);
      const LaneModuleInfo li = d.info(g);
      CHECK(li.kind == kind);
      CHECK(li.lanes == kDefaultLaneCount);
      CHECK(d.dev(g).name == laneModuleName(kind));
      for (const WireState& s : wireStates(d.doc(), library())) CHECK(s.status == WireStatus::Lowered);
      (void)d.lowered();
    }
    for (uint32_t n = 1; n <= kMaxLaneCount; ++n) {  // BR22.E: every N
      CAPTURE(n);
      IdSource ids;
      LaneModuleOptions o;
      o.lanes = n;
      LaneModuleRoles r;
      const BlockSet set = laneModuleBlocks(ids, kind, o, &r);
      const Device& g = *set.devices.front();
      REQUIRE(isGroupDevice(g));
      CHECK(g.id == r.group);
      REQUIRE(g.setting(kLaneModuleSetting) != nullptr);
      CHECK(g.setting(kLaneModuleSetting)->value == static_cast<double>(kind));
      REQUIRE(g.setting(kLaneCountSetting) != nullptr);
      CHECK(g.setting(kLaneCountSetting)->value == n);
      CHECK(g.settings.size() == 2);
      // The blocks: `pack` and `channel` are aliases (no op); Merge alone computes.
      uint32_t values = 0;
      for (const DevicePtr& x : set.devices) values += isValueDevice(*x) ? 1u : 0u;
      switch (kind) {
        case LaneModule::Lanes:
          // (An odd N: its middle lane's lerp and the ½ it reads.)
          CHECK(atomsOf(set) == many({{"channel", 2}, {"pack", std::has_single_bit(n) && n > 1 ? log2of(n) : n - 1}, {"lerp", n % 2}}));
          CHECK(values == n % 2);
          CHECK(r.lane.empty());
          break;
        case LaneModule::Merge:
          // The gain 1 / sqrt(N / 2); an odd N's middle lane × 1 / √2 to both ears.
          CHECK(atomsOf(set) == many({{"channel", n}, {"add", n < 3 ? 0u : n % 2 != 0 ? n - 1 : n - 2},
                                      {"mul", n < 3 ? 0u : 2u + n % 2}, {"pack", 1}}));
          CHECK(values == (n < 3 ? 0u : 1u + n % 2));
          break;
        case LaneModule::Unpack:
          CHECK(atomsOf(set) == many({{"channel", n}}));
          REQUIRE(r.lane.size() == n);
          break;
        case LaneModule::Pack:
          CHECK(atomsOf(set) == many({{"channel", n}, {"pack", n - 1}}));
          REQUIRE(r.lane.size() == n);
          break;
        case LaneModule::None: break;
      }
      // The face: the N chip on the lane count; Unpack / Pack: a main jack and a jack per lane on its lane block.
      REQUIRE(g.hasPanel());
      const PanelElement* chip = nullptr;
      uint32_t laneJacks = 0, jacks = 0;
      for (const PanelElement& e : g.panel->elements) {
        if (e.kind == "lanecount") chip = &e;
        if (e.kind != "jack") continue;
        ++jacks;
        if (e.id < kLaneJackBase || e.id >= kLaneJackBase + kMaxLaneCount) continue;
        const uint32_t i = e.id - kLaneJackBase;
        REQUIRE(i < r.lane.size());
        REQUIRE(e.binding(0) != nullptr);
        CHECK(e.binding(0)->device == r.lane[i]);
        CHECK(e.binding(0)->kind == (kind == LaneModule::Unpack ? BindingKind::Signal : BindingKind::Input));
        ++laneJacks;
      }
      REQUIRE(chip != nullptr);
      CHECK(chip->id == kLaneChipElement);
      REQUIRE(chip->binding(0) != nullptr);
      CHECK(*chip->binding(0) == settingBinding(r.group, std::string(kLaneCountSetting)));
      const bool hasJacks = kind == LaneModule::Unpack || kind == LaneModule::Pack;
      CHECK(laneJacks == (hasJacks ? n : 0u));
      CHECK(jacks == (hasJacks ? n + 1 : 0u));
      // Pasted into a project: the checks accept it, laneModuleInfo finds its lanes, everything lowers.
      Doc d;
      const DeviceId pasted = d.edit(ops::pasteBlocks(d.doc(), d.store.ids(), d.track, set)).devices.at(0);
      const LaneModuleInfo li = d.info(pasted);
      CHECK(li.kind == kind);
      CHECK(li.lanes == n);
      CHECK(li.roles.lane.size() == r.lane.size());
      CHECK(li.roles.inner.size() == set.devices.size() - 1 - r.lane.size());
      for (const WireState& s : wireStates(d.doc(), library())) CHECK(s.status == WireStatus::Lowered);
      (void)d.lowered();
    }
  }
  // Not a lane module: any other group.
  Doc d;
  CHECK_FALSE(laneModuleInfo(d.doc(), d.module("vca")).has_value());
}

// BR22.E (bug report 2026-12-21 23-09-57): the ears of every N — alternating, an odd N's middle lane both.
static_assert(laneEar(1, 0) == LaneEar::Both);
static_assert(laneEar(3, 0) == LaneEar::Left && laneEar(3, 1) == LaneEar::Both && laneEar(3, 2) == LaneEar::Right);
static_assert(laneEar(5, 1) == LaneEar::Right && laneEar(5, 2) == LaneEar::Both && laneEar(5, 3) == LaneEar::Left);
static_assert(laneEar(6, 2) == LaneEar::Left && laneEar(6, 5) == LaneEar::Right);

TEST_CASE("FD.2 laneWidths (BR22.E): a cable of any N from Lanes through a VCA into a Merge of that N; a stereo cable into it is fanned out") {
  for (uint32_t n = 1; n <= kMaxLaneCount; ++n) {
    CAPTURE(n);
    Doc d;
    const DeviceId fan = d.lanes(LaneModule::Lanes, n), vca = d.module("vca"), merge = d.lanes(LaneModule::Merge, n);
    d.wire(fan, kMainPort, vca, kMainPort);
    const WireId b = d.wire(vca, kMainPort, merge, kMainPort);
    if (n > 2) CHECK(laneWidths(d.doc()).of(b) == n);
    CHECK(laneWidths(d.doc()).bound.empty());
    (void)d.lowered();

    const DeviceId src = d.module("utility"), alone = d.lanes(LaneModule::Merge, n);
    const WireId w = d.wire(src, kMainPort, alone, kMainPort);
    const LaneWidths lw = laneWidths(d.doc());
    CHECK(lw.bound.empty());
    uint16_t fanned = 0;
    for (const auto& [id, width] : lw.fanned) fanned = id == w ? width : fanned;
    CHECK(fanned == (n == 2 ? 0u : n));
    (void)d.lowered();
  }
}

TEST_CASE("FD.2 laneWidths: nothing without a pack block; lanes pass atoms, groups and controls; reducers and engines end them") {
  {  // no pack block: no pass at all
    Doc d;
    const DeviceId vca = d.module("vca"), tap = d.module("delay_tap");
    d.wire(vca, kMainPort, tap, kMainPort);
    CHECK(laneWidths(d.doc()).empty());
  }
  Doc d;
  const DeviceId fan = d.lanes(LaneModule::Lanes, 8);
  const DeviceId vca = d.module("vca"), merge = d.lanes(LaneModule::Merge, 8);
  const WireId a = d.wire(fan, kMainPort, vca, kMainPort);
  const WireId b = d.wire(vca, kMainPort, merge, kMainPort);
  const DeviceId after = d.module("vca");
  const WireId c = d.wire(merge, kMainPort, after, kMainPort);
  {
    const LaneWidths lw = laneWidths(d.doc());
    CHECK(lw.of(a) == 8);
    CHECK(lw.of(b) == 8);
    CHECK(lw.of(c) == 0);  // merged: stereo
    CHECK(lw.bound.empty());
    // Inside the VCA: its In terminal's cable into the multiplier, and the multiplier's into Out.
    const DeviceId mul = test_blocks::member(d.doc(), vca, "\xC3\x97");
    REQUIRE(mul.valid());
    for (const Wire& w : wiresOf(d.doc())) {
      if (w.from == vca && w.port == kGroupInPort) CHECK(lw.of(w.id) == 8);
      if (w.from == mul) CHECK(lw.of(w.id) == 8);
      if (w.from == test_blocks::member(d.doc(), vca, std::string(kVcaValueName))) CHECK(lw.of(w.id) == 0);  // its control: mono
    }
  }
  // A lane cable into a control makes the control, and what it feeds, per lane; a stereo one (a `pack` of two) does not.
  const DeviceId vca2 = d.module("vca"), value2 = test_blocks::member(d.doc(), vca2, std::string(kVcaValueName));
  const DeviceId sink = d.module("vca");
  const WireId out2 = d.wire(vca2, kMainPort, sink, kMainPort);
  const DeviceId stereo = d.atom("pack");
  const WireId narrow = d.wire(stereo, "out", value2, kValueParam);
  CHECK(laneWidths(d.doc()).of(narrow) == 0);
  CHECK(laneWidths(d.doc()).of(out2) == 0);
  const WireId wide = d.wire(fan, kMainPort, value2, kValueParam);
  CHECK(laneWidths(d.doc()).of(wide) == 8);
  CHECK(laneWidths(d.doc()).of(out2) == 8);
  // Unpack's lanes are mono; a Pack of them is the lane cable again; two lane cables packed add up.
  const DeviceId un = d.lanes(LaneModule::Unpack, 8), pk = d.lanes(LaneModule::Pack, 4);
  d.wire(fan, kMainPort, un, kMainPort);
  const LaneModuleInfo ui = d.info(un), pi = d.info(pk);
  const WireId one = d.wire(ui.roles.lane[5], "out", pi.roles.lane[0], "x");
  const DeviceId both = d.atom("pack"), sink2 = d.atom("neg");
  const WireId packed = d.wire(pk, kMainPort, both, "in0");
  d.wire(fan, kMainPort, both, "in1");
  const WireId sum = d.wire(both, "out", sink2, "x");
  {
    const LaneWidths lw = laneWidths(d.doc());
    CHECK(lw.of(one) == 0);
    CHECK(lw.of(packed) == 4);
    CHECK(lw.of(sum) == 12);
  }
  // A fixed-width native engine's output is what it declares (Noise: mono); the Envelope and an analyser take their
  // width from what they read: the lanes pass.
  const DeviceId noise = d.module("noise"), env = d.module("envelope"), scope = d.module("oscilloscope");
  const DeviceId sink3 = d.atom("neg"), sink4 = d.atom("neg"), sink5 = d.atom("neg");
  d.wire(fan, kMainPort, noise, kMainPort);
  d.wire(fan, kMainPort, env, kMainPort);
  d.wire(fan, kMainPort, scope, kMainPort);
  const WireId fromNoise = d.wire(noise, kMainPort, sink3, "x");
  const WireId fromScope = d.wire(scope, kMainPort, sink4, "x");
  const WireId fromEnv = d.wire(env, kMainPort, sink5, "x");
  {
    const LaneWidths lw = laneWidths(d.doc());
    CHECK(lw.of(fromNoise) == 0);
    CHECK(lw.of(fromScope) == 8);
    CHECK(lw.of(fromEnv) == 8);
    // The Noise module's In ends on its engine alone: the lanes go in and are merged at the engine (BR25.A; it was bound).
    CHECK(lw.boundOf(noise) == 0);
    CHECK(lw.boundOf(env) == 0);
    CHECK(lw.boundOf(scope) == 0);
    CHECK(lw.boundOf(vca) == 0);
    CHECK(lw.boundOf(merge) == 0);  // 8 lanes into a Merge 8
    CHECK(lw.boundOf(un) == 0);
  }
}

TEST_CASE("FD.2 laneWidths: a feedback loop converges; a stereo loop through a pack stays stereo; bound groups; across tracks") {
  {  // Lanes 4 -> add -> Delay Tap -> VCA -> back into the add
    Doc d;
    const DeviceId fan = d.lanes(LaneModule::Lanes, 4), sum = d.atom("add"), tap = d.module("delay_tap"), vca = d.module("vca");
    d.wire(fan, kMainPort, sum, "a");
    const WireId in = d.wire(sum, "out", tap, kMainPort);
    d.wire(tap, kMainPort, vca, kMainPort);
    const WireId back = d.wire(vca, kMainPort, sum, "b");
    const LaneWidths lw = laneWidths(d.doc());
    CHECK(lw.of(in) == 4);
    CHECK(lw.of(back) == 4);
  }
  {  // a Utility's (stereo) output into its own Gain: the control takes the first channel, the loop stays stereo
    Doc d;
    const DeviceId util = d.module("utility"), gain = test_blocks::member(d.doc(), util, "Gain");
    REQUIRE(gain.valid());
    const DeviceId src = d.atom("pack");
    d.wire(src, "out", util, kMainPort);
    const WireId loop = d.wire(util, kMainPort, gain, kValueParam);
    const LaneWidths lw = laneWidths(d.doc());
    CHECK(lw.of(loop) == 0);
    CHECK(lw.empty());
    (void)d.lowered();
  }
  {  // bound groups: a lane cable into a Merge / Unpack of another N; into a Utility (it reads L and R), into Lanes: merged
    Doc d;
    const DeviceId fan4 = d.lanes(LaneModule::Lanes, 4);
    const DeviceId util = d.module("utility"), fan8 = d.lanes(LaneModule::Lanes, 8), merge8 = d.lanes(LaneModule::Merge, 8);
    const DeviceId un8 = d.lanes(LaneModule::Unpack, 8), merge4 = d.lanes(LaneModule::Merge, 4), eq = d.module("eq"), comp = d.module("compressor");
    for (const DeviceId to : {util, fan8, merge8, un8, merge4, eq, comp}) d.wire(fan4, kMainPort, to, kMainPort);
    const LaneWidths lw = laneWidths(d.doc());
    CHECK(lw.boundOf(util) == 0);    // (BR25.A: it takes the merged lanes; it was 2, refused)
    CHECK(lw.boundOf(fan8) == 0);    // (the same)
    CHECK(lw.boundOf(merge8) == 8);
    CHECK(lw.boundOf(un8) == 8);
    CHECK(lw.boundOf(merge4) == 0);  // its own N
    CHECK(lw.boundOf(eq) == 0);      // it also passes In on (Stereo mode): lanes pass
    CHECK(lw.boundOf(comp) == 0);    // FD.5: its detector links left and right (kStereoInputSetting): merged (BR25.A)
    CHECK(lw.boundOf(fan4) == 0);    // nothing reaches it
  }
  {  // BR.Z2 (was FD.9: "bound too"): a stereo cable into an Unpack 8 with no pack block upstream is FANNED OUT to its
     // 8 channels (the requirement changed: user 2026-12-07) — not bound, and the cable stays a plain one
    Doc d;
    const DeviceId un8 = d.lanes(LaneModule::Unpack, 8), util = d.module("utility");
    const WireId w = d.wire(util, kMainPort, un8, kMainPort);
    const LaneWidths lw = laneWidths(d.doc());
    CHECK(lw.boundOf(un8) == 0);
    CHECK(lw.fanOf(w) == 8);
    CHECK(lw.of(w) == 0);
  }
  {  // BR.Z2: a stereo cable joining a lane cable at a block is fanned to that cable's width; into a control or a `pack`
     // input it is not
    Doc d;
    const DeviceId fan = d.lanes(LaneModule::Lanes, 8), sum = d.atom("add"), util = d.module("utility"), pack = d.atom("pack");
    const DeviceId tap = d.module("delay_tap"), time = test_blocks::member(d.doc(), tap, "Time");
    REQUIRE(time.valid());
    d.wire(fan, kMainPort, sum, "a");
    const WireId joins = d.wire(util, kMainPort, sum, "b");
    const WireId toTap = d.wire(sum, "out", tap, kMainPort);
    const WireId alsoTap = d.wire(util, kMainPort, tap, kMainPort);
    const WireId control = d.wire(util, kMainPort, time, kValueParam);
    const WireId packed = d.wire(util, kMainPort, pack, "in0");
    const LaneWidths lw = laneWidths(d.doc());
    CHECK(lw.fanOf(joins) == 8);
    CHECK(lw.fanOf(alsoTap) == 8);  // a group side that carries the lanes
    CHECK(lw.of(toTap) == 8);
    CHECK(lw.fanOf(toTap) == 0);
    CHECK(lw.fanOf(control) == 0);
    CHECK(lw.fanOf(packed) == 0);
    CHECK(lw.bound.empty());
  }
  {  // across tracks a control gets a cable's first lane: what it feeds is not a lane cable
    Doc d;
    const TrackId other = d.edit(ops::createTrack(d.doc(), d.store.ids(), TrackKind::Audio, {}, "B")).tracks.at(0);
    const DeviceId fan = d.lanes(LaneModule::Lanes, 8);
    const DeviceId vca = test_blocks::addModule(d.store, other, "vca", ops::kOffPath);
    const DeviceId sink = test_blocks::addModule(d.store, other, "vca", ops::kOffPath);
    const WireId across = d.wire(fan, kMainPort, test_blocks::member(d.doc(), vca, std::string(kVcaValueName)), kValueParam);
    const WireId on = d.wire(vca, kMainPort, sink, kMainPort);
    const LaneWidths lw = laneWidths(d.doc());
    CHECK(lw.of(across) == 8);  // the cable itself is 8 lanes at its source
    CHECK(lw.of(on) == 0);
    (void)d.lowered();
  }
  {  // BR.Z2: a stereo cable from another track into a module set to 8 lanes is fanned out like one of its own track
    Doc d;
    const TrackId other = d.edit(ops::createTrack(d.doc(), d.store.ids(), TrackKind::Audio, {}, "B")).tracks.at(0);
    const DeviceId un8 = d.lanes(LaneModule::Unpack, 8);
    const DeviceId util = test_blocks::addModule(d.store, other, "utility", ops::kOffPath);
    const WireId across = d.wire(util, kMainPort, un8, kMainPort);
    const LaneWidths lw = laneWidths(d.doc());
    CHECK(lw.fanOf(across) == 8);
    CHECK(lw.bound.empty());
    (void)d.lowered();
  }
}

TEST_CASE("CP.8 laneWidths: a switched-off block counts as what the lowering plays of it: what reaches its main input passes on, the "
          "lanes made inside it do not") {
  Doc d;
  const auto power = [&](DeviceId id, bool on) { REQUIRE(d.store.dispatch(SetDeviceActive{id, on}).ok()); };
  const auto lanesOf = [&](WireId w) { return laneWidths(d.doc()).of(w); };
  const auto fanOf = [&](WireId w) { return laneWidths(d.doc()).fanOf(w); };
  const auto linkBetween = [&](DeviceId a, DeviceId b) {
    for (const Wire& w : wiresOf(d.doc()))
      if (w.from == a && w.to == b && w.mainLink()) return w.id;
    return WireId{};
  };
  SUBCASE("off the path: a Matrix, then a VCA between it and a Merge") {
    const DeviceId src = d.module("utility"), matrix = d.module("matrix"), vca = d.module("vca"), merge = d.lanes(LaneModule::Merge, 8);
    const WireId in = d.wire(src, kMainPort, matrix, kMainPort), a = d.wire(matrix, kMainPort, vca, kMainPort),
                 b = d.wire(vca, kMainPort, merge, kMainPort);
    CHECK(fanOf(in) == 8);
    CHECK(lanesOf(a) == 8);
    CHECK(lanesOf(b) == 8);
    power(matrix, false);  // stereo passes it: the Merge gets a stereo cable, fanned out
    CHECK(fanOf(in) == 0);
    CHECK(lanesOf(a) == 0);
    CHECK(lanesOf(b) == 0);
    CHECK(fanOf(b) == 8);
    CHECK(laneWidths(d.doc()).bound.empty());
    for (const Wire& w : wiresOf(d.doc()))  // … and nothing inside it is a lane cable
      if (const DeviceLoc l = findDevice(d.doc(), w.from); l.device != nullptr && l.device->group == matrix) CHECK(lanesOf(w.id) == 0);
    (void)d.lowered();
    power(matrix, true);
    power(vca, false);  // the lanes pass it
    CHECK(lanesOf(b) == 8);
    CHECK(fanOf(b) == 0);
    (void)d.lowered();
    // A cable into its control reaches nothing (its main input alone passes).
    d.edit(ops::deleteWires(d.doc(), std::vector<WireId>{a}));
    d.wire(matrix, kMainPort, test_blocks::member(d.doc(), vca, std::string(kVcaValueName)), kValueParam);
    CHECK(lanesOf(b) == 0);
    power(vca, true);
    CHECK(lanesOf(b) == 8);
  }
  SUBCASE("on the path: the path passes it, its side cable carries nothing") {
    const DeviceId matrix = test_blocks::addModule(d.store, d.track, "matrix", 0), merge = d.lanes(LaneModule::Merge, 8);
    d.edit(ops::insertOnPath(d.doc(), d.store.ids(), merge, 1));
    const DeviceId vca = d.module("vca"), side = d.lanes(LaneModule::Merge, 8);
    const WireId a = d.wire(matrix, kMainPort, vca, kMainPort), b = d.wire(vca, kMainPort, side, kMainPort);
    const WireId path = linkBetween(matrix, merge);
    REQUIRE(path.valid());
    CHECK(lanesOf(path) == 8);
    CHECK(lanesOf(b) == 8);
    power(matrix, false);
    CHECK(fanOf(path) == 8);
    CHECK(lanesOf(path) == 0);
    CHECK(lanesOf(a) == 0);
    CHECK(lanesOf(b) == 0);
    CHECK(fanOf(b) == 0);  // silence is mono: broadcast
    (void)d.lowered();
  }
  SUBCASE("a stereo cable joining the lanes at a switched-off block is fanned out as at any block") {
    const DeviceId fan = d.lanes(LaneModule::Lanes, 8), src = d.module("utility"), vca = d.module("vca"), merge = d.lanes(LaneModule::Merge, 8);
    d.wire(fan, kMainPort, vca, kMainPort);
    const WireId s = d.wire(src, kMainPort, vca, kMainPort), b = d.wire(vca, kMainPort, merge, kMainPort);
    CHECK(fanOf(s) == 8);
    power(vca, false);
    CHECK(fanOf(s) == 8);
    CHECK(lanesOf(b) == 8);
    (void)d.lowered();
  }
  SUBCASE("inside a switched-off group nothing is on a lane cable; a module that gives what it does not take passes nothing") {
    const DeviceId fan = d.lanes(LaneModule::Lanes, 8), osc = d.module("wavetable"), vca = d.module("vca"), sink = d.module("vca");
    d.wire(fan, kMainPort, vca, kMainPort);
    const WireId inner = d.wire(test_blocks::member(d.doc(), vca, "\xC3\x97"), "out", sink, kMainPort);
    CHECK(lanesOf(inner) == 8);
    power(vca, false);
    CHECK(lanesOf(inner) == 0);
    d.wire(fan, kMainPort, osc, kMainPort);  // (its phase, per lane)
    const WireId o = d.wire(osc, kMainPort, sink, kMainPort);
    CHECK(lanesOf(o) == 8);
    power(osc, false);
    CHECK(lanesOf(o) == 0);
    const DeviceId pick = d.atom("channel");  // (any width in, mono out)
    d.wire(fan, kMainPort, pick, "x");
    const WireId c = d.wire(pick, "out", sink, kMainPort);
    CHECK(lanesOf(c) == 0);
    power(pick, false);
    CHECK(lanesOf(c) == 0);
    (void)d.lowered();
  }
}

TEST_CASE("FD.2 setLaneCount: one undo step, save / load; the lanes that stay keep their blocks and cables; refusals") {
  Doc d;
  const DeviceId fan = d.lanes(LaneModule::Lanes, 8), un = d.lanes(LaneModule::Unpack, 8), pk = d.lanes(LaneModule::Pack, 8);
  const DeviceId merge = d.lanes(LaneModule::Merge, 8), vca = d.module("vca");
  const WireId intoUnpack = d.wire(fan, kMainPort, un, kMainPort);
  const WireId intoMerge = d.wire(pk, kMainPort, merge, kMainPort);
  const WireId outOfMerge = d.wire(merge, kMainPort, vca, kMainPort);
  const LaneModuleInfo u0 = d.info(un), p0 = d.info(pk);
  REQUIRE(u0.roles.lane.size() == 8);
  REQUIRE(p0.roles.lane.size() == 8);
  std::vector<WireId> lane;  // Unpack lane i -> Pack lane i
  for (size_t i = 0; i < 8; ++i) lane.push_back(d.wire(u0.roles.lane[i], "out", p0.roles.lane[i], "x"));
  auto has = [&](WireId w) { return findWire(d.doc(), w) != nullptr; };

  // Unpack 8 -> 4: lanes 0 … 3 keep their blocks and cables, 4 … 7 go with theirs; its own input cable stays.
  const ops::Edit e = d.step(ops::setLaneCount(d.doc(), d.store.ids(), un, 4));
  CHECK(d.store.lastChanges().structural());
  const LaneModuleInfo u1 = d.info(un);
  CHECK(u1.lanes == 4);
  REQUIRE(u1.roles.lane.size() == 4);
  for (size_t i = 0; i < 4; ++i) CHECK(u1.roles.lane[i] == u0.roles.lane[i]);
  for (size_t i = 4; i < 8; ++i) CHECK(findDevice(d.doc(), u0.roles.lane[i]).device == nullptr);
  for (size_t i = 0; i < 8; ++i) CHECK(has(lane[i]) == (i < 4));
  CHECK(has(intoUnpack));
  // Nothing new in the Unpack: four channel blocks fewer. FD.9: N is the cable's — the Lanes that feeds it follows
  // in the same step (its inside rebuilt: those are the edit's new blocks).
  auto inside = [&](const ops::Edit& edit, DeviceId group) {
    size_t n = 0;
    for (const DeviceId x : edit.devices) n += d.dev(x).group == group ? 1u : 0u;
    return n;
  };
  CHECK(inside(e, un) == 0);
  CHECK(inside(e, fan) == e.devices.size());
  CHECK(d.info(fan).lanes == 4);
  CHECK(laneCableModules(d.doc(), un) == laneCableModules(d.doc(), fan));
  CHECK(laneCableModules(d.doc(), un).size() == 2);
  CHECK(d.dev(un).setting(kLaneCountSetting)->value == 4.0);
  uint32_t jacks = 0;
  for (const PanelElement& x : d.dev(un).panel->elements) jacks += x.kind == "jack" && x.id >= kLaneJackBase ? 1u : 0u;
  CHECK(jacks == 4);
  // Undo brings the lanes and their cables back (step() compared the whole project).
  REQUIRE(d.store.undo());
  for (size_t i = 0; i < 8; ++i) CHECK(has(lane[i]));
  REQUIRE(d.store.redo());

  // Unpack 4 -> 16: the four stay, twelve are new.
  const ops::Edit grow = d.step(ops::setLaneCount(d.doc(), d.store.ids(), un, 16));
  const LaneModuleInfo u2 = d.info(un);
  REQUIRE(u2.roles.lane.size() == 16);
  for (size_t i = 0; i < 4; ++i) CHECK(u2.roles.lane[i] == u0.roles.lane[i]);
  CHECK(inside(grow, un) == 12);
  CHECK(d.info(fan).lanes == 16);
  for (size_t i = 0; i < 4; ++i) CHECK(has(lane[i]));
  CHECK(d.dev(u2.roles.lane[0]).setting("index") == nullptr);  // (channel 0: the block's default)
  for (size_t i = 1; i < 16; ++i) {
    REQUIRE(d.dev(u2.roles.lane[i]).setting("index") != nullptr);
    CHECK(d.dev(u2.roles.lane[i]).setting("index")->value == static_cast<double>(i));
  }

  // Pack 8 -> 2: lanes 0, 1 keep their input blocks and the cables into them; the pack tree is rebuilt; its output
  // cable stays.
  d.step(ops::setLaneCount(d.doc(), d.store.ids(), pk, 2));
  const LaneModuleInfo p1 = d.info(pk);
  REQUIRE(p1.roles.lane.size() == 2);
  CHECK(p1.roles.lane[0] == p0.roles.lane[0]);
  CHECK(p1.roles.lane[1] == p0.roles.lane[1]);
  CHECK(has(lane[0]));
  CHECK(has(lane[1]));
  CHECK_FALSE(has(lane[2]));
  CHECK(has(intoMerge));
  CHECK(p1.roles.inner.size() == 1);  // one pack
  CHECK(laneWidths(d.doc()).of(intoMerge) == 0);  // two lanes: a stereo cable

  // Lanes / Merge: the inside rebuilt for the new N, the cables on their own In and Out kept.
  d.step(ops::setLaneCount(d.doc(), d.store.ids(), merge, 4));
  CHECK(has(intoMerge));
  CHECK(has(outOfMerge));
  {
    const LaneModuleInfo m = d.info(merge);
    CHECK(m.lanes == 4);
    std::multiset<std::string> atoms;
    for (const DeviceId x : m.roles.inner)
      if (isAtomDevice(d.dev(x))) atoms.insert(std::string(atomDeviceName(d.dev(x))));
    CHECK(atoms == many({{"channel", 4}, {"add", 2}, {"mul", 2}, {"pack", 1}}));
  }
  d.step(ops::setLaneCount(d.doc(), d.store.ids(), fan, 16));
  CHECK(has(intoUnpack));
  CHECK(laneWidths(d.doc()).of(intoUnpack) == 16);
  // The same N again rebuilds a hand-edited inside.
  const DeviceId extra = d.atom("neg");
  REQUIRE(d.store.dispatch(SetDeviceGroup{extra, fan}).ok());
  d.step(ops::setLaneCount(d.doc(), d.store.ids(), fan, 16));
  CHECK(findDevice(d.doc(), extra).device == nullptr);
  CHECK(d.info(fan).roles.inner.size() == 2 + 4);
  for (const WireState& s : wireStates(d.doc(), library())) CHECK((s.status == WireStatus::Lowered || vcaDcOff(d.doc(), s)));
  (void)d.lowered();
  // Refusals.
  CHECK_FALSE(ops::setLaneCount(d.doc(), d.store.ids(), fan, 0).ok());
  CHECK_FALSE(ops::setLaneCount(d.doc(), d.store.ids(), fan, 17).ok());
  CHECK_FALSE(ops::setLaneCount(d.doc(), d.store.ids(), fan, 32).ok());
  CHECK_FALSE(ops::setLaneCount(d.doc(), d.store.ids(), vca, 8).ok());
}

TEST_CASE("FD.2 lowering: a lane cable keeps its lanes into a control; merged at the mixer or before a Utility; "
          "nothing of it without lane cables") {
  // Without lane cables: Utility -> VCA on the path, a stereo cable into the VCA's control.
  Doc plain;
  {
    const DeviceId util = test_blocks::addModule(plain.store, plain.track, "utility", 0);
    const DeviceId vca = test_blocks::addModule(plain.store, plain.track, "vca", 1);
    plain.wire(util, kMainPort, test_blocks::member(plain.doc(), vca, std::string(kVcaValueName)), kValueParam);
  }
  const LoweredProject lowPlain = plain.lowered();
  const std::map<std::string, uint32_t> callsPlain = callsOf(lowPlain);
  for (const auto& [name, n] : callsPlain) CHECK_FALSE((name.starts_with("GroupIn") || name.starts_with("LanesMerge")));
  CHECK(channelAtoms(lowPlain) == 1);  // the stereo cable's first channel into the control

  // The same with Lanes 8 between them: the cable into the control keeps every lane (no channel pick), the path's end
  // is a lane cable (merged there: BR25.A), the Utility after it takes it merged.
  Doc d;
  const DeviceId fan = test_blocks::addModule(d.store, d.track, "lanes", 0);
  const DeviceId vca = test_blocks::addModule(d.store, d.track, "vca", 1);
  const WireId drive = d.wire(fan, kMainPort, test_blocks::member(d.doc(), vca, std::string(kVcaValueName)), kValueParam);
  CHECK(laneWidths(d.doc()).of(drive) == 8);
  {
    const LoweredProject low = d.lowered();
    const std::map<std::string, uint32_t> calls = callsOf(low);
    REQUIRE(calls.count("LanesMerge8") == 1);
    CHECK(calls.at("LanesMerge8") == 1);
    // No channel pick on the cable (its NodeRole::Wire slot 3, kWChannel) nor anywhere else; the control's ring (AQ.8:
    // only with a ring slot) shows the first lane, its one pick.
    bool picked = false;
    for (const auto& lp : low.patches) picked = picked || lp->patch.indexOf(pq::graph::NodeId{nodeIdFor(NodeRole::Wire, drive.value, 3)}).has_value();
    CHECK_FALSE(picked);
    CHECK(channelAtoms(low) == 0);
    CHECK(channelAtoms(d.lowered(1024)) == 1);
  }
  const DeviceId util = test_blocks::addModule(d.store, d.track, "utility", 2);
  {
    CHECK(laneWidths(d.doc()).boundOf(util) == 0);
    const LoweredProject low = d.lowered();
    const std::map<std::string, uint32_t> calls = callsOf(low);
    CHECK(calls.count("GroupIn2") == 0);
    REQUIRE(calls.count("LanesMerge8") == 1);
    CHECK(calls.at("LanesMerge8") == 1);  // before the Utility: its output is stereo again
  }
  // Merged by hand before the mixer: neither.
  REQUIRE(d.store.undo());
  const DeviceId merge = test_blocks::addModule(d.store, d.track, "merge", 2);
  (void)merge;
  {
    const LoweredProject low = d.lowered();
    const std::map<std::string, uint32_t> calls = callsOf(low);
    for (const auto& [name, n] : calls) CHECK_FALSE((name.starts_with("GroupIn") || name.starts_with("LanesMerge")));
  }
}

TEST_CASE("FD.2 laneRefusal: the compiler's width errors in the document's words") {
  CHECK(laneRefusal("patch 'pqUnit': width mismatch: ch(8) into stereo input 'x' of 'd24' (subcircuit GroupIn2, #32), from (atom pack, #3)") ==
        "8 lanes into a stereo input: merge the lanes first (a Merge module)");
  CHECK(laneRefusal("width mismatch: ch(4) into mono 'out' (out, #9)") ==
        "4 lanes into a mono input: take one of them first (an Unpack module)");
  CHECK(laneRefusal("width mismatch: ch(4) into ch(8) input 'x' of 'd3'") == "4 lanes into a module set to 8 lanes: set its lane count to 4");
  CHECK(laneRefusal("width mismatch: stereo into ch(8) input 'x' of 'd3'") ==
        "A stereo signal into a module set to 8 lanes: add a Lanes module before it and a Merge after it (its menu: Wrap in Lanes / Merge), or set its lane count to 2");
  CHECK(laneRefusal("width mismatch: ch(8) and stereo meet at (atom add, #4) (only mono broadcasts)") ==
        "8 lanes and a stereo signal meet here: only a mono signal joins a lane cable (fan the other out with Lanes, or merge the lanes first)");
  CHECK(laneRefusal("width mismatch: stereo and ch(16) meet at (atom add, #4)").starts_with("16 lanes and a stereo signal meet here"));
  CHECK(laneRefusal("width mismatch: ch(4) and ch(8) meet at (atom add, #4)").starts_with("8 lanes and 4 lanes meet here"));
  // Not a lane error: the compiler's own words stay.
  CHECK(laneRefusal("width mismatch: stereo into mono input 'x' of 'd3'").empty());
  CHECK(laneRefusal("kind mismatch: real into bool input 'a'").empty());
  CHECK(laneRefusal("").empty());
}
