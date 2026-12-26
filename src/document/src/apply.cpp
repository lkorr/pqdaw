// Command application (T3.4). Each command kind has one apply_ overload below. The pattern is always:
//   1. look up and validate against the input snapshot (nothing copied yet);
//   2. return the input snapshot unchanged if the command would not change anything;
//   3. copy the Project (a handful of pointers and two small vectors), path-copy down to the edited node with
//      mutableTrack()/mutableList(), edit the fresh copies, and record the ChangeSet.
// Nothing reachable from the input snapshot is ever written.

#include <algorithm>
#include <deque>
#include <array>
#include <cmath>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "pq/document/plugin_devices.h"
#include "pq/document/samples.h"
#include "pq/document/audio_clip.h"
#include "pq/document/audio_in.h"
#include "pq/document/circuit_places.h"
#include "pq/document/commands.h"
#include "pq/document/edit_devices.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/modules_math.h"
#include "pq/document/lanes.h"
#include "pq/document/lower.h"
#include "pq/document/note_devices.h"
#include "pq/document/pitch_resolve.h"
#include "pq/document/meta.h"
#include "pq/meta/registry.h"
#include "checks.h"
#include "pq/document/racks.h"
#include "pq/document/wire_types.h"
#include "pq/tuning/mos_regions.h"

namespace pq::doc {

namespace {

using Res = Result<Snapshot>;

using namespace detail;  // validation helpers shared with the project loader (checks.h)

// ---- Path-copying helpers ----------------------------------------------------------------------------------------

std::shared_ptr<Project> copyOf(const Snapshot& s) { return std::make_shared<Project>(*s); }

std::vector<TrackPtr>& rootList(Project& np, TrackList l) { return l == TrackList::Returns ? np.returns : np.tracks; }

// A fresh, mutable copy of the track at `path` installed in np, with all its ancestors copied too.
Track& mutableTrack(Project& np, const TrackPath& path) {
  if (path.list == TrackList::Master) {
    auto c = std::make_shared<Track>(*np.master);
    Track& r = *c;
    np.master = std::move(c);
    return r;
  }
  std::vector<TrackPtr>* list = &rootList(np, path.list);
  Track* raw = nullptr;
  for (uint32_t l = 0; l < path.depth; ++l) {
    auto c = std::make_shared<Track>(*(*list)[path.index[l]]);
    raw = c.get();
    (*list)[path.index[l]] = std::move(c);
    list = &raw->children;
  }
  return *raw;
}

// The child list that `parent` (depth 0 = the root list `l`) owns, made mutable.
std::vector<TrackPtr>& mutableList(Project& np, TrackList l, const TrackPath& parent) {
  if (parent.depth == 0) return rootList(np, l);
  return mutableTrack(np, parent).children;
}

TrackPath rootPath(TrackList l) {
  TrackPath p;
  p.list = l;
  p.depth = 0;
  return p;
}

uint32_t treeHeight(const Track& t) {
  uint32_t h = 0;
  for (const TrackPtr& c : t.children) h = std::max(h, treeHeight(*c));
  return h + 1;
}

bool isAncestorPath(const TrackPath& a, const TrackPath& b) {
  if (a.list != b.list || a.depth >= b.depth) return false;
  for (uint32_t i = 0; i < a.depth; ++i)
    if (a.index[i] != b.index[i]) return false;
  return true;
}

bool pathLess(const TrackPath& a, const TrackPath& b) {
  const uint32_t n = std::min(a.depth, b.depth);
  for (uint32_t i = 0; i < n; ++i)
    if (a.index[i] != b.index[i]) return a.index[i] < b.index[i];
  return a.depth < b.depth;
}

void collectIds(const Track& t, ChangeSet& cs) {
  cs.tracks.push_back(t.id);
  for (const ClipSlot& c : t.clips) cs.clips.push_back(c.id);
  for (const TakeLanePtr& l : t.takes)  // T6.1
    for (const ClipSlot& c : l->clips) cs.clips.push_back(c.id);
  for (const LanePtr& l : t.lanes) cs.lanes.push_back(l->id);
  forEachDeviceIn(t.devices, [&](const Device& d) { cs.devices.push_back(d.id); });
  for (const TrackPtr& c : t.children) collectIds(*c, cs);
}

// The ids of `list`'s devices into `ids`; none may name a device that exists in `p`.
Status checkNewDeviceIds(const Project& p, const std::vector<DevicePtr>& list, std::vector<uint32_t>& ids) {
  std::unordered_set<uint32_t> devices;
  forEachDevice(p, [&](const Device& d, const Track&) { devices.insert(d.id.value); });
  for (const DevicePtr& d : list) {
    if (devices.count(d->id.value) != 0) return invalid("device id already in use");
    ids.push_back(d->id.value);
  }
  return ok();
}

// T4.7: drops the wires touching a removed device (defined with the wire commands below).
void dropWiresOf(Project& np, const std::vector<DeviceId>& gone, ChangeSet& cs, const std::vector<TrackId>& goneTracks = {});

// Rebuilds every track for which fn returns a modified copy (and the ancestors of those), sharing the rest.
// fn: std::optional<Track>(const Track&). Modified tracks are recorded in cs.tracks.
template <class Fn>
TrackPtr rewrite(const TrackPtr& t, Fn& fn, ChangeSet& cs) {
  std::vector<TrackPtr> kids;
  bool kidsChanged = false;
  for (size_t i = 0; i < t->children.size(); ++i) {
    if (TrackPtr r = rewrite(t->children[i], fn, cs)) {
      if (!kidsChanged) {
        kids = t->children;
        kidsChanged = true;
      }
      kids[i] = std::move(r);
    }
  }
  std::optional<Track> mod = fn(*t);
  if (!mod && !kidsChanged) return nullptr;
  Track copy = mod ? std::move(*mod) : Track(*t);
  if (kidsChanged) copy.children = std::move(kids);
  if (mod) cs.tracks.push_back(t->id);
  return std::make_shared<const Track>(std::move(copy));
}

template <class Fn>
void rewriteAll(Project& np, Fn fn, ChangeSet& cs) {
  for (std::vector<TrackPtr>* list : {&np.tracks, &np.returns})
    for (TrackPtr& t : *list)
      if (TrackPtr r = rewrite(t, fn, cs)) t = std::move(r);
  if (np.master)
    if (TrackPtr r = rewrite(np.master, fn, cs)) np.master = std::move(r);
}

// After tracks were removed: drop sends to removed returns and lanes automating them, reset outputs routed to
// removed groups. `removed` is sorted.
void cleanupAfterRemoval(Project& np, const std::vector<TrackId>& removed, ChangeSet& cs) {
  auto gone = [&](TrackId id) { return std::binary_search(removed.begin(), removed.end(), id); };
  rewriteAll(np, [&](const Track& t) -> std::optional<Track> {
    const bool sendGone = std::any_of(t.mixer.sends.begin(), t.mixer.sends.end(),
                                      [&](const Send& s) { return gone(s.target); });
    const bool outGone = t.mixer.output.kind == OutputKind::Track && gone(t.mixer.output.track);
    const bool laneGone = std::any_of(t.lanes.begin(), t.lanes.end(), [&](const LanePtr& l) {
      return l->param.kind == ParamKind::TrackSend && gone(TrackId{l->param.target});
    });
    if (!sendGone && !outGone && !laneGone) return std::nullopt;
    Track c = t;
    std::erase_if(c.mixer.sends, [&](const Send& s) { return gone(s.target); });
    if (outGone) c.mixer.output = Output{};
    std::erase_if(c.lanes, [&](const LanePtr& l) {
      const bool g = l->param.kind == ParamKind::TrackSend && gone(TrackId{l->param.target});
      if (g) cs.lanes.push_back(l->id);
      return g;
    });
    return c;
  }, cs);
}

bool clipLess(const ClipSlot& a, const ClipSlot& b) {
  return a.start() != b.start() ? a.start() < b.start() : a.id < b.id;
}

// One clip list of a track of kind `kind` (its main lane or a take lane): slots matching their clips, of the kind,
// valid, sorted by (start, id). The clip ids go to `ids`.
Status checkClipList(const Project& p, TrackKind kind, const std::vector<ClipSlot>& clips, std::vector<uint32_t>& ids) {
  if (!clips.empty() && kind != TrackKind::Midi && kind != TrackKind::Audio)
    return invalid("only MIDI and audio tracks hold clips");
  for (size_t i = 0; i < clips.size(); ++i) {
    const ClipSlot& c = clips[i];
    if (kind == TrackKind::Audio) {  // T5.3
      if (c.clip || !c.audio || c.audio->id != c.id) return invalid("an audio track's clip slot must hold its audio clip");
      PQ_DOC_TRY(checkAudioClip(p, *c.audio));
    } else {
      if (c.audio || !c.clip || c.clip->id != c.id) return invalid("clip slot does not match its clip");
      PQ_DOC_TRY(checkClip(p, *c.clip));
      PQ_DOC_TRY(checkClipJi(*c.clip));  // T7.13
    }
    if (i > 0 && !clipLess(clips[i - 1], c)) return invalid("clips must be sorted");
    ids.push_back(c.id.value);
  }
  return ok();
}

// T6.1: a take lane for track `t`: its id unused on the track, its clips valid, their ids unique among themselves (the
// caller checks them against the project's). Clip ids go to `ids`.
Status checkTakeLane(const Project& p, const Track& t, const TakeLane& lane, std::vector<uint32_t>& ids) {
  if (!lane.id.valid()) return invalid("take lane has no id");
  if (t.takeIndex(lane.id) >= 0) return invalid("take lane id already on this track");
  for (const LanePtr& l : t.lanes)
    if (l->id == lane.id) return invalid("take lane id already in use");
  const size_t first = ids.size();
  PQ_DOC_TRY(checkClipList(p, t.kind, lane.clips, ids));
  std::vector<uint32_t> mine(ids.begin() + static_cast<std::ptrdiff_t>(first), ids.end());
  std::sort(mine.begin(), mine.end());
  if (std::adjacent_find(mine.begin(), mine.end()) != mine.end()) return invalid("duplicate clip id in take lane");
  return ok();
}

// Validates a track subtree that is about to be inserted. `topLevelKinds` = whether the root is a return.
Status checkSubtree(const Project& p, const Track& t, std::vector<uint32_t>& ids) {
  if (!t.id.valid()) return invalid("track has no id");
  if (findTrackPtr(p, t.id)) return invalid("track id already in use");
  ids.push_back(t.id.value);
  if (t.kind == TrackKind::Master) return invalid("a project has exactly one master track");
  if (!t.children.empty() && t.kind != TrackKind::Group) return invalid("only groups have child tracks");
  if (t.frozen && t.kind != TrackKind::Midi && t.kind != TrackKind::Audio)
    return invalid("only MIDI and audio tracks can be frozen");  // FZ.1
  PQ_DOC_TRY(checkVolume(t.mixer.volumeDb));
  PQ_DOC_TRY(checkParamValue(ParamKind::TrackPan, t.mixer.pan));
  if (!t.mixer.sends.empty() && !trackHasSends(t.kind)) return invalid("this track has no sends");
  for (const Send& s : t.mixer.sends) {
    const Track* target = findTrackPtr(p, s.target);
    if (!target || target->kind != TrackKind::Return) return invalid("send target must be a return track");
    PQ_DOC_TRY(checkVolume(s.levelDb));
  }
  if (t.mixer.output.kind == OutputKind::Track) {
    const Track* g = findTrackPtr(p, t.mixer.output.track);
    if (!g || g->kind != TrackKind::Group) return invalid("output target must be a group track");
  }
  PQ_DOC_TRY(checkAssignment(p, t.tuning));
  PQ_DOC_TRY(checkRecordInputs(t.kind, t.mixer));  // T6.1
  PQ_DOC_TRY(checkNoteInput(t.noteInput));
  std::vector<uint32_t> clipIds;  // T6.1: the main lane's and every take lane's, unique on the track
  PQ_DOC_TRY(checkClipList(p, t.kind, t.clips, clipIds));
  if (!t.takes.empty() && t.kind != TrackKind::Midi && t.kind != TrackKind::Audio)
    return invalid("only MIDI and audio tracks have take lanes");
  {
    Track partial = t;  // each take lane is checked against the ones before it
    partial.takes.clear();
    for (const TakeLanePtr& l : t.takes) {
      if (!l) return invalid("null take lane");
      PQ_DOC_TRY(checkTakeLane(p, partial, *l, clipIds));
      partial.takes.push_back(l);
    }
  }
  if (t.auditionTake.valid() && t.takeIndex(t.auditionTake) < 0) return invalid("the audition take is not a take lane");
  std::sort(clipIds.begin(), clipIds.end());
  if (std::adjacent_find(clipIds.begin(), clipIds.end()) != clipIds.end()) return invalid("duplicate clip id on track");
  for (const LanePtr& l : t.lanes) {
    if (!l || !l->id.valid()) return invalid("lane has no id");
    PQ_DOC_TRY(checkLaneParam(p, t, l->param, l->paramName));
    PQ_DOC_TRY(checkPoints(l->param, l->points));
    if (!std::is_sorted(l->points.begin(), l->points.end(), pointLess)) return invalid("breakpoints must be sorted");
  }
  PQ_DOC_TRY(checkChain(t.kind, t.devices));
  PQ_DOC_TRY(checkNewDeviceIds(p, t.devices, ids));  // unique within the subtree too (one id counter for every entity)
  for (const TrackPtr& c : t.children) {
    if (!c) return invalid("null child track");
    if (c->kind == TrackKind::Return) return invalid("return tracks cannot be grouped");
    PQ_DOC_TRY(checkSubtree(p, *c, ids));
  }
  return ok();
}

// Any lane in the project automating `r` (or using lane id `lane`).
bool laneExists(const Project& p, const ParamRef& r, LaneId lane) {
  bool found = false;
  forEachTrack(p, [&](const Track& t, const Track*) {
    for (const LanePtr& l : t.lanes)
      if (l->param == r || l->id == lane) found = true;
  });
  return found;
}

struct Loc {
  TrackPath path;
  const Track* track;
};
Result<Loc> locate(const Project& p, TrackId id) {
  const auto path = findTrack(p, id);
  if (!path) return notFound("track not found");
  return Loc{*path, &trackAt(p, *path)};
}

void insertClipSorted(std::vector<ClipSlot>& v, ClipSlot s) {
  v.insert(std::upper_bound(v.begin(), v.end(), s, clipLess), std::move(s));
}

// ---- Audio clips (T5.3) ------------------------------------------------------------------------------------------

AudioClipPtr syncedPtr(const Timeline& tl, AudioClip c) {
  return std::make_shared<const AudioClip>(syncedClip(tl, std::move(c)));
}

// Whether clip i's crossfade has no left neighbour reaching its start (model.h AudioClip::crossfadeIn: the neighbour
// ends exactly there, or after it once a tempo increase lengthened a warp-Off clip; M5 review H7).
bool looseCrossfade(const Track& t, size_t i) {
  const ClipSlot& sl = t.clips[i];
  if (!sl.audio || sl.audio->crossfadeIn == 0) return false;
  return i == 0 || t.clips[i - 1].start() >= sl.audio->start || t.clips[i - 1].end() < sl.audio->start;
}

// Drops the crossfades of `t`'s audio clips that lost their left neighbour (in the command that broke it).
void dropLooseCrossfades(Track& t, ChangeSet& cs) {
  if (t.kind != TrackKind::Audio) return;
  for (size_t i = 0; i < t.clips.size(); ++i) {
    ClipSlot& sl = t.clips[i];
    if (!looseCrossfade(t, i)) continue;
    AudioClip c = *sl.audio;
    c.crossfadeIn = 0;
    sl.audio = std::make_shared<const AudioClip>(std::move(c));
    cs.clips.push_back(sl.id);
  }
}

const TuningAssignment& slotTuning(const ClipSlot& s) noexcept { return s.audio ? s.audio->tuning : s.clip->tuning; }

// ---- Tracks --------------------------------------------------------------------------------------------------------

Res apply_(const Snapshot& s, const AddTrack& c, ChangeSet& cs) {
  if (!c.track) return invalid("no track");
  const Project& p = *s;
  std::vector<uint32_t> ids;
  PQ_DOC_TRY(checkSubtree(p, *c.track, ids));
  std::sort(ids.begin(), ids.end());
  if (std::adjacent_find(ids.begin(), ids.end()) != ids.end()) return invalid("duplicate track or device id in subtree");

  TrackList list = TrackList::Main;
  TrackPath parentPath = rootPath(TrackList::Main);
  if (c.track->kind == TrackKind::Return) {
    if (c.parent.valid()) return invalid("return tracks live in the returns list");
    list = TrackList::Returns;
    parentPath = rootPath(TrackList::Returns);
  } else if (c.parent.valid()) {
    Result<Loc> par = locate(p, c.parent);
    if (!par) return std::move(par).error();
    if (par->track->kind != TrackKind::Group || par->path.list != TrackList::Main)
      return invalid("parent must be a group track");
    parentPath = par->path;
  }
  if (parentPath.depth + treeHeight(*c.track) > kMaxTrackDepth) return invalid("groups nested too deeply");

  auto np = copyOf(s);
  std::vector<TrackPtr>& dst = mutableList(*np, list, parentPath);
  const size_t at = std::min<size_t>(c.index, dst.size());
  dst.insert(dst.begin() + static_cast<std::ptrdiff_t>(at), syncedTrack(*s->timeline, c.track));  // T5.3
  PQ_DOC_TRY(checkRouting(*np));
  cs.mark(kChangeStructural);
  collectIds(*c.track, cs);
  if (c.parent.valid()) cs.tracks.push_back(c.parent);
  return Snapshot(std::move(np));
}

// Removes the track at `path` from np (path-copying its parent chain) and returns it.
TrackPtr detach(Project& np, const TrackPath& path) {
  std::vector<TrackPtr>& list = mutableList(np, path.list, path.parent());
  const uint32_t i = path.index[path.depth - 1];
  TrackPtr t = list[i];
  list.erase(list.begin() + i);
  return t;
}

Res apply_(const Snapshot& s, const RemoveTrack& c, ChangeSet& cs) {
  Result<Loc> loc = locate(*s, c.track);
  if (!loc) return std::move(loc).error();
  if (loc->path.list == TrackList::Master) return invalid("the master track cannot be removed");
  auto np = copyOf(s);
  const TrackPtr gone = detach(*np, loc->path);
  ChangeSet removed;
  collectIds(*gone, removed);
  std::vector<TrackId> ids = removed.tracks;
  std::sort(ids.begin(), ids.end());
  cleanupAfterRemoval(*np, ids, cs);
  std::vector<DeviceId> devs = removed.devices;
  std::sort(devs.begin(), devs.end());
  dropWiresOf(*np, devs, cs, ids);  // T4.7: the removed devices' wires go with them (TMM.10-fix2: and their note sources')
  // AU.2: a removed MTS-ESP source falls back to the default tuning (a dangling id would be reused by the next track)
  if (std::binary_search(ids.begin(), ids.end(), np->mtsEspSource)) np->mtsEspSource = TrackId{};
  cs.mark(kChangeStructural);
  cs.merge(removed);
  if (const Track* parent = parentOf(*s, loc->path)) cs.tracks.push_back(parent->id);
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const MoveTrack& c, ChangeSet& cs) {
  const Project& p = *s;
  Result<Loc> loc = locate(p, c.track);
  if (!loc) return std::move(loc).error();
  if (loc->path.list == TrackList::Master) return invalid("the master track cannot be moved");
  TrackPath parentPath = rootPath(loc->path.list);
  if (loc->path.list == TrackList::Returns) {
    if (c.parent.valid()) return invalid("return tracks cannot be grouped");
  } else if (c.parent.valid()) {
    Result<Loc> par = locate(p, c.parent);
    if (!par) return std::move(par).error();
    if (par->track->kind != TrackKind::Group || par->path.list != TrackList::Main)
      return invalid("parent must be a group track");
    if (c.parent == c.track || isAncestorPath(loc->path, par->path))
      return invalid("a group cannot be moved into itself");
    parentPath = par->path;
  }
  const TrackPath oldParent = loc->path.parent();
  const bool sameParent = parentOf(p, loc->path) == (parentPath.depth ? &trackAt(p, parentPath) : nullptr) &&
                          oldParent.list == parentPath.list;
  {
    const std::vector<TrackPtr>& dstList =
        parentPath.depth ? trackAt(p, parentPath).children : (parentPath.list == TrackList::Returns ? p.returns : p.tracks);
    const size_t sizeAfter = dstList.size() - (sameParent ? 1 : 0);
    const size_t at = std::min<size_t>(c.index, sizeAfter);
    if (sameParent && at == loc->path.index[loc->path.depth - 1]) return s;  // no-op
  }
  // parentPath.depth counts levels down to the new parent; the moved subtree hangs below it.
  if (parentPath.depth + treeHeight(*loc->track) > kMaxTrackDepth) return invalid("groups nested too deeply");

  auto np = copyOf(s);
  TrackPtr moving = detach(*np, loc->path);
  TrackPath newParentPath = rootPath(loc->path.list);
  if (c.parent.valid()) newParentPath = *findTrack(*np, c.parent);  // indices may have shifted
  std::vector<TrackPtr>& dst = mutableList(*np, loc->path.list, newParentPath);
  const size_t at = std::min<size_t>(c.index, dst.size());
  dst.insert(dst.begin() + static_cast<std::ptrdiff_t>(at), std::move(moving));
  PQ_DOC_TRY(checkRouting(*np));
  cs.mark(kChangeStructural);
  cs.tracks.push_back(c.track);
  if (const Track* old = parentOf(p, loc->path)) cs.tracks.push_back(old->id);
  if (c.parent.valid()) cs.tracks.push_back(c.parent);
  return Snapshot(std::move(np));
}

// Edits one track in place (copying it and its ancestors). `f(Track&)` returns Status.
template <class F>
Res editTrack(const Snapshot& s, const TrackPath& path, ChangeSet& cs, ChangeFlag flag, F&& f) {
  auto np = copyOf(s);
  Track& t = mutableTrack(*np, path);
  PQ_DOC_TRY(f(t));
  cs.mark(flag);
  cs.tracks.push_back(t.id);
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const RenameTrack& c, ChangeSet& cs) {
  Result<Loc> loc = locate(*s, c.track);
  if (!loc) return std::move(loc).error();
  if (loc->track->name == c.name) return s;
  return editTrack(s, loc->path, cs, kChangeMeta, [&](Track& t) { t.name = c.name; return ok(); });
}

Res apply_(const Snapshot& s, const SetTrackColour& c, ChangeSet& cs) {
  Result<Loc> loc = locate(*s, c.track);
  if (!loc) return std::move(loc).error();
  if (loc->track->colour == c.colour) return s;
  return editTrack(s, loc->path, cs, kChangeMeta, [&](Track& t) { t.colour = c.colour; return ok(); });
}

// Mixer value setters: validate, no-op check, edit, record the ParamRef.
template <class Get, class Set>
Res setMixerParam(const Snapshot& s, TrackId id, ParamKind kind, ChangeSet& cs, Get get, Set set,
                  bool allowMaster) {
  Result<Loc> loc = locate(*s, id);
  if (!loc) return std::move(loc).error();
  if (!allowMaster && loc->track->kind == TrackKind::Master) return invalid("not available on the master track");
  if (get(*loc->track)) return s;  // unchanged
  Res r = editTrack(s, loc->path, cs, kChangeParam, [&](Track& t) { set(t); return ok(); });
  if (r) cs.params.push_back(ParamRef::track(kind, id));
  return r;
}

Res apply_(const Snapshot& s, const SetTrackVolume& c, ChangeSet& cs) {
  PQ_DOC_TRY(checkVolume(c.db));
  return setMixerParam(
      s, c.track, ParamKind::TrackVolume, cs, [&](const Track& t) { return t.mixer.volumeDb == c.db; },
      [&](Track& t) { t.mixer.volumeDb = c.db; }, true);
}

Res apply_(const Snapshot& s, const SetTrackPan& c, ChangeSet& cs) {
  PQ_DOC_TRY(checkParamValue(ParamKind::TrackPan, c.pan));
  return setMixerParam(
      s, c.track, ParamKind::TrackPan, cs, [&](const Track& t) { return t.mixer.pan == c.pan; },
      [&](Track& t) { t.mixer.pan = c.pan; }, true);
}

// TX.pan-laws: structural (the law is the track patch's pan math), so the link recompiles that track alone (its exports
// do not change: no other unit's IR moves).
Res apply_(const Snapshot& s, const SetTrackPanMode& c, ChangeSet& cs) {
  if (static_cast<uint8_t>(c.mode) > static_cast<uint8_t>(PanMode::Stereo)) return invalid("unknown pan law");
  Result<Loc> loc = locate(*s, c.track);
  if (!loc) return std::move(loc).error();
  if (loc->track->mixer.panMode == c.mode) return s;
  return editTrack(s, loc->path, cs, kChangeStructural, [&](Track& t) { t.mixer.panMode = c.mode; return ok(); });
}

Res apply_(const Snapshot& s, const SetTrackMute& c, ChangeSet& cs) {
  return setMixerParam(
      s, c.track, ParamKind::TrackMute, cs, [&](const Track& t) { return t.mixer.mute == c.mute; },
      [&](Track& t) { t.mixer.mute = c.mute; }, false);
}

Res apply_(const Snapshot& s, const SetTrackSolo& c, ChangeSet& cs) {
  return setMixerParam(
      s, c.track, ParamKind::TrackSolo, cs, [&](const Track& t) { return t.mixer.solo == c.solo; },
      [&](Track& t) { t.mixer.solo = c.solo; }, false);
}

// T6.1: Param (the monitor gate of an audio track follows the arm while its monitor is Auto).
Res apply_(const Snapshot& s, const SetTrackArm& c, ChangeSet& cs) {
  Result<Loc> loc = locate(*s, c.track);
  if (!loc) return std::move(loc).error();
  if (loc->track->kind != TrackKind::Midi && loc->track->kind != TrackKind::Audio)
    return invalid("only MIDI and audio tracks can be armed");
  return setMixerParam(
      s, c.track, ParamKind::TrackArm, cs, [&](const Track& t) { return t.mixer.arm == c.arm; },
      [&](Track& t) { t.mixer.arm = c.arm; }, false);
}

// ---- Recording inputs (T6.1) ---------------------------------------------------------------------------------------

Result<Loc> locateRecordable(const Project& p, TrackId id) {
  Result<Loc> loc = locate(p, id);
  if (loc && loc->track->kind != TrackKind::Midi && loc->track->kind != TrackKind::Audio)
    return invalid("only MIDI and audio tracks record");
  return loc;
}

Res apply_(const Snapshot& s, const SetTrackMonitor& c, ChangeSet& cs) {
  if (static_cast<uint8_t>(c.mode) > static_cast<uint8_t>(MonitorMode::Off)) return invalid("unknown monitor mode");
  Result<Loc> loc = locateRecordable(*s, c.track);
  if (!loc) return std::move(loc).error();
  return setMixerParam(
      s, c.track, ParamKind::TrackMonitor, cs, [&](const Track& t) { return t.mixer.monitor == c.mode; },
      [&](Track& t) { t.mixer.monitor = c.mode; }, false);
}

Res apply_(const Snapshot& s, const SetTrackAudioInput& c, ChangeSet& cs) {
  Result<Loc> loc = locate(*s, c.track);
  if (!loc) return std::move(loc).error();
  if (loc->track->kind != TrackKind::Audio) return invalid("only audio tracks have an audio input");
  Mixer m = loc->track->mixer;
  m.audioIn = c.input;
  PQ_DOC_TRY(checkRecordInputs(loc->track->kind, m));
  if (loc->track->mixer.audioIn == c.input) return s;
  // RT.1 (audio_in.h): one source — Ext. In or the cable onto the Audio In (ops::setAudioFrom replaces it).
  if (!c.input.none() && audioInWireOf(*s, c.track) != nullptr) return invalid(std::string(kAudioInOneSource));
  return editTrack(s, loc->path, cs, kChangeStructural, [&](Track& t) { t.mixer.audioIn = c.input; return ok(); });
}

Res apply_(const Snapshot& s, const SetTrackMidiInput& c, ChangeSet& cs) {
  Result<Loc> loc = locate(*s, c.track);
  if (!loc) return std::move(loc).error();
  if (loc->track->kind != TrackKind::Midi) return invalid("only MIDI tracks have a MIDI input");
  Mixer m = loc->track->mixer;
  m.midiIn = c.input;
  PQ_DOC_TRY(checkRecordInputs(loc->track->kind, m));
  if (loc->track->mixer.midiIn == c.input) return s;
  return editTrack(s, loc->path, cs, kChangeMeta, [&](Track& t) { t.mixer.midiIn = c.input; return ok(); });
}

Res apply_(const Snapshot& s, const SetTrackDelay& c, ChangeSet& cs) {
  if (!finiteIn(c.ms, -kMaxTrackDelayMs, kMaxTrackDelayMs)) return invalid("track delay out of range");
  Result<Loc> loc = locate(*s, c.track);
  if (!loc) return std::move(loc).error();
  if (loc->track->kind == TrackKind::Master) return invalid("the master has no track delay");
  if (loc->track->mixer.trackDelayMs == c.ms) return s;
  return editTrack(s, loc->path, cs, kChangeMeta, [&](Track& t) { t.mixer.trackDelayMs = c.ms; return ok(); });
}

Res apply_(const Snapshot& s, const SetNoteInput& c, ChangeSet& cs) {
  PQ_DOC_TRY(checkNoteInput(c.input));
  Result<Loc> loc = locate(*s, c.track);
  if (!loc) return std::move(loc).error();
  if (loc->track->kind != TrackKind::Midi) return invalid("only MIDI tracks take note input");
  if (loc->track->noteInput == c.input) return s;
  // VP.1: a track with a MIDI clip (main or take lane) plays its keys through the note input: a Sequence change.
  bool keyed = false;
  auto scan = [&](const std::vector<ClipSlot>& clips) {
    for (const ClipSlot& slot : clips) keyed = keyed || (slot.clip && slot.clip->mode == NoteClipMode::Midi);
  };
  scan(loc->track->clips);
  for (const TakeLanePtr& lane : loc->track->takes) scan(lane->clips);
  return editTrack(s, loc->path, cs, keyed ? kChangeSequence : kChangeMeta, [&](Track& t) { t.noteInput = c.input; return ok(); });
}

Res apply_(const Snapshot& s, const SetPunch& c, ChangeSet& cs) {
  PQ_DOC_TRY(checkPunch(c.punch));
  if (s->punch == c.punch) return s;
  auto np = copyOf(s);
  np->punch = c.punch;
  cs.mark(kChangeMeta);
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const SetRecordSettings& c, ChangeSet& cs) {
  PQ_DOC_TRY(checkRecordSettings(c.settings));
  if (s->record == c.settings) return s;
  auto np = copyOf(s);
  np->record = c.settings;
  cs.mark(kChangeMeta);
  return Snapshot(std::move(np));
}

// ---- Control mappings (VP.9) --------------------------------------------------------------------------------------

Res apply_(const Snapshot& s, const SetControlMapping& c, ChangeSet& cs) {
  const ControlMapping& m = c.mapping;
  PQ_DOC_TRY(checkControlMapping(*s, m));
  ControlMappingList v = controlMappingsOf(*s);
  auto it = std::lower_bound(v.begin(), v.end(), m.target, [](const ControlMapping& x, const ParamRef& t) { return x.target < t; });
  if (it != v.end() && it->target == m.target) {
    if (*it == m) return s;
    *it = m;
  } else {
    v.insert(it, m);
  }
  auto np = copyOf(s);
  np->controlMappings = std::make_shared<const ControlMappingList>(std::move(v));
  cs.mark(kChangeMeta);
  // VP.4 (plugin_devices.h): a mapping exposes a plugin param (a new param of its patch): a recompile.
  if (const Device* d = findDevice(*s, DeviceId{m.target.owner}).device; d != nullptr && isPluginDevice(*d)) cs.mark(kChangeStructural);
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const RemoveControlMapping& c, ChangeSet& cs) {
  if (findControlMapping(*s, c.target) == nullptr) return s;
  ControlMappingList v = controlMappingsOf(*s);
  std::erase_if(v, [&](const ControlMapping& x) { return x.target == c.target; });
  auto np = copyOf(s);
  np->controlMappings = v.empty() ? nullptr : std::make_shared<const ControlMappingList>(std::move(v));
  cs.mark(kChangeMeta);
  if (const Device* d = findDevice(*s, DeviceId{c.target.owner}).device; d != nullptr && isPluginDevice(*d)) cs.mark(kChangeStructural);  // VP.4
  return Snapshot(std::move(np));
}

// ---- Take lanes (T6.1) ---------------------------------------------------------------------------------------------

Res apply_(const Snapshot& s, const AddTakeLane& c, ChangeSet& cs) {
  if (!c.lane) return invalid("no take lane");
  Result<Loc> loc = locateRecordable(*s, c.track);
  if (!loc) return std::move(loc).error();
  const Track& tr = *loc->track;
  if (c.index != kAppend && c.index > tr.takes.size()) return invalid("take lane index out of range");
  std::vector<uint32_t> ids;
  PQ_DOC_TRY(checkTakeLane(*s, tr, *c.lane, ids));
  // Every clip id is new (project-wide: one id counter for every entity).
  std::unordered_set<uint32_t> used;
  forEachTrack(*s, [&](const Track& t, const Track*) {
    forEachClipSlot(t, [&](const ClipSlot& sl) { used.insert(sl.id.value); });
  });
  for (const uint32_t id : ids)
    if (used.count(id) != 0) return invalid("clip id already in use");
  auto lane = std::make_shared<TakeLane>(*c.lane);
  for (ClipSlot& sl : lane->clips)
    if (sl.audio) sl.audio = syncedPtr(*s->timeline, *sl.audio);  // an Off clip's length; its start stays: still sorted
  auto np = copyOf(s);
  Track& t = mutableTrack(*np, loc->path);
  t.takes.insert(c.index == kAppend ? t.takes.end() : t.takes.begin() + c.index, TakeLanePtr(std::move(lane)));
  cs.mark(kChangeMeta);
  cs.tracks.push_back(c.track);
  for (const ClipSlot& sl : c.lane->clips) cs.clips.push_back(sl.id);
  return Snapshot(std::move(np));
}

struct TakeLoc {
  Loc loc;
  size_t index = 0;
};
Result<TakeLoc> locateTake(const Project& p, TrackId track, LaneId lane) {
  Result<Loc> loc = locateRecordable(p, track);
  if (!loc) return std::move(loc).error();
  const int32_t i = loc->track->takeIndex(lane);
  if (i < 0) return notFound("take lane not found on this track");
  return TakeLoc{*loc, static_cast<size_t>(i)};
}

Res apply_(const Snapshot& s, const RemoveTakeLane& c, ChangeSet& cs) {
  Result<TakeLoc> at = locateTake(*s, c.track, c.lane);
  if (!at) return std::move(at).error();
  const bool auditioned = at->loc.track->auditionTake == c.lane;
  for (const ClipSlot& sl : at->loc.track->takes[at->index]->clips) cs.clips.push_back(sl.id);
  auto np = copyOf(s);
  Track& t = mutableTrack(*np, at->loc.path);
  t.takes.erase(t.takes.begin() + static_cast<std::ptrdiff_t>(at->index));
  if (auditioned) t.auditionTake = LaneId{};
  cs.mark(auditioned ? kChangeSequence : kChangeMeta);
  cs.tracks.push_back(c.track);
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const RenameTakeLane& c, ChangeSet& cs) {
  Result<TakeLoc> at = locateTake(*s, c.track, c.lane);
  if (!at) return std::move(at).error();
  if (at->loc.track->takes[at->index]->name == c.name) return s;
  auto np = copyOf(s);
  Track& t = mutableTrack(*np, at->loc.path);
  auto lane = std::make_shared<TakeLane>(*t.takes[at->index]);
  lane->name = c.name;
  t.takes[at->index] = std::move(lane);
  cs.mark(kChangeMeta);
  cs.tracks.push_back(c.track);
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const SetAuditionTake& c, ChangeSet& cs) {
  Result<Loc> loc = locateRecordable(*s, c.track);
  if (!loc) return std::move(loc).error();
  if (c.lane.valid() && loc->track->takeIndex(c.lane) < 0) return notFound("take lane not found on this track");
  if (loc->track->auditionTake == c.lane) return s;
  for (const ClipSlot& sl : playedClips(*loc->track)) cs.clips.push_back(sl.id);
  auto np = copyOf(s);
  Track& t = mutableTrack(*np, loc->path);
  t.auditionTake = c.lane;
  for (const ClipSlot& sl : playedClips(t)) cs.clips.push_back(sl.id);
  cs.mark(kChangeSequence);
  cs.tracks.push_back(c.track);
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const PromoteTake& c, ChangeSet& cs) {
  Result<TakeLoc> at = locateTake(*s, c.track, c.lane);
  if (!at) return std::move(at).error();
  auto np = copyOf(s);
  Track& t = mutableTrack(*np, at->loc.path);
  auto lane = std::make_shared<TakeLane>(*t.takes[at->index]);
  std::swap(lane->clips, t.clips);
  for (const ClipSlot& sl : t.clips) cs.clips.push_back(sl.id);
  for (const ClipSlot& sl : lane->clips) cs.clips.push_back(sl.id);
  t.takes[at->index] = std::move(lane);
  t.auditionTake = LaneId{};
  cs.mark(kChangeSequence);
  cs.tracks.push_back(c.track);
  return Snapshot(std::move(np));
}

// Finds the send to `target` in a sorted send list (nullptr = implicit default send).
const Send* findSend(const Mixer& m, TrackId target) {
  for (const Send& sd : m.sends)
    if (sd.target == target) return &sd;
  return nullptr;
}
// Sets the send to `target`, dropping the entry when it equals the default (so equal mixers compare equal).
void storeSend(Mixer& m, Send v) {
  std::erase_if(m.sends, [&](const Send& x) { return x.target == v.target; });
  if (v.levelDb == kMinVolumeDb && !v.preFader) return;
  m.sends.insert(std::upper_bound(m.sends.begin(), m.sends.end(), v,
                                  [](const Send& a, const Send& b) { return a.target < b.target; }),
                 v);
}

Result<Loc> locateSend(const Project& p, TrackId track, TrackId target) {
  Result<Loc> loc = locate(p, track);
  if (!loc) return loc;
  if (!trackHasSends(loc->track->kind)) return invalid("this track has no sends");
  const Track* t = findTrackPtr(p, target);
  if (!t || t->kind != TrackKind::Return || target == track) return invalid("send target must be another return track");
  return loc;
}

Res apply_(const Snapshot& s, const SetSendLevel& c, ChangeSet& cs) {
  PQ_DOC_TRY(checkVolume(c.db));
  Result<Loc> loc = locateSend(*s, c.track, c.target);
  if (!loc) return std::move(loc).error();
  const Send* cur = findSend(loc->track->mixer, c.target);
  Send v = cur ? *cur : Send{c.target};
  if (v.levelDb == c.db) return s;
  v.levelDb = c.db;
  Res r = editTrack(s, loc->path, cs, kChangeParam, [&](Track& t) { storeSend(t.mixer, v); return ok(); });
  if (r) cs.params.push_back(ParamRef::track(ParamKind::TrackSend, c.track, c.target));
  return r;
}

Res apply_(const Snapshot& s, const SetSendPreFader& c, ChangeSet& cs) {
  Result<Loc> loc = locateSend(*s, c.track, c.target);
  if (!loc) return std::move(loc).error();
  const Send* cur = findSend(loc->track->mixer, c.target);
  Send v = cur ? *cur : Send{c.target};
  if (v.preFader == c.preFader) return s;
  v.preFader = c.preFader;
  return editTrack(s, loc->path, cs, kChangeStructural, [&](Track& t) { storeSend(t.mixer, v); return ok(); });
}

Res apply_(const Snapshot& s, const SetTrackOutput& c, ChangeSet& cs) {
  Result<Loc> loc = locate(*s, c.track);
  if (!loc) return std::move(loc).error();
  if (loc->track->kind == TrackKind::Master) return invalid("the master's output is the device");
  if (c.output.kind == OutputKind::Track) {
    const Track* g = findTrackPtr(*s, c.output.track);
    if (!g || g->kind != TrackKind::Group || g->id == c.track) return invalid("output target must be a group track");
  }
  Output out = c.output;
  if (out.kind != OutputKind::Track) out.track = TrackId{};
  if (loc->track->mixer.output == out) return s;
  Res r = editTrack(s, loc->path, cs, kChangeStructural, [&](Track& t) { t.mixer.output = out; return ok(); });
  if (!r) return r;
  PQ_DOC_TRY(checkRouting(**r));
  return r;
}

Res apply_(const Snapshot& s, const SetTrackActive& c, ChangeSet& cs) {
  Result<Loc> loc = locate(*s, c.track);
  if (!loc) return std::move(loc).error();
  if (loc->track->kind == TrackKind::Master) return invalid("the master track cannot be deactivated");
  if (loc->track->active == c.active) return s;
  return editTrack(s, loc->path, cs, kChangeStructural, [&](Track& t) { t.active = c.active; return ok(); });
}

// FZ.1: a MIDI / audio track, or every one inside a group (one path copy per track that changes).
Res apply_(const Snapshot& s, const SetTrackFrozen& c, ChangeSet& cs) {
  Result<Loc> loc = locate(*s, c.track);
  if (!loc) return std::move(loc).error();
  const TrackKind k = loc->track->kind;
  if (k == TrackKind::Master || k == TrackKind::Return) return invalid("only MIDI and audio tracks can be frozen");
  std::vector<TrackId> targets;
  auto collect = [&](auto& self, const Track& t) -> void {
    if ((t.kind == TrackKind::Midi || t.kind == TrackKind::Audio) && t.frozen != c.frozen) targets.push_back(t.id);
    for (const TrackPtr& ch : t.children) self(self, *ch);
  };
  collect(collect, *loc->track);
  if (targets.empty()) return s;
  auto np = copyOf(s);
  for (const TrackId id : targets) {
    mutableTrack(*np, *findTrack(*np, id)).frozen = c.frozen;
    cs.tracks.push_back(id);
  }
  cs.mark(kChangeStructural);
  return Snapshot(std::move(np));
}

// FZ.4: MIDI <-> audio in place, on a track holding nothing of its kind (commands.h SetTrackKind).
Res apply_(const Snapshot& s, const SetTrackKind& c, ChangeSet& cs) {
  Result<Loc> loc = locate(*s, c.track);
  if (!loc) return std::move(loc).error();
  const Track& t = *loc->track;
  const auto clipKind = [](TrackKind k) { return k == TrackKind::Midi || k == TrackKind::Audio; };
  if (!clipKind(t.kind) || !clipKind(c.kind)) return invalid("only MIDI and audio tracks change kind");
  if (t.kind == c.kind) return s;
  if (t.frozen) return invalid("a frozen track cannot change kind");
  if (!t.clips.empty() || !t.takes.empty()) return invalid("a track changes kind only without clips or take lanes");
  for (const Wire& w : wiresOf(*s)) {
    if (w.noteSource == c.track && w.port != kMainPort) return invalid("a cable leaves the track's note outputs");
    if (w.noteSource == c.track && !w.toMixer()) return invalid("its source plays a block");  // FZ.x-fix
  }
  return editTrack(s, loc->path, cs, kChangeStructural, [&](Track& n) {
    n.kind = c.kind;
    n.auditionTake = LaneId{};
    if (c.kind == TrackKind::Audio) {  // what only the other kind has (model.h Mixer: midiIn on MIDI tracks only, …)
      n.mixer.midiIn = MidiInput{};
      n.noteInput = NoteInput{};
    } else {
      n.mixer.audioIn = AudioInput{};
    }
    return ok();
  });
}

Res apply_(const Snapshot& s, const SetTrackTuning& c, ChangeSet& cs) {
  Result<Loc> loc = locate(*s, c.track);
  if (!loc) return std::move(loc).error();
  if (loc->track->kind != TrackKind::Midi && loc->track->kind != TrackKind::Group)
    return invalid("only MIDI and group tracks have a tuning");
  PQ_DOC_TRY(checkAssignment(*s, c.tuning));
  if (loc->track->tuning == c.tuning) return s;
  Res r = editTrack(s, loc->path, cs, kChangeStructural, [&](Track& t) { t.tuning = c.tuning; return ok(); });
  if (r && c.tuning.mode == TuningMode::Main) cs.tunings.push_back(c.tuning.main);
  return r;
}

Res apply_(const Snapshot& s, const GroupTracks& c, ChangeSet& cs) {
  const Project& p = *s;
  if (!c.group || c.group->kind != TrackKind::Group || !c.group->children.empty() || !c.group->clips.empty())
    return invalid("the new group must be an empty group track");
  if (c.tracks.empty()) return invalid("nothing to group");
  std::vector<uint32_t> ids;
  PQ_DOC_TRY(checkSubtree(p, *c.group, ids));
  std::vector<Loc> sel;
  for (TrackId id : c.tracks) {
    Result<Loc> loc = locate(p, id);
    if (!loc) return std::move(loc).error();
    if (loc->path.list != TrackList::Main) return invalid("only tracks in the main tree can be grouped");
    sel.push_back(*loc);
  }
  std::sort(sel.begin(), sel.end(), [](const Loc& a, const Loc& b) { return pathLess(a.path, b.path); });
  uint32_t height = 0;
  for (size_t i = 0; i < sel.size(); ++i) {
    if (i > 0 && sel[i].track == sel[i - 1].track) return invalid("a track is listed twice");
    for (size_t j = 0; j < sel.size(); ++j)
      if (isAncestorPath(sel[j].path, sel[i].path)) return invalid("a selected track is inside another selected group");
    height = std::max(height, treeHeight(*sel[i].track));
  }
  const TrackPath insertParent = sel.front().path.parent();
  const uint32_t insertIndex = sel.front().path.index[sel.front().path.depth - 1];
  if (insertParent.depth + 1 + height > kMaxTrackDepth) return invalid("groups nested too deeply");

  auto np = copyOf(s);
  auto group = std::make_shared<Track>(*c.group);
  // Detach in reverse tree order so earlier paths stay valid.
  for (size_t i = sel.size(); i-- > 0;) {
    group->children.insert(group->children.begin(), detach(*np, sel[i].path));
    if (const Track* parent = parentOf(p, sel[i].path)) cs.tracks.push_back(parent->id);
  }
  // The insertion parent comes before every selected track in tree order and is not one of them, so its path is
  // unchanged by the detaches; so is the insertion index (all later selections sit after it).
  std::vector<TrackPtr>& dst = mutableList(*np, TrackList::Main, insertParent);
  dst.insert(dst.begin() + insertIndex, TrackPtr(std::move(group)));
  PQ_DOC_TRY(checkRouting(*np));
  cs.mark(kChangeStructural);
  cs.tracks.push_back(c.group->id);
  for (const Loc& l : sel) cs.tracks.push_back(l.track->id);
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const UngroupTracks& c, ChangeSet& cs) {
  Result<Loc> loc = locate(*s, c.group);
  if (!loc) return std::move(loc).error();
  if (loc->track->kind != TrackKind::Group) return invalid("not a group track");
  auto np = copyOf(s);
  const TrackPtr group = detach(*np, loc->path);
  std::vector<TrackPtr>& dst = mutableList(*np, TrackList::Main, loc->path.parent());
  const uint32_t at = loc->path.index[loc->path.depth - 1];
  dst.insert(dst.begin() + at, group->children.begin(), group->children.end());
  cleanupAfterRemoval(*np, {c.group}, cs);
  // AU.2: the group's own devices and its sum → mixer wire go with it, as in RemoveTrack (the loader rejects wires
  // naming a track that no longer exists).
  std::vector<DeviceId> devs;
  forEachDeviceIn(group->devices, [&](const Device& d) { devs.push_back(d.id); });
  std::sort(devs.begin(), devs.end());
  dropWiresOf(*np, devs, cs, {c.group});
  PQ_DOC_TRY(checkRouting(*np));
  cs.mark(kChangeStructural);
  cs.tracks.push_back(c.group);
  for (const TrackPtr& k : group->children) cs.tracks.push_back(k->id);
  for (const LanePtr& l : group->lanes) cs.lanes.push_back(l->id);
  if (const Track* parent = parentOf(*s, loc->path)) cs.tracks.push_back(parent->id);
  return Snapshot(std::move(np));
}

// ---- Clips ---------------------------------------------------------------------------------------------------------

struct ClipLoc {
  TrackPath path;
  const Track* track;
  int32_t index;
  const ClipPtr* clip;   // null pointer inside for an audio clip
  const ClipSlot* slot;
};
Result<ClipLoc> locateClip(const Project& p, const ClipRef& r) {
  Result<Loc> loc = locate(p, r.track);
  if (!loc) return std::move(loc).error();
  const int32_t i = findClipIndex(*loc->track, r.clip);
  if (i < 0) return notFound("clip not found on this track");
  const ClipSlot& slot = loc->track->clips[static_cast<size_t>(i)];
  return ClipLoc{loc->path, loc->track, i, &slot.clip, &slot};
}

// Replaces one clip. f(const NoteClip&) → Result<ClipPtr>, nullptr = unchanged.
template <class F>
Res editClip(const Snapshot& s, const ClipRef& r, ChangeSet& cs, ChangeFlag flag, F&& f) {
  Result<ClipLoc> loc = locateClip(*s, r);
  if (!loc) return std::move(loc).error();
  if (!*loc->clip) return invalid("not a note clip");
  Result<ClipPtr> nc = f(**loc->clip);
  if (!nc) return std::move(nc).error();
  if (!*nc) return s;
  auto np = copyOf(s);
  Track& t = mutableTrack(*np, loc->path);
  const auto i = static_cast<size_t>(loc->index);
  if ((*nc)->start != (*loc->clip)->start) {
    ClipSlot moved{r.clip, std::move(*nc), nullptr, t.clips[i].take};
    t.clips.erase(t.clips.begin() + static_cast<std::ptrdiff_t>(i));
    insertClipSorted(t.clips, std::move(moved));
  } else {
    t.clips[i].clip = std::move(*nc);
  }
  cs.mark(flag);
  cs.tracks.push_back(r.track);
  cs.clips.push_back(r.clip);
  return Snapshot(std::move(np));
}

// Clip header edits (no note changes): copy, modify, validate.
template <class F>
Res editClipHeader(const Snapshot& s, const ClipRef& r, ChangeSet& cs, ChangeFlag flag, F&& modify) {
  return editClip(s, r, cs, flag, [&](const NoteClip& old) -> Result<ClipPtr> {
    NoteClip c = withNotes(old, old.notes);
    modify(c);
    if (c == old) return ClipPtr{};
    PQ_DOC_TRY(checkClip(*s, c));
    return ClipPtr(std::make_shared<const NoteClip>(std::move(c)));
  });
}

// T5.3: edits one audio clip. modify(AudioClip&) → Status; the result is synced (Off length), validated, re-sorted, and
// the track's loose crossfades dropped. Unchanged → no-op.
template <class F>
Res editAudio(const Snapshot& s, const ClipRef& r, ChangeSet& cs, ChangeFlag flag, F&& modify) {
  Result<ClipLoc> loc = locateClip(*s, r);
  if (!loc) return std::move(loc).error();
  const ClipSlot& slot = *loc->slot;
  if (!slot.audio) return invalid("not an audio clip");
  AudioClip c = *slot.audio;
  PQ_DOC_TRY(modify(c));
  c = syncedClip(*s->timeline, std::move(c));
  if (c == *slot.audio) return s;
  if (c.id != r.clip) return invalid("a clip's id cannot change");
  PQ_DOC_TRY(checkAudioClip(*s, c));
  auto np = copyOf(s);
  Track& t = mutableTrack(*np, loc->path);
  const auto i = static_cast<size_t>(loc->index);
  auto nc = std::make_shared<const AudioClip>(std::move(c));
  if (nc->start != slot.audio->start) {
    ClipSlot moved{r.clip, nullptr, std::move(nc), t.clips[i].take};
    t.clips.erase(t.clips.begin() + static_cast<std::ptrdiff_t>(i));
    insertClipSorted(t.clips, std::move(moved));
  } else {
    t.clips[i].audio = std::move(nc);
  }
  cs.mark(flag);
  cs.tracks.push_back(r.track);
  cs.clips.push_back(r.clip);
  return Snapshot(std::move(np));
}

// A header field both clip kinds have (name, colour, active, start): set(auto& clip) on a copy.
template <class F>
Res editEither(const Snapshot& s, const ClipRef& r, ChangeSet& cs, ChangeFlag flag, F&& set) {
  Result<ClipLoc> loc = locateClip(*s, r);
  if (!loc) return std::move(loc).error();
  if (loc->slot->audio)
    return editAudio(s, r, cs, flag, [&](AudioClip& a) {
      set(a);
      return ok();
    });
  return editClipHeader(s, r, cs, flag, [&](NoteClip& n) { set(n); });
}

Res apply_(const Snapshot& s, const AddClip& c, ChangeSet& cs) {
  if (c.audio) {  // T5.3
    if (c.clip) return invalid("a clip is either a note clip or an audio clip");
    Result<Loc> loc = locate(*s, c.track);
    if (!loc) return std::move(loc).error();
    if (loc->track->kind != TrackKind::Audio) return invalid("audio clips live on audio tracks");
    PQ_DOC_TRY(checkAudioClip(*s, *c.audio));
    if (findClipIndex(*loc->track, c.audio->id) >= 0) return invalid("clip id already on this track");
    auto np = copyOf(s);
    Track& t = mutableTrack(*np, loc->path);
    insertClipSorted(t.clips, ClipSlot{c.audio->id, nullptr, syncedPtr(*s->timeline, *c.audio), c.take});
    cs.mark(kChangeSequence);
    cs.tracks.push_back(c.track);
    cs.clips.push_back(c.audio->id);
    return Snapshot(std::move(np));
  }
  if (!c.clip) return invalid("no clip");
  Result<Loc> loc = locate(*s, c.track);
  if (!loc) return std::move(loc).error();
  if (loc->track->kind != TrackKind::Midi) return invalid("note clips live on MIDI tracks");
  PQ_DOC_TRY(checkClip(*s, *c.clip));
  PQ_DOC_TRY(checkClipJi(*c.clip));  // T7.13
  if (findClipIndex(*loc->track, c.clip->id) >= 0) return invalid("clip id already on this track");
  auto np = copyOf(s);
  Track& t = mutableTrack(*np, loc->path);
  insertClipSorted(t.clips, ClipSlot{c.clip->id, c.clip, nullptr, c.take});
  cs.mark(kChangeSequence);
  cs.tracks.push_back(c.track);
  cs.clips.push_back(c.clip->id);
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const RemoveClip& c, ChangeSet& cs) {
  Result<ClipLoc> loc = locateClip(*s, c.clip);
  if (!loc) return std::move(loc).error();
  auto np = copyOf(s);
  Track& t = mutableTrack(*np, loc->path);
  t.clips.erase(t.clips.begin() + loc->index);
  cs.mark(kChangeSequence);
  cs.tracks.push_back(c.clip.track);
  cs.clips.push_back(c.clip.clip);
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const MoveClip& c, ChangeSet& cs) {
  PQ_DOC_TRY(checkTick(c.start, "clip start"));
  if (c.toTrack == c.clip.track || !c.toTrack.valid()) {
    return editEither(s, c.clip, cs, kChangeSequence, [&](auto& n) { n.start = c.start; });
  }
  Result<ClipLoc> loc = locateClip(*s, c.clip);
  if (!loc) return std::move(loc).error();
  Result<Loc> to = locate(*s, c.toTrack);
  if (!to) return std::move(to).error();
  ClipSlot moved = *loc->slot;
  if (moved.audio) {  // T5.3
    if (to->track->kind != TrackKind::Audio) return invalid("audio clips live on audio tracks");
    moved.audio = std::make_shared<const AudioClip>(audioMovedTo(*s->timeline, *moved.audio, c.start));
  } else {
    if (to->track->kind != TrackKind::Midi) return invalid("note clips live on MIDI tracks");
    if (moved.clip->start != c.start) {
      NoteClip n = withNotes(*moved.clip, moved.clip->notes);
      n.start = c.start;
      moved.clip = std::make_shared<const NoteClip>(std::move(n));
    }
  }
  auto np = copyOf(s);
  Track& from = mutableTrack(*np, loc->path);
  from.clips.erase(from.clips.begin() + loc->index);
  Track& dst = mutableTrack(*np, to->path);  // paths are unchanged: only clip lists were edited
  insertClipSorted(dst.clips, std::move(moved));
  cs.mark(kChangeSequence);
  cs.tracks.push_back(c.clip.track);
  cs.tracks.push_back(c.toTrack);
  cs.clips.push_back(c.clip.clip);
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const SetClipBounds& c, ChangeSet& cs) {
  return editClipHeader(s, c.clip, cs, kChangeSequence, [&](NoteClip& n) {
    n.start = c.start;
    n.length = c.length;
    n.contentStart = c.contentStart;
  });
}

Res apply_(const Snapshot& s, const SetClipLoop& c, ChangeSet& cs) {
  return editClipHeader(s, c.clip, cs, kChangeSequence, [&](NoteClip& n) { n.loop = c.loop; });
}

Res apply_(const Snapshot& s, const SetClipTuning& c, ChangeSet& cs) {
  if (Result<ClipLoc> loc = locateClip(*s, c.clip); loc && loc->slot->audio) {  // T5.3: runtime data of the player
    PQ_DOC_TRY(checkAssignment(*s, c.tuning));
    Res r = editAudio(s, c.clip, cs, kChangeSequence, [&](AudioClip& a) {
      a.tuning = c.tuning;
      return ok();
    });
    if (r && *r != s && c.tuning.mode == TuningMode::Main) cs.tunings.push_back(c.tuning.main);
    return r;
  }
  Res r = editClipHeader(s, c.clip, cs, kChangeStructural, [&](NoteClip& n) { n.tuning = c.tuning; });
  if (r && *r != s && c.tuning.mode == TuningMode::Main) cs.tunings.push_back(c.tuning.main);
  return r;
}

Res apply_(const Snapshot& s, const RenameClip& c, ChangeSet& cs) {
  return editEither(s, c.clip, cs, kChangeMeta, [&](auto& n) { n.name = c.name; });
}

Res apply_(const Snapshot& s, const SetClipColour& c, ChangeSet& cs) {
  return editEither(s, c.clip, cs, kChangeMeta, [&](auto& n) { n.colour = c.colour; });
}

Res apply_(const Snapshot& s, const SetClipSignature& c, ChangeSet& cs) {
  return editClipHeader(s, c.clip, cs, kChangeMeta, [&](NoteClip& n) { n.signature = c.signature; });
}

Res apply_(const Snapshot& s, const SetClipFundamental& c, ChangeSet& cs) {
  return editClipHeader(s, c.clip, cs, kChangeMeta, [&](NoteClip& n) { n.fundamental = c.fundamental; });
}


Res apply_(const Snapshot& s, const SetClipActive& c, ChangeSet& cs) {
  return editEither(s, c.clip, cs, kChangeSequence, [&](auto& n) { n.active = c.active; });
}

Res apply_(const Snapshot& s, const SetAudioClip& c, ChangeSet& cs) {
  if (!c.audio) return invalid("no clip");
  Res r = editAudio(s, c.clip, cs, kChangeSequence, [&](AudioClip& a) {
    a = *c.audio;
    return ok();
  });
  if (r && *r != s && c.audio->sample.valid()) cs.samples.push_back(c.audio->sample);
  return r;
}

// ---- Samples (T5.3) ----------------------------------------------------------------------------------------------

bool sampleUsed(const Project& p, SampleId id) {
  bool used = false;
  forEachTrack(p, [&](const Track& t, const Track*) {
    forEachClipSlot(t, [&](const ClipSlot& sl) {  // T6.1: take lanes too
      if (sl.audio && sl.audio->sample == id) used = true;
    });
  });
  std::vector<uint32_t> metas;  // SM.2: a Sampler's sample
  forEachDevice(p, [&](const Device& d, const Track&) { metaSamplesOf(d, metas); });
  return used || std::find(metas.begin(), metas.end(), id.value) != metas.end();
}

Res apply_(const Snapshot& s, const AddSample& c, ChangeSet& cs) {
  PQ_DOC_TRY(checkSampleRef(c.sample));
  if (findSample(*s, c.sample.id)) return invalid("sample id already in use");
  auto np = copyOf(s);
  SampleList list = samplesOf(*s);
  list.insert(std::lower_bound(list.begin(), list.end(), c.sample.id,
                               [](const SampleRef& a, SampleId b) { return a.id < b; }),
              c.sample);
  np->samples = std::make_shared<const SampleList>(std::move(list));
  cs.mark(kChangeMeta);
  cs.samples.push_back(c.sample.id);
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const RemoveSample& c, ChangeSet& cs) {
  if (!findSample(*s, c.sample)) return notFound("sample not found");
  if (sampleUsed(*s, c.sample)) return invalid("the sample is still played by an audio clip or a Sampler");
  auto np = copyOf(s);
  SampleList list = samplesOf(*s);
  std::erase_if(list, [&](const SampleRef& r) { return r.id == c.sample; });
  np->samples = list.empty() ? nullptr : std::make_shared<const SampleList>(std::move(list));
  cs.mark(kChangeMeta);
  cs.samples.push_back(c.sample);
  return Snapshot(std::move(np));
}

// Re-derives the Off clips of every audio track (after a tempo map or sample rate change); `only`: just those playing
// that sample. Touched tracks and clips go to `cs`; returns whether any changed.
bool resyncAudioClips(Project& np, ChangeSet& cs, SampleId only = {}) {
  bool any = false;
  const Timeline& tl = *np.timeline;
  rewriteAll(np, [&](const Track& t) -> std::optional<Track> {
    if (t.kind != TrackKind::Audio) return std::nullopt;
    std::optional<Track> copy;
    for (size_t i = 0; i < t.clips.size(); ++i) {
      const ClipSlot& sl = t.clips[i];
      if (!sl.audio || sl.audio->warp != AudioWarp::Off || (only.valid() && sl.audio->sample != only)) continue;
      AudioClip c = syncedClip(tl, *sl.audio);
      if (c == *sl.audio) continue;
      if (!copy) copy = t;
      copy->clips[i].audio = std::make_shared<const AudioClip>(std::move(c));
      cs.clips.push_back(sl.id);
    }
    for (size_t k = 0; k < t.takes.size(); ++k) {  // T6.1: take lanes keep their Off clips' seconds too
      std::shared_ptr<TakeLane> lane;
      for (size_t i = 0; i < t.takes[k]->clips.size(); ++i) {
        const ClipSlot& sl = t.takes[k]->clips[i];
        if (!sl.audio || sl.audio->warp != AudioWarp::Off || (only.valid() && sl.audio->sample != only)) continue;
        AudioClip c = syncedClip(tl, *sl.audio);
        if (c == *sl.audio) continue;
        if (!lane) lane = std::make_shared<TakeLane>(*t.takes[k]);
        lane->clips[i].audio = std::make_shared<const AudioClip>(std::move(c));
        cs.clips.push_back(sl.id);
      }
      if (!lane) continue;
      if (!copy) copy = t;
      copy->takes[k] = std::move(lane);
    }
    if (!copy) return std::nullopt;
    any = true;
    return copy;
  }, cs);
  return any;
}

Res apply_(const Snapshot& s, const SetSample& c, ChangeSet& cs) {
  const SampleRef* old = findSample(*s, c.sample.id);
  if (!old) return notFound("sample not found");
  PQ_DOC_TRY(checkSampleRef(c.sample));
  if (*old == c.sample) return s;
  auto np = copyOf(s);
  SampleList list = samplesOf(*s);
  for (SampleRef& r : list)
    if (r.id == c.sample.id) r = c.sample;
  np->samples = std::make_shared<const SampleList>(std::move(list));
  cs.mark(kChangeMeta);
  cs.samples.push_back(c.sample.id);
  if (old->rate != c.sample.rate && resyncAudioClips(*np, cs, c.sample.id)) cs.mark(kChangeSequence);
  return Snapshot(std::move(np));
}

// ---- Notes ---------------------------------------------------------------------------------------------------------

ClipPtr clipWith(const NoteClip& old, NoteSeq seq) {
  return std::make_shared<const NoteClip>(withNotes(old, std::move(seq)));
}

Res apply_(const Snapshot& s, const AddNotes& c, ChangeSet& cs) {
  if (c.notes.empty()) return s;
  std::vector<uint32_t> ids;
  ids.reserve(c.notes.size());
  for (const Note& n : c.notes) {
    PQ_DOC_TRY(validateNote(n));
    ids.push_back(n.id.value);
  }
  std::sort(ids.begin(), ids.end());
  if (std::adjacent_find(ids.begin(), ids.end()) != ids.end()) return invalid("duplicate note id");
  Res r = editClip(s, c.clip, cs, kChangeSequence, [&](const NoteClip& old) -> Result<ClipPtr> {
    for (const Note& n : c.notes) {
      if (old.notes.find(keyOf(n))) return invalid("note already in the clip");
      PQ_DOC_TRY(checkNoteInMode(n, old.mode));  // VP.1
    }
    return clipWith(old, old.notes.withInserted(c.notes));
  });
  if (r)
    for (const Note& n : c.notes) cs.notes.push_back(n.id);
  return r;
}

Res apply_(const Snapshot& s, const RemoveNotes& c, ChangeSet& cs) {
  if (c.notes.empty()) return s;
  std::vector<NoteKey> keys;
  Res r = editClip(s, c.clip, cs, kChangeSequence, [&](const NoteClip& old) -> Result<ClipPtr> {
    keys.reserve(c.notes.size());
    for (const NoteKey& k : c.notes) {
      const Note* n = old.notes.locate(k);
      if (!n) return notFound("note not found");
      keys.push_back(keyOf(*n));
    }
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    NoteClip n = withNotes(old, old.notes.withRemoved(keys));
    std::vector<NoteId> gone;
    if (old.curves || old.groups || old.written || old.converted) {
      gone.reserve(keys.size());
      for (const NoteKey& k : keys) gone.push_back(k.id);
      std::sort(gone.begin(), gone.end());
    }
    auto isGone = [&](NoteId id) { return std::binary_search(gone.begin(), gone.end(), id); };
    if (old.groups && std::ranges::any_of(*old.groups, [&](const JiGroup& g) { return isGone(g.anchor); })) {
      // T7.13: a group goes with its anchor (the builders promote a member first: reanchorWithout).
      JiGroupList kept;
      for (const JiGroup& g : *old.groups)
        if (!isGone(g.anchor)) kept.push_back(g);
      n.groups = kept.empty() ? nullptr : std::make_shared<const JiGroupList>(std::move(kept));
    }
    if (old.written && std::ranges::any_of(*old.written, [&](const NoteWritten& w) { return isGone(w.note); })) {
      NoteWrittenList kept;
      for (const NoteWritten& w : *old.written)
        if (!isGone(w.note)) kept.push_back(w);
      n.written = kept.empty() ? nullptr : std::make_shared<const NoteWrittenList>(std::move(kept));
    }
    if (old.converted && std::ranges::any_of(*old.converted, [&](const NoteConverted& w) { return isGone(w.note); })) {
      NoteConvertedList kept;  // VP.1
      for (const NoteConverted& w : *old.converted)
        if (!isGone(w.note)) kept.push_back(w);
      n.converted = kept.empty() ? nullptr : std::make_shared<const NoteConvertedList>(std::move(kept));
    }
    if (old.curves) {
      // A removed note's curves go with it; T7.11a: so does every bend to or from it (NoteBend: a bend never
      // names a note that is gone). One pass over the curve list; copied only when something changes.
      bool any = false;
      for (const NoteCurves& nc : *old.curves)
        any = any || isGone(nc.note) || (nc.bendIn.set() && isGone(nc.bendIn.other)) ||
              (nc.bendOut.set() && isGone(nc.bendOut.other));
      if (any) {
        NoteCurveList kept;
        kept.reserve(old.curves->size());
        for (const NoteCurves& nc : *old.curves) {
          if (isGone(nc.note)) continue;
          kept.push_back(nc);
          NoteCurves& k = kept.back();
          if (k.bendIn.set() && isGone(k.bendIn.other)) k.bendIn = {};
          if (k.bendOut.set() && isGone(k.bendOut.other)) k.bendOut = {};
          if (k.empty()) kept.pop_back();
        }
        n.curves = kept.empty() ? nullptr : std::make_shared<const NoteCurveList>(std::move(kept));
      }
    }
    return ClipPtr(std::make_shared<const NoteClip>(std::move(n)));
  });
  if (r)
    for (const NoteKey& k : keys) cs.notes.push_back(k.id);
  return r;
}

// Shared by the note-changing commands: f(const Note& old) → Result<Note> (the new value) for each addressed
// note; unchanged notes are skipped; nothing changed → no-op.
template <class F>
Res editNotes(const Snapshot& s, const ClipRef& clip, std::span<const NoteKey> notes, ChangeSet& cs, F&& f) {
  std::vector<NoteKey> rem;
  std::vector<Note> ins;
  Res r = editClip(s, clip, cs, kChangeSequence, [&](const NoteClip& old) -> Result<ClipPtr> {
    for (const NoteKey& k : notes) {
      const Note* n = old.notes.locate(k);
      if (!n) return notFound("note not found");
      Result<Note> m = f(*n);
      if (!m) return std::move(m).error();
      if (*m == *n) continue;
      if (m->id != n->id) return invalid("a note's id cannot change");
      PQ_DOC_TRY(validateNote(*m));
      PQ_DOC_TRY(checkNoteInMode(*m, old.mode));  // VP.1
      rem.push_back(keyOf(*n));
      ins.push_back(*m);
    }
    if (rem.empty()) return ClipPtr{};
    std::vector<NoteKey> sorted = rem;
    std::sort(sorted.begin(), sorted.end());
    if (std::adjacent_find(sorted.begin(), sorted.end()) != sorted.end()) return invalid("a note is listed twice");
    return clipWith(old, old.notes.edited(rem, ins));
  });
  if (r && *r != s)
    for (const Note& n : ins) cs.notes.push_back(n.id);
  return r;
}

Res apply_(const Snapshot& s, const UpdateNotes& c, ChangeSet& cs) {
  std::vector<NoteKey> keys;
  keys.reserve(c.updates.size());
  for (const NoteUpdate& u : c.updates) keys.push_back(u.key);
  size_t i = 0;
  return editNotes(s, c.clip, keys, cs, [&](const Note&) -> Result<Note> { return c.updates[i++].note; });
}

Res apply_(const Snapshot& s, const MoveNote& c, ChangeSet& cs) {
  return editNotes(s, c.clip, {&c.note, 1}, cs, [&](const Note& n) -> Result<Note> {
    Note m = n;
    m.start = c.start;
    m.pitch = c.pitch;
    return m;
  });
}

Res apply_(const Snapshot& s, const ResizeNote& c, ChangeSet& cs) {
  return editNotes(s, c.clip, {&c.note, 1}, cs, [&](const Note& n) -> Result<Note> {
    Note m = n;
    m.length = c.length;
    return m;
  });
}

Res apply_(const Snapshot& s, const SetNoteProperty& c, ChangeSet& cs) {
  return editNotes(s, c.clip, c.notes, cs, [&](const Note& n) -> Result<Note> {
    Note m = n;
    switch (c.property) {
      case NoteProperty::Velocity: m.velocity = c.value; break;
      case NoteProperty::ReleaseVelocity: m.releaseVelocity = c.value; break;
      case NoteProperty::Chance: m.chance = c.value; break;
      case NoteProperty::VelocityRange: m.velocityRange = c.value; break;
      case NoteProperty::Enabled:
        m.flags = c.value != 0.0f ? (m.flags & ~static_cast<uint32_t>(kNoteDisabled)) : (m.flags | kNoteDisabled);
        break;
    }
    return m;
  });
}

// VP.1: the mode, the converted notes and the converted table in one step.
Res apply_(const Snapshot& s, const SetClipMode& c, ChangeSet& cs) {
  std::vector<NoteId> changed;
  Res r = editClip(s, c.clip, cs, kChangeSequence, [&](const NoteClip& old) -> Result<ClipPtr> {
    std::vector<NoteKey> rem;
    std::vector<Note> ins;
    rem.reserve(c.updates.size());
    ins.reserve(c.updates.size());
    for (const NoteUpdate& u : c.updates) {
      const Note* n = old.notes.locate(u.key);
      if (!n) return notFound("note not found");
      if (u.note.id != n->id) return invalid("a note's id cannot change");
      if (u.note == *n) continue;
      PQ_DOC_TRY(validateNote(u.note));
      rem.push_back(keyOf(*n));
      ins.push_back(u.note);
    }
    std::vector<NoteKey> sorted = rem;
    std::sort(sorted.begin(), sorted.end());
    if (std::adjacent_find(sorted.begin(), sorted.end()) != sorted.end()) return invalid("a note is listed twice");
    NoteConvertedList list = c.converted;
    std::sort(list.begin(), list.end(), [](const NoteConverted& a, const NoteConverted& b) { return a.note < b.note; });
    for (size_t i = 1; i < list.size(); ++i)
      if (list[i - 1].note == list[i].note) return invalid("two converted identities for one note");
    if (old.mode == c.mode && rem.empty() && std::ranges::equal(list, notesConvertedOf(old))) return ClipPtr{};
    NoteClip n = withNotes(old, rem.empty() ? old.notes : old.notes.edited(rem, ins));
    n.mode = c.mode;
    n.converted = list.empty() ? nullptr : std::make_shared<const NoteConvertedList>(std::move(list));
    PQ_DOC_TRY(checkClipMode(n));  // every note fits the new mode; the table only in Midi, valid
    if (n.converted) {
      std::vector<NoteId> need;
      need.reserve(n.converted->size());
      for (const NoteConverted& w : *n.converted) need.push_back(w.note);  // sorted, unique
      size_t found = 0;
      for (const Note& x : n.notes) found += std::binary_search(need.begin(), need.end(), x.id) ? 1 : 0;
      if (found != need.size()) return notFound("a converted identity's note is not in the clip");
    }
    for (const Note& x : ins) changed.push_back(x.id);
    return ClipPtr(std::make_shared<const NoteClip>(std::move(n)));
  });
  if (r && *r != s)
    for (const NoteId id : changed) cs.notes.push_back(id);
  return r;
}

// ---- JI groups, written identities and note curves (T7.13) ---------------------------------------------------------

Res apply_(const Snapshot& s, const SetJiGroups& c, ChangeSet& cs) {
  std::vector<JiGroupId> changed;
  Res r = editClip(s, c.clip, cs, kChangeSequence, [&](const NoteClip& old) -> Result<ClipPtr> {
    JiGroupList list = c.groups;
    std::sort(list.begin(), list.end(), [](const JiGroup& a, const JiGroup& b) { return a.id < b.id; });
    const std::span<const JiGroup> have = jiGroupsOf(old);
    if (std::ranges::equal(list, have)) return ClipPtr{};
    for (size_t i = 1; i < list.size(); ++i)
      if (list[i - 1].id == list[i].id) return invalid("two JI groups with one id");
    PQ_DOC_TRY(checkJiGroups(list));
    PQ_DOC_TRY(checkJiNotes(old, list, {}));
    for (size_t i = 0, j = 0; i < have.size() || j < list.size();) {  // added, removed or changed
      if (j >= list.size() || (i < have.size() && have[i].id < list[j].id)) changed.push_back(have[i++].id);
      else if (i >= have.size() || list[j].id < have[i].id) changed.push_back(list[j++].id);
      else {
        if (!(have[i] == list[j])) changed.push_back(list[j].id);
        ++i, ++j;
      }
    }
    NoteClip n = withNotes(old, old.notes);
    n.groups = list.empty() ? nullptr : std::make_shared<const JiGroupList>(std::move(list));
    return ClipPtr(std::make_shared<const NoteClip>(std::move(n)));
  });
  if (r && *r != s)
    for (const JiGroupId id : changed) cs.jiGroups.push_back(id);
  return r;
}

Res apply_(const Snapshot& s, const SetNotesWritten& c, ChangeSet& cs) {
  std::vector<NoteId> changed;
  Res r = editClip(s, c.clip, cs, kChangeSequence, [&](const NoteClip& old) -> Result<ClipPtr> {
    NoteWrittenList list = c.written;
    std::sort(list.begin(), list.end(), [](const NoteWritten& a, const NoteWritten& b) { return a.note < b.note; });
    const std::span<const NoteWritten> have = notesWrittenOf(old);
    if (std::ranges::equal(list, have)) return ClipPtr{};
    for (size_t i = 1; i < list.size(); ++i)
      if (list[i - 1].note == list[i].note) return invalid("two written identities for one note");
    PQ_DOC_TRY(checkNotesWritten(list));
    PQ_DOC_TRY(checkJiNotes(old, {}, list));
    for (size_t i = 0, j = 0; i < have.size() || j < list.size();) {
      if (j >= list.size() || (i < have.size() && have[i].note < list[j].note)) changed.push_back(have[i++].note);
      else if (i >= have.size() || list[j].note < have[i].note) changed.push_back(list[j++].note);
      else {
        if (!(have[i] == list[j])) changed.push_back(list[j].note);
        ++i, ++j;
      }
    }
    NoteClip n = withNotes(old, old.notes);
    n.written = list.empty() ? nullptr : std::make_shared<const NoteWrittenList>(std::move(list));
    return ClipPtr(std::make_shared<const NoteClip>(std::move(n)));
  });
  if (r && *r != s)
    for (const NoteId id : changed) cs.notes.push_back(id);
  return r;
}

Res apply_(const Snapshot& s, const SetNoteCurve& c, ChangeSet& cs) {
  NoteId id;
  Res r = editClip(s, c.clip, cs, kChangeSequence, [&](const NoteClip& old) -> Result<ClipPtr> {
    const Note* note = old.notes.locate(c.note);
    if (!note) return notFound("note not found");
    id = note->id;
    PQ_DOC_TRY(checkCurve(c.pitch, "note curve"));
    const NoteCurves* have = findNoteCurves(old, id);
    if (have ? have->pitch == c.pitch : c.pitch.empty()) return ClipPtr{};
    NoteCurveList list(noteCurvesOf(old).begin(), noteCurvesOf(old).end());
    const auto it = std::lower_bound(list.begin(), list.end(), id, [](const NoteCurves& o, NoteId x) { return o.note < x; });
    if (have) {
      it->pitch = c.pitch;  // the bends stay (T7.11a)
      if (it->empty()) list.erase(it);
    } else {
      list.insert(it, NoteCurves{id, c.pitch});
    }
    NoteClip n = withNotes(old, old.notes);
    n.curves = list.empty() ? nullptr : std::make_shared<const NoteCurveList>(std::move(list));
    return ClipPtr(std::make_shared<const NoteClip>(std::move(n)));
  });
  if (r && *r != s) cs.notes.push_back(id);
  return r;
}

// T7.11a (M13): every record in one merge with the clip's (sorted) curve list — one list copy per command.
Res apply_(const Snapshot& s, const SetNoteCurves& c, ChangeSet& cs) {
  if (c.curves.empty()) return s;
  std::vector<NoteId> changed;
  Res r = editClip(s, c.clip, cs, kChangeSequence, [&](const NoteClip& old) -> Result<ClipPtr> {
    std::vector<const NoteCurves*> in;
    in.reserve(c.curves.size());
    for (const NoteCurves& nc : c.curves) in.push_back(&nc);
    std::sort(in.begin(), in.end(), [](const NoteCurves* a, const NoteCurves* b) { return a->note < b->note; });
    // Which of the ids the records name are notes of the clip: one pass over the notes (a NoteSeq is ordered by
    // start, not id) against the few ids needed, O(notes · log records) without copying the clip's ids.
    std::vector<NoteId> need;
    need.reserve(in.size() * 3);
    for (const NoteCurves* nc : in) {
      need.push_back(nc->note);
      if (nc->bendIn.set()) need.push_back(nc->bendIn.other);
      if (nc->bendOut.set()) need.push_back(nc->bendOut.other);
    }
    std::sort(need.begin(), need.end());
    need.erase(std::unique(need.begin(), need.end()), need.end());
    std::vector<uint8_t> found(need.size(), 0);
    for (const Note& n : old.notes) {
      const auto it = std::lower_bound(need.begin(), need.end(), n.id);
      if (it != need.end() && *it == n.id) found[static_cast<size_t>(it - need.begin())] = 1;
    }
    auto has = [&](NoteId id) {
      return found[static_cast<size_t>(std::lower_bound(need.begin(), need.end(), id) - need.begin())] != 0;
    };
    for (size_t i = 0; i < in.size(); ++i) {
      const NoteCurves& nc = *in[i];
      if (i > 0 && in[i - 1]->note == nc.note) return invalid("two curve records for one note");
      PQ_DOC_TRY(checkNoteCurveRecord(nc));
      if (!has(nc.note)) return notFound("note not found");
      if (nc.bendIn.set() && !has(nc.bendIn.other)) return notFound("the note a bend glides from is not in the clip");
      if (nc.bendOut.set() && !has(nc.bendOut.other)) return notFound("the note a bend glides to is not in the clip");
    }
    const std::span<const NoteCurves> have = noteCurvesOf(old);
    NoteCurveList list;
    list.reserve(have.size() + in.size());
    size_t i = 0, j = 0;
    while (i < have.size() || j < in.size()) {
      if (j >= in.size() || (i < have.size() && have[i].note < in[j]->note)) {
        list.push_back(have[i++]);
        continue;
      }
      const NoteCurves& nc = *in[j++];
      const bool same = i < have.size() && have[i].note == nc.note;
      if (same ? !(have[i] == nc) : !nc.empty()) changed.push_back(nc.note);
      if (same) ++i;
      if (!nc.empty()) list.push_back(nc);
    }
    if (changed.empty()) return ClipPtr{};
    NoteClip n = withNotes(old, old.notes);
    n.curves = list.empty() ? nullptr : std::make_shared<const NoteCurveList>(std::move(list));
    return ClipPtr(std::make_shared<const NoteClip>(std::move(n)));
  });
  if (r && *r != s)
    for (const NoteId id : changed) cs.notes.push_back(id);
  return r;
}

// ---- Automation ----------------------------------------------------------------------------------------------------

Res apply_(const Snapshot& s, const AddAutomationLane& c, ChangeSet& cs) {
  if (!c.lane || !c.lane->id.valid()) return invalid("lane has no id");
  Result<Loc> loc = locate(*s, c.track);
  if (!loc) return std::move(loc).error();
  PQ_DOC_TRY(checkLaneParam(*s, *loc->track, c.lane->param, c.lane->paramName));
  const bool tuningLane = isTuningParamKind(c.lane->param.kind);
  // T3.17-fix3 (M3 review M3): a tuning without a signal (Scala, MODMOS, out-of-range values) has no node for a lane
  // to drive; a new lane on it would play nothing. (A file may still hold one: it loads, and playback says it is
  // inert.)
  if (tuningLane)
    if (const TuningSlot* t = findTuning(*s, TuningId{c.lane->param.owner}); t != nullptr && !hasTuningSignal(t->def))
      return invalid("this tuning has no signal (not an EDO or MOS): its parameters cannot be automated");
  PQ_DOC_TRY(checkPoints(c.lane->param, c.lane->points));
  if (!std::is_sorted(c.lane->points.begin(), c.lane->points.end(), pointLess))
    return invalid("breakpoints must be sorted");
  if (laneExists(*s, c.lane->param, c.lane->id)) return invalid("this parameter already has a lane");
  Res r = editTrack(s, loc->path, cs, kChangeStructural, [&](Track& t) {
    t.lanes.push_back(c.lane);
    return ok();
  });
  if (r) {
    cs.lanes.push_back(c.lane->id);
    if (tuningLane) cs.tunings.push_back(TuningId{c.lane->param.owner});
  }
  return r;
}

Res apply_(const Snapshot& s, const RemoveAutomationLane& c, ChangeSet& cs) {
  Result<Loc> loc = locate(*s, c.track);
  if (!loc) return std::move(loc).error();
  const auto& lanes = loc->track->lanes;
  const auto it = std::find_if(lanes.begin(), lanes.end(), [&](const LanePtr& l) { return l->id == c.lane; });
  if (it == lanes.end()) return notFound("lane not found on this track");
  const auto i = it - lanes.begin();
  Res r = editTrack(s, loc->path, cs, kChangeStructural, [&](Track& t) {
    t.lanes.erase(t.lanes.begin() + i);
    return ok();
  });
  if (r) cs.lanes.push_back(c.lane);
  return r;
}

// Edits one lane's breakpoints. f(std::vector<Breakpoint>&) → Status; unchanged → no-op.
template <class F>
Res editLane(const Snapshot& s, TrackId track, LaneId lane, ChangeSet& cs, F&& f) {
  Result<Loc> loc = locate(*s, track);
  if (!loc) return std::move(loc).error();
  const auto& lanes = loc->track->lanes;
  const auto it = std::find_if(lanes.begin(), lanes.end(), [&](const LanePtr& l) { return l->id == lane; });
  if (it == lanes.end()) return notFound("lane not found on this track");
  AutomationLane nl = **it;
  PQ_DOC_TRY(f(nl.points));
  std::sort(nl.points.begin(), nl.points.end(), pointLess);
  if (nl.points == (*it)->points) return s;
  PQ_DOC_TRY(checkPoints(nl.param, nl.points));
  const auto i = static_cast<size_t>(it - lanes.begin());
  Res r = editTrack(s, loc->path, cs, kChangeAutomation, [&](Track& t) {
    t.lanes[i] = std::make_shared<const AutomationLane>(std::move(nl));
    return ok();
  });
  if (r) cs.lanes.push_back(lane);
  return r;
}

Res apply_(const Snapshot& s, const AddBreakpoints& c, ChangeSet& cs) {
  if (c.points.empty()) return s;
  return editLane(s, c.track, c.lane, cs, [&](std::vector<Breakpoint>& pts) {
    pts.insert(pts.end(), c.points.begin(), c.points.end());
    return ok();
  });
}

Res apply_(const Snapshot& s, const RemoveBreakpoints& c, ChangeSet& cs) {
  if (c.points.empty()) return s;
  return editLane(s, c.track, c.lane, cs, [&](std::vector<Breakpoint>& pts) -> Status {
    for (BreakpointId id : c.points) {
      const auto it = std::find_if(pts.begin(), pts.end(), [&](const Breakpoint& b) { return b.id == id; });
      if (it == pts.end()) return notFound("breakpoint not found");
      pts.erase(it);
    }
    return ok();
  });
}

Res apply_(const Snapshot& s, const UpdateBreakpoints& c, ChangeSet& cs) {
  return editLane(s, c.track, c.lane, cs, [&](std::vector<Breakpoint>& pts) -> Status {
    size_t at = 0;  // (points in the lane's order, a whole lane turned by a drag: each is the next one)
    for (const Breakpoint& u : c.points) {
      if (at >= pts.size() || pts[at].id != u.id)
        at = static_cast<size_t>(std::find_if(pts.begin(), pts.end(), [&](const Breakpoint& b) { return b.id == u.id; }) - pts.begin());
      if (at == pts.size()) return notFound("breakpoint not found");
      pts[at++] = u;
    }
    return ok();
  });
}

// ---- Timeline ------------------------------------------------------------------------------------------------------

Res apply_(const Snapshot& s, const SetTempoMap& c, ChangeSet& cs) {
  Result<TempoMap> map = TempoMap::create(c.points);
  if (!map) return std::move(map).error();
  Timeline tl = *s->timeline;
  tl.tempo = c.points;
  if (tl == *s->timeline) return s;
  tl.tempoMap = std::move(map).value();
  auto np = copyOf(s);
  np->timeline = std::make_shared<const Timeline>(std::move(tl));
  cs.mark(kChangeTimeline);
  if (resyncAudioClips(*np, cs)) cs.mark(kChangeSequence);  // T5.3: warp-Off clips keep their seconds
  return Snapshot(std::move(np));
}

// GR.2: the whole section list. Its tracks (old and new) are the touched tracks.
// ---- Grooves (GL.5, model.h "Grooves") ----

int32_t grooveIndex(const Project& p, GrooveId id) noexcept {
  for (size_t i = 0; i < p.grooves->size(); ++i)
    if ((*p.grooves)[i]->id == id) return static_cast<int32_t>(i);
  return -1;
}

// What a groove warps changed: Sequence + Automation, its users in `tracks`.
void markGrooveUsers(const Project& p, GrooveId g, ChangeSet& cs) {
  cs.mark(kChangeSequence);
  cs.mark(kChangeAutomation);
  for (const TrackId t : grooveUsers(p, g)) cs.tracks.push_back(t);
}

Res apply_(const Snapshot& s, const AddGroove& c, ChangeSet& cs) {
  if (findGroove(*s, c.slot.id)) return invalid("groove id already in use");
  GrooveSlot slot = c.slot;
  std::sort(slot.sections.begin(), slot.sections.end(), [](const GrooveSection& x, const GrooveSection& y) { return x.range.start < y.range.start; });
  PQ_DOC_TRY(checkGrooveSlot(slot));
  auto np = copyOf(s);
  GrooveList list = *s->grooves;
  const auto at = std::lower_bound(list.begin(), list.end(), slot.id, [](const GrooveSlotPtr& g, GrooveId id) { return g->id < id; });
  list.insert(at, std::make_shared<const GrooveSlot>(std::move(slot)));
  np->grooves = std::make_shared<const GrooveList>(std::move(list));
  cs.mark(kChangeMeta);
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const RemoveGroove& c, ChangeSet& cs) {
  const int32_t i = grooveIndex(*s, c.groove);
  if (i < 0) return notFound("groove not found");
  if (s->masterGroove == c.groove) return invalid("the Master groove cannot be removed");
  bool used = false;
  forEachTrack(*s, [&](const Track& t, const Track*) { used = used || (t.groove.mode == GrooveMode::Main && t.groove.main == c.groove); });
  if (used) return invalid("groove is still used by a track");
  auto np = copyOf(s);
  GrooveList list = *s->grooves;
  list.erase(list.begin() + i);
  np->grooves = std::make_shared<const GrooveList>(std::move(list));
  cs.mark(kChangeMeta);
  // GL.7: its automation lanes go with it (wherever they live).
  rewriteAll(*np, [&](const Track& t) -> std::optional<Track> {
    auto doomed = [&](const LanePtr& l) { return isGrooveParamKind(l->param.kind) && l->param.owner == c.groove.value; };
    if (std::none_of(t.lanes.begin(), t.lanes.end(), doomed)) return std::nullopt;
    Track n = t;
    std::erase_if(n.lanes, [&](const LanePtr& l) {
      if (!doomed(l)) return false;
      cs.lanes.push_back(l->id);
      return true;
    });
    cs.mark(kChangeStructural);
    return n;
  }, cs);
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const SetGroove& c, ChangeSet& cs) {
  const int32_t i = grooveIndex(*s, c.slot.id);
  if (i < 0) return notFound("groove not found");
  GrooveSlot slot = c.slot;
  std::sort(slot.sections.begin(), slot.sections.end(), [](const GrooveSection& x, const GrooveSection& y) { return x.range.start < y.range.start; });
  PQ_DOC_TRY(checkGrooveSlot(slot));
  const GrooveSlot& old = *(*s->grooves)[static_cast<size_t>(i)];
  if (slot == old) return s;
  const bool plays = slot.sections != old.sections || slot.enabled != old.enabled;
  auto np = copyOf(s);
  GrooveList list = *s->grooves;
  list[static_cast<size_t>(i)] = std::make_shared<const GrooveSlot>(std::move(slot));
  np->grooves = std::make_shared<const GrooveList>(std::move(list));
  if (plays) markGrooveUsers(*s, c.slot.id, cs);
  else cs.mark(kChangeMeta);
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const SetTrackGroove& c, ChangeSet& cs) {
  Result<Loc> loc = locate(*s, c.track);
  if (!loc) return std::move(loc).error();
  PQ_DOC_TRY(checkGrooveAssignment(*s, c.groove));
  if (loc->track->groove == c.groove) return s;
  Res r = editTrack(s, loc->path, cs, kChangeSequence, [&](Track& t) { t.groove = c.groove; return ok(); });
  if (r) {
    cs.mark(kChangeAutomation);
    struct Under {  // everything under it inherits it
      ChangeSet& cs;
      void operator()(const Track& t) {
        for (const TrackPtr& ch : t.children) {
          cs.tracks.push_back(ch->id);
          (*this)(*ch);
        }
      }
    } under{cs};
    under(*loc->track);
  }
  return r;
}

Res apply_(const Snapshot& s, const SetTimeSignatures& c, ChangeSet& cs) {
  Result<TimeSigMap> map = TimeSigMap::create(c.changes);
  if (!map) return std::move(map).error();
  Timeline tl = *s->timeline;
  tl.signatures = c.changes;
  if (tl == *s->timeline) return s;
  tl.sigMap = std::move(map).value();
  auto np = copyOf(s);
  np->timeline = std::make_shared<const Timeline>(std::move(tl));
  cs.mark(kChangeTimeline);
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const SetLoop& c, ChangeSet& cs) {
  PQ_DOC_TRY(checkTick(c.loop.start, "loop start"));
  PQ_DOC_TRY(checkTick(c.loop.end, "loop end"));
  if (c.loop.end <= c.loop.start) return invalid("loop end must be after loop start");
  if (c.loop == s->loop) return s;
  auto np = copyOf(s);
  np->loop = c.loop;
  cs.mark(kChangeTimeline);
  return Snapshot(std::move(np));
}

bool locatorLess(const Locator& a, const Locator& b) { return a.tick != b.tick ? a.tick < b.tick : a.id < b.id; }

Res setLocators(const Snapshot& s, LocatorList list, LocatorId touched, ChangeSet& cs) {
  std::sort(list.begin(), list.end(), locatorLess);
  if (list == *s->locators) return s;
  auto np = copyOf(s);
  np->locators = std::make_shared<const LocatorList>(std::move(list));
  cs.mark(kChangeMeta);
  cs.locators.push_back(touched);
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const AddLocator& c, ChangeSet& cs) {
  if (!c.locator.id.valid()) return invalid("locator has no id");
  PQ_DOC_TRY(checkTick(c.locator.tick, "locator"));
  for (const Locator& l : *s->locators)
    if (l.id == c.locator.id) return invalid("locator id already in use");
  LocatorList list = *s->locators;
  list.push_back(c.locator);
  return setLocators(s, std::move(list), c.locator.id, cs);
}

Res apply_(const Snapshot& s, const RemoveLocator& c, ChangeSet& cs) {
  LocatorList list = *s->locators;
  if (std::erase_if(list, [&](const Locator& l) { return l.id == c.locator; }) == 0)
    return notFound("locator not found");
  return setLocators(s, std::move(list), c.locator, cs);
}

Res apply_(const Snapshot& s, const UpdateLocator& c, ChangeSet& cs) {
  PQ_DOC_TRY(checkTick(c.locator.tick, "locator"));
  LocatorList list = *s->locators;
  const auto it = std::find_if(list.begin(), list.end(), [&](const Locator& l) { return l.id == c.locator.id; });
  if (it == list.end()) return notFound("locator not found");
  *it = c.locator;
  return setLocators(s, std::move(list), c.locator.id, cs);
}

// ---- Tunings -------------------------------------------------------------------------------------------------------

int32_t tuningIndex(const Project& p, TuningId id) {
  for (size_t i = 0; i < p.tunings->size(); ++i)
    if ((*p.tunings)[i]->id == id) return static_cast<int32_t>(i);
  return -1;
}

// Replaces slot i with `slot` in a copy of the project.
std::shared_ptr<Project> withSlot(const Snapshot& s, size_t i, TuningSlot slot) {
  auto np = copyOf(s);
  TuningList list = *s->tunings;
  list[i] = std::make_shared<const TuningSlot>(std::move(slot));
  np->tunings = std::make_shared<const TuningList>(std::move(list));
  return np;
}

// Removes lanes automating tuning `id` for which keep(kind) is false.
template <class Keep>
void dropTuningLanes(Project& np, TuningId id, Keep keep, ChangeSet& cs) {
  rewriteAll(np, [&](const Track& t) -> std::optional<Track> {
    auto doomed = [&](const LanePtr& l) {
      return isTuningParamKind(l->param.kind) && l->param.owner == id.value && !keep(l->param.kind);
    };
    if (std::none_of(t.lanes.begin(), t.lanes.end(), doomed)) return std::nullopt;
    Track c = t;
    std::erase_if(c.lanes, [&](const LanePtr& l) {
      if (!doomed(l)) return false;
      cs.lanes.push_back(l->id);
      return true;
    });
    return c;
  }, cs);
}

Res apply_(const Snapshot& s, const AddTuning& c, ChangeSet& cs) {
  if (!c.slot.id.valid()) return invalid("tuning has no id");
  if (findTuning(*s, c.slot.id)) return invalid("tuning id already in use");
  PQ_DOC_TRY(checkTuningDef(c.slot.def));
  auto np = copyOf(s);
  TuningList list = *s->tunings;
  list.push_back(std::make_shared<const TuningSlot>(c.slot));
  np->tunings = std::make_shared<const TuningList>(std::move(list));
  cs.mark(kChangeStructural);
  cs.tunings.push_back(c.slot.id);
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const RemoveTuning& c, ChangeSet& cs) {
  const int32_t i = tuningIndex(*s, c.tuning);
  if (i < 0) return notFound("tuning not found");
  if (s->tunings->size() == 1) return invalid("a project needs at least one main tuning");
  if (s->defaultTuning == c.tuning) return invalid("tuning is the project's default");
  bool used = false;
  auto uses = [&](const TuningAssignment& a) { return a.mode == TuningMode::Main && a.main == c.tuning; };
  forEachTrack(*s, [&](const Track& t, const Track*) {
    if (uses(t.tuning)) used = true;
    forEachClipSlot(t, [&](const ClipSlot& cl) {  // T6.1: take lanes too
      if (uses(slotTuning(cl))) used = true;
    });
  });
  if (used) return invalid("tuning is still used by a track or clip");
  auto np = copyOf(s);
  TuningList list = *s->tunings;
  list.erase(list.begin() + i);
  np->tunings = std::make_shared<const TuningList>(std::move(list));
  dropTuningLanes(*np, c.tuning, [](ParamKind) { return false; }, cs);
  cs.mark(kChangeStructural);
  cs.tunings.push_back(c.tuning);
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const RenameTuning& c, ChangeSet& cs) {
  const int32_t i = tuningIndex(*s, c.tuning);
  if (i < 0) return notFound("tuning not found");
  const TuningSlot& old = *(*s->tunings)[static_cast<size_t>(i)];
  if (old.name == c.name) return s;
  TuningSlot n = old;
  n.name = c.name;
  cs.mark(kChangeMeta);
  cs.tunings.push_back(c.tuning);
  return Snapshot(withSlot(s, static_cast<size_t>(i), std::move(n)));
}

Res apply_(const Snapshot& s, const SetTuningColour& c, ChangeSet& cs) {
  const int32_t i = tuningIndex(*s, c.tuning);
  if (i < 0) return notFound("tuning not found");
  const TuningSlot& old = *(*s->tunings)[static_cast<size_t>(i)];
  if (old.colour == c.colour) return s;
  TuningSlot n = old;
  n.colour = c.colour;
  cs.mark(kChangeMeta);
  cs.tunings.push_back(c.tuning);
  return Snapshot(withSlot(s, static_cast<size_t>(i), std::move(n)));
}

// The continuous parameters that differ between two definitions of the same discrete shape, or nullopt if the
// shape differs (→ structural).
std::optional<std::vector<ParamKind>> continuousDiff(const TuningDef& a, const TuningDef& b) {
  if (a.system.index() != b.system.index()) return std::nullopt;
  std::vector<ParamKind> out;
  if (a.referenceHz != b.referenceHz) out.push_back(ParamKind::TuningReference);
  if (const tuning::Edo* ea = a.edo()) {
    const tuning::Edo& eb = *b.edo();
    if (ea->n() != eb.n()) return std::nullopt;
    if (!(*ea == eb)) out.push_back(ParamKind::TuningEquave);
    return out;
  }
  if (const ScaleDef* sa = a.scale()) {
    // The pitches and the key mapping are discrete shape (a re-import); the description alone is a name (Meta,
    // signalled by an empty list).
    const ScaleDef& sb = *b.scale();
    if (sa->scale.pitches != sb.scale.pitches || sa->mapping != sb.mapping) return std::nullopt;
    return out;
  }
  const tuning::MosParams& ma = *a.mos();
  const tuning::MosParams& mb = *b.mos();
  if (ma.n != mb.n || ma.periodsPerEquave != mb.periodsPerEquave || ma.rotation != mb.rotation ||
      ma.modmos != mb.modmos || ma.genSequence != mb.genSequence)
    return std::nullopt;
  const bool regionDiffers =
      ma.region.has_value() != mb.region.has_value() ||
      (ma.region && (ma.region->perPeriodSize != mb.region->perPeriodSize ||
                     ma.region->lowCents != mb.region->lowCents || ma.region->highCents != mb.region->highCents));
  // The region hint only disambiguates a degenerate generator, i.e. it is part of the generator's value.
  if (ma.generator != mb.generator || regionDiffers) out.push_back(ParamKind::MosGenerator);
  if (ma.period != mb.period) out.push_back(ParamKind::MosPeriod);
  if (ma.octaveStretch != mb.octaveStretch) out.push_back(ParamKind::MosStretch);
  return out;
}

Res apply_(const Snapshot& s, const SetTuningDef& c, ChangeSet& cs) {
  const int32_t i = tuningIndex(*s, c.tuning);
  if (i < 0) return notFound("tuning not found");
  const TuningSlot& old = *(*s->tunings)[static_cast<size_t>(i)];
  if (old.def == c.def) return s;
  PQ_DOC_TRY(checkTuningDef(c.def));
  TuningSlot n = old;
  n.def = c.def;
  auto np = withSlot(s, static_cast<size_t>(i), std::move(n));
  if (auto diff = continuousDiff(old.def, c.def)) {
    if (old.def.scale() && old.def.scale()->scale.description != c.def.scale()->scale.description)
      cs.mark(kChangeMeta);
    if (!diff->empty()) cs.mark(kChangeParam);
    for (ParamKind k : *diff) cs.params.push_back(ParamRef::tuning(k, c.tuning));
  } else {
    cs.mark(kChangeStructural);
    dropTuningLanes(*np, c.tuning, [&](ParamKind k) { return tuningParamApplies(c.def, k); }, cs);
  }
  cs.tunings.push_back(c.tuning);
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const SetTuningParam& c, ChangeSet& cs) {
  const int32_t i = tuningIndex(*s, c.tuning);
  if (i < 0) return notFound("tuning not found");
  const TuningSlot& old = *(*s->tunings)[static_cast<size_t>(i)];
  if (isTrackParam(c.param) || !tuningParamApplies(old.def, c.param))
    return invalid("parameter does not apply to this tuning");
  PQ_DOC_TRY(checkParamValue(c.param, c.value));
  TuningDef d = old.def;
  switch (c.param) {
    case ParamKind::TuningReference: d.referenceHz = c.value; break;
    case ParamKind::TuningEquave: {
      if (d.edo()->equaveCents() == c.value) return s;
      Result<tuning::Edo> e = tuning::Edo::makeCents(d.edo()->n(), c.value);
      if (!e) return std::move(e).error();
      d.system = std::move(e).value();
      break;
    }
    case ParamKind::MosGenerator: {
      // The mode follows the generator as in the explorer (transferModeRotation: the root keeps its chain position),
      // which is also what the tuning node does when automation moves the generator (T2.6-fix2), so a live edit and
      // a reload of it play the same mode. bug-mos-sister: past the equalized end of its region the hint becomes the
      // sister region's (xL ys → yL xs on the same generator line), which decides that region's collapsed end.
      tuning::setMosGenerator(std::get<tuning::MosParams>(d.system), c.value);
      break;
    }
    case ParamKind::MosPeriod: std::get<tuning::MosParams>(d.system).period = c.value; break;
    case ParamKind::MosStretch: std::get<tuning::MosParams>(d.system).octaveStretch = c.value; break;
    default: return invalid("not a tuning parameter");
  }
  if (d == old.def) return s;
  PQ_DOC_TRY(checkTuningDef(d));
  TuningSlot n = old;
  n.def = std::move(d);
  cs.mark(kChangeParam);
  cs.tunings.push_back(c.tuning);
  cs.params.push_back(ParamRef::tuning(c.param, c.tuning));
  return Snapshot(withSlot(s, static_cast<size_t>(i), std::move(n)));
}

Res apply_(const Snapshot& s, const SetDefaultTuning& c, ChangeSet& cs) {
  if (!findTuning(*s, c.tuning)) return notFound("tuning not found");
  if (s->defaultTuning == c.tuning) return s;
  auto np = copyOf(s);
  np->defaultTuning = c.tuning;
  cs.mark(kChangeStructural);  // every top-level Inherit track (and what inherits from it) changes tuning node
  cs.tunings.push_back(s->defaultTuning);
  cs.tunings.push_back(c.tuning);
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const SetMtsEspSource& c, ChangeSet& cs) {  // VP.11
  if (c.track.valid()) {
    const Track* t = findTrackPtr(*s, c.track);
    if (t == nullptr) return notFound("track not found");
    if (t->kind != TrackKind::Midi) return invalid("the MTS-ESP source is a MIDI track (or the default tuning)");
  }
  if (s->mtsEspSource == c.track) return s;
  auto np = copyOf(s);
  np->mtsEspSource = c.track;
  cs.mark(kChangeMeta);  // the playback link republishes its MTS-ESP tables; nothing compiles
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const SetLockEnvelopes& c, ChangeSet& cs) {  // LK.1
  if (s->lockEnvelopes == c.locked) return s;
  auto np = copyOf(s);
  np->lockEnvelopes = c.locked;
  cs.mark(kChangeMeta);  // read by the clip edits; nothing plays differently
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const SetLoopOversample& c, ChangeSet& cs) {  // OS.1
  if (!validLoopOversample(c.factor)) return invalid("the feedback-loop oversampling is 1, 2, 4, 8 or 16");
  if (s->loopOversample == c.factor) return s;
  auto np = copyOf(s);
  np->loopOversample = c.factor;
  cs.mark(kChangeStructural);  // every automatic oversample region's loop factor (lower.cpp expandInstance)
  return Snapshot(std::move(np));
}

// ---- Devices (T4.1) -----------------------------------------------------------------------------

// ---- Device lists: edits of a FRESH copy of a track's list (Track::devices of a mutableTrack) ------------------------

// A fresh mutable copy of device `id` installed in `list`. nullptr: not in this list.
Device* mutableDevice(std::vector<DevicePtr>& list, DeviceId id) {
  for (DevicePtr& d : list)
    if (d->id == id) {
      auto copy = std::make_shared<Device>(*d);
      Device* raw = copy.get();
      d = std::move(copy);
      return raw;
    }
  return nullptr;
}

// Removes device `id` from `list` and returns it (null: not here).
DevicePtr takeFromTree(std::vector<DevicePtr>& list, DeviceId id) {
  for (size_t i = 0; i < list.size(); ++i)
    if (list[i]->id == id) {
      DevicePtr d = list[i];
      list.erase(list.begin() + static_cast<std::ptrdiff_t>(i));
      return d;
    }
  return nullptr;
}

// The list a device goes into: a track's blocks.
struct ListAt {
  TrackPath path;
  const Track* track = nullptr;
  const std::vector<DevicePtr>* list = nullptr;
  ListKind kind = ListKind::OtherTrack;
};
Result<ListAt> locateList(const Project& p, TrackId track) {
  ListAt out;
  out.track = findTrackPtr(p, track);
  if (!out.track) return notFound("track not found");
  out.list = &out.track->devices;
  out.kind = listKindOf(out.track->kind);
  out.path = *findTrack(p, out.track->id);
  return out;
}

struct DevLoc {
  TrackPath path;
  const Track* track = nullptr;
  uint32_t index = 0;
  const Device* device = nullptr;
};
Result<DevLoc> locateDevice(const Project& p, DeviceId id) {
  const DeviceLoc d = findDevice(p, id);
  if (!d.track) return notFound("device not found");
  const auto path = findTrack(p, d.track->id);
  return DevLoc{*path, d.track, d.index, d.device};
}

// Edits device `id` (anywhere in its track) through f(Device&) on a fresh copy.
template <class F>
Res editDeviceAt(const Snapshot& s, DeviceId id, ChangeSet& cs, ChangeFlag flag, F&& f) {
  Result<DevLoc> loc = locateDevice(*s, id);
  if (!loc) return std::move(loc).error();
  Res r = editTrack(s, loc->path, cs, flag, [&](Track& t) { return f(*mutableDevice(t.devices, id)); });
  if (r) cs.devices.push_back(id);
  return r;
}

// The groups `d` sits in, outward: all that checkListDevice looks up of a list.
DeviceIndex groupsAround(const std::vector<DevicePtr>& list, const Device& d) {
  DeviceIndex out;
  DeviceId at = d.group;
  for (uint32_t depth = 0; at.valid() && depth <= kMaxGroupDepth; ++depth) {
    const auto g = std::find_if(list.begin(), list.end(), [&](const DevicePtr& x) { return x->id == at; });
    if (g == list.end()) break;
    out.add(**g);
    at = (*g)->group;
  }
  return out;
}

// Whether block `x` of `list` may sit in the group it names now (the list held before that changed): its own rules, and
// how deep what is inside it gets.
bool groupHolds(ListKind kind, const std::vector<DevicePtr>& list, const Device& x) {
  const DeviceIndex around = groupsAround(list, x);
  if (!checkListDevice(kind, x, around)) return false;
  if (!isGroupDevice(x)) return true;
  size_t depth = around.size();
  std::vector<DeviceId> level{x.id}, next;
  while (depth <= kMaxGroupDepth) {
    next.clear();
    bool any = false;
    for (const DevicePtr& d : list)
      if (d->group.valid() && std::find(level.begin(), level.end(), d->group) != level.end()) {
        any = true;
        if (isGroupDevice(*d)) next.push_back(d->id);
      }
    if (!any) return true;
    ++depth;
    level.swap(next);
  }
  return false;
}

Res apply_(const Snapshot& s, const AddDevice& c, ChangeSet& cs) {
  if (!c.device) return invalid("no device");
  Result<ListAt> at = locateList(*s, c.track);
  if (!at) return std::move(at).error();
  std::vector<uint32_t> ids;
  PQ_DOC_TRY(checkNewDeviceIds(*s, std::vector<DevicePtr>{c.device}, ids));
  std::vector<DevicePtr> chain = *at->list;
  const size_t index = std::min<size_t>(c.index, chain.size());
  chain.insert(chain.begin() + static_cast<std::ptrdiff_t>(index), c.device);
  // (The list held before: only the new block can break a rule, and only the groups it sits in decide.)
  PQ_DOC_TRY(checkListDevice(at->kind, *c.device, groupsAround(chain, *c.device)));
  Res r = editTrack(s, at->path, cs, kChangeStructural, [&](Track& t) {
    t.devices = std::move(chain);
    return ok();
  });
  if (r) cs.devices.push_back(c.device->id);
  return r;
}

Res apply_(const Snapshot& s, const RemoveDevice& c, ChangeSet& cs) {
  Result<DevLoc> loc = locateDevice(*s, c.device);
  if (!loc) return std::move(loc).error();
  std::vector<DeviceId> gone{c.device};
  // TX.groups: a group goes with its members (model.h "Groups"; GU.2: at any depth).
  std::vector<DeviceId> members;
  if (isGroupDevice(*loc->device))
    for (const Device* m : groupMembersDeep(loc->track->devices, c.device)) members.push_back(m->id);
  gone.insert(gone.end(), members.begin(), members.end());
  std::sort(gone.begin(), gone.end());
  Res r = editTrack(s, loc->path, cs, kChangeStructural, [&](Track& t) {
    // (one pass: a group's members went one erase each, a 1000-block group a million moves)
    std::erase_if(t.devices, [&](const DevicePtr& d) { return std::binary_search(gone.begin(), gone.end(), d->id); });
    return ok();
  });
  if (!r) return r;
  cs.devices.insert(cs.devices.end(), gone.begin(), gone.end());
  const WireList& wires = wiresOf(**r);
  const auto touches = [&](const Wire& w) {
    return std::binary_search(gone.begin(), gone.end(), w.from) || std::binary_search(gone.begin(), gone.end(), w.to);
  };
  if (std::none_of(wires.begin(), wires.end(), touches)) return r;
  auto np = std::make_shared<Project>(**r);  // T4.7: its wires go with it (one command, one undo step)
  dropWiresOf(*np, gone, cs);
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const MoveDevice& c, ChangeSet& cs) {
  Result<DevLoc> from = locateDevice(*s, c.device);
  if (!from) return std::move(from).error();
  const std::vector<DevicePtr>& srcList = from->track->devices;
  const DevicePtr dev = srcList[from->index];
  const TrackId toId = c.toTrack.valid() ? c.toTrack : from->track->id;
  Result<ListAt> to = locateList(*s, toId);
  if (!to) return std::move(to).error();
  if (to->list == &srcList) {
    std::vector<DevicePtr> chain = *to->list;
    chain.erase(chain.begin() + from->index);
    const size_t at = std::min<size_t>(c.index, chain.size());
    if (at == from->index) return s;  // where it is
    chain.insert(chain.begin() + static_cast<std::ptrdiff_t>(at), dev);  // (no rule asks for an order: nothing to check)
    Res r = editTrack(s, to->path, cs, kChangeStructural, [&](Track& t) {
      t.devices = std::move(chain);
      return ok();
    });
    if (r) cs.devices.push_back(c.device);
    return r;
  }
  // TX.groups: a group moves with its members (appended to the destination list in their order; model.h "Groups";
  // GU.2: at any depth).
  std::vector<DevicePtr> members;
  if (isGroupDevice(*dev))
    for (const DevicePtr& m : srcList)
      if (m->group.valid() && groupContains(srcList, dev->id, m->id)) members.push_back(m);
  {  // the destination list with the device in it must hold
    std::vector<DevicePtr> dst = *to->list;
    dst.insert(dst.begin() + static_cast<std::ptrdiff_t>(std::min<size_t>(c.index, dst.size())), dev);
    dst.insert(dst.end(), members.begin(), members.end());
    PQ_DOC_TRY(checkList(to->kind, dst));
  }
  auto np = copyOf(s);
  // No Track& is held across a mutableTrack call (M4 review H1): mutableTrack re-copies every ancestor on its path, so
  // when the destination is a child of the source group, a reference to the source taken before the second call points
  // at a copy the new ancestor chain no longer owns (freed). Each step re-resolves its track; the paths stay valid
  // because only device lists change.
  (void)takeFromTree(mutableTrack(*np, from->path).devices, c.device);
  for (const DevicePtr& m : members) (void)takeFromTree(mutableTrack(*np, from->path).devices, m->id);
  std::vector<DevicePtr>& dst = mutableTrack(*np, to->path).devices;
  dst.insert(dst.begin() + static_cast<std::ptrdiff_t>(std::min<size_t>(c.index, dst.size())), dev);
  dst.insert(dst.end(), members.begin(), members.end());
  for (const DevicePtr& m : members) cs.devices.push_back(m->id);
  cs.mark(kChangeStructural);
  cs.tracks.push_back(from->track->id);
  cs.tracks.push_back(to->track->id);
  cs.devices.push_back(dev->id);
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const SetDeviceActive& c, ChangeSet& cs) {
  const DeviceLoc d = findDevice(*s, c.device);
  if (!d.track) return notFound("device not found");
  if (d.device->active == c.active) return s;
  return editDeviceAt(s, c.device, cs, kChangeStructural, [&](Device& x) {
    x.active = c.active;
    return ok();
  });
}

// Sets or clears (nullopt) `name` in a sorted value list; false when nothing changes.
bool setValue(std::vector<DeviceValue>& v, const std::string& name, const std::optional<double>& value) {
  const auto it = std::lower_bound(v.begin(), v.end(), name,
                                   [](const DeviceValue& a, const std::string& n) { return a.name < n; });
  const bool present = it != v.end() && it->name == name;
  if (!value) {
    if (!present) return false;
    v.erase(it);
    return true;
  }
  if (present) {
    if (it->value == *value) return false;
    it->value = *value;
    return true;
  }
  v.insert(it, DeviceValue{name, *value});
  return true;
}

Res apply_(const Snapshot& s, const SetDeviceParam& c, ChangeSet& cs) {
  const DeviceLoc loc = findDevice(*s, c.device);
  if (!loc.track) return notFound("device not found");
  PQ_DOC_TRY(checkDeviceValue(c.param, c.value));
  // FD.11 (lanes.h "Lane tabs"): a lane's offset from All of `value` is a param of its own ("value__l3"), in [−1, 1].
  // FD.12: so are the spread's ends ("value__sp_lo" / "value__sp_hi"); its shape is 0 … 2, its seed 0 … kSpreadMaxSeed.
  std::string_view spreadBase;
  LaneSpreadPart part{};
  const bool spread = parseLaneSpreadParam(c.param, spreadBase, part);
  const bool lane = laneParamBase(c.param) != c.param;
  const bool offsetLike = lane && (!spread || part == LaneSpreadPart::Lo || part == LaneSpreadPart::Hi);
  if (c.value && offsetLike && !finiteIn(*c.value, -1.0, 1.0)) {
    return invalid("'" + c.param + "': a lane stores its offset from All, in [-1, 1]");
  }
  if (c.value && spread && part == LaneSpreadPart::Shape &&
      !(*c.value >= 0.0 && *c.value <= static_cast<double>(SpreadShape::Scatter) && std::floor(*c.value) == *c.value))
    return invalid("'" + c.param + "': a spread's shape is 0 … 2 (Even, Random, Scatter)");
  if (c.value && spread && part == LaneSpreadPart::Seed &&
      !(*c.value >= 0.0 && *c.value <= static_cast<double>(kSpreadMaxSeed) && std::floor(*c.value) == *c.value))
    return invalid("'" + c.param + "': a spread's seed is a whole number 0 … " + std::to_string(kSpreadMaxSeed));
  if (c.value && !lane && !finiteIn(*c.value, 0.0, 1.0)) {  // GU.1: a knob position
    return invalid("'" + c.param + "': a param stores its knob position, in [0, 1]");
  }
  // GU.2 (model.h "Atom blocks and value blocks"): an atom block has no params, a value block only `value`.
  if (c.value && isAtomDevice(*loc.device)) return invalid("an atom block has no params (its inputs are wired)");
  if (c.value && isGroupDevice(*loc.device)) return invalid("a group has no params (its controls are its value blocks)");
  if (c.value && isValueDevice(*loc.device) && c.param != kValueParam && !(lane && laneParamBase(c.param) == kValueParam))
    return invalid("a value block's one control is 'value' (and its lanes' offsets and spread)");
  if (c.value && lane && !isValueDevice(*loc.device)) return invalid("only a value block's control has lane offsets or a spread");
  // AP.2 (note_devices.h): a note device's params are the ones that move while it runs, the others its settings.
  if (const NoteDeviceType* note = noteDeviceTypeOf(*loc.device); c.value && note != nullptr)
    if (const NoteParamSpec* sp = note->param(c.param); sp == nullptr || !sp->runtime)
      return invalid("'" + c.param + "' is not a param of " + note->name);
  // VP.4 (plugin_devices.h): a plugin's params are p<id> of its description.
  const bool plugin = isPluginDevice(*loc.device);
  if (c.value && plugin) {
    const auto id = pluginParamId(c.param);
    if (!id || loc.device->plugin == nullptr || loc.device->plugin->param(*id) == nullptr)
      return invalid("'" + c.param + "' is not a param of this plugin");
  }
  std::vector<DeviceValue> params = loc.device->params;
  const bool had = loc.device->param(c.param) != nullptr;
  if (!setValue(params, c.param, c.value)) return s;
  cs.params.push_back(ParamRef::device(c.device, c.param));
  // GU.f4 (lower.h "Structural value blocks"): a value block lowered as a literal recompiles. FD.10: so does a lane
  // offset made or removed (the lowering packs the lanes, lower.h "Lane tabs"); a change of one is a param write.
  // FD.12: the same for a spread's end. SW-B-09: its shape and seed set the fractions, runtime params of the lowering
  // (lower.h "Lane tabs"): a change of either, stored or cleared, is a param write (the spread is on by its ends).
  const bool fractions = spread && (part == LaneSpreadPart::Shape || part == LaneSpreadPart::Seed);
  // LF.1 (model.h kValueOffAtZeroSetting): such a block becomes a literal when the edit puts it at 0, too.
  bool toLiteral = false;
  if (isValueDevice(*loc.device) && loc.device->setting(kValueOffAtZeroSetting) != nullptr) {
    Device after = *loc.device;
    after.params = params;
    toLiteral = lowersAsLiteral(*s, after);
  }
  // BR21.B (model.h kGroupMixSetting): a group's Mix crossing 100 % adds or removes its crossfade.
  if (isGroupMixBlock(*loc.device)) {
    Device after = *loc.device;
    after.params = params;
    toLiteral = toLiteral || groupMixFull(after) != groupMixFull(*loc.device);
  }
  // AQ.11 (pq/document/meta.h): a resting control that leaves 0 beside a swept one.
  if (isMetaDevice(*loc.device)) {
    Device after = *loc.device;
    after.params = params;
    toLiteral = toLiteral || sweepChanges(*s, *loc.track, *loc.device, after);
  }
  const ChangeFlag cls =
      lowersAsLiteral(*s, *loc.device) || toLiteral || (lane && !fractions && had != c.value.has_value()) ||
              (plugin && had != c.value.has_value())  // VP.4: a plugin param exposed or no longer: its patch changes
          ? kChangeStructural
          : kChangeParam;
  return editDeviceAt(s, c.device, cs, cls, [&](Device& d) {
    d.params = std::move(params);
    return ok();
  });
}

Res apply_(const Snapshot& s, const SetDeviceSetting& c, ChangeSet& cs) {
  const DeviceLoc loc = findDevice(*s, c.device);
  if (!loc.track) return notFound("device not found");
  PQ_DOC_TRY(checkDeviceValue(c.setting, c.value));
  // GU.11: what checkList allows (model.h "Groups", racks.h): a group's polyphony and rack-chain settings, a value
  // block's rack-macro ones.
  if (c.value && isGroupDevice(*loc.device) && c.setting != kGroupVoices && c.setting != kGroupMono &&
      c.setting != kGroupLegato && c.setting != kGroupGlide && c.setting != kGroupSteal && c.setting != kGroupOversample && !rackGroupSetting(c.setting) &&
      !mathFaceSetting(c.setting))
    return invalid("a group's settings are its polyphony, its oversampling and its rack chain's");
  if (c.value && c.setting == kMathOpenSetting && *c.value != 0.0 && *c.value != 1.0) return invalid("'mathOpen' is 0 or 1");
  if (c.value && c.setting == kMathPlotZoomSetting &&
      !(*c.value >= kMathPlotZoomMin && *c.value <= kMathPlotZoomMax && std::floor(*c.value) == *c.value))
    return invalid("'mathPlotZoom' is a whole number -6 … 6");
  if (c.value && c.setting == kGroupOversample &&
      !(*c.value >= 0.0 && *c.value <= kMaxGroupOversample && std::floor(*c.value) == *c.value))
    return invalid("a group's 'oversample' is 0 … 3 (1×, 2×, 4×, 8×)");
  if (c.value && isValueDevice(*loc.device) && !rackValueSetting(c.setting))
    return invalid("a value block's settings are its rack macro's");
  if (c.value && isPluginDevice(*loc.device)) {  // VP.5 (plugin_devices.h): its one setting, the pitch out
    if (c.setting != kPluginPitchOutSetting) return invalid("a plugin device's one setting is its pitch out");
    PQ_DOC_TRY(checkPluginPitchOut(*loc.device, *c.value));
  }
  if (const NoteDeviceType* note = noteDeviceTypeOf(*loc.device); c.value && note != nullptr)  // AP.2
    if (const NoteParamSpec* sp = note->param(c.setting); sp == nullptr || sp->runtime)
      return invalid("'" + c.setting + "' is not a setting of " + note->name);
  std::vector<DeviceValue> settings = loc.device->settings;
  if (!setValue(settings, c.setting, c.value)) return s;
  // SW-B-15: settings nothing compiles are Meta: a group's legato and glide (stored only, IG.4) and a plugin's pitch out
  // (PluginPool::sync applies it; the link syncs the pool on a Meta change of a plugin device).
  // MX.24: a Math face's settings too (finishMath rebuilds the face in the same step).
  const bool meta = (isGroupDevice(*loc.device) && (c.setting == kGroupLegato || c.setting == kGroupGlide || mathFaceSetting(c.setting))) ||
                    (isPluginDevice(*loc.device) && c.setting == kPluginPitchOutSetting);
  // VS.16: which strokes of a band are as the brush left them says something about its lanes, and changes with them. VS.27: so it is of
  // their class: as Meta (a name, a look) it had every circuit that is shown built again when a stroke came into bands that were there.
  const bool lanes = isGroupDevice(*loc.device) && strokeMarkSetting(c.setting);
  return editDeviceAt(s, c.device, cs, meta ? kChangeMeta : lanes ? kChangeAutomation : kChangeStructural, [&](Device& d) {
    d.settings = std::move(settings);
    return ok();
  });
}

Res apply_(const Snapshot& s, const RenameDevice& c, ChangeSet& cs) {
  const DeviceLoc loc = findDevice(*s, c.device);  // at any depth
  if (!loc.track) return notFound("device not found");
  if (loc.device->name == c.name) return s;
  return editDeviceAt(s, c.device, cs, kChangeMeta, [&](Device& d) {
    d.name = c.name;
    return ok();
  });
}

Res apply_(const Snapshot& s, const SetDevicePreset& c, ChangeSet& cs) {  // PS.1
  const DeviceLoc loc = findDevice(*s, c.device);
  if (!loc.track) return notFound("device not found");
  if (loc.device->preset == c.preset) return s;
  return editDeviceAt(s, c.device, cs, kChangeMeta, [&](Device& d) {
    d.preset = c.preset;
    return ok();
  });
}

Res apply_(const Snapshot& s, const SetEditorSize& c, ChangeSet& cs) {  // PB.5
  const DeviceLoc loc = findDevice(*s, c.device);
  if (!loc.track) return notFound("device not found");
  if (!isPluginDevice(*loc.device)) return invalid("only a plugin device has an editor size");
  const bool none = c.w == 0.0f && c.h == 0.0f;
  if (!none && !(c.w >= kMinEditorSize && c.w <= kMaxEditorSize && c.h >= kMinEditorSize && c.h <= kMaxEditorSize))
    return invalid("an editor size is 32 … 4096 world units each way (or 0 × 0: the editor's own)");
  if (loc.device->editorW == c.w && loc.device->editorH == c.h) return s;
  return editDeviceAt(s, c.device, cs, kChangeMeta, [&](Device& d) {
    d.editorW = c.w;
    d.editorH = c.h;
    return ok();
  });
}

Res apply_(const Snapshot& s, const SetPluginParamConfigured& c, ChangeSet& cs) {  // PB.7
  const DeviceLoc loc = findDevice(*s, c.device);
  if (!loc.track) return notFound("device not found");
  if (!isPluginDevice(*loc.device)) return invalid("only a plugin device has configured params");
  if (c.configured && (loc.device->plugin == nullptr || loc.device->plugin->param(c.param) == nullptr))
    return invalid("the plugin has no param " + std::to_string(c.param));
  const std::vector<uint32_t>& now = loc.device->configured;
  const bool in = std::find(now.begin(), now.end(), c.param) != now.end();
  if (in == c.configured) return s;
  return editDeviceAt(s, c.device, cs, kChangeMeta, [&](Device& d) {
    if (c.configured) d.configured.push_back(c.param);
    else std::erase(d.configured, c.param);
    return ok();
  });
}

Res apply_(const Snapshot& s, const SetParamCurve& c, ChangeSet& cs) {  // GU.1
  const DeviceLoc loc = findDevice(*s, c.device);
  if (!loc.track) return notFound("device not found");
  // AQ.4: the loader's rule (checkListDevice), here too: a curve stored on one made a project that saved and did not load.
  if (c.curve && isPluginDevice(*loc.device)) return invalid("a plugin's knobs have no curves of their own");
  if (c.curve && isNoteDevice(*loc.device)) return invalid("a note device's knobs keep their declared curves");
  const dsp::Curve* now = loc.device->curve(c.param);
  if (now == nullptr ? !c.curve : (c.curve && *now == *c.curve)) return s;
  // GU.f4: a curve edit that makes or unmakes a literal value block (a step), or moves a literal's value, recompiles.
  bool structural = c.structural;
  if (!structural && isValueDevice(*loc.device)) {
    Device after = *loc.device;
    std::erase_if(after.curves, [&](const ControlCurve& x) { return x.param == c.param; });
    if (c.curve) after.curves.push_back(ControlCurve{c.param, *c.curve});
    structural = lowersAsLiteral(*s, *loc.device) || lowersAsLiteral(*s, after);
    // FD.3 (model.h kValueRangedSetting): a ranged block's declared range is its curve's.
    structural = structural || rangedValueBlock(*loc.device) || rangedValueBlock(after);
  }
  if (!structural && isMetaDevice(*loc.device)) {  // AQ.11: where the knob rests, its curve may put it at or off 0
    Device after = *loc.device;
    std::erase_if(after.curves, [&](const ControlCurve& x) { return x.param == c.param; });
    if (c.curve) after.curves.push_back(ControlCurve{c.param, *c.curve});
    structural = sweepChanges(*s, *loc.track, *loc.device, after);
  }
  if (!structural) cs.params.push_back(ParamRef::device(c.device, c.param));
  return editDeviceAt(s, c.device, cs, structural ? kChangeStructural : kChangeParam, [&](Device& d) {
    auto it = std::lower_bound(d.curves.begin(), d.curves.end(), c.param,
                               [](const ControlCurve& a, const std::string& n) { return a.param < n; });
    if (!c.curve) {
      if (it != d.curves.end() && it->param == c.param) d.curves.erase(it);
    } else if (it != d.curves.end() && it->param == c.param) {
      it->curve = *c.curve;
    } else {
      d.curves.insert(it, ControlCurve{c.param, *c.curve});
    }
    return checkParamCurves(d);
  });
}

Res apply_(const Snapshot& s, const SetGroupPanel& c, ChangeSet& cs) {  // GU.3 (pq/document/panel.h)
  const DeviceLoc loc = findDevice(*s, c.group);
  if (!loc.track) return notFound("device not found");
  if (!isGroupDevice(*loc.device)) return invalid("only a group has a panel");
  PanelPtr panel = c.panel && !c.panel->empty() ? c.panel : nullptr;  // an empty panel is none
  if (panel) {
    PQ_DOC_TRY(checkPanel(*panel));
    if (std::string why = bindingsProblem(loc.track->devices, c.group, *panel); !why.empty()) return invalid(why);
  }
  if (panel == loc.device->panel || (panel && loc.device->panel && *panel == *loc.device->panel)) return s;
  // GU.7 (panel.h "Displays tapped by the lowering"): a change of the displays' taps changes the track patch.
  const auto taps = [](const PanelPtr& x) { return x ? panelTaps(*x) : std::vector<PanelTap>{}; };
  const ChangeFlag cls = taps(panel) == taps(loc.device->panel) ? kChangeMeta : kChangeStructural;
  return editDeviceAt(s, c.group, cs, cls, [&](Device& d) {
    d.panel = std::move(panel);
    return ok();
  });
}

Res apply_(const Snapshot& s, const SetDeviceGroup& c, ChangeSet& cs) {  // TX.groups
  const DeviceLoc loc = findDevice(*s, c.device);
  if (!loc.track) return notFound("device not found");
  if (loc.device->group == c.group) return s;
  Result<ListAt> at = locateList(*s, loc.track->id);
  if (!at) return std::move(at).error();
  std::vector<DevicePtr> list = *at->list;
  Device& moved = *mutableDevice(list, c.device);
  moved.group = c.group;
  if (!groupHolds(at->kind, list, moved)) PQ_DOC_TRY(checkList(at->kind, list));  // (the refusal, as the whole list gives it)
  // GU.2: Structural, not Meta — joining or leaving an instrument group (at any depth) decides whether the block runs
  // per note (instrument_groups.h), and a nested group's variant (lower.h "Groups").
  Res r = editTrack(s, at->path, cs, kChangeStructural, [&](Track& t) {
    t.devices = std::move(list);
    return ok();
  });
  if (r) cs.devices.push_back(c.device);
  return r;
}

// ---- Modulation wires (T4.7) --------------------------------------------------------------------------------------

// np's wire list without the wires touching a device of `gone` (sorted); their ids into cs. No-op without such wires.
// TMM.10-fix2: and the wires from the note source of a track of `goneTracks` (sorted); TX.all-free: and into its mixer.
void dropWiresOf(Project& np, const std::vector<DeviceId>& gone, ChangeSet& cs, const std::vector<TrackId>& goneTracks) {
  if (!np.wires || (gone.empty() && goneTracks.empty())) return;
  auto touches = [&](const Wire& w) {
    return std::binary_search(gone.begin(), gone.end(), w.from) || std::binary_search(gone.begin(), gone.end(), w.to) ||
           (w.fromNoteSource() && std::binary_search(goneTracks.begin(), goneTracks.end(), w.noteSource)) ||
           (w.toMixer() && std::binary_search(goneTracks.begin(), goneTracks.end(), w.mixer)) ||  // TX.all-free
           (w.toRecordInput() && std::binary_search(goneTracks.begin(), goneTracks.end(), w.recordInput)) ||  // RT.1
           (w.fromMixerOut() && std::binary_search(goneTracks.begin(), goneTracks.end(), w.mixerOut));
  };
  if (std::none_of(np.wires->begin(), np.wires->end(), touches)) return;
  WireList keep = np.wires->without([&](const Wire& w) {
    if (!touches(w)) return false;
    cs.wires.push_back(w.id);
    return true;
  });
  np.wires = keep.empty() ? nullptr : std::make_shared<const WireList>(std::move(keep));
}

Res withWires(const Snapshot& s, WireList list, ChangeSet& cs, ChangeFlag flag, WireId touched) {
  auto np = copyOf(s);
  np->wires = list.empty() ? nullptr : std::make_shared<const WireList>(std::move(list));
  cs.mark(flag);
  cs.wires.push_back(touched);
  return Snapshot(std::move(np));
}

Res apply_(const Snapshot& s, const AddWire& c, ChangeSet& cs) {
  PQ_DOC_TRY(checkWire(c.wire));
  const Track* sourceTrack = nullptr;
  if (c.wire.fromMixerOut()) {  // RT.1: a track's mixer output (checkWire: only onto an Audio In)
    sourceTrack = findTrackPtr(*s, c.wire.mixerOut);
    if (sourceTrack == nullptr) return notFound("wire source track not found");
  } else if (c.wire.fromNoteSource()) {  // TMM.10-fix2: a MIDI track's note source; TX.all-free: any track's own signal
    sourceTrack = findTrackPtr(*s, c.wire.noteSource);
    if (sourceTrack == nullptr) return notFound("wire source track not found");
    if (!c.wire.port.empty() && sourceTrack->kind != TrackKind::Midi) return invalid("only a MIDI track has a note source");
  } else {
    sourceTrack = findDevice(*s, c.wire.from).track;
    if (sourceTrack == nullptr) return notFound("wire source device not found");
  }
  if (c.wire.toRecordInput()) {  // RT.1 (audio_in.h): an audio track's Audio In, one source; loops: apply's final pass
    const Track* t = findTrackPtr(*s, c.wire.recordInput);
    if (t == nullptr) return notFound("wire target track not found");
    if (t->kind != TrackKind::Audio) return invalid(std::string(kAudioInTrack));
    if (!t->mixer.audioIn.none() || audioInWireOf(*s, t->id) != nullptr) return invalid(std::string(kAudioInOneSource));
    if (!carriesAudio(*s, c.wire, nullptr)) return invalid(std::string(kAudioInNotAudio));
  } else if (c.wire.toMixer()) {  // TX.all-free: a track's mixer input, from blocks and track sources
    const Track* t = findTrackPtr(*s, c.wire.mixer);
    if (t == nullptr) return notFound("wire target track not found");
    // TX.all-free-fix1: another track's blocks or source too (a send-like route; the lowering refuses a cycle).
    if (c.wire.fromNoteSource() && sourceTrack != t && sourceTrack->kind == TrackKind::Midi)
      return invalid("a track's notes go into blocks, of any track (a mixer takes audio)");
  } else {
    const DeviceLoc to = findDevice(*s, c.wire.to);
    if (!to.track) return notFound("wire target device not found");
    if (!c.wire.param.empty())  // TMM.5: a baked meta param is not a modulation target
      if (std::string why = metaParamBakedOnly(*to.device, c.wire.param); !why.empty()) return invalid(why);
  }
  if (std::string why = chainLinkProblem(*s, c.wire); !why.empty()) return invalid(why);  // TMM.13-fix1 L7
  const WireList& cur = wiresOf(*s);
  for (const Wire& w : cur) {
    if (w.id == c.wire.id) return invalid("wire id already in use");
    if (w.sameEnds(c.wire)) return invalid("these two ports are already wired");
  }
  return withWires(s, cur.with(c.wire), cs, kChangeStructural, c.wire.id);
}

Res apply_(const Snapshot& s, const RemoveWire& c, ChangeSet& cs) {
  if (!findWire(*s, c.wire)) return notFound("wire not found");
  return withWires(s, wiresOf(*s).without([&](const Wire& w) { return w.id == c.wire; }), cs, kChangeStructural, c.wire);
}

template <class F>
Res editWire(const Snapshot& s, WireId id, ChangeSet& cs, ChangeFlag flag, F&& f) {
  const Wire* old = findWire(*s, id);
  if (!old) return notFound("wire not found");
  Wire w = *old;
  f(w);
  if (w == *old) return s;
  PQ_DOC_TRY(checkWire(w));
  return withWires(s, wiresOf(*s).with(std::move(w)), cs, flag, id);
}

Res apply_(const Snapshot& s, const SetWireAmount& c, ChangeSet& cs) {
  if (!finiteIn(c.amount, -1.0, 1.0)) return invalid("wire amount must be in [-1, 1]");
  if (const Wire* w = findWire(*s, c.wire); w != nullptr && !w->depth()) return invalid("a Raw cable has no depth");
  Res r = editWire(s, c.wire, cs, kChangeParam, [&](Wire& w) { w.amount = c.amount; });
  if (r && *r != s) cs.params.push_back(ParamRef::wireAmount(c.wire));
  return r;
}

Res apply_(const Snapshot& s, const SetWirePolarity& c, ChangeSet& cs) {  // MD.1
  if (const Wire* w = findWire(*s, c.wire); w != nullptr && !w->depth()) return invalid("a Raw cable has no polarity");
  Res r = editWire(s, c.wire, cs, kChangeParam, [&](Wire& w) { w.bipolar = c.bipolar; });
  if (r && *r != s) cs.params.push_back(ParamRef::wireAmount(c.wire));
  return r;
}

Res apply_(const Snapshot& s, const SetWireLaw& c, ChangeSet& cs) {  // MD.1
  return editWire(s, c.wire, cs, kChangeStructural, [&](Wire& w) {
    w.law = c.law;
    w.amount = c.amount;
    w.bipolar = c.bipolar;
  });
}

Res apply_(const Snapshot& s, const SetWireReducer& c, ChangeSet& cs) {
  return editWire(s, c.wire, cs, kChangeStructural, [&](Wire& w) { w.reducer = c.reducer; });
}

Res apply_(const Snapshot& s, const SetWireSignal& c, ChangeSet& cs) {  // IG.1-2
  if (static_cast<uint8_t>(c.reducer) > static_cast<uint8_t>(WireReducer::Loudest)) return invalid("unknown wire reducer");
  return editWire(s, c.wire, cs, kChangeStructural, [&](Wire& w) {
    w.single = c.single;
    w.reducer = c.reducer;
  });
}

Res apply_(const Snapshot& s, const SetWireTap& c, ChangeSet& cs) {  // TL.1: view only (Meta)
  const Wire* w = findWire(*s, c.wire);
  if (w == nullptr) return notFound("wire not found");
  if (!w->fromNoteSource()) return invalid("only a cable from a track's lane has a tap");
  if (c.x && !(std::fabs(*c.x) <= kMaxWireTap)) return invalid("a cable's tap must be finite (within ±1e6)");
  return editWire(s, c.wire, cs, kChangeMeta, [&](Wire& x) { x.tap = c.x; });
}

Res apply_(const Snapshot& s, const SetWireRoute& c, ChangeSet& cs) {  // CB.1: view only (Meta)
  WireVec changed;
  for (const SetWireRoute::One& one : c.wires) {
    const auto again = std::find_if(changed.begin(), changed.end(), [&](const Wire& x) { return x.id == one.wire; });
    const Wire* w = again != changed.end() ? &*again : findWire(*s, one.wire);
    if (w == nullptr) return notFound("wire not found");
    std::vector<WireRoute> r = one.route;
    while (!r.empty() && r.back().automatic()) r.pop_back();
    if (r == w->route) continue;
    Wire x = *w;
    x.route = std::move(r);
    PQ_DOC_TRY(checkWire(x));
    cs.wires.push_back(one.wire);
    if (again != changed.end()) *again = std::move(x);
    else changed.push_back(std::move(x));
  }
  if (changed.empty()) return s;
  auto np = copyOf(s);
  np->wires = std::make_shared<const WireList>(wiresOf(*s).with(std::move(changed)));
  cs.mark(kChangeMeta);
  return Snapshot(std::move(np));
}

// ---- Meta modules (TMM.3) ------------------------------------------------------------------------------------------

// The device's meta map with `f` applied to a copy of it (an empty result is stored as none).
template <class F>
Res editMeta(const Snapshot& s, DeviceId id, ChangeSet& cs, ChangeFlag flag, F&& f) {
  return editDeviceAt(s, id, cs, flag, [&](Device& d) -> Status {
    MetaMap m = d.meta ? *d.meta : MetaMap{};
    PQ_DOC_TRY(f(m));
    d.meta = m.empty() ? nullptr : std::make_shared<const MetaMap>(std::move(m));
    return checkDeviceMeta(d);
  });
}

MetaMap::iterator metaEntry(MetaMap& m, std::string_view path) {
  const auto it = std::lower_bound(m.begin(), m.end(), path, [](const MetaEntry& e, std::string_view p) { return e.path < p; });
  return it != m.end() && it->path == path ? it : m.end();
}

// What adding / removing `inst` at `path` changes (AddMetaInstance's classification): settings → Structural; params →
// Param (their refs); data → MetaData. Meta always (a view may show the state).
ChangeFlag classifyInstance(const DeviceId dev, std::string_view path, const MetaInstance& inst, ChangeSet& cs) {
  cs.mark(kChangeMeta);
  for (const DeviceValue& v : inst.params) cs.params.push_back(ParamRef::metaParam(dev, path, v.name));
  if (inst.data) {
    cs.mark(kChangeMetaData);
    cs.metaData.push_back(MetaRef{dev, std::string(path)});
  }
  if (!inst.settings.empty()) return kChangeStructural;
  return inst.params.empty() ? kChangeMeta : kChangeParam;
}

Res apply_(const Snapshot& s, const AddMetaInstance& c, ChangeSet& cs) {
  const DeviceLoc loc = findDevice(*s, c.device);
  if (!loc.track) return notFound("device not found");
  if (!isMetaDevice(*loc.device)) return invalid("only a native engine holds meta-module state");  // GU.11
  PQ_DOC_TRY(checkMetaInstance(*loc.device, c.path, c.instance));
  if (loc.device->metaAt(c.path) != nullptr) return invalid("meta module '" + c.path + "' already has a state");
  ChangeSet local;
  const ChangeFlag flag = classifyInstance(c.device, c.path, c.instance, local);
  Res r = editMeta(s, c.device, cs, flag, [&](MetaMap& m) -> Status {
    m.insert(std::upper_bound(m.begin(), m.end(), c.path, [](std::string_view p, const MetaEntry& e) { return p < e.path; }),
             MetaEntry{c.path, c.instance});
    return ok();
  });
  if (r) cs.merge(local);
  return r;
}

Res apply_(const Snapshot& s, const RemoveMetaInstance& c, ChangeSet& cs) {
  const DeviceLoc loc = findDevice(*s, c.device);
  if (!loc.track) return notFound("device not found");
  const MetaInstance* old = loc.device->metaAt(c.path);
  if (old == nullptr) return notFound("meta module '" + c.path + "' has no state");
  ChangeSet local;
  const ChangeFlag flag = classifyInstance(c.device, c.path, *old, local);
  Res r = editMeta(s, c.device, cs, flag, [&](MetaMap& m) -> Status {
    m.erase(metaEntry(m, c.path));
    return ok();
  });
  if (r) cs.merge(local);
  return r;
}

Res apply_(const Snapshot& s, const RenameMetaInstance& c, ChangeSet& cs) {
  const DeviceLoc loc = findDevice(*s, c.device);
  if (!loc.track) return notFound("device not found");
  if (c.from.empty() || c.to.empty() || !meta::validPath(c.from) || !meta::validPath(c.to))
    return invalid("a nested meta module path is a call name (or names joined by '.')");
  if (c.from == c.to) return s;
  auto under = [](std::string_view path, std::string_view root) {
    return path == root || (path.size() > root.size() && path.starts_with(root) && path[root.size()] == '.');
  };
  if (under(c.to, c.from)) return invalid("a meta module cannot be renamed into itself");
  bool any = false;
  if (loc.device->meta)
    for (const MetaEntry& e : *loc.device->meta) {
      if (under(e.path, c.to)) return invalid("meta module '" + c.to + "' already has a state");
      any = any || under(e.path, c.from);
    }
  if (!any) return notFound("meta module '" + c.from + "' has no state");
  return editMeta(s, c.device, cs, kChangeStructural, [&](MetaMap& m) -> Status {
    for (MetaEntry& e : m)
      if (under(e.path, c.from)) e.path = c.to + e.path.substr(c.from.size());
    std::sort(m.begin(), m.end(), [](const MetaEntry& a, const MetaEntry& b) { return a.path < b.path; });
    return ok();
  });
}

// The nested instance at `path` and its type, or an error.
Result<std::pair<const MetaInstance*, const meta::Type*>> nestedInstance(const Device& d, const std::string& path) {
  const MetaInstance* inst = d.metaAt(path);
  if (inst == nullptr) return notFound("meta module '" + path + "' has no state");
  const meta::Type* t = meta::findType(inst->type);
  if (t == nullptr) return unsupported("unknown meta module type '" + inst->type + "'");
  return std::pair{inst, t};
}

Res apply_(const Snapshot& s, const SetMetaParam& c, ChangeSet& cs) {
  const DeviceLoc loc = findDevice(*s, c.device);
  if (!loc.track) return notFound("device not found");
  PQ_DOC_TRY(checkDeviceValue(c.param, c.value));
  if (c.path.empty()) {  // the chain device's own param
    const meta::Type* t = meta::findType(metaDeviceType(*loc.device));
    if (t == nullptr) return invalid("not a meta device");
    if (t->paramIndex(c.param) < 0) return invalid("'" + c.param + "' is not a param of " + std::string(t->id));
    return apply_(s, SetDeviceParam{c.device, c.param, c.value}, cs);
  }
  auto found = nestedInstance(*loc.device, c.path);
  if (!found) return std::move(found).error();
  if (found->second->paramIndex(c.param) < 0)
    return invalid("'" + c.param + "' is not a param of " + std::string(found->second->id));
  if (c.value && !finiteIn(*c.value, 0.0, 1.0))  // GU.1: a knob position
    return invalid("'" + c.param + "': a param stores its knob position, in [0, 1]");
  MetaInstance inst = *found->first;
  if (!setValue(inst.params, c.param, c.value)) return s;
  cs.params.push_back(ParamRef::metaParam(c.device, c.path, c.param));
  return editMeta(s, c.device, cs, kChangeParam, [&](MetaMap& m) -> Status {
    metaEntry(m, c.path)->instance = std::move(inst);
    return ok();
  });
}

Res apply_(const Snapshot& s, const SetMetaSetting& c, ChangeSet& cs) {
  const DeviceLoc loc = findDevice(*s, c.device);
  if (!loc.track) return notFound("device not found");
  PQ_DOC_TRY(checkDeviceValue(c.setting, c.value));
  if (c.path.empty()) {
    const meta::Type* t = meta::findType(metaDeviceType(*loc.device));
    if (t == nullptr) return invalid("not a meta device");
    if (t->settingIndex(c.setting) < 0) return invalid("'" + c.setting + "' is not a setting of " + std::string(t->id));
    return apply_(s, SetDeviceSetting{c.device, c.setting, c.value}, cs);
  }
  auto found = nestedInstance(*loc.device, c.path);
  if (!found) return std::move(found).error();
  if (found->second->settingIndex(c.setting) < 0)
    return invalid("'" + c.setting + "' is not a setting of " + std::string(found->second->id));
  MetaInstance inst = *found->first;
  if (!setValue(inst.settings, c.setting, c.value)) return s;
  return editMeta(s, c.device, cs, kChangeStructural, [&](MetaMap& m) -> Status {
    metaEntry(m, c.path)->instance = std::move(inst);
    return ok();
  });
}

Res apply_(const Snapshot& s, const SetMetaData& c, ChangeSet& cs) {
  const DeviceLoc loc = findDevice(*s, c.device);
  if (!loc.track) return notFound("device not found");
  const MetaInstance* inst = loc.device->metaAt(c.path);
  if (inst == nullptr) return notFound("meta module '" + c.path + "' has no state");
  if (meta::dataEqual(inst->data, c.data)) return s;
  Res r = editMeta(s, c.device, cs, kChangeMetaData, [&](MetaMap& m) -> Status {
    metaEntry(m, c.path)->instance.data = c.data;
    return ok();
  });
  if (r) cs.metaData.push_back(MetaRef{c.device, c.path});
  return r;
}

Res apply_(const Snapshot& s, const SetMetaLanes& c, ChangeSet& cs) {  // SL.5
  const DeviceLoc loc = findDevice(*s, c.device);
  if (!loc.track) return notFound("device not found");
  const MetaInstance* inst = loc.device->metaAt(c.path);
  if (inst == nullptr) return notFound("meta module '" + c.path + "' has no state");
  if (inst->laneValues == c.values && inst->laneData == c.data) return s;
  MetaInstance next = *inst;
  next.laneValues = c.values;
  next.laneData = c.data;
  PQ_DOC_TRY(checkMetaInstance(*loc.device, c.path, next));
  const bool marks = metaLaneMask(*inst) != metaLaneMask(next) || metaHasSpread(*inst) != metaHasSpread(next);
  Res r = editMeta(s, c.device, cs, kChangeMetaData, [&](MetaMap& m) -> Status {
    metaEntry(m, c.path)->instance = std::move(next);
    return ok();
  });
  if (r) {
    cs.metaData.push_back(MetaRef{c.device, c.path});
    // The lane tabs' "own values" marks and the Spread column's Clear show which lanes / knobs have lane data: Meta
    // (a view rebuilds) when that changes — not for a value moved within it (a drag).
    if (marks) cs.mark(kChangeMeta);
  }
  return r;
}

// ---- The circuit view's layouts (IS.7) ----------------------------------------------------------------------------

Res apply_(const Snapshot& s, const SetCircuitPlaces& c, ChangeSet& cs) {
  if (static_cast<size_t>(c.layout) >= kCircuitLayouts) return invalid("no such circuit layout");
  CircuitPlaces next = s->circuitPlaces ? *s->circuitPlaces : CircuitPlaces{};
  LayoutPlaces& l = next.of(c.layout);
  std::optional<PlaceIndex> index;  // (a reset asks for none)
  for (const SetCircuitPlaces::One& o : c.places) {
    if (!o.at) {
      l.erase(o.key);
      continue;
    }
    if (!index) index.emplace(*s);
    const uint32_t parent = index->parentOf(o.key);
    if (parent == 0) return notFound("nothing with this id has such a place in the circuit");
    if (!finiteIn(o.at->x, -kMaxCircuitCoord, kMaxCircuitCoord) || !finiteIn(o.at->y, -kMaxCircuitCoord, kMaxCircuitCoord))
      return invalid("a place in the circuit must be within ±1e7");
    l.put({o.key, parent, std::round(o.at->x), std::round(o.at->y), o.at->band, 0});
  }
  for (const TrackId t : c.afresh) {
    if (findTrackPtr(*s, t) == nullptr) return notFound("track not found");
    l.reset(t.value);
  }
  if (c.shuffle) {
    ++l.shuffles;
    for (CircuitPlace& at : l.places)  // (of a row its side: it stands with what is arranged round it)
      if (at.key.part == PlacePart::Row) at.x = at.y = 0.0f, at.band = rowBand(sideOfRow(at.band));
    std::erase_if(l.places, [](const CircuitPlace& at) { return at.key.part == PlacePart::Row && at.band == 0; });
  }
  if (s->circuitPlaces ? next == *s->circuitPlaces : next.empty()) return s;
  auto np = copyOf(s);
  np->circuitPlaces = next.empty() ? nullptr : std::make_shared<const CircuitPlaces>(std::move(next));
  cs.mark(kChangeMeta);
  return Snapshot(std::move(np));
}

// ---- Batch ---------------------------------------------------------------------------------------------------------

Res applyAny(const Snapshot& s, const Command& c, ChangeSet& cs);

// ---- FD.8: runs ------------------------------------------------------------------------------------------------------
// The steps of one command (a Batch's, an edit builder's: ops::detail::Steps) are applied in turn, each to the snapshot
// the one before made. A RUN of like steps — blocks appended to one track, cables between blocks, blocks removed — is
// applied in ONE pass instead: the same snapshot, the same ChangeSet and the same refusal (of the same step, with the
// same message) as one by one, but one copy of the track's list or of the wire list and one index of the devices,
// where each step copied the list and walked it. A module's inside is thousands of such steps (a 16-lane Reverb: 1500
// blocks, 2800 cables), and one by one they cost seconds.

// Blocks appended to track `track`: commands [0, n) are AddDevice{track, non-null, kAppend}.
Res addDevicesRun(const Snapshot& s, std::span<const Command> run, ChangeSet& cs, size_t& failed) {
  failed = 0;
  const TrackId track = std::get<AddDevice>(run.front().v).track;
  Result<ListAt> at = locateList(*s, track);
  if (!at) return std::move(at).error();
  std::unordered_set<uint32_t> ids;  // every device of the project (checkNewDeviceIds), then the run's
  forEachDevice(*s, [&](const Device& d, const Track&) { ids.insert(d.id.value); });
  ids.reserve(ids.size() + run.size());
  DeviceIndex index(*at->list);
  std::vector<DevicePtr> chain;
  chain.reserve(at->list->size() + run.size());
  chain.assign(at->list->begin(), at->list->end());
  for (size_t k = 0; k < run.size(); ++k) {
    failed = k;
    const DevicePtr& d = std::get<AddDevice>(run[k].v).device;
    if (ids.count(d->id.value) != 0) return invalid("device id already in use");
    index.add(*d);
    PQ_DOC_TRY(checkListDevice(at->kind, *d, index));
    ids.insert(d->id.value);
    chain.push_back(d);
    cs.devices.push_back(d->id);
  }
  return editTrack(s, at->path, cs, kChangeStructural, [&](Track& t) {
    t.devices = std::move(chain);
    return ok();
  });
}

// Cables between blocks: commands [0, n) are AddWire of wires from a device to a device.
Res addWiresRun(const Snapshot& s, std::span<const Command> run, ChangeSet& cs, size_t& failed) {
  failed = 0;
  struct At {
    const Track* track;
    const Device* device;
  };
  std::unordered_map<uint32_t, At> devices;  // findDevice: the first track holding the id
  forEachDevice(*s, [&](const Device& d, const Track& t) { devices.emplace(d.id.value, At{&t, &d}); });
  const WireList& cur = wiresOf(*s);
  struct EndsHash {
    size_t operator()(const Wire* w) const noexcept {
      uint64_t h = std::hash<std::string_view>()(w->port) * 31u + std::hash<std::string_view>()(w->param);
      for (const uint32_t v : {w->from.value, w->to.value, w->noteSource.value, w->mixer.value, w->recordInput.value, w->mixerOut.value})
        h = (h ^ v) * 0x9E3779B97F4A7C15ull;
      return static_cast<size_t>(h ^ (h >> 32));
    }
  };
  struct EndsEq {
    bool operator()(const Wire* a, const Wire* b) const noexcept { return a->sameEnds(*b); }
  };
  std::unordered_set<const Wire*, EndsHash, EndsEq> ends;  // of `cur`, then of the run (the first wire with its ends)
  ends.reserve(cur.size() + run.size());
  for (const Wire& w : cur) ends.insert(&w);
  std::unordered_set<uint32_t> idsUsed;
  idsUsed.reserve(cur.size() + run.size());
  for (const Wire& w : cur) idsUsed.insert(w.id.value);
  for (size_t k = 0; k < run.size(); ++k) {
    failed = k;
    const Wire& w = std::get<AddWire>(run[k].v).wire;
    PQ_DOC_TRY(checkWire(w));
    if (devices.find(w.from.value) == devices.end()) return notFound("wire source device not found");
    const auto to = devices.find(w.to.value);
    if (to == devices.end()) return notFound("wire target device not found");
    if (!w.param.empty())  // TMM.5: a baked meta param is not a modulation target
      if (std::string why = metaParamBakedOnly(*to->second.device, w.param); !why.empty()) return invalid(why);
    if (w.chain)  // TMM.13-fix1 L7 (the devices are the snapshot's: a run adds none)
      if (std::string why = chainLinkProblem(*s, w); !why.empty()) return invalid(why);
    // As the walk of the wire list (by id) finds them: the first wire with this id or with these ends.
    const bool idUsed = idsUsed.count(w.id.value) != 0;
    const auto same = ends.find(&w);
    if (idUsed && (same == ends.end() || !((*same)->id < w.id))) return invalid("wire id already in use");
    if (same != ends.end()) return invalid("these two ports are already wired");
    idsUsed.insert(w.id.value);
    ends.insert(&w);
    cs.wires.push_back(w.id);
  }
  WireVec added;
  added.reserve(run.size());
  for (const Command& c : run) added.push_back(std::get<AddWire>(c.v).wire);
  auto np = copyOf(s);
  np->wires = std::make_shared<const WireList>(cur.with(std::move(added)));
  cs.mark(kChangeStructural);
  return Snapshot(std::move(np));
}

// Blocks removed (each with what is inside it, and their cables): commands [0, n) are RemoveDevice.
Res removeDevicesRun(const Snapshot& s, std::span<const Command> run, ChangeSet& cs, size_t& failed) {
  failed = 0;
  struct At {
    const Track* track;
    const Device* device;
  };
  std::unordered_map<uint32_t, At> devices;
  forEachDevice(*s, [&](const Device& d, const Track& t) { devices.emplace(d.id.value, At{&t, &d}); });
  struct PerTrack {
    const Track* track;
    std::unordered_map<uint32_t, std::vector<const Device*>> members;  // group → its own members (list order)
  };
  std::deque<PerTrack> tracks;
  auto of = [&](const Track* t) -> PerTrack& {
    for (PerTrack& x : tracks)
      if (x.track == t) return x;
    tracks.push_back({t, {}});
    for (const DevicePtr& d : t->devices)
      if (d->group.valid()) tracks.back().members[d->group.value].push_back(d.get());
    return tracks.back();
  };
  std::unordered_set<uint32_t> gone;
  std::vector<const Device*> level, next;
  for (size_t k = 0; k < run.size(); ++k) {
    failed = k;
    const DeviceId id = std::get<RemoveDevice>(run[k].v).device;
    const auto at = devices.find(id.value);
    if (!id.valid() || at == devices.end() || gone.count(id.value) != 0) return notFound("device not found");
    PerTrack& pt = of(at->second.track);
    // TX.groups: a group goes with its members (GU.2: at any depth; kMaxGroupDepth levels, as groupContains walks).
    level.assign(1, at->second.device);
    for (uint32_t depth = 0; !level.empty() && depth <= kMaxGroupDepth; ++depth) {
      next.clear();
      for (const Device* d : level) {
        if (!gone.insert(d->id.value).second) continue;
        cs.devices.push_back(d->id);
        if (!isGroupDevice(*d)) continue;
        if (const auto m = pt.members.find(d->id.value); m != pt.members.end()) next.insert(next.end(), m->second.begin(), m->second.end());
      }
      level.swap(next);
    }
  }
  auto np = copyOf(s);
  for (const PerTrack& pt : tracks) {
    Track& t = mutableTrack(*np, *findTrack(*np, pt.track->id));
    std::erase_if(t.devices, [&](const DevicePtr& d) { return gone.count(d->id.value) != 0; });
    cs.tracks.push_back(t.id);
  }
  cs.mark(kChangeStructural);
  std::vector<DeviceId> sorted;
  sorted.reserve(gone.size());
  for (const uint32_t g : gone) sorted.push_back(DeviceId{g});
  std::sort(sorted.begin(), sorted.end());
  dropWiresOf(*np, sorted, cs);  // T4.7: their wires go with them
  return Snapshot(std::move(np));
}

enum class RunKind : uint8_t { None, AddDevices, AddWires, RemoveDevices };
RunKind runKindOf(const Command& c, TrackId& track) {
  if (const AddDevice* a = std::get_if<AddDevice>(&c.v)) {
    if (!a->device || a->index != kAppend) return RunKind::None;
    track = a->track;
    return RunKind::AddDevices;
  }
  if (const AddWire* a = std::get_if<AddWire>(&c.v)) {
    const Wire& w = a->wire;
    const bool blocks = w.from.valid() && w.to.valid() && !w.fromNoteSource() && !w.toMixer() && !w.toRecordInput() && !w.fromMixerOut();
    return blocks ? RunKind::AddWires : RunKind::None;
  }
  return std::holds_alternative<RemoveDevice>(c.v) ? RunKind::RemoveDevices : RunKind::None;
}
// Shorter runs go one by one (a run's indices cost more than a few steps).
constexpr size_t kMinRun = 4;

// The commands in turn, each on the snapshot the one before made, runs in one pass. On a refusal `failed` is the step.
Res applySteps(const Snapshot& s, std::span<const Command> commands, ChangeSet& cs, size_t& failed) {
  Snapshot cur = s;
  for (size_t i = 0; i < commands.size();) {
    TrackId track, next;
    const RunKind kind = runKindOf(commands[i], track);
    size_t j = i + 1;
    if (kind != RunKind::None)
      while (j < commands.size() && runKindOf(commands[j], next) == kind && (kind != RunKind::AddDevices || next == track)) ++j;
    if (j - i < kMinRun) {
      failed = i;
      Res r = applyAny(cur, commands[i], cs);
      if (!r) return r;
      cur = std::move(r).value();
      ++i;
      continue;
    }
    const std::span<const Command> run = commands.subspan(i, j - i);
    size_t at = 0;
    Res r = kind == RunKind::AddDevices ? addDevicesRun(cur, run, cs, at)
            : kind == RunKind::AddWires ? addWiresRun(cur, run, cs, at)
                                        : removeDevicesRun(cur, run, cs, at);
    if (!r) {
      failed = i + at;
      return r;
    }
    cur = std::move(r).value();
    i = j;
  }
  return cur;
}

Res apply_(const Snapshot& s, const Batch& c, ChangeSet& cs) {
  ChangeSet acc;
  size_t i = 0;
  Res r = applySteps(s, c.commands, acc, i);
  if (!r) {
    Error e = std::move(r).error();
    e.message = std::string(label(c.commands[i])) + " (step " + std::to_string(i + 1) + " of " + c.label +
                "): " + e.message;
    return e;
  }
  if (*r != s) cs.merge(acc);
  return r;
}

Res applyAny(const Snapshot& s, const Command& c, ChangeSet& cs) {
  return std::visit([&](const auto& cmd) { return apply_(s, cmd, cs); }, c.v);
}

// Labels in CommandVariant order.
constexpr std::array<std::string_view, std::variant_size_v<CommandVariant>> kLabels = {
    "Add Track", "Delete Track", "Move Track", "Rename Track", "Track Colour", "Set Volume", "Set Pan",
    "Pan Law", "Mute", "Solo", "Arm", "Set Send", "Send Pre/Post", "Set Output", "Activate Track", "Track Tuning",
    "Group Tracks", "Ungroup Tracks", "Freeze Track", "Track Kind",
    "Monitor", "Audio Input", "MIDI Input", "Track Delay", "Note Input", "Punch", "Record Settings",
    "MIDI Mapping", "Remove MIDI Mapping",
    "Add Take Lane", "Delete Take Lane", "Rename Take Lane", "Audition Take", "Promote Take",
    "Add Clip", "Delete Clip", "Move Clip", "Resize Clip", "Clip Loop", "Clip Tuning", "Rename Clip",
    "Clip Colour", "Clip Signature", "Activate Clip", "Clip Fundamental", "Edit Audio Clip", "Add Sample",
    "Delete Sample", "Edit Sample",
    "Add Notes", "Delete Notes", "Edit Notes", "Move Note", "Resize Note", "Note Property",
    "JI Groups", "Written Pitches", "Note Curve", "Note Curves", "Clip Mode",
    "Add Automation Lane", "Delete Automation Lane", "Add Breakpoints", "Delete Breakpoints", "Edit Breakpoints",
    "Tempo", "Time Signature", "Loop", "Add Locator", "Delete Locator", "Edit Locator", "Add Groove", "Delete Groove", "Edit Groove", "Track Groove",
    "Add Tuning", "Delete Tuning", "Rename Tuning", "Tuning Colour", "Edit Tuning", "Tuning Parameter",
    "Default Tuning", "MTS-ESP Source", "Lock Envelopes", "Feedback-Loop Oversampling",
    "Add Device", "Delete Device", "Move Device", "Activate Device", "Device Parameter", "Device Setting",
    "Rename Device", "Device Preset", "Resize Editor", "Configure Plugin Param", "Device Group", "Knob Curve", "Edit Panel",
    "Add Wire", "Delete Wire", "Wire Amount", "Modulation Polarity", "Modulation Law", "Wire Reducer", "Cable Signal",
    "Move Cable", "Route Cable",
    "Add Meta Module", "Delete Meta Module", "Rename Meta Module", "Meta Module Parameter", "Meta Module Setting",
    "Edit Meta Module Data", "Lane Data",
    "Move in Circuit",
    "Batch"};

}  // namespace

std::string_view label(const Command& c) noexcept {
  if (const Batch* b = std::get_if<Batch>(&c.v)) return b->label.empty() ? kLabels.back() : std::string_view(b->label);
  return kLabels[c.v.index()];
}

namespace {
// T4.18: after the whole command, every lane of a device-kind param (isDeviceParamKind) lives on its laneHome: a lane
// whose device or wire is gone is removed, one whose device moved to another track (or a wire's target) moves there. After the whole command, so a Batch that takes devices out and puts them back with their ids
// (Group / Ungroup Devices, Hot-Swap) keeps their lanes where they are. Only lanes of those kinds are looked at; a
// project without any costs one walk over its tracks' lane lists.
Snapshot finishDeviceLanes(const Snapshot& s, ChangeSet& cs) {
  struct Seen {
    TrackId track;
    LaneId lane;
    ParamRef param;
  };
  std::vector<Seen> seen;
  forEachTrack(*s, [&](const Track& t, const Track*) {
    for (const LanePtr& l : t.lanes)
      if (isDeviceParamKind(l->param.kind)) seen.push_back({t.id, l->id, l->param});
  });
  if (seen.empty()) return s;
  // Where each device lives now (one walk).
  std::unordered_map<uint32_t, TrackId> deviceTrack;
  forEachDevice(*s, [&](const Device& d, const Track& t) { deviceTrack.emplace(d.id.value, t.id); });
  auto home = [&](const ParamRef& r) -> TrackId {
    const std::unordered_map<uint32_t, TrackId>* m = &deviceTrack;
    uint32_t key = r.owner;
    if (r.kind == ParamKind::WireAmount) {
      const Wire* w = findWire(*s, WireId{r.owner});
      if (w == nullptr) return {};
      key = w->to.value;
    }
    const auto it = m->find(key);
    return it == m->end() ? TrackId{} : it->second;
  };
  std::shared_ptr<Project> np;
  for (const Seen& x : seen) {
    const TrackId h = home(x.param);
    if (h == x.track) continue;
    if (!np) np = copyOf(s);
    // Each step re-resolves its track (no Track& is held across a mutableTrack call: M4 review H1).
    LanePtr moved;
    {
      Track& from = mutableTrack(*np, *findTrack(*np, x.track));
      const auto it = std::find_if(from.lanes.begin(), from.lanes.end(), [&](const LanePtr& l) { return l->id == x.lane; });
      moved = *it;
      from.lanes.erase(it);
    }
    cs.lanes.push_back(x.lane);
    cs.tracks.push_back(x.track);
    if (h.valid()) {
      mutableTrack(*np, *findTrack(*np, h)).lanes.push_back(std::move(moved));
      cs.tracks.push_back(h);
    }
  }
  if (!np) return s;
  cs.mark(kChangeStructural);
  return Snapshot(std::move(np));
}

// AQ.4: after a structural command, a chain link whose ends are no longer the terminals and members of one group (the
// group dissolved in the Device view or off the path, a block taken out) is an ordinary cable from now on: the same
// cable, planned in id order (model.h "Modulation wires"). Such a project used to save and then not load (the loader
// checks chainLinkProblem). Free while the project has no chain link; else one pass over the blocks.
Snapshot finishChainLinks(const Snapshot& s, ChangeSet& cs) {
  if (cs.tracks.empty()) return s;  // (cables only: AddWire checks its own, and no block changed its group)
  const WireList& ws = wiresOf(*s);
  if (std::none_of(ws.begin(), ws.end(), [](const Wire& w) { return w.chain; })) return s;
  std::unordered_map<uint32_t, DeviceLoc> at;
  forEachTrack(*s, [&](const Track& t, const Track*) {
    for (uint32_t i = 0; i < t.devices.size(); ++i) at.emplace(t.devices[i]->id.value, DeviceLoc{&t, t.devices[i].get(), i});
  });
  const auto find = [&](DeviceId d) {
    const auto it = at.find(d.value);
    return it != at.end() ? it->second : DeviceLoc{};
  };
  WireVec plain;
  for (const Wire& w : ws)
    if (w.chain && !chainLinkProblem(w, find(w.from), find(w.to)).empty()) plain.push_back(w);
  if (plain.empty()) return s;
  for (Wire& w : plain) {
    w.chain = false;
    cs.wires.push_back(w.id);
  }
  auto np = copyOf(s);
  np->wires = std::make_shared<const WireList>(ws.with(std::move(plain)));
  cs.mark(kChangeStructural);
  return Snapshot(std::move(np));
}

// VP.9: after a structural command (AQ.4: or one that changed the grooves), a control mapping whose device (MM.1: track,
// send, wire, tuning, groove) is gone leaves with it (one undo step brings both back). Free while the project has no
// mapping.
Snapshot finishControlMappings(const Snapshot& s, ChangeSet& cs) {
  const ControlMappingList& v = controlMappingsOf(*s);
  if (v.empty()) return s;
  ControlMappingList kept;
  for (const ControlMapping& m : v)
    if (paramTargetExists(*s, m.target)) kept.push_back(m);  // MM.1: any param's owner
  if (kept.size() == v.size()) return s;
  auto np = copyOf(s);
  np->controlMappings = kept.empty() ? nullptr : std::make_shared<const ControlMappingList>(std::move(kept));
  cs.mark(kChangeMeta);
  return Snapshot(std::move(np));
}

// IS.7: after a structural command, the place of what is gone or in something else now goes with it (one undo step brings
// both back): what is stored always holds. Free while nothing was moved in the circuit; else one walk over the blocks.
Snapshot finishCircuitPlaces(const Snapshot& s, ChangeSet& cs) {
  if (!s->circuitPlaces) return s;
  const PlaceIndex index(*s);
  CircuitPlaces next = *s->circuitPlaces;
  size_t gone = 0;
  for (LayoutPlaces& l : next.layouts) {
    gone += std::erase_if(l.places, [&](const CircuitPlace& p) { return index.parentOf(p.key) != p.parent; });
    gone += std::erase_if(l.resets, [&](const auto& r) { return index.parentOf({r.first, PlacePart::Island}) == 0; });
  }
  if (gone == 0) return s;
  auto np = copyOf(s);
  np->circuitPlaces = next.empty() ? nullptr : std::make_shared<const CircuitPlaces>(std::move(next));
  cs.mark(kChangeMeta);
  return Snapshot(std::move(np));
}

// BR21.G2: a CABLE-SOURCE picker's "on" control (panel element "cablesource": slot 0 the input, slot 1 a Control — the
// dynamics' Sidechain switch) follows its cables: whenever a command changes which cable-source wires reach that input
// (edit_ops.h crossTrackWiresInto: another track's, or an earlier point of its own chain) — a cable drawn onto its jack,
// picked, deleted by hand, gone with its source block — "on" becomes 1 while one reaches it, 0 when none does, in the
// same command (one undo step). A command that changes none of them leaves it alone (the switch may still be turned off
// by hand while a cable is there). Only after a command that touched wires; a project without pickers costs a pass over
// its blocks' panels, one with them two over its cables (IS.9: however many there are).
Res finishSidechains(const Snapshot& before, Snapshot cur, ChangeSet& cs) {
  if (cs.wires.empty()) return cur;
  struct Picker {
    Binding in, on;
  };
  std::vector<Picker> pickers;
  forEachTrack(*cur, [&](const Track& t, const Track*) {
    for (const DevicePtr& d : t.devices)
      if (d->panel)
        for (const PanelElement& e : d->panel->elements) {
          if (e.kind != "cablesource") continue;
          const Binding* in = e.binding(0);
          const Binding* on = e.binding(1);
          if (in != nullptr && on != nullptr && in->kind == BindingKind::Input && on->kind == BindingKind::Control && on->device.valid())
            pickers.push_back({*in, *on});
        }
  });
  if (pickers.empty()) return cur;
  std::vector<ops::CableInput> inputs;
  for (const Picker& k : pickers) inputs.push_back({k.in.device, k.in.name});
  const auto was = ops::crossTrackWiresInto(*before, nullptr, inputs), now = ops::crossTrackWiresInto(*cur, nullptr, inputs);
  for (size_t i = 0; i < pickers.size(); ++i) {
    if (was[i] == now[i]) continue;
    const Picker& k = pickers[i];
    const Device* d = findDevice(*cur, k.on.device).device;
    if (d == nullptr) continue;
    const double want = now[i].empty() ? 0.0 : 1.0;
    const DeviceValue* v = d->param(k.on.name);
    if (v != nullptr ? v->value == want : want == 0.0) continue;
    Res r = applyAny(cur, SetDeviceParam{k.on.device, k.on.name, want}, cs);
    if (!r) return r;
    cur = std::move(r).value();
  }
  return cur;
}

// SV.3a (racks.h chainGates): after a structural command, the Gates of the chains it silenced or let play again: the soloed
// chain of a rack deleted, cut off, ungrouped or wired into another rack, a chain wired in beside a soloed one. Written where
// the answer changed (a Gate set by hand is left alone). A Gate new to the project counts as one that played, so it is closed
// where it should be, and opened only in a chain beside ones that were there or on its own (copied out of a rack that silenced
// it): a closed Gate in a rack or a track that is new as a whole was closed by whoever made it.
// Costs a pass over the blocks while no chain is off, soloed or silent; else the racks of the tracks the command touched.
Res finishRackGates(const Snapshot& before, Snapshot cur, ChangeSet& cs) {
  auto atStake = [](const Track& t) {
    return std::any_of(t.devices.begin(), t.devices.end(), [](const DevicePtr& d) {
      if (d->settings.empty()) return false;
      if (d->setting(kChainOnSetting) != nullptr || d->setting(kChainSoloSetting) != nullptr) return true;
      if (rackRole(*d) != RackRole::Gate) return false;
      const DeviceValue* v = d->param(kValueParam);
      return v != nullptr && v->value != 1.0;
    });
  };
  std::vector<DeviceId> ends;  // of the cables that changed
  auto touched = [&](const Track& t) {
    if (ends.empty()) {
      for (const WireId id : cs.wires)
        for (const Project* p : {before.get(), cur.get()})
          if (const Wire* w = findWire(*p, id)) ends.push_back(w->from), ends.push_back(w->to);
      std::sort(ends.begin(), ends.end());
    }
    return std::any_of(t.devices.begin(), t.devices.end(),
                       [&](const DevicePtr& d) { return isGroupDevice(*d) && std::binary_search(ends.begin(), ends.end(), d->id); });
  };
  std::unordered_map<uint32_t, double> was;  // what each Gate should have been, for the tracks looked at
  auto playedBefore = [&](DeviceId gate) -> std::optional<double> {
    if (was.count(gate.value) == 0) {
      const Track* t = findDevice(*before, gate).track;
      if (t == nullptr) return std::nullopt;
      for (const ChainGate& g : chainGates(*before, *t))
        if (g.block.valid()) was.emplace(g.block.value, g.plays);
    }
    const auto it = was.find(gate.value);
    return it != was.end() ? std::optional<double>(it->second) : std::nullopt;
  };
  std::vector<ChainGate> write;
  forEachTrack(*cur, [&](const Track& t, const Track*) {
    if (!atStake(t)) return;
    const Track* old = findTrackPtr(*before, t.id);
    if (old == &t && !touched(t)) return;
    const std::vector<ChainGate> gates = chainGates(*cur, t);
    for (const ChainGate& g : gates) {
      if (!g.block.valid() || g.value == g.plays) continue;
      const std::optional<double> played = playedBefore(g.block);
      auto joins = [&] {
        return old != nullptr && (!g.rack.valid() || std::any_of(gates.begin(), gates.end(), [&](const ChainGate& x) {
                 return x.rack == g.rack && findDevice(*before, x.chain).device != nullptr;
               }));
      };
      if (played ? *played != g.plays : g.plays == 0.0 || joins()) write.push_back(g);
    }
  });
  for (const ChainGate& g : write) {
    Res r = applyAny(cur, SetDeviceParam{g.block, std::string(kValueParam), g.plays}, cs);
    if (!r) return r;
    cur = std::move(r).value();
  }
  return cur;
}

// GU.3 (pq/document/panel.h "Rules"): after a structural command, a group panel's elements whose bindings no longer
// hold (their block deleted, moved to another track, taken out of the group) leave the panel in the same command, so
// one undo step brings both back. Only the tracks the command touched are looked at; a track without panels costs one
// pass over its blocks.
Snapshot finishPanels(const Snapshot& s, ChangeSet& cs) {
  std::shared_ptr<Project> np;
  for (const TrackId id : cs.tracks) {
    const auto path = findTrack(np ? *np : *s, id);
    if (!path) continue;
    const Track& t = trackAt(np ? *np : *s, *path);
    std::vector<std::pair<DeviceId, PanelPtr>> pruned;
    std::optional<DeviceIndex> index;  // FD.8: one for the track's panels (made at its first panel)
    for (const DevicePtr& d : t.devices)
      if (d->panel) {
        if (!index) index.emplace(t.devices);
        PanelPtr p = prunePanel(d->panel, *index, d->id);
        if (p != d->panel) pruned.emplace_back(d->id, std::move(p));
      }
    if (pruned.empty()) continue;
    if (!np) np = copyOf(s);
    Track& mt = mutableTrack(*np, *path);
    for (auto& [dev, panel] : pruned) {
      for (DevicePtr& d : mt.devices)
        if (d->id == dev) {
          auto x = std::make_shared<Device>(*d);
          x->panel = std::move(panel);
          d = std::move(x);
        }
      cs.devices.push_back(dev);
    }
  }
  return np ? Snapshot(std::move(np)) : s;
}

// MX.9 (modules.h "the Math module", TWO-WAY; docs/plans/MX.md "MX.9" "Sync, one hook"): after the whole command, every
// Math group whose inside the command changed — a block, a cable or a group in it added, removed or edited; the typed
// value of a module inside it — and every Math group around such a one has its equation printed again from its circuit
// (mathCircuitEquation) and stored on its panel (mathPanel rebuilt for the new text). MX.10: a circuit that is no
// expression puts the module in the no-equation state (text "", the printer's reason beside it; still a Math module),
// and a module whose face does not fit where it sits (compact directly inside a Math module, full elsewhere) is
// re-faced. Part of the command (one undo step); no edit knows about it. Free while the touched tracks hold no Math
// module; a knob turn costs one device lookup unless the knob is a typed value inside a module inside a Math module.
Snapshot finishMath(const Snapshot& before, const Snapshot& s, ChangeSet& cs) {
  // The devices of the tracks the command touched (a cable edit names no track: its ends' tracks), and which of their
  // groups are Math modules (the group of a Tolerance block).
  struct Side {
    const Project& p;
    std::unordered_map<uint32_t, const Device*> device;
    std::unordered_set<uint32_t> math;
    std::unordered_set<const Track*> seen;
    void add(const Track* t) {
      if (t == nullptr || !seen.insert(t).second) return;
      for (const DevicePtr& d : t->devices) {
        device.emplace(d->id.value, d.get());
        if (!d->settings.empty() && d->group.valid() && isValueDevice(*d) && mathRole(*d) == kMathToleranceRole) math.insert(d->group.value);
      }
    }
    const Device* find(DeviceId id, bool search) {
      auto it = device.find(id.value);
      if (it == device.end() && search) {
        add(findDevice(p, id).track);
        it = device.find(id.value);
      }
      return it != device.end() ? it->second : nullptr;
    }
  };
  Side now{*s, {}, {}, {}}, was{*before, {}, {}, {}};
  std::vector<DeviceId> at;  // the groups whose inside changed
  // Free while no touched track holds a Math module: a scan of those tracks' blocks, nothing built. (A cable edit
  // names no track: its ends' tracks; a batch of many cables: the whole project.)
  bool any = false;
  // MX.16: a module inside a Math module RENAMED (no structural change): its name is its line's variable in the text
  // around it (modules.h mathBlocks "Printed back").
  bool renamed = false;
  // MX.24: a Math group's face settings changed (meta): its face is rebuilt.
  if (!cs.structural())
    for (const DeviceId id : cs.devices) {
      const Device* a = findDevice(*before, id).device;
      const Device* b = findDevice(*s, id).device;
      renamed = renamed || (a != nullptr && b != nullptr && b->group.valid() && a->name != b->name);
      if (a != nullptr && b != nullptr && isGroupDevice(*b))
        for (const std::string_view n : {kMathOpenSetting, kMathPlotZoomSetting}) {
          const DeviceValue *x = a->setting(n), *y = b->setting(n);
          renamed = renamed || (x == nullptr) != (y == nullptr) || (x != nullptr && x->value != y->value);
        }
    }
  if ((cs.structural() || renamed) && (!cs.devices.empty() || !cs.wires.empty())) {
    const auto holdsMath = [](const Track* t) {
      if (t != nullptr)
        for (const DevicePtr& d : t->devices)
          if (!d->settings.empty() && isValueDevice(*d) && mathRole(*d) == kMathToleranceRole) return true;
      return false;
    };
    for (const Project* p : {s.get(), before.get()}) {
      for (const TrackId id : cs.tracks) any = any || holdsMath(findTrackPtr(*p, id));
      if (any || cs.wires.empty()) continue;
      if (cs.wires.size() > 16) {
        forEachTrack(*p, [&](const Track& t, const Track*) { any = any || holdsMath(&t); });
        continue;
      }
      for (const WireId w : cs.wires)
        if (const Wire* x = findWire(*p, w))
          for (const DeviceId end : {x->from, x->to})
            if (end.valid() && !any) any = holdsMath(findDevice(*p, end).track);
    }
  }
  if (any) {
    for (Side* side : {&now, &was}) {
      for (const TrackId id : cs.tracks) side->add(findTrackPtr(side->p, id));
      const auto note = [&](DeviceId id, bool search) {
        const Device* d = side->find(id, search);
        if (d == nullptr) return;
        if (isGroupDevice(*d)) at.push_back(d->id);
        if (d->group.valid()) at.push_back(d->group);
      };
      for (const DeviceId d : cs.devices) note(d, false);
      for (const WireId w : cs.wires)
        if (const Wire* x = findWire(side->p, w)) {
          if (x->from.valid()) note(x->from, true);
          if (x->to.valid()) note(x->to, true);
        }
    }
  }
  // A knob: only a value block right inside a Math circuit matters (two scans of its track, nothing built).
  for (const ParamRef& r : cs.params) {
    if (r.kind != ParamKind::DeviceParam) continue;
    const DeviceLoc l = findDevice(*s, DeviceId{r.owner});
    if (l.device == nullptr || !isValueDevice(*l.device) || !l.device->group.valid()) continue;
    const uint32_t role = mathRole(*l.device);
    if (role == kMathToleranceRole) continue;
    DeviceId reads = l.device->group;  // role 0: a value block of a circuit
    if (role != 0) {  // a typed value: the module AROUND its module prints it (a module's own letters are its inputs)
      reads = {};
      for (const DevicePtr& d : l.track->devices)
        if (d->id == l.device->group) reads = d->group;
    }
    if (!reads.valid()) continue;
    for (const DevicePtr& d : l.track->devices)
      if (d->group == reads && !d->settings.empty() && isValueDevice(*d) && mathRole(*d) == kMathToleranceRole) {
        at.push_back(reads);
        break;
      }
  }
  if (at.empty()) return s;
  std::sort(at.begin(), at.end());
  at.erase(std::unique(at.begin(), at.end()), at.end());
  std::vector<DeviceId> math;  // the Math groups among them and around them
  for (const DeviceId g : at) {
    DeviceId x = g;
    for (uint32_t depth = 0; x.valid() && depth <= kMaxGroupDepth; ++depth) {
      const Device* d = now.find(x, true);
      if (d == nullptr) break;  // (a group the command removed)
      if (now.math.count(x.value) != 0 && std::find(math.begin(), math.end(), x) == math.end()) math.push_back(x);
      x = d->group;
    }
  }
  Snapshot cur = s;
  // A touched group that shows an equation and is no Math module (its Tolerance block was taken out): a plain group too.
  for (const DeviceId g : at) {
    const Device* d = now.find(g, true);
    if (d == nullptr || !d->hasPanel() || now.math.count(g.value) != 0) continue;
    if (std::none_of(d->panel->elements.begin(), d->panel->elements.end(), [](const PanelElement& x) { return x.kind == kMathEquationKind; })) continue;
    Panel plain = *d->panel;
    std::erase_if(plain.elements, [](const PanelElement& x) { return x.kind == kMathEquationKind; });
    PanelPtr panel = plain.empty() ? nullptr : std::make_shared<const Panel>(std::move(plain));
    if (Res r = editDeviceAt(cur, g, cs, kChangeMeta, [&](Device& x) {
          x.panel = panel;
          return ok();
        }))
      cur = std::move(r).value();
  }
  if (math.empty()) return cur;
  MathCircuits circuits(*s);
  for (const DeviceId m : math) {
    const std::optional<MathInfo> info = mathInfo(*s, m);
    std::string why;
    const std::optional<std::string> text = circuits.equation(m, &why);
    const Device& g = *findDevice(*s, m).device;
    // MX.10: the face follows context — compact directly inside a Math module, full anywhere else.
    const bool compact = g.group.valid() && now.math.count(g.group.value) != 0;
    // (MX.18b: the round face of a single operation is the same in and out of a Math module — faced either way while
    // the text stands; it has no scope, so it would read as compact.)
    // MX.24: an opened single operation (its `mathOpen`) has the full face wherever it is, with the box's collapse
    // control; the face is rebuilt when the setting and the face disagree.
    const MathFace mf = mathFaceOf(g);
    bool collapsible = false;
    if (g.hasPanel())
      for (const PanelElement& x : g.panel->elements)
        collapsible = collapsible || (x.kind == kMathEquationKind && !x.text(kMathCollapseField, "").empty());
    const bool opNow = g.hasPanel() && mathPanelOp(*g.panel);
    bool zoomed = true;  // (the plot's zoom field says the setting's zoom)
    if (g.hasPanel())
      for (const PanelElement& x : g.panel->elements)
        if (x.kind == kMathPlotKind) zoomed = static_cast<int32_t>(x.number(kMathPlotZoomField, 0.0)) == mf.zoom;
    const bool faced = g.hasPanel() && zoomed && (opNow ? !mf.open : collapsible ? mf.open : mathPanelCompact(*g.panel) == compact);
    // MX.10 (modules.h "TWO-WAY"): not printable is the no-equation state — text "", the reason beside it; still Math.
    if (faced && (text ? *text == info->equation : info->equation.empty() && info->reason == why)) continue;
    const std::optional<MathScript> e = text ? parseMathScript(*text) : std::nullopt;  // MX.16: a program's lines
    const std::string_view last = info->equation.empty() ? info->last : info->equation;
    const PanelPtr panel = std::make_shared<const Panel>(
        e ? mathPanel(*e, info->roles, compact, mf) : mathPanel(MathExpr{}, info->roles, compact, why, last, mf));
    if (g.panel && *panel == *g.panel) continue;
    const auto taps = [](const PanelPtr& x) { return x ? panelTaps(*x) : std::vector<PanelTap>{}; };
    const ChangeFlag cls = taps(panel) == taps(g.panel) ? kChangeMeta : kChangeStructural;
    if (Res r = editDeviceAt(cur, m, cs, cls, [&](Device& d) {
          d.panel = panel;
          return ok();
        }))
      cur = std::move(r).value();
  }
  return cur;
}

// T5.3: after the whole command (a Batch's steps may separate two clips and join them again), the crossfades whose
// clips are no longer adjacent are dropped, on the audio tracks the command touched.
Snapshot finishCrossfades(const Snapshot& s, ChangeSet& cs) {
  std::shared_ptr<Project> np;
  for (const TrackId id : cs.tracks) {
    const auto path = findTrack(np ? *np : *s, id);
    if (!path) continue;
    const Track& t = trackAt(np ? *np : *s, *path);
    if (t.kind != TrackKind::Audio) continue;
    bool loose = false;
    for (size_t i = 0; i < t.clips.size() && !loose; ++i) loose = looseCrossfade(t, i);
    if (!loose) continue;
    if (!np) np = copyOf(s);
    dropLooseCrossfades(mutableTrack(*np, *path), cs);
  }
  return np ? Snapshot(std::move(np)) : s;
}
// FZ.1: a frozen track's own wires (ownedByFrozen), in id order, without their view-only tap.
WireVec ownWires(const Project& p, const Track& t) {
  WireVec out;
  for (const Wire& w : wiresOf(p))
    if (ownedByFrozen(t, w)) {
      out.push_back(w);
      out.back().tap.reset();
      out.back().route.clear();  // CB.1
    }
  return out;
}
}  // namespace

TrackId frozenConflict(const Project& before, const Project& after) {
  std::vector<const Track*> frozen;
  forEachTrack(before, [&](const Track& t, const Track*) {
    if (t.frozen) frozen.push_back(&t);
  });
  for (const Track* a : frozen) {
    const Track* b = findTrackPtr(after, a->id);
    if (b == nullptr || !b->frozen || a == b) continue;  // gone, unfrozen by the command, or untouched
    bool same = sameFrozenContent(*a, *b);
    if (!same && before.timeline != after.timeline && after.timeline) {
      // A tempo edit re-syncs warp-Off clips: compare against the old content synced the same way.
      const TrackPtr synced = syncedTrack(*after.timeline, std::make_shared<const Track>(*a));
      same = sameFrozenContent(*synced, *b);
    }
    if (same && before.wires != after.wires) same = ownWires(before, *a) == ownWires(after, *b);
    if (!same) return a->id;
  }
  if (before.wires != after.wires)  // a wire edit leaves the tracks' pointers alone
    for (const Track* a : frozen) {
      const Track* b = findTrackPtr(after, a->id);
      if (b != nullptr && b->frozen && a == b && ownWires(before, *a) != ownWires(after, *b)) return a->id;
    }
  return {};
}

namespace {
// What follows a whole command: its follow-ups, and the rules checked once after it.
Result<Snapshot> followUps(const Snapshot& s, Snapshot cur, ChangeSet& changes);
Status checkCommand(const Snapshot& s, const Snapshot& cur, const ChangeSet& changes);
Result<Snapshot> finishCommand(const Snapshot& s, Snapshot cur, ChangeSet& changes);
}  // namespace

Result<Snapshot> apply(const Snapshot& s, const Command& c, ChangeSet& changes) {
  Res r = applyAny(s, c, changes);
  if (!r) return r;
  return finishCommand(s, std::move(r).value(), changes);
}

namespace detail {
Result<Snapshot> applyAll(const Snapshot& s, std::span<const Command> commands, ChangeSet& changes) {
  size_t failed = 0;
  ChangeSet acc;
  Res r = applySteps(s, commands, acc, failed);
  if (!r) return r;
  if (*r != s) changes.merge(acc);
  return finishCommand(s, std::move(r).value(), changes);
}

Result<Snapshot> applyUnfinished(const Snapshot& s, std::span<const Command> commands, ChangeSet& changes) {
  size_t failed = 0;
  ChangeSet acc;
  Res r = applySteps(s, commands, acc, failed);
  if (!r) return r;
  PQ_DOC_TRY(checkCommand(s, *r, acc));
  if (*r != s) changes.merge(acc);
  return r;
}

Result<Snapshot> finishSteps(const Snapshot& before, const Snapshot& after, ChangeSet& changes) {
  return followUps(before, after, changes);
}
}  // namespace detail

namespace {
thread_local uint64_t followUpCount = 0;

Result<Snapshot> followUps(const Snapshot& s, Snapshot cur, ChangeSet& changes) {
  changes.normalize();
  if (cur != s && changes.structural()) {  // T4.18: device lanes follow their devices (after the whole command)
    ++followUpCount;
    cur = finishDeviceLanes(cur, changes);
    cur = finishPanels(cur, changes);  // GU.3
    cur = finishChainLinks(cur, changes);  // AQ.4
    Res sc = finishSidechains(s, cur, changes);  // BR21.G2: a sidechain switch follows its cables
    if (!sc) return sc;
    Res gates = finishRackGates(s, std::move(sc).value(), changes);  // SV.3a: a rack's Gates follow its chains
    if (!gates) return gates;
    cur = std::move(gates).value();
    cur = finishCircuitPlaces(cur, changes);  // IS.7
    changes.normalize();
  }
  if (cur != s && (changes.structural() || cur->grooves != s->grooves)) {  // VP.9; AQ.4: a groove goes without a structural change
    cur = finishControlMappings(cur, changes);
    changes.normalize();
  }
  if (cur != s && (changes.structural() || !changes.params.empty() || !changes.devices.empty())) {  // MX.9: a Math group's text follows its circuit
    cur = finishMath(s, cur, changes);
    changes.normalize();
  }
  if (cur != s && changes.has(kChangeSequence)) {
    cur = finishCrossfades(cur, changes);
    changes.normalize();
  }
  return cur;
}

Status checkCommand(const Snapshot& s, const Snapshot& cur, const ChangeSet& changes) {
  // FZ.1 (model.h "Frozen tracks"; D4): one rule after the whole command, its follow-ups included.
  if (cur != s && frozenConflict(*s, *cur).valid())
    return Error{ErrorCode::InvalidArgument, std::string(kFrozenRefusal), {}};
  // RT.1 (audio_in.h "Loops"): no edit closes a loop through an Audio In — a reroute, a cable, a moved device, a send
  // (stored once turned up: a Param change). Free while the project has no Audio In cable.
  if (cur != s && (changes.structural() || std::any_of(changes.params.begin(), changes.params.end(), [](const ParamRef& r) {
                     return r.kind == ParamKind::TrackSend || r.kind == ParamKind::TrackMonitor;  // BR22.M
                   })))
    PQ_DOC_TRY(checkAudioInEdit(*s, *cur));
  // VP.4b (plugin_devices.h kPluginPerVoiceRefusal): no edit puts a plugin inside an instrument group — an insert, a
  // move into a group, a notes cable that makes its group one. Free while the project has no plugin device.
  if (cur != s && changes.structural()) PQ_DOC_TRY(checkPluginsOutsideVoices(*cur));
  return ok();
}

Result<Snapshot> finishCommand(const Snapshot& s, Snapshot cur, ChangeSet& changes) {
  Result<Snapshot> r = followUps(s, std::move(cur), changes);
  if (!r) return r;
  PQ_DOC_TRY(checkCommand(s, *r, changes));
  return r;
}
}  // namespace

uint64_t followUpPasses() noexcept { return followUpCount; }

// MX.16 (modules.h): the Math modules in the no-equation state whose circuit prints NOW get their text and face (a
// project saved before circuits of nested modules printed as programs: bug 2026-12-08_20-51-34 showed "?" for a valid
// filter). One scan of the devices; nothing built unless such a module exists.
Snapshot mathTextsRefreshed(const Snapshot& s) {
  if (!s) return s;
  std::unordered_set<uint32_t> math;
  std::vector<DeviceId> stale;
  forEachTrack(*s, [&](const Track& t, const Track*) {
    for (const DevicePtr& d : t.devices) {
      if (!d->settings.empty() && d->group.valid() && isValueDevice(*d) && mathRole(*d) == kMathToleranceRole) math.insert(d->group.value);
      if (!isGroupDevice(*d) || !d->hasPanel()) continue;
      for (const PanelElement& e : d->panel->elements)
        if (e.kind == kMathEquationKind && e.text(kMathEquationField, "").empty() && !e.text(kMathReasonField, "").empty()) stale.push_back(d->id);
    }
  });
  std::erase_if(stale, [&](DeviceId g) { return math.count(g.value) == 0; });
  if (stale.empty()) return s;
  MathCircuits circuits(*s);
  Snapshot cur = s;
  ChangeSet cs;
  for (const DeviceId g : stale) {
    const std::optional<std::string> text = circuits.equation(g);
    const std::optional<MathScript> e = text ? parseMathScript(*text) : std::nullopt;
    const std::optional<MathInfo> info = mathInfo(*s, g);
    if (!e || !info) continue;
    const Device& dev = *findDevice(*s, g).device;
    const bool compact = dev.group.valid() && math.count(dev.group.value) != 0;
    const PanelPtr panel = std::make_shared<const Panel>(mathPanel(*e, info->roles, compact, mathFaceOf(dev)));
    if (Res r = editDeviceAt(cur, g, cs, kChangeMeta, [&](Device& d) {
          d.panel = panel;
          return ok();
        }))
      cur = std::move(r).value();
  }
  return cur;
}

// EQ.7 (modules_eq.h).
Snapshot eqStripsRefreshed(const Snapshot& s) {
  if (!s) return s;
  std::vector<DeviceId> old;
  forEachTrack(*s, [&](const Track& t, const Track*) {
    for (const DevicePtr& d : t.devices)
      if (isGroupDevice(*d) && d->hasPanel() && eqStripCannotFold(*d->panel)) old.push_back(d->id);
  });
  Snapshot cur = s;
  ChangeSet cs;
  for (const DeviceId g : old) {
    const std::optional<EqInfo> e = eqInfo(*s, g);
    if (!e) continue;
    const PanelPtr panel = std::make_shared<const Panel>(layEqStrip(*findDevice(*s, g).device->panel, e->bands));
    if (Res r = editDeviceAt(cur, g, cs, kChangeMeta, [&](Device& d) {
          d.panel = panel;
          return ok();
        }))
      cur = std::move(r).value();
  }
  return cur;
}

}  // namespace pq::doc
