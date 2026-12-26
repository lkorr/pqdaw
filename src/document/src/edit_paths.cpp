// TX.all-free (SPEC §15 2026-11-03 "everything is free; the chain is just cables"): the main path's edit builders —
// wire a track in series, insert a block on its path, move it along / off / onto it, dissolve, splice into a wire.
// pq/document/edit_ops.h "The main path"; pq/document/main_path.h.
#include <algorithm>

#include "edit_common.h"
#include "edit_paths.h"
#include "pq/document/instrument_groups.h"
#include "pq/document/meta.h"
#include "pq/document/note_devices.h"
#include "pq/document/racks.h"
#include "pq/document/main_path.h"
#include "pq/document/wire_depth.h"
#include "pq/document/wire_types.h"
#include "pq/document/edit_devices.h"
#include "pq/meta/registry.h"

namespace pq::doc::ops {

using namespace detail;

namespace {
bool carriesNotes(const Project& p, const Wire& w, uint32_t depth = 0);  // (below, with the other questions about cables)
bool readsSignal(const Project& p, const DeviceLibrary* lib, const Device& d, std::string_view param);
}

namespace detail {

Steps::Steps(const Project& p) : snap_(std::make_shared<const Project>(p)), settled_(snap_) {}

Status Steps::take(std::span<const Command> steps) {
  if (refused_) return *refused_;
  auto next = doc::detail::applyUnfinished(snap_, steps, changes_);
  if (!next) {
    // Several at once are checked as a whole only after the last (a frozen track): refused, they are taken one by one, for
    // the refusal the first bad one meets ("Frozen: unfreeze to edit", not what a later one runs into).
    if (steps.size() > 1)
      for (const Command& c : steps) PQ_DOC_TRY(take(std::span<const Command>(&c, 1)));
    return std::move(next).error();
  }
  pending_ = pending_ || *next != snap_;
  snap_ = std::move(*next);
  commands.insert(commands.end(), steps.begin(), steps.end());
  return ok();
}

void Steps::settle() const {
  pending_ = false;
  if (auto next = doc::detail::finishSteps(settled_, snap_, changes_)) snap_ = std::move(*next);
  else refused_ = std::move(next).error();
  settled_ = snap_;
  changes_ = {};
}

Status Steps::add(const Command& c) { return take(std::span<const Command>(&c, 1)); }

Status Steps::add(const EditResult& e) {
  if (!e) return e.error();
  return addAll(e->batch().commands);
}

Status Steps::addAll(std::span<const Command> steps) { return steps.empty() ? ok() : take(steps); }

Status Steps::addBlocks(TrackId track, const BlockSet& set) {
  std::vector<Command> steps;
  steps.reserve(set.devices.size() + set.wires.size() + set.lanes.size());
  for (const DevicePtr& d : set.devices) steps.push_back(AddDevice{track, d, kAppend});
  for (const Wire& w : set.wires) steps.push_back(AddWire{w});
  for (const LanePtr& l : set.lanes) steps.push_back(AddAutomationLane{track, l});
  return addAll(steps);
}

Status Steps::removeAll(std::span<const DeviceId> devices) {
  std::vector<Command> steps;
  steps.reserve(devices.size());
  for (const DeviceId d : devices) steps.push_back(RemoveDevice{d});
  return addAll(steps);
}

Wire mainLink(IdSource& ids, const End& from, const End& to) {
  Wire w;
  w.id = ids.wire();
  w.from = from.device;
  w.noteSource = from.device.valid() ? TrackId{} : from.track;
  w.port = std::string(kMainPort);
  w.to = to.device;
  w.mixer = to.device.valid() ? TrackId{} : to.track;
  w.param = std::string(kMainPort);
  return w;
}

End endFrom(const Wire& w) { return w.fromNoteSource() ? End{{}, w.noteSource} : End{w.from, {}}; }
End endTo(const Wire& w) { return w.toMixer() ? End{{}, w.mixer} : End{w.to, {}}; }

bool hasEnds(const Project& p, const Wire& w) {
  for (const Wire& x : wiresOf(p))
    if (x.sameEnds(w)) return true;
  return false;
}

namespace {
// BR22.C: whether notes may reach device `d`'s main input: an instrument, a note device, or an engine (it reads the note's
// frequency or phase, or nothing). Any other block (an effect) would take the note's Hz as its audio.
bool takesNotes(const Track& t, const Device& d) {
  if (isGroupDevice(d)) return playsWholeNotes(t.devices, d.id);
  return d.kind == DeviceKind::Instrument || isNoteDevice(d) || isMetaDevice(d);
}
// Whether the notes that reach `d` go no further than into it: it takes them, or it is a group in which nothing reads the
// In (an Instrument Rack's chain with no instrument yet), or only member groups of that kind do (a group around such a
// rack). Such a block stands where an instrument does: before the effects that have no input (splice), and what fed it is
// not joined to them (detach). (Only a member is asked in turn, so it ends: groups nest without a loop.)
bool notesEndIn(const Project& p, const Track& t, const Device& d) {
  if (takesNotes(t, d)) return true;
  if (!isGroupDevice(d)) return false;
  for (const Wire& w : wiresOf(p))
    if (w.from == d.id && w.port == kGroupInPort) {
      const Device* to = w.toMixer() ? nullptr : findDevice(p, w.to).device;
      if (to == nullptr || to->group != d.id || !isGroupDevice(*to) || !w.param.empty() || !notesEndIn(p, t, *to)) return false;
    }
  return true;
}
// Whether group `g` of `t` is a rack's chain by what it holds: a chain mixer.
bool holdsChainMixer(const Track& t, DeviceId g) {
  return std::any_of(t.devices.begin(), t.devices.end(), [&](const DevicePtr& m) { return m->group == g && rackRole(*m) == RackRole::Mixer; });
}
// Whether `d` is to get the notes when the instrument before it goes: a note device, a lone engine, another instrument (by the
// rule of a switched-off one: instrument_groups.h playsBehind — not an Envelope module, which would play its 0 … 1 as audio),
// or an Instrument Rack's chain that has no instrument yet (it holds a chain mixer; nothing reads its In, or only member chains
// of that kind do). Any other group with an unread In makes its sound itself, in a rack too: the notes would turn it into an
// instrument (instrument_groups.cpp voiceContexts), silent without a note. (Only a member is asked in turn, as above.)
bool waitsForNotes(const Project& p, const Track& t, const Device& d) {
  if (isNoteDevice(d) || isMetaDevice(d) || playsBehind(p, t, d)) return true;
  if (!holdsChainMixer(t, d.id)) return false;
  for (const Wire& w : wiresOf(p))
    if (w.from == d.id && w.port == kGroupInPort) {
      const Device* to = w.toMixer() ? nullptr : findDevice(p, w.to).device;
      if (to == nullptr || to->group != d.id || !isGroupDevice(*to) || !w.param.empty() || !waitsForNotes(p, t, *to)) return false;
    }
  return true;
}
// The head of the series into track `t`'s mixer that nothing feeds (what a deleted instrument left: dissolveDevices), or
// none. Followed back along main links, the oldest first.
DeviceId unfedHead(const Project& p, const Track& t, DeviceId except) {
  DeviceId at;
  for (const Wire& w : wiresOf(p))
    if (!at.valid() && w.toMixer() && w.mixer == t.id && w.mainLink() && w.from.valid() && w.from != except) at = w.from;
  for (size_t n = 0; at.valid() && n <= t.devices.size(); ++n) {
    const Wire* in = nullptr;
    for (const Wire& w : wiresOf(p))
      if (in == nullptr && !w.toMixer() && w.to == at && w.param.empty()) in = &w;
    if (in == nullptr) {
      const DeviceLoc l = findDevice(p, at);
      return l.track == &t && l.device != nullptr && !notesEndIn(p, t, *l.device) ? at : DeviceId{};
    }
    if (!in->from.valid() || !in->mainLink()) return {};
    at = in->from;
  }
  return {};
}
}  // namespace

namespace {
// GU.9 (racks.h): an end that is a rack's chain stands for every chain of it (they stay parallel: the same feeds, the same
// sums; AQ.7: both ends, between two racks in a row).
std::vector<End> endsLike(const Project& p, const Track& t, const End& e) {
  std::vector<End> out;
  if (e.device.valid())
    if (const std::optional<RackInfo> r = rackOfChain(p, t, e.device))
      for (const RackChain& c : r->chains) out.push_back(End{c.id, {}});
  if (out.empty()) out.push_back(e);
  return out;
}
}  // namespace

Status splice(Steps& k, IdSource& ids, TrackId track, DeviceId device, uint32_t slot) {
  const Track* t = findTrackPtr(k.blocks(), track);
  if (t == nullptr) return notFound("track not found");
  const MainPath path = mainPath(k.blocks(), *t);
  if (path.contains(device)) return ok();  // already on it
  // AP.2 (note_devices.h): the notes reach the notes link's stages first — a note device goes no further than the end
  // of the path's note run (after the stages there, before the first block that takes the notes), any other block
  // no earlier than it.
  if (const DeviceLoc dl = findDevice(k.blocks(), device); dl.device != nullptr) {
    const uint32_t run = noteRun(path);
    slot = isNoteDevice(*dl.device) ? std::min(slot, run) : std::max(slot, run);
  }
  const End self{device, {}};
  auto leftBy = [&]() -> DeviceId {
    const Track* now = findTrackPtr(k.blocks(), track);
    const DeviceLoc dl = findDevice(k.blocks(), device);
    if (now->kind != TrackKind::Midi || dl.device == nullptr || isNoteDevice(*dl.device) || !notesEndIn(k.blocks(), *now, *dl.device))
      return {};
    return unfedHead(k.blocks(), *now, device);
  };
  if (path.links.empty()) {  // no path at all: the source → it → the mixer
    PQ_DOC_TRY(k.add(AddWire{mainLink(ids, End{{}, track}, self)}));
    // BR22.C: an instrument goes before the effects a deleted one left on the way to the mixer.
    if (const DeviceId head = leftBy(); head.valid()) return k.add(AddWire{mainLink(ids, self, End{head, {}})});
    return k.add(AddWire{mainLink(ids, self, End{{}, track})});
  }
  const size_t at = std::min<size_t>(slot, path.blocks.size());
  if (at < path.links.size()) {  // the link into that slot: link.from → it → link.to
    const Wire* l = findWire(k.blocks(), path.links[at]);
    const std::vector<End> from = endsLike(k.blocks(), *t, endFrom(*l)), to = endsLike(k.blocks(), *t, endTo(*l));
    const auto among = [](const std::vector<End>& v, const End& e) {
      return std::any_of(v.begin(), v.end(), [&](const End& x) { return x.device == e.device && x.track == e.track; });
    };
    std::vector<WireId> gone;
    for (const Wire& w : wiresOf(k.blocks()))
      if (w.mainLink() && among(from, endFrom(w)) && among(to, endTo(w))) gone.push_back(w.id);
    std::vector<Command> steps;  // (at once: nothing here reads what the one before made)
    steps.reserve(gone.size() + from.size() + to.size());
    for (const WireId w : gone) steps.push_back(RemoveWire{w});
    for (const End& a : from) steps.push_back(AddWire{mainLink(ids, a, self)});
    for (const End& b : to) steps.push_back(AddWire{mainLink(ids, self, b)});
    return k.addAll(steps);
  }
  // At the end of a broken path: after its last block; on into the mixer when nothing reaches its main input yet.
  PQ_DOC_TRY(k.add(AddWire{mainLink(ids, End{path.blocks.back()->id, {}}, self)}));
  if (const DeviceId head = leftBy(); head.valid()) return k.add(AddWire{mainLink(ids, self, End{head, {}})});
  for (const Wire& w : wiresOf(k.blocks()))
    if (w.toMixer() && w.mixer == track && w.mainLink()) return ok();
  return k.add(AddWire{mainLink(ids, self, End{{}, track})});
}

namespace {
bool sameSource(const Wire& a, const Wire& b) noexcept {
  return a.from == b.from && a.noteSource == b.noteSource && a.port == b.port;
}
bool sameTarget(const Wire& a, const Wire& b) noexcept { return a.to == b.to && a.mixer == b.mixer && a.param == b.param; }
// Whether a block other than `gone` is fed from `s`'s source (into its main input) and feeds `t`'s target from its main
// output: the two ends stay joined through it.
bool parallelRemains(const Project& p, DeviceId gone, const Wire& s, const Wire& t) {
  for (const Wire& a : wiresOf(p)) {
    if (a.toMixer() || a.to == gone || !a.param.empty() || !sameSource(a, s)) continue;
    for (const Wire& b : wiresOf(p))
      if (!b.fromNoteSource() && b.from == a.to && b.port.empty() && sameTarget(b, t)) return true;
  }
  return false;
}
}  // namespace

Status detach(Steps& k, IdSource& ids, const DeviceLibrary* lib, DeviceId device) { return detach(k, ids, lib, device, device); }

Status detach(Steps& k, IdSource& ids, const DeviceLibrary* lib, DeviceId device, DeviceId last) {
  const DeviceLoc loc = findDevice(k.blocks(), device);
  const DeviceLoc end = findDevice(k.blocks(), last);
  if (loc.device == nullptr || end.device == nullptr) return notFound("device not found");
  const MainPorts mp{mainPortsOf(*loc.device, lib).in, mainPortsOf(*end.device, lib).out};
  // (Asked only for a join the notes may come through: it looks over all that is in a group.)
  const auto instrument = [&k, device] {
    const DeviceLoc l = findDevice(k.blocks(), device);
    return l.device != nullptr && !isNoteDevice(*l.device) && notesEndIn(k.blocks(), *l.track, *l.device);
  };
  std::vector<Wire> sources, targets;
  for (const Wire& w : wiresOf(k.blocks())) {
    const bool selfLoop = !w.fromNoteSource() && w.from == last && !w.toMixer() && w.to == device;
    if (selfLoop || w.toRecordInput()) continue;  // (AQ.7: an audio track recording from it only listens: its cable stays)
    if (!w.toMixer() && w.to == device && (w.param.empty() || (!mp.in.empty() && w.param == mp.in))) sources.push_back(doc::detail::asPlaced(k.blocks(), w));
    if (!w.fromNoteSource() && w.from == last && (w.port.empty() || (!mp.out.empty() && w.port == mp.out))) targets.push_back(doc::detail::asPlaced(k.blocks(), w));
  }
  std::vector<Command> cut;
  cut.reserve(sources.size() + targets.size());
  for (const Wire& w : sources) cut.push_back(RemoveWire{w.id});
  for (const Wire& w : targets) cut.push_back(RemoveWire{w.id});
  PQ_DOC_TRY(k.addAll(cut));
  for (const Wire& s : sources)
    for (const Wire& t : targets) {
      Wire j = t;  // CD.1: into the target as the block's cable went (its law, depth, polarity, reducer)
      j.from = s.from;
      j.noteSource = s.noteSource;
      j.mixerOut = s.mixerOut;
      j.port = s.port;
      j.tap = s.tap;
      j.route.clear();
      j.normal = false;
      if (s.single && !t.single) {
        j.single = true;
        j.reducer = s.reducer;
      }
      j.chain = s.chain && t.chain;
      if (j.toMixer()) {  // a mixer takes its own track's blocks and source only
        const Track* src = j.fromNoteSource() ? findTrackPtr(k.blocks(), j.noteSource) : findDevice(k.blocks(), j.from).track;
        if (src == nullptr || src->id != j.mixer) continue;
      }
      if (j.fromNoteSource() && !j.port.empty() && j.toMixer()) continue;  // a note output is not audio for a mixer
      // BR.L (bug 2026-11-21_12-16-20): a loop through the block and one neighbour (A → device → A) is not joined into
      // A's output onto its own input: that wire is a feedback loop of its own (a VCA at g on itself is a one-pole of
      // gain g / (1 − g z⁻¹)) which nothing in the circuit had, and the report's patch ran away through it.
      // (AQ.7: a group's own In to its Out is no loop: the last device taken out of a group leaves the signal through it.)
      const bool through = j.port == kGroupInPort && j.param == kGroupOutPort;
      if (!j.fromNoteSource() && !j.toMixer() && j.from == j.to && !through) continue;
      if (hasEnds(k.blocks(), j)) continue;
      // BR22.C: the notes an instrument played are not joined to what took its sound (an effect: it would play the note's
      // Hz as audio, a loud DC); another instrument or the mixer (silence) keeps the path. A new instrument goes before
      // the effects left (splice).
      // Nor to the mixer (silence: it only keeps an empty track's path) beside another chain that reaches it.
      if (j.fromNoteSource() && j.mainLink() && j.toMixer() && instrument())
        if (const Track* home = findTrackPtr(k.blocks(), j.mixer); home != nullptr && mainPath(k.blocks(), *home).complete) continue;
      if (j.mainLink() && !j.toMixer()) {
        const DeviceLoc to = findDevice(k.blocks(), j.to);
        const Track* src = j.fromNoteSource() ? findTrackPtr(k.blocks(), j.noteSource) : nullptr;
        const Device* before = j.fromNoteSource() ? nullptr : findDevice(k.blocks(), j.from).device;
        const bool notes = (src != nullptr && src->kind == TrackKind::Midi) || (before != nullptr && isNoteDevice(*before));
        if (notes && to.device != nullptr && instrument() && !waitsForNotes(k.blocks(), *to.track, *to.device)) continue;
      }
      // Nor are the notes an Instrument Rack's chain gives its instrument: what is behind it waits for the next one. Only there
      // and only when an instrument goes: in a synth's own circuit the block behind may well want the Hz (an oscillator behind
      // an Envelope or a Math), and a cable too many is heard and seen, a synth without its pitch is silent.
      if (j.port == kGroupInPort && j.param.empty() && !j.toMixer()) {
        const DeviceLoc to = findDevice(k.blocks(), j.to), gone = findDevice(k.blocks(), device);
        if (to.device != nullptr && holdsChainMixer(*to.track, j.from) && instrumentByContent(gone.track->devices, *gone.device) &&
            carriesNotes(k.blocks(), j) && !waitsForNotes(k.blocks(), *to.track, *to.device) && readsSignal(k.blocks(), lib, *to.device, j.param))
          continue;
      }
      // GU.9 (racks.h): a parallel branch already joins the two ends (another group fed from the same point and summed
      // into the same one, a rack's other chain): no bypass beside it.
      if (parallelRemains(k.blocks(), device, s, t)) continue;
      j.id = ids.wire();
      if (const Status st = k.add(AddWire{j}); !st) return st;
    }
  return ok();
}

}  // namespace detail

EditResult wireSeries(const Project& p, IdSource& ids) {
  Edit e = makeEdit("Wire in Series");
  Steps k(p);
  std::vector<TrackId> todo;
  forEachTrack(p, [&](const Track& t, const Track*) {
    for (const Wire& w : wiresOf(p))
      if ((w.fromNoteSource() && w.noteSource == t.id && w.port.empty()) || (w.toMixer() && w.mixer == t.id)) return;
    todo.push_back(t.id);
  });
  for (const TrackId id : todo) {
    const Track& t = *findTrackPtr(p, id);
    End at{{}, id};
    for (const DevicePtr& d : t.devices) {
      if (d->group.valid() && t.deviceIndex(d->group) >= 0) continue;  // inside a group
      PQ_DOC_TRY(k.add(AddWire{mainLink(ids, at, End{d->id, {}})}));
      at = End{d->id, {}};
    }
    PQ_DOC_TRY(k.add(AddWire{mainLink(ids, at, End{{}, id})}));
    e.tracks.push_back(id);
  }
  batchOf(e).commands = std::move(k.commands);
  return e;
}

EditResult insertOnPath(const Project& p, IdSource& ids, DeviceId device, uint32_t slot) {
  const DeviceLoc loc = findDevice(p, device);
  if (loc.device == nullptr) return notFound("device not found");
  Edit e = makeEdit("Insert on Path");
  Steps k(p);
  PQ_DOC_TRY(splice(k, ids, loc.track->id, device, slot));
  e.devices.push_back(device);
  batchOf(e).commands = std::move(k.commands);
  return e;
}

EditResult moveOnPath(const Project& p, IdSource& ids, const DeviceLibrary* lib, DeviceId device, TrackId track,
                      uint32_t slot) {
  const DeviceLoc loc = findDevice(p, device);
  if (loc.device == nullptr) return notFound("device not found");
  const TrackId to = track.valid() ? track : loc.track->id;
  const Track* dst = findTrackPtr(p, to);
  if (dst == nullptr) return notFound("track not found");
  if (loc.device->kind == DeviceKind::Instrument && dst->kind != TrackKind::Midi)
    return invalid("instruments go on MIDI tracks (the notes are their main input)");
  if (isNoteDevice(*loc.device) && dst->kind != TrackKind::Midi)  // AP.2
    return invalid("a note device goes on a MIDI track (no notes reach it elsewhere)");
  Edit e = makeEdit("Move Device");
  e.devices.push_back(device);
  // AQ.7: a rack's chain stands for the rack: every chain moves, with its macros and its selector (one chain alone left the
  // others where they were, and the rack fell apart).
  std::vector<DeviceId> moving{device}, controls;
  const MainPath before = mainPath(p, *loc.track);
  int32_t from = before.indexOf(device);
  if (const std::optional<RackInfo> r = rackOfChain(p, *loc.track, device)) {
    for (const RackChain& c : r->chains) {
      if (c.id != device) moving.push_back(c.id);
      from = std::max(from, before.indexOf(c.id));
    }
    controls = rackControls(*r);
  }
  // Where it is now: on its path at `from` (an unchanged place is no edit).
  if (from >= 0 && to == loc.track->id) {
    const size_t at = std::min<size_t>(slot, before.blocks.size());
    if (at == static_cast<size_t>(from) || at == static_cast<size_t>(from) + 1) return e;
  }
  Steps k(p);
  // GU.9: a member of a group (a block of a rack's chain) leaves its group's series (joined there) and the group.
  const bool member = from < 0 && loc.device->group.valid();
  if (from >= 0 || member)
    for (const DeviceId d : moving) PQ_DOC_TRY(detach(k, ids, lib, d));
  std::vector<DeviceId> all = moving;
  all.insert(all.end(), controls.begin(), controls.end());
  for (const DeviceId d : all) {
    if (member) PQ_DOC_TRY(k.add(SetDeviceGroup{d, {}}));
    if (to != loc.track->id) PQ_DOC_TRY(k.add(MoveDevice{d, to, kAppend}));
  }
  // The slot counted on the path without it.
  uint32_t s = slot;
  if (from >= 0 && to == loc.track->id && slot != kAppend && slot > static_cast<uint32_t>(from)) --s;
  PQ_DOC_TRY(splice(k, ids, to, device, s));
  for (size_t i = 1; i < moving.size(); ++i) PQ_DOC_TRY(parallel(k, ids, device, moving[i]));
  batchOf(e).commands = std::move(k.commands);
  return e;
}

EditResult dissolveDevices(const Project& p, IdSource& ids, const DeviceLibrary* lib, std::span<const DeviceId> devices) {
  Edit e = makeEdit(devices.size() == 1 ? "Dissolve Device" : "Dissolve Devices");
  Steps k(p);
  for (const DeviceId id : devices) {
    if (findDevice(k.blocks(), id).device == nullptr) continue;  // went with a rack or a group removed before it
    PQ_DOC_TRY(detach(k, ids, lib, id));
    PQ_DOC_TRY(k.add(deleteDevices(k.blocks(), std::span<const DeviceId>(&id, 1))));
  }
  batchOf(e).commands = std::move(k.commands);
  return e;
}

EditResult takeOffPath(const Project& p, IdSource& ids, const DeviceLibrary* lib, std::span<const DeviceId> devices) {
  Edit e = makeEdit("Take Off Path");
  Steps k(p);
  for (const DeviceId id : devices) {
    const DeviceLoc l = findDevice(k.blocks(), id);
    if (l.device == nullptr) return notFound("device not found");
    if (!mainPath(k.blocks(), *l.track).contains(id)) continue;
    PQ_DOC_TRY(detach(k, ids, lib, id));
    e.devices.push_back(id);
  }
  batchOf(e).commands = std::move(k.commands);
  return e;
}

namespace {

// BR.K (bug 2026-11-28_00-43-14): a block crossing a group's boundary keeps its signal path, routed through the group's
// ports. The rule reads only wires and main ports (nothing per block type):
//   out of g, at its head   (its main input reads g's In, and nothing else reads that In): g's sources feed it, it
//                           feeds g's main input, and what it fed inside reads g's In: it now plays BEFORE g. A Sampler
//                           leaving an instrument group takes the notes and g gets its audio (g's kind follows its input:
//                           an audio group, no longer polyphonic);
//   out of g, at its tail   (its main output feeds g's Out, and nothing else does): what fed it feeds g's Out, g's main
//                           output feeds it, and it feeds what g fed: it now plays AFTER g;
//   out of g, elsewhere     its main neighbours inside are joined (as a block leaving a path); it leaves unwired there;
//   into g, right before it (its main output feeds only g's main input, its only source): the exact inverse of "out at
//                           its head"; into g, right after it (g's main output feeds only it, its only source): of "out
//                           at its tail"; otherwise a block of the main path leaves it first (joined there).
// Any other wire (a modulation, a second reader of g's In) keeps its ends: a wire may cross a boundary. When g's In has
// other readers too, a block leaving at the head reads what g's In carried, directly (QUESTIONS Q?-BR.K-a).

// Whether `x` is inside group `g` (at any depth).
bool within(const Project& p, DeviceId x, DeviceId g) {
  for (const Device* d = findDevice(p, x).device; d != nullptr && d->group.valid(); d = findDevice(p, d->group).device)
    if (d->group == g) return true;
  return false;
}
bool fromDevice(const Wire& w) { return !w.fromNoteSource() && !w.fromMixerOut(); }
bool toDevice(const Wire& w) { return !w.toMixer() && !w.toRecordInput(); }
bool readsGroupIn(const Wire& w, DeviceId g) { return fromDevice(w) && w.from == g && w.port == kGroupInPort; }
bool feedsGroupOut(const Wire& w, DeviceId g) { return toDevice(w) && w.to == g && w.param == kGroupOutPort; }
bool intoMain(const Wire& w, DeviceId d, const MainPorts& mp) {
  return toDevice(w) && w.to == d && (w.param.empty() || (!mp.in.empty() && w.param == mp.in));
}
bool outOfMain(const Wire& w, DeviceId d, const MainPorts& mp) {
  return fromDevice(w) && w.from == d && (w.port.empty() || (!mp.out.empty() && w.port == mp.out));
}
bool intoGroupMain(const Wire& w, DeviceId g) { return toDevice(w) && w.to == g && w.param.empty(); }
bool outOfGroupMain(const Wire& w, DeviceId g) { return fromDevice(w) && w.from == g && w.port.empty(); }
// Inside g, or g itself (its Out terminal from inside, its In terminal).
bool inOrIs(const Project& p, DeviceId x, DeviceId g) { return x == g || within(p, x, g); }

// `w` again with a fresh id (its law, amount, reducer and flags kept; new ends set by the caller).
Wire again(IdSource& ids, const Wire& w) {
  Wire x = w;
  x.id = ids.wire();
  return x;
}
void setFrom(Wire& w, DeviceId d, std::string_view port) {
  w.from = d;
  w.noteSource = {};
  w.mixerOut = {};
  w.port = std::string(port);
  w.tap.reset();
  w.route.clear();  // CB.1: a new end: its automatic path
}
void setFrom(Wire& w, const Wire& source) {
  w.from = source.from;
  w.noteSource = source.noteSource;
  w.mixerOut = source.mixerOut;
  w.port = source.port;
  w.tap = source.tap;
}
void setTo(Wire& w, DeviceId d, std::string_view param) {
  w.to = d;
  w.mixer = {};
  w.recordInput = {};
  w.param = std::string(param);
  w.route.clear();  // CB.1
}

struct Rewire {
  std::vector<WireId> remove;
  std::vector<Wire> add;
};
Status applyRewire(Steps& k, const Rewire& r) {
  for (const WireId w : r.remove)
    if (findWire(k.doc(), w) != nullptr) PQ_DOC_TRY(k.add(RemoveWire{w}));
  for (const Wire& w : r.add)
    if (!hasEnds(k.doc(), w)) PQ_DOC_TRY(k.add(AddWire{detail::asPlaced(k.doc(), w)}));  // AQ.4: a link of the group it left is none here
  return ok();
}

// `d` (a member of g) leaves g for g's own group.
Status leaveGroup(Steps& k, IdSource& ids, const DeviceLibrary* lib, DeviceId d, DeviceId g) {
  const Project& p = k.doc();
  const Device* dev = findDevice(p, d).device;
  const Device* grp = findDevice(p, g).device;
  if (dev == nullptr || grp == nullptr) return notFound("device not found");
  const DeviceId outer = grp->group;
  const MainPorts mp = mainPortsOf(*dev, lib);
  const WireList& ws = wiresOf(p);
  bool head = false, otherReader = false, tail = false, otherFeeder = false;
  for (const Wire& w : ws) {
    if (readsGroupIn(w, g)) {
      if (intoMain(w, d, mp)) head = true;
      else if (!(toDevice(w) && w.to == d)) otherReader = true;
    }
    if (feedsGroupOut(w, g)) (outOfMain(w, d, mp) ? tail : otherFeeder) = true;
  }
  Rewire r;
  if (head) {
    std::vector<const Wire*> sources;  // into g's main input
    for (const Wire& w : ws)
      if (intoGroupMain(w, g)) sources.push_back(&w);
    for (const Wire& w : ws) {  // d reads what g's In carried (every input of d that read it)
      if (!readsGroupIn(w, g) || !toDevice(w) || w.to != d) continue;
      r.remove.push_back(w.id);
      for (const Wire* s : sources) {
        Wire x = again(ids, w);
        setFrom(x, *s);
        r.add.push_back(x);
      }
    }
    if (!otherReader) {  // d plays before g: g's sources are d's now, d feeds g, what d fed inside reads g's In
      for (const Wire* s : sources) r.remove.push_back(s->id);
      for (const Wire& w : ws) {
        if (!outOfMain(w, d, mp) || !toDevice(w) || !inOrIs(p, w.to, g)) continue;
        r.remove.push_back(w.id);
        Wire x = again(ids, w);
        setFrom(x, g, kGroupInPort);
        r.add.push_back(x);
      }
      r.add.push_back(mainLink(ids, End{d, {}}, End{g, {}}));
    }
  } else if (tail && !otherFeeder) {  // d plays after g: what fed it feeds g's Out, g feeds it, it feeds what g fed
    for (const Wire& w : ws) {
      if (feedsGroupOut(w, g) && outOfMain(w, d, mp)) r.remove.push_back(w.id);
      if (intoMain(w, d, mp) && fromDevice(w) && inOrIs(p, w.from, g)) {
        r.remove.push_back(w.id);
        Wire x = again(ids, w);
        setTo(x, g, kGroupOutPort);
        r.add.push_back(x);
      }
      if (outOfGroupMain(w, g)) {
        r.remove.push_back(w.id);
        Wire x = again(ids, w);
        setFrom(x, d, kMainPort);
        r.add.push_back(x);
      }
    }
    r.add.push_back(mainLink(ids, End{g, {}}, End{d, {}}));
  } else {
    // In the middle of g's series: its main neighbours inside are joined; its other wires keep their ends.
    bool inside = false;
    for (const Wire& w : ws)
      if ((intoMain(w, d, mp) && fromDevice(w) && inOrIs(p, w.from, g)) || (outOfMain(w, d, mp) && toDevice(w) && inOrIs(p, w.to, g)))
        inside = true;
    if (inside) PQ_DOC_TRY(detach(k, ids, lib, d));
  }
  PQ_DOC_TRY(k.add(SetDeviceGroup{d, outer}));
  return applyRewire(k, r);
}

// `set` (blocks beside g: in g's group; one block, or a selection moved together) joins g right before or after it,
// as one unit. Only the main-port wires crossing the set's edge count (wires among its blocks keep their ends):
//   before g  one wire leaves the set (its `exit` block's main output → g's main input, g's only source), and every
//             wire entering it goes into one `entry` block's main input: they feed g now, g's In feeds the entry, and
//             the exit feeds what g's In fed;
//   after g   one wire enters the set (g's main output → its `entry` block's main input, g's only reader), and every
//             wire leaving it comes from one `exit` block's main output: what fed g's Out feeds the entry, the exit
//             feeds g's Out, and g feeds what the exit fed.
// False (nothing done): it is neither.
Result<bool> joinAtEnd(Steps& k, IdSource& ids, const DeviceLibrary* lib, std::span<const DeviceId> set, DeviceId g) {
  const Project& p = k.doc();
  if (set.empty()) return false;
  std::vector<MainPorts> mps;
  for (const DeviceId d : set) {
    const Device* dev = findDevice(p, d).device;
    if (dev == nullptr) return notFound("device not found");
    mps.push_back(mainPortsOf(*dev, lib));
  }
  auto member = [&](DeviceId x) { return std::find(set.begin(), set.end(), x) != set.end(); };
  // The member whose main input `w` enters from outside the set / whose main output `w` leaves it by (invalid: none).
  auto entering = [&](const Wire& w) {
    if (fromDevice(w) && member(w.from)) return DeviceId{};
    for (size_t i = 0; i < set.size(); ++i)
      if (intoMain(w, set[i], mps[i])) return set[i];
    return DeviceId{};
  };
  auto leaving = [&](const Wire& w) {
    if (toDevice(w) && member(w.to)) return DeviceId{};
    for (size_t i = 0; i < set.size(); ++i)
      if (outOfMain(w, set[i], mps[i])) return set[i];
    return DeviceId{};
  };
  const WireList& ws = wiresOf(p);
  auto count = [&](auto pred) { return std::count_if(ws.begin(), ws.end(), pred); };
  // The one block every crossing wire of a kind touches: invalid when they touch several (a lone block when none do).
  auto oneBlock = [&](auto end) {
    DeviceId b;
    for (const Wire& w : ws)
      if (const DeviceId x = end(w); x.valid()) {
        if (b.valid() && b != x) return DeviceId{};
        b = x;
      }
    return b.valid() || set.size() > 1 ? b : set.front();
  };
  Rewire r;
  if (count([&](const Wire& w) { return leaving(w).valid(); }) == 1 &&
      count([&](const Wire& w) { return leaving(w).valid() && intoGroupMain(w, g); }) == 1 &&
      count([&](const Wire& w) { return intoGroupMain(w, g); }) == 1) {
    const DeviceId entry = oneBlock(entering);
    if (!entry.valid()) return false;
    DeviceId exit;
    for (const Wire& w : ws) {
      if (const DeviceId x = leaving(w); x.valid()) {  // exit → g
        exit = x;
        r.remove.push_back(w.id);
      }
      if (entering(w).valid()) {
        r.remove.push_back(w.id);
        Wire x = again(ids, w);
        setTo(x, g, kMainPort);
        r.add.push_back(x);
      }
    }
    for (const Wire& w : ws)
      if (readsGroupIn(w, g)) {
        r.remove.push_back(w.id);
        Wire x = again(ids, w);
        setFrom(x, exit, kMainPort);
        r.add.push_back(x);
      }
    Wire link = mainLink(ids, End{g, {}}, End{entry, {}});
    link.port = std::string(kGroupInPort);
    r.add.push_back(link);
  } else if (count([&](const Wire& w) { return entering(w).valid(); }) == 1 &&
             count([&](const Wire& w) { return entering(w).valid() && outOfGroupMain(w, g); }) == 1 &&
             count([&](const Wire& w) { return outOfGroupMain(w, g); }) == 1) {
    const DeviceId exit = oneBlock(leaving);
    if (!exit.valid()) return false;
    DeviceId entry;
    for (const Wire& w : ws) {
      if (const DeviceId x = entering(w); x.valid()) {  // g → entry
        entry = x;
        r.remove.push_back(w.id);
      }
      if (leaving(w).valid()) {
        r.remove.push_back(w.id);
        Wire x = again(ids, w);
        setFrom(x, g, kMainPort);
        r.add.push_back(x);
      }
    }
    for (const Wire& w : ws)
      if (feedsGroupOut(w, g)) {
        r.remove.push_back(w.id);
        Wire x = again(ids, w);
        setTo(x, entry, kMainPort);
        r.add.push_back(x);
      }
    Wire link = mainLink(ids, End{exit, {}}, End{g, {}});
    link.param = std::string(kGroupOutPort);
    r.add.push_back(link);
  } else {
    return false;
  }
  for (const DeviceId d : set) PQ_DOC_TRY(k.add(SetDeviceGroup{d, g}));
  PQ_DOC_TRY(applyRewire(k, r));
  return true;
}

// `device` into `group` (setDeviceGroup's rule for one block).
Status moveToGroup(Steps& k, IdSource& ids, const DeviceLibrary* lib, DeviceId device, DeviceId group) {
  const DeviceLoc l = findDevice(k.doc(), device);
  if (l.device == nullptr) return notFound("device not found");
  if (l.device->group == group) return ok();
  // BR.K: out of its groups one level at a time (each boundary crossed through that group's ports) while `group` is not
  // around it: up to `group`, or out of every group.
  for (const Device* d = l.device; d != nullptr && d->group.valid() && d->group != group && !within(k.doc(), group, d->group);
       d = findDevice(k.doc(), device).device)
    PQ_DOC_TRY(leaveGroup(k, ids, lib, device, d->group));
  if (const Device* d = findDevice(k.doc(), device).device; d != nullptr && d->group != group) {
    bool joined = false;
    if (const Device* g = group.valid() ? findDevice(k.doc(), group).device : nullptr; g != nullptr && g->group == d->group) {
      Result<bool> j = joinAtEnd(k, ids, lib, std::span<const DeviceId>(&device, 1), group);
      if (!j) return std::move(j).error();
      joined = *j;
    }
    if (!joined) {
      // A block of the main path leaves it first (a group has no order inside; its neighbours are joined).
      if (group.valid() && mainPath(k.doc(), *findDevice(k.doc(), device).track).contains(device))
        PQ_DOC_TRY(detach(k, ids, lib, device));
      PQ_DOC_TRY(k.add(SetDeviceGroup{device, group}));
    }
  }
  return ok();
}

}  // namespace

EditResult setDeviceGroup(const Project& p, IdSource& ids, const DeviceLibrary* lib, DeviceId device, DeviceId group) {
  const DeviceLoc l = findDevice(p, device);
  if (l.device == nullptr) return notFound("device not found");
  Edit e = makeEdit(group.valid() ? "Into Group" : "Out of Group");
  e.devices.push_back(device);
  if (l.device->group == group) return e;
  Steps k(p);
  PQ_DOC_TRY(moveToGroup(k, ids, lib, device, group));
  batchOf(e).commands = std::move(k.commands);
  return e;
}

EditResult setDevicesGroup(const Project& p, IdSource& ids, const DeviceLibrary* lib, std::span<const DeviceId> devices,
                           DeviceId group) {
  Edit e = makeEdit(group.valid() ? "Into Group" : "Out of Group");
  for (const DeviceId d : devices) {
    const DeviceLoc l = findDevice(p, d);
    if (l.device == nullptr) return notFound("device not found");
    if (l.device->group != group && d != group && std::find(e.devices.begin(), e.devices.end(), d) == e.devices.end())
      e.devices.push_back(d);
  }
  if (e.devices.empty()) return e;
  Steps k(p);
  // BR.L (bug 2026-11-21_12-16-20): blocks beside the group moved in together join it as one unit, at its head or its
  // tail, when their crossing wires allow it — a VCA ↔ Delay Tap loop after an instrument goes in before its Out (and
  // runs per voice), its loop kept as it was.
  bool joined = false;
  if (const Device* g = group.valid() ? findDevice(p, group).device : nullptr; g != nullptr && e.devices.size() > 1 &&
      std::all_of(e.devices.begin(), e.devices.end(), [&](DeviceId d) { return findDevice(p, d).device->group == g->group; })) {
    Result<bool> j = joinAtEnd(k, ids, lib, e.devices, group);
    if (!j) return std::move(j).error();
    joined = *j;
  }
  if (!joined) {
    // One at a time; then the wires among them that went (a path's link between two of them is joined round each as it
    // leaves the path: put back).
    std::vector<Wire> inner;
    auto among = [&](DeviceId d) { return std::find(e.devices.begin(), e.devices.end(), d) != e.devices.end(); };
    for (const Wire& w : wiresOf(p))
      if (fromDevice(w) && toDevice(w) && among(w.from) && among(w.to)) inner.push_back(w);
    for (const DeviceId d : e.devices) PQ_DOC_TRY(moveToGroup(k, ids, lib, d, group));
    for (const Wire& w : inner)
      if (findDevice(k.doc(), w.from).device != nullptr && findDevice(k.doc(), w.to).device != nullptr && !hasEnds(k.doc(), w))
        PQ_DOC_TRY(k.add(AddWire{detail::asPlaced(k.doc(), again(ids, w))}));
  }
  batchOf(e).commands = std::move(k.commands);
  return e;
}

EditResult moveDevicesToTrack(const Project& p, IdSource& ids, const DeviceLibrary* lib, std::span<const DeviceId> devices,
                              TrackId toTrack) {
  Edit e = makeEdit(devices.size() > 1 ? "Move Devices" : "Move Device");
  std::vector<DeviceId> members;
  for (const DeviceId d : devices) {
    const DeviceLoc l = findDevice(p, d);
    if (l.device == nullptr) return notFound("device not found");
    const bool withItsGroup = std::any_of(devices.begin(), devices.end(), [&](DeviceId g) { return within(p, d, g); });
    if (l.track->id == toTrack || withItsGroup || std::find(e.devices.begin(), e.devices.end(), d) != e.devices.end()) continue;
    e.devices.push_back(d);
    if (l.device->group.valid()) members.push_back(d);
  }
  if (e.devices.empty()) return e;
  Steps k(p);
  if (!members.empty()) PQ_DOC_TRY(k.add(setDevicesGroup(p, ids, lib, members, {})));
  PQ_DOC_TRY(k.add(takeOffPath(k.doc(), ids, lib, e.devices)));
  for (const DeviceId d : e.devices) PQ_DOC_TRY(k.add(MoveDevice{d, toTrack, kAppend}));
  batchOf(e).commands = std::move(k.commands);
  return e;
}

// ---- CD.1: blocks put into the signal path (edit_devices.h "placeInSeries") -------------------------------------------

namespace {

// What a block does with a cable into an input: `wired` false: nothing (it has no such input, or nothing inside a group
// reads it); else what it reads it as. `overrides`: a jack that replaces a setting while something is plugged in (the
// Noise module's clock): no signal to process.
struct InputRead {
  bool wired = false;
  bool overrides = false;
  meta::Reads reads = meta::Reads::Signal;
  bool processes() const noexcept { return wired && !overrides && reads == meta::Reads::Signal; }
};
// The main ports of `d`: a block's patch is fixed, so a caller without the library is told them too.
MainPorts portsOf(const Device& d, const DeviceLibrary* lib) { return lib != nullptr ? mainPortsOf(d, lib) : builtinMainPorts(d); }
// Followed through the circuit of a group: a signal when it gets through to the group's Out, or into something that takes
// one (an engine's signal input, a control); a frequency when all it does is drive an oscillator (a synth's In → its
// Phase Accumulator: sums and products on the way to the phasor).
class InputReader {
public:
  InputReader(const Project& p, const DeviceLibrary* lib) : p_(p), lib_(lib) {}
  // `param` kMainPort: the block's main input. `inside`: the block is a step on the way through a group.
  InputRead of(const Device& d, std::string_view param, bool inside = false) {
    const bool main = param.empty() || param == portsOf(d, lib_).in;
    constexpr InputRead kSignal{true, false, meta::Reads::Signal};
    if (isGroupDevice(d)) return main ? after(d.id, true) : kSignal;
    if (isMetaDevice(d)) {
      const meta::Type* t = meta::findType(metaDeviceType(d));
      const int32_t i = t == nullptr ? -1 : main ? metaChainInput(d, *t) : t->inputIndex(param);
      if (i < 0) return main ? InputRead{} : kSignal;
      const meta::InputSpec& in = t->inputs[static_cast<size_t>(i)];
      return {true, in.def == meta::InputDefault::Unwired, in.reads};
    }
    if (d.kind == DeviceKind::Instrument) return {true, false, meta::Reads::Gate};
    if (d.patch == "atom:phasor") return {true, false, main ? meta::Reads::Frequency : meta::Reads::Gate};
    if (main && portsOf(d, lib_).in.empty()) return {};
    return inside && d.patch.starts_with(kAtomDevicePrefix) ? after(d.id, false) : kSignal;
  }

private:
  // What takes block `d`'s outputs (`in`: what group d's In terminal gives), as one read: a signal when any does.
  InputRead after(DeviceId d, bool in) {
    if (std::find(seen_.begin(), seen_.end(), d) != seen_.end()) return {};
    seen_.push_back(d);
    InputRead first;
    for (const Wire& w : wiresOf(p_)) {
      if (!fromDevice(w) || w.from != d || !toDevice(w) || (w.port == kGroupInPort) != in) continue;
      const Device* to = findDevice(p_, w.to).device;
      if (to == nullptr) continue;
      const InputRead r = feedsGroupOut(w, w.to) ? InputRead{true, false, meta::Reads::Signal} : of(*to, w.param, true);
      if (r.processes()) return r;
      if (r.wired && !first.wired) first = r;
    }
    return first;
  }
  const Project& p_;
  const DeviceLibrary* lib_;
  std::vector<DeviceId> seen_;
};
// Whether `d` would take a cable into `param` as a signal (an input nothing reads counts as one).
bool readsSignal(const Project& p, const DeviceLibrary* lib, const Device& d, std::string_view param) {
  return InputReader(p, lib).of(d, param, true).reads == meta::Reads::Signal;
}
InputRead mainRead(const Project& p, const DeviceLibrary* lib, const Device& d) { return InputReader(p, lib).of(d, {}); }
// What the end of cable `w` reads.
InputRead endRead(const Project& p, const DeviceLibrary* lib, const Wire& w) {
  const Device* to = toDevice(w) && !feedsGroupOut(w, w.to) ? findDevice(p, w.to).device : nullptr;
  return to != nullptr ? InputReader(p, lib).of(*to, w.param) : InputRead{true, false, meta::Reads::Signal};
}
bool hasMainOut(const Project& p, const DeviceLibrary* lib, const Device& d) {
  if (!isGroupDevice(d)) return !portsOf(d, lib).out.empty();
  const WireList& ws = wiresOf(p);
  return std::any_of(ws.begin(), ws.end(), [&](const Wire& w) { return feedsGroupOut(w, d.id); });
}
// Whether cable `w` carries whole notes: a MIDI track's own signal, what a note device makes of it, or either through a
// group's In.
bool carriesNotes(const Project& p, const Wire& w, uint32_t depth) {
  if (w.fromNoteSource()) {
    const Track* t = findTrackPtr(p, w.noteSource);
    return w.port.empty() && t != nullptr && t->kind == TrackKind::Midi;
  }
  const Device* d = fromDevice(w) ? findDevice(p, w.from).device : nullptr;
  if (d == nullptr) return false;
  if (isNoteDevice(*d)) return w.port.empty() || w.port == mainPortsOf(*d, nullptr).out;
  if (!readsGroupIn(w, w.from) || !isGroupDevice(*d) || depth > kMaxGroupDepth) return false;
  const WireList& ws = wiresOf(p);
  return std::any_of(ws.begin(), ws.end(), [&](const Wire& x) { return intoGroupMain(x, d->id) && carriesNotes(p, x, depth + 1); });
}

}  // namespace

// ---- BR25.E: sound stays (edit_devices.h "Sound stays") -----------------------------------------------------------------

namespace {

// Whether what a cable carries is SOUND: a track's own signal (not a MIDI track's notes or their Hz), or what a block makes of its own
// or of sound that reaches it, when it swings below 0. Notes, their Hz, a phase, a gate, an envelope are not, nor is what an effect
// makes of them. Every block as if it were on: one switched off comes back. A way back to sound is looked for, through blocks that let it
// out again: each is asked for itself first and for what feeds it last, so one met a second time has nothing new to say.
class SoundFinder {
public:
  SoundFinder(const Project& p, const DeviceLibrary* lib) : p_(p), lib_(lib) {}
  bool carries(const Wire& w) {
    if (w.fromMixerOut()) return true;
    if (w.fromNoteSource()) {
      const Track* t = findTrackPtr(p_, w.noteSource);
      return t != nullptr && t->kind != TrackKind::Midi && w.port.empty();
    }
    const DeviceLoc l = findDevice(p_, w.from);
    if (l.device == nullptr || isNoteDevice(*l.device) || isValueDevice(*l.device)) return false;
    const Device& d = *l.device;
    const MainPorts mp = portsOf(d, lib_);
    const bool in = w.port == kGroupInPort;
    if (!in && !w.port.empty() && w.port != mp.out) return declaredRange(p_, w).lo < 0.0;
    const std::pair<DeviceId, bool> key{d.id, in};
    if (std::find(seen_.begin(), seen_.end(), key) != seen_.end()) return false;
    seen_.push_back(key);
    if (in) return fed(d, mp);
    const InputRead r = mainRead(p_, lib_, d);
    // (Nothing in it yet: an empty group, an Instrument Rack's chain that waits for its instrument.)
    if (!hasMainOut(p_, lib_, d) || (!r.wired && holdsChainMixer(*l.track, d.id))) return false;
    if (const std::optional<SourceRange> out = rangeFromSound(p_, d.id, true); out && out->lo >= 0.0) return false;
    return !r.processes() || fed(d, mp);
  }

private:
  bool fed(const Device& d, const MainPorts& mp) {
    const WireList& ws = wiresOf(p_);
    return std::any_of(ws.begin(), ws.end(), [&](const Wire& x) { return intoMain(x, d.id, mp) && carries(x); });
  }
  const Project& p_;
  const DeviceLibrary* lib_;
  std::vector<std::pair<DeviceId, bool>> seen_;
};

// Whether one of `cables` carries sound.
bool soundIn(const Project& p, const DeviceLibrary* lib, const std::vector<Wire>& cables) {
  SoundFinder finder(p, lib);
  return std::any_of(cables.begin(), cables.end(), [&](const Wire& w) { return finder.carries(w); });
}

// Whether engine `d` plays the voices' notes itself: its gate is the voice's, and its main input is no signal (the Sampler).
bool playsVoices(const Device& d) {
  const meta::Type* t = isMetaDevice(d) ? meta::findType(metaDeviceType(d)) : nullptr;
  const int32_t in = t != nullptr ? metaChainInput(d, *t) : -1;
  return in >= 0 && t->inputs[static_cast<size_t>(in)].reads != meta::Reads::Signal &&
         std::any_of(t->inputs.begin(), t->inputs.end(), [](const meta::InputSpec& i) { return i.def == meta::InputDefault::VoiceGate; });
}

// What feeds group `g` instead of a cable from its In terminal (which only its inside reads), through every group it starts in.
void outside(const Project& p, const Wire& w, std::vector<Wire>& out, uint32_t depth = 0) {
  if (!fromDevice(w) || w.port != kGroupInPort || depth > kMaxGroupDepth) {
    out.push_back(w);
    return;
  }
  for (const Wire& x : wiresOf(p))
    if (intoMain(x, w.from, MainPorts{"x", "y"})) outside(p, x, out, depth + 1);
}

// Whether block `d`'s main output reaches a mixer along main cables (through the Out of the groups it is in too).
bool reachesMixer(const Project& p, const DeviceLibrary* lib, DeviceId d) {
  std::vector<DeviceId> todo{d};
  for (size_t i = 0; i < todo.size(); ++i) {
    const Device* dev = findDevice(p, todo[i]).device;
    if (dev == nullptr) continue;
    const MainPorts mp = portsOf(*dev, lib);
    for (const Wire& w : wiresOf(p)) {
      if (!outOfMain(w, todo[i], mp) || w.toRecordInput() || w.normal) continue;
      if (w.toMixer()) {
        if (w.param.empty()) return true;
        continue;
      }
      const Device* to = findDevice(p, w.to).device;
      if (to == nullptr || !(feedsGroupOut(w, w.to) || intoMain(w, w.to, portsOf(*to, lib)))) continue;
      if (std::find(todo.begin(), todo.end(), w.to) == todo.end()) todo.push_back(w.to);
    }
  }
  return false;
}

}  // namespace

namespace detail {

Arrival arrivesOnPath(const Project& p, const Track& t, uint32_t slot) {
  Arrival out;
  const MainPath path = mainPath(p, t);
  const size_t at = std::min<size_t>(std::max(slot, noteRun(path)), path.blocks.size());
  std::vector<DevicePtr> flow = flowOrder(t, path);
  flow.resize(path.blocks.size());
  out.voices = chainSignalAt(p, flow, t.kind == TrackKind::Midi, static_cast<uint32_t>(at)) == ChainSignal::Voices;
  End from{{}, t.id};
  if (at < path.links.size()) from = endFrom(*findWire(p, path.links[at]));
  else if (!path.blocks.empty()) from = End{path.blocks.back()->id, {}};
  for (const End& e : endsLike(p, t, from)) {
    Wire w;
    w.from = e.device;
    w.noteSource = e.device.valid() ? TrackId{} : e.track;
    out.from.push_back(std::move(w));
  }
  return out;
}

bool Arrival::perVoice() const {
  if (!voices) voices = voiceContexts(*in).of(chain) != nullptr;
  return *voices;
}

bool passesSound(const Project& p, const DeviceLibrary* lib, DeviceId d, const Arrival& at) {
  const DeviceLoc l = findDevice(p, d);
  // What has no sound to pass on is not asked: a note device, an instrument (it takes the notes), a group with nothing in it yet.
  if (l.device == nullptr || isNoteDevice(*l.device) || l.device->kind == DeviceKind::Instrument) return true;
  if (playsVoices(*l.device) && at.perVoice()) return true;
  if (isGroupDevice(*l.device) && groupMembers(l.track->devices, d).empty()) return true;
  const InputRead r = mainRead(p, lib, *l.device);
  if (!r.wired || r.overrides || r.reads == meta::Reads::Frequency || r.reads == meta::Reads::Gate || !hasMainOut(p, lib, *l.device)) return false;
  bool asked = false;
  std::optional<SourceRange> out = rangeFromSound(p, d, true, &asked);
  if (asked && !at.perVoice()) out = rangeFromSound(p, d, false);
  return !out || out->lo < 0.0;
}

bool staysBeside(const Project& p, const DeviceLibrary* lib, const Arrival& at, DeviceId d) {
  return !passesSound(p, lib, d, at) && soundIn(p, lib, at.from);
}

Status putBeside(Steps& k, IdSource& ids, const DeviceLibrary* lib, const Arrival& at, DeviceId d, Edit& e) {
  if (std::find(e.beside.begin(), e.beside.end(), d) == e.beside.end()) e.beside.push_back(d);
  const Device* dev = findDevice(k.doc(), d).device;
  if (dev == nullptr) return notFound("device not found");
  const MainPorts mp = portsOf(*dev, lib);
  const WireList& ws = wiresOf(k.doc());
  const bool fed = std::any_of(ws.begin(), ws.end(), [&](const Wire& w) { return intoMain(w, d, mp); });
  std::vector<Command> steps;
  if (dev->group.valid() && rackOfChain(k.doc(), *findDevice(k.doc(), d).track, dev->group)) steps.push_back(SetDeviceGroup{d, {}});
  if (!fed && mainRead(k.doc(), lib, *dev).processes()) {
    std::vector<Wire> from, taps;
    for (const Wire& w : at.from) outside(k.doc(), w, from);
    for (const Wire& w : from) {
      Wire x = mainLink(ids, End{d, {}}, End{d, {}});
      setFrom(x, w);
      if (std::none_of(taps.begin(), taps.end(), [&](const Wire& t) { return t.sameEnds(x); }) && SoundFinder(k.doc(), lib).carries(x))
        taps.push_back(std::move(x));
    }
    for (Wire& x : taps) steps.push_back(AddWire{std::move(x)});
  }
  return k.addAll(steps);
}

EditResult healed(const Project& p, IdSource& ids, DeviceId d, EditResult e) {
  if (!e || e->empty()) return e;
  const DeviceLoc l = findDevice(p, d);
  if (l.device == nullptr) return e;
  const DeviceId chain = l.device->group;
  const int32_t slot = mainPath(p, *l.track).indexOf(d);
  Arrival at;
  if (slot >= 0) {
    at = arrivesOnPath(p, *l.track, static_cast<uint32_t>(slot));
  } else if (const std::optional<RackInfo> r = chain.valid() ? rackOfChain(p, *l.track, chain) : std::nullopt) {
    const std::vector<const Device*>& in = r->findChain(chain)->devices;
    const auto it = std::find_if(in.begin(), in.end(), [&](const Device* x) { return x->id == d; });
    if (it == in.end() || playsTheNotes(p, *l.track, *l.device)) return e;
    at = arrivesInChain(p, chain, static_cast<uint32_t>(it - in.begin()));
  }
  if (at.from.empty() || !passesSound(p, nullptr, d, at)) return e;
  Steps k(p);
  PQ_DOC_TRY(k.add(e));
  if (!staysBeside(k.doc(), nullptr, at, d)) return e;
  PQ_DOC_TRY(slot >= 0 ? detach(k, ids, nullptr, d) : outOfChain(k, ids, chain, d));
  PQ_DOC_TRY(putBeside(k, ids, nullptr, at, d, *e));
  batchOf(*e).commands = std::move(k.commands);
  return e;
}

}  // namespace detail

bool outputUnwired(const Project& p, DeviceId device) {
  const WireList& ws = wiresOf(p);
  return std::none_of(ws.begin(), ws.end(), [&](const Wire& w) {
    return !w.normal && fromDevice(w) && inOrIs(p, w.from, device) && !(toDevice(w) && inOrIs(p, w.to, device));
  });
}

EditResult dropOnPath(const Project& p, IdSource& ids, const DeviceLibrary* lib, DeviceId device, uint32_t slot) {
  const DeviceLoc l = findDevice(p, device);
  if (l.device == nullptr) return notFound("device not found");
  if (!mainPath(p, *l.track).contains(device))
    if (const Arrival at = arrivesOnPath(p, *l.track, slot); staysBeside(p, lib, at, device)) {
      Edit e = makeEdit("Insert on Path");
      e.devices.push_back(device);
      Steps k(p);
      PQ_DOC_TRY(putBeside(k, ids, lib, at, device, e));
      batchOf(e).commands = std::move(k.commands);
      return e;
    }
  return insertOnPath(p, ids, device, slot);
}

namespace {

// The blocks of `devices` that are not inside another one of them, once each.
std::vector<DeviceId> topsOf(const Project& p, std::span<const DeviceId> devices) {
  std::vector<DeviceId> out;
  for (const DeviceId d : devices) {
    if (findDevice(p, d).device == nullptr || std::find(out.begin(), out.end(), d) != out.end()) continue;
    if (std::none_of(devices.begin(), devices.end(), [&](DeviceId g) { return within(p, d, g); })) out.push_back(d);
  }
  return out;
}

// How sure the place is: what the edit refuses. By hand (Tab, Z and the menus on a cable): only what the notes rule forbids.
enum class Care : uint8_t { ByHand, Pointed, Guessed };

EditResult intoSeries(const Project& p, IdSource& ids, const DeviceLibrary* lib, std::span<const DeviceId> devices,
                      const SeriesPlace& at, Care care, const SeriesEnds& ends, const char* label) {
  Edit e = makeEdit(label);
  e.devices = topsOf(p, devices);
  // They and all that is in them, once: it is asked of both ends of every cable of the project.
  std::vector<uint32_t> moving;
  for (const DeviceId d : e.devices) {
    moving.push_back(d.value);
    if (const DeviceLoc l = findDevice(p, d); isGroupDevice(*l.device))
      for (const Device* m : groupMembersDeep(l.track->devices, d)) moving.push_back(m->id.value);
  }
  std::sort(moving.begin(), moving.end());
  auto inSet = [&](DeviceId x) { return std::binary_search(moving.begin(), moving.end(), x.value); };
  const Device& first = *findDevice(p, ends.in).device;
  // Where: the cables it takes over, and the group and track that hold them.
  WireContainer home;
  const Device* block = nullptr;
  MainPorts bp;
  Wire old;
  if (at.kind == SeriesPlace::Kind::IntoWire) {
    const Wire* w = findWire(p, at.wire);
    if (w == nullptr) return notFound("wire not found");
    old = *w;
    if ((fromDevice(old) && inSet(old.from)) || (toDevice(old) && inSet(old.to))) return invalid("that cable is the block's own");
    if (old.toRecordInput()) return invalid("an audio track records from that cable: nothing goes into it");
    home = wireContainer(p, old);
  } else if (at.mixer.valid()) {
    if (at.kind != SeriesPlace::Kind::Before) return invalid("nothing goes after a mixer");
    home.track = at.mixer;
  } else {
    const DeviceLoc l = findDevice(p, at.block);
    if (l.device == nullptr) return notFound("device not found");
    if (inSet(at.block)) return invalid("a block does not go beside itself");
    block = l.device;
    bp = mainPortsOf(*block, lib);
    home = {l.track->id, l.device->group};
    if (at.kind == SeriesPlace::Kind::Before ? !mainRead(p, lib, *block).wired : !hasMainOut(p, lib, *block))
      return invalid(at.kind == SeriesPlace::Kind::Before ? "that block has no input" : "that block has no output");
  }
  const Track* track = findTrackPtr(p, home.track);
  if (track == nullptr) return invalid("the cable's track is gone");
  if (home.group.valid() && inSet(home.group)) return invalid("a group does not go into itself");
  if (first.kind == DeviceKind::Instrument && track->kind != TrackKind::Midi)
    return invalid("instruments go on MIDI tracks (the notes are their main input)");
  // The cables a block's side has: into its (or the mixer's) main input, or out of its main output (what an audio track
  // records from it, and a typed value's normal, stay).
  auto taken = [&](const Wire& w) {
    if (w.normal || w.toRecordInput()) return false;
    if (at.kind == SeriesPlace::Kind::IntoWire) return w.id == old.id;
    if (at.kind == SeriesPlace::Kind::After) return outOfMain(w, at.block, bp);
    return at.mixer.valid() ? w.toMixer() && w.mixer == at.mixer && w.param.empty() : intoMain(w, at.block, bp);
  };
  if (at.kind != SeriesPlace::Kind::IntoWire) {  // there already: no edit
    const MainPorts own{mainPortsOf(first, lib).in, mainPortsOf(*findDevice(p, ends.out).device, lib).out};
    bool any = false, all = true;
    for (const Wire& w : wiresOf(p))
      if (taken(w)) any = true, all = all && (at.kind == SeriesPlace::Kind::Before ? outOfMain(w, ends.out, own) : intoMain(w, ends.in, own));
    if (any && all) return e;
  }
  Steps k(p);
  std::vector<Wire> inner;  // the cables among the blocks (put back when a change of group drops one)
  for (const Wire& w : wiresOf(p))
    if (fromDevice(w) && toDevice(w) && inSet(w.from) && inSet(w.to)) inner.push_back(w);
  PQ_DOC_TRY(detach(k, ids, lib, ends.in, ends.out));  // what fed them feeds what they fed
  if (at.kind == SeriesPlace::Kind::IntoWire && findWire(k.doc(), old.id) == nullptr) return invalid("the cable went with the block's own");
  std::vector<Wire> cut;
  for (const Wire& w : wiresOf(k.doc()))
    if (taken(w) && !(fromDevice(w) && inSet(w.from)) && !(toDevice(w) && inSet(w.to))) cut.push_back(w);

  // BR25.E: into a signal path (what leads to a mixer, a rack chain's series) only what lets the sound there out again. What was on a path
  // goes as before, and so does everything on a cable to a knob or inside the user's own groups.
  if (const std::optional<RackInfo> rack = home.group.valid() ? rackOfChain(k.doc(), *findTrackPtr(k.doc(), home.track), home.group) : std::nullopt;
      !cut.empty() && (rack || !home.group.valid()) && !reachesMixer(p, lib, ends.out)) {
    Arrival there;
    for (const Wire& w : cut) {
      const Device* to = toDevice(w) ? findDevice(k.doc(), w.to).device : nullptr;
      if (feedsGroupOut(w, w.to) ? rack.has_value()
          : w.toMixer()          ? w.param.empty()
                                 : to != nullptr && intoMain(w, w.to, portsOf(*to, lib)) && reachesMixer(k.doc(), lib, w.to))
        there.from.push_back(w);
    }
    if (rack) {
      there.voices.reset(), there.chain = home.group, there.in = &k.doc();  // (no step until it is asked)
    } else if (!there.from.empty()) {
      const Track& now = *findTrackPtr(k.doc(), home.track);
      const int32_t i = mainPath(k.doc(), now).indexOf(there.from.front().from);
      there.voices = i >= 0 && arrivesOnPath(k.doc(), now, static_cast<uint32_t>(i) + 1).perVoice();
    }
    // Several go as one: a way through them on which every block does. (Each is asked once: whether it does is the same on every way to it.)
    std::vector<DeviceId> been;
    const auto through = [&](const auto& self, DeviceId d) -> bool {
      if (std::find(been.begin(), been.end(), d) != been.end()) return false;
      been.push_back(d);
      if (!passesSound(k.doc(), lib, d, there)) return false;
      if (d == ends.out) return true;
      const MainPorts mp = portsOf(*findDevice(k.doc(), d).device, lib);
      for (const Wire& w : wiresOf(k.doc()))
        if (outOfMain(w, d, mp) && toDevice(w) && std::find(e.devices.begin(), e.devices.end(), w.to) != e.devices.end() &&
            intoMain(w, w.to, portsOf(*findDevice(k.doc(), w.to).device, lib)) && self(self, w.to))
          return true;
      return false;
    };
    if (soundIn(k.doc(), lib, there.from) && !through(through, ends.in)) {
      Steps b(p);  // (from the document as it is: they stay where they are)
      e.beside = e.devices;
      PQ_DOC_TRY(putBeside(b, ids, lib, there, ends.in, e));
      if (care != Care::ByHand && b.commands.empty()) return invalid("the sound there would not come out of it again: wire its output onto a knob");
      batchOf(e).commands = std::move(b.commands);
      return e;
    }
  }

  // Whether it belongs there: whole notes go through a note device, or into what plays them when a signal is wanted after
  // it; a signal through what processes one. A generator (its main input is a phase, a frequency, a gate, a clock) would
  // replace the signal of the cable: only where the pointer says so, and never what plays whole notes.
  if (care != Care::ByHand) {
    const InputRead mine = mainRead(p, lib, first);
    const bool noteDevice = isNoteDevice(first);
    const bool plays = isGroupDevice(first) ? !mine.processes() && playsWholeNotes(findDevice(p, ends.in).track->devices, first.id)
                                            : first.kind == DeviceKind::Instrument && !isMetaDevice(first);
    const bool guess = care == Care::Guessed || at.kind != SeriesPlace::Kind::IntoWire;
    bool belongs = true;
    for (const Wire& w : cut)
      if (carriesNotes(k.doc(), w))
        belongs = belongs && (noteDevice || (endRead(p, lib, w).processes() && (takesNotes(*findDevice(p, ends.in).track, first) || mine.reads != meta::Reads::Signal)));
      else
        belongs = belongs && !noteDevice && (mine.processes() || (!guess && !plays));
    if (cut.empty()) {  // beside an end nothing is wired to: what it gives the block, or the block gives it
      if (at.kind == SeriesPlace::Kind::Before) belongs = noteDevice != (block == nullptr || mainRead(p, lib, *block).processes());
      else belongs = isNoteDevice(*block) ? noteDevice || plays || mine.reads != meta::Reads::Signal : !noteDevice && !plays;
    }
    if (!belongs) return invalid("its input is not for the signal there");
  }

  for (const DeviceId d : e.devices) {
    if (findDevice(k.doc(), d).track->id != home.track) {
      if (findDevice(k.doc(), d).device->group.valid()) PQ_DOC_TRY(k.add(SetDeviceGroup{d, {}}));
      PQ_DOC_TRY(k.add(MoveDevice{d, home.track, kAppend}));
    }
    if (findDevice(k.doc(), d).device->group != home.group) PQ_DOC_TRY(k.add(SetDeviceGroup{d, home.group}));
  }
  Rewire r;
  for (const Wire& w : inner)
    if (findWire(k.doc(), w.id) == nullptr) r.add.push_back(again(ids, w));
  auto into = [&](const Wire& source) {  // the source's cable, into the first block
    Wire x = mainLink(ids, End{ends.in, {}}, End{ends.in, {}});
    setFrom(x, source);
    x.chain = source.chain;
    return x;
  };
  for (const Wire& w : cut) {
    r.remove.push_back(w.id);
    if (at.kind != SeriesPlace::Kind::After) r.add.push_back(into(w));
    if (at.kind == SeriesPlace::Kind::Before) continue;
    Wire x = again(ids, w);  // on to where the cable went, as it went there
    setFrom(x, ends.out, kMainPort);
    x.normal = false;
    r.add.push_back(x);
  }
  if (at.kind == SeriesPlace::Kind::Before) r.add.push_back(mainLink(ids, End{ends.out, {}}, block != nullptr ? End{at.block, {}} : End{{}, at.mixer}));
  if (at.kind == SeriesPlace::Kind::After) r.add.push_back(mainLink(ids, End{at.block, {}}, End{ends.in, {}}));
  // CX.1: an instrument put before a block nothing feeds, on a track whose notes go nowhere (its instrument was deleted or
  // cut): it takes them, as one added there does (splice).
  if (at.kind == SeriesPlace::Kind::Before && block != nullptr && cut.empty() && !home.group.valid())
    if (const Track& now = *findTrackPtr(k.doc(), home.track);
        now.kind == TrackKind::Midi && notesEndIn(k.doc(), now, first) && mainPath(k.doc(), now).blocks.empty())
      r.add.push_back(mainLink(ids, End{{}, home.track}, End{ends.in, {}}));
  // AR.1 (wire_types.h): the notes rule on the cables it makes (a note device goes only into a notes cable, and nothing but
  // one into a cable between two notes ports); put there by a gesture, the declared types too.
  for (const Wire& w : r.add)
    if (const WireClash c = care == Care::ByHand ? notesWireClash(k.doc(), w) : declaredWireClash(k.doc(), w, lib); c != WireClash::None)
      return invalid(std::string(wireClashText(c)));
  PQ_DOC_TRY(applyRewire(k, r));
  batchOf(e).commands = std::move(k.commands);
  return e;
}

}  // namespace

std::optional<SeriesEnds> seriesEnds(const Project& p, const DeviceLibrary* lib, std::span<const DeviceId> devices) {
  const std::vector<DeviceId> tops = topsOf(p, devices);
  SeriesEnds out;
  for (const DeviceId d : tops) {
    const Device& dev = *findDevice(p, d).device;
    const MainPorts mp = mainPortsOf(dev, lib);
    bool fed = false, feeds = false;  // by / into another of them
    for (const Wire& w : wiresOf(p)) {
      if (tops.size() < 2) break;
      auto other = [&](DeviceId x) {
        return std::any_of(tops.begin(), tops.end(), [&](DeviceId t) { return t != d && (x == t || within(p, x, t)); });
      };
      fed = fed || (intoMain(w, d, mp) && fromDevice(w) && other(w.from));
      feeds = feeds || (outOfMain(w, d, mp) && toDevice(w) && other(w.to));
    }
    if (!fed && mainRead(p, lib, dev).wired) {
      if (out.in.valid()) return std::nullopt;
      out.in = d;
    }
    if (!feeds && hasMainOut(p, lib, dev)) {
      if (out.out.valid()) return std::nullopt;
      out.out = d;
    }
  }
  if (!out.in.valid() || !out.out.valid()) return std::nullopt;
  return out;
}

EditResult placeInSeries(const Project& p, IdSource& ids, const DeviceLibrary* lib, std::span<const DeviceId> devices,
                         const SeriesPlace& at) {
  const std::optional<SeriesEnds> ends = seriesEnds(p, lib, devices);
  if (!ends) return invalid(devices.size() == 1 ? "it needs an input and an output" : "together they need one input and one output");
  return intoSeries(p, ids, lib, devices, at, at.guessed ? Care::Guessed : Care::Pointed, *ends, devices.size() == 1 ? "Move Block" : "Move Blocks");
}

EditResult spliceIntoWire(const Project& p, IdSource& ids, const DeviceLibrary* lib, DeviceId device, WireId wire) {
  if (findDevice(p, device).device == nullptr) return notFound("device not found");
  SeriesPlace at;
  at.wire = wire;
  return intoSeries(p, ids, lib, std::span<const DeviceId>(&device, 1), at, Care::ByHand, SeriesEnds{device, device}, "Splice");
}

}  // namespace pq::doc::ops
