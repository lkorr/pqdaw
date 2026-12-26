#include "pq/document/edit_circuit.h"

#include <algorithm>
#include <vector>

#include "edit_common.h"

namespace pq::doc::ops {

using namespace detail;

EditResult resetCircuitLayout(const Project& p, CircuitLayout layout, TrackId island) {
  if (static_cast<size_t>(layout) >= kCircuitLayouts) return invalid("no such circuit layout");
  const Track* root = island.valid() ? findTrackPtr(p, island) : p.master.get();
  if (root == nullptr) return notFound("track not found");
  const bool all = root->kind == TrackKind::Master;
  Edit e = makeEdit("Reset Layout");
  e.tracks.push_back(root->id);
  SetCircuitPlaces c;
  c.layout = layout;
  std::vector<uint32_t> inside;  // the tracks of the island
  const auto walk = [&](const auto& self, const Track& t) -> void {
    inside.push_back(t.id.value);
    if (t.kind == TrackKind::Group || t.kind == TrackKind::Master) c.afresh.push_back(t.id);
    for (const TrackPtr& child : t.children) self(self, *child);
  };
  if (all) forEachTrack(p, [&](const Track& t, const Track* parent) { if (parent == nullptr) walk(walk, t); });
  else walk(walk, *root);
  std::sort(inside.begin(), inside.end());
  if (p.circuitPlaces)
    for (const CircuitPlace& at : p.circuitPlaces->of(layout).places)
      if (std::binary_search(inside.begin(), inside.end(), at.key.part == PlacePart::Block ? at.parent : at.key.id))
        c.places.push_back({at.key, at.key.part == PlacePart::Row && sideOfRow(at.band) != RowSide::Right ? std::optional(SetCircuitPlaces::At{0.0f, 0.0f, rowBand(sideOfRow(at.band))}) : std::nullopt});
  if (!c.places.empty() || !c.afresh.empty()) batchOf(e).commands.push_back(std::move(c));
  return e;
}

EditResult shuffleCircuitLayout(const Project& p, CircuitLayout layout) {
  if (static_cast<size_t>(layout) >= kCircuitLayouts) return invalid("no such circuit layout");
  Edit e = makeEdit("Shuffle Layout");
  if (p.master) e.tracks.push_back(p.master->id);
  SetCircuitPlaces c;
  c.layout = layout;
  c.shuffle = true;
  batchOf(e).commands.push_back(std::move(c));
  return e;
}

EditResult setRowSide(const Project& p, CircuitLayout layout, TrackId track, RowSide side) {
  if (static_cast<size_t>(layout) >= kCircuitLayouts || side > RowSide::Top) return invalid("no such place in the circuit");
  const Track* t = findTrackPtr(p, track);
  if (t == nullptr || (t->kind != TrackKind::Group && t->kind != TrackKind::Master)) return notFound("only a group and the master have a row of their own");
  Edit e = makeEdit("Mixer Side");
  e.tracks.push_back(track);
  SetCircuitPlaces c;
  c.layout = layout;
  c.places.push_back({{track.value, PlacePart::Row}, side == RowSide::Right ? std::nullopt : std::optional(SetCircuitPlaces::At{0.0f, 0.0f, rowBand(side)})});
  batchOf(e).commands.push_back(std::move(c));
  return e;
}

Edit withPlaces(Edit e, SetCircuitPlaces places) {
  if (!places.places.empty()) batchOf(e).commands.push_back(std::move(places));
  return e;
}

}  // namespace pq::doc::ops
