// IS.7b: see island_live.h.

#include "island_live.h"

#include <algorithm>
#include <optional>

namespace pq::views::project_patch {

using graph::Point2;

namespace {
uint32_t regionOfNode(const ProjectPatch& pp, uint32_t node) noexcept {  // an opened group's own; kNone: it is none
  for (auto r = static_cast<uint32_t>(pp.bands.size()); r < pp.regions.size(); ++r)
    if (pp.regions[r].node == node) return r;
  return kNone;
}
uint32_t around(const ProjectPatch& pp, uint32_t region) noexcept {
  if (region == pp.master || region >= pp.regions.size()) return kNone;
  return pp.regions[region].parent != kNone ? pp.regions[region].parent : region < pp.bands.size() ? pp.master : kNone;
}
}  // namespace

void LiveIslands::make(const ProjectPatch& pp, std::span<const uint8_t> blocks, std::span<const uint8_t> bands, Point2 by) {
  count_ = 0;
  blocks_ = blocks, bands_ = bands, by_ = by;
  regions_.clear();
  const auto from = [&](uint32_t region) {  // it and all around it
    for (uint32_t guard = 0; region < pp.islands.size() && guard < 64; region = around(pp, region), ++guard)
      if (std::find(regions_.begin(), regions_.end(), region) == regions_.end()) regions_.push_back(region);
  };
  for (uint32_t b = 0; b < pp.bands.size(); ++b)
    if (bandHeld(b) && (pp.regions[b].parent == kNone || !bandHeld(pp.regions[b].parent))) from(around(pp, b));
  for (uint32_t n = 0; n < pp.nodes.size(); ++n) {
    const Node& nd = pp.nodes[n];
    if (blockHeld(n) && nd.band < pp.bands.size() && !bandHeld(nd.band) && (nd.capsule == kNone || !blockHeld(nd.capsule)))
      from(nd.capsule == kNone ? nd.band : regionOfNode(pp, nd.capsule));
  }
  std::stable_sort(regions_.begin(), regions_.end(), [&](uint32_t a, uint32_t b) {  // from the inside out
    return b == pp.master ? a != pp.master : a != pp.master && pp.regions[a].depth > pp.regions[b].depth;
  });
  if (made_.size() < regions_.size()) made_.resize(regions_.size());
  if (carried_.size() < pp.islands.size()) carried_.resize(pp.islands.size());  // (none of them moves while one is built from them)
  carriedCount_ = 0;
  for (; count_ < regions_.size(); ++count_) {  // (outlineOf finds those made so far)
    const Island& was = pp.islands[regions_[count_]];
    Island& is = made_[count_];
    is.look = was.look, is.name = was.name, is.tag = was.tag, is.grow = was.grow, is.corner = was.corner;
    is.nameX = was.nameX, is.nameY = was.nameY, is.nameSize = was.nameSize, is.nameRoom = was.nameRoom;
    if (rowHeld(pp, regions_[count_])) is.nameX += by.x, is.nameY += by.y;  // IS.16: it goes with the row it stands over
    makeOne(pp, regions_[count_], is);
  }
}

const IslandOutline* LiveIslands::outlineOf(const ProjectPatch& pp, uint32_t region) {
  if (region >= pp.islands.size()) return nullptr;
  if (const Island* live = of(region)) return &live->outline;
  if (!(region < pp.bands.size() ? bandHeld(region) : blockHeld(pp.regions[region].node))) return &pp.islands[region].outline;
  IslandOutline& o = carried_[carriedCount_++];
  o = pp.islands[region].outline;
  o.translate(by_.x, by_.y);
  return &o;
}

void LiveIslands::makeOne(const ProjectPatch& pp, uint32_t region, Island& into) {
  const Region& at = pp.regions[region];
  const Band& b = pp.bands[at.band];
  // (a group in it that is opened is an island in it)
  const auto addBlock = [&](uint32_t n) {
    if (n >= pp.nodes.size()) return;
    if (pp.nodes[n].group && pp.nodes[n].groupOpen)
      if (const uint32_t r = regionOfNode(pp, n); r != kNone) return parts_.inside.push_back(outlineOf(pp, r));
    parts_.addMember(pp.nodes[n], byNode(n));
  };
  if (region < pp.bands.size() && (b.kind == doc::TrackKind::Group || b.kind == doc::TrackKind::Master)) {
    for (const uint32_t d : b.devices)
      if (pp.nodes[d].group && pp.nodes[d].groupOpen) addBlock(d);
    parts_.addAround(pp, region, [&](uint32_t c) { return outlineOf(pp, c); }, [&](uint32_t c) { return bandHeld(c) ? by_ : Point2{}; },
                     [&](uint32_t c) { return bandHeld(c) || rowHeld(pp, region) ? std::span<const Point2>{} : std::span<const Point2>(pp.islands[c].way); },
                     [&](uint32_t n) { return byNode(n); });
    parts_.build(into);
    return;
  }
  uint32_t holder = kNone;  // whose blocks it has: the opened group's, else the track's own
  if (region < pp.bands.size()) {
    for (const uint32_t n : {b.source, b.tuning, b.groove, b.audioIn, b.mixer}) addBlock(n);
    for (const uint32_t d : b.devices) addBlock(d);
    if (into.nameRoom.x1 > into.nameRoom.x0) parts_.members.push_back(into.nameRoom);
  } else {
    holder = at.node;
    for (const uint32_t n : pp.nodes[holder].members) addBlock(n);
    addBlock(pp.nodes[holder].strip);
  }
  const Node* frame = holder != kNone ? &pp.nodes[holder] : nullptr;
  std::optional<Point2> first, last;
  for (const Edge& e : pp.edges) {
    const Node &from = pp.nodes[e.from], &to = pp.nodes[e.to];
    if (from.band != at.band || to.band != at.band) continue;
    const Point2 a = byNode(e.from), c = byNode(e.to);
    Point2 s = outPortPoint(from, e.fromPort), t = inPortPoint(to, e.toPort);
    s.x += a.x, s.y += a.y, t.x += c.x, t.y += c.y;
    if (frame != nullptr && e.from == frame->groupIn && e.fromPort == 0 && (!first || t.x < first->x)) first = t;
    if (frame != nullptr && e.to == frame->groupOut && e.toPort == 0 && (!last || s.x > last->x)) last = s;
    if (from.capsule != holder || to.capsule != holder || !IslandParts::holds(from, to)) continue;
    const Port* port = e.toPort < to.inputs.size() ? &to.inputs[e.toPort] : nullptr;
    parts_.addCable(s, t, from.y + a.y + from.h, to.y + c.y + to.h, port == nullptr || !(port->param || port->anchored));
  }
  if (frame != nullptr)  // (it reaches out to its sockets at their height)
    for (const std::optional<Point2>& end : {first, last})
      if (const float row = frame->y + frame->pinTop; end && std::fabs(end->y - row) > 1.0f) parts_.cables.push_back({*end, {end->x, row}, 0.0f});
  if (parts_.members.empty() && parts_.inside.empty()) {
    into.outline = pp.islands[region].outline;
    parts_.cables.clear();
    return;
  }
  parts_.build(into);
}

}  // namespace pq::views::project_patch
