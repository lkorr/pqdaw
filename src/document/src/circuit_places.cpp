#include "pq/document/circuit_places.h"

#include <algorithm>
#include <cmath>

#include "pq/document/model.h"
#include "pq/document/store.h"

namespace pq::doc {

namespace {

template <class Places>
auto placeAt(Places& v, PlaceKey key) noexcept {
  return std::lower_bound(v.begin(), v.end(), key, [](const CircuitPlace& a, const PlaceKey& k) { return a.key < k; });
}
template <class Resets>
auto resetAt(Resets& v, uint32_t island) noexcept {
  return std::lower_bound(v.begin(), v.end(), island, [](const auto& a, uint32_t id) { return a.first < id; });
}

}  // namespace

const CircuitPlace* LayoutPlaces::find(PlaceKey key) const noexcept {
  const auto it = placeAt(places, key);
  return it != places.end() && it->key == key ? &*it : nullptr;
}

void LayoutPlaces::put(const CircuitPlace& p) {
  const auto it = placeAt(places, p.key);
  if (it != places.end() && it->key == p.key) *it = p;
  else places.insert(it, p);
}

void LayoutPlaces::erase(PlaceKey key) noexcept {
  const auto it = placeAt(places, key);
  if (it != places.end() && it->key == key) places.erase(it);
}

uint32_t LayoutPlaces::resetsOf(uint32_t island) const noexcept {
  const auto it = resetAt(resets, island);
  return it != resets.end() && it->first == island ? it->second : 0;
}

void LayoutPlaces::reset(uint32_t island) {
  const auto it = resetAt(resets, island);
  if (it != resets.end() && it->first == island) ++it->second;
  else resets.insert(it, {island, 1u});
}

bool CircuitPlaces::empty() const noexcept {
  return std::all_of(layouts.begin(), layouts.end(), [](const LayoutPlaces& l) { return l.empty(); });
}

// ---- PlaceIndex -----------------------------------------------------------------------------------------------------

PlaceIndex::PlaceIndex(const Project& p) {
  const uint32_t master = p.master ? p.master->id.value : 0;
  forEachTrack(p, [&](const Track& t, const Track* parent) {
    const bool plays = t.kind == TrackKind::Midi || t.kind == TrackKind::Audio;
    things_.push_back({t.id.value, parent != nullptr ? parent->id.value : master, false, !plays, plays});
    for (const DevicePtr& d : t.devices)
      if (!d->group.valid()) things_.push_back({d->id.value, t.id.value, true, false, false});
  });
  std::sort(things_.begin(), things_.end(), [](const Thing& a, const Thing& b) { return a.id < b.id; });
}

uint32_t PlaceIndex::parentOf(PlaceKey key) const noexcept {
  const auto it = std::lower_bound(things_.begin(), things_.end(), key.id, [](const Thing& a, uint32_t id) { return a.id < id; });
  if (it == things_.end() || it->id != key.id || it->block != (key.part == PlacePart::Block)) return 0;
  switch (key.part) {
    case PlacePart::Island:
    case PlacePart::Block: return it->parent;
    case PlacePart::Row: return it->sums ? it->id : 0;
    case PlacePart::Node: return it->plays ? it->id : 0;
    case PlacePart::Mixer: return it->id;
  }
  return 0;
}

// ---- What the view asks and says ------------------------------------------------------------------------------------

std::optional<CircuitSpot> circuitSpot(const Project& p, const ViewState& v, CircuitLayout l, PlaceKey key, uint32_t parent,
                                       uint32_t arrangement) noexcept {
  const LayoutPlaces* places = p.circuitPlaces ? &p.circuitPlaces->of(l) : nullptr;
  if (places != nullptr)
    if (const CircuitPlace* at = places->find(key);
        at != nullptr && at->parent == parent && (key.part != PlacePart::Row || at->band == rowBand(sideOfRow(at->band), arrangement)))
      return CircuitSpot{at->x, at->y, at->band, true};
  if (const LayoutPlaces* homes = v.circuitHomes ? &v.circuitHomes->of(l) : nullptr;
      homes != nullptr && homes->arrangement == arrangement && homes->shuffles == (places != nullptr ? places->shuffles : 0))
    if (const CircuitPlace* at = homes->find(key);
        at != nullptr && at->parent == parent && at->round == (places != nullptr ? places->resetsOf(parent) : 0))
      return CircuitSpot{at->x, at->y, at->band, false};
  return std::nullopt;
}

RowSide rowSide(const Project& p, CircuitLayout l, uint32_t track) noexcept {
  const CircuitPlace* at = p.circuitPlaces ? p.circuitPlaces->of(l).find({track, PlacePart::Row}) : nullptr;
  return at != nullptr ? sideOfRow(at->band) : RowSide::Right;
}

void keepCircuitHomes(ViewState& v, const Project& p, CircuitLayout l, std::span<const CircuitPlace> made, uint32_t arrangement) {
  if (made.empty()) return;
  auto next = v.circuitHomes ? std::make_shared<CircuitPlaces>(*v.circuitHomes) : std::make_shared<CircuitPlaces>();
  LayoutPlaces& homes = next->of(l);
  const uint32_t shuffles = p.circuitPlaces ? p.circuitPlaces->of(l).shuffles : 0;
  if (homes.arrangement != arrangement || homes.shuffles != shuffles) homes.places.clear();
  homes.arrangement = arrangement, homes.shuffles = shuffles;
  for (CircuitPlace h : made) {
    if (!(std::fabs(h.x) <= kMaxCircuitCoord && std::fabs(h.y) <= kMaxCircuitCoord)) continue;  // (NaN too: it could not be saved)
    h.x = std::round(h.x), h.y = std::round(h.y);
    h.round = p.circuitPlaces ? p.circuitPlaces->of(l).resetsOf(h.parent) : 0;
    homes.put(h);
  }
  v.circuitHomes = std::move(next);
}

// ---- Undo, copies ---------------------------------------------------------------------------------------------------

CircuitPlacesPtr homesAgain(const CircuitPlacesPtr& then, const CircuitPlacesPtr& now, const Project& p) {
  if (then == now || !now) return then;
  auto out = then ? std::make_shared<CircuitPlaces>(*then) : std::make_shared<CircuitPlaces>();
  const auto byKey = [](const CircuitPlace& a, const CircuitPlace& b) { return a.key < b.key; };
  for (size_t l = 0; l < kCircuitLayouts; ++l) {
    const LayoutPlaces& is = now->layouts[l];
    const LayoutPlaces* places = p.circuitPlaces ? &p.circuitPlaces->layouts[l] : nullptr;
    LayoutPlaces& to = out->layouts[l];
    if (is.places.empty() || is.shuffles != (places != nullptr ? places->shuffles : 0)) continue;  // (made after a shuffle that is undone)
    if (to.arrangement != is.arrangement || to.shuffles != is.shuffles) to.places.clear();
    to.arrangement = is.arrangement, to.shuffles = is.shuffles;
    std::vector<CircuitPlace>& v = to.places;
    const size_t had = v.size();
    for (const CircuitPlace& h : is.places)
      if (h.round == (places != nullptr ? places->resetsOf(h.parent) : 0) && !std::binary_search(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(had), h, byKey)) v.push_back(h);
    std::inplace_merge(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(had), v.end(), byKey);
  }
  return out;
}

std::vector<CircuitPlace> copiedPlaces(std::span<const CircuitPlace> places, const std::unordered_map<uint32_t, uint32_t>& ids) {
  std::vector<CircuitPlace> out;
  for (CircuitPlace c : places) {
    const auto id = ids.find(c.key.id), parent = ids.find(c.parent);
    if (id == ids.end() || parent == ids.end()) continue;
    c.key.id = id->second;
    c.parent = parent->second;
    c.round = 0;  // (a copy was never reset)
    out.push_back(c);
  }
  return out;
}

}  // namespace pq::doc
