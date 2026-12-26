// IS.7a: drags in a layout that has the places itself (Islands: ProjectPatch::nudged off). What is dragged goes somewhere: into the
// signal path (series_drop.cpp, as in Classic), onto another track's island, into an opened group's, out of its group; with
// Ctrl a copy of it does; tracks, by an island's name or the track's node, into a group, out of one, to another place in the
// order. The island that takes it is lit (ground_islands.cpp). IS.7b: on its own ground it stays where it is let go
// (island_places.cpp), the lines around it with it.
// The edits are Classic's (doc::ops). Nothing here runs by itself: a step of a drag looks at the islands once and tries an edit only
// for a place not tried before; what was let go takes some 0.3 s to its place, as a lifted picture over a scene laid out once.
#include <algorithm>
#include <cmath>
#include <optional>
#include <string>

#include "internal.h"
#include "ground.h"
#include "island_parts.h"
#include "saved_places.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/instrument_groups.h"
#include "pq/views/project_patch/project_patch_view.h"

namespace pq::views::project_patch {

namespace {

constexpr float kLetGoOmega = 24.0f;  // as fast as blocks part (ProjectPatchView::stepPush)

graph::Point2 middleOf(const Node& n) noexcept { return {n.x + 0.5f * n.w, n.y + 0.5f * n.h}; }
// The node of `d` itself (not the closed group it is in), or kNone.
uint32_t ownNode(const ProjectPatch& pp, doc::DeviceId d) noexcept {
  const uint32_t n = d.valid() ? pp.nodeOf(d) : kNone;
  return n < pp.nodes.size() && pp.nodes[n].device == d && !pp.nodes[n].folded ? n : kNone;
}
bool named(const doc::ops::SeriesPlace& at) noexcept { return at.block.valid() || at.wire.valid() || at.mixer.valid(); }
// The document after `e`, or null.
doc::Snapshot tried(const doc::Snapshot& p, const doc::ops::EditResult& e) {
  if (!e) return nullptr;
  if (e->empty()) return p;
  doc::ChangeSet cs;
  Result<doc::Snapshot> r = doc::apply(p, e->command, cs);
  return r ? *r : nullptr;
}

}  // namespace

// ---- what can be dragged ----------------------------------------------------------------------------------------------

// IS.5: a track's node, its Σ and what is docked there stand where the layout has them (ProjectPatch::nudged off).
bool ProjectCanvas::fixedNode(uint32_t node) const noexcept {
  const ProjectPatch& pp = view_.patch();
  return !pp.nudged && node < pp.nodes.size() && pp.nodes[node].capsule == kNone;
}
bool ProjectCanvas::dragsNode(uint32_t node) const noexcept {
  return !fixedNode(node) || view_.patch().nodes[node].kind == NodeKind::Device || view_.patch().nodes[node].kind == NodeKind::Mixer;
}
bool ProjectCanvas::dragsBand(uint32_t band) const noexcept {
  const ProjectPatch& pp = view_.patch();
  return pp.nudged || (band < pp.bands.size() && pp.bands[band].kind != doc::TrackKind::Master);
}
bool ProjectCanvas::heldPress(Drag d) const noexcept {
  if (d != Drag::Nudge && d != Drag::MaybeMoveDevice && d != Drag::MaybeMoveAlone && d != Drag::MaybeMoveMixer) return false;
  return dragNode_ == kNone ? !liftRow_ && !dragsBand(dragBand_) : !dragsNode(dragNode_);
}
bool ProjectCanvas::dragsRow(uint32_t band) const noexcept {  // IS.16
  const ProjectPatch& pp = view_.patch();
  if (pp.nudged || !view_.wholeSong() || band >= pp.bands.size()) return false;
  const Band& b = pp.bands[band];
  return (b.kind == doc::TrackKind::Master || b.kind == doc::TrackKind::Group) && b.source != kNone;
}
uint32_t ProjectCanvas::rowBy(uint32_t node) const noexcept {
  const ProjectPatch& pp = view_.patch();
  if (node >= pp.nodes.size() || pp.nodes[node].capsule != kNone) return kNone;
  const NodeKind k = pp.nodes[node].kind;
  return (k == NodeKind::Sum || k == NodeKind::Mixer || k == NodeKind::Output) && dragsRow(pp.nodes[node].band) ? pp.nodes[node].band : kNone;
}

void ProjectCanvas::holdRow(uint32_t band, std::optional<ui::Mods> mods) {
  holdBand(band, ui::mod::kNone);
  headerMods_ = mods;
  liftRow_ = true;
}

bool ProjectCanvas::onOwnGround(uint32_t band, ui::Vec2 pos) const {
  if (!rect().contains(pos) || view_.panelWindowAt(pos) != nullptr) return false;
  const uint32_t at = bandAt(pos);  // (none: off all islands: they stretch out to it)
  return at == kNone || at == band || view_.within(band, at);
}

const Island& ProjectCanvas::islandNow(uint32_t region) const { return ground_->islandNow(region); }

void ProjectCanvas::pickDragTracks() {
  const ProjectPatchView& v = view_;
  const ProjectPatch& pp = v.patch();
  dragTracks_.clear();
  if (dragBand_ >= pp.bands.size()) return;
  std::vector<uint32_t> with{dragBand_};
  const auto send = [&](uint32_t b) { return pp.bands[b].kind == doc::TrackKind::Return; };
  if (v.trackPicked(pp.bands[dragBand_].track))
    for (const doc::TrackId t : v.selectedTracks())
      if (const uint32_t b = pp.bandOf(t); b < pp.bands.size() && b != dragBand_ && dragsBand(b) && send(b) == send(dragBand_)) with.push_back(b);
  std::sort(with.begin(), with.end());  // (in their order)
  for (const uint32_t b : with) {
    if (std::any_of(with.begin(), with.end(), [&](uint32_t o) { return v.within(b, o); })) continue;  // (it goes with that)
    dragTracks_.push_back(pp.bands[b].track);
    if (v.within(dragBand_, b)) dragBand_ = b;
  }
}

// An edit in the middle of a drag (an undo by key, Delete, another view's) may take others of what is held away, or put one of them
// into another; the pressed one is there (else the drag has ended: afterRebuild).
void ProjectCanvas::pruneDrag() {
  const ProjectPatch& pp = view_.patch();
  const auto in = [&](doc::DeviceId d, doc::DeviceId group) {
    uint32_t n = pp.nodeOf(d);
    for (uint32_t guard = 0; n < pp.nodes.size() && guard < 32; ++guard) {
      n = pp.nodes[n].capsule;
      if (n < pp.nodes.size() && pp.nodes[n].device == group) return true;
    }
    return false;
  };
  const std::vector<doc::DeviceId> devices = dragDevices_;
  const doc::DeviceId held = dragNode_ < pp.nodes.size() ? pp.nodes[dragNode_].device : doc::DeviceId{};
  std::erase_if(dragDevices_, [&](doc::DeviceId d) {
    return d != held && (pp.nodeOf(d) == kNone || in(held, d) || std::any_of(devices.begin(), devices.end(), [&](doc::DeviceId o) { return o != d && in(d, o); }));
  });
  const std::vector<doc::TrackId> tracks = dragTracks_;
  std::erase_if(dragTracks_, [&](doc::TrackId t) {
    const uint32_t b = pp.bandOf(t);
    if (b == dragBand_ && b != kNone) return false;
    return b == kNone || (dragBand_ != kNone && view_.within(dragBand_, b)) || std::any_of(tracks.begin(), tracks.end(), [&](doc::TrackId o) {
             const uint32_t outer = pp.bandOf(o);
             return outer != kNone && view_.within(b, outer);
           });
  });
}

// ---- where a release goes ---------------------------------------------------------------------------------------------

void ProjectCanvas::updateIslandDrop(ui::Vec2 pos) {
  const ProjectPatchView& v = view_;
  const ProjectPatch& pp = v.patch();
  const doc::Snapshot& p = v.context().doc();
  IslandDrop to;
  if (drag_ == Drag::MoveDevice && p && dragNode_ < pp.nodes.size() && !dragDevices_.empty() && rect().contains(pos) && v.panelWindowAt(pos) == nullptr) {
    const auto regionOf = [&](doc::TrackId track, doc::DeviceId group) {
      for (; group.valid(); group = v.context().findDevice(group).device != nullptr ? v.context().findDevice(group).device->group : doc::DeviceId{})
        for (uint32_t r = static_cast<uint32_t>(pp.bands.size()); r < pp.regions.size(); ++r)
          if (pp.nodes[pp.regions[r].node].device == group) return r;
      return pp.bandOf(track);
    };
    if (drop_.valid()) {
      if (drop_.at.mixer.valid()) {
        to.track = drop_.at.mixer;
      } else if (drop_.at.block.valid()) {
        const doc::DeviceLoc l = v.context().findDevice(drop_.at.block);
        if (l.device != nullptr) to.track = l.track->id, to.group = l.device->group;
      } else if (const doc::Wire* w = doc::findWire(*p, drop_.at.wire)) {
        const doc::WireContainer c = doc::wireContainer(*p, *w);
        to.track = c.track, to.group = c.group;
      }
      to.region = regionOf(to.track, to.group);
    } else if (const uint32_t at = bandAt(pos), b = at != kNone ? v.keeperOf(at, pp.nodes[dragNode_].device) : pp.nodes[dragNode_].band; b < pp.bands.size()) {
      std::vector<uint32_t> ours;
      for (const doc::DeviceId d : dragDevices_) ours.push_back(pp.nodeOf(d));
      const uint32_t into = holderAt(toWorld(pos), b, ours);
      to.track = pp.bands[b].track;
      if (into != kNone) to.group = pp.nodes[into].device;
      bool elsewhere = copying_;
      for (const doc::DeviceId d : dragDevices_) {
        const doc::DeviceLoc l = v.context().findDevice(d);
        elsewhere = elsewhere || (l.device != nullptr && (l.track->id != to.track || l.device->group != to.group));
      }
      if (elsewhere) {
        to.refused = !v.fitsOnIsland(dragDevices_, to.track, to.group, copying_);
        if (!to.refused) to.region = regionOf(to.track, to.group);
      }
      to.spot = !to.refused;
    }
  }
  if (to == target_) return;
  target_ = to;
  markDirty();
}

void ProjectCanvas::updateTrackDrop(ui::Vec2 pos) {
  const ProjectPatchView& v = view_;
  const ProjectPatch& pp = v.patch();
  IslandDrop to;
  if (dragBand_ < pp.bands.size() && rect().contains(pos)) {
    const bool send = pp.bands[dragBand_].kind == doc::TrackKind::Return;  // (they have an order of their own)
    const graph::Point2 w = toWorld(pos);
    uint32_t on = kNone;  // the innermost island there that is not theirs
    for (uint32_t b = 0; b < pp.bands.size() && b < pp.islands.size(); ++b)
      if (!bandCarried(b) && pp.islands[b].outline.contains(w) &&
          (on == kNone || on == pp.master || (b != pp.master && pp.bands[b].depth >= pp.bands[on].depth)))
        on = b;
    const bool water = on == kNone || on == pp.master;
    const bool group = !water && pp.bands[on].kind == doc::TrackKind::Group;
    const bool track = !water && !group && (pp.bands[on].kind == doc::TrackKind::Return) == send;
    const uint32_t parent = group ? on : track ? pp.regions[on].parent : kNone;  // (kNone: the song)
    if (water || track || (group && !send)) {
      // Over a track: beside it. Else where it is let go: in the group it is in, or in another one, in the order as it stands nearest.
      const bool here = !track && std::all_of(dragTracks_.begin(), dragTracks_.end(), [&](doc::TrackId t) { return pp.regions[pp.bandOf(t)].parent == parent; });
      std::vector<uint32_t> there, now;  // those it would stand among, in their order (the bands'); as it is, with them
      for (uint32_t b = 0; b < pp.bands.size() && b < pp.islands.size(); ++b)
        if (b != pp.master && (pp.bands[b].kind == doc::TrackKind::Return) == send && pp.regions[b].parent == parent) {
          now.push_back(b);
          if (!bandCarried(b)) there.push_back(b);
        }
      // Beside the one it is over, else the nearest: before it over its upper half, after it under that.
      size_t at = there.size();
      double best = 1e300;
      for (size_t i = 0; i < there.size(); ++i) {
        const IslandRect& r = pp.islands[there[i]].outline.outerBounds;
        const double d = there[i] == on ? -1.0 : std::hypot(std::max({r.x0 - w.x, 0.0f, w.x - r.x1}), std::max({r.y0 - w.y, 0.0f, w.y - r.y1}));
        if (d < best) best = d, at = i;
      }
      size_t before = there.size();
      if (at < there.size()) {
        const IslandRect& r = pp.islands[there[at]].outline.outerBounds;
        to.under = w.y > 0.5f * (r.y0 + r.y1);
        if (track) to.beside = there[at];
        before = to.under ? at + 1 : at;
      }
      std::vector<uint32_t> then = there;
      for (size_t i = 0; i < dragTracks_.size(); ++i) then.insert(then.begin() + static_cast<std::ptrdiff_t>(before + i), pp.bandOf(dragTracks_[i]));
      const bool placed = std::any_of(dragTracks_.begin(), dragTracks_.end(), [&](doc::TrackId t) { return v.placedByHand({t.value, doc::PlacePart::Island}); });
      if (here) {
        to = {};
        to.spot = true;
      } else if (!track || then != now || placed) {
        to.spot = !track;
        to.region = parent != kNone ? parent : pp.master;
        if (parent != kNone) to.track = pp.bands[parent].track;
        if (before < there.size()) to.before = pp.bands[there[before]].track;
      } else {
        to = {};  // (it stands there)
      }
    }
  }
  if (to == target_) return;
  target_ = to;
  const std::string into = to.track.valid() ? " into " + pp.bands[pp.bandOf(to.track)].name : std::string();
  view_.context().setStatus(to.region == kNone ? std::string() : (dragTracks_.size() > 1 ? "Move Tracks" : "Move Track") + into);
  markDirty();
}

// IS.16: anywhere in its island and off all of them; the master's anywhere.
void ProjectCanvas::updateRowDrop(ui::Vec2 pos) {
  const ProjectPatch& pp = view_.patch();
  IslandDrop to;
  if (dragBand_ < pp.bands.size()) {
    const uint32_t at = bandAt(pos);
    to.spot = onOwnGround(dragBand_, pos) || (at != kNone && rect().contains(pos) && view_.panelWindowAt(pos) == nullptr && view_.within(at, dragBand_));
  }
  if (to == target_) return;
  target_ = to;
  view_.context().setStatus(to.spot ? std::string() : "The mixer of " + pp.bands[dragBand_].name + " stays in its island: drop it there");
  markDirty();
}

// ---- the release ------------------------------------------------------------------------------------------------------

std::vector<doc::DeviceId> ProjectCanvas::finishIslandMove(ui::Vec2 pos) {
  ProjectPatchView& v = view_;
  const ProjectPatch& pp = v.patch();
  const SeriesDrop drop = drop_;
  const IslandDrop to = target_;
  const std::vector<doc::DeviceId> devices = dragDevices_;
  setDrop({});
  if (dragNode_ >= pp.nodes.size() || devices.empty()) return {};
  const graph::Point2 w = toWorld(pos), start = toWorld(press_);
  const float dx = w.x - start.x, dy = w.y - start.y;
  const auto inSight = [&](std::span<const doc::DeviceId> put) {  // IS.7b: what had to make room for others may stand out of it
    v.sync();
    if (std::any_of(put.begin(), put.end(), [&](doc::DeviceId d) { return pp.nodeOf(d) != kNone && !rect().contains(toDevice(middleOf(pp.nodes[pp.nodeOf(d)]))); })) v.reveal(put);
  };
  if (!drop.valid() && to.region == kNone && !to.refused) {  // nowhere else: on its own ground it is where it was put (IS.7b)
    if (!copying_ && to.spot) {
      v.dropping_ = ProjectPatchView::Dropping{pos, devices, {}, true};  // (what else is there holds the picture)
      v.moveByHand(devices, dx, dy);
      inSight(devices);
      v.dropping_.reset();
    }
    return copying_ ? std::vector<doc::DeviceId>{} : devices;
  }
  // What the picture is held by: the block it goes beside, else what is nearest to the pointer; never what is carried.
  v.dropping_ = ProjectPatchView::Dropping{pos, copying_ ? std::vector<doc::DeviceId>{} : devices, {}, false};
  const auto stands = [&](uint32_t n) {
    for (uint32_t guard = 0; !copying_ && n < pp.nodes.size() && guard < 32; n = pp.nodes[n].capsule, ++guard)
      if (std::find(devices.begin(), devices.end(), pp.nodes[n].device) != devices.end()) return false;
    return true;
  };
  for (const uint32_t n : {drop.node, drop.edge < pp.edges.size() ? pp.edges[drop.edge].from : kNone, drop.edge < pp.edges.size() ? pp.edges[drop.edge].to : kNone})
    if (n < pp.nodes.size() && pp.nodes[n].kind == NodeKind::Device && stands(n)) {
      v.turning_ = pp.nodes[n].device;
      break;
    }
  std::vector<doc::DeviceId> carried = devices;
  if (copying_) {
    carried = v.copyToIsland(devices, drop.valid() ? drop.at : doc::ops::SeriesPlace{}, to.track, to.group, dx, dy);
  } else if (drop.valid()) {
    (void)v.placeInSeries(devices, drop.at, dx, dy);
  } else {
    std::vector<graph::Point2> at;
    bool here = true;
    for (const doc::DeviceId d : devices) {
      const uint32_t n = pp.nodeOf(d);
      const graph::Point2 m = n < pp.nodes.size() ? middleOf(pp.nodes[n]) : w;
      at.push_back({m.x + dx, m.y + dy});
      const doc::DeviceLoc l = v.context().findDevice(d);
      here = here && l.device != nullptr && l.track->id == to.track;
    }
    const uint32_t into = ownNode(pp, to.group);
    if (here && into != kNone && !pp.nodes[into].circuit) (void)v.moveIntoGroup(devices, to.group, dx, dy);
    else (void)v.moveToIsland(devices, to.track, to.group, at);
  }
  v.turning_ = {};
  v.sync();
  v.levelsChanged(v.framedNow());  // (all is where it goes)
  if (!drop.valid()) inSight(carried);
  v.dropping_.reset();
  return carried;
}

void ProjectCanvas::finishTrackMove() {
  ProjectPatchView& v = view_;
  const IslandDrop to = target_;
  if (dragBand_ >= v.patch().bands.size() || dragTracks_.empty() || (to.region == kNone && !to.spot)) return;
  const std::vector<doc::TrackId> tracks = dragTracks_;
  const graph::Point2 w = toWorld(last_), start = toWorld(press_), by{w.x - start.x, w.y - start.y};
  drag_ = Drag::MoveTrack;  // (bandCarried: what holds nothing)
  v.dropping_ = ProjectPatchView::Dropping{last_, {}, tracks.front(), to.region == kNone, {}, by};
  if (to.region == kNone) (void)v.moveIslands(tracks, by.x, by.y);
  else (void)v.moveTracksTo(tracks, to.track, to.before, to.spot ? std::optional(by) : std::nullopt);
  v.sync();
  v.dropping_.reset();
  drag_ = Drag::None;
  if (to.region != kNone && !to.spot) v.reveal(tracks.front());
}

void ProjectCanvas::finishRowMove(ui::Vec2 pos) {
  ProjectPatchView& v = view_;
  const ProjectPatch& pp = v.patch();
  if (dragBand_ >= pp.bands.size() || !target_.spot) return;
  const doc::TrackId track = pp.bands[dragBand_].track;
  const graph::Point2 w = toWorld(pos), start = toWorld(press_), by{w.x - start.x, w.y - start.y};
  v.dropping_ = ProjectPatchView::Dropping{pos, {}, track, true, {}, by};  // (it holds the picture)
  (void)v.moveRow(track, by.x, by.y);
  v.dropping_.reset();
}

// ---- what was let go goes to its place --------------------------------------------------------------------------------

static uint32_t settledNode(const ProjectPatch& pp, doc::DeviceId device, doc::TrackId track, bool mixer) noexcept {  // it, or its track's own
  if (!track.valid()) return ownNode(pp, device);
  const uint32_t b = pp.bandOf(track);
  return b < pp.bands.size() ? mixer ? pp.bands[b].mixer : pp.bands[b].source : kNone;
}

ProjectCanvas::Settle ProjectCanvas::heldNow() const {
  const ProjectPatch& pp = view_.patch();
  Settle s;
  if (pp.nudged || !liftBuilt_) return s;
  if (dragNode_ == kNone && dragBand_ < pp.bands.size()) {
    s.track = pp.bands[dragBand_].track, s.tracks = dragTracks_, s.row = liftRow_;
  } else if (dragNode_ < pp.nodes.size() && pp.nodes[dragNode_].kind == NodeKind::Mixer) {
    s.track = pp.bands[pp.nodes[dragNode_].band].track, s.mixer = true;
  } else if (dragNode_ < pp.nodes.size()) {
    s.device = pp.nodes[dragNode_].device, s.devices = dragDevices_;
  }
  const uint32_t n = settledNode(pp, s.device, s.track, s.mixer);
  if (n >= pp.nodes.size()) return s;
  const graph::Point2 m = middleOf(pp.nodes[n]), by = nodeDragOffset();
  const ui::Vec2 at = toDevice({m.x + by.x, m.y + by.y});
  s.from = {at.x, at.y};
  s.ground = target_.spot && target_.region == kNone && !copying_;
  s.on = true;
  return s;
}

void ProjectCanvas::settleFrom(Settle s) {
  const ProjectPatch& pp = view_.patch();
  if (!s.on || pp.nudged || !view_.pushAnimated_ || !view_.shown()) return;
  const uint32_t n = settledNode(pp, s.device, s.track, s.mixer);
  if (n >= pp.nodes.size()) return;
  const graph::Point2 m = middleOf(pp.nodes[n]);
  const ui::Vec2 at = toDevice(m);
  const float k = std::max(deviceScale(), 1e-6f);
  s.off = {(s.from.x - at.x) / k, (s.from.y - at.y) / k};
  if (std::hypot(s.off.x, s.off.y) * k < 1.0f) return;
  settle_ = std::move(s);
  if (settleLift()) requestFrame();
  else endSettle();
}

bool ProjectCanvas::settleLift() {
  const ProjectPatch& pp = view_.patch();
  dragDevices_.swap(settle_.devices), dragTracks_.swap(settle_.tracks);
  if (settle_.mixer) dragNode_ = settledNode(pp, {}, settle_.track, true);
  else dragBand_ = settle_.track.valid() ? pp.bandOf(settle_.track) : kNone;
  liftRow_ = settle_.row;
  buildLift();
  dragBand_ = dragNode_ = kNone;
  dragDevices_.swap(settle_.devices), dragTracks_.swap(settle_.tracks);
  if (liftScene_.empty()) return false;
  setNodeDrag(liftScene_, settle_.off);
  ground_->updateGrow();
  markDirty();
  return true;
}

void ProjectCanvas::stepSettle(double now) {
  if (!settle_.on) return;
  if (settle_.last < 0.0) settle_.last = now - 1.0 / 60.0;
  constexpr double kStep = 1.0 / 240.0;
  const auto steps = std::clamp(static_cast<int>(std::ceil(std::clamp(now - settle_.last, 0.0, 0.05) / kStep)), 1, 12);
  settle_.last = now;
  constexpr auto dt = static_cast<float>(kStep);
  for (int i = 0; i < steps; ++i) {  // critically damped
    settle_.v.x += (-kLetGoOmega * kLetGoOmega * settle_.off.x - 2.0f * kLetGoOmega * settle_.v.x) * dt;
    settle_.v.y += (-kLetGoOmega * kLetGoOmega * settle_.off.y - 2.0f * kLetGoOmega * settle_.v.y) * dt;
    settle_.off.x += settle_.v.x * dt, settle_.off.y += settle_.v.y * dt;
  }
  if (std::hypot(settle_.off.x, settle_.off.y) * deviceScale() < 0.5f) return endSettle();
  setNodeDrag(liftScene_, settle_.off);
  if (settle_.ground) ground_->updateGrow(), markDirty();  // (the lines around it on their way too)
  requestFrame();
}

void ProjectCanvas::endSettle() {
  if (settle_.on) endLift();
  settle_ = {};
  markDirty();
}

// ---- the edits --------------------------------------------------------------------------------------------------------

ProjectPatchView::IslandFits& ProjectPatchView::islandFits(std::span<const doc::DeviceId> devices) const {
  const doc::Snapshot& now = ctx_.doc();
  IslandFits& f = islandFits_;
  if (f.doc.lock() != now || !std::equal(f.devices.begin(), f.devices.end(), devices.begin(), devices.end())) {
    f = {};
    f.doc = now;
    f.devices.assign(devices.begin(), devices.end());
  }
  return f;
}

const ProjectPatchView::IslandFits& ProjectPatchView::withCopies(std::span<const doc::DeviceId> devices) const {
  IslandFits& f = islandFits(devices);
  if (f.copied || devices.empty()) return f;
  f.copied = true;
  const doc::Snapshot& now = ctx_.doc();
  const doc::DeviceLoc first = ctx_.findDevice(devices.front());
  const Result<doc::BlockSet> set = doc::ops::copyBlocks(*now, devices);
  if (!set || first.device == nullptr) return f;
  f.ids = ctx_.store().ids();  // (a trial: the store's own ids are not used up)
  const doc::ops::EditResult e = doc::ops::pasteBlocks(*now, f.ids, first.track->id, *set, first.device->group);
  f.with = tried(now, e);
  if (f.with == nullptr) return f;
  const auto tops = std::count_if(set->devices.begin(), set->devices.end(), [](const doc::DevicePtr& d) { return !d->group.valid(); });
  f.copies.assign(e->devices.begin(), e->devices.begin() + std::min(tops, std::ssize(e->devices)));
  return f;
}

bool ProjectPatchView::copyFitsInSeries(std::span<const doc::DeviceId> devices, const doc::ops::SeriesPlace& at) const {
  const doc::Snapshot& now = ctx_.doc();
  if (!now || devices.empty()) return false;
  const IslandFits& c = withCopies(devices);
  if (c.with == nullptr) return false;
  SeriesFits& f = seriesFits_;
  if (f.doc.lock() != c.with || !std::equal(f.devices.begin(), f.devices.end(), c.copies.begin(), c.copies.end())) {
    f.doc = c.with;
    f.devices = c.copies;
    f.known.clear();
    f.worked.reset();
    f.ends = doc::ops::seriesEnds(*c.with, ctx_.deviceLibrary(), c.copies).has_value();
  }
  if (!f.ends) return false;
  for (const auto& [place, fits] : f.known)
    if (place == at) return fits;
  doc::IdSource ids = c.ids;
  const doc::ops::EditResult e = doc::ops::placeInSeries(*c.with, ids, ctx_.deviceLibrary(), c.copies, at);
  f.known.emplace_back(at, e.ok() && !e->empty());
  return f.known.back().second;
}

bool ProjectPatchView::fitsOnIsland(std::span<const doc::DeviceId> devices, doc::TrackId track, doc::DeviceId group, bool copies) const {
  const doc::Snapshot& now = ctx_.doc();
  if (!now || devices.empty()) return false;
  IslandFits& f = islandFits(devices);
  for (const IslandFits::Known& k : f.known)
    if (k.track == track && k.group == group && k.copies == copies) return k.fits;
  doc::IdSource ids = ctx_.store().ids();
  const doc::DeviceLibrary* lib = ctx_.deviceLibrary();
  bool fits = false;
  if (copies) {
    const Result<doc::BlockSet> set = doc::ops::copyBlocks(*now, devices);
    fits = set.ok() && tried(now, doc::ops::pasteBlocks(*now, ids, track, *set, group)) != nullptr;
  } else {
    const doc::Snapshot there = tried(now, doc::ops::moveDevicesToTrack(*now, ids, lib, devices, track));
    fits = there != nullptr && tried(there, doc::ops::setDevicesGroup(*there, ids, lib, devices, group)) != nullptr;
  }
  f.known.push_back({track, group, copies, fits});
  return fits;
}

bool ProjectPatchView::moveToIsland(std::span<const doc::DeviceId> devices, doc::TrackId track, doc::DeviceId group, std::span<const graph::Point2> at) {
  sync();
  landPush();
  const char* what = devices.size() > 1 ? "Move Devices" : "Move Device";
  const uint32_t frame = ownNode(patch_, group);
  const graph::Point2 row = rowStart(patch_, patch_.bandOf(track));
  const graph::Point2 was = frame != kNone ? graph::Point2{patch_.nodes[frame].x, patch_.nodes[frame].y} : graph::Point2{};
  const std::vector<Place> before = places();
  StoreGesture gesture(ctx_.store(), what);
  settleHeld_ = true;  // all placed, then the overlap rule once
  const auto step = [&](const doc::ops::EditResult& e) { return e.ok() && e->empty() ? true : apply(e, what); };
  const bool moved = step(doc::ops::moveDevicesToTrack(*ctx_.doc(), ctx_.store().ids(), ctx_.deviceLibrary(), devices, track)) &&
                     step(doc::ops::setDevicesGroup(*ctx_.doc(), ctx_.store().ids(), ctx_.deviceLibrary(), devices, group));
  if (moved) {
    (void)keepPlaces(before);
    // In a group: where they were dropped in it (the group itself may stand elsewhere now).
    sync();
    if (const uint32_t now = ownNode(patch_, group); now != kNone && frame != kNone) {
      const graph::Point2 by{patch_.nodes[now].x - was.x, patch_.nodes[now].y - was.y};
      for (size_t i = 0; i < devices.size() && i < at.size(); ++i) placeAt(devices[i], {at[i].x + by.x, at[i].y + by.y});
    }
    if (!group.valid()) (void)putAt(devices, at, row);  // IS.7b
    gesture.commit();
  }
  settleHeld_ = false;
  if (moved) (void)settleOverlaps();
  return moved;
}

std::vector<doc::DeviceId> ProjectPatchView::copyToIsland(std::span<const doc::DeviceId> devices, const doc::ops::SeriesPlace& at, doc::TrackId track,
                                                          doc::DeviceId group, float dx, float dy) {
  sync();
  landPush();
  const doc::Snapshot start = ctx_.doc();
  const doc::DeviceLoc first = doc::findDevice(*start, devices.front());
  const Result<doc::BlockSet> set = doc::ops::copyBlocks(*start, devices);
  if (!set || first.device == nullptr) {
    ctx_.setStatus("Copy: " + (set ? std::string("the block is gone") : set.error().message));
    return {};
  }
  // Into the path: made beside the originals and taken there, as a duplicate is. Else where they were dropped.
  const bool path = named(at);
  if (path) track = first.track->id, group = first.device->group;
  std::vector<doc::DeviceId> from;
  std::vector<graph::Point2> middles;
  for (const doc::DevicePtr& d : set->devices)
    if (!d->group.valid()) {
      const uint32_t n = ownNode(patch_, d->id);
      from.push_back(d->id);
      const graph::Point2 m = n != kNone ? middleOf(patch_.nodes[n]) : graph::Point2{};
      middles.push_back({m.x + dx, m.y + dy});
    }
  // CX.1: an instrument on a track whose notes go nowhere takes them.
  const bool plays = !path && !group.valid() && from.size() == 1 && doc::isGroupDevice(**std::find_if(set->devices.begin(), set->devices.end(), [](const doc::DevicePtr& d) {
    return !d->group.valid();
  })) && doc::playsWholeNotes(set->devices, from.front());
  const doc::ops::EditResult e = plays ? doc::ops::pasteBlocksAtNotes(*start, ctx_.store().ids(), track, *set)
                                       : doc::ops::pasteBlocks(*start, ctx_.store().ids(), track, *set, group);
  const std::string what = from.size() > 1 ? "Copy Devices" : "Copy Device";
  if (!e) {
    ctx_.setStatus(what + ": " + e.error().message);
    return {};
  }
  const std::vector<doc::DeviceId> top(e->devices.begin(), e->devices.begin() + std::min(std::ssize(from), std::ssize(e->devices)));
  SavedPlaces nudges = saved();
  for (size_t i = 0; i < top.size(); ++i)  // as large as their originals
    if (const doc::PatchNudge* its = nudges.find(from[i].value); its != nullptr && its->scale != 1.0f) {
      const float k = its->scale;
      nudges.at(top[i].value).scale = k;
    }
  const std::vector<Place> before = places();
  const graph::Point2 row = rowStart(patch_, patch_.bandOf(track));
  PlaceStep step = placeStep(std::span<const doc::TrackId>(&track, 1));
  ctx_.seedPluginCopies(*e);
  StoreGesture gesture(ctx_.store(), what);
  settleHeld_ = true;
  bool done = apply(e, what.c_str());
  if (done) {
    (void)keepPlaces(before);
    for (size_t i = 0; i < top.size() && i < middles.size(); ++i) placeAt(top[i], middles[i]);
    if (!path && !group.valid()) (void)putAt(top, middles, row);  // IS.7b
  }
  settleHeld_ = false;
  if (done && path) done = placeInSeries(top, at, 0.0f, 0.0f, &step);
  if (!done) {
    for (const doc::DeviceId d : top) nudges.drop(d.value);
    return {};
  }
  gesture.commit();
  if (path) {
    for (const doc::DeviceId d : top) step.places.emplace_back(d.value, std::nullopt);
    keepPlaceStep(std::move(step));
  } else {
    (void)settleOverlaps();
  }
  sync();
  canvas_->clearSelection();
  selectedGroup_ = {};
  std::vector<uint32_t> nodes;
  for (const doc::DeviceId d : top)
    if (const uint32_t n = patch_.nodeOf(d); n < scene_.sceneNode.size() && scene_.sceneNode[n] != kNone) nodes.push_back(scene_.sceneNode[n]);
  if (!nodes.empty()) canvas_->select(nodes, {});
  else if (top.size() == 1 && doc::isGroupDevice(*ctx_.findDevice(top.front()).device)) selectGroup(top.front());
  ctx_.setStatus("Copied " + std::to_string(top.size()) + (top.size() == 1 ? " block" : " blocks"));
  // In the order asked for.
  std::vector<doc::DeviceId> out;
  for (const doc::DeviceId d : devices)
    if (const auto i = std::find(from.begin(), from.end(), d); i != from.end() && static_cast<size_t>(i - from.begin()) < top.size())
      out.push_back(top[static_cast<size_t>(i - from.begin())]);
  return out;
}

}  // namespace pq::views::project_patch
