// SL.1 (docs/plans/SL.md "Design", "SL.1"; pq/document/lanes.h "STEREO LANES", modules.h, edit_ops.h setLaneStereo):
//   helper      LaneShape / laneChannels: lane k of a stereo-lane cable is channels 2k, 2k + 1; the valid (N, kind)
//   modules     Lanes / Merge / Unpack / Pack / Spread / Matrix built for stereo lanes: 2N channels, the setting, the
//               same N in their infos; the Matrix has the butterflies of N mono lanes twice (left with left, right with
//               right) and each Delays constant twice; the mono builds are what they were
//   estimate    laneWidths follows the kind along the cable: shapeOf / onShape / laneTabsOwner count LANES and carry the
//               kind; a project without stereo lanes reports none
//   conflict    a mono-lane cable into a stereo Matrix of the SAME width, and two kinds joining at one block, are
//               LaneWidths::conflicts; the lowering leaves those cables out (Refused / LaneKind) and plays the rest
//   toggle      setLaneStereo: one undo step, save / load, the whole cable, N kept (16 → 8), jack cables kept, lane
//               offsets kept; setLaneCount keeps the kind and refuses 16 stereo lanes; a Reverb is refused
//   lowering    a lane mask / a lane offset / a live spread on N stereo lanes: packs over 2N channels, params per lane
//   reasons     the refusal words by kind
// SL.3 (docs/plans/SL.md "SL.3"; lanes.h "REPLICATED GROUPS"):
//   estimate    a module that takes a left / right pair is replicated on stereo lanes, on the cable; mono lanes are merged
//               before it (BR25.A: tests/document/test_lane_merge.cpp); a lane module and the Reverb are not replicated
//   lowering    the lowered project names the document's cables and blocks only; an engine's resource is asked once per
//               lane (index | lane << 8: a slot each); a control stays one runtime param, a lane value one more
#include <doctest/doctest.h>

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/commands.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_imager.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/modules_reverb.h"
#include "pq/document/lanes.h"
#include "pq/document/lower.h"
#include "pq/document/model.h"
#include "pq/document/panel.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "pq/graph/atoms.h"
#include "pq/meta/convolver.h"
#include "pq/meta/imager.h"

using namespace pq::doc;

namespace {

// The helper, at compile time.
constexpr LaneShape kMono8{8, false}, kStereo4{4, true};
static_assert(kMono8.channels() == 8 && kStereo4.channels() == 8);
static_assert(laneChannels(kMono8, 5) == LaneChannels{5, 1});
static_assert(laneChannels(kStereo4, 3) == LaneChannels{6, 2});
static_assert(kStereo4.laneOf(6) == 3 && kStereo4.laneOf(7) == 3 && kMono8.laneOf(7) == 7);
static_assert(LaneShape::ofWidth(16, true) == LaneShape{8, true} && LaneShape::ofWidth(16, false) == LaneShape{16, false});
static_assert(LaneShape::ofWidth(5, true) == LaneShape{5, false});  // (an odd width cannot be stereo lanes)
static_assert(laneShapeValid(8, true) && !laneShapeValid(16, true) && laneShapeValid(16, false));
static_assert(laneShapeValid(1, false) && laneShapeValid(3, false) && laneShapeValid(7, true) && !laneShapeValid(0, false) && !laneShapeValid(9, true));  // BR22.E: any N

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
  DeviceId paste(const BlockSet& set) { return edit(ops::pasteBlocks(doc(), store.ids(), track, set)).devices.at(0); }
  DeviceId lanes(LaneModule kind, uint32_t n, bool stereo) {
    IdSource local;
    LaneModuleOptions o;
    o.lanes = n;
    o.stereo = stereo;
    return paste(laneModuleBlocks(local, kind, o));
  }
  DeviceId matrix(uint32_t n, bool stereo, uint32_t stages = 2) {
    IdSource local;
    MatrixOptions o;
    o.lanes = n;
    o.stereo = stereo;
    o.stages = stages;
    return paste(matrixBlocks(local, o));
  }
  DeviceId spread(uint32_t n, bool stereo) {
    IdSource local;
    SpreadOptions o;
    o.lanes = n;
    o.stereo = stereo;
    return paste(spreadBlocks(local, o));
  }
  DeviceId module(std::string_view key) { return test_blocks::addModule(store, track, key, ops::kOffPath); }
  DeviceId atom(std::string_view name) {
    return edit(ops::addDevice(doc(), store.ids(), track, std::string(kAtomDevicePrefix) + std::string(name), DeviceKind::AudioEffect,
                               ops::kOffPath))
        .devices.at(0);
  }
  WireId wire(DeviceId from, std::string_view port, DeviceId to, std::string_view param) {
    Wire w;
    w.id = store.ids().wire();
    w.from = from;
    w.port = std::string(port);
    w.to = to;
    w.param = std::string(param);
    w.law = WireLaw::Raw;
    const pq::Status st = store.dispatch(AddWire{w});
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    return w.id;
  }
  uint32_t count(DeviceId g) const {
    const DeviceValue* v = dev(g).setting(kLaneCountSetting);
    return v != nullptr ? static_cast<uint32_t>(v->value) : 0u;
  }
  bool stereo(DeviceId g) const { return laneStereoOf(dev(g)); }
  LoweredProject lowered() const {
    LowerOptions lo;
    lo.library = &library().library();
    lo.devices = &library();
    lo.clipSlotOf = [](TrackId) { return 0u; };
    auto low = lower(doc(), lo);
    REQUIRE_MESSAGE(low.ok(), (low.ok() ? std::string() : low.error().message));
    return std::move(*low);
  }
};

std::map<std::string, uint32_t> atomsOf(const BlockSet& set) {
  std::map<std::string, uint32_t> a;
  for (const DevicePtr& d : set.devices)
    if (isAtomDevice(*d)) ++a[std::string(atomDeviceName(*d))];
  return a;
}
uint32_t settingOf(const BlockSet& set, std::string_view name) {
  const DeviceValue* v = set.devices.front()->setting(name);
  return v != nullptr ? static_cast<uint32_t>(v->value) : 0u;
}
// The highest `index` setting of the set's channel blocks + 1: how many channels it reads.
uint32_t channelsRead(const BlockSet& set) {
  uint32_t n = 0;
  for (const DevicePtr& d : set.devices)
    if (isAtomDevice(*d) && atomDeviceName(*d) == "channel") {
      const DeviceValue* v = d->setting("index");
      n = std::max(n, (v != nullptr ? static_cast<uint32_t>(v->value) : 0u) + 1u);
    }
  return n;
}
// The atoms the lowering itself put in the track patches (not inside callees), by name: (count, widest declared).
struct Made {
  uint32_t count = 0, inputs = 0;
};
Made madeAtoms(const LoweredProject& low, std::string_view name) {
  Made m;
  for (const auto& lp : low.patches)
    for (pq::graph::NodeIndex n = 0; n < lp->patch.nodeCount(); ++n)
      if (lp->patch.node(n).kind == pq::graph::NodeKind::Atom && pq::graph::atomSignature(lp->patch.node(n).atom).name == name) {
        ++m.count;
        uint32_t in = 0;
        for (pq::graph::WireIndex x = 0; x < lp->patch.wireCount(); ++x)
          if (lp->patch.wire(x).to.node == n) ++in;
        m.inputs = std::max(m.inputs, in);
      }
  return m;
}
WireRefusal refusalOf(const LoweredProject& low, WireId w) {
  for (const WireState& s : low.wires)
    if (s.id == w) return s.status == WireStatus::Refused ? s.reason : WireRefusal::None;
  return WireRefusal::None;
}

}  // namespace

TEST_CASE("SL.1 modules: stereo lanes are 2N channels wide, N in the settings and infos; the mono builds are unchanged") {
  for (const uint32_t n : {2u, 4u, 8u}) {
    CAPTURE(n);
    for (const LaneModule kind : {LaneModule::Lanes, LaneModule::Merge, LaneModule::Unpack, LaneModule::Pack}) {
      CAPTURE(static_cast<int>(kind));
      IdSource a, b;
      LaneModuleOptions o;
      o.lanes = n;
      o.stereo = true;
      LaneModuleRoles roles;
      const BlockSet st = laneModuleBlocks(a, kind, o, &roles);
      CHECK(settingOf(st, kLaneCountSetting) == n);
      CHECK(settingOf(st, kLaneStereoSetting) == 1);
      o.lanes = 2 * n;
      o.stereo = false;
      const BlockSet wide = laneModuleBlocks(b, kind, o);
      CHECK(wide.devices.front()->setting(kLaneStereoSetting) == nullptr);
      if (kind == LaneModule::Lanes || kind == LaneModule::Merge) {
        // The same circuit as 2N mono lanes: L on the even channels, R on the odd ones.
        CHECK(atomsOf(st) == atomsOf(wide));
        if (kind == LaneModule::Merge) CHECK(channelsRead(st) == 2 * n);
      } else {
        // N jacks, each a lane's pair.
        CHECK(roles.lane.size() == n);
        size_t jacks = 0;
        for (const PanelElement& e : st.devices.front()->panel->elements)
          if (e.kind == "jack" && e.id >= kLaneJackBase && e.id < kLaneJackBase + kMaxLaneCount) {
            ++jacks;
            REQUIRE(e.binding(0) != nullptr);
            CHECK(e.binding(0)->device == roles.lane[e.id - kLaneJackBase]);
          }
        CHECK(jacks == n);
        if (kind == LaneModule::Unpack) {
          CHECK(channelsRead(st) == 2 * n);
          CHECK(atomsOf(st)["pack"] == n);
        } else {
          for (const DeviceId lane : roles.lane) {  // a child group per lane
            const auto it = std::find_if(st.devices.begin(), st.devices.end(), [&](const DevicePtr& d) { return d->id == lane; });
            REQUIRE(it != st.devices.end());
            CHECK(isGroupDevice(**it));
            CHECK((*it)->group == roles.group);
          }
        }
      }
    }
    // Spread: N values, each twice.
    {
      IdSource a;
      SpreadOptions o;
      o.lanes = n;
      o.stereo = true;
      const BlockSet st = spreadBlocks(a, o);
      CHECK(settingOf(st, kLaneCountSetting) == n);
      CHECK(settingOf(st, kLaneStereoSetting) == 1);
      CHECK(atomsOf(st)["pack"] == 2 * n - 1);
    }
    // Matrix: the butterflies of N mono lanes twice; every Delays constant twice.
    for (const uint32_t stages : {1u, 3u}) {
      IdSource a, b;
      MatrixOptions o;
      o.lanes = n;
      o.stages = stages;
      const BlockSet mono = matrixBlocks(b, o);
      o.stereo = true;
      const BlockSet st = matrixBlocks(a, o);
      CHECK(settingOf(st, kLaneCountSetting) == n);
      CHECK(settingOf(st, kLaneStereoSetting) == 1);
      CHECK(mono.devices.front()->setting(kLaneStereoSetting) == nullptr);
      std::map<std::string, uint32_t> am = atomsOf(mono), as = atomsOf(st);
      const uint32_t rotation = stages;  // (per Mix stage: one muladd for 1 − s², one mul for the angle)
      CHECK(as["muladd"] - rotation - (stages - 1) == 2 * (am["muladd"] - rotation - (stages - 1)));
      CHECK(as["channel"] == 2 * am["channel"]);
      CHECK(as["delay_whole"] == am["delay_whole"]);
      CHECK(as["sin"] == am["sin"]);
    }
  }
  // 16 stereo lanes are built as 8 (16 channels at most).
  IdSource a;
  MatrixOptions o;
  o.lanes = 16;
  o.stereo = true;
  CHECK(settingOf(matrixBlocks(a, o), kLaneCountSetting) == 8);
  CHECK(laneMergeGain(8, true) == doctest::Approx(1.0 / std::sqrt(8.0)));
  CHECK(laneMergeGain(8) == doctest::Approx(0.5));
}

TEST_CASE("SL.1 laneWidths: the kind follows the cable — shapes count lanes; no stereo lanes, no kinds") {
  Doc d;
  const DeviceId fan = d.lanes(LaneModule::Lanes, 4, true), gain = d.atom("mul"), mix = d.matrix(4, true),
                 merge = d.lanes(LaneModule::Merge, 4, true);
  const WireId a = d.wire(fan, kMainPort, gain, "a");
  const WireId b = d.wire(gain, "out", mix, kMainPort);
  const WireId c = d.wire(mix, kMainPort, merge, kMainPort);
  // A mono-lane cable beside it, of the same width.
  const DeviceId fan8 = d.lanes(LaneModule::Lanes, 8, false), gain8 = d.atom("mul"), merge8 = d.lanes(LaneModule::Merge, 8, false);
  const WireId m1 = d.wire(fan8, kMainPort, gain8, "a");
  const WireId m2 = d.wire(gain8, "out", merge8, kMainPort);
  const LaneWidths w = laneWidths(d.doc());
  CHECK(w.conflicts.empty());
  CHECK(w.bound.empty());
  for (const WireId x : {a, b, c}) {
    CHECK(w.of(x) == 8);
    CHECK(w.shapeOf(x) == LaneShape{4, true});
  }
  for (const WireId x : {m1, m2}) {
    CHECK(w.of(x) == 8);
    CHECK(w.shapeOf(x) == LaneShape{8, false});
  }
  CHECK(w.onShape(gain) == LaneShape{4, true});
  CHECK(w.onOf(gain) == 4);
  CHECK(w.onShape(mix) == LaneShape{4, true});
  CHECK(w.onShape(gain8) == LaneShape{8, false});
  CHECK(w.onShape(fan) == LaneShape{});
  // The blocks inside the Matrix (its stage delays on the lane cable) are its kind's.
  const MatrixInfo info = *matrixInfo(d.doc(), mix);
  for (const Device* in : groupMembers(findDevice(d.doc(), mix).track->devices, info.roles.delayStage.at(0)))
    if (isAtomDevice(*in) && atomDeviceName(*in) == "delay_whole") {
      CHECK(w.onShape(in->id) == LaneShape{4, true});
      const LaneTabsOwner o = laneTabsOwner(w, findDevice(d.doc(), mix).track->devices, *in);
      CHECK(o.shape() == LaneShape{4, true});
    }
  CHECK(laneShapeAhead(d.doc(), gain, "b") == LaneShape{4, true});
  CHECK(laneWidthAhead(d.doc(), gain, "b") == 8);
  CHECK(laneShapeAhead(d.doc(), gain8, "b") == LaneShape{8, false});
  // Without a stereo lane module nothing is stereo.
  Doc m;
  const DeviceId f = m.lanes(LaneModule::Lanes, 8, false), g = m.atom("mul");
  const WireId x = m.wire(f, kMainPort, g, "a");
  const LaneWidths mono = laneWidths(m.doc());
  CHECK(mono.stereoWires.empty());
  CHECK(mono.stereoOn.empty());
  CHECK(mono.conflicts.empty());
  CHECK(mono.shapeOf(x) == LaneShape{8, false});
  CHECK(mono.onOf(g) == 8);
}

TEST_CASE("SL.1 conflict: mono lanes meeting stereo lanes are reported and left out of the lowering, whatever the widths") {
  SUBCASE("8 mono lanes into a Matrix of 4 stereo lanes: the same 8 channels") {
    Doc d;
    const DeviceId fan = d.lanes(LaneModule::Lanes, 8, false), mix = d.matrix(4, true, 1), merge = d.lanes(LaneModule::Merge, 4, true);
    const WireId in = d.wire(fan, kMainPort, mix, kMainPort);
    const WireId out = d.wire(mix, kMainPort, merge, kMainPort);
    const LaneWidths w = laneWidths(d.doc());
    CHECK(w.of(in) == 8);
    CHECK(w.bound.empty());  // (the widths agree: the compiler would take it)
    REQUIRE(w.conflicts == std::vector<WireId>{in});
    CHECK(w.shapeOf(out) == LaneShape{4, true});
    const LoweredProject low = d.lowered();
    CHECK(refusalOf(low, in) == WireRefusal::LaneKind);
    CHECK(refusalOf(low, out) == WireRefusal::None);
    // One kind for the cable heals it.
    d.step(ops::setLaneStereo(d.doc(), d.store.ids(), mix, false));
    CHECK(laneWidths(d.doc()).conflicts.empty());
    CHECK(refusalOf(d.lowered(), in) == WireRefusal::None);
    CHECK(d.count(fan) == 4);  // (N is the cable's: the Matrix's 4)
  }
  SUBCASE("two kinds joining at one block: the cable that arrives second") {
    Doc d;
    const DeviceId st = d.lanes(LaneModule::Lanes, 4, true), mono = d.lanes(LaneModule::Lanes, 8, false), add = d.atom("add");
    const WireId a = d.wire(st, kMainPort, add, "a");
    const WireId b = d.wire(mono, kMainPort, add, "b");
    const LaneWidths w = laneWidths(d.doc());
    REQUIRE(w.conflicts.size() == 1);
    CHECK((w.conflicts.front() == a || w.conflicts.front() == b));
    const WireId kept = w.conflicts.front() == a ? b : a;
    CHECK(refusalOf(d.lowered(), w.conflicts.front()) == WireRefusal::LaneKind);
    CHECK(refusalOf(d.lowered(), kept) == WireRefusal::None);
  }
  SUBCASE("stereo lanes into a mono Merge and a mono Unpack") {
    Doc d;
    const DeviceId st = d.lanes(LaneModule::Lanes, 4, true), merge = d.lanes(LaneModule::Merge, 8, false),
                   unpack = d.lanes(LaneModule::Unpack, 8, false);
    const WireId a = d.wire(st, kMainPort, merge, kMainPort);
    const WireId b = d.wire(st, kMainPort, unpack, kMainPort);
    CHECK(laneWidths(d.doc()).conflicts == std::vector<WireId>{a, b});
  }
}

TEST_CASE("SL.1 setLaneStereo: one undo step for the whole cable, N kept, jack cables and lane offsets kept; 16 lanes become 8") {
  Doc d;
  const DeviceId pack = d.lanes(LaneModule::Pack, 8, false), gain = d.atom("mul"), mix = d.matrix(8, false, 3),
                 unpack = d.lanes(LaneModule::Unpack, 8, false), sp = d.spread(8, false);
  d.wire(pack, kMainPort, gain, "a");
  d.wire(sp, kMainPort, gain, "b");
  d.wire(gain, "out", mix, kMainPort);
  d.wire(mix, kMainPort, unpack, kMainPort);
  // Cables on jacks: a source into Pack's lane 3, Unpack's lane 5 into a block.
  const DeviceId src = d.atom("noise"), sink = d.atom("abs");
  const LaneModuleInfo p0 = *laneModuleInfo(d.doc(), pack), u0 = *laneModuleInfo(d.doc(), unpack);
  d.wire(src, "out", p0.roles.lane.at(2), "x");
  d.wire(u0.roles.lane.at(4), "out", sink, "x");
  // A lane mask and what is cabled between the Matrix's stages stay.
  d.edit(ops::setLaneMask(d.doc(), gain, 0b100100u));
  const MatrixInfo m0 = *matrixInfo(d.doc(), mix);
  auto jackWires = [&] {
    const LaneModuleInfo p = *laneModuleInfo(d.doc(), pack), u = *laneModuleInfo(d.doc(), unpack);
    uint32_t in = 0, out = 0;
    for (const Wire& w : wiresOf(d.doc())) {
      if (w.from == src && p.roles.lane.size() > 2 && w.to == p.roles.lane[2]) ++in;
      if (w.to == sink && u.roles.lane.size() > 4 && w.from == u.roles.lane[4]) ++out;
    }
    return std::pair<uint32_t, uint32_t>{in, out};
  };
  CHECK(jackWires() == std::pair<uint32_t, uint32_t>{1, 1});
  const size_t cursor = d.store.history().cursor();
  d.step(ops::setLaneStereo(d.doc(), d.store.ids(), mix, true));
  CHECK(d.store.history().cursor() == cursor + 1);
  for (const DeviceId g : {pack, mix, unpack, sp}) {
    CAPTURE(g.value);
    CHECK(d.stereo(g));
    CHECK(d.count(g) == 8);
  }
  {
    const LaneWidths w = laneWidths(d.doc());
    CHECK(w.conflicts.empty());
    CHECK(w.bound.empty());
    CHECK(w.onShape(gain) == LaneShape{8, true});
    CHECK(w.onShape(mix) == LaneShape{8, true});
    const MatrixInfo m1 = *matrixInfo(d.doc(), mix);
    CHECK(m1.complete);
    CHECK(m1.stereo);
    CHECK(m1.roles.mixStage == m0.roles.mixStage);  // (the stage groups stay: what is cabled between them stays)
    CHECK(m1.roles.delayStage == m0.roles.delayStage);
    CHECK(m1.roles.mix == m0.roles.mix);
    CHECK(laneModuleInfo(d.doc(), pack)->roles.lane.size() == 8);
    CHECK(laneModuleInfo(d.doc(), unpack)->roles.lane.size() == 8);
    CHECK(jackWires() == std::pair<uint32_t, uint32_t>{1, 1});
    CHECK(laneMaskOff(d.dev(gain)) == 0b100100u);
    CHECK(d.lowered().deviceErrors.empty());
  }
  // The N chip on a stereo cable: 4 for all, 16 refused.
  d.step(ops::setLaneCount(d.doc(), d.store.ids(), unpack, 4));
  for (const DeviceId g : {pack, mix, unpack, sp}) {
    CHECK(d.stereo(g));
    CHECK(d.count(g) == 4);
  }
  CHECK(jackWires() == std::pair<uint32_t, uint32_t>{1, 0});  // (Unpack's lane 5 is gone, Pack's lane 3 stays)
  const auto refused = ops::setLaneCount(d.doc(), d.store.ids(), mix, 16);
  REQUIRE(!refused.ok());
  CHECK(refused.error().message.find("1 to 8") != std::string::npos);
  // Back to mono lanes: the whole cable again, N kept.
  d.step(ops::setLaneStereo(d.doc(), d.store.ids(), pack, false));
  for (const DeviceId g : {pack, mix, unpack, sp}) {
    CHECK(!d.stereo(g));
    CHECK(d.dev(g).setting(kLaneStereoSetting) == nullptr);
    CHECK(d.count(g) == 4);
  }
  CHECK(laneWidths(d.doc()).onShape(gain) == LaneShape{4, false});
  CHECK(laneWidths(d.doc()).stereoWires.empty());
  CHECK(jackWires() == std::pair<uint32_t, uint32_t>{1, 0});
  // 16 mono lanes to Stereo: 8 stereo lanes (16 channels).
  d.step(ops::setLaneCount(d.doc(), d.store.ids(), mix, 16));
  d.step(ops::setLaneStereo(d.doc(), d.store.ids(), mix, true));
  for (const DeviceId g : {pack, mix, unpack, sp}) {
    CHECK(d.stereo(g));
    CHECK(d.count(g) == 8);
  }
  CHECK(laneWidths(d.doc()).onShape(gain) == LaneShape{8, true});
  // Refusals.
  CHECK(!ops::setLaneStereo(d.doc(), d.store.ids(), gain, true).ok());
  const DeviceId reverb = d.module("reverb");
  CHECK(!ops::setLaneStereo(d.doc(), d.store.ids(), reverb, true).ok());
}

TEST_CASE("SL.1 setLaneStereo: lane offsets index lanes and stay; from 16 lanes those past 8 go") {
  Doc d;
  const DeviceId fan = d.lanes(LaneModule::Lanes, 16, false), vca = d.module("vca"), merge = d.lanes(LaneModule::Merge, 16, false);
  d.wire(fan, kMainPort, vca, kMainPort);
  d.wire(vca, kMainPort, merge, kMainPort);
  const std::vector<const Device*> blocks = laneTabBlocks(d.doc(), vca);
  REQUIRE(!blocks.empty());
  const DeviceId knob = blocks.front()->id;
  d.edit(ops::setLaneParam(d.doc(), knob, 3, 0.25));
  d.edit(ops::setLaneParam(d.doc(), knob, 12, 0.75));
  CHECK(laneOffsetMask(d.dev(knob)) == ((1u << 3) | (1u << 12)));
  d.step(ops::setLaneStereo(d.doc(), d.store.ids(), fan, true));
  CHECK(d.count(fan) == 8);
  CHECK(laneOffsetMask(d.dev(knob)) == (1u << 3));
  const LaneWidths w = laneWidths(d.doc());
  CHECK(laneTabsOwner(w, findDevice(d.doc(), knob).track->devices, d.dev(knob)).shape() == LaneShape{8, true});
  // A lane the cable has can be set; one past N is refused.
  CHECK(ops::setLaneParam(d.doc(), knob, 7, 0.5).ok());
  CHECK(!ops::setLaneParam(d.doc(), knob, 8, 0.5).ok());
}

TEST_CASE("SL.1 lowering: a mask, a lane offset and a live spread on 4 stereo lanes — packs over 8 channels, params per lane") {
  Doc d;
  const DeviceId fan = d.lanes(LaneModule::Lanes, 4, true), vca = d.module("vca"), merge = d.lanes(LaneModule::Merge, 4, true);
  d.wire(fan, kMainPort, vca, kMainPort);
  d.wire(vca, kMainPort, merge, kMainPort);
  d.edit(ops::insertOnPath(d.doc(), d.store.ids(), merge, 0));
  const Made pack0 = madeAtoms(d.lowered(), "pack"), ch0 = madeAtoms(d.lowered(), "channel");
  const DeviceId knob = laneTabBlocks(d.doc(), vca).front()->id;
  auto params = [&] {
    std::set<std::string> names;
    for (const LoweredParam& p : d.lowered().params)
      if (p.name.find("__value__") != std::string::npos) names.insert(p.name.substr(p.name.find("__value__") + 9));
    return names;
  };
  SUBCASE("mask: lane 2 off — 8 channel picks, 2 of them the input's") {
    d.edit(ops::setLaneMask(d.doc(), vca, 0b0100u));
    const LoweredProject low = d.lowered();
    CHECK(low.deviceErrors.empty());
    CHECK(madeAtoms(low, "channel").count == ch0.count + 8);
    const Made pack = madeAtoms(low, "pack");
    CHECK(pack.count == pack0.count + 1);
    CHECK(pack.inputs == 8);
  }
  SUBCASE("a lane offset: one param for lane 2, a pack of 8") {
    d.edit(ops::setLaneParam(d.doc(), knob, 2, 0.3));
    const LoweredProject low = d.lowered();
    CHECK(params() == std::set<std::string>{"l2"});
    const Made pack = madeAtoms(low, "pack");
    CHECK(pack.count == pack0.count + 1);
    CHECK(pack.inputs == 8);
  }
  SUBCASE("a live spread: 4 fractions (per lane), a pack of 8") {
    ops::LaneSpreadChange c;
    c.lo = -0.2;
    c.hi = 0.2;
    d.edit(ops::setLaneSpread(d.doc(), knob, c));
    const LoweredProject low = d.lowered();
    CHECK(params() == std::set<std::string>{"sp_hi", "sp_lo", "sp_t0", "sp_t1", "sp_t2", "sp_t3"});
    CHECK(madeAtoms(low, "pack").inputs == 8);
    // The fractions are those of 4 lanes.
    for (const LoweredParam& p : low.params)
      if (p.name.ends_with("__value__sp_t3")) CHECK(p.value == spreadFraction(SpreadShape::Even, 4, 0, 3));
  }
}

TEST_CASE("SL.1 Spread: N on connect takes the cable's kind") {
  Doc d;
  const DeviceId fan = d.lanes(LaneModule::Lanes, 4, true), gain = d.atom("mul"), sp = d.spread(8, false);
  d.wire(fan, kMainPort, gain, "a");
  d.step(ops::connectWire(d.doc(), d.store.ids(), sp, std::string(kMainPort), gain, "b"));
  CHECK(d.count(sp) == 4);
  CHECK(d.stereo(sp));
  const LaneWidths lw = laneWidths(d.doc());
  CHECK(lw.conflicts.empty());
  CHECK(lw.onShape(gain) == LaneShape{4, true});
  // setSpread refuses 16 stereo lanes.
  ops::SpreadChange c;
  c.lanes = 16;
  CHECK(!ops::setSpread(d.doc(), d.store.ids(), sp, c).ok());
}

TEST_CASE("SL.1 laneRefusal: the words by kind") {
  const std::string stereoIn = "width mismatch: ch(8) into stereo input 'x' of Compressor";
  CHECK(laneRefusal(stereoIn) == "8 lanes into a stereo input: merge the lanes first (a Merge module)");
  // (BR25.A: a lane module set to 2 lanes, or to 1; every other stereo input takes the lanes merged)
  CHECK(laneRefusal(stereoIn, {false, true}) == "8 lanes into a module set to 2 lanes: set its lane count to 8");
  CHECK(laneRefusal(stereoIn, {true, true}) == "4 stereo lanes into a module set to 1 stereo lane: set its lane count to 4");
  CHECK(laneRefusal("width mismatch: ch(8) into mono input 'x' of Merge", {false, true}) ==
        "8 lanes into a module set to 1 lane: set its lane count to 8");
  CHECK(laneRefusal("width mismatch: ch(8) into mono input 'x' of 'd3'", {true, false}) ==
        "4 stereo lanes into a mono input: take one of them first (a channel block)");
  CHECK(laneRefusal(stereoIn, {true, false}) == "4 stereo lanes into a stereo input: merge the lanes first (a Merge module)");
  CHECK(laneRefusal("width mismatch: ch(8) into ch(16) input 'x' of g", {true, false}) ==
        "4 stereo lanes into a module set to 8 stereo lanes: set its lane count to 4");
  CHECK(laneCountRefusal("width mismatch: ch(8) and ch(16) meet at mul", 8, true) ==
        "4 stereo lanes into a module that runs 8 stereo lanes: give both the same lane count (the N chip)");
  // The document tells laneRefusal what the cable is and what it enters.
  Doc d;
  const DeviceId mono = d.lanes(LaneModule::Lanes, 8, false), st = d.lanes(LaneModule::Lanes, 4, true);
  const DeviceId compA = d.module("compressor"), compB = d.module("compressor"), merge = d.lanes(LaneModule::Merge, 16, false);
  const WireId a = d.wire(mono, kMainPort, compA, kMainPort);
  const WireId b = d.wire(st, kMainPort, compB, kMainPort);
  const WireId c = d.wire(mono, kMainPort, merge, kMainPort);
  const LaneWidths w = laneWidths(d.doc());
  CHECK(w.boundOf(compA) == 0);  // (BR25.A: the lanes are merged before it; it was 2, refused)
  CHECK(w.mergeOf(a) == 8);
  CHECK(w.boundOf(compB) == 0);  // (SL.3: on stereo lanes it runs per lane)
  CHECK(w.replicatedOf(compB) == 4);
  const LaneRefusalCable ra = laneRefusalCable(d.doc(), w, a), rb = laneRefusalCable(d.doc(), w, b), rc = laneRefusalCable(d.doc(), w, c);
  CHECK((!ra.stereoLanes && !ra.laneModule));  // (nothing to refuse there)
  CHECK((rb.stereoLanes && !rb.laneModule));   // (SL.3: nor there)
  CHECK((!rc.stereoLanes && rc.laneModule));   // (a Merge of 16)
}

// ---- SL.3 (docs/plans/SL.md "SL.3"; lanes.h "REPLICATED GROUPS"; lower.h "Replicated groups") --------------------------

TEST_CASE("SL.3 laneWidths: a module that takes a left / right pair is replicated on stereo lanes; mono lanes are merged before it") {
  for (const char* key : {"compressor", "limiter", "utility", "envelope_follower", "stereo_imager", "convolution"}) {
    CAPTURE(key);
    Doc d;
    const DeviceId st = d.lanes(LaneModule::Lanes, 4, true), m = d.module(key), merge = d.lanes(LaneModule::Merge, 4, true);
    const WireId in = d.wire(st, kMainPort, m, kMainPort);
    const WireId after = d.wire(m, kMainPort, merge, kMainPort);
    const LaneWidths w = laneWidths(d.doc());
    CHECK(w.replicatedOf(m) == 4);
    CHECK(w.boundOf(m) == 0);
    CHECK(w.merged.empty());
    CHECK(w.conflicts.empty());
    // It is ON the cable: N lanes, stereo — its lane mask and its controls' lane tabs — and what leaves it is the cable.
    CHECK(w.onShape(m) == LaneShape{4, true});
    CHECK(w.shapeOf(after) == LaneShape{4, true});
    CHECK(w.boundOf(merge) == 0);
    // Not replicated when asked not to (the lowering's fallback): merged (BR25.A; it was bound).
    const LaneWidths plain = laneWidths(d.doc(), false);
    CHECK(plain.replicated.empty());
    CHECK(plain.boundOf(m) == 0);
    CHECK(plain.mergeOf(in) == 8);
    CHECK(plain.of(after) == 0);
    // On mono lanes: merged.
    Doc e;
    const DeviceId mono = e.lanes(LaneModule::Lanes, 8, false), n = e.module(key);
    const WireId into = e.wire(mono, kMainPort, n, kMainPort);
    const LaneWidths v = laneWidths(e.doc());
    CHECK(v.replicated.empty());
    CHECK(v.boundOf(n) == 0);
    CHECK(v.mergeOf(into) == 8);
  }
  // Not a lane module (a second Lanes) and not the Reverb, which has an N of its own: the lanes are merged before them.
  for (const int which : {0, 1}) {
    CAPTURE(which);
    Doc d;
    const DeviceId st = d.lanes(LaneModule::Lanes, 4, true);
    const DeviceId m = which == 0 ? d.lanes(LaneModule::Lanes, 4, true) : d.module("reverb");
    const WireId in = d.wire(st, kMainPort, m, kMainPort);
    const LaneWidths w = laneWidths(d.doc());
    CHECK(w.replicatedOf(m) == 0);
    CHECK(w.boundOf(m) == 0);
    CHECK(w.mergeOf(in) == 8);
  }
}

TEST_CASE("SL.3 lowering: a replicated module names the document's ids only; an engine's resource once per lane, a slot each") {
  Doc d;
  const DeviceId st = d.lanes(LaneModule::Lanes, 4, true), m = d.module("convolution"), merge = d.lanes(LaneModule::Merge, 4, true);
  d.wire(st, kMainPort, m, kMainPort);
  d.wire(m, kMainPort, merge, kMainPort);
  const std::optional<ConvolutionInfo> info = convolutionInfo(d.doc(), m);
  REQUIRE(info);
  // The link's side: a slot per (device, path, index) asked.
  std::map<std::tuple<uint32_t, std::string, uint32_t>, uint32_t> slots;
  LowerOptions lo;
  lo.library = &library().library();
  lo.devices = &library();
  lo.clipSlotOf = [](TrackId) { return 0u; };
  lo.metaSlotOf = [&](DeviceId dev, std::string_view path, uint32_t index) {
    const auto [it, fresh] = slots.try_emplace({dev.value, std::string(path), index}, static_cast<uint32_t>(slots.size() + 1));
    return it->second;
  };
  auto low = lower(d.doc(), lo);
  REQUIRE_MESSAGE(low.ok(), (low.ok() ? std::string() : low.error().message));
  // Every cable of the document has a state, and nothing else has one; none is refused.
  std::vector<WireId> have, want;
  for (const WireState& s : low->wires) {
    have.push_back(s.id);
    CHECK(s.status != WireStatus::Refused);
  }
  for (const Wire& w : wiresOf(d.doc())) want.push_back(w.id);
  CHECK(have == want);
  CHECK(low->missingDevices.empty());
  // Every param is a document block's.
  for (const LoweredParam& p : low->params)
    if (p.ref && p.ref->kind == ParamKind::DeviceParam) CHECK(findDevice(d.doc(), DeviceId{p.ref->owner}).device != nullptr);
  // The Convolver's sample slot: asked once per lane, as (the engine, "", index | lane << 8) — four slots, one engine.
  std::set<uint32_t> lanesSeen, slotsSeen;
  for (const LoweredProject::MetaResource& r : low->metaResources) {
    if (!r.request.convolve) continue;
    CHECK(r.device == info->roles.convolver);
    CHECK(r.request.index == 0);
    CHECK(slots.at({r.device.value, r.path, r.request.index | (r.instance << 8)}) == r.slot);
    lanesSeen.insert(r.instance);
    slotsSeen.insert(r.slot);
  }
  CHECK(lanesSeen == std::set<uint32_t>{0, 1, 2, 3});
  CHECK(slotsSeen.size() == 4);
  // Every wire end names a document cable.
  for (const WireEnd& e : low->wireEnds) CHECK(findWire(d.doc(), e.wire) != nullptr);
  // The same project lowers to the same patches (the instances' ids are a function of the document's).
  auto again = lower(d.doc(), lo);
  REQUIRE(again.ok());
  REQUIRE(again->patches.size() == low->patches.size());
  for (size_t i = 0; i < low->patches.size(); ++i) CHECK(again->patches[i]->hash == low->patches[i]->hash);
}

TEST_CASE("SL.3 lowering: a control of a replicated module is one runtime param; a lane value adds one per lane") {
  Doc d;
  const DeviceId st = d.lanes(LaneModule::Lanes, 4, true), m = d.module("compressor"), merge = d.lanes(LaneModule::Merge, 4, true);
  d.wire(st, kMainPort, m, kMainPort);
  d.wire(m, kMainPort, merge, kMainPort);
  const DeviceId threshold = test_blocks::member(d.doc(), m, "Threshold");
  REQUIRE(threshold.valid());
  auto keysOf = [&](const LoweredProject& low) {
    std::multiset<std::string> keys;
    const std::string dev = "dev" + std::to_string(threshold.value) + ":";
    for (const LoweredParam& p : low.params)
      if (p.key.starts_with(dev)) keys.insert(p.key.substr(dev.size()));
    return keys;
  };
  CHECK(keysOf(d.lowered()) == std::multiset<std::string>{"value"});
  // Its lane tabs are the cable's 4 lanes.
  const DeviceLoc loc = findDevice(d.doc(), threshold);
  CHECK(laneTabsOwner(laneWidths(d.doc()), loc.list(), *loc.device).module == m);
  CHECK(laneTabsWidth(laneWidths(d.doc()), loc.list(), *loc.device) == 4);
  d.edit(ops::setLaneParam(d.doc(), threshold, 2, 0.3));
  CHECK(keysOf(d.lowered()) == std::multiset<std::string>{"value@pos", "value__l2@pos"});
}

// ---- SL.5 (docs/plans/SL.md "SL.5"; lanes.h "Lane data"): a native engine's lane data ---------------------------------

namespace {

std::vector<pq::dsp::ImagerNode> nodesA() { return {{120.0, -0.8}, {900.0, 0.0}, {6000.0, 0.7}}; }
std::vector<pq::dsp::ImagerNode> nodesB() { return {{200.0, 0.6}, {4000.0, -0.5}}; }
// BR.AA: the Imager's Scale is a value block now (a runtime value): its only data knob is Boost (a switch). A continuous
// data knob's spread is the Convolver's Stretch here: its curve Octave over 0.5 … 2 (knob position 0.5 = 1.0).
double stretchOf(const pq::meta::DataPtr& d) { return pq::meta::convolverPrep(d.get()).stretch; }
double stretchAt(double pos) { return 0.5 * std::pow(4.0, std::clamp(pos, 0.0, 1.0)); }
// Boost at knob position `pos` (a switch: its nearest step).
bool boostAt(double pos) { return std::clamp(pos, 0.0, 1.0) >= 0.5; }

struct ImagerOnLanes {
  Doc d;
  DeviceId fan, m, engine, merge;
  ImagerOnLanes() {
    fan = d.lanes(LaneModule::Lanes, 4, true);
    m = d.module("stereo_imager");
    merge = d.lanes(LaneModule::Merge, 4, true);
    d.wire(fan, kMainPort, m, kMainPort);
    d.wire(m, kMainPort, merge, kMainPort);
    const std::optional<StereoImagerInfo> info = stereoImagerInfo(d.doc(), m);
    REQUIRE(info);
    engine = info->roles.eq;
  }
  const MetaInstance& inst() const {
    const MetaInstance* x = d.dev(engine).metaAt("");
    REQUIRE(x != nullptr);
    return *x;
  }
};

}  // namespace

TEST_CASE("SL.5 metaLaneData: a lane's own record, the data knobs' offsets and spread in knob space; no lane data: All itself") {
  const pq::meta::Type& t = pq::meta::imagerType();
  MetaInstance in = defaultMetaInstance(t);
  in.data = pq::meta::imagerWithNodes(in.data.get(), nodesA());
  // Nothing per lane: every lane plays All's record — the same pointer (the link prepares it once).
  for (uint32_t k = 0; k < 4; ++k) CHECK(metaLaneData(t, &in, k, 4) == in.data);
  CHECK(metaLaneData(t, nullptr, 0, 4) != nullptr);  // (no state: the type's default)
  // Boost spread −0.6 … −0.1 (Even) below All's On (knob 1); lane 2 has Boost off; lane 1 its own curve.
  in.laneValues = {{laneSpreadParamName("boost", LaneSpreadPart::Hi), -0.1}, {laneSpreadParamName("boost", LaneSpreadPart::Lo), -0.6},
                   {laneParamName("boost", 2), -1.0}};
  std::sort(in.laneValues.begin(), in.laneValues.end(), [](const DeviceValue& a, const DeviceValue& b) { return a.name < b.name; });
  in.laneData = {MetaLaneData{1, pq::meta::imagerWithNodes(nullptr, nodesB())}};
  for (uint32_t k = 0; k < 4; ++k) {
    CAPTURE(k);
    const pq::meta::DataPtr x = metaLaneData(t, &in, k, 4);
    const pq::dsp::ImagerCurve c = pq::meta::imagerCurve(x.get());
    const double t01 = spreadFraction(SpreadShape::Even, 4, kLaneSpreadSeed, k);
    CHECK(c.boost == (k != 2 && boostAt(1.0 - 0.6 + 0.5 * t01)));
    CHECK(c.nodes.size() == (k == 1 ? nodesB().size() : nodesA().size()));
  }
  CHECK_FALSE(pq::meta::imagerCurve(metaLaneData(t, &in, 0, 4).get()).boost);  // (knob 0.4: Off)
  CHECK(pq::meta::imagerCurve(metaLaneData(t, &in, 3, 4).get()).boost);         // (knob 0.9: On)
  {  // A continuous knob (the Convolver's Stretch): spread −0.2 … +0.2 around 1.0 (knob 0.5), in knob space.
    const pq::meta::Type& ct = pq::meta::convolverType();
    MetaInstance cv = defaultMetaInstance(ct);
    cv.laneValues = {{laneSpreadParamName("stretch", LaneSpreadPart::Hi), 0.2}, {laneSpreadParamName("stretch", LaneSpreadPart::Lo), -0.2}};
    std::sort(cv.laneValues.begin(), cv.laneValues.end(), [](const DeviceValue& a, const DeviceValue& b) { return a.name < b.name; });
    for (uint32_t k = 0; k < 4; ++k)
      CHECK(stretchOf(metaLaneData(ct, &cv, k, 4)) == doctest::Approx(stretchAt(0.3 + 0.4 * spreadFraction(SpreadShape::Even, 4, kLaneSpreadSeed, k))));
    // Reversed (lo > hi, SL.4): the lanes the other way round.
    const double first = stretchOf(metaLaneData(ct, &cv, 0, 4));
    for (DeviceValue& v : cv.laneValues) {
      if (v.name == laneSpreadParamName("stretch", LaneSpreadPart::Lo)) v.value = 0.2;
      if (v.name == laneSpreadParamName("stretch", LaneSpreadPart::Hi)) v.value = -0.2;
    }
    CHECK(stretchOf(metaLaneData(ct, &cv, 3, 4)) == doctest::Approx(first));
  }
  // Not replicated (N 0), or a lane past N: All's.
  CHECK(metaLaneData(t, &in, 1, 0) == in.data);
  CHECK(metaLaneData(t, &in, 5, 4) == in.data);
  CHECK(metaLaneMask(in) == 0b0110u);
  CHECK(metaHasSpread(in));
}

TEST_CASE("SL.5 ops: a Stereo Imager on 4 stereo lanes — a lane's curve, a data knob's spread and lane value: one undo step each, "
          "saved and loaded; refusals") {
  ImagerOnLanes x;
  Doc& d = x.d;
  const pq::meta::DataPtr all = metaLaneData(pq::meta::imagerType(), d.dev(x.engine).metaAt(""), 0, 0);
  // Lane 1's own curve: the first edit copies All's record in (its data knobs left out: they are All's).
  d.step(ops::setImagerCurve(d.doc(), x.m, nodesA(), 1u));
  REQUIRE(x.inst().laneRecord(1) != nullptr);
  CHECK(pq::meta::imagerCurve(x.inst().laneRecord(1)).nodes.size() == nodesA().size());
  CHECK(x.inst().laneRecord(1)->field("boost") == nullptr);
  CHECK(pq::meta::dataEqual(x.inst().data, all));  // All untouched
  d.step(ops::setImagerPreset(d.doc(), x.m, ImagerPreset::Tilt, 3u));
  CHECK(x.inst().laneRecord(3) != nullptr);
  // Boost's spread and lane value: the instance's lane values, named as a value block's.
  ops::LaneSpreadChange c;
  c.lo = -0.1, c.hi = -0.6;  // (reversed: kept as it is)
  d.step(ops::setMetaFieldSpread(d.doc(), x.engine, "boost", c));
  CHECK(laneSpread(x.inst().laneValues, "boost").lo == -0.1);
  CHECK(laneSpread(x.inst().laneValues, "boost").hi == -0.6);
  d.step(ops::setMetaLaneField(d.doc(), x.engine, "boost", 2, 0.0));
  // (lane 2's offset brings its knob to 0 from where All plus its spread share put it)
  CHECK(laneOffset(x.inst().laneValues, "boost", 2) ==
        doctest::Approx(-(1.0 - 0.1 - 0.5 * spreadFraction(SpreadShape::Even, 4, kLaneSpreadSeed, 2))));
  CHECK(moduleLaneOffsets(d.doc(), x.m) == 0b1110u);  // the tabs' "own values" marks
  CHECK(moduleHasSpread(d.doc(), x.m));
  // Refused: a lane past the cable's N, a field that is no data knob, a block that is no engine; a bad lane value.
  CHECK_FALSE(ops::setMetaLaneData(d.doc(), x.engine, 4, all).ok());
  CHECK_FALSE(ops::setMetaLaneField(d.doc(), x.engine, "nodes", 0, 0.5).ok());
  CHECK_FALSE(ops::setMetaLaneField(d.doc(), x.m, "boost", 0, 0.5).ok());
  CHECK_FALSE(ops::setMetaLaneField(d.doc(), x.engine, "scale", 0, 0.5).ok());  // (BR.AA: no data knob — a value block)
  CHECK_FALSE(d.store.dispatch(SetMetaLanes{x.engine, "", {{"wide__l1", 0.5}}, {}}).ok());
  CHECK_FALSE(d.store.dispatch(SetMetaLanes{x.engine, "", {{"boost__l1", 1.5}}, {}}).ok());
  CHECK_FALSE(d.store.dispatch(SetMetaLanes{x.engine, "", {}, {MetaLaneData{2, std::make_shared<const pq::meta::DataValue>(pq::meta::DataValue::num(1.0))}}}).ok());
  // The lowering: instance k plays lane k's record, over N = 4; instance 0 (nothing of its own but the spread) its own.
  {
    const LoweredProject low = d.lowered();
    std::set<uint32_t> seen;
    for (const LoweredProject::MetaResource& r : low.metaResources) {
      if (r.device != x.engine || !r.request.convolve) continue;
      CAPTURE(r.instance);
      seen.insert(r.instance);
      CHECK(r.lanes == 4);
      CHECK(pq::meta::dataEqual(r.data, metaLaneData(pq::meta::imagerType(), &x.inst(), r.instance, 4)));
      const pq::dsp::ImagerCurve cv = pq::meta::imagerCurve(r.data.get());
      CHECK(cv.boost == (r.instance != 2 && boostAt(1.0 - 0.1 - 0.5 * spreadFraction(SpreadShape::Even, 4, kLaneSpreadSeed, r.instance))));
      if (r.instance == 1) CHECK(cv.nodes.size() == nodesA().size());
    }
    CHECK(seen == std::set<uint32_t>{0, 1, 2, 3});
  }
  // Reset Lane 2: its Boost offset goes; lane 1's curve stays.
  d.step(ops::resetLane(d.doc(), x.m, 2));
  CHECK(laneOffsetMask(x.inst().laneValues) == 0u);
  CHECK(x.inst().laneRecord(1) != nullptr);
  // Reset lane curve (setMetaLaneData null): lane 3 follows All again.
  d.step(ops::setMetaLaneData(d.doc(), x.engine, 3, nullptr));
  CHECK(x.inst().laneRecord(3) == nullptr);
  // Copy Lane 1 to All: All := lane 1's record (its curve, its Boost through the spread); no lane data, no spread left.
  const pq::meta::DataPtr lane1 = metaLaneData(pq::meta::imagerType(), &x.inst(), 1, 4);
  d.step(ops::copyLaneToAll(d.doc(), x.m, 1));
  CHECK(pq::meta::dataEqual(x.inst().data, lane1));
  CHECK_FALSE(x.inst().hasLanes());
  CHECK(moduleLaneOffsets(d.doc(), x.m) == 0u);
  CHECK_FALSE(moduleHasSpread(d.doc(), x.m));
}

TEST_CASE("SL.5 lane count: N 4 → 2 drops the lanes that are gone (own records and offsets); a module-wide Clear Spread clears "
          "a data knob's") {
  ImagerOnLanes x;
  Doc& d = x.d;
  d.edit(ops::setImagerCurve(d.doc(), x.m, nodesA(), 1u));
  d.edit(ops::setImagerCurve(d.doc(), x.m, nodesB(), 3u));
  d.edit(ops::setMetaLaneField(d.doc(), x.engine, "boost", 2, 0.0));
  ops::LaneSpreadChange c;
  c.lo = -0.1, c.hi = 0.1;
  d.edit(ops::setMetaFieldSpread(d.doc(), x.engine, "boost", c));
  d.step(ops::clearLaneSpread(d.doc(), x.m));
  CHECK_FALSE(metaHasSpread(x.inst()));
  CHECK(laneOffsetMask(x.inst().laneValues) == 0b0100u);
  d.step(ops::setLaneCount(d.doc(), d.store.ids(), x.fan, 2));
  REQUIRE(d.count(x.fan) == 2);
  CHECK(x.inst().laneRecord(1) != nullptr);
  CHECK(x.inst().laneRecord(3) == nullptr);
  CHECK(laneOffsetMask(x.inst().laneValues) == 0u);
}
