// Copies of whole tracks (BR25.B; edit_track_copy.h).

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

#include "edit_common.h"
#include "edit_paths.h"
#include "pq/document/audio_in.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_track_copy.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/instrument_groups.h"
#include "pq/document/main_path.h"
#include "pq/document/note_devices.h"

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
    if (t.kind == TrackKind::Midi) notesOut_.emplace(t.id.value, std::string());
    if (t.mixer.monitor == MonitorMode::In) monitored_.insert(t.id.value);
    for (const DevicePtr& d : t.devices)
      if (isNoteDevice(*d)) notesOut_.emplace(d->id.value, mainPortsOf(*d, nullptr).out);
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

  void cables(const TrackSet& set) {
    for (const Wire& w : set.wires) {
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
      c.id = ids_.wire();
      if (!to) {  // into another track
        c.to = w.to, c.mixer = w.mixer, c.recordInput = w.recordInput;
        if (!into(w, c.id, set)) continue;
      }
      wires_.emplace(w.id.value, c.id);
      if (p_.master && w.mixerOut == p_.master->id && monitored_.count(w.recordInput.value) != 0) resampling_.push_back(batchOf(e_).commands.size());
      batchOf(e_).commands.push_back(AddWire{std::move(c)});
    }
    for (auto& [track, l] : wireLanes_)  // (of a cable into a copied track: its lane is there)
      if (const auto it = wires_.find(l->param.owner); it != wires_.end()) add(track, *l, it->second.value, 0);
  }

  // IS.7: what was moved in them in the circuit.
  void places(const TrackSet& set) {
    if (set.places.empty()) return;
    std::unordered_map<uint32_t, uint32_t> ids;  // (tracks and blocks: one counter gives both their ids)
    for (const auto& [from, to] : tracks_) ids.emplace(from, to.value);
    for (const auto& [from, to] : devices_) ids.emplace(from, to.value);
    for (size_t l = 0; l < kCircuitLayouts; ++l) {
      SetCircuitPlaces c;
      c.layout = static_cast<CircuitLayout>(l);
      for (const CircuitPlace& p : copiedPlaces(set.places.layouts[l].places, ids)) c.places.push_back({p.key, SetCircuitPlaces::At{p.x, p.y, p.band}});
      if (!c.places.empty()) after_.push_back(std::move(c));
    }
  }

  // What a cut took from the other tracks: theirs again, onto the track that is back.
  void others(const TrackSet& set) {
    const auto back = [&](TrackId t) {
      const auto there = [&](TrackId x) { return findTrackPtr(p_, x) != nullptr; };
      const bool here = there(t) || std::any_of(set.pasted.begin(), set.pasted.end(), [&](const auto& x) { return x.first == t && there(x.second); });
      return here ? TrackId{} : of(t);
    };
    for (const auto& [track, s] : set.sends)
      if (const TrackId to = back(s.target); to.valid() && findTrackPtr(p_, track) != nullptr) {
        after_.push_back(SetSendLevel{track, to, s.levelDb});
        if (s.preFader) after_.push_back(SetSendPreFader{track, to, true});
      }
    for (const auto& [track, l] : set.lanes)
      if (l->param.kind == ParamKind::TrackSend && findTrackPtr(p_, track) != nullptr)
        if (const TrackId to = back(TrackId{l->param.target}); to.valid()) add(track, *l, track.value, to.value);
    for (const auto& [track, group] : set.outputs)  // (unless it was given another one since)
      if (const Track* t = findTrackPtr(p_, track); t != nullptr && t->mixer.output.kind == OutputKind::Default)
        if (const TrackId to = back(group); to.valid()) after_.push_back(SetTrackOutput{track, Output{OutputKind::Track, to}});
    if (!p_.mtsEspSource.valid() && back(set.mtsEsp).valid()) after_.push_back(SetMtsEspSource{of(set.mtsEsp)});
    if (std::all_of(set.tracks.begin(), set.tracks.end(), [&](const TrackPtr& t) { return back(t->id).valid(); }))  // the first paste after a cut
      for (const ControlMapping& was : set.mappings) {
        ControlMapping m = was;
        ParamRef& r = m.target;
        const auto now = [&](uint32_t t) { return of(TrackId{t}).valid() ? of(TrackId{t}).value : findTrackPtr(p_, TrackId{t}) != nullptr ? t : 0; };
        if (r.kind == ParamKind::WireAmount) {
          const auto it = wires_.find(r.owner);
          r.owner = it != wires_.end() ? it->second.value : 0;
        } else if (isTrackParam(r.kind)) {
          r.owner = now(r.owner);
          if (r.kind == ParamKind::TrackSend && (r.target = now(r.target)) == 0) continue;
        } else {
          r.owner = device(DeviceId{r.owner}).value;
        }
        if (r.owner != 0) after_.push_back(SetControlMapping{std::move(m)});
      }
    if (std::none_of(set.tracks.begin(), set.tracks.end(), [&](const TrackPtr& t) { return t->kind == TrackKind::Return && back(t->id).valid(); })) return;
    forEachTrack(p_, [&](const Track& t, const Track*) {  // the Send and Return blocks that name it by its old id
      for (const DevicePtr& d : t.devices) {
        const TrackId to = isBusDevice(*d) ? back(busOf(*d)) : TrackId{};
        if (!to.valid()) continue;
        if (t.frozen) leaveOut("the Send or Return block on " + t.name + " (it is frozen)");
        else after_.push_back(SetDeviceSetting{d->id, std::string(kBusSetting), static_cast<double>(to.value)});
      }
    });
  }

  void finish() {
    std::vector<Command>& out = batchOf(e_).commands;
    out.insert(out.end(), std::make_move_iterator(after_.begin()), std::make_move_iterator(after_.end()));
    // Two tracks that monitor the master and are heard in it are refused (audio_in.h "Loops"): then the copy's Audio In is
    // left empty. Only a copy that monitors Resampling asks. Refused with those cables and taken without them, they are the
    // reason (not told by the message: of several steps it is the first one's, "Frozen" for a cable into a frozen copy); then
    // each goes back in that the document takes, so no more copies than must lose their source. Refused without them as
    // well: nothing is left out, the dispatch tells why.
    if (resampling_.empty() || resamplingLoop(p_)) return;
    const auto taken = [&](const std::vector<Command>& steps) { return static_cast<bool>(Steps(p_).addAll(steps)); };
    if (taken(out)) return;
    const auto without = [&](const std::vector<size_t>& gone) {
      std::vector<Command> steps;
      steps.reserve(out.size());
      for (size_t i = 0; i < out.size(); ++i)
        if (std::find(gone.begin(), gone.end(), i) == gone.end()) steps.push_back(out[i]);
      return steps;
    };
    std::vector<size_t> gone = resampling_;
    std::vector<Command> best = without(gone);
    if (!taken(best)) return;
    for (size_t k = 0; resampling_.size() > 1 && k < resampling_.size(); ++k) {
      std::vector<size_t> fewer = gone;
      std::erase(fewer, resampling_[k]);
      if (std::vector<Command> steps = without(fewer); taken(steps)) best = std::move(steps), gone = std::move(fewer);
    }
    out = std::move(best);
    for (size_t k = 0; k < gone.size(); ++k) leaveOut("Resampling (another track monitors it)");
  }

private:
  DeviceId device(DeviceId d) const {
    const auto it = devices_.find(d.value);
    return it != devices_.end() ? it->second : DeviceId{};
  }
  void leaveOut(std::string what) {
    if (made_ != nullptr) made_->leftOut.push_back(std::move(what));
  }

  // The copy (`id`) of cable `w` goes into another track: whether that takes it. The automation of its depth is there too.
  bool into(const Wire& w, WireId id, const TrackSet& set) {
    if (w.toMixer()) return findTrackPtr(p_, w.mixer) != nullptr;
    if (w.toRecordInput()) {
      const Track* t = findTrackPtr(p_, w.recordInput);
      if (t == nullptr) return false;
      if (t->mixer.audioIn.none() && audioInWireOf(p_, t->id) == nullptr) return true;
      leaveOut("the cable onto " + t->name + "'s Audio In (it takes one source)");
      return false;
    }
    const DeviceLoc at = findDevice(p_, w.to);
    if (at.device == nullptr) return false;
    if (carriesNotes(w) && playsOthers(w, *at.device)) {
      leaveOut("the notes into " + at.track->name + " (it plays one track's notes)");
      return false;
    }
    const auto l = std::find_if(set.lanes.begin(), set.lanes.end(),
                                [&](const auto& x) { return x.second->param.kind == ParamKind::WireAmount && x.second->param.owner == w.id.value; });
    if (l == set.lanes.end()) return true;
    if (at.track->frozen) {  // (a frozen track takes a cable, but no automation of its own blocks)
      leaveOut("the cable into " + at.track->name + " (it is frozen)");
      return false;
    }
    add(at.track->id, *l->second, id.value, 0);
    return true;
  }
  // Whether cable `w` out of a copied track carries whole notes: a MIDI track's own, or a note device's.
  bool carriesNotes(const Wire& w) const {
    const auto it = notesOut_.find(w.fromNoteSource() ? w.noteSource.value : w.from.value);
    return it != notesOut_.end() && (w.port.empty() || w.port == it->second);
  }
  // Whether another track's notes, or for a note device any, already play the block `d` the notes cable `w` goes into: one
  // more would do nothing (instrument_groups.h: one source; note_devices.h: the oldest cable).
  bool playsOthers(const Wire& w, const Device& d) {
    if (isNoteDevice(d)) {
      const std::string in = mainPortsOf(d, nullptr).in;
      const auto feeds = [&](const Wire& x) { return x.to == w.to && (x.param.empty() || x.param == in); };
      const WireList& ws = wiresOf(p_);
      return feeds(w) && std::any_of(ws.begin(), ws.end(), feeds);
    }
    if (!voices_) voices_ = voiceContexts(p_);
    const VoiceContext* c = voices_->of(w.to);
    return c != nullptr && c->source != c->home->id;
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
    } else if (paramTargetExists(p_, r)) {  // a tuning's or a groove's: once per song, so only if it went with a cut track
      bool there = false;
      forEachTrack(p_, [&](const Track& t, const Track*) {
        there = there || std::any_of(t.lanes.begin(), t.lanes.end(), [&](const LanePtr& x) { return x->param == r; });
      });
      if (!there) n.lanes.push_back(again(l, r.owner, r.target));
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
  std::unordered_map<uint32_t, std::string> notesOut_;  // what gives notes among the copied: a MIDI track (""), a note device (its output)
  std::unordered_set<uint32_t> monitored_;              // the copied tracks with Monitor In
  std::optional<VoiceContexts> voices_;                 // the document's, once a notes cable asks
  std::vector<size_t> resampling_;                      // commands: the cable from the master onto the Audio In of a copy that monitors it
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
  k.cables(set);
  k.others(set);
  k.places(set);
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
  const auto ours = [&](const ParamRef& r) {
    return r.kind == ParamKind::WireAmount ? std::any_of(out.wires.begin(), out.wires.end(), [&](const Wire& w) { return w.id.value == r.owner; })
                                           : r.kind == ParamKind::TrackSend && inside.count(r.target) != 0;
  };
  forEachTrack(p, [&](const Track& t, const Track*) {
    if (inside.count(t.id.value) != 0) return;
    for (const LanePtr& l : t.lanes)
      if (ours(l->param)) out.lanes.emplace_back(t.id, l);
    for (const Send& s : t.mixer.sends)
      if (inside.count(s.target.value) != 0) out.sends.emplace_back(t.id, s);
    if (const Output& o = t.mixer.output; o.kind == OutputKind::Track && inside.count(o.track.value) != 0) out.outputs.emplace_back(t.id, o.track);
  });
  for (const ControlMapping& m : controlMappingsOf(p))
    if (ours(m.target) || inside.count(m.target.owner) != 0) out.mappings.push_back(m);  // (one counter gives all these ids)
  if (inside.count(p.mtsEspSource.value) != 0) out.mtsEsp = p.mtsEspSource;
  if (p.circuitPlaces)
    for (size_t l = 0; l < kCircuitLayouts; ++l)
      for (const CircuitPlace& at : p.circuitPlaces->layouts[l].places)
        if (inside.count(at.key.id) != 0) out.places.layouts[l].places.push_back(at);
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
        n.byHand = n.byHand && n.placeIn != 0;
      }
      view.patchNudges[to.value] = n;
    }
    if (const auto it = view.panelWindows.find(from.value); it != view.panelWindows.end() && !it->second.folds.empty()) {
      PanelWindowView w;
      w.folds = it->second.folds;
      view.panelWindows[to.value] = std::move(w);
    }
  }
  if (view.circuitHomes) {  // IS.7: what is in a copied group stands as in its original
    for (const auto& [from, to] : made.tracks) device.emplace(from.value, to.value);
    CircuitPlaces homes = *view.circuitHomes;
    for (LayoutPlaces& l : homes.layouts)
      for (const CircuitPlace& h : copiedPlaces(l.places, device)) l.put(h);
    view.circuitHomes = std::make_shared<const CircuitPlaces>(std::move(homes));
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
  if (view.circuitHomes) {
    std::unordered_set<uint32_t> copies;
    for (const auto& [from, to] : made.tracks) copies.insert(to.value);
    for (const auto& [from, to] : e.copies) copies.insert(to.value);
    CircuitPlaces homes = *view.circuitHomes;
    for (LayoutPlaces& l : homes.layouts) std::erase_if(l.places, [&](const CircuitPlace& h) { return copies.count(h.key.id) != 0; });
    view.circuitHomes = std::make_shared<const CircuitPlaces>(std::move(homes));
  }
}

}  // namespace pq::doc::ops
