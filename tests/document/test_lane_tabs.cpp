// FD.10 (docs/plans/FD.md "FD.10"; pq/document/lanes.h "Lane tabs"; lower.h "Lane tabs"): PER-LANE OVERRIDES of a
// module's controls in the document.
//   model     laneParamName / parseLaneParam; laneTabsWidth (the block's module on the cable); laneTabBlocks
//   ops       setLaneParam (made / removed: Structural, changed: Param), resetLane, copyLaneToAll, resetAllLanes — one undo
//             step each; refusals (no value block, lane 16, a literal: the EQ band's Type); saved and loaded
//   N change  ops::setLaneCount keeps the overrides of the lanes that stay (8 → 4: lanes 0–3), drops the others; undo
//             brings them back
//   lowering  no override = the IR without (patch hashes), a module off a lane cable too; an override = one 8-input pack
//             of the block's param and its lane params; each override its own runtime param (lowerParams == lower());
//             a Spread's lane cable into the control (a driven site): the knob positions are packed, the override a
//             position param; the compiled unit builds
//   responses an EQ band's analytic response per lane: an override moves only its channel, re-read by update()
#include <doctest/doctest.h>

#include <algorithm>
#include <complex>
#include <memory>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/commands.h"
#include "pq/document/devices.h"
#include "pq/document/edit_ops.h"
#include "pq/document/group_response.h"
#include "pq/document/lanes.h"
#include "pq/document/lower.h"
#include "pq/document/model.h"
#include "pq/document/modules.h"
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
  WireId wire(DeviceId from, std::string_view port, DeviceId to, std::string_view param, WireLaw law = WireLaw::Add) {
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
  CHECK(moduleLaneOverrides(c.d.doc(), c.tap) == 0);
  // A stereo project: no tabs.
  Doc plain;
  const DeviceId tap = plain.module("delay_tap", 0);
  const DeviceLoc pl = findDevice(plain.doc(), plain.member(tap, "Time"));
  CHECK(laneTabsWidth(laneWidths(plain.doc()), pl.list(), *pl.device) == 0);
}

TEST_CASE("FD.10 setLaneParam / resetLane / copyLaneToAll / resetAllLanes: one undo step each, the classes, refusals, saved and loaded") {
  Chain c;
  Doc& d = c.d;
  const Snapshot never = d.store.current();
  const double all = d.dev(c.time).param(kValueParam)->value;
  size_t cursor = d.store.history().cursor();
  // Made: Structural (the lowering packs the lanes).
  CHECK(d.classOf(SetDeviceParam{c.time, "value__l3", 0.2}).has(kChangeStructural));
  d.lane(c.time, 3, 0.2);
  CHECK(d.store.history().cursor() == cursor + 1);
  REQUIRE(d.dev(c.time).param("value__l3") != nullptr);
  CHECK(d.dev(c.time).param("value__l3")->value == 0.2);
  CHECK(d.dev(c.time).param(kValueParam)->value == all);  // All stays
  CHECK(laneOverrideMask(d.dev(c.time)) == 0b1000u);
  CHECK(moduleLaneOverrides(d.doc(), c.tap) == 0b1000u);
  // Changed: a param write, no compile — as a knob turn on All.
  {
    const ChangeSet cs = d.classOf(SetDeviceParam{c.time, "value__l3", 0.25});
    CHECK_FALSE(cs.has(kChangeStructural));
    CHECK(cs.has(kChangeParam));
    REQUIRE(cs.params.size() == 1);
    CHECK(cs.params[0] == ParamRef::device(c.time, "value__l3"));
  }
  d.lane(c.time, 3, 0.25);
  CHECK(d.store.history().cursor() == cursor + 2);
  // The same value again: nothing.
  CHECK(ops::setLaneParam(d.doc(), c.time, 3, 0.25)->empty());
  // Editing All moves All only.
  (void)d.edit(ops::setDeviceParam(d.doc(), c.time, std::string(kValueParam), 0.7));
  CHECK(d.dev(c.time).param("value__l3")->value == 0.25);
  // Removed: Structural, the lane follows All again.
  CHECK(d.classOf(SetDeviceParam{c.time, "value__l3", std::nullopt}).has(kChangeStructural));
  d.lane(c.time, 3, std::nullopt);
  CHECK(d.dev(c.time).param("value__l3") == nullptr);
  CHECK(laneOverrideMask(d.dev(c.time)) == 0);
  // Refusals: an atom block, lane 16, a missing block; a menu that chooses a branch (the EQ band's Type: a literal).
  CHECK_FALSE(ops::setLaneParam(d.doc(), d.atomIn(c.tap, "delay_fade"), 1, 0.5).ok());
  CHECK_FALSE(ops::setLaneParam(d.doc(), c.time, kMaxLaneTabs, 0.5).ok());
  CHECK_FALSE(ops::setLaneParam(d.doc(), DeviceId{99999}, 1, 0.5).ok());
  {
    const DeviceId band = d.module("eq_band", 2);
    CHECK_FALSE(ops::setLaneParam(d.doc(), d.member(band, "Type"), 1, 0.5).ok());
    CHECK(ops::setLaneParam(d.doc(), d.member(band, "Frequency"), 1, 0.5).ok());
    REQUIRE(d.store.undo());
  }
  // The store refuses a lane name on anything but a value block's value.
  CHECK_FALSE(d.store.dispatch(SetDeviceParam{d.atomIn(c.tap, "delay_fade"), "value__l1", 0.5}).ok());

  // Two controls, three lanes.
  cursor = d.store.history().cursor();
  d.lane(c.time, 1, 0.1);
  d.lane(c.time, 5, 0.5);
  d.lane(c.sync, 5, 0.3);
  CHECK(moduleLaneOverrides(d.doc(), c.tap) == 0b100010u);
  // Saved and loaded.
  {
    pq::Result<std::string> text = serializeProject(d.doc());
    REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
    pq::Result<LoadedProject> back = parseProject(*text);
    REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
    CHECK(*back->project == d.doc());
    CHECK(findDevice(*back->project, c.time).device->param("value__l5")->value == 0.5);
  }
  // Reset Lane 5: both controls' lane 5, lane 1 stays. One step.
  size_t h = d.store.history().cursor();
  (void)d.edit(ops::resetLane(d.doc(), c.tap, 5));
  CHECK(d.store.history().cursor() == h + 1);
  CHECK(moduleLaneOverrides(d.doc(), c.tap) == 0b10u);
  CHECK(d.dev(c.sync).param("value__l5") == nullptr);
  REQUIRE(d.store.undo());
  CHECK(moduleLaneOverrides(d.doc(), c.tap) == 0b100010u);
  // Copy Lane 5 to All: Time's All is 0.5, Sync's 0.3, no override left. One step.
  (void)d.edit(ops::copyLaneToAll(d.doc(), c.tap, 5));
  CHECK(d.store.history().cursor() == h + 1);
  CHECK(moduleLaneOverrides(d.doc(), c.tap) == 0);
  CHECK(d.dev(c.time).param(kValueParam)->value == 0.5);
  CHECK(d.dev(c.sync).param(kValueParam)->value == 0.3);
  REQUIRE(d.store.undo());
  // Copy a lane without overrides to All: All stays, the overrides go (every lane is All).
  (void)d.edit(ops::copyLaneToAll(d.doc(), c.tap, 2));
  CHECK(moduleLaneOverrides(d.doc(), c.tap) == 0);
  CHECK(d.dev(c.time).param(kValueParam)->value == 0.7);
  REQUIRE(d.store.undo());
  // Reset All Lanes: one step, nothing left.
  (void)d.edit(ops::resetAllLanes(d.doc(), c.tap));
  CHECK(d.store.history().cursor() == h + 1);
  CHECK(moduleLaneOverrides(d.doc(), c.tap) == 0);
  REQUIRE(d.store.undo());
  CHECK(moduleLaneOverrides(d.doc(), c.tap) == 0b100010u);
  (void)never;
}

TEST_CASE("FD.10 N change: the overrides of the lanes that stay stay, the others go; one undo step") {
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
  CHECK(laneOverrideMask(d.dev(c.time)) == 0b1001u);
  CHECK(laneOverrideMask(d.dev(c.sync)) == 0);
  // Growing again: the new lanes follow All.
  (void)d.edit(ops::setLaneCount(d.doc(), d.store.ids(), c.fan, 8));
  CHECK(laneOverrideMask(d.dev(c.time)) == 0b1001u);
  REQUIRE(d.store.undo());
  REQUIRE(d.store.undo());
  CHECK(laneOverrideMask(d.dev(c.time)) == 0b101001u);
  CHECK(laneOverrideMask(d.dev(c.sync)) == 0b10000000u);
  // 16 lanes: everything stays.
  (void)d.edit(ops::setLaneCount(d.doc(), d.store.ids(), c.fan, 16));
  CHECK(laneOverrideMask(d.dev(c.time)) == 0b101001u);
}

TEST_CASE("FD.10 lowering: no override is the IR without; an override is one pack of 8 and its own runtime param") {
  Chain c;
  Doc& d = c.d;
  const std::vector<uint64_t> plain = d.hashes();
  const uint32_t packs0 = packsOf(d.lowered(), 8);
  d.lane(c.time, 3, 0.2);
  d.lane(c.time, 6, 0.6);
  CHECK(d.hashes() != plain);
  const LoweredProject low = d.lowered();
  CHECK(packsOf(low, 8) == packs0 + 1);  // one pack: All on lanes 0–2, 4, 5, 7
  const std::string dev = "dev" + std::to_string(c.time.value) + ":";
  const LoweredParam* l3 = paramOf(low.params, dev + "value__l3");
  const LoweredParam* l6 = paramOf(low.params, dev + "value__l6");
  const LoweredParam* a = paramOf(low.params, dev + "value");
  REQUIRE(l3 != nullptr);
  REQUIRE(l6 != nullptr);
  REQUIRE(a != nullptr);
  CHECK(paramOf(low.params, dev + "value__l1") == nullptr);  // no override: no param (the lane reads All's)
  const pq::dsp::Curve curve = *d.dev(c.time).curve(kValueParam);
  CHECK(l3->value == doctest::Approx(static_cast<float>(pq::dsp::evalCurve(curve, 0.2))));
  CHECK(l6->value == doctest::Approx(static_cast<float>(pq::dsp::evalCurve(curve, 0.6))));
  CHECK(l3->name == "d" + std::to_string(c.time.value) + "__value__l3");
  REQUIRE(l3->ref.has_value());
  CHECK(*l3->ref == ParamRef::device(c.time, "value__l3"));
  CHECK_FALSE(l3->position);
  // The paramOnly fast path lists the same.
  {
    const std::vector<LoweredParam> fast = lowerParams(d.doc(), false, library());
    const LoweredParam* f3 = paramOf(fast, dev + "value__l3");
    REQUIRE(f3 != nullptr);
    CHECK(f3->value == l3->value);
    CHECK(f3->name == l3->name);
  }
  d.compiles();
  // A change of an override: the same IR (a param write).
  const std::vector<uint64_t> with = d.hashes();
  d.lane(c.time, 3, 0.4);
  CHECK(d.hashes() == with);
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
  d.lane(time, 3, 0.2);
  CHECK(d.hashes() == plain);
  CHECK(paramOf(d.lowered().params, "dev" + std::to_string(time.value) + ":value__l3") == nullptr);
}

TEST_CASE("FD.10 lowering: a Spread's lane cable into the control adds on top — knob positions packed, the override a position") {
  Chain c;
  Doc& d = c.d;
  IdSource local;
  SpreadOptions so;
  so.lanes = 8;
  const DeviceId spread = d.edit(ops::pasteBlocks(d.doc(), d.store.ids(), d.track, spreadBlocks(local, so))).devices.at(0);
  (void)d.wire(spread, kMainPort, c.time, kValueParam, WireLaw::Units);
  const uint32_t packs0 = packsOf(d.lowered(), 8);
  d.lane(c.time, 2, 0.3);
  const LoweredProject low = d.lowered();
  CHECK(packsOf(low, 8) == packs0 + 1);
  const std::string dev = "dev" + std::to_string(c.time.value) + ":";
  const LoweredParam* l2 = paramOf(low.params, dev + "value__l2" + std::string(kPositionKeySuffix));
  REQUIRE(l2 != nullptr);
  CHECK(l2->position);
  CHECK(l2->value == doctest::Approx(0.3f));
  REQUIRE(paramOf(low.params, dev + "value" + std::string(kPositionKeySuffix)) != nullptr);
  for (const WireState& s : wireStates(d.doc(), library())) {
    CAPTURE(s.id.value);
    CHECK((s.status == WireStatus::Lowered || s.status == WireStatus::Delayed));
  }
  d.compiles();
}

TEST_CASE("FD.10 responses: an EQ band's analytic response is per lane — a lane's override moves only its channel, re-read without preparing again") {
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
  CHECK(mag(3) != a3);
}
