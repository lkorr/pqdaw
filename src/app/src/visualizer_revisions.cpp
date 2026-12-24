// VS.1: visualizer_revisions.h describes it.
#include "visualizer_revisions.h"

#include <algorithm>
#include <utility>

#include "pq/document/lower.h"
#include "pq/document/paint_eq.h"
#include "pq/document/paint_mixer.h"

namespace pq::app {

namespace {

// VS.4: a MIDI or audio track's local document without the main links from its own source and blocks into its mixer: they
// are in its freeze document, where the EQs can be taken out of them.
doc::Project withoutOwnLinks(doc::Project q, const doc::Track& t) {
  doc::WireList wires = doc::wiresOf(q).without([&](const doc::Wire& w) {
    if (!w.toMixer() || !w.param.empty()) return false;
    return w.fromNoteSource() ? w.noteSource == t.id && w.port.empty() : std::any_of(t.devices.begin(), t.devices.end(), [&](const doc::DevicePtr& d) { return d->id == w.from; });
  });
  q.wires = wires.empty() ? nullptr : std::make_shared<const doc::WireList>(std::move(wires));
  return q;
}
// A group's or return's local document (localDocument) as if it had no EQ that is exact: without a block it holds less.
doc::Project withoutOwnEqs(const doc::Project& local, doc::TrackId t) {
  doc::Project q = doc::withoutPaintEqs(local, t);
  if (!q.tracks.front()->devices.empty()) return q;
  const doc::Project none;
  q.tunings = none.tunings;
  q.defaultTuning = none.defaultTuning;
  q.grooves = none.grooves;
  q.masterGroove = none.masterGroove;
  q.master = none.master;
  return q;
}

bool sum(const doc::Track& t) noexcept {
  return t.kind == doc::TrackKind::Group || t.kind == doc::TrackKind::Return || t.kind == doc::TrackKind::Master;
}

// A contribution's document with the tracks it is made of side by side instead of in their (empty) groups: grouping,
// ungrouping and moving a track change nothing of what it plays. Not where a sum is in it: there the groups route.
void outOfGroups(doc::Project& q, const FreezeSource& source) {
  if (source.sums) return;
  std::vector<doc::TrackPtr> flat;
  auto walk = [&](auto&& self, const std::vector<doc::TrackPtr>& list, bool active) -> void {
    for (const doc::TrackPtr& t : list) {
      const bool on = active && t->active;
      self(self, t->children, on);
      if (std::none_of(source.kept.begin(), source.kept.end(), [&](const doc::Track* k) { return k->id == t->id; })) continue;
      auto n = std::make_shared<doc::Track>(*t);
      n->children.clear();
      n->active = on;
      flat.push_back(std::move(n));
    }
  };
  walk(walk, q.tracks, true);
  std::sort(flat.begin(), flat.end(), [](const doc::TrackPtr& a, const doc::TrackPtr& b) { return a->id < b->id; });
  q.tracks = std::move(flat);
}

// Track `t` without what its contribution's freeze document already holds and what is not heard at its `out`.
doc::Project localDocument(const doc::Project& p, const doc::Track& t, bool active, const std::vector<const doc::Wire*>& into,
                           const FreezeIndex& ix) {
  const bool whole = sum(t);  // no freeze document: its blocks are compared here
  auto n = std::make_shared<doc::Track>(whole ? t : doc::makeTrack(t.id, t.kind, {}));
  n->name.clear();
  n->colour = {};
  n->active = active;
  n->children.clear();
  n->mixer = t.mixer;
  n->mixer.solo = n->mixer.arm = false;
  n->mixer.monitor = {};
  n->mixer.audioIn = {};
  n->mixer.midiIn = {};
  n->mixer.sends.clear();  // (the return's: Feed)
  n->mixer.output = {};
  n->lanes.clear();
  for (const doc::LanePtr& l : t.lanes) {
    const doc::ParamKind k = l->param.kind;
    if (doc::isDeviceParamKind(k) ? whole : doc::isTrackParam(k) && k != doc::ParamKind::TrackSolo && k != doc::ParamKind::TrackSend)
      n->lanes.push_back(l);
  }
  doc::Project q;
  doc::WireVec wires;
  for (const doc::Wire* w : into) {
    if (!whole && !w->toMixer()) continue;
    wires.push_back(*w);
    wires.back().tap.reset();  // view only
    wires.back().route.clear();
  }
  if (!wires.empty()) q.wires = std::make_shared<const doc::WireList>(std::move(wires));
  if (whole) {
    q.timeline = p.timeline;  // synced blocks
    q.loopOversample = p.loopOversample;
    if (!t.devices.empty()) {  // (they may hear a pitch; which tuning is not looked into)
      q.tunings = p.tunings;
      q.defaultTuning = p.defaultTuning;
      q.grooves = p.grooves;
      q.masterGroove = p.masterGroove;
      auto m = std::make_shared<doc::Track>(doc::makeTrack({}, doc::TrackKind::Master, {}));
      for (const doc::LanePtr* l : ix.slotLanes) m->lanes.push_back(*l);
      q.master = std::move(m);
    }
  }
  q.tracks.push_back(std::move(n));
  return q;
}

}  // namespace

std::vector<uint32_t> RevisionTracker::changed(const doc::Snapshot& s, std::span<const doc::DeviceId> plugins) {
  if (s == nullptr || (s == last_ && plugins.empty())) return {};
  const doc::Project& p = *s;
  const FreezeIndex ix(p);
  // What `local` was made from besides the track: while all of it is the same object, so is `local`.
  const bool around = last_ != nullptr && p.wires == last_->wires && p.timeline == last_->timeline && p.tunings == last_->tunings &&
                      p.defaultTuning == last_->defaultTuning && p.grooves == last_->grooves && p.masterGroove == last_->masterGroove &&
                      p.loopOversample == last_->loopOversample;
  // The cables by the track they end on, and who hears whom.
  enum class By : uint8_t { Own, Out, Mixer };  // the source's own signal → the target's; its `out` → …; own → the target's mixer
  struct Edge {
    uint32_t from, to;
    By by;
  };
  std::vector<Edge> edges;
  std::unordered_map<uint32_t, std::vector<const doc::Wire*>> into;
  std::unordered_map<uint32_t, doc::WireVec> heard;  // Node::heard
  auto deviceTrack = [&](doc::DeviceId d) {
    const auto& m = ix.owner();
    const auto it = m.find(d.value);
    return it != m.end() ? it->second->id.value : 0u;
  };
  auto link = [&](const doc::Wire& w, bool told) {
    const uint32_t from = w.fromNoteSource() ? w.noteSource.value : w.fromMixerOut() ? w.mixerOut.value : deviceTrack(w.from);
    const uint32_t to = w.toMixer() ? w.mixer.value : w.toRecordInput() ? w.recordInput.value : deviceTrack(w.to);
    if (to == 0) return;
    if (told) {
      into[to].push_back(&w);
    } else {
      heard[to].push_back(w);
      heard[to].back().route.clear(), heard[to].back().tap.reset();  // view only
    }
    // (a Send X adds to what the return hears, not to what its mixer does)
    if (from != 0 && from != to) edges.push_back({from, to, w.toMixer() && !w.bus ? By::Mixer : w.fromMixerOut() ? By::Out : By::Own});
  };
  for (const doc::Wire& w : doc::wiresOf(p)) {
    if (w.toRecordInput())  // (heard while it is monitored, else only recorded)
      if (const auto t = ix.track.find(w.recordInput.value); t == ix.track.end() || !(doc::monitorGate(t->second->mixer, true) > 0.0f)) continue;
    link(w, !w.toRecordInput());
  }
  for (const doc::Wire& w : doc::busCables(p)) link(w, false);
  static const std::vector<const doc::Wire*> none;  // lint-static-ok: immutable empty list, never on the audio thread
  auto wiresInto = [&](uint32_t id) -> const std::vector<const doc::Wire*>& {
    const auto it = into.find(id);
    return it != into.end() ? it->second : none;
  };

  std::unordered_map<uint32_t, Node> next;
  next.reserve(ix.all.size());
  std::unordered_map<uint32_t, std::vector<Feed>> feeds;
  for (const doc::Track* t : ix.all) {
    Node n;
    n.track = t;
    const doc::Track* up = ix.parent.at(t->id.value);
    n.active = t->active && (up == nullptr || next.at(up->id.value).active);  // (tree order: the group came first)
    if (n.active && t->kind != doc::TrackKind::Master) {
      const doc::Output& o = t->mixer.output;
      const doc::Track* to = o.kind == doc::OutputKind::Default ? (up != nullptr ? up : p.master.get())
                             : o.kind == doc::OutputKind::Master ? p.master.get()
                             : o.kind == doc::OutputKind::Track  ? doc::findTrackPtr(p, o.track) : nullptr;
      if (to != nullptr) {
        feeds[to->id.value].push_back({t->id.value, 0.0f, false, nullptr});
        edges.push_back({t->id.value, to->id.value, By::Out});
      }
      const bool driven = std::any_of(edges.begin(), edges.end(), [&](const Edge& e) { return e.by == By::Mixer && e.to == t->id.value; }) ||
                          std::any_of(wiresInto(t->id.value).begin(), wiresInto(t->id.value).end(), [](const doc::Wire* w) { return w->toMixer(); });
      for (const doc::Send& x : t->mixer.sends) {
        const doc::AutomationLane* lane = nullptr;
        for (const doc::LanePtr& l : t->lanes)
          if (l->param == doc::ParamRef::track(doc::ParamKind::TrackSend, t->id, x.target)) lane = l.get();
        feeds[x.target.value].push_back({t->id.value, x.levelDb, x.preFader, lane});
        if (x.levelDb > doc::kMinVolumeDb || lane != nullptr || driven) edges.push_back({t->id.value, x.target.value, By::Out});
      }
      for (const doc::LanePtr& l : t->lanes)  // (a send at its default level is not stored; its lane plays)
        if (l->param.kind == doc::ParamKind::TrackSend &&
            std::none_of(t->mixer.sends.begin(), t->mixer.sends.end(), [&](const doc::Send& x) { return x.target.value == l->param.target; })) {
          feeds[l->param.target].push_back({t->id.value, doc::kMinVolumeDb, false, l.get()});
          edges.push_back({t->id.value, l->param.target, By::Out});
        }
    }
    next.emplace(t->id.value, std::move(n));
  }

  std::unordered_map<uint32_t, uint8_t> own, out;  // changed: what reaches the mixer; what leaves it
  std::unordered_map<uint32_t, uint8_t> body;      // of those: by something else than its exact EQs
  for (const doc::Track* t : ix.all) {
    const uint32_t id = t->id.value;
    Node& n = next.at(id);
    const auto was = nodes_.find(id);
    Node* old = was != nodes_.end() && was->second.track != nullptr && was->second.track->kind == t->kind ? &was->second : nullptr;
    if (const auto f = feeds.find(id); f != feeds.end()) {
      n.feeds = std::move(f->second);
      std::sort(n.feeds.begin(), n.feeds.end());
    }
    if (const auto h = heard.find(id); h != heard.end()) n.heard = std::move(h->second);
    if (old == nullptr || n.feeds != old->feeds || n.heard != old->heard) own[id] = body[id] = 1;
    if (!sum(*t)) {
      if (old != nullptr && old->own && old->source.unchangedIn(s, ix)) {
        n.source = std::move(old->source);
        n.own = std::move(old->own);
      } else {
        n.own = freezeDocument(p, t->id, ix, &n.source);
        n.source.from = s;
        if (n.own) outOfGroups(*n.own, n.source);
        if (old == nullptr || n.own.has_value() != old->own.has_value() || (n.own && !sameRenderDocument(*old->own, *n.own))) {
          own[id] = 1;
          if (old == nullptr || !n.own || !old->own ||
              !sameRenderDocument(doc::withoutPaintEqs(*old->own, t->id), doc::withoutPaintEqs(*n.own, t->id)))
            body[id] = 1;
        }
      }
    }
    if (old != nullptr && around && old->track == t && old->active == n.active && (!sum(*t) || t->devices.empty() || ix.slotLanes.empty())) {
      n.local = std::move(old->local);
    } else {
      n.local = localDocument(p, *t, n.active, wiresInto(id), ix);
      if (old == nullptr || !sameRenderDocument(old->local, n.local)) {
        (sum(*t) ? own : out)[id] = 1;
        if (old == nullptr ||
            !(sum(*t) ? sameRenderDocument(doc::withoutPaintMixer(withoutOwnEqs(old->local, t->id), t->id), doc::withoutPaintMixer(withoutOwnEqs(n.local, t->id), t->id))
                      : n.own && sameRenderDocument(doc::withoutPaintMixer(withoutOwnLinks(old->local, *old->track), t->id), doc::withoutPaintMixer(withoutOwnLinks(n.local, *t), t->id))))
          body[id] = 1;
      }
    }
  }
  for (const doc::DeviceId d : plugins)
    if (const uint32_t t = deviceTrack(d); t != 0) own[t] = 1;
  for (bool moved = true; moved;) {
    moved = false;
    auto mark = [&](std::unordered_map<uint32_t, uint8_t>& m, uint32_t id) {
      if (m.emplace(id, uint8_t{1}).second) moved = true;
    };
    for (const auto& [id, n] : next)
      if (own.count(id) != 0) mark(out, id);
    for (const Edge& e : edges) {
      if (next.count(e.to) == 0 || (e.by == By::Out ? out : own).count(e.from) == 0) continue;
      mark(e.by == By::Mixer ? out : own, e.to);
    }
  }
  std::vector<uint32_t> result;
  if (last_ != nullptr)
    for (const auto& [id, n] : next)
      if (out.count(id) != 0 && nodes_.count(id) != 0 && n.track->kind != doc::TrackKind::Master) result.push_back(id);
  std::sort(result.begin(), result.end());
  paintOnly_.clear(), fed_.clear(), edges_.clear();
  for (const Edge& e : edges) edges_.push_back({e.from, e.to});
  const uint32_t master = last_ != nullptr && p.master != nullptr && out.count(p.master->id.value) != 0 && nodes_.count(p.master->id.value) != 0 ? p.master->id.value : 0u;
  master_ = master != 0 ? Master::Changed : Master::Same;
  if (!result.empty() || master != 0) {
    for (const doc::DeviceId d : plugins)
      if (const auto t = ix.owner().find(d.value); t != ix.owner().end()) body[t->second->id.value] = 1;
    // By more than exact EQs, its own or those of what it hears.
    std::unordered_map<uint32_t, uint8_t> deep = body;
    for (bool moved = true; moved;) {
      moved = false;
      for (const Edge& e : edges)
        if ((e.by == By::Out ? out : own).count(e.from) != 0 && deep.count(e.from) != 0 && deep.emplace(e.to, uint8_t{1}).second) moved = true;
    }
    for (const auto& e : edges)
      if ((e.by == By::Out ? out : own).count(e.from) != 0) body[e.to] = 1;
    for (const uint32_t id : result)
      if (body.count(id) == 0) paintOnly_.push_back(id);
      else if (deep.count(id) == 0) fed_.push_back(id);
    if (master != 0) master_ = body.count(master) == 0 ? Master::PaintOnly : deep.count(master) == 0 ? Master::Fed : Master::Changed;
  }
  nodes_ = std::move(next);
  last_ = s;
  return result;
}

}  // namespace pq::app
