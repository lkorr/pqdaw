// SV.3a (apply.cpp finishRackGates; racks.h chainGates): a rack's Gates follow its chains whatever command changes them, in the
// same undo step. The circuit has no rack operations: it deletes blocks, cuts and draws cables, ungroups and pastes.
//   gone       the soloed chain deleted (healed or plainly), its cables cut, ungrouped: the others play again; undo, redo
//   elsewhere  a soloed chain wired into another rack, moved to another track, pasted beside chains: the solo counts where it is
//   copies     a chain copied out of a rack that silences it plays on its own; a rack or a track copied whole is what it was
//   nested     a rack in a chain minds its own chains only
//   at once    a rack made, switched and soloed in one command (as an import does it) is as the same edits one by one
//   by hand    a Gate set by hand stays through edits that change nothing for it
//   no cost    without a chain that is off, soloed or silent no edit looks for racks; with one, only edits of its track do
//   any order  random deletes, cuts, cables, solos, switches, moves, undos: every Gate is what its rack says after each
#include <doctest/doctest.h>

#include <algorithm>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "pq/document/commands.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_track_copy.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/model.h"
#include "pq/document/racks.h"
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

struct Racks {
  DocumentStore store;
  TrackId track;
  Racks() {
    store.setDeviceLibrary(&library());
    track = newTrack();
  }
  const Project& p() const { return *store.current(); }
  IdSource& ids() { return store.ids(); }
  ops::Edit edit(const pq::Result<ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    const pq::Status st = store.dispatch(e->command);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    return *e;
  }
  void dispatch(const Command& c) {
    const pq::Status st = store.dispatch(c);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  }
  TrackId newTrack() { return edit(ops::createTrack(p(), ids(), TrackKind::Audio, {}, "T")).tracks.at(0); }
  DeviceId rack(TrackId t) { return edit(ops::addRack(p(), ids(), t, false)).devices.at(0); }
  DeviceId rack() { return rack(track); }
  DeviceId chain(DeviceId beside) { return edit(ops::addChain(p(), ids(), beside)).devices.at(0); }
  void solo(DeviceId c, bool on = true) { edit(ops::setChainSolo(p(), c, on)); }

  // The Gate block in the chain mixer in group `c` (found by role: it is there whatever rack the chain is in).
  static DeviceId gateOf(const Project& p, DeviceId c) {
    const Track* t = findDevice(p, c).track;
    REQUIRE(t != nullptr);
    for (const DevicePtr& m : t->devices)
      if (m->group == c && rackRole(*m) == RackRole::Mixer)
        for (const DevicePtr& g : t->devices)
          if (g->group == m->id && rackRole(*g) == RackRole::Gate) return g->id;
    FAIL("no Gate");
    return {};
  }
  double gateValue(DeviceId gate) const {
    const Device* d = findDevice(p(), gate).device;
    REQUIRE(d != nullptr);
    const DeviceValue* v = d->param(kValueParam);
    return v != nullptr ? v->value : 1.0;
  }
  double gate(DeviceId c) const { return gateValue(gateOf(p(), c)); }
  bool sounds(DeviceId c) const { return gate(c) == 1.0; }

  std::vector<WireId> cables(DeviceId c, bool in) const {  // into / out of the chain's main ports
    std::vector<WireId> out;
    for (const Wire& w : wiresOf(p()))
      if (in ? (!w.toMixer() && w.to == c && w.param == kMainPort) : (!w.fromNoteSource() && w.from == c && w.port == kMainPort)) out.push_back(w.id);
    return out;
  }
  // `c` fed and summed as `like` is (what drawing the cables does), one command.
  Batch wiredLike(DeviceId c, DeviceId like) {
    Batch b{"Wire", {}};
    for (const bool in : {true, false})
      for (const WireId id : cables(like, in)) {
        Wire w = *findWire(p(), id);
        w.id = ids().wire();
        (in ? w.to : w.from) = c;
        b.commands.push_back(AddWire{w});
      }
    REQUIRE(b.commands.size() >= 2);  // (more behind or before another rack: one per chain of it)
    return b;
  }
  void cut(DeviceId c) {
    std::vector<WireId> ws = cables(c, true);
    for (const WireId w : cables(c, false)) ws.push_back(w);
    edit(ops::deleteWires(p(), ws));
  }
  size_t steps() const { return store.history().cursor(); }
  // Every Gate is what its rack says.
  void settled() const {
    forEachTrack(p(), [&](const Track& t, const Track*) {
      for (const ChainGate& g : chainGates(p(), t)) {
        CAPTURE(g.chain.value);
        if (g.block.valid()) CHECK(g.value == g.plays);
      }
      for (const RackInfo& r : findRacks(p(), t)) {  // and that is what the rack's own list says
        const bool any = std::any_of(r.chains.begin(), r.chains.end(), [](const RackChain& c) { return c.solo; });
        for (const RackChain& c : r.chains)
          if (c.gateBlock.valid()) CHECK(gateValue(c.gateBlock) == (c.active && (!any || c.solo) && c.volumeDb > kMinVolumeDb ? 1.0 : 0.0));
      }
    });
  }
};

}  // namespace

TEST_CASE("rack gates: the soloed chain deleted, cut off or ungrouped: the others play again, in the same undo step") {
  const std::string kWays[] = {"Delete (healed)", "Ctrl+Delete", "its input cut", "its output cut", "ungrouped"};
  for (size_t way = 0; way < std::size(kWays); ++way) {
    CAPTURE(kWays[way]);
    Racks r;
    const DeviceId first = r.rack(), second = r.chain(first), off = r.chain(first);
    // (Ungroup refuses the chain the track's path runs through, whose links are a rack's and no plain series: the other one)
    const DeviceId gone = way == 4 ? second : first, left = way == 4 ? first : second;
    r.edit(ops::setChainActive(r.p(), off, false));
    r.solo(gone);
    REQUIRE(r.sounds(gone));
    REQUIRE_FALSE(r.sounds(left));
    const Snapshot was = r.store.current();
    const size_t h = r.steps();
    if (way == 0) r.edit(ops::dissolveDevices(r.p(), r.ids(), &library(), std::vector<DeviceId>{gone}));
    if (way == 1) r.edit(ops::deleteDevices(r.p(), std::vector<DeviceId>{gone}));
    if (way == 2) r.edit(ops::deleteWires(r.p(), r.cables(gone, true)));
    if (way == 3) r.edit(ops::deleteWires(r.p(), r.cables(gone, false)));
    if (way == 4) r.edit(ops::ungroupInCircuit(r.store.current(), r.ids(), library(), gone));
    CHECK(r.steps() == h + 1);
    CHECK(r.sounds(left));
    CHECK_FALSE(r.sounds(off));  // switched off itself
    r.settled();
    const Snapshot after = r.store.current();
    REQUIRE(r.store.undo());
    CHECK(r.store.current() == was);
    CHECK_FALSE(r.sounds(left));
    REQUIRE(r.store.redo());
    CHECK(r.store.current() == after);
    CHECK(r.sounds(left));
  }
}

TEST_CASE("rack gates: a silenced chain and one that is off, ungrouped: what was in them plays (nothing is left to switch it)") {
  Racks r;
  const DeviceId a = r.rack(), b = r.chain(a), c = r.chain(a);
  r.edit(ops::setChainActive(r.p(), c, false));
  r.solo(a);
  const DeviceId ofB = Racks::gateOf(r.p(), b), ofC = Racks::gateOf(r.p(), c);
  REQUIRE(r.gateValue(ofB) == 0.0);
  REQUIRE(r.gateValue(ofC) == 0.0);
  r.edit(ops::ungroupInCircuit(r.store.current(), r.ids(), library(), b));
  CHECK(r.gateValue(ofB) == 1.0);
  CHECK(r.gateValue(ofC) == 0.0);
  r.edit(ops::ungroupInCircuit(r.store.current(), r.ids(), library(), c));
  CHECK(r.gateValue(ofC) == 1.0);
  CHECK(r.sounds(a));
  r.settled();
}

TEST_CASE("rack gates: cut off and wired in again, the soloed chain silences the others again; a silenced one cut off plays") {
  Racks r;
  const DeviceId a = r.rack(), b = r.chain(a);
  r.solo(a);
  r.cut(a);
  CHECK(r.sounds(b));
  CHECK(r.sounds(a));
  r.dispatch(r.wiredLike(a, b));
  CHECK_FALSE(r.sounds(b));
  CHECK(r.sounds(a));
  r.settled();
  r.cut(b);
  CHECK(r.sounds(b));  // nobody else's solo now
  r.edit(ops::setChainSolo(r.p(), a, false));
  r.dispatch(r.wiredLike(b, a));
  CHECK(r.sounds(a));
  CHECK(r.sounds(b));
  r.settled();
}

TEST_CASE("rack gates: chains deleted down to the last, and the last") {
  Racks r;
  const DeviceId a = r.rack(), b = r.chain(a), c = r.chain(a);
  r.edit(ops::setChainSolo(r.p(), a, true, false));
  r.edit(ops::setChainSolo(r.p(), b, true, false));
  CHECK_FALSE(r.sounds(c));
  r.edit(ops::dissolveDevices(r.p(), r.ids(), &library(), std::vector<DeviceId>{a}));
  CHECK(r.sounds(b));
  CHECK_FALSE(r.sounds(c));  // b is soloed still
  r.edit(ops::dissolveDevices(r.p(), r.ids(), &library(), std::vector<DeviceId>{b}));
  CHECK(r.sounds(c));
  r.settled();
  r.edit(ops::dissolveDevices(r.p(), r.ids(), &library(), std::vector<DeviceId>{c}));
  CHECK(findRacks(r.p(), *findTrackPtr(r.p(), r.track)).empty());
  for (const bool ok : {r.store.undo(), r.store.undo(), r.store.undo()}) CHECK(ok);
  CHECK(r.sounds(a));
  CHECK_FALSE(r.sounds(c));
  r.settled();
}

TEST_CASE("rack gates: a soloed chain wired into another rack, of this track or another, solos there and no longer here") {
  for (const bool other : {false, true}) {
    CAPTURE(other);
    Racks r;
    const DeviceId a = r.rack(), b = r.chain(a);
    const TrackId to = other ? r.newTrack() : r.track;
    const DeviceId x = r.rack(to), y = r.chain(x);
    r.solo(a);
    r.cut(a);
    if (other) r.edit(ops::moveDevice(r.p(), a, to, kAppend));
    CHECK(r.sounds(b));
    CHECK(r.sounds(x));
    r.dispatch(r.wiredLike(a, x));
    REQUIRE(rackOf(r.p(), x)->chains.size() == 3);
    CHECK(r.sounds(a));
    CHECK_FALSE(r.sounds(x));
    CHECK_FALSE(r.sounds(y));
    CHECK(r.sounds(b));
    r.settled();
    REQUIRE(r.store.undo());
    CHECK(r.sounds(x));
  }
}

TEST_CASE("rack gates: copies: a chain copied out of a rack that silences it plays; a soloed one silences where it is wired in") {
  Racks r;
  const DeviceId a = r.rack(), b = r.chain(a);
  r.solo(a);
  auto pasted = [&](DeviceId c) {
    const pq::Result<BlockSet> set = ops::copyBlocks(r.p(), std::vector<DeviceId>{c});
    REQUIRE(set.ok());
    return r.edit(ops::pasteBlocks(r.p(), r.ids(), r.track, *set)).devices.at(0);
  };
  const DeviceId b2 = pasted(b);
  CHECK(r.sounds(b2));
  CHECK_FALSE(r.sounds(b));
  r.dispatch(r.wiredLike(b2, b));  // beside the soloed one: silent as b is
  CHECK_FALSE(r.sounds(b2));
  const DeviceId a2 = pasted(a);
  CHECK_FALSE(r.sounds(b));
  const DeviceId x = r.rack(), y = r.chain(x);
  r.dispatch(r.wiredLike(a2, x));
  CHECK(r.sounds(a2));
  CHECK_FALSE(r.sounds(x));
  CHECK_FALSE(r.sounds(y));
  r.settled();
  // Duplicate Chain, of the soloed one and of the other.
  const DeviceId a3 = r.edit(ops::duplicateChain(r.p(), r.ids(), a)).devices.at(0), b3 = r.edit(ops::duplicateChain(r.p(), r.ids(), b)).devices.at(0);
  CHECK(r.sounds(a3));
  CHECK_FALSE(r.sounds(b3));
  r.settled();
}

TEST_CASE("rack gates: a Gate set by hand stays through edits that change nothing for it, and in a copy of its rack or track") {
  Racks r;
  const DeviceId a = r.rack(), b = r.chain(a), c = r.chain(a);
  const DeviceId gate = Racks::gateOf(r.p(), b);
  r.dispatch(SetDeviceParam{gate, std::string(kValueParam), 0.0});
  const DeviceId u = r.edit(ops::addDevice(r.p(), r.ids(), r.track, "module:utility", DeviceKind::AudioEffect)).devices.at(0);
  r.edit(ops::moveIntoChain(r.p(), r.ids(), u, kAppend, b));
  r.edit(ops::deleteDevices(r.p(), std::vector<DeviceId>{c}));
  CHECK(r.gateValue(gate) == 0.0);
  CHECK(r.sounds(a));
  auto silent = [&](TrackId t) {
    size_t n = 0;
    for (const ChainGate& g : chainGates(r.p(), *findTrackPtr(r.p(), t))) n += g.block.valid() && g.value == 0.0;
    return n;
  };
  REQUIRE(silent(r.track) == 1);
  const TrackId copy = r.edit(ops::duplicateTracks(r.p(), r.ids(), std::vector<TrackId>{r.track})).tracks.at(0);
  CHECK(silent(copy) == 1);
  r.edit(ops::duplicateDevices(r.p(), r.ids(), std::vector<DeviceId>{a, b}));  // the rack, whole
  CHECK(silent(r.track) == 2);
  // The next edit that does change something for it takes over: soloed, then not.
  r.solo(a);
  r.solo(a, false);
  CHECK(r.sounds(b));
}

TEST_CASE("rack gates: a rack made, switched and soloed in one command is as the same edits one by one") {
  Racks r;
  const Snapshot from = r.store.current();
  Snapshot at = from;
  Batch all{"Import", {}};
  auto step = [&](const ops::EditResult& e) {  // on a scratch copy, its commands kept
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    ChangeSet cs;
    const auto next = apply(at, e->command, cs);
    REQUIRE(next.ok());
    at = *next;
    for (const Command& c : e->batch().commands) all.commands.push_back(c);
    return e->devices.empty() ? DeviceId{} : e->devices.front();
  };
  const TrackId t2 = r.ids().track();
  auto nt = std::make_shared<Track>(*findTrackPtr(*from, r.track));
  nt->id = t2;
  all.commands.push_back(AddTrack{nt, {}, kAppend});
  {
    ChangeSet cs;
    const auto next = apply(at, Command{all.commands.front()}, cs);
    REQUIRE_MESSAGE(next.ok(), (next.ok() ? std::string() : next.error().message));
    at = *next;
  }
  std::vector<DeviceId> chains;
  for (const TrackId t : {r.track, t2}) {
    const DeviceId a = step(ops::addRack(*at, r.ids(), t, false));
    step(ops::setChainSolo(*at, a, true, false));
    const DeviceId b = step(ops::addChain(*at, r.ids(), a)), c = step(ops::addChain(*at, r.ids(), a)), off = step(ops::addChain(*at, r.ids(), a));
    step(ops::setChainSolo(*at, c, true, false));
    step(ops::setChainActive(*at, off, false));
    for (const DeviceId x : {a, b, c, off}) chains.push_back(x);
  }
  r.dispatch(all);
  for (const size_t k : {size_t{0}, size_t{4}}) {
    CAPTURE(k);
    CHECK(r.sounds(chains[k]));
    CHECK_FALSE(r.sounds(chains[k + 1]));
    CHECK(r.sounds(chains[k + 2]));
    CHECK_FALSE(r.sounds(chains[k + 3]));
  }
  r.settled();
  REQUIRE(r.store.undo());
  CHECK(r.store.current() == from);
}

TEST_CASE("rack gates: a rack in a chain minds its own chains") {
  Racks r;
  const DeviceId a = r.rack(), b = r.chain(a), in = r.rack();
  r.edit(ops::moveIntoChain(r.p(), r.ids(), in, kAppend, b));
  const DeviceId in2 = r.chain(in);
  REQUIRE(rackOf(r.p(), in)->parent == b);
  r.solo(in);
  r.solo(a);
  CHECK_FALSE(r.sounds(b));
  CHECK_FALSE(r.sounds(in2));
  r.edit(ops::dissolveDevices(r.p(), r.ids(), &library(), std::vector<DeviceId>{in}));  // the inner soloed one
  CHECK(r.sounds(in2));
  CHECK_FALSE(r.sounds(b));
  REQUIRE(r.store.undo());
  r.edit(ops::dissolveDevices(r.p(), r.ids(), &library(), std::vector<DeviceId>{a}));  // the outer one
  CHECK(r.sounds(b));
  CHECK(r.sounds(in));
  CHECK_FALSE(r.sounds(in2));
  r.settled();
  // The inner chain that is soloed, ungrouped: its blocks, the Mixer among them, are the outer chain's now.
  const DeviceId left = Racks::gateOf(r.p(), in);
  Batch e{"Ungroup", {}};
  for (const DevicePtr& d : findDevice(r.p(), in).track->devices)
    if (d->group == in) e.commands.push_back(SetDeviceGroup{d->id, b});
  e.commands.push_back(RemoveDevice{in});
  r.dispatch(e);
  CHECK(r.gateValue(left) == 1.0);
  CHECK(r.sounds(in2));
  CHECK(r.sounds(b));
}

TEST_CASE("rack gates: racks are looked for only while a chain is off, soloed or silent, and only by edits of its track") {
  Racks r;
  const TrackId plain = r.newTrack();
  const DeviceId a = r.rack(), b = r.chain(a);
  auto walks = [&](TrackId t) {
    auto one = [&](const Command& c) {
      const uint64_t from = rackWalks();
      r.dispatch(c);
      return rackWalks() - from;
    };
    const DeviceId x = r.ids().device(), y = r.ids().device();
    Wire w;
    w.id = r.ids().wire();
    w.from = x;
    w.to = y;
    uint64_t n = 0;
    for (const Command& c : std::vector<Command>{AddDevice{t, makeGroup(x), kAppend}, AddDevice{t, makeGroup(y), kAppend}, AddWire{w},
                                                 RemoveWire{w.id}, RemoveDevice{x}, RemoveDevice{y}})
      n += one(c);
    return n;
  };
  CHECK(walks(r.track) == 0);
  CHECK(walks(plain) == 0);
  r.solo(a);
  CHECK(walks(plain) == 0);
  CHECK(walks(r.track) == 6);  // once an edit: nothing changed for its Gates, so the document before is not looked at
  r.solo(a, false);
  CHECK(walks(r.track) == 0);
  CHECK(r.sounds(b));
}

TEST_CASE("rack gates: after any edits in any order every Gate is what its rack says") {
  for (const uint32_t seed : {1u, 2u, 3u, 4u}) {
    CAPTURE(seed);
    std::mt19937 rng(seed);
    auto pick = [&](size_t n) { return static_cast<size_t>(rng() % std::max<size_t>(n, 1)); };
    Racks r;
    const DeviceId first = r.rack(), second = r.rack();
    r.chain(first), r.chain(first), r.chain(second);
    size_t changed = 0, wired = 0;
    for (int step = 0; step < 250; ++step) {
      CAPTURE(step);
      std::vector<DeviceId> all, racked, loose;
      forEachTrack(r.p(), [&](const Track& t, const Track*) {
        for (const ChainGate& g : chainGates(r.p(), t)) {
          if (!g.chain.valid()) continue;
          all.push_back(g.chain);
          (g.rack.valid() ? racked : loose).push_back(g.chain);
        }
      });
      if (racked.size() < 4) {
        r.chain(r.rack(r.newTrack()));
        continue;
      }
      const DeviceId c = all[pick(all.size())], in = racked[pick(racked.size())];
      const Snapshot was = r.store.current();
      switch (const size_t what = pick(10)) {
        case 0: r.edit(ops::dissolveDevices(r.p(), r.ids(), &library(), std::vector<DeviceId>{c})); break;
        case 1: r.edit(ops::deleteDevices(r.p(), std::vector<DeviceId>{c})); break;
        case 2:
          if (const std::vector<WireId> ws = r.cables(in, pick(2) == 0); !ws.empty()) r.edit(ops::deleteWires(r.p(), ws));
          break;
        case 3: {
          std::erase_if(loose, [&](DeviceId x) {
            return !r.cables(x, true).empty() || !r.cables(x, false).empty() || findDevice(r.p(), x).track != findDevice(r.p(), in).track;
          });
          if (!loose.empty()) r.dispatch(r.wiredLike(loose[pick(loose.size())], in)), ++wired;
          break;
        }
        case 4: r.edit(ops::setChainActive(r.p(), in, pick(2) == 0)); break;
        case 5: r.edit(ops::addChain(r.p(), r.ids(), in)); break;
        case 6: {
          const auto set = ops::copyBlocks(r.p(), std::vector<DeviceId>{c});
          REQUIRE(set.ok());
          r.edit(ops::pasteBlocks(r.p(), r.ids(), findDevice(r.p(), c).track->id, *set));
          break;
        }
        case 7:
          if (r.steps() > 6 && r.store.undo() && pick(2) == 0) REQUIRE(r.store.redo());
          break;
        default: r.edit(ops::setChainSolo(r.p(), in, pick(3) != 0, what == 8)); break;
      }
      changed += r.store.current() != was;
      r.settled();
    }
    CHECK(changed > 100);
    CHECK(wired > 2);
  }
}
