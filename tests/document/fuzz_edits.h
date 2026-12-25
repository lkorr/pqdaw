#pragma once

// SW.B2: the seeded document edit generator (random valid — and some invalid — edits through the same edit builders
// the views call), shared by the document round-trip fuzz (tests/document/test_fuzz_roundtrip.cpp: every applied edit
// checked by re-apply / undo / redo, periodic save -> load and lowering) and SW.B3's engine fuzz
// (tests/app/test_engine_fuzz.cpp: the same edits dispatched into a store a ProjectLink follows while it plays).
// Deterministic: a fixed generator (splitmix64), no std distributions.
//
// FuzzOptions::checks false: each edit is dispatched once and nothing is re-applied, undone or redone (the engine fuzz:
// one store event per edit, as the views make). FuzzOptions::protectedTracks: tracks (and their blocks and clips) no
// edit touches, picks or cables to; with any protected track, solo (it would gate them) and time edits (they would move
// their clips) are left out, so what they play must carry on unchanged through every other edit.
//
// AQ.4, FuzzOptions::wide: also the edits the generator never made, which are where projects that saved and did not load
// came from: racks and groups of the Device view, blocks into and out of groups, copy and paste, plugins, note devices
// and meta devices, knob curves, MIDI mappings of every kind of param, sends down to -inf, automation lanes, grooves and
// tunings coming, changing and going. (Off: the sequences of the existing seeds stay as they are.)

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "pq/document/devices.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_notes.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/lower.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"

namespace pq::test::fuzz {

using namespace pq::doc;

struct FuzzOptions {
  uint32_t saveEvery = 25;  // history walk + save -> load + lowering every this many steps (0: never)
  uint32_t maxTracks = 14;
  bool checks = true;       // re-apply / undo / redo every applied edit
  uint32_t extraBlocks = 1500;  // the size cap: the start's blocks + this many (past it, tracks / blocks go instead)
  std::vector<TrackId> protectedTracks;
  bool wide = false;
};

// splitmix64: fixed, platform-independent (std distributions are not).
struct Rng {
  uint64_t s;
  uint64_t next() noexcept {
    uint64_t z = (s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
  }
  uint32_t below(uint32_t n) noexcept { return n == 0 ? 0 : static_cast<uint32_t>(next() % n); }
  bool chance(uint32_t percent) noexcept { return below(100) < percent; }
  double unit() noexcept { return static_cast<double>(next() >> 11) * (1.0 / 9007199254740992.0); }
  template <class T>
  const T& pick(const std::vector<T>& v) noexcept { return v[below(static_cast<uint32_t>(v.size()))]; }
};

struct Pools {
  std::vector<const Track*> tracks;    // every track but the master
  std::vector<const Track*> all;       // with the master
  std::vector<const Track*> midi, groups, clipTracks;
  std::vector<std::pair<const Device*, const Track*>> devices;
  std::vector<const Device*> groupDevices;
  std::vector<ClipRef> clips, noteClips;
  std::vector<const Wire*> wires;
  explicit Pools(const Project& p, const std::vector<TrackId>& protectedTracks = {}) {
    auto guarded = [&](TrackId id) {
      return std::find(protectedTracks.begin(), protectedTracks.end(), id) != protectedTracks.end();
    };
    forEachTrack(p, [&](const Track& t, const Track*) {
      if (guarded(t.id)) return;
      all.push_back(&t);
      if (t.kind == TrackKind::Master) return;
      tracks.push_back(&t);
      if (t.kind == TrackKind::Midi) midi.push_back(&t);
      if (t.kind == TrackKind::Group) groups.push_back(&t);
      if (t.kind == TrackKind::Midi || t.kind == TrackKind::Audio) clipTracks.push_back(&t);
      for (const ClipSlot& c : t.clips) {
        clips.push_back({t.id, c.id});
        if (!c.isAudio()) noteClips.push_back({t.id, c.id});
      }
    });
    std::vector<DeviceId> guardedDevices;
    forEachDevice(p, [&](const Device& d, const Track& t) {
      if (guarded(t.id)) {
        guardedDevices.push_back(d.id);
        return;
      }
      devices.emplace_back(&d, &t);
      if (isGroup(d)) groupDevices.push_back(&d);
    });
    // SW.B3: a wire with an end on a protected track (its blocks, its note source, its mixer) is not editable either.
    auto guardedDevice = [&](DeviceId id) {
      return std::find(guardedDevices.begin(), guardedDevices.end(), id) != guardedDevices.end();
    };
    for (const Wire& w : wiresOf(p))
      if (!guardedDevice(w.from) && !guardedDevice(w.to) && !guarded(w.noteSource) && !guarded(w.mixer))
        wires.push_back(&w);
  }
  static bool isGroup(const Device& d) noexcept { return isGroupDevice(d); }
};

inline const ClipSlot* clipOf(const Project& p, ClipRef r) {
  const Track* t = findTrackPtr(p, r.track);
  if (t == nullptr) return nullptr;
  const int32_t i = findClipIndex(*t, r.clip);
  return i < 0 ? nullptr : &t->clips[static_cast<size_t>(i)];
}

inline std::vector<NoteKey> someNotes(Rng& rng, const NoteClip& c) {
  std::vector<NoteKey> keys;
  for (const Note& n : c.notes)
    if (rng.chance(40)) keys.push_back(keyOf(n));
  if (keys.empty() && c.notes.size() > 0) keys.push_back(keyOf(*c.notes.begin()));
  return keys;
}

class Fuzzer {
public:
  Fuzzer(uint64_t seed, DocumentStore& store, const DeviceLibrary& lib, FuzzOptions options)
      : rng_{seed}, seed_(seed), store_(store), lib_(lib), opt_(std::move(options)), saveEvery_(opt_.saveEvery),
        maxTracks_(opt_.maxTracks) {
    store_.setDeviceLibrary(&lib_);
    lowerOptions_.library = &lib_.library();
    lowerOptions_.devices = &lib_;
    forEachDevice(*store_.current(), [&](const Device&, const Track&) { ++maxBlocks_; });  // the start size + extraBlocks
    maxBlocks_ += opt_.extraBlocks;
  }

  uint32_t applied = 0, refused = 0, saves = 0, lowerings = 0;

  void go(uint32_t steps) {
    for (uint32_t i = 0; i < steps; ++i) step();
  }

  // One edit (and, every saveEvery steps, the periodic checks). The engine fuzz calls it between blocks.
  void step() {
    op_.clear();
    trace("step");
    oneStep();
    trace(op_.c_str());
    if (saveEvery_ != 0 && step_ % saveEvery_ == saveEvery_ - 1) {
      walkHistory();
      trace("save / load");
      saveLoad();
      trace("lower");
      lowerNow();
    }
    ++step_;
  }

  const std::string& lastOp() const noexcept { return op_; }
  uint32_t steps() const noexcept { return step_; }

private:
  // ---- the checks --------------------------------------------------------------------------------------------------

  // A valid groove section: a bar of swung eighths.
  static GrooveSection swungBar() {
    return GrooveSection{{0, 4 * kPpq}, GrooveLayers{Groove{}, grooveSwing(grooveDivide(kPpq, 2), 1.0 / 3.0)}};
  }
  void dispatchChecked(const Command& c) {
    INFO("seed " << seed_ << " step " << step_ << " op " << op_);
    const Snapshot before = store_.current();
    const size_t cursor = store_.history().cursor();
    const Status st = store_.dispatch(c);
    if (!st.ok()) {
      ++refused;
      REQUIRE(store_.current() == before);  // a refused command changes nothing
      REQUIRE(store_.history().cursor() == cursor);
      return;
    }
    const Snapshot after = store_.current();
    if (after == before) {  // a no-op: no entry
      REQUIRE(store_.history().cursor() == cursor);
      return;
    }
    ++applied;
    REQUIRE(store_.history().cursor() == cursor + 1);
    if (!opt_.checks) return;
    {  // determinism: the command re-applied to the same snapshot gives an equal document
      ChangeSet cs;
      auto again = apply(before, c, cs);
      REQUIRE_MESSAGE(again.ok(), (again.ok() ? std::string() : again.error().message));
      REQUIRE(**again == *after);
    }
    REQUIRE(store_.undo());
    REQUIRE(*store_.current() == *before);
    REQUIRE(store_.redo());
    REQUIRE(*store_.current() == *after);
    recent_.push_back(after);
    if (recent_.size() > 8) recent_.pop_front();
  }

  void run(const ops::EditResult& e) {
    if (!e.ok()) {  // a builder refusing is fine (nothing to check but that it did not crash)
      ++refused;
      return;
    }
    if (e->empty()) return;
    dispatchChecked(e->command);
  }

  // Several undos, then as many redos: the history hands back exactly the snapshots recorded.
  void walkHistory() {
    INFO("seed " << seed_ << " step " << step_ << " history walk");
    const size_t n = std::min<size_t>(recent_.size(), store_.history().cursor());
    if (n < 2) return;
    const Snapshot top = store_.current();
    std::vector<Snapshot> seen;
    for (size_t i = 0; i < n; ++i) {
      REQUIRE(store_.undo());
      seen.push_back(store_.current());
    }
    for (size_t i = n; i-- > 0;) {
      REQUIRE(*store_.current() == *seen[i]);
      REQUIRE(store_.redo());
    }
    REQUIRE(*store_.current() == *top);
  }

  void saveLoad() {
    INFO("seed " << seed_ << " step " << step_ << " save / load (last op " << op_ << ")");
    ++saves;
    auto text = serializeProject(*store_.current(), store_.view());
    REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
    auto loaded = parseProject(*text, LoadOptions{"fuzz.pqd"});
    if (!loaded.ok()) {  // the file the loader refused, beside the test (its working directory in the build tree)
      if (std::FILE* f = std::fopen("fuzz_refused.pqd", "wb")) {
        std::fwrite(text->data(), 1, text->size(), f);
        std::fclose(f);
      }
    }
    REQUIRE_MESSAGE(loaded.ok(),(loaded.ok() ? std::string() : loaded.error().message));
    REQUIRE(*loaded->project == *store_.current());
  }

  void lowerNow() {
    ++lowerings;
    auto lowered = lower(*store_.current(), lowerOptions_);
    (void)lowered;  // an error is a valid outcome (a refused circuit); reaching here is the check
  }

  // ---- the edits ---------------------------------------------------------------------------------------------------

  void oneStep() {
    const Snapshot snap = store_.current();
    const Project& p = *snap;
    const Pools pools(p, opt_.protectedTracks);
    IdSource& ids = store_.ids();
    const uint32_t kind = rng_.below(100);
    // A bound on the document's size (duplicates of duplicates of module groups reach thousands of blocks, and each
    // step's checks then take seconds): past it, a track or a top-level block goes instead.
    if (pools.devices.size() > maxBlocks_ && !pools.tracks.empty()) {
      std::vector<DeviceId> top;
      for (const auto& [d, t] : pools.devices)
        if (!d->group.valid()) top.push_back(d->id);
      if (rng_.chance(50) || top.empty()) {
        op_ = "deleteTracks (size cap)";
        const TrackId t = rng_.pick(pools.tracks)->id;
        run(ops::deleteTracks(p, std::span<const TrackId>(&t, 1)));
      } else {
        op_ = "deleteDevices (size cap)";
        const DeviceId d = rng_.pick(top);
        run(ops::deleteDevices(p, std::span<const DeviceId>(&d, 1)));
      }
      return;
    }
    if (opt_.wide && rng_.chance(40)) {
      wideEdit(snap, pools, ids);
      return;
    }
    if (kind < 8) {  // a track
      if (pools.tracks.size() >= maxTracks_) {
        op_ = "deleteTracks (cap)";
        const TrackId t = rng_.pick(pools.tracks)->id;
        run(ops::deleteTracks(p, std::span<const TrackId>(&t, 1)));
        return;
      }
      static const TrackKind kinds[] = {TrackKind::Midi, TrackKind::Midi, TrackKind::Audio, TrackKind::Group, TrackKind::Return};
      const TrackKind k = kinds[rng_.below(5)];
      const TrackId after = pools.tracks.empty() || rng_.chance(30) ? TrackId{} : rng_.pick(pools.tracks)->id;
      op_ = "createTrack " + std::to_string(static_cast<int>(k));
      run(ops::createTrack(p, ids, k, after));
    } else if (kind < 11) {
      if (pools.tracks.empty()) return;
      op_ = "deleteTracks";
      const TrackId t = rng_.pick(pools.tracks)->id;
      run(ops::deleteTracks(p, std::span<const TrackId>(&t, 1)));
    } else if (kind < 14) {
      if (pools.tracks.empty()) return;
      op_ = "moveTracks";
      const TrackId t = rng_.pick(pools.tracks)->id;
      const TrackId parent = pools.groups.empty() || rng_.chance(40) ? TrackId{} : rng_.pick(pools.groups)->id;
      const TrackId before = pools.tracks.empty() || rng_.chance(50) ? TrackId{} : rng_.pick(pools.tracks)->id;
      run(ops::moveTracks(p, std::span<const TrackId>(&t, 1), parent, before));
    } else if (kind < 16) {
      if (pools.tracks.empty()) return;
      op_ = "groupTracks";
      std::vector<TrackId> sel{rng_.pick(pools.tracks)->id};
      if (rng_.chance(50)) sel.push_back(rng_.pick(pools.tracks)->id);
      if (sel.size() == 2 && sel[0] == sel[1]) sel.pop_back();
      run(ops::groupTracks(p, ids, sel));
    } else if (kind < 18) {
      if (pools.groups.empty()) return;
      op_ = "ungroupTracks";
      const TrackId g = rng_.pick(pools.groups)->id;
      run(ops::ungroupTracks(p, std::span<const TrackId>(&g, 1)));
    } else if (kind < 32) {  // a stock module
      const auto infos = moduleInfos();
      const ModuleInfo& m = infos[rng_.below(static_cast<uint32_t>(infos.size()))];
      const Track* t = m.instrument && !pools.midi.empty() && rng_.chance(85) ? rng_.pick(pools.midi) : rng_.pick(pools.all);
      const uint32_t slot = rng_.chance(25) ? ops::kOffPath : rng_.chance(30) ? 0u : kAppend;
      op_ = "addDevice " + std::string(m.key) + " on " + t->name + (slot == ops::kOffPath ? " (off path)" : "");
      run(ops::addDevice(p, ids, t->id, std::string(kModuleItemPrefix) + std::string(m.key),
                         m.instrument ? DeviceKind::Instrument : DeviceKind::AudioEffect, slot));
    } else if (kind < 36) {
      if (pools.devices.empty()) return;
      op_ = "deleteDevices";
      const DeviceId d = rng_.pick(pools.devices).first->id;
      run(ops::deleteDevices(p, std::span<const DeviceId>(&d, 1)));
    } else if (kind < 40) {
      if (pools.devices.empty()) return;
      const auto& [d, t] = rng_.pick(pools.devices);
      switch (rng_.below(5)) {
        case 0:
          op_ = "takeOffPath";
          run(ops::takeOffPath(p, ids, &lib_, std::span<const DeviceId>(&d->id, 1)));
          break;
        case 1:
          op_ = "moveOnPath";
          run(ops::moveOnPath(p, ids, &lib_, d->id, rng_.pick(pools.all)->id, rng_.below(4)));
          break;
        case 2:
          op_ = "dissolveDevices";
          run(ops::dissolveDevices(p, ids, &lib_, std::span<const DeviceId>(&d->id, 1)));
          break;
        case 3:
          op_ = "duplicateDevices";
          run(ops::duplicateDevices(p, ids, std::span<const DeviceId>(&d->id, 1)));
          break;
        default:
          op_ = "toggleDevicesActive";
          run(ops::toggleDevicesActive(p, std::span<const DeviceId>(&d->id, 1)));
          break;
      }
    } else if (kind < 52) {  // params
      if (pools.devices.empty()) return;
      const Device* d = rng_.pick(pools.devices).first;
      std::string param;
      if (!d->params.empty() && rng_.chance(80)) param = rng_.pick(d->params).name;
      else if (const DeviceInfo* info = lib_.infoOf(*d); info != nullptr && !info->params.empty())
        param = rng_.pick(info->params).name;
      else param = std::string(kValueParam);
      const double pos = rng_.chance(10) ? (rng_.chance(50) ? 0.0 : 1.0) : rng_.unit();
      if (rng_.chance(25)) {  // a knob drag: a gesture of several values, committed or cancelled (Esc)
        op_ = "param gesture " + param;
        gesture(p, d->id, param);
      } else {
        op_ = "setDeviceParam " + param;
        run(ops::setDeviceParam(p, d->id, param, rng_.chance(5) ? std::optional<double>{} : std::optional<double>{pos}));
      }
    } else if (kind < 60) {  // cables
      if (pools.devices.size() < 2) return;
      const Device* a = rng_.pick(pools.devices).first;
      const Device* b = rng_.pick(pools.devices).first;
      static const char* const ports[] = {"", "y", "out"};
      std::string param;
      const uint32_t which = rng_.below(3);
      if (which == 0) param = "";
      else if (which == 1) param = std::string(kValueParam);
      else if (!b->params.empty()) param = rng_.pick(b->params).name;
      const bool raw = rng_.chance(50);
      const char* port = ports[rng_.below(3)];
      op_ = std::string(raw ? "connectWire " : "connectDepthWire ") + a->name + " (" + a->patch + ")." + port + " -> " +
            b->name + " (" + b->patch + ")." + param;
      if (raw) run(ops::connectWire(p, ids, a->id, port, b->id, param));
      else run(ops::connectDepthWire(p, ids, a->id, port, b->id, param, rng_.unit() * 2.0 - 1.0));
    } else if (kind < 64) {
      if (pools.wires.empty()) return;
      const Wire& w = *pools.wires[rng_.below(static_cast<uint32_t>(pools.wires.size()))];
      switch (rng_.below(4)) {
        case 0:
          op_ = "deleteWires";
          run(ops::deleteWires(p, std::span<const WireId>(&w.id, 1)));
          break;
        case 1:
          op_ = "setWireAmount";
          run(ops::setWireAmount(p, w.id, rng_.unit() * 2.0 - 1.0));
          break;
        case 2:
          op_ = "setWireLaw";
          run(ops::setWireLaw(p, w.id, rng_.chance(50) ? WireLaw::Raw : WireLaw::Depth));
          break;
        default:
          op_ = "setWirePolarity";
          run(ops::setWirePolarity(p, w.id, rng_.chance(50)));
          break;
      }
    } else if (kind < 68) {  // groups in the circuit
      if (rng_.chance(50) && !pools.groupDevices.empty()) {
        op_ = "ungroupInCircuit";
        run(ops::ungroupInCircuit(snap, ids, lib_, rng_.pick(pools.groupDevices)->id));
      } else if (!pools.devices.empty()) {
        op_ = "groupInCircuit";
        const auto& [d, t] = rng_.pick(pools.devices);
        std::vector<DeviceId> sel{d->id};
        for (const DevicePtr& o : t->devices)
          if (o->id != d->id && o->group == d->group && rng_.chance(30) && sel.size() < 3) sel.push_back(o->id);
        run(ops::groupInCircuit(snap, ids, lib_, sel));
      }
    } else if (kind < 84) {
      clipEdit(p, pools, ids);
    } else if (kind < 94) {  // mixer
      if (pools.all.empty()) return;
      const Track* t = rng_.pick(pools.all);
      switch (rng_.below(5)) {
        case 0:
          op_ = "SetTrackVolume";
          dispatchChecked(SetTrackVolume{t->id, static_cast<float>(rng_.unit() * 30.0 - 24.0)});
          break;
        case 1:
          op_ = "SetTrackPan";
          dispatchChecked(SetTrackPan{t->id, static_cast<float>(rng_.unit() * 2.0 - 1.0)});
          break;
        case 2:
          op_ = "toggleTracksMute";
          run(ops::toggleTracksMute(p, std::span<const TrackId>(&t->id, 1)));
          break;
        case 3:
          if (!opt_.protectedTracks.empty()) return;  // a solo would gate the protected tracks
          op_ = "soloTrack";
          run(ops::soloTrack(p, t->id, rng_.chance(50)));
          break;
        default: {
          op_ = "SetSendLevel";
          std::vector<const Track*> rets;
          for (const TrackPtr& r : p.returns) rets.push_back(r.get());
          if (rets.empty()) return;
          dispatchChecked(SetSendLevel{t->id, rng_.pick(rets)->id, static_cast<float>(rng_.unit() * 20.0 - 30.0)});
          break;
        }
      }
    } else if (kind < 97) {  // time
      if (!opt_.protectedTracks.empty()) return;  // it would move the protected tracks' clips
      const Ticks at = static_cast<Ticks>(rng_.below(16)) * kPpq;
      const Ticks len = static_cast<Ticks>(1 + rng_.below(4)) * kPpq;
      switch (rng_.below(3)) {
        case 0:
          op_ = "insertTime";
          run(ops::insertTime(p, ids, at, len));
          break;
        case 1:
          op_ = "deleteTime";
          run(ops::deleteTime(p, ids, at, at + len));
          break;
        default:
          op_ = "duplicateTime";
          run(ops::duplicateTime(p, ids, at, at + len));
          break;
      }
    } else {  // undo / redo a few steps by themselves (the next edit then drops the redo tail)
      op_ = "undo / redo";
      const uint32_t n = 1 + rng_.below(3);
      for (uint32_t i = 0; i < n; ++i) (void)store_.undo();
      if (rng_.chance(50))
        for (uint32_t i = 0; i < n; ++i) (void)store_.redo();
      recent_.clear();
    }
  }

  // One to three blocks of one container of one track.
  std::vector<DeviceId> someBlocks(const Pools& pools) {
    const auto& [d, t] = rng_.pick(pools.devices);
    std::vector<DeviceId> sel{d->id};
    for (const DevicePtr& o : t->devices)
      if (o->id != d->id && o->group == d->group && rng_.chance(40) && sel.size() < 3) sel.push_back(o->id);
    return sel;
  }

  // A param that can be mapped or automated, with its name (a device's), of any kind: also ones that do not exist.
  std::pair<ParamRef, std::string> someParam(const Project& p, const Pools& pools) {
    switch (rng_.below(6)) {
      case 0: return {ParamRef::track(ParamKind::TrackVolume, rng_.pick(pools.all)->id), {}};
      case 1: return {ParamRef::track(ParamKind::TrackPan, rng_.pick(pools.all)->id), {}};
      case 2:
        if (!p.returns.empty()) return {ParamRef::track(ParamKind::TrackSend, rng_.pick(pools.all)->id, rng_.pick(p.returns)->id), {}};
        break;
      case 3: {
        static const ParamKind kinds[] = {ParamKind::TuningReference, ParamKind::MosGenerator, ParamKind::MosStretch};
        return {ParamRef::tuning(kinds[rng_.below(3)], rng_.pick(*p.tunings)->id), {}};
      }
      case 4: {
        static const ParamKind kinds[] = {ParamKind::GrooveHardness, ParamKind::GrooveSwing, ParamKind::GrooveMode};
        return {ParamRef::groove(kinds[rng_.below(3)], rng_.pick(*p.grooves)->id, static_cast<GrooveLayer>(rng_.below(2))), {}};
      }
      default: break;
    }
    if (!pools.devices.empty()) {
      const Device* d = rng_.pick(pools.devices).first;
      std::string name = "gain";
      if (!d->params.empty() && rng_.chance(80)) name = rng_.pick(d->params).name;
      return {ParamRef::device(d->id, name), name};
    }
    return {ParamRef::track(ParamKind::TrackVolume, rng_.pick(pools.all)->id), {}};
  }

  void wideEdit(const Snapshot& snap, const Pools& pools, IdSource& ids) {
    const Project& p = *snap;
    if (pools.all.empty()) return;
    const uint32_t kind = rng_.below(100);
    if (kind < 40 && pools.devices.empty()) return;
    if (kind < 8) {
      op_ = "groupDevices";
      run(ops::groupDevices(p, ids, someBlocks(pools)));
    } else if (kind < 14) {
      if (pools.groupDevices.empty()) return;
      op_ = "ungroupDevices";
      run(ops::ungroupDevices(p, ids, rng_.pick(pools.groupDevices)->id));
    } else if (kind < 24) {
      const std::vector<DeviceId> sel = someBlocks(pools);
      const DeviceId into = pools.groupDevices.empty() || rng_.chance(50) ? DeviceId{} : rng_.pick(pools.groupDevices)->id;
      op_ = "setDevicesGroup";
      if (sel.size() == 1) run(ops::setDeviceGroup(p, ids, &lib_, sel.front(), into));
      else run(ops::setDevicesGroup(p, ids, &lib_, sel, into));
    } else if (kind < 26) {
      op_ = "moveDevicesToTrack";
      run(ops::moveDevicesToTrack(p, ids, &lib_, someBlocks(pools), rng_.pick(pools.all)->id));
    } else if (kind < 28) {
      op_ = "takeOffPath";
      run(ops::takeOffPath(p, ids, &lib_, someBlocks(pools)));
    } else if (kind < 40) {
      op_ = "copyBlocks";
      const auto set = ops::copyBlocks(p, someBlocks(pools));
      if (!set.ok()) return;
      op_ = "pasteBlocks";
      const DeviceId into = pools.groupDevices.empty() || rng_.chance(50) ? DeviceId{} : rng_.pick(pools.groupDevices)->id;
      const TrackId to = into.valid() ? findDevice(p, into).track->id : rng_.pick(pools.all)->id;
      if (rng_.chance(30)) run(ops::pasteBlocksAtNotes(p, ids, to, *set));
      else run(ops::pasteBlocks(p, ids, to, *set, into));
    } else if (kind < 48) {
      const TrackId t = rng_.pick(pools.all)->id;
      if (rng_.chance(40)) {
        op_ = "addPluginDevice";
        PluginRef r;
        r.format = rng_.chance(50) ? "vst3" : "clap";
        r.uid = "0123456789ABCDEF0123456789ABCDEF";
        r.name = "Gain";
        r.path = "C:/VST3/Gain.vst3";
        r.mainIn = r.mainOut = 2;
        for (uint32_t i = 1; i <= 3; ++i) {
          PluginParamRef x;
          x.id = i;
          x.name = "Param " + std::to_string(i);
          r.params.push_back(x);
        }
        run(ops::addPluginDevice(p, ids, t, r, rng_.chance(30)));
      } else if (rng_.chance(50)) {
        op_ = "addDevice (note)";
        run(ops::addDevice(p, ids, t, "note:arpeggiator", DeviceKind::AudioEffect, rng_.chance(40) ? ops::kOffPath : kAppend));
      } else {
        op_ = "addMetaDevice";
        run(ops::addMetaDevice(p, ids, t, "wavetable"));
      }
    } else if (kind < 56) {
      if (pools.devices.empty()) return;
      op_ = "SetParamCurve";
      const Device* d = rng_.pick(pools.devices).first;
      std::string name = rng_.chance(20) ? "p1" : "value";
      if (!d->params.empty() && rng_.chance(80)) name = rng_.pick(d->params).name;
      static const dsp::CurvePreset presets[] = {dsp::CurvePreset::Linear, dsp::CurvePreset::Logarithmic, dsp::CurvePreset::Exponential};
      std::optional<dsp::Curve> curve;
      if (rng_.chance(80)) curve = dsp::curvePreset(presets[rng_.below(3)], 0.0, 1.0);
      dispatchChecked(SetParamCurve{d->id, name, curve, true});
    } else if (kind < 66) {
      const auto [ref, name] = someParam(p, pools);
      if (rng_.chance(20)) {
        op_ = "RemoveControlMapping";
        dispatchChecked(RemoveControlMapping{ref});
      } else {
        op_ = "SetControlMapping";
        dispatchChecked(SetControlMapping{
            controlMappingFor(ref, name, rng_.chance(50) ? "" : "Keys", static_cast<uint8_t>(rng_.below(17)), ControlSourceKind::Cc,
                              static_cast<uint8_t>(rng_.below(128)))});
      }
    } else if (kind < 74) {
      if (p.returns.empty()) return;
      op_ = "SetSendLevel (to -inf)";
      dispatchChecked(SetSendLevel{rng_.pick(pools.all)->id, rng_.pick(p.returns)->id, rng_.chance(60) ? kMinVolumeDb : -6.0f});
    } else if (kind < 82) {
      op_ = "AddAutomationLane";
      const auto [ref, name] = someParam(p, pools);
      AutomationLane lane;
      lane.id = ids.lane();
      lane.param = ref;
      lane.points = {Breakpoint{0, 0.5f, 0.0f, ids.breakpoint()}, Breakpoint{kPpq, 0.75f, 0.0f, ids.breakpoint()}};
      dispatchChecked(AddAutomationLane{rng_.pick(pools.all)->id, std::make_shared<const AutomationLane>(lane)});
    } else if (kind < 91) {
      const GrooveSlotPtr g = rng_.pick(*p.grooves);
      switch (rng_.below(4)) {
        case 0: {
          op_ = "AddGroove";
          GrooveSlot slot;
          slot.id = ids.groove();
          slot.name = "Groove " + std::to_string(slot.id.value);
          if (rng_.chance(70)) slot.sections = {swungBar()};
          dispatchChecked(AddGroove{slot});
          return;
        }
        case 1: {
          op_ = "SetGroove (sections)";
          GrooveSlot slot = *g;
          if (slot.sections.empty()) slot.sections = {swungBar()};
          else slot.sections.clear();
          dispatchChecked(SetGroove{slot});
          return;
        }
        case 2:
          op_ = "SetTrackGroove";
          dispatchChecked(SetTrackGroove{rng_.pick(pools.all)->id, rng_.chance(50) ? GrooveAssignment::mainGroove(g->id) : GrooveAssignment::inherit()});
          return;
        default:
          op_ = "RemoveGroove";
          dispatchChecked(RemoveGroove{g->id});
          return;
      }
    } else {
      const TuningSlotPtr t = rng_.pick(*p.tunings);
      TuningDef def;
      if (rng_.chance(50)) def.system = tuning::MosParams{};
      switch (rng_.below(4)) {
        case 0:
          op_ = "AddTuning";
          dispatchChecked(AddTuning{TuningSlot{ids.tuning(), "T", Colour{0x406080}, def}});
          return;
        case 1:
          op_ = "SetTuningDef";
          dispatchChecked(SetTuningDef{t->id, def});
          return;
        case 2:
          op_ = "SetTrackTuning";
          dispatchChecked(SetTrackTuning{rng_.pick(pools.all)->id, rng_.chance(50) ? TuningAssignment::mainTuning(t->id) : TuningAssignment{}});
          return;
        default:
          op_ = "RemoveTuning";
          dispatchChecked(RemoveTuning{t->id});
          return;
      }
    }
  }

  void gesture(const Project& p, DeviceId device, const std::string& param) {
    INFO("seed " << seed_ << " step " << step_ << " op " << op_);
    const Snapshot base = store_.current();
    const size_t cursor = store_.history().cursor();
    REQUIRE(store_.beginGesture().ok());
    const uint32_t frames = 2 + rng_.below(4);
    for (uint32_t i = 0; i < frames; ++i) {
      auto e = ops::setDeviceParam(*store_.current(), device, param, rng_.unit());
      if (!e.ok() || e->empty()) break;
      (void)store_.dispatch(e->command);
    }
    (void)p;
    if (rng_.chance(30)) {
      REQUIRE(store_.cancelGesture().ok());
      REQUIRE(store_.current() == base);
      REQUIRE(store_.history().cursor() == cursor);
      return;
    }
    const Snapshot after = store_.current();
    REQUIRE(store_.commitGesture().ok());
    if (after == base) {
      REQUIRE(store_.history().cursor() == cursor);
      return;
    }
    REQUIRE(store_.history().cursor() == cursor + 1);
    ++applied;
    if (!opt_.checks) return;
    REQUIRE(store_.undo());
    REQUIRE(*store_.current() == *base);
    REQUIRE(store_.redo());
    REQUIRE(*store_.current() == *after);
  }

  void clipEdit(const Project& p, const Pools& pools, IdSource& ids) {
    const uint32_t k = rng_.below(10);
    if (k < 2 || pools.clips.empty()) {
      if (pools.midi.empty()) return;
      op_ = "insertEmptyClip";
      const Ticks start = static_cast<Ticks>(rng_.below(32)) * (kPpq / 2);
      const Ticks len = static_cast<Ticks>(1 + rng_.below(16)) * (kPpq / 2);
      run(ops::insertEmptyClip(p, ids, rng_.pick(pools.midi)->id, start, start + len));
      return;
    }
    const ClipRef c = rng_.pick(pools.clips);
    const ClipSlot* slot = clipOf(p, c);
    if (slot == nullptr) return;
    switch (k) {
      case 2: {
        if (slot->isAudio()) return;
        op_ = "addNotes";
        std::vector<Note> notes;
        const uint32_t n = 1 + rng_.below(6);
        for (uint32_t i = 0; i < n; ++i) {
          Note note;
          note.id = ids.note();
          note.start = static_cast<Ticks>(rng_.below(16)) * (kPpq / 4);
          note.length = static_cast<Ticks>(1 + rng_.below(8)) * (kPpq / 8);
          note.pitch = tuning::PitchId::fromDegree(static_cast<int32_t>(rng_.below(48)) - 12);
          note.velocity = static_cast<float>(1 + rng_.below(127));
          notes.push_back(note);
        }
        run(ops::addNotes(p, ids, c, notes));
        return;
      }
      case 3: {
        if (slot->isAudio() || slot->clip->notes.size() == 0) return;
        const std::vector<NoteKey> keys = someNotes(rng_, *slot->clip);
        switch (rng_.below(4)) {
          case 0:
            op_ = "deleteNotes";
            run(ops::deleteNotes(p, c, keys));
            break;
          case 1:
            op_ = "moveNotes";
            run(ops::moveNotes(p, c, keys, (static_cast<Ticks>(rng_.below(9)) - 4) * (kPpq / 4),
                               static_cast<int32_t>(rng_.below(7)) - 3));
            break;
          case 2:
            op_ = "resizeNotes";
            run(ops::resizeNotes(p, c, keys, rng_.chance(50) ? ops::NoteEdge::Start : ops::NoteEdge::End,
                                 (static_cast<Ticks>(rng_.below(9)) - 4) * (kPpq / 8)));
            break;
          default:
            op_ = "transposeNotes";
            run(ops::transposeNotes(p, c, keys, static_cast<int32_t>(rng_.below(5)) - 2,
                                    rng_.chance(80) ? ops::StepUnit::Grid : ops::StepUnit::Equave));
            break;
        }
        return;
      }
      case 4:
        op_ = "moveClipsBy";
        run(ops::moveClipsBy(p, ids, std::span<const ClipRef>(&c, 1), (static_cast<Ticks>(rng_.below(9)) - 4) * kPpq,
                             ops::MoveClipsOptions{rng_.chance(30)}));
        return;
      case 5:
        op_ = "resizeClips";
        run(ops::resizeClips(p, ids, std::span<const ClipRef>(&c, 1), rng_.chance(50) ? ops::ClipEdge::Start : ops::ClipEdge::End,
                             (static_cast<Ticks>(rng_.below(9)) - 4) * (kPpq / 2)));
        return;
      case 6: {
        op_ = "splitClips";
        const Ticks at = slot->start() + static_cast<Ticks>(rng_.below(8)) * (kPpq / 2);
        run(ops::splitClips(p, ids, std::span<const ClipRef>(&c, 1), std::span<const Ticks>(&at, 1)));
        return;
      }
      case 7:
        op_ = "duplicateClips";
        run(ops::duplicateClips(p, ids, std::span<const ClipRef>(&c, 1), rng_.chance(50)));
        return;
      case 8:
        if (!slot->isAudio() && rng_.chance(50)) {
          op_ = "setClipLoop";
          ClipLoop loop = slot->clip->loop;
          loop.enabled = !loop.enabled;
          run(ops::setClipLoop(p, c, loop));
          return;
        }
        op_ = "deleteClips";
        run(ops::deleteClips(p, std::span<const ClipRef>(&c, 1)));
        return;
      default: {
        if (pools.clipTracks.empty()) return;
        op_ = "moveClips (other track)";
        const Track* to = rng_.pick(pools.clipTracks);
        ops::ClipMove mv{c, to->id, slot->start() + static_cast<Ticks>(rng_.below(5)) * kPpq};
        run(ops::moveClips(p, ids, std::span<const ops::ClipMove>(&mv, 1)));
        return;
      }
    }
  }

  Rng rng_;
  uint64_t seed_;
  DocumentStore& store_;
  const DeviceLibrary& lib_;
  FuzzOptions opt_;
  uint32_t saveEvery_, maxTracks_;
  size_t maxBlocks_ = 0;
  uint32_t step_ = 0;
  std::string op_;
  std::deque<Snapshot> recent_;
  LowerOptions lowerOptions_;
  bool verbose_ = std::getenv("PQ_FUZZ_VERBOSE") != nullptr;
  mutable std::chrono::steady_clock::time_point t0_ = std::chrono::steady_clock::now();
  // PQ_FUZZ_VERBOSE: every step on stderr (a hang or a crash names its op).
  void trace(const char* what) const {
    if (!verbose_) return;
    size_t devices = 0, clips = 0;
    forEachTrack(*store_.current(), [&](const Track& t, const Track*) {
      devices += t.devices.size();
      clips += t.clips.size();
    });
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0_).count();
    std::fprintf(stderr, "seed %llu step %u: %s (%.1f ms; %zu devices, %zu wires, %zu clips)\n",
                 static_cast<unsigned long long>(seed_), step_, what, ms, devices, wiresOf(*store_.current()).size(), clips);
    t0_ = std::chrono::steady_clock::now();
    std::fflush(stderr);
  }
};

}  // namespace pq::test::fuzz
