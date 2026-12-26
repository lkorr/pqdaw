// VS.27: a cable plan (doc::CablePlan) that outlives an edit gives what a fresh one of the project after it gives: the params, those
// of the mixers alone, the wires' states. Over random edits of every kind the generator has (fuzz_edits.h, `wide`: circuits, groups,
// copies, lanes, plugins, note devices, tunings ...), with the edits a kept plan is for (mixers) and the ones it must not outlive in
// between: a value block taken to 0 and off it (AQ's literal of an off-at-zero control: it decides which blocks lower), undo and redo.

#include <doctest/doctest.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/instrument_groups.h"
#include "pq/document/lanes.h"
#include "pq/document/lower.h"
#include "pq/document/main_path.h"
#include "pq/document/meta.h"
#include "pq/document/panel.h"
#include "pq/document/plugin_devices.h"
#include "pq/document/racks.h"
#include "pq/document/store.h"
#include "fuzz_edits.h"

using namespace pq::doc;
using namespace pq::test::fuzz;

namespace {

const DeviceLibrary& library() {
  static std::unique_ptr<DeviceLibrary> lib = [] {
    auto r = loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

// The first difference of two param lists ("": none).
std::string difference(const std::vector<LoweredParam>& a, const std::vector<LoweredParam>& b) {
  for (size_t i = 0; i < std::min(a.size(), b.size()); ++i)
    if (a[i].key != b[i].key || a[i].track != b[i].track || a[i].name != b[i].name || a[i].value != b[i].value || a[i].position != b[i].position ||
        a[i].ref != b[i].ref)
      return a[i].key + " = " + std::to_string(a[i].value) + ", fresh " + b[i].key + " = " + std::to_string(b[i].value);
  return a.size() == b.size() ? std::string() : std::to_string(a.size()) + " params, fresh " + std::to_string(b.size());
}
std::string difference(const std::vector<WireState>& a, const std::vector<WireState>& b) {
  for (size_t i = 0; i < std::min(a.size(), b.size()); ++i)
    if (a[i].id != b[i].id || a[i].status != b[i].status || a[i].reason != b[i].reason) return "wire " + std::to_string(a[i].id.value);
  return a.size() == b.size() ? std::string() : std::to_string(a.size()) + " states, fresh " + std::to_string(b.size());
}

// Two lowerings of one project.
void checkSame(const LoweredProject& a, const LoweredProject& b) {
  REQUIRE(a.trackIds == b.trackIds);
  REQUIRE(a.patches.size() == b.patches.size());
  for (size_t i = 0; i < a.patches.size(); ++i) {
    REQUIRE(a.patches[i]->patch == b.patches[i]->patch);
    REQUIRE(a.graph.tracks[i].role == b.graph.tracks[i].role);
    REQUIRE(a.graph.tracks[i].maxVoices == b.graph.tracks[i].maxVoices);
    REQUIRE((a.graph.tracks[i].align == nullptr) == (b.graph.tracks[i].align == nullptr));
  }
  REQUIRE(a.graph.wires.size() == b.graph.wires.size());
  for (size_t i = 0; i < a.graph.wires.size(); ++i) {
    REQUIRE(a.graph.wires[i].from == b.graph.wires[i].from);
    REQUIRE(a.graph.wires[i].to == b.graph.wires[i].to);
    REQUIRE(a.graph.wires[i].kind == b.graph.wires[i].kind);
  }
  REQUIRE(a.graph.taps == b.graph.taps);
  REQUIRE(difference(a.params, b.params) == "");
  REQUIRE(difference(a.wires, b.wires) == "");
  REQUIRE(a.missingDevices == b.missingDevices);
  REQUIRE(a.curves.size() == b.curves.size());
  REQUIRE((a.userLibrary == nullptr) == (b.userLibrary == nullptr));
  for (const auto& lp : a.patches)  // (every block it calls is there, and the same)
    for (pq::graph::NodeIndex n = 0; n < lp->patch.nodeCount(); ++n)
      if (lp->patch.node(n).kind == pq::graph::NodeKind::Subcircuit) {
        const std::string& name = lp->patch.subcircuit(n).patch;
        const pq::graph::Patch *x = a.graph.library->find(name), *y = b.graph.library->find(name);
        REQUIRE((x == nullptr) == (y == nullptr));
        if (x != nullptr) REQUIRE(*x == *y);
      }
}

// A track's racks and stages, spelled out.
std::string spelled(const std::vector<RackInfo>& racks) {
  std::string s;
  const auto n = [&](uint64_t v) { s += std::to_string(v) + ' '; };
  for (const RackInfo& r : racks) {
    s += "\nrack ", n(r.id.value), n(r.parent.value), n(r.instrument), n(r.voiceChains), n(r.selector.value), n(static_cast<uint64_t>(r.keyUnit));
    for (const RackChain& c : r.chains) {
      s += "\n  chain ", n(c.id.value), n(c.fed), n(c.active), n(c.solo), n(c.mixer.value), n(c.volumeBlock.value), n(c.keyZone.value), n(c.velocityZone.value), n(c.selectZone.value);
      for (const Device* d : c.devices) n(d->id.value);
    }
    for (const RackMacro& m : r.macros) s += "\n  macro ", n(m.block.value);
    for (const RackMapping& m : r.mappings) s += "\n  mapping ", n(m.wire.value), n(m.macro);
  }
  return s;
}
std::string spelled(const std::vector<ChainStage>& stages) {
  std::string s;
  for (const ChainStage& c : stages)
    s += std::to_string(c.device->id.value) + ' ' + std::to_string(static_cast<int>(c.in)) + ' ' + std::to_string(static_cast<int>(c.out)) + ' ' +
         std::to_string(c.input) + ' ' + std::to_string(c.offPath) + '\n';
  return s;
}
std::string spelled(const VoiceContexts& v) {
  std::string s;
  for (const VoiceContext& c : v.list)
    s += std::to_string(c.block->id.value) + ' ' + std::to_string(c.home->id.value) + ' ' + std::to_string(c.source.value) + ' ' + std::to_string(c.feed.value) + ' ' +
         std::to_string(c.onPath) + '\n';
  return s;
}

// SS.8b: who goes through a whole song puts its cables by track or by block once and hands them on, and what a plan has worked out on
// the way is read again: the same answers as from the calls that look through all the cables.
struct Tables {
  uint32_t racks = 0, plugins = 0, planned = 0;
  void check(const Project& p, const CablePlan& plan) {
    const GroupMixIndex blocks(p);
    const WiresByTrack byTrack = wiresByTrack(p, blocks);
    const WiresByEnd into(wiresOf(p), &Wire::to);
    const GroupIns ins(p);
    const MainLinks links(p);
    std::optional<VoiceContexts> voices;
    forEachTrack(p, [&](const Track& t, const Track*) {
      CAPTURE(t.id.value);
      const auto it = byTrack.find(t.id.value);
      const std::span<const Wire* const> own = it != byTrack.end() ? std::span<const Wire* const>(it->second) : std::span<const Wire* const>();
      const std::vector<RackInfo> found = findRacks(p, t);
      REQUIRE(spelled(findRacks(p, t, voices, own)) == spelled(found));
      racks += static_cast<uint32_t>(found.size());
      const MainPath path = mainPath(t, links);
      REQUIRE(spelled(trackStages(p, t, path, own)) == spelled(trackStages(p, t)));
      for (const DevicePtr& d : t.devices) {
        CAPTURE(d->id.value);
        REQUIRE(mainInputPasses(p, *d, nullptr, &ins) == mainInputPasses(p, *d, nullptr));
        if (!isPluginDevice(*d)) continue;
        ++plugins;
        REQUIRE(exposedPluginParams(p, t, *d, into.of(d->id)) == exposedPluginParams(p, t, *d));
        REQUIRE(pluginStripParams(p, t, *d, own) == pluginStripParams(p, t, *d));
      }
    });
    if (const LaneWidths* w = plan.laneWidths(p)) REQUIRE(*w == laneWidths(p));
    if (const VoiceContexts* v = plan.voiceContexts(p)) {
      ++planned;
      REQUIRE(spelled(*v) == spelled(voiceContexts(p)));
    }
  }
};

struct Checked {
  DocumentStore store;
  CablePlans plans;
  std::shared_ptr<const CablePlan> last;
  Snapshot planOf;
  uint32_t kept = 0, made = 0;
  // OPT H1: what the playback link does: the plan every param was last taken from, for as long as every edit since says that it leaves
  // them (paramsStayBut), however many plans were made in between; `told`: the params as they stand with it, `own`: the blocks' and cables'
  // that the edits named.
  std::shared_ptr<const CablePlan> staying;
  std::vector<LoweredParam> told;
  std::vector<ParamRef> own;
  uint32_t stayed = 0;
  Tables tables;
  ListenerId sub = store.subscribe([this](const StoreEvent& e) {
    if (e.kind == StoreEventKind::GestureCommit || e.before == e.after) return;
    if (e.kind == StoreEventKind::Reset || !paramsStayBut(*e.before, *e.after, e.changes)) staying = nullptr;
    for (const ParamRef& r : e.changes.params)
      if (r.kind == ParamKind::DeviceParam || r.kind == ParamKind::WireAmount) own.push_back(r);
  });

  // After an edit: what the holder of a plan has against a fresh one. True: the plan before the edit serves still.
  bool look(const std::string& op) {
    INFO("after: " << op);
    const Project& p = *store.current();
    const std::shared_ptr<const CablePlan> plan = plans.of(p, library());
    const bool same = plan == last;
    const std::vector<LoweredParam> params = plan->params(p), fresh = lowerParams(p, true, library());
    REQUIRE(difference(params, fresh) == "");
    REQUIRE(difference(plan->wireStates(), wireStates(p, library())) == "");
    LowerOptions lo;
    lo.library = &library().library();
    lo.devices = &library();
    const auto lowered = lower(p, lo), with = lower(p, lo, nullptr, plan.get());
    REQUIRE(lowered.ok() == with.ok());
    if (lowered.ok()) checkSame(*with, *lowered);
    // Every param that the edit moved is one of the mixers' or tunings': what the playback link writes while the plan stays.
    if (same) {
      std::vector<LoweredParam> moved = last->params(*planOf);
      REQUIRE(moved.size() == params.size());
      std::vector<LoweredParam> live = plan->liveParams(p);
      size_t m = 0;
      for (size_t i = 0; i < moved.size(); ++i) {
        if (m < live.size() && live[m].key == moved[i].key) moved[i].value = live[m++].value;
      }
      CHECK(m == live.size());
      REQUIRE(difference(moved, params) == "");
      ++kept;
    } else {
      ++made;
    }
    if (staying != nullptr) {
      REQUIRE(told.size() == params.size());
      const std::vector<LoweredParam> live = staying->liveParams(p);
      size_t m = 0;
      for (size_t i = 0; i < told.size(); ++i) {
        if (m < live.size() && live[m].key == told[i].key) told[i].value = live[m++].value;
        else if (told[i].ref && std::find(own.begin(), own.end(), *told[i].ref) != own.end()) told[i].value = params[i].value;
      }
      CHECK(m == live.size());
      REQUIRE(difference(told, params) == "");
      ++stayed;
    } else {
      staying = plan;
    }
    told = params;
    own.clear();
    tables.check(p, *plan);
    // OPT H2: of one block as of all of them.
    std::vector<DeviceId> alone;
    forEachDevice(p, [&](const Device& d, const Track&) {
      if (lowersAsLiteral(p, d)) alone.push_back(d.id);
    });
    REQUIRE(alone == blocksLoweringAsLiteral(p));
    last = plan;
    planOf = store.current();
    return same;
  }
};

// A rack of effects with a rack inside a chain of it, a rack of instruments, each with a macro on a block inside; a plugin whose params
// a macro, a cable from another track and its strip have.
void racksAndPlugins(DocumentStore& store) {
  IdSource& ids = store.ids();
  const auto run = [&](const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    return *e;
  };
  const auto p = [&]() -> const Project& { return *store.current(); };
  const auto valueIn = [&](DeviceId g) {
    for (const DevicePtr& d : findDevice(p(), g).track->devices)
      if (isValueDevice(*d) && groupContains(findDevice(p(), g).track->devices, g, d->id)) return d->id;
    FAIL("no value block");
    return DeviceId{};
  };
  const TrackId bus = run(ops::createTrack(p(), ids, TrackKind::Audio)).tracks.at(0), keys = run(ops::createTrack(p(), ids, TrackKind::Midi)).tracks.at(0);
  const DeviceId outer = run(ops::addRack(p(), ids, bus, false)).devices.at(0);
  const DeviceId echo = run(ops::addChainWithDevice(p(), ids, outer, "module:saturator", DeviceKind::AudioEffect)).devices.at(0);
  (void)run(ops::mapMacro(p(), ids, outer, 0, valueIn(echo), std::string(kValueParam)));
  const DeviceId synths = run(ops::addRack(p(), ids, keys, true)).devices.at(0);
  const DeviceId lead = run(ops::addChainWithDevice(p(), ids, synths, "module:operator", DeviceKind::Instrument)).devices.at(0);
  (void)run(ops::mapMacro(p(), ids, synths, 3, valueIn(lead), std::string(kValueParam)));
  const DeviceId second = run(ops::addRack(p(), ids, bus, false)).devices.at(0);
  (void)run(ops::addChain(p(), ids, second));
  PluginRef ref;
  ref.format = "vst3", ref.uid = "0123456789ABCDEF0123456789ABCDEF", ref.name = "Fx";
  ref.mainIn = ref.mainOut = 2;
  for (const uint32_t id : {7u, 9u, 12u, 20u}) {
    PluginParamRef pr;
    pr.id = id;
    pr.name = "P" + std::to_string(id);
    ref.params.push_back(pr);
  }
  const DeviceId fx = run(ops::addPluginDevice(p(), ids, bus, ref, false)).devices.at(0);
  REQUIRE(store.dispatch(SetPluginParamConfigured{fx, 20, true}).ok());
  const DeviceId lfo = run(ops::addDevice(p(), ids, keys, "module:lfo", DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  const DeviceId near = run(ops::addDevice(p(), ids, bus, "module:lfo", DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  (void)run(ops::connectWire(p(), ids, lfo, "y", fx, pluginParamName(9)));
  (void)run(ops::connectWire(p(), ids, near, "y", fx, pluginParamName(12)));
}

void walk(std::initializer_list<uint64_t> seeds, uint32_t steps) {
  for (const uint64_t seed : seeds) {
    CAPTURE(seed);
    Checked c;
    FuzzOptions options{0, 10};
    options.checks = false;
    options.wide = true;
    options.extraBlocks = 500;
    Fuzzer f(seed, c.store, library(), options);
    Rng rng{seed * 977};
    auto run = [&](const ops::EditResult& e) {
      REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
      REQUIRE(c.store.dispatch(e->command).ok());
      return *e;
    };
    // Something to mix first: a synth whose operators at 0 are left out, an EQ, cables across tracks, a return with its sends.
    IdSource& ids = c.store.ids();
    const TrackId keys = run(ops::createTrack(*c.store.current(), ids, TrackKind::Midi)).tracks.at(0);
    (void)run(ops::addDevice(*c.store.current(), ids, keys, "module:operator", DeviceKind::Instrument));
    const TrackId drums = run(ops::createTrack(*c.store.current(), ids, TrackKind::Audio)).tracks.at(0);
    const DeviceId eq = run(ops::addDevice(*c.store.current(), ids, drums, "module:eq", DeviceKind::AudioEffect)).devices.at(0);
    const DeviceId lfo = run(ops::addDevice(*c.store.current(), ids, keys, "module:lfo", DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
    for (const Device* d : groupMembersDeep(findTrackPtr(*c.store.current(), drums)->devices, eq))
      if (isValueDevice(*d) && d->name.starts_with("Gain")) {
        (void)run(ops::connectWire(*c.store.current(), ids, lfo, "y", d->id, std::string(kValueParam)));
        break;
      }
    const TrackId room = run(ops::createTrack(*c.store.current(), ids, TrackKind::Return)).tracks.at(0);
    for (const TrackId t : {keys, drums}) REQUIRE(c.store.dispatch(SetSendLevel{t, room, -12.0f}).ok());
    f.go(40);
    racksAndPlugins(c.store);
    uint32_t mixed = 0, mixedKept = 0, zeroed = 0, undone = 0;
    (void)c.look("the start");
    for (uint32_t i = 0; i < steps; ++i) {
      if (i % 40 == 39) {  // (random edits take their tracks away in time)
        racksAndPlugins(c.store);
        (void)c.look("racks and plugins again");
      }
      const Snapshot before = c.store.current();
      const Project& p = *before;
      std::vector<const Track*> tracks;
      forEachTrack(p, [&](const Track& t, const Track*) { tracks.push_back(&t); });
      std::string op;
      bool mixer = false;
      const uint32_t kind = rng.below(10);
      if (kind < 4 && !tracks.empty()) {  // the numbers of a mixer
        const Track& t = *rng.pick(tracks);
        const uint32_t what = rng.below(6);
        op = "mixer " + std::to_string(what) + " of " + std::to_string(t.id.value);
        mixer = true;
        pq::Status done = pq::Ok{};
        switch (what) {
          case 0: done = c.store.dispatch(SetTrackVolume{t.id, static_cast<float>(-60.0 * rng.unit())}); break;
          case 1: done = c.store.dispatch(SetTrackPan{t.id, static_cast<float>(2.0 * rng.unit() - 1.0)}); break;
          case 2: done = c.store.dispatch(SetTrackMute{t.id, !t.mixer.mute}); break;
          case 3: done = c.store.dispatch(SetTrackSolo{t.id, !t.mixer.solo}); break;
          case 4: done = c.store.dispatch(SetTrackArm{t.id, !t.mixer.arm}); break;
          default:
            if (t.mixer.sends.empty()) continue;
            done = c.store.dispatch(SetSendLevel{t.id, t.mixer.sends[0].target, static_cast<float>(-1.0 - 40.0 * rng.unit())});
        }
        if (!done.ok() || c.store.current() == before) continue;
      } else if (kind < 6) {  // a value block to 0, or off it
        std::vector<const Device*> values;
        forEachDevice(p, [&](const Device& d, const Track&) {
          if (isValueDevice(d)) values.push_back(&d);
        });
        if (values.empty()) continue;
        const Device& d = *rng.pick(values);
        const DeviceValue* at = d.param(kValueParam);
        const bool zero = at != nullptr && at->value == 0.0;
        op = "value block " + std::to_string(d.id.value) + (zero ? " off 0" : " to 0");
        const auto e = ops::setDeviceParam(p, d.id, std::string(kValueParam), zero ? 0.5 : 0.0);
        if (!e.ok() || !c.store.dispatch(e->command).ok() || c.store.current() == before) continue;
        ++zeroed;
      } else if (kind == 6) {
        const uint32_t n = 1 + rng.below(4);
        op = "undo x" + std::to_string(n);
        for (uint32_t k = 0; k < n && c.store.canUndo(); ++k) (void)c.store.undo();
        if (rng.chance(80)) {
          op += ", redo";
          for (uint32_t k = 0; k < n && c.store.redo(); ++k) {
          }
        }
        ++undone;
      } else {
        f.step();
        op = f.lastOp();
      }
      const bool same = c.look(op);
      if (mixer) ++mixed, mixedKept += same;
      if (op.starts_with("value block")) CHECK_FALSE(same);
    }
    MESSAGE("seed " << seed << ": the params stayed over " << c.stayed << " of " << steps << " steps");
    CHECK(c.stayed >= mixed);  // OPT H1: (every edit of a mixer's numbers, at least)
    MESSAGE("seed " << seed << ": " << c.kept << " kept, " << c.made << " made; mixers " << mixedKept << " of " << mixed << ", to or from 0 " << zeroed
                    << ", undo " << undone << ", " << lowerParams(*c.store.current(), true, library()).size() << " params at the end");
    CHECK(mixedKept == mixed);  // every edit of a mixer's numbers keeps the plan
    CHECK(mixed > steps / 8);
    CHECK(zeroed > steps / 16);
    CHECK(undone > steps / 32);
    MESSAGE("racks " << c.tables.racks << ", plugins " << c.tables.plugins << ", plans read " << c.tables.planned);
    CHECK(c.tables.racks > steps);
    CHECK(c.tables.plugins > steps / 4);
    CHECK(c.tables.planned > steps / 10);
  }
}

}  // namespace

TEST_CASE("VS.27: a cable plan that is kept gives what a fresh one gives, over random edits") {
  walk({11}, 48);
}
TEST_CASE("VS.27: a cable plan that is kept gives what a fresh one gives, over many random edits" * doctest::test_suite("slow")) {
  walk({12, 13, 14}, 160);
}

TEST_CASE("SS.8b: a plan lends its lane widths and instruments to who asks about the project it was made of, as it is") {
  DocumentStore store;
  store.setDeviceLibrary(&library());
  const auto run = [&](const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    return *e;
  };
  const TrackId keys = run(ops::createTrack(*store.current(), store.ids(), TrackKind::Midi)).tracks.at(0);
  const DeviceId synth = run(ops::addDevice(*store.current(), store.ids(), keys, "module:operator", DeviceKind::Instrument)).devices.at(0);
  const Snapshot at = store.current();
  const CablePlan plan(*at, library());
  REQUIRE(plan.laneWidths(*at) != nullptr);
  REQUIRE(plan.voiceContexts(*at) != nullptr);
  CHECK(*plan.laneWidths(*at) == laneWidths(*at));
  CHECK_FALSE(plan.voiceContexts(*at)->empty());
  CHECK(spelled(*plan.voiceContexts(*at)) == spelled(voiceContexts(*at)));
  // Another project's tracks are not what they point to.
  REQUIRE(store.dispatch(SetDeviceActive{synth, false}).ok());
  CHECK(plan.laneWidths(*store.current()) == nullptr);
  CHECK(plan.voiceContexts(*store.current()) == nullptr);
  store.undo();
  CHECK(plan.voiceContexts(*store.current()) != nullptr);
  // Racks and plugins, before anything else happens to them.
  racksAndPlugins(store);
  Tables tables;
  tables.check(*store.current(), CablePlan(*store.current(), library()));
  CHECK(tables.racks == 3);
  CHECK(tables.plugins == 1);
  CHECK(tables.planned == 1);
  // A project the lowering works on a copy of (a note device is gone in it): not that of the document.
  (void)run(ops::addDevice(*store.current(), store.ids(), keys, "note:arpeggiator", DeviceKind::Instrument, 0));
  const CablePlan noted(*store.current(), library());
  CHECK(noted.laneWidths(*store.current()) == nullptr);
  CHECK(noted.voiceContexts(*store.current()) == nullptr);
}

TEST_CASE("VS.27: a cable plan does not outlive what it was made from") {
  Checked c;
  c.store.setDeviceLibrary(&library());
  auto run = [&](const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(c.store.dispatch(e->command).ok());
    return *e;
  };
  const TrackId a = run(ops::createTrack(*c.store.current(), c.store.ids(), TrackKind::Audio)).tracks.at(0);
  const TrackId r = run(ops::createTrack(*c.store.current(), c.store.ids(), TrackKind::Return)).tracks.at(0);
  const DeviceId d = run(ops::addDevice(*c.store.current(), c.store.ids(), a, "module:saturator", DeviceKind::AudioEffect)).devices.at(0);
  auto edit = [&](const char* what, const pq::Status& s) {
    REQUIRE_MESSAGE(s.ok(), what);
    return c.look(what);
  };
  (void)c.look("the start");
  CHECK(edit("volume", c.store.dispatch(SetTrackVolume{a, -7.0f})));
  CHECK_FALSE(edit("a send that was not there", c.store.dispatch(SetSendLevel{a, r, -12.0f})));
  CHECK(edit("its level", c.store.dispatch(SetSendLevel{a, r, -6.0f})));
  CHECK(edit("solo", c.store.dispatch(SetTrackSolo{r, true})));
  CHECK_FALSE(edit("a rename", c.store.dispatch(RenameTrack{a, "Drums"})));
  CHECK_FALSE(edit("a block off", c.store.dispatch(SetDeviceActive{d, false})));
  CHECK(edit("mute", c.store.dispatch(SetTrackMute{a, true})));
}

TEST_CASE("a cable plan outlives the drag of a tuning's value, not a tuning that loses its signal or changes its kind") {
  Checked c;
  c.store.setDeviceLibrary(&library());
  auto run = [&](const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(c.store.dispatch(e->command).ok());
    return *e;
  };
  auto edit = [&](const char* what, const pq::Status& s) {
    REQUIRE_MESSAGE(s.ok(), what);
    return c.look(what);
  };
  const TrackId keys = run(ops::createTrack(*c.store.current(), c.store.ids(), TrackKind::Midi)).tracks.at(0);
  (void)run(ops::addDevice(*c.store.current(), c.store.ids(), keys, "module:operator", DeviceKind::Instrument));
  const TuningId t = c.store.current()->defaultTuning;
  TuningDef mos;
  mos.system = pq::tuning::MosParams{};
  REQUIRE(c.store.dispatch(SetTuningDef{t, mos}).ok());
  (void)c.look("the start");
  const std::shared_ptr<const CablePlan> plan = c.last;
  auto generator = [&] {
    for (const LoweredParam& x : c.last->liveParams(*c.store.current()))
      if (x.ref == ParamRef::tuning(ParamKind::MosGenerator, t)) return x.value;
    return 0.0f;
  };
  CHECK(generator() == 696.0f);
  for (int i = 1; i <= 10; ++i) REQUIRE(edit("a step of the drag", c.store.dispatch(SetTuningParam{t, ParamKind::MosGenerator, 696.0 + 0.1 * i})));
  CHECK(c.last == plan);
  CHECK(generator() == doctest::Approx(697.0));
  CHECK(edit("the reference", c.store.dispatch(SetTuningParam{t, ParamKind::TuningReference, 250.0})));
  pq::tuning::MosParams two;
  two.genSequence = {700.0, 690.0};
  mos.system = two;
  CHECK_FALSE(edit("a sequence of generators: no signal", c.store.dispatch(SetTuningDef{t, mos})));
  mos.system = pq::tuning::MosParams{};
  CHECK_FALSE(edit("a signal again", c.store.dispatch(SetTuningDef{t, mos})));
  CHECK_FALSE(edit("another kind", c.store.dispatch(SetTuningDef{t, TuningDef{}})));
}

TEST_CASE("OPT H1: the params stay over a note, a name, a knob and a depth, which no plan serves; not where another could follow") {
  Checked c;
  c.store.setDeviceLibrary(&library());
  auto run = [&](const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(c.store.dispatch(e->command).ok());
    return *e;
  };
  const TrackId a = run(ops::createTrack(*c.store.current(), c.store.ids(), TrackKind::Audio)).tracks.at(0);
  const TrackId r = run(ops::createTrack(*c.store.current(), c.store.ids(), TrackKind::Return)).tracks.at(0);
  const DeviceId eq = run(ops::addDevice(*c.store.current(), c.store.ids(), a, "module:eq", DeviceKind::AudioEffect)).devices.at(0);
  const DeviceId lfo = run(ops::addDevice(*c.store.current(), c.store.ids(), a, "module:lfo", DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  DeviceId gain;
  for (const Device* d : groupMembersDeep(findTrackPtr(*c.store.current(), a)->devices, eq))
    if (isValueDevice(*d) && d->name.starts_with("Gain")) gain = d->id;
  REQUIRE(gain.valid());
  Wire ends;
  ends.from = lfo;
  ends.to = gain;
  ends.port = "y";
  ends.param = std::string(kValueParam);
  (void)run(ops::connect(*c.store.current(), c.store.ids(), ends));
  WireId cable;
  for (const Wire& w : wiresOf(*c.store.current()))
    if (w.to == gain && w.depth()) cable = w.id;
  REQUIRE(cable.valid());
  (void)c.look("the start");
  const auto edit = [&](const char* what, const pq::Status& s, bool stays, bool serves) {
    CAPTURE(what);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? std::string() : s.error().message));
    const uint32_t before = c.stayed;
    CHECK(c.look(what) == serves);
    CHECK((c.stayed == before + 1) == stays);
  };
  edit("a volume", c.store.dispatch(SetTrackVolume{a, -7.0f}), true, true);
  edit("a name", c.store.dispatch(RenameTrack{a, "Drums"}), true, false);
  edit("a knob", c.store.dispatch(SetDeviceParam{gain, std::string(kValueParam), 0.7}), true, false);
  edit("a depth", c.store.dispatch(SetWireAmount{cable, 0.25}), true, false);
  edit("a mute", c.store.dispatch(SetTrackMute{a, true}), true, true);
  edit("a polarity", c.store.dispatch(SetWirePolarity{cable, !findWire(*c.store.current(), cable)->bipolar}), false, false);
  edit("a send that was not there", c.store.dispatch(SetSendLevel{a, r, -12.0f}), false, false);
  edit("its level", c.store.dispatch(SetSendLevel{a, r, -6.0f}), true, true);
  edit("a block off", c.store.dispatch(SetDeviceActive{eq, false}), false, false);
  // Back over all of them in one step after another.
  for (int i = 0; i < 6; ++i) {
    REQUIRE(c.store.undo());
    (void)c.look("undo");
  }
  for (int i = 0; i < 6; ++i) {
    REQUIRE(c.store.redo());
    (void)c.look("redo");
  }
}

TEST_CASE("OPT H2: no step of a knob makes the index of the song's cables") {
  Checked c;
  c.store.setDeviceLibrary(&library());
  const auto t = ops::createTrack(*c.store.current(), c.store.ids(), TrackKind::Midi);
  REQUIRE(t.ok());
  REQUIRE(c.store.dispatch(t->command).ok());
  const auto e = ops::addDevice(*c.store.current(), c.store.ids(), t->tracks.at(0), "module:operator", DeviceKind::Instrument);
  REQUIRE(e.ok());
  REQUIRE(c.store.dispatch(e->command).ok());
  std::vector<DeviceId> knobs;
  forEachDevice(*c.store.current(), [&](const Device& d, const Track&) {
    if (isValueDevice(d)) knobs.push_back(d.id);
  });
  REQUIRE(knobs.size() > 10);
  const uint64_t from = literalIndexesMade();
  uint32_t literal = 0, moved = 0;
  for (const double at : {0.3, 0.0, 0.6})
    for (const DeviceId k : knobs) {
      const Snapshot before = c.store.current();
      if (c.store.dispatch(SetDeviceParam{k, std::string(kValueParam), at}).ok() && c.store.current() != before) ++moved;
      literal += c.store.lastChanges().structural() ? 1u : 0u;
    }
  MESSAGE(moved << " steps, " << literal << " of them of a literal");
  CHECK(moved > 10);
  CHECK(literal > 0);  // (the question was asked, and answered with yes)
  CHECK(literalIndexesMade() == from);
}
