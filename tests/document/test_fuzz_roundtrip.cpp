// SW.B2: a seeded fuzz of the document's edit → undo → redo → save → load round trips. Random valid (and some invalid)
// edits through the same edit builders the views call — tracks of every kind (add / remove / move / group / ungroup),
// every stock module (add, remove, move along / off the path, params, group / ungroup in the circuit, dissolve,
// duplicate), cables (connect, delete, amount, law), clips and notes, mixer values, gestures (commit and cancel) —
// over an empty project and over each of the user's projects (bug_reports/*/project.pqd, git-ignored: skipped when
// absent). After every step:
//   - a refused edit leaves the document as it was (the same snapshot);
//   - an applied one is one history entry, re-applying its command to the snapshot before gives an equal document
//     (commands are deterministic), undo gives back the document before (deep equality) and redo the one after;
// and periodically: several undos then as many redos walk the stored snapshots exactly, save → load gives an equal
// document (the loader re-validates everything the commands guarantee: the strongest invariant check we have), and the
// lowering runs (an error is allowed; a crash or assert is not). Deterministic: fixed seeds, a fixed generator.

#include <doctest/doctest.h>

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
#include "pq/document/edit_ops.h"
#include "pq/document/lower.h"
#include "pq/document/modules.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "../user_projects.h"

using namespace pq;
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
  explicit Pools(const Project& p) {
    forEachTrack(p, [&](const Track& t, const Track*) {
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
    forEachDevice(p, [&](const Device& d, const Track& t) {
      devices.emplace_back(&d, &t);
      if (isGroup(d)) groupDevices.push_back(&d);
    });
  }
  static bool isGroup(const Device& d) noexcept { return isGroupDevice(d); }
};

const ClipSlot* clipOf(const Project& p, ClipRef r) {
  const Track* t = findTrackPtr(p, r.track);
  if (t == nullptr) return nullptr;
  const int32_t i = findClipIndex(*t, r.clip);
  return i < 0 ? nullptr : &t->clips[static_cast<size_t>(i)];
}

std::vector<NoteKey> someNotes(Rng& rng, const NoteClip& c) {
  std::vector<NoteKey> keys;
  for (const Note& n : c.notes)
    if (rng.chance(40)) keys.push_back(keyOf(n));
  if (keys.empty() && c.notes.size() > 0) keys.push_back(keyOf(*c.notes.begin()));
  return keys;
}

class Fuzzer {
public:
  Fuzzer(uint64_t seed, DocumentStore& store, uint32_t saveEvery, uint32_t maxTracks)
      : rng_{seed}, seed_(seed), store_(store), saveEvery_(saveEvery), maxTracks_(maxTracks) {
    store_.setDeviceLibrary(&library());
    lowerOptions_.library = &library().library();
    lowerOptions_.devices = &library();
    forEachDevice(*store_.current(), [&](const Device&, const Track&) { ++maxBlocks_; });  // the start size + 1500
    maxBlocks_ += 1500;
  }

  uint32_t applied = 0, refused = 0, saves = 0, lowerings = 0;

  void go(uint32_t steps) {
    for (step_ = 0; step_ < steps; ++step_) {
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
    }
  }

private:
  // ---- the checks --------------------------------------------------------------------------------------------------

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
    const Pools pools(p);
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
      op_ = "addDevice " + std::string(m.key);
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
          run(ops::takeOffPath(p, ids, &library(), std::span<const DeviceId>(&d->id, 1)));
          break;
        case 1:
          op_ = "moveOnPath";
          run(ops::moveOnPath(p, ids, &library(), d->id, rng_.pick(pools.all)->id, rng_.below(4)));
          break;
        case 2:
          op_ = "dissolveDevices";
          run(ops::dissolveDevices(p, ids, &library(), std::span<const DeviceId>(&d->id, 1)));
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
      else if (const DeviceInfo* info = library().infoOf(*d); info != nullptr && !info->params.empty())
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
      op_ = "connectWire";
      if (rng_.chance(50)) run(ops::connectWire(p, ids, a->id, ports[rng_.below(3)], b->id, param));
      else run(ops::connectDepthWire(p, ids, a->id, ports[rng_.below(3)], b->id, param, rng_.unit() * 2.0 - 1.0));
    } else if (kind < 64) {
      const WireList& ws = wiresOf(p);
      if (ws.empty()) return;
      const Wire& w = ws[rng_.below(static_cast<uint32_t>(ws.size()))];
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
        run(ops::ungroupInCircuit(snap, ids, library(), rng_.pick(pools.groupDevices)->id));
      } else if (!pools.devices.empty()) {
        op_ = "groupInCircuit";
        const auto& [d, t] = rng_.pick(pools.devices);
        std::vector<DeviceId> sel{d->id};
        for (const DevicePtr& o : t->devices)
          if (o->id != d->id && o->group == d->group && rng_.chance(30) && sel.size() < 3) sel.push_back(o->id);
        run(ops::groupInCircuit(snap, ids, library(), sel));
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
    REQUIRE(store_.undo());
    REQUIRE(*store_.current() == *base);
    REQUIRE(store_.redo());
    REQUIRE(*store_.current() == *after);
    ++applied;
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

void fuzzEmpty(uint64_t seed, uint32_t steps, uint32_t saveEvery = 25) {
  DocumentStore store;
  Fuzzer f(seed, store, saveEvery, 14);
  f.go(steps);
  MESSAGE("seed " << seed << ": " << f.applied << " applied, " << f.refused << " refused, " << f.saves << " saves");
  CHECK(f.applied > steps / 3);  // the fuzz must exercise the document, not mostly bounce off refusals
}

// A save -> load of the store's document gives it back (the loader's checks pass).
void requireRoundTrip(const DocumentStore& store) {
  auto text = serializeProject(*store.current(), store.view());
  REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
  auto loaded = parseProject(*text);
  REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error().message));
  REQUIRE(*loaded->project == *store.current());
}

}  // namespace

// SW.B2 (found by the fuzz, seed 1002): grouping a block of a group's series (Ctrl+G inside a capsule) left the series'
// chain links crossing the new group's edge, which the loader refuses (a chain link joins ONE group's terminals and
// members): the project saved but did not load. Now the links are split at the new group's edge (main input -> In,
// Out -> main output) and Ctrl+Shift+G joins them again: ungrouping gives back the very document.
TEST_CASE("SW.B2: grouping blocks inside a group's series keeps its chain links valid; ungrouping restores it") {
  DocumentStore store;
  store.setDeviceLibrary(&library());
  auto run = [&](const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    return *e;
  };
  const TrackId t = run(ops::createTrack(*store.current(), store.ids(), TrackKind::Audio)).tracks.at(0);
  const DeviceId a = run(ops::addDevice(*store.current(), store.ids(), t, "module:saturator", DeviceKind::AudioEffect)).devices.at(0);
  const DeviceId b = run(ops::addDevice(*store.current(), store.ids(), t, "module:utility", DeviceKind::AudioEffect)).devices.at(0);
  const DeviceId c = run(ops::addDevice(*store.current(), store.ids(), t, "module:saturator", DeviceKind::AudioEffect)).devices.at(0);
  const DeviceId abc[3] = {a, b, c};
  const DeviceId outer = run(ops::groupInCircuit(store.current(), store.ids(), library(), abc)).devices.at(0);
  requireRoundTrip(store);
  const Snapshot before = store.current();
  // The middle block of the series, then the first (the group's In terminal feeds it), then the last (into Out).
  for (const DeviceId pick : {b, a, c}) {
    INFO("grouping block " << pick.value);
    const DeviceId inner = run(ops::groupInCircuit(store.current(), store.ids(), library(), std::span<const DeviceId>(&pick, 1))).devices.at(0);
    CHECK(findDevice(*store.current(), inner).device->group == outer);
    CHECK(findDevice(*store.current(), pick).device->group == inner);
    requireRoundTrip(store);  // was: "$.wires[…].chain: a chain link joins a group's terminals and its members …"
    (void)run(ops::ungroupInCircuit(store.current(), store.ids(), library(), inner));
    CHECK(*store.current() == *before);
    requireRoundTrip(store);
  }
  // Two blocks of the series together: one stretch, one link in and one out.
  const DeviceId ab[2] = {a, b};
  const DeviceId inner = run(ops::groupInCircuit(store.current(), store.ids(), library(), ab)).devices.at(0);
  requireRoundTrip(store);
  (void)run(ops::ungroupInCircuit(store.current(), store.ids(), library(), inner));
  CHECK(*store.current() == *before);
  // Two blocks that are not one stretch (a and c, b between them): two links in, refused with the reason.
  const DeviceId ac[2] = {a, c};
  const auto refused = ops::groupInCircuit(store.current(), store.ids(), library(), ac);
  REQUIRE_FALSE(refused.ok());
  CHECK(refused.error().message.find("several links") != std::string::npos);
}

TEST_CASE("SW.B2 fuzz: edit -> undo -> redo -> save -> load over an empty project (short)") {
  fuzzEmpty(1, 300);
}

TEST_CASE("SW.B2 fuzz: edit -> undo -> redo -> save -> load over an empty project, several seeds" * doctest::test_suite("slow")) {
  if (const char* one = std::getenv("PQ_FUZZ_SEED")) {  // PQ_FUZZ_SEED=n: only that seed, saved after every step
    fuzzEmpty(std::strtoull(one, nullptr, 10), 1500, 1);
    return;
  }
  for (const uint64_t seed : {2ull, 3ull, 4ull, 5ull}) fuzzEmpty(seed, 1500);
  // PQ_FUZZ_EXTRA=n: n more seeds (a hunt, not the regular run).
  if (const char* extra = std::getenv("PQ_FUZZ_EXTRA"))
    for (uint64_t seed = 1000, n = std::strtoull(extra, nullptr, 10); seed < 1000 + n; ++seed) fuzzEmpty(seed, 1500);
}

TEST_CASE("SW.B2 fuzz: edit -> undo -> redo -> save -> load over each of the user's projects" * doctest::test_suite("slow")) {
  const std::vector<std::string> dirs = pq::test::userProjectDirs();
  if (dirs.empty()) {
    MESSAGE("no user projects (bug_reports/*/project.pqd): skipped");
    return;
  }
  uint32_t fuzzed = 0, unloadable = 0;
  uint64_t seed = 100;
  for (const std::string& dir : dirs) {
    INFO("project " << dir);
    auto loaded = loadProject(dir);
    if (!loaded.ok()) {  // an older format (no compatibility, CLAUDE.md rule 6): not this test's subject
      ++unloadable;
      continue;
    }
    DocumentStore store(loaded->project);
    store.view() = loaded->view;
    Fuzzer f(++seed, store, 20, 64);
    f.go(120);
    ++fuzzed;
  }
  MESSAGE(fuzzed << " user projects fuzzed, " << unloadable << " not loadable (an older format: schema < 23 or keys since removed)");
  CHECK(fuzzed > 0);
}
