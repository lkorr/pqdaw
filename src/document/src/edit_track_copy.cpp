// Copies of whole tracks (BR25.B; edit_track_copy.h).

#include <algorithm>
#include <unordered_map>

#include "edit_common.h"
#include "edit_paths.h"
#include "pq/document/audio_in.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_track_copy.h"
#include "pq/document/edit_tracks.h"

namespace pq::doc::ops {

using namespace detail;

namespace {

// Makes the copies of one set: first every track and take lane gets its new id (they name each other), then the tracks are
// built, then what may only be said once all of them exist (sends and outputs among them, cables, the lanes of cables).
class Copier {
public:
  Copier(const Project& p, IdSource& ids, Edit& e, TrackCopies* made) : p_(p), ids_(ids), names_(p), e_(e), made_(made) {}

  void number(const Track& t) {
    const TrackId id = ids_.track();
    tracks_.emplace(t.id.value, id);
    if (made_ != nullptr) made_->tracks.emplace_back(t.id, id);
    for (const TrackPtr& c : t.children) number(*c);
  }
  TrackId of(TrackId t) const {
    const auto it = tracks_.find(t.value);
    return it != tracks_.end() ? it->second : TrackId{};
  }

  TrackPtr copy(const Track& t) {
    Track n = t;
    n.id = of(t.id);
    n.name = names_.takeCopy(t.kind, t.name);
    n.mixer.arm = false;  // (two armed tracks would record the same)
    n.mixer.sends.clear();
    for (const Send& s : t.mixer.sends) {
      if (const TrackId to = of(s.target); to.valid()) {
        after_.push_back(SetSendLevel{n.id, to, s.levelDb});
        if (s.preFader) after_.push_back(SetSendPreFader{n.id, to, true});
      } else if (findTrackPtr(p_, s.target) != nullptr) {
        n.mixer.sends.push_back(s);
      }
    }
    if (const Output& out = t.mixer.output; out.kind == OutputKind::Track) {
      if (const TrackId to = of(out.track); to.valid()) after_.push_back(SetTrackOutput{n.id, Output{OutputKind::Track, to}});
      if (of(out.track).valid() || findTrackPtr(p_, out.track) == nullptr) n.mixer.output = {};
    }
    std::unordered_map<uint32_t, LaneId> takes;
    for (TakeLanePtr& l : n.takes) {
      TakeLane c;
      c.id = ids_.lane();
      c.name = l->name;
      for (const ClipSlot& s : l->clips) c.clips.push_back(cloneSlot(s, ids_, false));
      takes.emplace(l->id.value, c.id);
      l = std::make_shared<const TakeLane>(std::move(c));
    }
    const auto takeOf = [&](LaneId l) {
      const auto it = takes.find(l.value);
      return it != takes.end() ? it->second : LaneId{};
    };
    n.auditionTake = takeOf(t.auditionTake);
    for (ClipSlot& s : n.clips) {
      const LaneId take = takeOf(s.take);
      s = cloneSlot(s, ids_, false);
      s.take = take;
    }
    BlockSet blocks;
    blocks.devices = t.devices;
    const size_t first = e_.copies.size();
    n.devices = remapBlocks(blocks, ids_, &e_.copies).devices;
    for (size_t i = first; i < e_.copies.size(); ++i) devices_.emplace(e_.copies[i].first.value, e_.copies[i].second);
    for (DevicePtr& d : n.devices)
      if (const TrackId bus = isBusDevice(*d) ? of(busOf(*d)) : TrackId{}; bus.valid()) {
        auto c = std::make_shared<Device>(*d);
        for (DeviceValue& v : c->settings)
          if (v.name == kBusSetting) v.value = static_cast<double>(bus.value);
        d = std::move(c);
      }
    n.lanes.clear();
    for (const LanePtr& l : t.lanes) lane(*l, n);
    for (TrackPtr& c : n.children) c = copy(*c);
    return std::make_shared<const Track>(std::move(n));
  }

  void cables(std::span<const Wire> wires) {
    for (const Wire& w : wires) {
      Wire c = w;
      c.from = device(w.from);
      c.noteSource = of(w.noteSource);
      c.mixerOut = of(w.mixerOut);
      c.to = device(w.to);
      c.mixer = of(w.mixer);
      c.recordInput = of(w.recordInput);
      const bool from = c.from.valid() || c.noteSource.valid() || c.mixerOut.valid();
      const bool to = c.to.valid() || c.mixer.valid() || c.recordInput.valid();
      if (!from) {  // from another track, if it is still there
        c.from = w.from, c.noteSource = w.noteSource, c.mixerOut = w.mixerOut;
        const TrackId source = w.fromNoteSource() ? w.noteSource : w.mixerOut;
        if (w.from.valid() ? findDevice(p_, w.from).device == nullptr : findTrackPtr(p_, source) == nullptr) continue;
      }
      if (!to) {  // into another track
        c.to = w.to, c.mixer = w.mixer, c.recordInput = w.recordInput;
        if (w.toMixer() ? findTrackPtr(p_, w.mixer) == nullptr : findWire(p_, w.id) != nullptr) continue;
        if (w.to.valid() && findDevice(p_, w.to).device == nullptr) continue;
        if (w.toRecordInput()) {  // (it takes one source)
          const Track* t = findTrackPtr(p_, w.recordInput);
          if (t == nullptr || !t->mixer.audioIn.none() || audioInWireOf(p_, t->id) != nullptr) continue;
        }
      }
      c.id = ids_.wire();
      if (to) wires_.emplace(w.id.value, c.id);  // (the lane of its depth is on the copied track)
      batchOf(e_).commands.push_back(AddWire{std::move(c)});
    }
    for (auto& [track, l] : wireLanes_)
      if (const auto it = wires_.find(l->param.owner); it != wires_.end()) add(track, *l, it->second.value, 0);
  }

  void finish() {
    std::vector<Command>& out = batchOf(e_).commands;
    out.insert(out.end(), std::make_move_iterator(after_.begin()), std::make_move_iterator(after_.end()));
  }

private:
  DeviceId device(DeviceId d) const {
    const auto it = devices_.find(d.value);
    return it != devices_.end() ? it->second : DeviceId{};
  }
  LanePtr again(const AutomationLane& l, uint32_t owner, uint32_t target) {
    auto c = std::make_shared<AutomationLane>(*laneAgain(l, ids_, owner));
    c->param.target = target;
    if (made_ != nullptr) made_->lanes.emplace_back(l.id, c->id);
    return c;
  }
  void add(TrackId track, const AutomationLane& l, uint32_t owner, uint32_t target) {
    after_.push_back(AddAutomationLane{track, again(l, owner, target)});
  }
  void lane(const AutomationLane& l, Track& n) {
    const ParamRef& r = l.param;
    if (r.kind == ParamKind::WireAmount) {
      wireLanes_.emplace_back(n.id, std::make_shared<const AutomationLane>(l));
    } else if (r.kind == ParamKind::TrackSend) {
      if (const TrackId to = of(TrackId{r.target}); to.valid()) add(n.id, l, n.id.value, to.value);
      else if (findTrackPtr(p_, TrackId{r.target}) != nullptr) n.lanes.push_back(again(l, n.id.value, r.target));
    } else if (isTrackParam(r.kind)) {
      n.lanes.push_back(again(l, n.id.value, r.target));
    } else if (isDeviceParamKind(r.kind)) {
      if (const DeviceId d = device(DeviceId{r.owner}); d.valid()) n.lanes.push_back(again(l, d.value, r.target));
    }
  }

  const Project& p_;
  IdSource& ids_;
  TrackNames names_;
  Edit& e_;
  TrackCopies* made_;
  std::unordered_map<uint32_t, TrackId> tracks_;
  std::unordered_map<uint32_t, DeviceId> devices_;
  std::unordered_map<uint32_t, WireId> wires_;
  std::vector<std::pair<TrackId, LanePtr>> wireLanes_;
  std::vector<Command> after_;
};

EditResult place(const Project& p, IdSource& ids, const TrackSet& set, std::span<const TrackId> after, std::string label, TrackCopies* made) {
  if (set.empty()) return invalid("no tracks to copy");
  Edit e = makeEdit(std::move(label));
  Copier k(p, ids, e, made);
  for (const TrackPtr& t : set.tracks) k.number(*t);
  TrackId parent;
  uint32_t next[2] = {static_cast<uint32_t>(p.tracks.size()), static_cast<uint32_t>(p.returns.size())};
  for (const TrackId id : after) {  // (in tree order: the last of each list stays)
    const std::optional<TrackPath> at = findTrack(p, id);
    if (at && at->list == TrackList::Main) {
      const Track* g = parentOf(p, *at);
      parent = g != nullptr ? g->id : TrackId{};
      next[0] = at->index[at->depth - 1] + 1;
    } else if (at && at->list == TrackList::Returns) {
      next[1] = at->index[0] + 1;
    }
  }
  for (const TrackPtr& t : set.tracks) {
    const bool ret = t->kind == TrackKind::Return;
    TrackPtr c = k.copy(*t);
    e.tracks.push_back(c->id);
    batchOf(e).commands.push_back(AddTrack{std::move(c), ret ? TrackId{} : parent, next[ret ? 1 : 0]++});
  }
  k.cables(set.wires);
  k.finish();
  return e;
}

template <class Map, class Key>
void copyEntry(Map& m, Key from, Key to) {
  if (const auto it = m.find(from); it != m.end()) {
    auto v = it->second;  // (inserting may move it)
    m[to] = std::move(v);
  }
}

}  // namespace

Result<TrackSet> copyTracks(const Project& p, std::span<const TrackId> tracks) {
  Result<std::vector<TrackId>> top = topmostTracks(p, tracks);
  if (!top) return std::move(top).error();
  TrackSet out;
  std::unordered_map<uint32_t, bool> inside;  // tracks and blocks (one counter gives both their ids)
  const auto walk = [&](const auto& self, const Track& t) -> void {
    inside.emplace(t.id.value, true);
    for (const DevicePtr& d : t.devices) inside.emplace(d->id.value, true);
    for (const TrackPtr& c : t.children) self(self, *c);
  };
  for (const TrackId id : *top) {
    const std::optional<TrackPath> path = findTrack(p, id);
    const Track* parent = parentOf(p, *path);
    const std::vector<TrackPtr>& list = parent != nullptr ? parent->children : path->list == TrackList::Returns ? p.returns : p.tracks;
    out.tracks.push_back(list[path->index[path->depth - 1]]);
    walk(walk, *out.tracks.back());
  }
  for (const Wire& w : wiresOf(p))
    if (inside.count(w.from.value) != 0 || inside.count(w.noteSource.value) != 0 || inside.count(w.mixerOut.value) != 0 ||
        inside.count(w.to.value) != 0 || inside.count(w.mixer.value) != 0 || inside.count(w.recordInput.value) != 0)
      out.wires.push_back(w);
  return out;
}

EditResult pasteTracks(const Project& p, IdSource& ids, const TrackSet& set, std::span<const TrackId> after, TrackCopies* made) {
  std::vector<TrackId> there;
  for (const TrackId id : after)
    if (const Track* t = findTrackPtr(p, id); t != nullptr && t->kind != TrackKind::Master) there.push_back(id);
  Result<std::vector<TrackId>> top = topmostTracks(p, there);
  if (!top) return std::move(top).error();
  return place(p, ids, set, *top, set.tracks.size() == 1 ? "Paste Track" : "Paste Tracks", made);
}

EditResult duplicateTracks(const Project& p, IdSource& ids, std::span<const TrackId> tracks, TrackCopies* made) {
  Result<TrackSet> set = copyTracks(p, tracks);
  if (!set) return std::move(set).error();
  std::vector<TrackId> top;
  for (const TrackPtr& t : set->tracks) top.push_back(t->id);
  return place(p, ids, *set, top, top.size() == 1 ? "Duplicate Track" : "Duplicate Tracks", made);
}

void copyTrackViews(ViewState& view, const Edit& e, const TrackCopies& made) {
  std::unordered_map<uint32_t, uint32_t> device;
  for (const auto& [from, to] : e.copies) device.emplace(from.value, to.value);
  for (const auto& [from, to] : made.lanes) copyEntry(view.lanes, from, to);
  for (const auto& [from, to] : made.tracks) {
    copyEntry(view.tracks, from, to);
    if (const auto it = view.patchNudges.find(from.value); it != view.patchNudges.end()) {
      PatchNudge n = it->second;
      n.dx = n.dy = 0.0f;  // (where its band was moved to: the copy's has a place of its own)
      if (!n.empty()) view.patchNudges[to.value] = n;
    }
  }
  for (const auto& [from, to] : e.copies) {
    if (const auto it = view.patchNudges.find(from.value); it != view.patchNudges.end()) {
      PatchNudge n = it->second;
      if (n.placeIn != 0) {
        const auto g = device.find(n.placeIn);
        n.placeIn = g != device.end() ? g->second : 0;
      }
      view.patchNudges[to.value] = n;
    }
    if (const auto it = view.panelWindows.find(from.value); it != view.panelWindows.end() && !it->second.folds.empty()) {
      PanelWindowView w;
      w.folds = it->second.folds;
      view.panelWindows[to.value] = std::move(w);
    }
  }
}

void forgetTrackViews(ViewState& view, const Edit& e, const TrackCopies& made) {
  for (const auto& [from, to] : made.lanes) view.lanes.erase(to);
  for (const auto& [from, to] : made.tracks) {
    view.tracks.erase(to);
    view.patchNudges.erase(to.value);
  }
  for (const auto& [from, to] : e.copies) {
    view.patchNudges.erase(to.value);
    view.panelWindows.erase(to.value);
  }
}

}  // namespace pq::doc::ops
