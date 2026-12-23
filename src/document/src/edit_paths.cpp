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
#include "pq/document/wire_types.h"
#include "pq/document/edit_devices.h"

namespace pq::doc::ops {

using namespace detail;

namespace detail {

Steps::Steps(const Project& p) : snap_(std::make_shared<const Project>(p)) {}

Status Steps::add(const Command& c) {
  ChangeSet cs;
  auto next = apply(snap_, c, cs);
  if (!next) return std::move(next).error();
  snap_ = std::move(*next);
  commands.push_back(c);
  return ok();
}

Status Steps::add(const EditResult& e) {
  if (!e) return e.error();
  return addAll(e->batch().commands);
}

Status Steps::addAll(std::span<const Command> steps) {
  if (steps.empty()) return ok();
  if (steps.size() == 1) return add(steps.front());
  ChangeSet cs;
  auto next = doc::detail::applyAll(snap_, steps, cs);
  if (!next) return std::move(next).error();
  snap_ = std::move(*next);
  commands.insert(commands.end(), steps.begin(), steps.end());
  return ok();
}

Status Steps::addBlocks(TrackId track, const BlockSet& set) {
  std::vector<Command> steps;
  steps.reserve(set.devices.size() + set.wires.size());
  for (const DevicePtr& d : set.devices) steps.push_back(AddDevice{track, d, kAppend});
  for (const Wire& w : set.wires) steps.push_back(AddWire{w});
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
      return l.track == &t && l.device != nullptr && !takesNotes(t, *l.device) ? at : DeviceId{};
    }
    if (!in->from.valid() || !in->mainLink()) return {};
    at = in->from;
  }
  return {};
}
}  // namespace

Status splice(Steps& k, IdSource& ids, TrackId track, DeviceId device, uint32_t slot) {
  const Track* t = findTrackPtr(k.doc(), track);
  if (t == nullptr) return notFound("track not found");
  const MainPath path = mainPath(k.doc(), *t);
  if (path.contains(device)) return ok();  // already on it
  // AP.2 (note_devices.h): the notes reach the notes link's stages first — a note device goes no further than the end
  // of the path's note run (after the stages there, before the first block that takes the notes), any other block
  // no earlier than it.
  if (const DeviceLoc dl = findDevice(k.doc(), device); dl.device != nullptr) {
    const uint32_t run = noteRun(path);
    slot = isNoteDevice(*dl.device) ? std::min(slot, run) : std::max(slot, run);
  }
  const End self{device, {}};
  auto leftBy = [&]() -> DeviceId {
    const Track* now = findTrackPtr(k.doc(), track);
    const DeviceLoc dl = findDevice(k.doc(), device);
    if (now->kind != TrackKind::Midi || dl.device == nullptr || isNoteDevice(*dl.device) || !takesNotes(*now, *dl.device)) return {};
    return unfedHead(k.doc(), *now, device);
  };
  if (path.links.empty()) {  // no path at all: the source → it → the mixer
    PQ_DOC_TRY(k.add(AddWire{mainLink(ids, End{{}, track}, self)}));
    // BR22.C: an instrument goes before the effects a deleted one left on the way to the mixer.
    if (const DeviceId head = leftBy(); head.valid()) return k.add(AddWire{mainLink(ids, self, End{head, {}})});
    return k.add(AddWire{mainLink(ids, self, End{{}, track})});
  }
  const size_t at = std::min<size_t>(slot, path.blocks.size());
  if (at < path.links.size()) {  // the link into that slot: link.from → it → link.to
    const Wire* l = findWire(k.doc(), path.links[at]);
    // GU.9 (racks.h): an end that is a rack's chain stands for every chain of it (they stay parallel: the same feeds, the
    // same sums; AQ.7: both ends, between two racks in a row).
    const auto endsLike = [&](const End& e) {
      std::vector<End> out;
      if (e.device.valid())
        if (const std::optional<RackInfo> r = rackOfChain(k.doc(), *t, e.device))
          for (const RackChain& c : r->chains) out.push_back(End{c.id, {}});
      if (out.empty()) out.push_back(e);
      return out;
    };
    const std::vector<End> from = endsLike(endFrom(*l)), to = endsLike(endTo(*l));
    const auto among = [](const std::vector<End>& v, const End& e) {
      return std::any_of(v.begin(), v.end(), [&](const End& x) { return x.device == e.device && x.track == e.track; });
    };
    std::vector<WireId> gone;
    for (const Wire& w : wiresOf(k.doc()))
      if (w.mainLink() && among(from, endFrom(w)) && among(to, endTo(w))) gone.push_back(w.id);
    for (const WireId w : gone) PQ_DOC_TRY(k.add(RemoveWire{w}));
    for (const End& a : from) PQ_DOC_TRY(k.add(AddWire{mainLink(ids, a, self)}));
    for (const End& b : to) PQ_DOC_TRY(k.add(AddWire{mainLink(ids, self, b)}));
    return ok();
  }
  // At the end of a broken path: after its last block; on into the mixer when nothing reaches its main input yet.
  PQ_DOC_TRY(k.add(AddWire{mainLink(ids, End{path.blocks.back()->id, {}}, self)}));
  if (const DeviceId head = leftBy(); head.valid()) return k.add(AddWire{mainLink(ids, self, End{head, {}})});
  for (const Wire& w : wiresOf(k.doc()))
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

Status detach(Steps& k, IdSource& ids, const DeviceLibrary* lib, DeviceId device) {
  const DeviceLoc loc = findDevice(k.doc(), device);
  if (loc.device == nullptr) return notFound("device not found");
  const MainPorts mp = mainPortsOf(*loc.device, lib);
  const bool instrument = !isNoteDevice(*loc.device) && takesNotes(*loc.track, *loc.device);
  std::vector<Wire> sources, targets;
  for (const Wire& w : wiresOf(k.doc())) {
    const bool selfLoop = !w.fromNoteSource() && w.from == device && !w.toMixer() && w.to == device;
    if (selfLoop || w.toRecordInput()) continue;  // (AQ.7: an audio track recording from it only listens: its cable stays)
    if (!w.toMixer() && w.to == device && (w.param.empty() || (!mp.in.empty() && w.param == mp.in))) sources.push_back(w);
    if (!w.fromNoteSource() && w.from == device && (w.port.empty() || (!mp.out.empty() && w.port == mp.out))) targets.push_back(w);
  }
  for (const Wire& w : sources) PQ_DOC_TRY(k.add(RemoveWire{w.id}));
  for (const Wire& w : targets) PQ_DOC_TRY(k.add(RemoveWire{w.id}));
  for (const Wire& s : sources)
    for (const Wire& t : targets) {
      Wire j;
      j.from = s.from;
      j.noteSource = s.noteSource;
      j.port = s.port;
      j.to = t.to;
      j.mixer = t.mixer;
      j.param = t.param;
      j.reducer = t.reducer;
      j.chain = s.chain && t.chain;
      if (j.toMixer()) {  // a mixer takes its own track's blocks and source only
        const Track* src = j.fromNoteSource() ? findTrackPtr(k.doc(), j.noteSource) : findDevice(k.doc(), j.from).track;
        if (src == nullptr || src->id != j.mixer) continue;
      }
      if (j.fromNoteSource() && !j.port.empty() && j.toMixer()) continue;  // a note output is not audio for a mixer
      // BR.L (bug 2026-11-21_12-16-20): a loop through the block and one neighbour (A → device → A) is not joined into
      // A's output onto its own input: that wire is a feedback loop of its own (a VCA at g on itself is a one-pole of
      // gain g / (1 − g z⁻¹)) which nothing in the circuit had, and the report's patch ran away through it.
      // (AQ.7: a group's own In to its Out is no loop: the last device taken out of a group leaves the signal through it.)
      const bool through = j.port == kGroupInPort && j.param == kGroupOutPort;
      if (!j.fromNoteSource() && !j.toMixer() && j.from == j.to && !through) continue;
      if (hasEnds(k.doc(), j)) continue;
      // BR22.C: the notes an instrument played are not joined to what took its sound (an effect: it would play the note's
      // Hz as audio, a loud DC); another instrument or the mixer (silence) keeps the path. A new instrument goes before
      // the effects left (splice).
      // Nor to the mixer (silence: it only keeps an empty track's path) beside another chain that reaches it.
      if (instrument && j.fromNoteSource() && j.mainLink() && j.toMixer())
        if (const Track* home = findTrackPtr(k.doc(), j.mixer); home != nullptr && mainPath(k.doc(), *home).complete) continue;
      if (instrument && j.mainLink() && !j.toMixer()) {
        const DeviceLoc to = findDevice(k.doc(), j.to);
        const Track* src = j.fromNoteSource() ? findTrackPtr(k.doc(), j.noteSource) : nullptr;
        const Device* before = j.fromNoteSource() ? nullptr : findDevice(k.doc(), j.from).device;
        const bool notes = (src != nullptr && src->kind == TrackKind::Midi) || (before != nullptr && isNoteDevice(*before));
        if (notes && to.device != nullptr && !takesNotes(*to.track, *to.device)) continue;
      }
      // GU.9 (racks.h): a parallel branch already joins the two ends (another group fed from the same point and summed
      // into the same one, a rack's other chain): no bypass beside it.
      if (parallelRemains(k.doc(), device, s, t)) continue;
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
    if (findDevice(k.doc(), id).device == nullptr) continue;  // went with a rack or a group removed before it
    PQ_DOC_TRY(detach(k, ids, lib, id));
    PQ_DOC_TRY(k.add(deleteDevices(k.doc(), std::span<const DeviceId>(&id, 1))));
  }
  batchOf(e).commands = std::move(k.commands);
  return e;
}

EditResult takeOffPath(const Project& p, IdSource& ids, const DeviceLibrary* lib, std::span<const DeviceId> devices) {
  Edit e = makeEdit("Take Off Path");
  Steps k(p);
  for (const DeviceId id : devices) {
    const DeviceLoc l = findDevice(k.doc(), id);
    if (l.device == nullptr) return notFound("device not found");
    if (!mainPath(k.doc(), *l.track).contains(id)) continue;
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

EditResult spliceIntoWire(const Project& p, IdSource& ids, const DeviceLibrary* lib, DeviceId device, WireId wire) {
  const Wire* w0 = findWire(p, wire);
  if (w0 == nullptr) return notFound("wire not found");
  const Wire old = *w0;
  const DeviceLoc loc = findDevice(p, device);
  if (loc.device == nullptr) return notFound("device not found");
  if ((!old.fromNoteSource() && old.from == device) || (!old.toMixer() && old.to == device))
    return invalid("that cable is the block's own");
  // The track whose path a link belongs to (a link of another track's path takes the block there).
  const Track* home = old.toMixer() ? findTrackPtr(p, old.mixer)
                      : old.fromNoteSource() ? findTrackPtr(p, old.noteSource)
                                             : findDevice(p, old.from).track;
  if (home == nullptr) home = loc.track;
  if (loc.device->kind == DeviceKind::Instrument && home->kind != TrackKind::Midi)
    return invalid("instruments go on MIDI tracks (the notes are their main input)");
  Edit e = makeEdit("Splice");
  e.devices.push_back(device);
  Steps k(p);
  // Off its own path first (a block of a path is taken out where it is: its neighbours joined).
  if (mainPath(p, *loc.track).contains(device)) PQ_DOC_TRY(detach(k, ids, lib, device));
  if (old.mainLink() && home->id != loc.track->id) PQ_DOC_TRY(k.add(MoveDevice{device, home->id, kAppend}));
  if (findWire(k.doc(), old.id) == nullptr) return invalid("the cable went with the block's own");
  PQ_DOC_TRY(k.add(RemoveWire{old.id}));
  Wire a = mainLink(ids, endFrom(old), End{device, {}});
  a.port = old.port;
  a.tap = old.tap;  // TL.1: a lane's cable keeps where it leaves the lane
  Wire b = mainLink(ids, End{device, {}}, endTo(old));
  b.param = old.param;
  b.reducer = old.reducer;
  // AR.1 (wire_types.h): the notes rule on the two cables it makes (a note device goes only into a notes cable, and
  // nothing but one into a cable between two notes ports).
  for (const Wire* w : {&a, &b})
    if (const WireClash c = notesWireClash(k.doc(), *w); c != WireClash::None) return invalid(std::string(wireClashText(c)));
  PQ_DOC_TRY(k.add(AddWire{a}));
  PQ_DOC_TRY(k.add(AddWire{b}));
  batchOf(e).commands = std::move(k.commands);
  return e;
}

}  // namespace pq::doc::ops
