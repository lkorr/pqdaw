// Instrument groups (IG.1-2): pq/document/instrument_groups.h.
#include "pq/document/instrument_groups.h"

#include <algorithm>
#include <functional>
#include <string>
#include <unordered_set>

#include "pq/document/commands.h"
#include "pq/document/devices.h"
#include "pq/document/main_path.h"
#include "pq/document/meta.h"
#include "pq/document/modules_effects.h"
#include "pq/document/note_devices.h"
#include "pq/document/racks.h"
#include "pq/meta/registry.h"
#include "pq/document/edit_core.h"

namespace pq::doc {

namespace {

bool midiTrack(const Project& p, TrackId t) {
  const Track* x = findTrackPtr(p, t);
  return x != nullptr && x->kind == TrackKind::Midi;
}

// A notes cable (a MIDI track's own signal, port "") into block `d`'s main input.
bool feedsNotes(const Project& p, const Wire& w, const Device& d) {
  if (!w.fromNoteSource() || !w.port.empty() || w.toMixer() || w.to != d.id) return false;
  if (!(w.param.empty() || (isGroupDevice(d) && w.param == "x"))) return false;
  return midiTrack(p, w.noteSource);
}

// A notes cable into an input of meta module `d` that reads the note (its Hz, phase or gate).
bool readsNotes(const Project& p, const Wire& w, const Device& d) {
  if (!w.fromNoteSource() || !w.port.empty() || w.toMixer() || w.to != d.id || !isMetaDevice(d) || !midiTrack(p, w.noteSource))
    return false;
  const meta::Type* t = meta::findType(metaDeviceType(d));
  if (t == nullptr) return false;
  const int32_t i = w.param.empty() ? metaChainInput(d, *t) : t->inputIndex(w.param);
  return i >= 0 && t->inputs[static_cast<size_t>(i)].reads != meta::Reads::Signal;
}

}  // namespace

bool playsWholeNotes(const std::vector<DevicePtr>& list, DeviceId g) {
  for (const Device* m : groupMembersDeep(list, g)) {
    if (m->kind == DeviceKind::Instrument) return true;
    if (const meta::Type* t = isMetaDevice(*m) ? meta::findType(metaDeviceType(*m)) : nullptr)
      for (const auto& in : t->inputs)
        if (in.reads == meta::Reads::Gate) return true;
  }
  return false;
}

bool instrumentByContent(const std::vector<DevicePtr>& list, const Device& d) {
  if (d.kind == DeviceKind::Instrument) return true;
  if (!isGroupDevice(d)) return false;
  if (d.module == kDefaultInstrumentKey) return true;
  if (const ModuleInfo* m = d.module.empty() ? nullptr : findModule(d.module)) return m->instrument;
  return playsWholeNotes(list, d.id);
}

namespace {
// What the circuit of group `g` makes of its In: read as a pitch, a phase or a gate; read as a signal (it gets through to
// the Out, or into an input that takes one). Followed through nested groups and atom blocks (sums and products on the way
// to an oscillator); a cable into a knob says neither.
struct InReads {
  bool notes = false, signal = false;
};
InReads inReads(const Project& p, const Track& t, DeviceId g) {
  InReads out;
  std::vector<std::pair<DeviceId, bool>> seen{{g, true}};  // (block, its In terminal: else its outputs)
  const auto follow = [&](DeviceId d, bool in) {
    if (std::find(seen.begin(), seen.end(), std::pair{d, in}) == seen.end()) seen.emplace_back(d, in);
  };
  for (size_t k = 0; k < seen.size(); ++k) {
    const auto [from, in] = seen[k];
    for (const Wire& w : wiresOf(p)) {
      if (w.fromNoteSource() || w.from != from || (w.port == kGroupInPort) != in) continue;
      const int32_t i = w.toMixer() ? -1 : t.deviceIndex(w.to);
      const Device* to = i >= 0 ? t.devices[static_cast<size_t>(i)].get() : nullptr;
      if (to == nullptr || (w.param == kGroupOutPort && to->id == g)) {
        out.signal = true;
      } else if (w.param == kGroupOutPort) {
        follow(to->id, false);
      } else if (isGroupDevice(*to)) {
        if (w.param.empty() || w.param == "x") follow(to->id, true);
      } else if (const meta::Type* ty = isMetaDevice(*to) ? meta::findType(metaDeviceType(*to)) : nullptr) {
        const int32_t input = w.param.empty() ? metaChainInput(*to, *ty) : ty->inputIndex(w.param);
        if (input >= 0) (ty->inputs[static_cast<size_t>(input)].reads == meta::Reads::Signal ? out.signal : out.notes) = true;
      } else if (to->kind == DeviceKind::Instrument || to->patch == "atom:phasor") {
        out.notes = true;
      } else if (isAtomDevice(*to)) {
        follow(to->id, false);
      }
    }
  }
  return out;
}
}  // namespace

bool playsBehind(const Project& p, const Track& t, const Device& d) {
  if (!instrumentByContent(t.devices, d)) return false;
  if (!isGroupDevice(d) || !d.module.empty()) return true;
  const InReads r = inReads(p, t, d.id);
  return r.notes || !r.signal;
}

bool keepsNotes(const Project& p, const Track& t, const Device& d) {
  if (instrumentByContent(t.devices, d)) return true;
  // An Instrument Rack's chain that waits for its instrument: it holds a chain mixer, and nothing reads its In (an Audio
  // Effect Rack's reads it).
  if (!isGroupDevice(d) || std::none_of(t.devices.begin(), t.devices.end(), [&](const DevicePtr& m) {
        return m->group == d.id && rackRole(*m) == RackRole::Mixer;
      }))
    return false;
  const WireList& ws = wiresOf(p);
  return std::none_of(ws.begin(), ws.end(), [&](const Wire& w) { return w.from == d.id && w.port == kGroupInPort; });
}

std::vector<Wire> notesPastOff(const Project& p, const WireList& cables) {
  std::vector<Wire> out;
  std::vector<std::pair<uint32_t, const Device*>> off;  // the switched-off blocks, by id
  forEachDevice(p, [&](const Device& d, const Track&) {
    if (!d.active && !isNoteDevice(d)) off.emplace_back(d.id.value, &d);
  });
  if (off.empty()) return out;
  std::sort(off.begin(), off.end());
  const auto offBlock = [&](DeviceId id) -> const Device* {
    const auto it = std::lower_bound(off.begin(), off.end(), std::pair<uint32_t, const Device*>{id.value, nullptr});
    return it != off.end() && it->first == id.value ? it->second : nullptr;
  };
  const auto intoMain = [](const Wire& w) { return !w.toMixer() && (w.param.empty() || w.param == "x"); };
  const auto outOfMain = [](const Wire& w) { return !w.fromNoteSource() && (w.port.empty() || w.port == "y"); };
  // The cables in question, and the blocks at their ends in one walk (findDevice for each walks the whole project).
  std::vector<const Wire*> behind;
  std::unordered_map<uint32_t, DeviceLoc> ends;
  for (const Wire& w : cables)
    if (outOfMain(w) && intoMain(w) && offBlock(w.from) != nullptr) {
      behind.push_back(&w);
      ends.try_emplace(w.to.value);
    }
  if (behind.empty()) return out;
  forEachDevice(p, [&](const Device& d, const Track& t) {
    if (const auto it = ends.find(d.id.value); it != ends.end() && it->second.device == nullptr) it->second = DeviceLoc{&t, &d, 0};
  });
  // The cables into main inputs by the block they end at, each block's in their order: made for the first instrument behind one.
  std::vector<std::pair<uint32_t, const Wire*>> into;
  // The cable that brings whole notes into `d`: from a MIDI track, from the In of a group they reach, or into the switched-off
  // block before it.
  std::vector<DeviceId> asked;  // the blocks this search has been to: none gave notes (each once: loops, and ways that meet again)
  std::function<const Wire*(DeviceId)> notesInto = [&](DeviceId d) -> const Wire* {
    if (std::find(asked.begin(), asked.end(), d) != asked.end()) return nullptr;
    asked.push_back(d);
    auto at = std::lower_bound(into.begin(), into.end(), d.value, [](const auto& a, uint32_t id) { return a.first < id; });
    for (; at != into.end() && at->first == d.value; ++at) {
      const Wire& w = *at->second;
      if (w.fromNoteSource()) {
        if (w.port.empty() && midiTrack(p, w.noteSource)) return &w;
      } else if (w.port == kGroupInPort) {
        if (notesInto(w.from) != nullptr) return &w;
      } else if (outOfMain(w) && offBlock(w.from) != nullptr) {
        if (const Wire* x = notesInto(w.from)) return x;
      }
    }
    return nullptr;
  };
  for (const Wire* cable : behind) {
    const Wire& w = *cable;
    const DeviceLoc& to = ends.find(w.to.value)->second;
    if (to.device == nullptr || !to.device->active || !playsBehind(p, *to.track, *to.device)) continue;
    if (into.empty()) {  // (`w` itself is one)
      for (const Wire& x : cables)
        if (intoMain(x)) into.emplace_back(x.to.value, &x);
      std::stable_sort(into.begin(), into.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    }
    asked.clear();
    const Wire* notes = notesInto(w.from);
    if (notes == nullptr) continue;
    Wire x = w;
    x.from = notes->from;
    x.noteSource = notes->noteSource;
    x.port = notes->port;
    out.push_back(std::move(x));
  }
  return out;
}

const Wire& pastOff(const std::vector<Wire>& past, const Wire& w) noexcept {
  const auto it = std::lower_bound(past.begin(), past.end(), w.id, [](const Wire& a, WireId id) { return a.id < id; });
  return it != past.end() && it->id == w.id ? *it : w;
}

const VoiceContext* VoiceContexts::blockOf(DeviceId d) const noexcept {
  const auto it = byBlock.find(d.value);
  return it != byBlock.end() ? &list[it->second] : nullptr;
}
const VoiceContext* VoiceContexts::memberOf(DeviceId d) const noexcept {
  const auto it = byMember.find(d.value);
  return it != byMember.end() ? &list[it->second] : nullptr;
}
const VoiceContext* VoiceContexts::of(DeviceId d) const noexcept {
  if (const VoiceContext* c = memberOf(d)) return c;
  return blockOf(d);
}

namespace {
thread_local uint64_t contextWalks = 0;  // voiceContextWalks()
}  // namespace

uint64_t voiceContextWalks() noexcept { return contextWalks; }

VoiceContexts voiceContexts(const Project& p) {
  ++contextWalks;
  VoiceContexts out;
  bool any = false;
  forEachTrack(p, [&](const Track& t, const Track*) {
    for (const DevicePtr& d : t.devices) any = any || isGroupDevice(*d);
  });
  if (!any) return out;
  std::unordered_map<uint32_t, std::vector<const Wire*>> feeds;  // block id → notes cables into it (id order)
  // AP.2 (note_devices.h): through the note devices — the cable out of an arpeggiator is the notes cable it continues.
  const NoteDissolve notes = dissolveNoteDevices(p);
  static const WireList kNone;
  const WireList& cables = !notes.any ? wiresOf(p) : notes.wires != nullptr ? *notes.wires : kNone;
  const std::vector<Wire> past = notesPastOff(p, cables);  // (what a switched-off block lets through to an instrument)
  for (const Wire& c : cables)
    if (const Wire& w = pastOff(past, c); w.fromNoteSource() && w.port.empty() && !w.toMixer() && w.to.valid()) feeds[w.to.value].push_back(&w);
  const MainLinks links(p);
  std::unordered_set<uint32_t> signalFed;  // blocks another block's cable reaches at their main input
  std::unordered_set<uint32_t> inRead;     // groups whose In something inside reads
  if (!feeds.empty())
    for (const Wire& w : cables)
      if (w.from.valid() && !w.fromNoteSource() && w.port == kGroupInPort) inRead.insert(w.from.value);
  if (!feeds.empty())
    for (const Wire& c : cables)
      if (const Wire& w = pastOff(past, c); !w.fromNoteSource() && w.to.valid() && !w.toMixer() && (w.param.empty() || w.param == "x")) signalFed.insert(w.to.value);
  // AQ.6: a track's devices by index: each one's group, and each group's members in list order (it was a walk over the
  // whole track per device and level: 5 million steps a call on a track of 2,500 devices, several calls a Device view sync).
  std::unordered_map<uint32_t, int32_t> indexOf;
  std::vector<int32_t> parent, child, next;
  auto index = [&](const Track& t) {
    const auto n = static_cast<int32_t>(t.devices.size());
    indexOf.clear();
    indexOf.reserve(t.devices.size());
    for (int32_t i = 0; i < n; ++i) indexOf.emplace(t.devices[static_cast<size_t>(i)]->id.value, i);
    parent.assign(t.devices.size(), -1);
    child.assign(t.devices.size(), -1);
    next.assign(t.devices.size(), -1);
    for (int32_t i = n; i-- > 0;) {
      const DeviceId g = t.devices[static_cast<size_t>(i)]->group;
      const auto it = g.valid() ? indexOf.find(g.value) : indexOf.end();
      if (it == indexOf.end() || it->second == i) continue;
      const auto k = static_cast<size_t>(i), p1 = static_cast<size_t>(it->second);
      parent[k] = it->second;
      next[k] = child[p1];
      child[p1] = i;
    }
  };
  std::vector<std::pair<int32_t, uint32_t>> walk;
  // The context of block `d` (device `at` of track `t`) whose main path head is `head`, or false.
  auto contextFor = [&](const Track& t, int32_t at, const Device& d, const Device* head, bool onPath, VoiceContext& c) {
    const Wire* cross = nullptr;
    const Wire* own = nullptr;
    if (const auto it = feeds.find(d.id.value); it != feeds.end())
      for (const Wire* w : it->second) {
        if (!feedsNotes(p, *w, d)) continue;
        if (w->noteSource != t.id) {
          if (cross == nullptr) cross = w;
        } else if (own == nullptr) {
          own = w;
        }
      }
    c.block = &d;
    c.home = &t;
    c.onPath = onPath;
    if (cross != nullptr) {
      c.source = cross->noteSource;
      c.feed = cross->id;
      return true;
    }
    if (t.kind == TrackKind::Midi && head == &d) {
      c.source = t.id;
      return true;
    }
    if (own != nullptr) {
      c.source = t.id;
      c.feed = own->id;
      return true;
    }
    // BR22.C: its content reads the notes: a notes cable across its edge into a member (instrument_groups.h).
    if (feeds.empty() || onPath || signalFed.count(d.id.value) != 0) return false;
    walk.clear();  // its members at any depth (kMaxGroupDepth, as DeviceIndex::contains; the order does not matter here)
    if (const int32_t c0 = child[static_cast<size_t>(at)]; c0 >= 0) walk.emplace_back(c0, 1u);
    while (!walk.empty()) {
      const auto [i, depth] = walk.back();
      walk.pop_back();
      if (next[static_cast<size_t>(i)] >= 0) walk.emplace_back(next[static_cast<size_t>(i)], depth);
      if (child[static_cast<size_t>(i)] >= 0 && depth < kMaxGroupDepth) walk.emplace_back(child[static_cast<size_t>(i)], depth + 1);
      const Device* m = t.devices[static_cast<size_t>(i)].get();
      if (!m->active) continue;
      const auto it = feeds.find(m->id.value);
      if (it == feeds.end() || (isGroupDevice(*m) && (inRead.count(m->id.value) == 0 || playsWholeNotes(t.devices, m->id)))) continue;
      for (const Wire* w : it->second) {
        if (isGroupDevice(*m) ? !feedsNotes(p, *w, *m) : !readsNotes(p, *w, *m)) continue;
        const Wire*& slot = w->noteSource != t.id ? cross : own;
        if (slot == nullptr || w->id < slot->id) slot = w;
      }
    }
    const Wire* in = cross != nullptr ? cross : own;
    if (in == nullptr) return false;
    c.source = in->noteSource;
    c.feed = in->id;
    return true;
  };
  forEachTrack(p, [&](const Track& t, const Track*) {
    const MainPath path = mainPath(t, links);
    const Device* head = nullptr;
    if (t.kind == TrackKind::Midi) {
      bool kept = false;  // a switched-off instrument came first: the notes go on to another instrument only
      for (const Device* b : path.blocks) {
        if (isNoteDevice(*b)) continue;  // AP.2: the notes link's stages pass the notes on
        if (b->active) {
          if (!kept || playsBehind(p, t, *b)) head = b;
          break;
        }
        kept = kept || keepsNotes(p, t, *b);
      }
    }
    // GU.2 (docs/plans/GU.md "Nesting and instrument
    // groups"): only the OUTERMOST group fed notes is an instrument — a group inside one is a plain member that runs
    // per note because its parent does (it never voices again); a group fed notes inside a plain group is one. Outer
    // groups first (by depth), so a group's ancestors are decided before it.
    if (std::none_of(t.devices.begin(), t.devices.end(), [](const DevicePtr& d) { return isGroupDevice(*d) && d->active; })) return;
    index(t);
    std::vector<std::pair<uint32_t, int32_t>> byDepth;
    for (int32_t i = 0; i < static_cast<int32_t>(t.devices.size()); ++i) {
      const Device& d = *t.devices[static_cast<size_t>(i)];
      if (!isGroupDevice(d) || !d.active) continue;  // (a switched-off group plays nothing)
      uint32_t depth = 0;
      bool off = false;  // GU.11: inside a switched-off group: nothing of it plays either
      for (int32_t at = parent[static_cast<size_t>(i)]; at >= 0 && depth < kMaxGroupDepth; at = parent[static_cast<size_t>(at)], ++depth)
        off = off || !t.devices[static_cast<size_t>(at)]->active;
      if (!off) byDepth.emplace_back(depth, i);
    }
    std::stable_sort(byDepth.begin(), byDepth.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    // The instrument group device `i` sits in at any depth (its outermost such group), or kNone.
    std::vector<uint32_t> contextOf(t.devices.size(), UINT32_MAX);  // (of the blocks that are one)
    auto contextAbove = [&](int32_t i) -> uint32_t {
      uint32_t found = UINT32_MAX, step = 0;
      for (int32_t at = parent[static_cast<size_t>(i)]; at >= 0 && step < kMaxGroupDepth; at = parent[static_cast<size_t>(at)], ++step)
        if (contextOf[static_cast<size_t>(at)] != UINT32_MAX) found = contextOf[static_cast<size_t>(at)];
      return found;
    };
    bool found = false;
    for (const auto& [depth, i] : byDepth) {
      if (depth > 0 && contextAbove(i) != UINT32_MAX) continue;  // inside an instrument group: a plain member
      const Device& d = *t.devices[static_cast<size_t>(i)];
      VoiceContext c;
      if (!contextFor(t, i, d, head, path.contains(d.id), c)) continue;
      contextOf[static_cast<size_t>(i)] = static_cast<uint32_t>(out.list.size());
      out.byBlock.emplace(d.id.value, static_cast<uint32_t>(out.list.size()));
      out.list.push_back(c);
      found = true;
    }
    if (found)
      for (int32_t i = 0; i < static_cast<int32_t>(t.devices.size()); ++i)
        if (const uint32_t ctx = contextAbove(i); ctx != UINT32_MAX)
          out.byMember.emplace(t.devices[static_cast<size_t>(i)]->id.value, ctx);  // GU.2: a member at any depth runs in its outermost instrument group
  });
  return out;
}

std::vector<DeviceId> notesMayReach(const Project& p, const Track& t) {
  std::vector<DeviceId> out;
  std::unordered_map<uint32_t, const Device*> byId;
  byId.reserve(t.devices.size());
  for (const DevicePtr& d : t.devices) byId.emplace(d->id.value, d.get());
  for (const Wire& w : wiresOf(p)) {
    if (w.toMixer() || !w.to.valid() || byId.count(w.to.value) == 0) continue;
    if (w.fromNoteSource()) {
      if (w.port.empty() && midiTrack(p, w.noteSource)) out.push_back(w.to);
    } else if (w.from.valid()) {
      const auto it = byId.find(w.from.value);
      const Device* from = it != byId.end() ? it->second : findDevice(p, w.from).device;
      if (from == nullptr || !from->active || isNoteDevice(*from)) out.push_back(w.to);
    }
  }
  return out;
}

bool isInstrumentGroup(const Project& p, DeviceId d) {
  return voiceContexts(p).blockOf(d) != nullptr;
}

// ---- Migration 17 → 18 ----------------------------------------------------------------------------------------------

namespace {

// What the migration does to one track: new groups (each at a place in the list) and members joining groups.
struct TrackPlan {
  struct NewGroup {
    DevicePtr group;
    uint32_t index = kAppend;
  };
  std::vector<NewGroup> groups;
  std::vector<std::pair<DeviceId, DeviceId>> join;  // (device, its group)
};

std::string firstOutput(const Device& d) {
  const meta::Type* t = isMetaDevice(d) ? meta::findType(metaDeviceType(d)) : nullptr;
  return t != nullptr && !t->outputs.empty() ? std::string(t->outputs.front().name) : std::string();
}

Wire makeWire(WireId id) {
  Wire w;
  w.id = id;
  w.law = WireLaw::Raw;
  return w;
}

void rebuild(std::vector<TrackPtr>& list, const std::unordered_map<uint32_t, TrackPlan>& plans) {
  for (TrackPtr& tp : list) {
    std::vector<TrackPtr> children = tp->children;
    rebuild(children, plans);
    const auto it = plans.find(tp->id.value);
    if (it == plans.end() && children == tp->children) continue;
    Track t = *tp;
    t.children = std::move(children);
    if (it != plans.end()) {
      const TrackPlan& pl = it->second;
      for (DevicePtr& d : t.devices)
        for (const auto& [dev, group] : pl.join)
          if (d->id == dev) {
            auto c = std::make_shared<Device>(*d);
            c->group = group;
            d = std::move(c);
          }
      // Later places first, so earlier indices stay put (a group at a block's index goes before that block).
      std::vector<TrackPlan::NewGroup> gs = pl.groups;
      std::stable_sort(gs.begin(), gs.end(), [](const auto& a, const auto& b) { return a.index > b.index; });
      for (const auto& g : gs) {
        const size_t at = std::min<size_t>(g.index, t.devices.size());
        t.devices.insert(t.devices.begin() + static_cast<std::ptrdiff_t>(at), g.group);
      }
    }
    tp = std::make_shared<const Track>(std::move(t));
  }
}

}  // namespace

bool migrateToInstrumentGroups(Project& p, IdSource* given) {
  IdSource own;
  own.reserveThrough(maxEntityId(p));
  IdSource& ids = given != nullptr ? *given : own;
  WireVec wires = wiresOf(p).vec();
  std::vector<WireId> removed;
  std::unordered_map<uint32_t, TrackPlan> plans;  // by track id
  std::unordered_set<uint32_t> placed;            // devices given a context here
  const MainLinks links(p);
  auto wireAt = [&](WireId id) -> Wire* {
    for (Wire& w : wires)
      if (w.id == id) return &w;
    return nullptr;
  };
  auto isMetaOff = [&](const Device& d, const MainPath& path) {
    return isMetaDevice(d) && d.active && !d.group.valid() && !path.contains(d.id) && meta::findType(metaDeviceType(d)) != nullptr;
  };
  auto newGroup = [&](TrackPlan& pl, uint32_t index) {
    const DeviceId g = ids.device();
    pl.groups.push_back({makeGroup(g), index});
    return g;
  };
  // Pass 1: each MIDI track's own voices.
  forEachTrack(p, [&](const Track& t, const Track*) {
    if (t.kind != TrackKind::Midi) return;
    const MainPath path = mainPath(t, links);
    const std::vector<ChainStage> stages = trackStages(p, t, path);
    auto stageOf = [&](const Device* d) -> const ChainStage* {
      for (const ChainStage& s : stages)
        if (s.device == d) return &s;
      return nullptr;
    };
    size_t h = path.blocks.size();
    for (size_t i = 0; i < path.blocks.size(); ++i)
      if (path.blocks[i]->active) {
        h = i;
        break;
      }
    const Device* head = h < path.blocks.size() ? path.blocks[h] : nullptr;
    std::vector<const Device*> series;
    DeviceId existing;
    if (head != nullptr) {
      if (isGroupDevice(*head)) {
        existing = head->id;
      } else if (isMetaDevice(*head)) {
        const ChainStage* s = stageOf(head);
        if (s != nullptr && s->in == ChainSignal::Notes) {
          series.push_back(head);
          std::vector<const Device*> pending;  // switched-off blocks between run stages (they pass the voices on)
          for (size_t i = h + 1; i < path.blocks.size(); ++i) {
            const Device* b = path.blocks[i];
            if (!b->active) {
              pending.push_back(b);
              continue;
            }
            const ChainStage* bs = stageOf(b);
            if (!isMetaDevice(*b) || bs == nullptr || bs->in != ChainSignal::Voices) break;
            series.insert(series.end(), pending.begin(), pending.end());
            pending.clear();
            series.push_back(b);
          }
        }
      }
    }
    // Did the track play voices before (its head took the notes, or a notes cable from its source played one of its
    // blocks)?
    bool voiced = !series.empty() || existing.valid();
    for (const Wire& w : wiresOf(p))
      if (w.fromNoteSource() && w.noteSource == t.id && w.port.empty() && !w.toMixer() && t.deviceIndex(w.to) >= 0)
        voiced = true;
    if (!voiced) return;
    // The per-voice set V: the head's series (or the existing group's members) and, by closure, the off-path meta
    // modules that ran per voice — a per-voice signal reached them (a notes cable or note output of this track, a wire
    // from V) or they fed only V (a free-running source the compiler made per voice).
    std::unordered_set<uint32_t> v;
    for (const Device* d : series) v.insert(d->id.value);
    if (existing.valid())
      for (const DevicePtr& d : t.devices)
        if (d->group == existing) v.insert(d->id.value);
    std::vector<DeviceId> join;
    for (bool changed = true; changed;) {
      changed = false;
      for (const DevicePtr& dp : t.devices) {
        const Device& d = *dp;
        if (v.count(d.id.value) != 0 || !isMetaOff(d, path)) continue;
        bool in = false, outAny = false, outAll = true;
        for (const Wire& w : wiresOf(p)) {
          if (w.to == d.id && !w.toMixer() && (w.fromNoteSource() ? w.noteSource == t.id : v.count(w.from.value) != 0)) in = true;
          if (!w.fromNoteSource() && w.from == d.id) {
            outAny = true;
            if (w.toMixer() || v.count(w.to.value) == 0) outAll = false;
          }
        }
        if (in || (outAny && outAll)) {
          v.insert(d.id.value);
          join.push_back(d.id);
          changed = true;
        }
      }
    }
    if (series.empty() && !existing.valid() && join.empty()) return;
    TrackPlan& plan = plans[t.id.value];
    const DeviceId g =
        existing.valid() ? existing
                         : newGroup(plan, series.empty() ? kAppend
                                                         : static_cast<uint32_t>(std::max<int32_t>(t.deviceIndex(series.front()->id), 0) + 1));
    for (const Device* d : series) plan.join.emplace_back(d->id, g);
    for (const DeviceId d : join) plan.join.emplace_back(d, g);
    if (!series.empty()) {
      // The group takes the series' place on the path: the link into its first block enters the group, the link out of
      // its last leaves the group (their ids kept); the links between them go.
      const size_t k1 = h + series.size() - 1;
      if (Wire* in = wireAt(path.links[h])) {
        in->to = g;
        in->param = std::string(kMainPort);
      }
      for (size_t k = h + 1; k <= k1 && k < path.links.size(); ++k) removed.push_back(path.links[k]);
      if (k1 + 1 < path.links.size())
        if (Wire* out = wireAt(path.links[k1 + 1])) {
          out->from = g;
          out->port = std::string(kMainPort);
        }
      // The series as chain links (groupInCircuit's rule): In → the first's chain input … → the last's output → Out.
      DeviceId at = g;
      std::string port(kGroupInPort);
      for (const Device* d : series) {
        std::string in, out;
        const meta::Type* ty = meta::findType(metaDeviceType(*d));
        const int32_t ci = ty != nullptr ? metaChainInput(*d, *ty) : -1;
        const bool plugged = ci >= 0;
        if (plugged) in = std::string(ty->inputs[static_cast<size_t>(ci)].name);
        out = firstOutput(*d);
        if (plugged) {
          Wire w = makeWire(ids.wire());
          w.from = at;
          w.port = port;
          w.to = d->id;
          w.param = in;
          w.chain = true;
          wires.push_back(w);
        }
        at = d->id;
        port = out;
      }
      Wire w = makeWire(ids.wire());
      w.from = at;
      w.port = port;
      w.to = g;
      w.param = std::string(kGroupOutPort);
      w.chain = true;
      wires.push_back(w);
    } else if (!existing.valid()) {
      Wire w = makeWire(ids.wire());  // a group off the path: the track's notes into it
      w.noteSource = t.id;
      w.to = g;
      wires.push_back(w);
    }
    for (const Device* d : series) placed.insert(d->id.value);
    for (const DeviceId d : join) placed.insert(d.value);
  });
  // Pass 2: off-path meta modules another MIDI track's notes played (TX.cross-track's guests): a group each, fed by
  // that source.
  forEachTrack(p, [&](const Track& t, const Track*) {
    const MainPath path = mainPath(t, links);
    for (const DevicePtr& dp : t.devices) {
      const Device& d = *dp;
      if (placed.count(d.id.value) != 0 || !isMetaOff(d, path)) continue;
      const meta::Type* ty = meta::findType(metaDeviceType(d));
      TrackId src;
      for (const Wire& w : wiresOf(p))
        if (w.fromNoteSource() && w.port.empty() && w.to == d.id && w.noteSource != t.id && midiTrack(p, w.noteSource) &&
            ty->inputIndex(w.param) >= 0) {
          src = w.noteSource;
          break;
        }
      if (!src.valid()) continue;
      TrackPlan& plan = plans[t.id.value];
      const DeviceId g = newGroup(plan, kAppend);
      plan.join.emplace_back(d.id, g);
      Wire w = makeWire(ids.wire());
      w.noteSource = src;
      w.to = g;
      wires.push_back(w);
      placed.insert(d.id.value);
    }
  });
  if (plans.empty()) return false;
  std::sort(removed.begin(), removed.end());
  std::erase_if(wires, [&](const Wire& w) { return std::binary_search(removed.begin(), removed.end(), w.id); });
  std::sort(wires.begin(), wires.end(), [](const Wire& a, const Wire& b) { return a.id < b.id; });
  rebuild(p.tracks, plans);
  rebuild(p.returns, plans);
  if (p.master) {
    std::vector<TrackPtr> m{p.master};
    rebuild(m, plans);
    p.master = m.front();
  }
  p.wires = wires.empty() ? nullptr : std::make_shared<const WireList>(std::move(wires));
  return true;
}

}  // namespace pq::doc

namespace pq::doc::ops {

EditResult wrapInstrumentGroups(const Project& before, IdSource& ids) {
  Project wrapped = before;
  Edit e;
  Batch b{"Make Instrument Groups", {}};
  if (migrateToInstrumentGroups(wrapped, &ids)) {
    forEachTrack(wrapped, [&](const Track& t, const Track*) {
      const Track* old = findTrackPtr(before, t.id);
      for (uint32_t i = 0; i < t.devices.size(); ++i)
        if (old->deviceIndex(t.devices[i]->id) < 0) {
          b.commands.push_back(AddDevice{t.id, t.devices[i], i});
          e.devices.push_back(t.devices[i]->id);
        }
    });
    for (const Wire& w : wiresOf(before))
      if (const Wire* n = findWire(wrapped, w.id); n == nullptr || !(*n == w)) b.commands.push_back(RemoveWire{w.id});
    forEachTrack(wrapped, [&](const Track& t, const Track*) {
      for (const DevicePtr& d : t.devices)
        if (const DeviceLoc l = findDevice(before, d->id); l.device != nullptr && l.device->group != d->group)
          b.commands.push_back(SetDeviceGroup{d->id, d->group});
    });
    for (const Wire& w : wiresOf(wrapped))
      if (const Wire* o = findWire(before, w.id); o == nullptr || !(*o == w)) {
        b.commands.push_back(AddWire{w});
        e.wires.push_back(w.id);
      }
  }
  e.command = Command{std::move(b)};
  return e;
}

}  // namespace pq::doc::ops
