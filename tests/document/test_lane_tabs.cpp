// FD.10 / FD.11 / FD.12 (docs/plans/FD.md "FD.11", "FD.12"; pq/document/lanes.h "Lane tabs"; lower.h "Lane tabs"):
// PER-LANE OFFSETS and the LIVE SPREAD of a module's controls in the document (a lane = clamp01(All + spread + its
// offset), in knob position; FD.12 at the end: spreadFraction shared with the Spread, setLaneSpread / clearLaneSpread,
// the lowering All + lerp(lo, hi, pack(t)), the responses).
//   model     laneParamName / parseLaneParam; laneTabsWidth (the block's module on the cable); laneTabBlocks; laneOffset /
//             lanePosition
//   ops       setLaneParam (an edit on a lane's page stores position − All; made / removed: Structural, changed:
//             Param), resetLane, copyLaneToAll (All := the lane's position), resetAllLanes — one undo step each;
//             refusals (no value block, lane 16, a literal: the EQ band's Type; an offset outside [−1, 1]); saved and
//             loaded
//   master    an edit of All is a param write that moves every lane (the offsets stay); All to an edge and back gives
//             the lanes' shape back (the clamp is at evaluation)
//   N change  ops::setLaneCount keeps the offsets of the lanes that stay (8 → 4: lanes 0–3), drops the others; undo
//             brings them back
//   lowering  no offset = the IR without (patch hashes), a module off a lane cable too; an offset = the control a site
//             (All's knob position + one 8-input pack of the offsets, clipped, then the curve atom); each offset its own
//             position param (lowerParams == lower()); a change of one or of All the same IR; a Spread's lane cable
//             into the control adds on top; the compiled unit builds
//   responses an EQ band's analytic response per lane: an offset moves only its channel, an edit of All every channel,
//             re-read by update()
#include <doctest/doctest.h>

#include <algorithm>
#include <complex>
#include <memory>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/commands.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/group_response.h"
#include "pq/document/lanes.h"
#include "pq/document/lower.h"
#include "pq/document/model.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "pq/dsp/curve.h"
#include "pq/engine/project_compile.h"
#include "pq/graph/atoms.h"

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
  const Device& dev(DeviceId d) const { return *findDevice(doc(), d).device; }
  DeviceId module(std::string_view key, uint32_t slot) { return test_blocks::addModule(store, track, key, slot); }
  DeviceId member(DeviceId group, std::string_view name) const {
    const DeviceId m = test_blocks::member(doc(), group, name);
    REQUIRE(m.valid());
    return m;
  }
  DeviceId atomIn(DeviceId group, std::string_view atom) const {
    const DeviceLoc l = findDevice(doc(), group);
    for (const Device* d : groupMembersDeep(l.track->devices, group))
      if (isAtomDevice(*d) && atomDeviceName(*d) == atom) return d->id;
    FAIL("no such atom block");
    return {};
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
  void lane(DeviceId block, uint32_t lane, std::optional<double> pos) { (void)edit(ops::setLaneParam(doc(), block, lane, pos)); }
  double all(DeviceId block) const {
    const DeviceValue* v = dev(block).param(kValueParam);
    return v != nullptr ? v->value : 0.0;
  }
  void setAll(DeviceId block, double pos) { (void)edit(ops::setDeviceParam(doc(), block, std::string(kValueParam), pos)); }
  // Lane `lane`'s knob position now (All + its offset, clamped).
  double at(DeviceId block, uint32_t lane, uint32_t lanes = 8) const { return lanePosition(dev(block), lane, all(block), lanes); }
  double offset(DeviceId block, uint32_t lane) const { return laneOffset(dev(block), lane); }
  LoweredProject lowered() const {
    LowerOptions lo;
    lo.library = &library().library();
    lo.devices = &library();
    lo.clipSlotOf = [](TrackId) { return 0u; };
    auto low = lower(doc(), lo);
    REQUIRE_MESSAGE(low.ok(), (low.ok() ? std::string() : low.error().message));
    return std::move(*low);
  }
  std::vector<uint64_t> hashes() const {
    std::vector<uint64_t> h;
    for (const auto& lp : lowered().patches) h.push_back(lp->hash);
    return h;
  }
  // The project compiles (every unit builds).
  void compiles() const {
    const LoweredProject low = lowered();
    pq::engine::ProjectCompileOptions co;
    co.sampleRate = 48000.0;
    co.maxBlockFrames = 1024;
    pq::engine::ProjectCompiler compiler(co);
    auto build = compiler.build(low.graph);
    REQUIRE_MESSAGE(build.ok(), (build.ok() ? std::string() : build.error().message));
  }
  // The class of `c` applied to the current snapshot.
  ChangeSet classOf(const Command& c) const {
    ChangeSet cs;
    auto r = apply(store.current(), c, cs);
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return cs;
  }
};

uint32_t packsOf(const LoweredProject& low, uint32_t inputs) {
  uint32_t count = 0;
  for (const auto& lp : low.patches)
    for (pq::graph::NodeIndex n = 0; n < lp->patch.nodeCount(); ++n)
      if (lp->patch.node(n).kind == pq::graph::NodeKind::Atom && pq::graph::atomSignature(lp->patch.node(n).atom).name == "pack" &&
          lp->patch.node(n).numInputs == inputs)
        ++count;
  return count;
}
const LoweredParam* paramOf(const std::vector<LoweredParam>& ps, std::string_view key) {
  for (const LoweredParam& p : ps)
    if (p.key == key) return &p;
  return nullptr;
}

// Lanes N → Delay Tap → Merge N on the track's path.
struct Chain {
  Doc d;
  DeviceId fan, tap, merge, time, sync;
  Chain() {
    fan = d.module("lanes", 0);
    tap = d.module("delay_tap", 1);
    merge = d.module("merge", 2);
    time = d.member(tap, "Time");
    sync = d.member(tap, "Sync");
  }
};

}  // namespace

TEST_CASE("FD.10 lane tabs: names, the module's N, the blocks of a module") {
  CHECK(laneParamName(kValueParam, 3) == "value__l3");
  CHECK(laneParamName(kValueParam, 15) == "value__l15");
  std::string_view base;
  uint32_t lane = 99;
  CHECK(parseLaneParam("value__l3", base, lane));
  CHECK(base == "value");
  CHECK(lane == 3);
  CHECK(parseLaneParam("value__l15", base, lane));
  CHECK(lane == 15);
  CHECK_FALSE(parseLaneParam("value__l16", base, lane));
  CHECK_FALSE(parseLaneParam("value__l03", base, lane));
  CHECK_FALSE(parseLaneParam("value__l", base, lane));
  CHECK_FALSE(parseLaneParam("value", base, lane));
  CHECK_FALSE(parseLaneParam("__l3", base, lane));
  CHECK(laneParamBase("value__l7") == "value");
  CHECK(laneParamBase("value") == "value");
  Chain c;
  const LaneWidths lw = laneWidths(c.d.doc());
  const DeviceLoc l = findDevice(c.d.doc(), c.time);
  CHECK(laneTabsWidth(lw, l.list(), *l.device) == 8);                         // its module: the Tap on 8 lanes
  CHECK(laneTabsWidth(lw, l.list(), c.d.dev(c.tap)) == 8);
  CHECK(laneTabsWidth(lw, l.list(), c.d.dev(c.fan)) == 0);  // stereo in: Lanes is not on the cable
  const std::vector<const Device*> blocks = laneTabBlocks(c.d.doc(), c.tap);
  CHECK(std::find(blocks.begin(), blocks.end(), &c.d.dev(c.time)) != blocks.end());
  CHECK(std::all_of(blocks.begin(), blocks.end(), [](const Device* d) { return isValueDevice(*d); }));
  CHECK(laneTabBlocks(c.d.doc(), c.time).size() == 1);
  CHECK(moduleLaneOffsets(c.d.doc(), c.tap) == 0);
  // A stereo project: no tabs.
  Doc plain;
  const DeviceId tap = plain.module("delay_tap", 0);
  const DeviceLoc pl = findDevice(plain.doc(), plain.member(tap, "Time"));
  CHECK(laneTabsWidth(laneWidths(plain.doc()), pl.list(), *pl.device) == 0);
}

TEST_CASE("FD.11 setLaneParam / resetLane / copyLaneToAll / resetAllLanes: offsets from All, one undo step each, the classes, refusals, saved and loaded") {
  Chain c;
  Doc& d = c.d;
  const Snapshot never = d.store.current();
  d.setAll(c.time, 0.5);
  const double all = d.all(c.time);
  size_t cursor = d.store.history().cursor();
  // Made: Structural (the lowering adds the lanes' offsets). An edit on lane 4's page at 0.2 stores 0.2 − All.
  CHECK(d.classOf(SetDeviceParam{c.time, "value__l3", -0.3}).has(kChangeStructural));
  d.lane(c.time, 3, 0.2);
  CHECK(d.store.history().cursor() == cursor + 1);
  REQUIRE(d.dev(c.time).param("value__l3") != nullptr);
  CHECK(d.dev(c.time).param("value__l3")->value == 0.2 - all);
  CHECK(d.at(c.time, 3) == doctest::Approx(0.2));
  CHECK(d.all(c.time) == all);    // All stays
  CHECK(d.at(c.time, 2) == all);  // a lane without an offset is All
  CHECK(laneOffsetMask(d.dev(c.time)) == 0b1000u);
  CHECK(moduleLaneOffsets(d.doc(), c.tap) == 0b1000u);
  // Changed: a param write, no compile — as a knob turn on All.
  {
    const ChangeSet cs = d.classOf(SetDeviceParam{c.time, "value__l3", -0.25});
    CHECK_FALSE(cs.has(kChangeStructural));
    CHECK(cs.has(kChangeParam));
    REQUIRE(cs.params.size() == 1);
    CHECK(cs.params[0] == ParamRef::device(c.time, "value__l3"));
  }
  d.lane(c.time, 3, 0.25);
  CHECK(d.store.history().cursor() == cursor + 2);
  CHECK(d.offset(c.time, 3) == 0.25 - all);
  // The same value again: nothing.
  CHECK(ops::setLaneParam(d.doc(), c.time, 3, 0.25)->empty());
  // Editing All changes All only — the offset stays, so the lane moves with it.
  (void)d.edit(ops::setDeviceParam(d.doc(), c.time, std::string(kValueParam), 0.7));
  CHECK(d.offset(c.time, 3) == 0.25 - all);
  CHECK(d.at(c.time, 3) == doctest::Approx(0.45));
  // Removed: Structural, the lane follows All again.
  CHECK(d.classOf(SetDeviceParam{c.time, "value__l3", std::nullopt}).has(kChangeStructural));
  d.lane(c.time, 3, std::nullopt);
  CHECK(d.dev(c.time).param("value__l3") == nullptr);
  CHECK(laneOffsetMask(d.dev(c.time)) == 0);
  // Refusals: an atom block, lane 16, a missing block; a menu that chooses a branch (the EQ band's Type: a literal).
  CHECK_FALSE(ops::setLaneParam(d.doc(), d.atomIn(c.tap, "delay_fade"), 1, 0.5).ok());
  CHECK_FALSE(ops::setLaneParam(d.doc(), c.time, kMaxLaneTabs, 0.5).ok());
  CHECK_FALSE(ops::setLaneParam(d.doc(), c.time, 8, 0.5).ok());  // SW-A-05: past the cable's 8 lanes
  CHECK(ops::setLaneParam(d.doc(), c.time, 7, 0.5).ok());
  CHECK_FALSE(ops::setLaneParam(d.doc(), DeviceId{99999}, 1, 0.5).ok());
  {
    const DeviceId band = d.module("eq_band", 2);
    CHECK_FALSE(ops::setLaneParam(d.doc(), d.member(band, "Type"), 1, 0.5).ok());
    CHECK(ops::setLaneParam(d.doc(), d.member(band, "Frequency"), 1, 0.5).ok());
    REQUIRE(d.store.undo());
  }
  // The store refuses a lane name on anything but a value block's value, and an offset outside [−1, 1] (All's knob
  // position stays in [0, 1]).
  CHECK_FALSE(d.store.dispatch(SetDeviceParam{d.atomIn(c.tap, "delay_fade"), "value__l1", 0.5}).ok());
  CHECK_FALSE(d.store.dispatch(SetDeviceParam{c.time, "value__l1", 1.5}).ok());
  CHECK_FALSE(d.store.dispatch(SetDeviceParam{c.time, "value__l1", -1.01}).ok());
  CHECK_FALSE(d.store.dispatch(SetDeviceParam{c.time, std::string(kValueParam), -0.1}).ok());

  // Two controls, three lanes (Time's All is 0.7).
  cursor = d.store.history().cursor();
  d.lane(c.time, 1, 0.1);
  d.lane(c.time, 5, 0.5);
  d.lane(c.sync, 5, 0.3);
  CHECK(d.at(c.sync, 5) == doctest::Approx(0.3));
  CHECK(moduleLaneOffsets(d.doc(), c.tap) == 0b100010u);
  // Saved and loaded.
  {
    pq::Result<std::string> text = serializeProject(d.doc());
    REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
    pq::Result<LoadedProject> back = parseProject(*text);
    REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
    CHECK(*back->project == d.doc());
    CHECK(findDevice(*back->project, c.time).device->param("value__l5")->value == d.offset(c.time, 5));
  }
  // Reset Lane 5: both controls' lane 5, lane 1 stays. One step.
  size_t h = d.store.history().cursor();
  (void)d.edit(ops::resetLane(d.doc(), c.tap, 5));
  CHECK(d.store.history().cursor() == h + 1);
  CHECK(moduleLaneOffsets(d.doc(), c.tap) == 0b10u);
  CHECK(d.dev(c.sync).param("value__l5") == nullptr);
  REQUIRE(d.store.undo());
  CHECK(moduleLaneOffsets(d.doc(), c.tap) == 0b100010u);
  // Copy Lane 5 to All: Time's All is lane 5's 0.5, Sync's 0.3, no offset left (every lane equals All). One step.
  (void)d.edit(ops::copyLaneToAll(d.doc(), c.tap, 5));
  CHECK(d.store.history().cursor() == h + 1);
  CHECK(moduleLaneOffsets(d.doc(), c.tap) == 0);
  CHECK(d.all(c.time) == doctest::Approx(0.5));
  CHECK(d.all(c.sync) == doctest::Approx(0.3));
  REQUIRE(d.store.undo());
  // Copy a lane without offsets to All: All stays, the offsets go (every lane is All).
  (void)d.edit(ops::copyLaneToAll(d.doc(), c.tap, 2));
  CHECK(moduleLaneOffsets(d.doc(), c.tap) == 0);
  CHECK(d.dev(c.time).param(kValueParam)->value == 0.7);
  REQUIRE(d.store.undo());
  // Reset All Lanes: one step, nothing left.
  (void)d.edit(ops::resetAllLanes(d.doc(), c.tap));
  CHECK(d.store.history().cursor() == h + 1);
  CHECK(moduleLaneOffsets(d.doc(), c.tap) == 0);
  REQUIRE(d.store.undo());
  CHECK(moduleLaneOffsets(d.doc(), c.tap) == 0b100010u);
  (void)never;
}

TEST_CASE("FD.10 N change: the offsets of the lanes that stay stay, the others go; one undo step") {
  Chain c;
  Doc& d = c.d;
  d.lane(c.time, 0, 0.1);
  d.lane(c.time, 3, 0.3);
  d.lane(c.time, 5, 0.5);
  d.lane(c.sync, 7, 0.7);
  const size_t h = d.store.history().cursor();
  (void)d.edit(ops::setLaneCount(d.doc(), d.store.ids(), c.fan, 4));  // the whole cable (FD.9): Lanes and Merge
  CHECK(d.store.history().cursor() == h + 1);
  CHECK(laneWidths(d.doc()).onOf(c.tap) == 4);
  CHECK(laneOffsetMask(d.dev(c.time)) == 0b1001u);
  CHECK(laneOffsetMask(d.dev(c.sync)) == 0);
  // Growing again: the new lanes follow All.
  (void)d.edit(ops::setLaneCount(d.doc(), d.store.ids(), c.fan, 8));
  CHECK(laneOffsetMask(d.dev(c.time)) == 0b1001u);
  REQUIRE(d.store.undo());
  REQUIRE(d.store.undo());
  CHECK(laneOffsetMask(d.dev(c.time)) == 0b101001u);
  CHECK(laneOffsetMask(d.dev(c.sync)) == 0b10000000u);
  // 16 lanes: everything stays.
  (void)d.edit(ops::setLaneCount(d.doc(), d.store.ids(), c.fan, 16));
  CHECK(laneOffsetMask(d.dev(c.time)) == 0b101001u);
}

TEST_CASE("FD.11 lowering: no offset is the IR without; an offset makes the control a site — All + one pack of 8 offsets — each offset its own position param") {
  Chain c;
  Doc& d = c.d;
  const std::vector<uint64_t> plain = d.hashes();
  const uint32_t packs0 = packsOf(d.lowered(), 8);
  d.lane(c.time, 3, 0.2);
  d.lane(c.time, 6, 0.6);
  CHECK(d.hashes() != plain);
  const LoweredProject low = d.lowered();
  CHECK(packsOf(low, 8) == packs0 + 1);  // one pack: the offsets (0 on lanes 0–2, 4, 5, 7)
  const std::string dev = "dev" + std::to_string(c.time.value) + ":";
  const std::string pos(kPositionKeySuffix);
  const LoweredParam* l3 = paramOf(low.params, dev + "value__l3" + pos);
  const LoweredParam* l6 = paramOf(low.params, dev + "value__l6" + pos);
  const LoweredParam* a = paramOf(low.params, dev + "value" + pos);  // All: its knob position (the site's)
  REQUIRE(l3 != nullptr);
  REQUIRE(l6 != nullptr);
  REQUIRE(a != nullptr);
  CHECK(paramOf(low.params, dev + "value") == nullptr);
  CHECK(paramOf(low.params, dev + "value__l1" + pos) == nullptr);  // no offset: no param (the lane is All)
  CHECK(a->value == static_cast<float>(d.all(c.time)));
  CHECK(l3->value == static_cast<float>(d.offset(c.time, 3)));
  CHECK(l6->value == static_cast<float>(d.offset(c.time, 6)));
  CHECK(l3->name == "d" + std::to_string(c.time.value) + "__value__l3");
  REQUIRE(l3->ref.has_value());
  CHECK(*l3->ref == ParamRef::device(c.time, "value__l3"));
  CHECK(l3->position);
  CHECK(a->position);
  // The control is a curve site (its curve atom after All + offsets), not held by the response displays.
  {
    const auto site = std::find_if(low.curves.begin(), low.curves.end(), [&](const CurveSite& s) { return s.device == c.time; });
    REQUIRE(site != low.curves.end());
    CHECK(site->param == kValueParam);
    CHECK_FALSE(site->held);
  }
  // The paramOnly fast path lists the same.
  {
    const std::vector<LoweredParam> fast = lowerParams(d.doc(), false, library());
    const LoweredParam* f3 = paramOf(fast, dev + "value__l3" + pos);
    REQUIRE(f3 != nullptr);
    CHECK(f3->value == l3->value);
    CHECK(f3->name == l3->name);
    REQUIRE(paramOf(fast, dev + "value" + pos) != nullptr);
  }
  d.compiles();
  // A change of an offset, or of All (the master page: every lane moves): the same IR (param writes).
  const std::vector<uint64_t> with = d.hashes();
  d.lane(c.time, 3, 0.4);
  CHECK(d.hashes() == with);
  d.setAll(c.time, 0.9);
  CHECK(d.hashes() == with);
  CHECK(paramOf(d.lowered().params, dev + "value" + pos)->value == 0.9f);
  // Reset: the IR without again (the pack's nodes come from the literal pool: nothing left behind).
  (void)d.edit(ops::resetAllLanes(d.doc(), c.tap));
  CHECK(d.hashes() == plain);
  // A switched-off module ignores them (it passes its input).
  d.lane(c.time, 3, 0.2);
  REQUIRE(d.store.dispatch(SetDeviceActive{c.tap, false}).ok());
  const std::vector<uint64_t> off = d.hashes();
  (void)d.edit(ops::resetAllLanes(d.doc(), c.tap));
  CHECK(d.hashes() == off);
}

TEST_CASE("FD.10 lowering: a module off a lane cable ignores its overrides (the stereo IR)") {
  Doc d;
  const DeviceId tap = d.module("delay_tap", 0);
  const DeviceId time = d.member(tap, "Time");
  const std::vector<uint64_t> plain = d.hashes();
  // SW-A-05: setLaneParam refuses a lane the module has no cable for; an offset left stored (the cable removed after
  // the edit) is what this checks, so it is stored directly.
  CHECK_FALSE(ops::setLaneParam(d.doc(), time, 3, 0.2).ok());
  REQUIRE(d.store.dispatch(SetDeviceParam{time, laneParamName(kValueParam, 3), -0.3}).ok());
  CHECK(d.hashes() == plain);
  CHECK(paramOf(d.lowered().params, "dev" + std::to_string(time.value) + ":value__l3") == nullptr);
  CHECK(paramOf(d.lowered().params, "dev" + std::to_string(time.value) + ":value__l3" + std::string(kPositionKeySuffix)) == nullptr);
}

TEST_CASE("FD.11 lowering: a Spread's lane cable into the control adds on top — All + the offsets, the offset a position param") {
  Chain c;
  Doc& d = c.d;
  IdSource local;
  SpreadOptions so;
  so.lanes = 8;
  const DeviceId spread = d.edit(ops::pasteBlocks(d.doc(), d.store.ids(), d.track, spreadBlocks(local, so))).devices.at(0);
  (void)d.wire(spread, kMainPort, c.time, kValueParam, WireLaw::Depth);  // (MD.1: a Depth cable, in position)
  const uint32_t packs0 = packsOf(d.lowered(), 8);
  d.lane(c.time, 2, 0.3);
  const LoweredProject low = d.lowered();
  CHECK(packsOf(low, 8) == packs0 + 1);
  const std::string dev = "dev" + std::to_string(c.time.value) + ":";
  const LoweredParam* l2 = paramOf(low.params, dev + "value__l2" + std::string(kPositionKeySuffix));
  REQUIRE(l2 != nullptr);
  CHECK(l2->position);
  CHECK(l2->value == static_cast<float>(0.3 - d.all(c.time)));
  REQUIRE(paramOf(low.params, dev + "value" + std::string(kPositionKeySuffix)) != nullptr);
  for (const WireState& s : wireStates(d.doc(), library())) {
    CAPTURE(s.id.value);
    CHECK((s.status == WireStatus::Lowered || s.status == WireStatus::Delayed));
  }
  d.compiles();
}

TEST_CASE("FD.11 responses: an EQ band's analytic response is per lane — an offset moves only its channel, All every channel, re-read without preparing again") {
  Chain c;
  Doc& d = c.d;
  const DeviceId band = d.module("eq_band", 2);  // after the Tap, on the 8 lanes
  const DeviceId freq = d.member(band, "Frequency");
  const DeviceId gain = d.member(band, "Gain");
  (void)d.edit(ops::setDeviceParamValue(d.doc(), library(), gain, std::string(kValueParam), 12.0));  // a Bell +12 dB
  d.lane(freq, 3, 0.2);
  const LoweredProject low = d.lowered();
  GroupResponse r;
  REQUIRE(r.prepare(d.doc(), low, library(), band).ok());
  REQUIRE(r.inChannels() == 8);
  REQUIRE(r.outChannels() == 8);
  const std::vector<double> hz = {100.0, 300.0, 1000.0, 3000.0, 10000.0};
  auto mag = [&](uint16_t ch) {
    std::vector<std::complex<double>> h(hz.size() * 64);
    REQUIRE(r.evaluate(hz, 48000.0, h) != pq::graph::ResponseKind::Unavailable);
    std::vector<double> m;
    for (size_t k = 0; k < hz.size(); ++k) m.push_back(std::abs(h[(k * 8 + ch) * 8 + ch]));
    return m;
  };
  const std::vector<double> a0 = mag(0), a3 = mag(3), a5 = mag(5);
  CHECK(a0 == a5);  // both follow All
  CHECK(a0 != a3);
  // A param write on lane 4's override: update() re-reads it (no prepare); lane 1 unchanged.
  const uint64_t stamp = r.stamp();
  d.lane(freq, 3, 0.8);
  r.update(d.doc());
  CHECK(r.stamp() != stamp);
  CHECK(mag(0) == a0);
  const std::vector<double> b3 = mag(3);
  CHECK(b3 != a3);
  // The master page: an edit of All moves every channel (the offset rides on it); still no prepare.
  d.setAll(freq, std::min(1.0, d.all(freq) + 0.1));
  r.update(d.doc());
  CHECK(mag(0) != a0);
  CHECK(mag(5) == mag(0));
  CHECK(mag(3) != b3);
}

TEST_CASE("FD.11 master page: an edit of All moves every lane by the same amount; All to an edge and back gives the shape back") {
  Chain c;
  Doc& d = c.d;
  d.setAll(c.time, 0.5);
  d.lane(c.time, 1, 0.8);
  d.lane(c.time, 4, 0.1);
  const ChangeSet cs = d.classOf(SetDeviceParam{c.time, std::string(kValueParam), 0.6});
  CHECK_FALSE(cs.has(kChangeStructural));  // a knob turn on All: a param write
  d.setAll(c.time, 0.6);
  CHECK(d.at(c.time, 1) == doctest::Approx(0.9));
  CHECK(d.at(c.time, 4) == doctest::Approx(0.2));
  CHECK(d.at(c.time, 2) == 0.6);
  // All at the top: lane 2 is clamped at 1 (lane 5 below it); back at 0.5: the shape as it was.
  d.setAll(c.time, 1.0);
  CHECK(d.at(c.time, 1) == 1.0);
  CHECK(d.at(c.time, 4) == doctest::Approx(0.6));
  d.setAll(c.time, 0.0);
  CHECK(d.at(c.time, 4) == 0.0);
  CHECK(d.at(c.time, 1) == doctest::Approx(0.3));
  d.setAll(c.time, 0.5);
  CHECK(d.at(c.time, 1) == doctest::Approx(0.8));
  CHECK(d.at(c.time, 4) == doctest::Approx(0.1));
  // The offsets never moved.
  CHECK(d.offset(c.time, 1) == doctest::Approx(0.3));
  CHECK(d.offset(c.time, 4) == doctest::Approx(-0.4));
  // Reset Lane: that lane is All again; Reset All Lanes: every lane.
  (void)d.edit(ops::resetLane(d.doc(), c.tap, 1));
  CHECK(d.at(c.time, 1) == 0.5);
  CHECK(d.at(c.time, 4) == doctest::Approx(0.1));
  (void)d.edit(ops::resetAllLanes(d.doc(), c.tap));
  CHECK(d.at(c.time, 4) == 0.5);
}

// ---- FD.12: a control's live spread (lanes.h "Lane tabs"; edit_ops.h "FD.12"; lower.h "Lane tabs") -------------------

namespace {
void spread(Doc& d, DeviceId block, double lo, double hi, std::optional<SpreadShape> shape = std::nullopt,
            std::optional<uint32_t> seed = std::nullopt) {
  ops::LaneSpreadChange c;
  c.lo = lo;
  c.hi = hi;
  c.shape = shape;
  c.seed = seed;
  (void)d.edit(ops::setLaneSpread(d.doc(), block, c));
}
ops::LaneSpreadChange ends(double lo, double hi) {
  ops::LaneSpreadChange c;
  c.lo = lo;
  c.hi = hi;
  return c;
}
uint32_t atomsOf(const LoweredProject& low, std::string_view name) {
  uint32_t count = 0;
  for (const auto& lp : low.patches)
    for (pq::graph::NodeIndex n = 0; n < lp->patch.nodeCount(); ++n)
      if (lp->patch.node(n).kind == pq::graph::NodeKind::Atom && pq::graph::atomSignature(lp->patch.node(n).atom).name == name) ++count;
  return count;
}
}  // namespace

TEST_CASE("FD.12 spread: the lanes' fractions are the Spread module's (one function), spread i = lo + (hi - lo) * t i; the names") {
  for (const SpreadShape shape : {SpreadShape::Even, SpreadShape::Random, SpreadShape::Scatter})
    for (const uint32_t n : {2u, 4u, 8u, 16u}) {
      CAPTURE(n);
      const std::vector<float> t = spreadFractions(shape, n, 7);
      REQUIRE(t.size() == n);
      for (uint32_t i = 0; i < n; ++i) CHECK(spreadFraction(shape, n, 7, i) == t[i]);
      CHECK(spreadFraction(shape, n, 7, n) == 0.0f);  // past the last lane
    }
  CHECK(spreadFraction(SpreadShape::Even, 17, 1, 1) == 0.0f);  // no fractions for an N the Spread has none for
  LaneSpread s;
  s.on = true;
  s.lo = -0.2;
  s.hi = 0.4;
  CHECK(s.at(0, 8) == doctest::Approx(-0.2));
  CHECK(s.at(7, 8) == doctest::Approx(0.4));
  CHECK(s.at(3, 8) == doctest::Approx(-0.2 + 0.6 * 3.0 / 7.0));
  s.shape = SpreadShape::Random;
  s.seed = 5;
  CHECK(s.at(2, 4) == doctest::Approx(-0.2 + 0.6 * spreadFraction(SpreadShape::Random, 4, 5, 2)));
  s.on = false;
  CHECK(s.at(7, 8) == 0.0);
  // Names: they are the control's (laneParamBase), not lane offsets.
  std::string_view base;
  LaneSpreadPart part{};
  CHECK(laneSpreadParamName(kValueParam, LaneSpreadPart::Lo) == "value__sp_lo");
  CHECK(laneSpreadParamName(kValueParam, LaneSpreadPart::Seed) == "value__sp_seed");
  CHECK(parseLaneSpreadParam("value__sp_hi", base, part));
  CHECK(base == "value");
  CHECK(part == LaneSpreadPart::Hi);
  CHECK_FALSE(parseLaneSpreadParam("__sp_hi", base, part));
  CHECK_FALSE(parseLaneSpreadParam("value", base, part));
  uint32_t lane = 0;
  CHECK_FALSE(parseLaneParam("value__sp_lo", base, lane));
  CHECK(laneParamBase("value__sp_shape") == "value");
}

TEST_CASE("FD.12 setLaneSpread / clearLaneSpread: the params, the classes, one undo step each, every lane's position, with a lane offset, Copy / Reset, refusals, saved and loaded") {
  Chain c;
  Doc& d = c.d;
  d.setAll(c.time, 0.5);
  size_t cursor = d.store.history().cursor();
  // Made: both ends stored (Structural: the lowering adds the spread); Even is the default shape (not stored).
  CHECK(d.classOf(SetDeviceParam{c.time, "value__sp_lo", -0.1}).has(kChangeStructural));
  spread(d, c.time, -0.2, 0.2);
  CHECK(d.store.history().cursor() == cursor + 1);
  REQUIRE(d.dev(c.time).param("value__sp_lo") != nullptr);
  CHECK(d.dev(c.time).param("value__sp_lo")->value == -0.2);
  CHECK(d.dev(c.time).param("value__sp_hi")->value == 0.2);
  CHECK(d.dev(c.time).param("value__sp_shape") == nullptr);
  CHECK(laneSpread(d.dev(c.time)).on);
  CHECK(moduleHasSpread(d.doc(), c.tap));
  CHECK_FALSE(laneSpread(d.dev(c.sync)).on);
  // Every lane: All + lo + (hi - lo) * i / 7 (Even on 8 lanes).
  for (uint32_t i = 0; i < 8; ++i) CHECK(d.at(c.time, i) == doctest::Approx(0.5 - 0.2 + 0.4 * i / 7.0));
  // A change of an end: a param write (no compile), as a knob turn on All.
  {
    const ChangeSet cs = d.classOf(SetDeviceParam{c.time, "value__sp_hi", 0.3});
    CHECK_FALSE(cs.has(kChangeStructural));
    CHECK(cs.has(kChangeParam));
  }
  spread(d, c.time, -0.1, 0.3);
  CHECK(d.store.history().cursor() == cursor + 2);
  // SL.4: lo > hi is kept (no longer swapped, on the user's request: a spread dragged past 0 inverts) — the lanes in
  // reversed order (lane 0 at All + 0.3, lane 7 at All − 0.1), one step. The same again: nothing. Back: one more step.
  spread(d, c.time, 0.3, -0.1);
  CHECK(d.store.history().cursor() == cursor + 3);
  CHECK(d.dev(c.time).param("value__sp_lo")->value == 0.3);
  CHECK(d.dev(c.time).param("value__sp_hi")->value == -0.1);
  for (uint32_t i = 0; i < 8; ++i) CHECK(d.at(c.time, i) == doctest::Approx(0.5 + 0.3 - 0.4 * i / 7.0));
  CHECK(ops::setLaneSpread(d.doc(), c.time, ends(0.3, -0.1))->empty());
  spread(d, c.time, -0.1, 0.3);
  CHECK(d.store.history().cursor() == cursor + 4);
  CHECK(ops::setLaneSpread(d.doc(), c.time, ends(-0.1, 0.3))->empty());
  // The shape and the seed: param writes (SW-B-09: the fractions are the lowering's runtime params), stored or not.
  for (const char* name : {"value__sp_shape", "value__sp_seed"}) {
    CAPTURE(name);
    const ChangeSet cs = d.classOf(SetDeviceParam{c.time, name, 1.0});
    CHECK_FALSE(cs.has(kChangeStructural));
    CHECK(cs.has(kChangeParam));
  }
  spread(d, c.time, -0.1, 0.3, SpreadShape::Random, 4);
  CHECK(d.dev(c.time).param("value__sp_shape")->value == 1.0);
  CHECK(d.dev(c.time).param("value__sp_seed")->value == 4.0);
  CHECK(d.at(c.time, 2) == doctest::Approx(0.5 - 0.1 + 0.4 * spreadFraction(SpreadShape::Random, 8, 4, 2)));
  spread(d, c.time, -0.1, 0.3, SpreadShape::Even);  // back to Even: neither stored
  CHECK(d.dev(c.time).param("value__sp_shape") == nullptr);
  CHECK(d.dev(c.time).param("value__sp_seed") == nullptr);
  // Moving All moves the whole range.
  d.setAll(c.time, 0.6);
  CHECK(d.at(c.time, 0) == doctest::Approx(0.5));
  CHECK(d.at(c.time, 7) == doctest::Approx(0.9));
  // A lane offset adds on top; an edit on a lane's page stores position - All - spread i.
  d.lane(c.time, 7, 0.95);
  CHECK(d.offset(c.time, 7) == doctest::Approx(0.95 - 0.6 - 0.3));
  CHECK(d.at(c.time, 7) == doctest::Approx(0.95));
  CHECK(d.at(c.time, 0) == doctest::Approx(0.5));
  // Reset All Lanes: the offsets go, the spread stays.
  cursor = d.store.history().cursor();
  (void)d.edit(ops::resetAllLanes(d.doc(), c.tap));
  CHECK(d.offset(c.time, 7) == 0.0);
  CHECK(laneSpread(d.dev(c.time)).on);
  CHECK(d.at(c.time, 7) == doctest::Approx(0.9));
  REQUIRE(d.store.undo());
  // Copy Lane 4 to All: All := lane 4's position (its spread and offset), the spread and the offsets go. One step.
  const double lane4 = d.at(c.time, 3);
  (void)d.edit(ops::copyLaneToAll(d.doc(), c.tap, 3));
  CHECK(d.store.history().cursor() == cursor + 1);
  CHECK(d.all(c.time) == doctest::Approx(lane4));
  CHECK_FALSE(laneSpread(d.dev(c.time)).on);
  CHECK(laneOffsetMask(d.dev(c.time)) == 0);
  REQUIRE(d.store.undo());
  CHECK(laneSpread(d.dev(c.time)).on);
  // Saved and loaded.
  spread(d, c.sync, 0.0, 0.5, SpreadShape::Scatter);
  {
    pq::Result<std::string> text = serializeProject(d.doc());
    REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
    pq::Result<LoadedProject> back = parseProject(*text);
    REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
    CHECK(*back->project == d.doc());
    CHECK(laneSpread(*findDevice(*back->project, c.sync).device).shape == SpreadShape::Scatter);
  }
  // Clear: the one control (Structural, one step), then (no block) every control of the module.
  CHECK(d.classOf(SetDeviceParam{c.time, "value__sp_lo", std::nullopt}).has(kChangeStructural));
  cursor = d.store.history().cursor();
  (void)d.edit(ops::clearLaneSpread(d.doc(), c.tap, c.time));
  CHECK(d.store.history().cursor() == cursor + 1);
  CHECK_FALSE(laneSpread(d.dev(c.time)).on);
  CHECK(laneSpread(d.dev(c.sync)).on);
  CHECK(d.dev(c.time).param("value__sp_hi") == nullptr);
  REQUIRE(d.store.undo());
  (void)d.edit(ops::clearLaneSpread(d.doc(), c.tap));
  CHECK(d.store.history().cursor() == cursor + 1);
  CHECK_FALSE(moduleHasSpread(d.doc(), c.tap));
  CHECK(d.dev(c.sync).param("value__sp_shape") == nullptr);
  CHECK(ops::clearLaneSpread(d.doc(), c.tap)->empty());
  // Refusals: an atom block, a literal (the EQ band's Type), a missing block, a seed past the last; the store: an end
  // outside [-1, 1], a shape past Scatter or a fractional seed, a spread on anything but a value block.
  CHECK_FALSE(ops::setLaneSpread(d.doc(), d.atomIn(c.tap, "delay_fade"), ends(0.0, 0.1)).ok());
  {
    const DeviceId band = d.module("eq_band", 2);
    CHECK_FALSE(ops::setLaneSpread(d.doc(), d.member(band, "Type"), ends(0.0, 0.1)).ok());
  }
  CHECK_FALSE(ops::setLaneSpread(d.doc(), DeviceId{99999}, ends(0.0, 0.1)).ok());
  {
    ops::LaneSpreadChange bad = ends(0.0, 0.1);
    bad.shape = SpreadShape::Random;
    bad.seed = kSpreadMaxSeed + 1;
    CHECK_FALSE(ops::setLaneSpread(d.doc(), c.time, bad).ok());
  }
  CHECK_FALSE(d.store.dispatch(SetDeviceParam{c.time, "value__sp_lo", -1.5}).ok());
  CHECK_FALSE(d.store.dispatch(SetDeviceParam{c.time, "value__sp_shape", 3.0}).ok());
  CHECK_FALSE(d.store.dispatch(SetDeviceParam{c.time, "value__sp_seed", 1.5}).ok());
  CHECK_FALSE(d.store.dispatch(SetDeviceParam{d.atomIn(c.tap, "delay_fade"), "value__sp_lo", 0.1}).ok());
}

TEST_CASE("FD.12 lowering: no spread is the IR without; a spread is All + lerp(lo, hi, the fractions' pack), lo / hi position params; an end, All, the shape or the seed moves no IR; with an offset") {
  Chain c;
  Doc& d = c.d;
  const std::vector<uint64_t> plain = d.hashes();
  const LoweredProject low0 = d.lowered();
  const uint32_t packs0 = packsOf(low0, 8), lerps0 = atomsOf(low0, "lerp");
  spread(d, c.time, -0.2, 0.2);
  CHECK(d.hashes() != plain);
  const LoweredProject low = d.lowered();
  CHECK(packsOf(low, 8) == packs0 + 1);  // the fractions (no offsets: no offsets' pack)
  CHECK(atomsOf(low, "lerp") == lerps0 + 1);
  const std::string dev = "dev" + std::to_string(c.time.value) + ":";
  const std::string pos(kPositionKeySuffix);
  const LoweredParam* lo = paramOf(low.params, dev + "value__sp_lo" + pos);
  const LoweredParam* hi = paramOf(low.params, dev + "value__sp_hi" + pos);
  REQUIRE(lo != nullptr);
  REQUIRE(hi != nullptr);
  CHECK(lo->value == -0.2f);
  CHECK(hi->value == 0.2f);
  CHECK(lo->name == "d" + std::to_string(c.time.value) + "__value__sp_lo");
  REQUIRE(lo->ref.has_value());
  CHECK(*lo->ref == ParamRef::device(c.time, "value__sp_lo"));
  CHECK(lo->position);
  REQUIRE(paramOf(low.params, dev + "value" + pos) != nullptr);  // All: a site's knob position
  {
    const auto site = std::find_if(low.curves.begin(), low.curves.end(), [&](const CurveSite& s) { return s.device == c.time; });
    REQUIRE(site != low.curves.end());
    CHECK_FALSE(site->held);
  }
  {
    const std::vector<LoweredParam> fast = lowerParams(d.doc(), false, library());
    REQUIRE(paramOf(fast, dev + "value__sp_hi" + pos) != nullptr);
    CHECK(paramOf(fast, dev + "value__sp_hi" + pos)->value == hi->value);
  }
  d.compiles();
  // An end, or All: the same IR (param writes).
  const std::vector<uint64_t> with = d.hashes();
  spread(d, c.time, -0.3, 0.1);
  CHECK(d.hashes() == with);
  d.setAll(c.time, 0.8);
  CHECK(d.hashes() == with);
  // The fractions: runtime params d<id>__value__sp_t<i> (values, no ref), Even's i / 7 here.
  const LoweredProject fractions = d.lowered();
  for (uint32_t i = 0; i < 8; ++i) {
    const LoweredParam* t = paramOf(fractions.params, dev + "value__sp_t" + std::to_string(i));
    REQUIRE(t != nullptr);
    CHECK(t->name == "d" + std::to_string(c.time.value) + "__value__sp_t" + std::to_string(i));
    CHECK(t->value == spreadFraction(SpreadShape::Even, 8, 0, i));
    CHECK_FALSE(t->position);
    CHECK_FALSE(t->ref.has_value());
  }
  // SW-B-09: the shape and the seed: the same IR too (their fractions are params the link writes).
  spread(d, c.time, -0.3, 0.1, SpreadShape::Scatter);
  CHECK(d.hashes() == with);
  spread(d, c.time, -0.3, 0.1, SpreadShape::Random, 7);
  CHECK(d.hashes() == with);
  const LoweredProject random = d.lowered();
  for (uint32_t i = 0; i < 8; ++i)
    CHECK(paramOf(random.params, dev + "value__sp_t" + std::to_string(i))->value == spreadFraction(SpreadShape::Random, 8, 7, i));
  // A second control spread: its own fractions' pack (whatever the shape).
  spread(d, c.sync, 0.0, 0.2, SpreadShape::Scatter);
  CHECK(packsOf(d.lowered(), 8) == packs0 + 2);
  CHECK(atomsOf(d.lowered(), "lerp") == lerps0 + 2);
  spread(d, c.sync, 0.0, 0.2, SpreadShape::Even);
  CHECK(packsOf(d.lowered(), 8) == packs0 + 2);
  // With a lane offset: both packs; it compiles.
  d.lane(c.time, 2, 0.5);
  CHECK(packsOf(d.lowered(), 8) == packs0 + 3);
  REQUIRE(paramOf(d.lowered().params, dev + "value__l2" + pos) != nullptr);
  d.compiles();
  // Clear and Reset: the IR without again.
  (void)d.edit(ops::clearLaneSpread(d.doc(), c.tap));
  (void)d.edit(ops::resetAllLanes(d.doc(), c.tap));
  CHECK(paramOf(d.lowered().params, dev + "value__sp_lo" + pos) == nullptr);
  CHECK(packsOf(d.lowered(), 8) == packs0);
  CHECK(atomsOf(d.lowered(), "lerp") == lerps0);
}

TEST_CASE("FD.12 responses: an EQ band's response per lane follows its spread - an end moves its lanes, All every lane, re-read without preparing again") {
  Chain c;
  Doc& d = c.d;
  const DeviceId band = d.module("eq_band", 2);
  const DeviceId freq = d.member(band, "Frequency");
  const DeviceId gain = d.member(band, "Gain");
  (void)d.edit(ops::setDeviceParamValue(d.doc(), library(), gain, std::string(kValueParam), 12.0));
  d.setAll(freq, 0.5);
  spread(d, freq, -0.3, 0.3);
  const LoweredProject low = d.lowered();
  GroupResponse r;
  REQUIRE(r.prepare(d.doc(), low, library(), band).ok());
  REQUIRE(r.inChannels() == 8);
  const std::vector<double> hz = {100.0, 300.0, 1000.0, 3000.0, 10000.0};
  auto mag = [&](uint16_t ch) {
    std::vector<std::complex<double>> h(hz.size() * 64);
    REQUIRE(r.evaluate(hz, 48000.0, h) != pq::graph::ResponseKind::Unavailable);
    std::vector<double> m;
    for (size_t k = 0; k < hz.size(); ++k) m.push_back(std::abs(h[(k * 8 + ch) * 8 + ch]));
    return m;
  };
  const std::vector<double> a0 = mag(0), a7 = mag(7);
  CHECK(a0 != a7);  // the ends of the range
  // The low end moved: lane 1 moves, lane 8 (the high end) stays; no prepare.
  const uint64_t stamp = r.stamp();
  spread(d, freq, -0.1, 0.3);
  r.update(d.doc());
  CHECK(r.stamp() != stamp);
  CHECK(mag(0) != a0);
  CHECK(mag(7) == a7);
  // All: every lane.
  d.setAll(freq, 0.45);
  r.update(d.doc());
  CHECK(mag(7) != a7);
  // SL.4: a reversed spread (lo > hi) is the lanes in reversed order through the lowering: lane 0 plays the old high
  // end, lane 7 the old low end (a param write: no prepare).
  d.setAll(freq, 0.5);
  spread(d, freq, 0.3, -0.3);
  r.update(d.doc());
  const std::vector<double> b0 = mag(0), b7 = mag(7);
  for (size_t k = 0; k < hz.size(); ++k) {
    CHECK(b0[k] == doctest::Approx(a7[k]).epsilon(1e-6));
    CHECK(b7[k] == doctest::Approx(a0[k]).epsilon(1e-6));
  }
}
