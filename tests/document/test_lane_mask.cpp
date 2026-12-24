// FD.5 (docs/plans/FD.md "FD.5"; pq/document/lanes.h "Lane mask"; lower.h "Lane mask"): the LANE MASK in the document.
//   on        LaneWidths::on: the modules on a lane cable (groups whose In and Out carry the lanes, atom blocks), with N
//   mask      ops::setLaneMask: one undo step, saved and loaded; every lane on removes the setting (the project is the one
//             that never had a mask); refusals
//   lowering  every lane on / only bits past N = the IR without a mask (patch hashes); a mask = a pack of N channel picks
//             after the module; a zero-lane mask leaves no delay line in the schedule (bypass)
//   schedule  the compiled unit has ONE delay-line state entry per processed lane, at that lane's own channel index (so
//             the state transfer keeps it over a mask change), and its op count grows by the same step per lane
//   loop      a feedback cable around a masked Delay Tap gets its z⁻¹ (the lanes that pass close a delay-free loop)
//   stereo    a Compressor, a Limiter and an EQ in L/R or M/S mode take a lane cable merged (BR25.A) and are not on it; an
//             EQ in Stereo mode and a Saturator are
//   blame     laneBlameOuter: a 4-lane Spread into the Time of a Delay Tap on 8 lanes is blamed on the Spread's cable,
//             not the Tap's inner one; laneCountRefusal's words
#include <doctest/doctest.h>

#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/commands.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/lanes.h"
#include "pq/document/lower.h"
#include "pq/document/model.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "pq/dsp/atoms.h"
#include "pq/engine/project_compile.h"
#include "pq/graph/atoms.h"
#include "pq/graph/schedule.h"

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
  Doc() { track = edit(ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0); }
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
  // The first atom block named `atom` inside `group` (any depth).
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
  void mask(DeviceId module, uint32_t off) { (void)edit(ops::setLaneMask(doc(), module, off)); }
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
};

// What the compiled project spends: its ops, and its delay-line state entries' channels (sorted).
struct Cost {
  size_t ops = 0;
  std::vector<uint16_t> delayChannels;
};
Cost costOf(const Doc& d) {
  const LoweredProject low = d.lowered();
  pq::engine::ProjectCompileOptions co;
  co.sampleRate = 48000.0;
  co.maxBlockFrames = 1024;
  pq::engine::ProjectCompiler compiler(co);
  auto build = compiler.build(low.graph);
  REQUIRE_MESSAGE(build.ok(), (build.ok() ? std::string() : build.error().message));
  Cost c;
  for (uint32_t u = 0; u < compiler.numUnits(); ++u) {
    const pq::graph::Schedule& s = *compiler.unit(u).schedule;
    c.ops += s.ops.size();
    for (const pq::graph::StateEntry& e : s.state.entries)
      if (e.tag.kernel == static_cast<uint16_t>(pq::dsp::Atom::DelayFade)) c.delayChannels.push_back(e.channel);
  }
  std::sort(c.delayChannels.begin(), c.delayChannels.end());
  return c;
}

// The lowering's own pack atoms of `inputs` inputs in the track patches.
uint32_t packsOf(const LoweredProject& low, uint32_t inputs) {
  uint32_t count = 0;
  for (const auto& lp : low.patches)
    for (pq::graph::NodeIndex n = 0; n < lp->patch.nodeCount(); ++n)
      if (lp->patch.node(n).kind == pq::graph::NodeKind::Atom && pq::graph::atomSignature(lp->patch.node(n).atom).name == "pack" &&
          lp->patch.node(n).numInputs == inputs)
        ++count;
  return count;
}

// Lanes N → Delay Tap → Merge N on the track's path.
struct Chain {
  Doc d;
  DeviceId fan, tap, merge;
  explicit Chain(uint32_t lanes = 8) {
    fan = d.module("lanes", 0);
    tap = d.module("delay_tap", 1);
    merge = d.module("merge", 2);
    if (lanes != 8) {
      (void)d.edit(ops::setLaneCount(d.doc(), d.store.ids(), fan, lanes));
      (void)d.edit(ops::setLaneCount(d.doc(), d.store.ids(), merge, lanes));
    }
  }
};

}  // namespace

TEST_CASE("FD.5 laneWidths::on: the groups and atom blocks on a lane cable, with its N; none without lanes") {
  Chain c;
  const LaneWidths lw = laneWidths(c.d.doc());
  CHECK(lw.onOf(c.tap) == 8);
  CHECK(lw.onOf(c.d.atomIn(c.tap, "delay_fade")) == 8);  // the Tap's delay line, when the Tap is opened
  CHECK(lw.onOf(c.fan) == 0);                            // stereo in, lanes out: nothing to pass
  CHECK(lw.onOf(c.merge) == 0);                          // lanes in, stereo out
  CHECK(lw.onOf(c.d.member(c.tap, "Time")) == 0);        // a control: no cable through it
  CHECK(std::is_sorted(lw.on.begin(), lw.on.end()));
  // 4 lanes.
  Chain four(4);
  CHECK(laneWidths(four.d.doc()).onOf(four.tap) == 4);
  // A stereo project: nothing (and no work: no pack block).
  Doc plain;
  const DeviceId tap = plain.module("delay_tap", 0);
  CHECK(laneWidths(plain.doc()).on.empty());
  CHECK(laneWidths(plain.doc()).onOf(tap) == 0);
  // A switched-off module passes every lane already: not on.
  REQUIRE(c.d.store.dispatch(SetDeviceActive{c.tap, false}).ok());
  CHECK(laneWidths(c.d.doc()).onOf(c.tap) == 0);
}

TEST_CASE("FD.5 setLaneMask: one undo step, saved and loaded; every lane on is no setting; off bits past N wait; refusals") {
  Chain c;
  Doc& d = c.d;
  CHECK(laneMaskOff(d.dev(c.tap)) == 0);
  const Snapshot never = d.store.current();
  const size_t cursor = d.store.history().cursor();
  d.mask(c.tap, 0b11110000u);
  CHECK(d.store.history().cursor() == cursor + 1);
  CHECK(laneMaskOff(d.dev(c.tap)) == 0b11110000u);
  {
    pq::Result<std::string> text = serializeProject(d.doc());
    REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
    pq::Result<LoadedProject> back = parseProject(*text);
    REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
    CHECK(*back->project == d.doc());
    CHECK(laneMaskOff(*findDevice(*back->project, c.tap).device) == 0b11110000u);
  }
  // The same mask again: nothing.
  const pq::Result<ops::Edit> same = ops::setLaneMask(d.doc(), c.tap, 0b11110000u);
  REQUIRE(same.ok());
  const Snapshot before = d.store.current();
  REQUIRE(d.store.dispatch(same->command).ok());
  CHECK(*d.store.current() == *before);
  // Every lane on: the setting is gone, the project is the one that never had a mask.
  d.mask(c.tap, 0);
  CHECK(d.dev(c.tap).setting(kLaneMaskSetting) == nullptr);
  CHECK(*d.store.current() == *never);
  REQUIRE(d.store.undo());
  CHECK(laneMaskOff(d.dev(c.tap)) == 0b11110000u);
  REQUIRE(d.store.undo());
  CHECK(*d.store.current() == *never);
  // An atom block takes one too; a value block and a missing device do not.
  d.mask(d.atomIn(c.tap, "delay_fade"), 1u);
  CHECK(laneMaskOff(d.dev(d.atomIn(c.tap, "delay_fade"))) == 1u);
  CHECK_FALSE(ops::setLaneMask(d.doc(), d.member(c.tap, "Time"), 1u).ok());
  CHECK_FALSE(ops::setLaneMask(d.doc(), DeviceId{9999}, 1u).ok());
  // The bits that count on a cable of N lanes.
  CHECK(laneMaskOn(0b1111'0000'1010u, 8) == 0b0000'1010u);
  CHECK(laneMaskOn(0b1111'0000'1010u, 16) == 0b1111'0000'1010u);
  CHECK(laneMaskOn(0xFFFFFFFFu, 4) == 0xFu);
  CHECK(laneMaskOn(0xFFFFFFFFu, 32) == 0xFFFFFFFFu);
}

TEST_CASE("FD.5 lowering: every lane on is the IR without a mask; a mask is one pack of N picks; zero lanes is a bypass") {
  Chain c;
  Doc& d = c.d;
  const std::vector<uint64_t> plain = d.hashes();
  const uint32_t packs0 = packsOf(d.lowered(), 8);
  // Bits past the cable's N only: every lane of this cable is on.
  d.mask(c.tap, 0xFF00u);
  CHECK(d.hashes() == plain);
  // A mask: one 8-input pack more (the picks), and another IR.
  d.mask(c.tap, 0b11110000u);
  CHECK(d.hashes() != plain);
  CHECK(packsOf(d.lowered(), 8) == packs0 + 1);
  // Reset: the same IR again (the nodes of a mask come from the literal pool: nothing left behind).
  d.mask(c.tap, 0);
  CHECK(d.hashes() == plain);
  // A switched-off masked module is the switched-off module.
  REQUIRE(d.store.dispatch(SetDeviceActive{c.tap, false}).ok());
  const std::vector<uint64_t> off = d.hashes();
  d.mask(c.tap, 0b11110000u);
  CHECK(d.hashes() == off);
}

TEST_CASE("FD.5 schedule: a masked-out lane has no op and no state; the lanes that stay keep their channel index") {
  Chain c;
  Doc& d = c.d;
  const Cost all = costOf(d);
  CHECK(all.delayChannels == std::vector<uint16_t>{0, 1, 2, 3, 4, 5, 6, 7});
  // Lanes 0, 2, 5 and 7 processed.
  d.mask(c.tap, 0b01011010u);
  const Cost four = costOf(d);
  CHECK(four.delayChannels == std::vector<uint16_t>{0, 2, 5, 7});
  // Lanes 2 and 5 only.
  d.mask(c.tap, 0b11011011u);
  const Cost two = costOf(d);
  CHECK(two.delayChannels == std::vector<uint16_t>{2, 5});
  // Lane 5 only.
  d.mask(c.tap, 0b11011111u);
  const Cost one = costOf(d);
  CHECK(one.delayChannels == std::vector<uint16_t>{5});
  // The same number of ops per processed lane: nothing is computed for the others.
  MESSAGE("ops: 8 lanes " << all.ops << ", 4 lanes " << four.ops << ", 2 lanes " << two.ops << ", 1 lane " << one.ops);
  REQUIRE(two.ops > one.ops);
  const size_t perLane = two.ops - one.ops;
  CHECK(four.ops - two.ops == 2 * perLane);
  CHECK(all.ops - four.ops == 4 * perLane);
  // No lane: the module is not computed at all (its dots stay: the cable still has its lanes).
  d.mask(c.tap, 0xFFu);
  const Cost none = costOf(d);
  CHECK(none.delayChannels.empty());
  CHECK(none.ops < one.ops);
  CHECK(laneWidths(d.doc()).onOf(c.tap) == 8);
  // The mask of the Tap's own delay line (the Tap opened) does the same.
  d.mask(c.tap, 0);
  d.mask(d.atomIn(c.tap, "delay_fade"), 0b11110000u);
  CHECK(costOf(d).delayChannels == std::vector<uint16_t>{0, 1, 2, 3});
}

TEST_CASE("FD.5 loop: a feedback cable around a masked Delay Tap gets its z^-1 (the passing lanes would loop delay-free)") {
  // Lanes 8 → (+) → Delay Tap → Merge 8, the Tap's output × 0.5 back into the sum.
  Doc d;
  const DeviceId fan = d.module("lanes", 0);
  const DeviceId merge = d.module("merge", 1);
  for (const Wire& w : std::vector<Wire>(wiresOf(d.doc()).begin(), wiresOf(d.doc()).end()))
    if (!w.toMixer() && w.from == fan && w.to == merge) REQUIRE(d.store.dispatch(RemoveWire{w.id}).ok());
  const DeviceId sum = d.edit(ops::addDevice(d.doc(), d.store.ids(), d.track, std::string(kAtomDevicePrefix) + "add", DeviceKind::AudioEffect,
                                             ops::kOffPath)).devices.at(0);
  const DeviceId tap = d.module("delay_tap", ops::kOffPath);
  const DeviceId vca = d.module("vca", ops::kOffPath);
  d.wire(fan, kMainPort, sum, "a");
  d.wire(sum, "out", tap, kMainPort);
  d.wire(tap, kMainPort, merge, kMainPort);
  d.wire(tap, kMainPort, vca, kMainPort);
  const WireId back = d.wire(vca, kMainPort, sum, "b");
  auto status = [&] {
    for (const WireState& s : wireStates(d.doc(), library()))
      if (s.id == back) return s.status;
    FAIL("no state for the feedback cable");
    return WireStatus::Invalid;
  };
  CHECK(status() == WireStatus::Lowered);  // the Tap's delay line breaks the loop
  d.mask(tap, 0b11110000u);
  CHECK(status() == WireStatus::Delayed);
  (void)costOf(d);  // and it compiles
  d.mask(tap, 0);
  CHECK(status() == WireStatus::Lowered);
}

TEST_CASE("FD.5 a Compressor, a Limiter and an EQ in L/R or M/S mode take a stereo signal (the lanes merged); Stereo EQ and Saturator pass lanes") {
  for (const char* key : {"compressor", "limiter"}) {
    CAPTURE(key);
    Doc d;
    (void)d.module("lanes", 0);
    const DeviceId m = d.module(key, 1);
    (void)d.module("merge", 2);
    const LaneWidths lw = laneWidths(d.doc());
    CHECK(lw.boundOf(m) == 0);  // (BR25.A: merged before it, not refused)
    CHECK(lw.merged.size() == 1);
    CHECK(lw.onOf(m) == 0);
    // On a stereo cable nothing is merged (the IR of every stereo project stays).
    Doc s;
    const DeviceId sm = s.module(key, 0);
    CHECK(laneWidths(s.doc()).boundOf(sm) == 0);
    CHECK(laneWidths(s.doc()).merged.empty());
  }
  {
    Doc d;
    (void)d.module("lanes", 0);
    const DeviceId eq = d.module("eq", 1);
    (void)d.module("merge", 2);
    CHECK(laneWidths(d.doc()).boundOf(eq) == 0);  // Stereo mode: its bands run per lane
    CHECK(laneWidths(d.doc()).onOf(eq) == 8);
    CHECK(laneWidths(d.doc()).merged.empty());
    for (const EqMode mode : {EqMode::LeftRight, EqMode::MidSide}) {
      (void)d.edit(ops::setEqMode(d.doc(), d.store.ids(), eq, mode));
      CHECK(laneWidths(d.doc()).boundOf(eq) == 0);
      CHECK(laneWidths(d.doc()).merged.size() == 1);
      CHECK(laneWidths(d.doc()).onOf(eq) == 0);
    }
    (void)d.edit(ops::setEqMode(d.doc(), d.store.ids(), eq, EqMode::Stereo));
    CHECK(laneWidths(d.doc()).merged.empty());
    CHECK(laneWidths(d.doc()).onOf(eq) == 8);
  }
  {
    Doc d;
    (void)d.module("lanes", 0);
    const DeviceId sat = d.module("saturator", 1);
    (void)d.module("merge", 2);
    CHECK(laneWidths(d.doc()).boundOf(sat) == 0);
    CHECK(laneWidths(d.doc()).onOf(sat) == 8);
  }
}

TEST_CASE("FD.5 blame: two lane counts meeting inside a module are blamed on the cable that brought one in") {
  Chain c;
  Doc& d = c.d;
  IdSource local;
  SpreadOptions so;
  so.lanes = 4;
  const DeviceId spread = d.edit(ops::pasteBlocks(d.doc(), d.store.ids(), d.track, spreadBlocks(local, so))).devices.at(0);
  const DeviceId time = d.member(c.tap, "Time");
  const WireId outer = d.wire(spread, kMainPort, time, kValueParam);
  const LaneWidths lw = laneWidths(d.doc());
  CHECK(lw.of(outer) == 4);
  // The Tap's inner cables that carry the 4 lanes on: out of its Time control.
  std::vector<WireId> inner;
  for (const Wire& w : wiresOf(d.doc()))
    if (w.from == time && lw.of(w.id) == 4) inner.push_back(w.id);
  REQUIRE_FALSE(inner.empty());
  for (const WireId w : inner) {
    CAPTURE(w.value);
    CHECK(laneBlameOuter(d.doc(), lw, w) == std::vector<WireId>{outer});
  }
  // The Spread's own cable is not inside a group both of whose ends hold it: it stays where it is. Nor is a stereo cable.
  CHECK(laneBlameOuter(d.doc(), lw, outer).empty());
  for (const Wire& w : wiresOf(d.doc()))
    if (lw.of(w.id) == 0) CHECK(laneBlameOuter(d.doc(), lw, w.id).empty());
  // Through the module's main input: an 8-lane cable inside the Tap is what its In brought.
  WireId main;
  for (const Wire& w : wiresOf(d.doc()))
    if (w.from == c.fan && w.to == c.tap) main = w.id;
  REQUIRE(main.valid());
  bool any = false;
  for (const Wire& w : wiresOf(d.doc()))
    if (w.from == c.tap && w.port == kGroupInPort && lw.of(w.id) == 8) {
      any = true;
      CHECK(laneBlameOuter(d.doc(), lw, w.id) == std::vector<WireId>{main});
    }
  CHECK(any);
  // The words.
  const std::string meet = "patch 'pqUnit': width mismatch: ch(8) and ch(4) meet at mul#9";
  CHECK(laneCountRefusal(meet, 4) == "4 lanes into a module that runs 8 lanes: give both the same lane count (the N chip)");
  CHECK(laneCountRefusal(meet, 8) == "8 lanes into a module that runs 4 lanes: give both the same lane count (the N chip)");
  CHECK(laneCountRefusal(meet, 16).empty());
  CHECK(laneCountRefusal("width mismatch: ch(8) into stereo input 'x' of Group", 8).empty());
  CHECK(laneCountRefusal("something else", 8).empty());
}
