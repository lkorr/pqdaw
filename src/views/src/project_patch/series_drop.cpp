// CD.1 (user 2026-12-22, "drag onto a block"): blocks put down in the circuit go into the signal path there — before or
// after the block they are dropped on, or into the cable they are dropped on or close to (project_patch_view.h "into the
// path"). Where a drop goes (ProjectCanvas::pointedPlace, nearPlace, dropPlace), and the edit with the room the blocks make
// for it (ProjectPatchView::placeInSeries). The rewiring is doc::ops::placeInSeries.
#include <algorithm>
#include <cmath>

#include "ground.h"
#include "internal.h"
#include "saved_places.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/ui/input.h"
#include "pq/views/browser/library_load.h"

namespace pq::views::project_patch {

using doc::ops::SeriesPlace;

namespace {

// Node `n`, or the block of capsule `level` (kNone: a band's own level) that holds it; kNone: it is not in there.
uint32_t inLevel(const ProjectPatch& pp, uint32_t n, uint32_t level) noexcept {
  for (uint32_t guard = 0; n < pp.nodes.size() && guard < 32; n = pp.nodes[n].capsule, ++guard)
    if (pp.nodes[n].capsule == level) return n;
  return kNone;
}
// Whether node `n` is one of `devices` or inside one.
bool among(const ProjectPatch& pp, uint32_t n, std::span<const doc::DeviceId> devices) noexcept {
  for (uint32_t guard = 0; n < pp.nodes.size() && guard < 32; n = pp.nodes[n].capsule, ++guard)
    if (pp.nodes[n].kind == NodeKind::Device && std::find(devices.begin(), devices.end(), pp.nodes[n].device) != devices.end()) return true;
  return false;
}
LaneRect rectOf(const Node& n) noexcept { return {n.x, n.y, n.x + n.w, n.y + n.h}; }
LaneRect unite(const LaneRect& a, const LaneRect& b) noexcept {
  return {std::min(a.x0, b.x0), std::min(a.y0, b.y0), std::max(a.x1, b.x1), std::max(a.y1, b.y1)};
}
bool sameRow(const LaneRect& a, const LaneRect& b) noexcept { return a.y0 < b.y1 && b.y0 < a.y1; }
constexpr LaneRect kNoRect{1e30f, 1e30f, -1e30f, -1e30f};

// Blocks of a row closer than this many gaps are a run: they move together; a larger space takes a move up.
constexpr float kRunGaps = 3.0f;
// A block from Tab, a paste: the cables this close (world units) to where it was asked for are near, at most.
constexpr float kPlacedReach = 24.0f;

}  // namespace

// ---- where a drop goes ----------------------------------------------------------------------------------------------

SeriesDrop ProjectCanvas::pointedPlace(ui::Vec2 pos, std::span<const doc::DeviceId> devices) const {
  const ProjectPatch& pp = view_.patch();
  SeriesDrop d;
  if (!scene() || !rect().contains(pos)) return d;
  if (const uint32_t n = nodeAt(pos); n < pp.nodes.size() && !among(pp, n, devices)) {
    const Node& nd = pp.nodes[n];
    const graph::Point2 w = toWorld(pos);
    const bool interior = (nd.group && nd.groupOpen) || (nd.circuit && areaAt(w) == n);  // (what it holds, its cables)
    if (nd.kind == NodeKind::Mixer && nd.band < pp.bands.size()) {
      d.node = n;
      d.at.kind = SeriesPlace::Kind::Before;
      d.at.mixer = pp.bands[nd.band].track;
      return d;
    }
    if (nd.kind != NodeKind::Device) return d;
    if (!interior) {
      d.node = n;
      d.at.block = nd.device;
      d.at.kind = w.x < nd.x + 0.5f * nd.w ? SeriesPlace::Kind::Before : SeriesPlace::Kind::After;
      return d;
    }
  }
  uint32_t e = edgeAt(pos);
  if (e == kNone)  // IS.7a: on the port a cable ends in (just before the next block): that cable, the only one there
    if (const PinHit pin = pinAt(pos); pin.valid()) {
      uint32_t there = 0;
      for (uint32_t i = 0; i < pp.edges.size(); ++i)
        if (pin.input ? pp.edges[i].to == pin.node && pp.edges[i].toPort == pin.port
                      : pp.edges[i].from == pin.node && pp.edges[i].fromPort == pin.port)
          e = i, ++there;
      if (there != 1) e = kNone;
    }
  if (!cuttableEdge(e) || !pp.edges[e].wire.valid() || among(pp, pp.edges[e].from, devices) || among(pp, pp.edges[e].to, devices)) return d;
  d.edge = e;
  d.at.wire = pp.edges[e].wire;
  return d;
}

float ProjectCanvas::nearReach() const {
  const float us = tree() != nullptr ? tree()->scale() : 1.0f;
  return std::min(kNearPx * us / std::max(deviceScale(), 1e-6f), kNearMax);
}

SeriesDrop ProjectCanvas::nearPlace(LaneRect box, graph::Point2 at, std::span<const doc::DeviceId> devices,
                                    std::span<const doc::WireId> except) const {
  const ProjectPatch& pp = view_.patch();
  const ProjectScene& ps = view_.scene();
  const doc::Snapshot p = view_.context().doc();
  doc::TrackId track;
  doc::DeviceId group;
  uint32_t band = kNone;
  if (!scene() || !p || !view_.placeTarget(at, track, group, band)) return {};
  while (!copying_ && group.valid() && among(pp, pp.nodeOf(group), devices)) group = doc::findDevice(*p, group).device->group;  // (dragged with them)
  const float reach = nearReach();
  thread_local std::vector<uint32_t> wires;
  wires.clear();
  cablesThrough(box.x0 - reach, box.y0 - reach, box.x1 + reach, box.y1 + reach, wires);
  SeriesDrop found;
  for (const uint32_t w : wires) {
    const uint32_t e = w < ps.modelEdge.size() ? ps.modelEdge[w] : kNone;
    if (!cuttableEdge(e)) continue;
    const Edge& edge = pp.edges[e];
    if (!edge.wire.valid() || edge.wire == found.at.wire || (!copying_ && (among(pp, edge.from, devices) || among(pp, edge.to, devices)))) continue;
    if (std::find(except.begin(), except.end(), edge.wire) != except.end()) continue;
    const doc::Wire* wire = doc::findWire(*p, edge.wire);
    if (wire == nullptr) continue;
    if (const doc::WireContainer c = doc::wireContainer(*p, *wire); c.track != track || c.group != group) continue;  // (it only passes there)
    SeriesDrop d;
    d.edge = e;
    d.at.wire = edge.wire;
    d.at.guessed = true;
    if (!view_.fitsInSeries(devices, d.at)) continue;
    if (found.valid()) return {};  // two of them: which one is meant is not said
    found = d;
  }
  return found;
}

SeriesDrop ProjectCanvas::dropPlace(ui::Vec2 pos) {
  ProjectPatchView& v = view_;
  const ProjectPatch& pp = v.patch();
  if (v.freeRack() || dragDevices_.empty() || dragNode_ >= pp.nodes.size() || !rect().contains(pos) || v.panelWindowAt(pos) != nullptr) return {};
  if (pp.scoped && !pp.rooted && pp.nodes[dragNode_].group) return {};  // TX.groups: a group panel holds the group itself still
  auto checked = [&](const SeriesDrop& d) { return v.fitsInSeries(dragDevices_, d.at) ? d : SeriesDrop{}; };
  const LaneRect rest = rectOf(pp.nodes[dragNode_]);  // the block held (a selection may lie far apart)
  const std::span<const doc::DeviceId> held = copying_ ? std::span<const doc::DeviceId>{} : std::span<const doc::DeviceId>(dragDevices_);  // IS.7a: (a copy goes beside it, too)
  if (!dropRestKnown_) {  // blocks in the path stay there when they only move about beside the cables they were next to
    dropRestKnown_ = true;
    dropRest_.clear();
    if (v.inSeries(dragDevices_)) {
      const float reach = kRestReach * nearReach();
      std::vector<uint32_t> wires;
      cablesThrough(rest.x0 - reach, rest.y0 - reach, rest.x1 + reach, rest.y1 + reach, wires);
      const ProjectScene& ps = v.scene();
      for (const uint32_t w : wires)
        if (w < ps.modelEdge.size() && ps.modelEdge[w] < pp.edges.size()) dropRest_.push_back(pp.edges[ps.modelEdge[w]].wire);
    }
  }
  const graph::Point2 w = toWorld(pos), start = toWorld(press_);
  const float dx = w.x - start.x, dy = w.y - start.y;
  const LaneRect box{rest.x0 + dx, rest.y0 + dy, rest.x1 + dx, rest.y1 + dy};
  // What the pointer is on: a block's half, a mixer, a cable (not one that ran under a block of the path, which is still
  // about where it was).
  if (const SeriesDrop d = pointedPlace(pos, held); d.valid()) {
    const bool under = !copying_ && d.edge != kNone && std::find(dropRest_.begin(), dropRest_.end(), d.at.wire) != dropRest_.end() && sameRow(box, rest) &&
                       box.x0 < rest.x1 && rest.x0 < box.x1;
    return under ? SeriesDrop{} : checked(d);
  }
  // The dragged block's middle over a block (grabbed by its corner): on it as well.
  if (const SeriesDrop d = pointedPlace(toDevice({0.5f * (box.x0 + box.x1), 0.5f * (box.y0 + box.y1)}), held); d.node != kNone)
    return checked(d);
  return nearPlace(box, w, dragDevices_, copying_ ? std::span<const doc::WireId>{} : std::span<const doc::WireId>(dropRest_));
}

void ProjectCanvas::updateDrop(ui::Vec2 pos, uint32_t mods) {
  const bool ctrl = (mods & ui::mod::kCtrl) != 0, laid = !view_.patch().nudged;
  copying_ = laid && ctrl && drag_ == Drag::MoveDevice;  // IS.7a: there Ctrl copies (a drag alone moves it about)
  setDrop(drag_ == Drag::MoveDevice && (!ctrl || laid) ? dropPlace(pos) : SeriesDrop{});
  if (!laid) return;
  updateIslandDrop(pos);
  if (liftBuilt_) setDragCopies(copying_);
}

void ProjectCanvas::dragToPlace(ui::Vec2 pos, uint32_t mods) {
  updateDrop(pos, mods);
  const bool grew = growing();
  liftDrag();
  if (!grew && !growing()) return;
  // The tracks make room as drawn (updateGrow), so what is under the pointer may have changed: lit is what is there now.
  const bool beside = drop_.node != kNone;
  updateDrop(pos, mods);
  if (beside != (drop_.node != kNone)) ground_->updateGrow();
}

void ProjectCanvas::setDrop(const SeriesDrop& d) {
  if (d == drop_) return;
  drop_ = d;
  uint32_t wire = kNone;
  const ProjectScene& ps = view_.scene();
  for (uint32_t w = 0; d.edge != kNone && wire == kNone && w < ps.modelEdge.size(); ++w)
    if (ps.modelEdge[w] == d.edge) wire = w;
  markWire(wire);
  markDirty();
}

void ProjectCanvas::paintDrop(ui::PaintContext& ctx) {
  const ProjectPatch& pp = view_.patch();
  if (drag_ == Drag::MoveTrack && target_.beside < pp.islands.size() && target_.region != kNone) {  // IS.7a: next to that track: a bar
    const IslandRect& o = pp.islands[target_.beside].outline.outerBounds;
    const ui::Rect r = snapRect(deviceRect(o.x0, o.y0, o.x1 - o.x0, o.y1 - o.y0));
    const float bar = std::max(3.0f, std::round(4.0f * ctx.scale.factor)), y = std::clamp(target_.under ? r.y1 : r.y0 - bar, static_cast<float>(rect().y), static_cast<float>(rect().bottom()) - bar);  // (in view)
    ctx.dl.addRoundedRectFilled({r.x0, y, r.x1, y + bar}, 0.5f * bar, ctx.res.theme->circuit.selected);
    return;
  }
  if (drop_.node >= pp.nodes.size()) return;
  // The half it goes to: tinted, a bar along that edge.
  const Node& n = pp.nodes[drop_.node];
  const float us = ctx.scale.factor;
  const float shift = columnNode(drop_.node) ? columnShift() : 0.0f;
  const bool before = drop_.at.kind == SeriesPlace::Kind::Before;
  const float half = n.kind == NodeKind::Mixer ? n.w : 0.5f * n.w;
  const ui::Rect r = snapRect(deviceRect(n.x + shift + (before ? 0.0f : n.w - half), n.y, half, n.h));
  const ui::Rgba c = ctx.res.theme->circuit.selected;
  const float bar = std::max(2.0f, std::round(4.0f * us)), past = std::round(12.0f * us);  // (longer than the block: the one held is over it)
  ctx.dl.addRectFilled(r, ui::mulAlpha(c, 0.26f));
  ctx.dl.addRectFilled(before ? ui::Rect{r.x0 - bar, r.y0 - past, r.x0, r.y1 + past} : ui::Rect{r.x1, r.y0 - past, r.x1 + bar, r.y1 + past}, c);
}

// ---- the edit -------------------------------------------------------------------------------------------------------

bool ProjectPatchView::fitsInSeries(std::span<const doc::DeviceId> devices, const SeriesPlace& at) const {
  const doc::Snapshot& now = ctx_.doc();
  if (!now) return false;
  if (canvas_->copying()) return copyFitsInSeries(devices, at);  // IS.7a
  SeriesFits& f = seriesFits_;
  if (f.doc.lock() != now || !std::equal(f.devices.begin(), f.devices.end(), devices.begin(), devices.end())) {
    f.doc = now;
    f.devices.assign(devices.begin(), devices.end());
    f.known.clear();
    f.worked.reset();
    f.ends = doc::ops::seriesEnds(*now, ctx_.deviceLibrary(), devices).has_value();
  }
  if (!f.ends) return false;
  for (const auto& [place, fits] : f.known)
    if (place == at) return fits;
  doc::IdSource ids = ctx_.store().ids();  // (a trial: the store's own ids are not used up)
  const uint32_t first = ids.peek();
  doc::ops::EditResult e = doc::ops::placeInSeries(*now, ids, ctx_.deviceLibrary(), devices, at);
  ++seriesEdits_;
  const bool fits = e.ok() && !e->empty();
  if (fits) f.worked = SeriesFits::Worked{at, ctx_.deviceLibrary(), first, ids.peek(), std::move(*e)};
  f.known.emplace_back(at, fits);
  return fits;
}

doc::ops::EditResult ProjectPatchView::seriesEdit(std::span<const doc::DeviceId> devices, const SeriesPlace& at) {
  const doc::Snapshot& now = ctx_.doc();
  doc::IdSource& ids = ctx_.store().ids();
  SeriesFits& f = seriesFits_;
  if (f.worked && f.doc.lock() == now && std::equal(f.devices.begin(), f.devices.end(), devices.begin(), devices.end()) && f.worked->at == at &&
      f.worked->lib == ctx_.deviceLibrary() && f.worked->firstId == ids.peek()) {
    if (f.worked->endId > f.worked->firstId) ids.reserveThrough(f.worked->endId - 1);
    doc::ops::EditResult e = std::move(f.worked->edit);
    f.worked.reset();
    return e;
  }
  ++seriesEdits_;
  return doc::ops::placeInSeries(*now, ids, ctx_.deviceLibrary(), devices, at);
}

bool ProjectPatchView::inSeries(std::span<const doc::DeviceId> devices) const {
  const doc::Project& p = *ctx_.doc();
  for (const doc::DeviceId d : devices) {
    const doc::Device* dev = ctx_.findDevice(d).device;
    if (dev == nullptr) continue;
    const circuit::MainPorts mp = doc::mainPortsOf(*dev, ctx_.deviceLibrary());
    for (const doc::Wire& w : doc::wiresOf(p)) {
      if (w.normal) continue;
      if (w.to == d && !w.toMixer() && !w.toRecordInput() && (w.param.empty() || w.param == mp.in)) return true;
      if (w.from == d && (w.port.empty() || w.port == mp.out)) return true;
    }
  }
  return false;
}

ProjectPatchView::PlaceStep ProjectPatchView::placeStep(std::span<const doc::TrackId> tracks) {
  commitPlaces();  // BR.H: the places shown are the ones to go back to
  const SavedPlaces nudges = saved();
  PlaceStep step;
  step.before = ctx_.doc();
  for (const doc::TrackId id : tracks)
    if (const doc::Track* t = doc::findTrackPtr(*ctx_.doc(), id))
      for (const doc::DevicePtr& d : t->devices) {
        if (std::any_of(step.places.begin(), step.places.end(), [&](const auto& pl) { return pl.first == d->id.value; })) break;  // (the same track)
        step.places.emplace_back(d->id.value, nudges.copy(d->id.value));
      }
  return step;
}

void ProjectPatchView::keepPlaceStep(PlaceStep step) {
  step.after = ctx_.doc();
  std::erase_if(placeSteps_, [](const PlaceStep& s) { return s.before.expired() || s.after.expired(); });
  placeSteps_.push_back(std::move(step));
  notePlaceSteps();
}

bool ProjectPatchView::placeInSeries(std::span<const doc::DeviceId> devices, const SeriesPlace& at, float dx, float dy, PlaceStep* outer) {
  sync();
  landPush();  // (a push still gliding: from where it ends)
  const doc::DeviceLibrary* lib = ctx_.deviceLibrary();
  const doc::Snapshot start = ctx_.doc();
  doc::ops::EditResult e = seriesEdit(devices, at);
  if (!e) {
    ctx_.setStatus(e.error().message);
    return false;
  }
  if (e->empty()) return false;
  *e = withoutPlaces(std::move(*e), e->devices);  // IS.7b: in the row, not where they had been put
  const std::vector<doc::DeviceId> tops = e->devices;
  const doc::ops::SeriesEnds ends = *doc::ops::seriesEnds(*start, lib, tops);
  const std::string label = e->batch().label;
  // BR25.E: what does not let the sound there out again gets a cable from it at most, and stays where it was put down.
  const bool aside = !e->beside.empty();
  // The tracks whose blocks may move: the ones they leave and the one they go to.
  std::vector<doc::TrackId> tracks;
  for (const doc::DeviceId d : tops) tracks.push_back(ctx_.findDevice(d).track->id);
  const doc::Wire* old = doc::findWire(*start, at.wire);
  tracks.push_back(at.mixer.valid()   ? at.mixer
                   : at.block.valid() ? ctx_.findDevice(at.block).track->id
                                      : doc::wireContainer(*start, *old).track);
  // What they go between, as they are drawn: the block, or the cable's two ends.
  const doc::DeviceId source = old != nullptr ? old->from : at.kind == SeriesPlace::Kind::After ? at.block : doc::DeviceId{};
  const doc::DeviceId target = old != nullptr ? old->to : at.kind == SeriesPlace::Kind::Before ? at.block : doc::DeviceId{};

  // ---- as it is: where each was dropped, and the space they leave ----
  struct Top {
    doc::DeviceId device;
    graph::Point2 centre;  // where it was dropped (world)
    float size = 1.0f;     // its scale on screen (with its groups')
  };
  std::vector<Top> drops;
  LaneRect was = kNoRect;
  uint32_t level = kNone, band = kNone;
  bool shown = true, together = true;
  for (const doc::DeviceId d : tops) {
    const uint32_t n = patch_.nodeOf(d);
    if (n >= patch_.nodes.size() || patch_.nodes[n].device != d || patch_.nodes[n].folded) {
      shown = false;
      break;
    }
    const Node& nd = patch_.nodes[n];
    together = together && (drops.empty() || (nd.capsule == level && nd.band == band));
    level = nd.capsule, band = nd.band;
    drops.push_back({d, {nd.x + 0.5f * nd.w + dx, nd.y + 0.5f * nd.h + dy}, blockScale(d) * nd.frameScale});
    was = unite(was, rectOf(nd));
  }
  // A block that stands where they go, to place them by (its band or group may move or be fitted anew by the edit).
  auto anchorOf = [&](doc::DeviceId d) {
    const uint32_t n = d.valid() ? patch_.nodeOf(d) : kNone;
    return n < patch_.nodes.size() && !patch_.nodes[n].folded ? n : kNone;
  };
  const doc::DeviceId anchor = anchorOf(source) != kNone ? source : target;
  graph::Point2 anchorWas{};
  float anchorUnit = 1.0f;
  if (const uint32_t a = anchorOf(anchor); a != kNone) anchorWas = {patch_.nodes[a].x, patch_.nodes[a].y}, anchorUnit = patch_.nodes[a].frameScale;

  struct Sibling {  // a block of the level looked at
    uint32_t node = kNone;
    LaneRect r;
    float dx = 0.0f;  // how far it moves
    bool run = false;
  };
  auto siblings = [&](uint32_t inBand, uint32_t inCapsule) {
    std::vector<Sibling> out;
    for (uint32_t i = 0; i < patch_.nodes.size(); ++i) {
      const Node& n = patch_.nodes[i];
      if (n.kind == NodeKind::Device && n.device.valid() && !n.folded && n.band == inBand && n.capsule == inCapsule && !among(patch_, i, tops))
        out.push_back({i, rectOf(n), 0.0f, false});
    }
    std::sort(out.begin(), out.end(), [](const Sibling& a, const Sibling& b) { return a.r.x0 < b.r.x0; });
    return out;
  };
  // `first` and the run right of it (in the row of `row`) move by `by`; a larger space takes a move to the right up.
  auto moveRun = [](std::vector<Sibling>& all, size_t first, LaneRect row, float by, float gap) {
    float end = all[first].r.x1 + all[first].dx;
    for (size_t i = first; i < all.size() && by != 0.0f; ++i) {
      Sibling& s = all[i];
      if (i != first && !sameRow(s.r, row)) continue;
      const float space = s.r.x0 + s.dx - end;
      if (i != first && space > kRunGaps * gap) by = by > 0.0f ? std::max(0.0f, by - (space - kRunGaps * gap)) : 0.0f;
      end = std::max(end, s.r.x1 + s.dx);
      s.dx += by;
      s.run = true;
    }
  };
  std::vector<std::pair<uint32_t, float>> closing;  // the blocks that close the space, by device: how far (their units)
  if (shown && together && !aside) {
    std::vector<Sibling> all = siblings(band, level);
    const auto next = std::find_if(all.begin(), all.end(), [&](const Sibling& s) { return s.r.x0 >= was.x1 - 1.0f && sameRow(s.r, was); });
    const float unit = patch_.nodes[patch_.nodeOf(tops.front())].frameScale, gap = metrics::kNodeGap * unit;
    // … only where what they fed is the next block of the row, close to them.
    const bool fed = next != all.end() && next->r.x0 - was.x1 <= kRunGaps * gap && std::any_of(patch_.edges.begin(), patch_.edges.end(), [&](const Edge& g) {
                       return g.wire.valid() && among(patch_, g.from, {&ends.out, 1}) && inLevel(patch_, g.to, level) == next->node;
                     });
    if (fed) {
      moveRun(all, static_cast<size_t>(next - all.begin()), unite(was, next->r), was.x0 - next->r.x0, gap);
      for (const Sibling& s : all)
        if (s.dx != 0.0f) closing.emplace_back(patch_.nodes[s.node].device.value, s.dx / unit);
    }
  }

  // ---- the edit; every other block stays where it is ----
  PlaceStep own;
  if (outer == nullptr) own = placeStep(tracks);
  std::vector<Place> before = places();
  std::erase_if(before, [&](const Place& pl) { return std::find(tops.begin(), tops.end(), doc::DeviceId{pl.device}) != tops.end(); });
  settleHeld_ = true;
  if (!apply(e, label.c_str())) {
    settleHeld_ = false;
    return false;
  }
  (void)keepPlaces(before);
  auto finish = [&] {
    settleHeld_ = false;
    if (outer == nullptr) keepPlaceStep(std::move(own));
    return true;
  };
  if (!shown) {
    (void)finish();
    (void)settleOverlaps();
    return true;
  }

  // ---- the blocks where they were dropped, at the size they had on screen ----
  SavedPlaces nudges = saved();
  bool resized = false;
  for (const Top& t : drops) {
    const uint32_t n = patch_.nodeOf(t.device);
    if (n >= patch_.nodes.size() || !(patch_.nodes[n].frameScale > 0.0f)) continue;
    const float k = std::clamp(t.size / patch_.nodes[n].frameScale, doc::kMinPatchScale, doc::kMaxPatchScale);
    if (std::fabs(k - blockScale(t.device)) <= 1e-3f * k) continue;
    nudges.at(t.device.value).scale = std::fabs(k - 1.0f) < 1e-3f ? 1.0f : k;
    resized = true;
  }
  if (resized) {
    ctx_.viewStateChanged();
    relayout();
  }
  for (const Top& t : drops) {
    graph::Point2 to = t.centre;
    if (const uint32_t a = anchorOf(anchor); a != kNone) {
      const float k = patch_.nodes[a].frameScale / std::max(anchorUnit, 1e-6f);
      to = {patch_.nodes[a].x + (t.centre.x - anchorWas.x) * k, patch_.nodes[a].y + (t.centre.y - anchorWas.y) * k};
    }
    placeAt(t.device, to);
  }
  sync();

  // ---- the room they need: a row's blocks slide ----
  LaneRect box = kNoRect;
  for (const doc::DeviceId d : tops) {
    const uint32_t n = patch_.nodeOf(d);
    if (n >= patch_.nodes.size()) continue;
    box = unite(box, rectOf(patch_.nodes[n]));
    level = patch_.nodes[n].capsule, band = patch_.nodes[n].band;
  }
  const bool laid = !patch_.nudged && level == kNone;  // IS.5: the layout has made the room
  if (aside || laid || box.x0 > box.x1 || band >= patch_.bands.size()) {
    (void)finish();
    (void)settleOverlaps();
    if (aside)
      ctx_.setStatus(tops.size() == 1 ? besideNote(ctx_, tops.front()) : "These blocks do not pass the sound on: they stand beside the path");
    return true;
  }
  const float unit = std::max(patch_.nodes[patch_.nodeOf(tops.front())].frameScale, 1e-6f), gap = metrics::kNodeGap * unit;
  std::vector<Sibling> all = siblings(band, level);
  for (Sibling& s : all)
    for (const auto& [device, by] : closing)
      if (patch_.nodes[s.node].device.value == device) s.dx = by * unit, s.run = true;
  auto shownAt = [](const Sibling& s) { return LaneRect{s.r.x0 + s.dx, s.r.y0, s.r.x1 + s.dx, s.r.y1}; };
  auto find = [&](doc::DeviceId d) -> Sibling* {  // the block of this level that is `d` or holds it
    const uint32_t n = d.valid() ? inLevel(patch_, patch_.nodeOf(d), level) : kNone;
    for (Sibling& s : all)
      if (s.node == n) return &s;
    return nullptr;
  };
  Sibling *left = find(source), *right = find(target);
  if (at.mixer.valid())  // before a mixer: after what fed it (the last of them)
    for (const Edge& g : patch_.edges)
      if (g.wire.valid() && inLevel(patch_, g.to, level) != kNone && among(patch_, g.to, {&ends.in, 1}))
        if (Sibling* s = find(g.from < patch_.nodes.size() ? patch_.nodes[g.from].device : doc::DeviceId{}); s != nullptr && (left == nullptr || s->r.x1 > left->r.x1))
          left = s;
  bool row = left != nullptr || right != nullptr;
  if (row && old != nullptr) {
    // Into a cable: exactly where they were dropped, unless that is on one of its ends (a short cable in a row).
    const bool onEnd = (left != nullptr && sameRow(shownAt(*left), box) && shownAt(*left).x1 > box.x0 && shownAt(*left).x0 < box.x1) ||
                       (right != nullptr && sameRow(shownAt(*right), box) && shownAt(*right).x1 > box.x0 && shownAt(*right).x0 < box.x1);
    const bool inRow = left == nullptr || right == nullptr || (sameRow(left->r, right->r) && shownAt(*left).x1 <= shownAt(*right).x0 + 1.0f);
    row = onEnd && inRow;
  }
  graph::Point2 to{box.x0, box.y0};
  const float w = box.x1 - box.x0, h = box.y1 - box.y0;
  if (row) {
    // Level with the block they go beside.
    const Sibling& level0 = left != nullptr ? *left : *right;
    to.y = std::max(0.5f * (level0.r.y0 + level0.r.y1) - 0.5f * h, level == kNone ? leastY(patch_, patch_.bands[band]) : -1e9f);
    LaneRect line = unite(level0.r, LaneRect{level0.r.x0, to.y, level0.r.x1, to.y + h});
    // The block across the gap: the cable's other end, or the row's next one on that side.
    if (right == nullptr && left != nullptr) {
      for (Sibling& s : all)
        if (&s != left && sameRow(s.r, line) && shownAt(s).x0 >= shownAt(*left).x1 - 1.0f && (right == nullptr || shownAt(s).x0 < shownAt(*right).x0)) right = &s;
    } else if (left == nullptr) {
      for (Sibling& s : all)
        if (&s != right && sameRow(s.r, line) && shownAt(s).x1 <= shownAt(*right).x0 + 1.0f && (left == nullptr || shownAt(s).x1 > shownAt(*left).x1)) left = &s;
    }
    const float space = left != nullptr && right != nullptr ? shownAt(*right).x0 - shownAt(*left).x1 : gap;
    const float beside = std::clamp(space, 0.5f * gap, 1.5f * gap);
    float lo = -1e30f;
    if (left != nullptr) lo = shownAt(*left).x1 + beside;
    else if (level == kNone) lo = walled(patch_) ? bandWall(patch_.bands[band]) : shownAt(*right).x0;
    else lo = patch_.nodes[level].circuit ? shownAt(*right).x0 : patch_.nodes[level].x + patch_.nodes[level].fitL;
    const float hi = right != nullptr ? shownAt(*right).x0 - beside - w : 1e30f;
    const float want = old != nullptr ? box.x0 : at.kind == SeriesPlace::Kind::Before && !at.mixer.valid() ? hi : lo;
    to.x = std::max(lo, std::min(want, hi));
    if (right != nullptr)
      if (const float need = to.x + w + beside - shownAt(*right).x0; need > 0.0f)
        moveRun(all, static_cast<size_t>(right - all.data()), line, need, gap);
  }
  // What hangs on the blocks that move (an LFO under one, a branch out of one), and on nothing else here, goes with them;
  // what feeds them along the path, or stands in their row, does not.
  if (std::any_of(all.begin(), all.end(), [](const Sibling& s) { return s.dx != 0.0f; })) {
    std::vector<float> with(all.size(), 0.0f);
    std::vector<uint8_t> state(all.size(), 0);  // 1: cabled to blocks that all move by `with`; 2: also to others
    auto index = [&](uint32_t n) {
      n = inLevel(patch_, n, level);
      for (size_t i = 0; i < all.size(); ++i)
        if (all[i].node == n) return static_cast<ptrdiff_t>(i);
      return static_cast<ptrdiff_t>(-1);
    };
    for (const Edge& g : patch_.edges) {
      const ptrdiff_t a = index(g.from), b = index(g.to);
      if (a == b) continue;
      for (const auto& [s, o] : {std::pair{a, b}, {b, a}}) {
        if (s < 0) continue;
        const size_t i = static_cast<size_t>(s);
        if (o < 0) {
          if (among(patch_, s == a ? g.to : g.from, tops)) state[i] = 2;
          continue;
        }
        const Sibling& other = all[static_cast<size_t>(o)];
        const bool inPath = g.kind != EdgeKind::Modulation && (s == a || sameRow(all[i].r, other.r));
        if (inPath) state[i] = 2;
        else if (state[i] == 0 && other.run) state[i] = 1, with[i] = other.dx;
        else if (!other.run || other.dx != with[i]) state[i] = 2;
      }
    }
    for (size_t i = 0; i < all.size(); ++i)
      if (!all[i].run && state[i] == 1) all[i].dx = with[i];
  }

  // ---- they glide there; what overlaps after it is pushed apart ----
  commitPlaces();
  std::vector<Push::Body> bodies;
  auto body = [&](uint32_t node, float tx, float ty) {
    if (std::fabs(tx) < 0.5f && std::fabs(ty) < 0.5f) return;
    const Node& n = patch_.nodes[node];
    Push::Body b;
    b.device = n.device;
    b.x = n.x, b.y = n.y, b.w = n.w, b.h = n.h;
    b.tx = tx, b.ty = ty;
    if (const doc::PatchNudge* e = nudges.find(n.device.value)) b.base = *e;
    b.unit = n.frameScale > 0.0f ? n.frameScale : 1.0f;
    bodies.push_back(b);
  };
  for (const Sibling& s : all) body(s.node, s.dx, 0.0f);
  for (const doc::DeviceId d : tops)
    if (const uint32_t n = patch_.nodeOf(d); n < patch_.nodes.size()) body(n, to.x - box.x0, to.y - box.y0);
  (void)finish();
  if (bodies.empty()) {
    (void)settleOverlaps();
    return true;
  }
  for (const doc::DeviceId d : tops) moved_.push_back(d.value);  // (they give way most to what they meet)
  rounds_.clear();
  glide(std::move(bodies), true);
  return true;
}

bool ProjectPatchView::wirePlaced(std::span<const doc::DeviceId> placed, const SeriesDrop& pointed, graph::Point2 at, PlaceStep& step) {
  sync();
  if (freeRack_ || placed.empty() || inSeries(placed)) return false;
  LaneRect box = kNoRect;
  for (const doc::DeviceId d : placed)
    if (const uint32_t n = patch_.nodeOf(d); n < patch_.nodes.size() && patch_.nodes[n].device == d) box = unite(box, rectOf(patch_.nodes[n]));
  if (box.x0 > box.x1) return false;
  // Where they were asked for: around `at` (the overlap rule may have put them beside a block there).
  const float dx = at.x - 0.5f * (box.x0 + box.x1), dy = at.y - 0.5f * (box.y0 + box.y1);
  // Nothing was lit before it: near is near `at`, whatever the size of the panel (a cable at its far corner is not).
  SeriesDrop d = pointed;
  const LaneRect about{std::max(box.x0 + dx, at.x - kPlacedReach), std::max(box.y0 + dy, at.y - kPlacedReach),
                       std::min(box.x1 + dx, at.x + kPlacedReach), std::min(box.y1 + dy, at.y + kPlacedReach)};
  if (!d.valid()) d = canvas_->nearPlace(about, at, placed);
  if (!d.valid() || !fitsInSeries(placed, d.at) || !placeInSeries(placed, d.at, dx, dy, &step)) return false;
  for (const doc::DeviceId id : placed) step.places.emplace_back(id.value, std::nullopt);
  return true;
}

}  // namespace pq::views::project_patch
