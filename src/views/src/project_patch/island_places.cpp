// IS.7b: places by hand in a layout that has the rest itself (Islands: ProjectPatch::nudged off): what a drag on its own ground, the
// menus and an undo do. The places are the document's (doc::SetCircuitPlaces: one undo step each, nothing compiles); where something
// stands then is the layout's (arrange_islands.cpp placeHands, island_arrange.h HomeBy::User). UI thread.
#include <algorithm>
#include <cmath>
#include <optional>
#include <string>

#include "internal.h"
#include "island_parts.h"
#include "saved_places.h"
#include "pq/document/edit_circuit.h"
#include "pq/document/edit_tracks.h"
#include "pq/views/project_patch/project_patch_view.h"

namespace pq::views::project_patch {

using graph::Point2;
using One = doc::SetCircuitPlaces::One;
using At = doc::SetCircuitPlaces::At;

namespace {

// Block `d` standing on its track's own island (not in a group), or kNone.
uint32_t topNode(const ProjectPatch& pp, doc::DeviceId d) noexcept {
  const uint32_t n = d.valid() ? pp.nodeOf(d) : kNone;
  return n < pp.nodes.size() && pp.nodes[n].device == d && pp.nodes[n].capsule == kNone && !pp.nodes[n].folded && pp.nodes[n].band < pp.bands.size() ? n : kNone;
}
One blockAt(doc::DeviceId d, float x, float y) { return {{d.value, doc::PlacePart::Block}, At{x, y}}; }
Point2 originOf(const ProjectPatch& pp, uint32_t band) noexcept {  // of a group's island (none: the song's)
  if (band >= pp.islands.size()) band = pp.master;
  return band < pp.islands.size() ? Point2{pp.islands[band].x, pp.islands[band].y} : Point2{0.0f, 0.0f};
}

// What islands put somewhere in island `in` keep off: the others in it, its own row. What the user lets go somewhere gives way
// itself, the short way; nothing else moves for it.
constexpr float kIslandNear = 8.0f, kIslandGap = 28.0f;
Point2 roomFor(const ProjectPatch& pp, std::span<const doc::TrackId> tracks, uint32_t in, Point2 by) {
  if (in >= pp.bands.size()) in = pp.master;
  const auto ours = [&](uint32_t b) { return std::find(tracks.begin(), tracks.end(), pp.bands[b].track) != tracks.end(); };
  const auto around = [&](uint32_t b) { return b == pp.master ? kNone : pp.regions[b].parent != kNone ? pp.regions[b].parent : pp.master; };
  const auto has = [&](uint32_t b) {  // one of them is in it, however deep
    for (uint32_t t = 0; t < pp.bands.size(); ++t)
      for (uint32_t u = ours(t) ? around(t) : kNone, guard = 0; u != kNone && guard < 64; u = around(u), ++guard)
        if (u == b) return true;
    return false;
  };
  constexpr IslandRect kNothing{1e30f, 1e30f, -1e30f, -1e30f, 0.0f};
  const auto unite = [](IslandRect& r, const IslandRect& o, float m) {
    if (o.x1 > o.x0) r.x0 = std::min(r.x0, o.x0 - m), r.y0 = std::min(r.y0, o.y0 - m), r.x1 = std::max(r.x1, o.x1 + m), r.y1 = std::max(r.y1, o.y1 + m);
  };
  const auto rowOf = [&](uint32_t b) {
    IslandRect r = kNothing;
    for (const Node& n : pp.nodes)
      if (n.band == b && n.capsule == kNone && !n.folded) unite(r, {n.x, n.y, n.x + n.w, n.y + n.h, 0.0f}, 0.0f);
    return r;
  };
  // An island; one they leave as it will be without them (about: its outermost line that far round its row and the islands in it).
  const auto boxOf = [&](auto&& self, uint32_t b) -> IslandRect {
    if (!has(b)) return pp.islands[b].outline.outerBounds;
    const IslandShape s = grown(shapeOf(pp.islands[b].look), pp.islands[b].grow);
    const float far = std::max({s.outer[0], s.outer[1], s.outer[2], s.distance});
    IslandRect r = kNothing;
    unite(r, rowOf(b), far);
    for (uint32_t c = 0; c < pp.bands.size() && c < pp.islands.size(); ++c)
      if (around(c) == b && !ours(c)) unite(r, self(self, c), far - 0.5f * s.distance);
    return r;
  };
  std::vector<IslandRect> held, there{rowOf(in)};
  for (uint32_t b = 0; b < pp.bands.size() && b < pp.islands.size(); ++b) {
    if (const IslandRect& o = pp.islands[b].outline.outerBounds; ours(b)) held.push_back({o.x0 + by.x, o.y0 + by.y, o.x1 + by.x, o.y1 + by.y, 0.0f});
    else if (around(b) == in) there.push_back(boxOf(boxOf, b));
  }
  std::erase_if(there, [](const IslandRect& r) { return !(r.x1 > r.x0); });
  const Point2 off = wayOff(held, there, kIslandNear, kIslandGap);
  return {by.x + off.x, by.y + off.y};
}

}  // namespace

bool ProjectPatchView::placedByHand(doc::PlaceKey key) const noexcept {
  const doc::Snapshot& p = ctx_.doc();
  return p && layout_ && p->circuitPlaces && p->circuitPlaces->of(*layout_).find(key) != nullptr;
}

void ProjectPatchView::moveByHand(std::span<const doc::DeviceId> devices, float dx, float dy) {
  sync();
  if (patch_.nudged || !layout_) return;
  std::vector<uint32_t> inside;
  doc::SetCircuitPlaces c;
  c.layout = *layout_;
  for (const doc::DeviceId d : devices) {
    if (const uint32_t n = topNode(patch_, d); n != kNone) {
      const Point2 row = rowStart(patch_, patch_.nodes[n].band);
      c.places.push_back(blockAt(d, patch_.nodes[n].x + dx - row.x, patch_.nodes[n].y + dy - row.y));
    } else {
      inside.push_back(d.value);
    }
  }
  if (!c.places.empty()) (void)dispatchSteps(c.places.size() > 1 ? "Move Devices" : "Move Device", {doc::Command(std::move(c))});
  if (!inside.empty()) nudge(inside, dx, dy);
  sync();
}

bool ProjectPatchView::moveMixer(doc::TrackId track, float dx, float dy) {
  sync();
  const uint32_t b = patch_.bandOf(track);
  if (patch_.nudged || !layout_ || b >= patch_.bands.size() || patch_.bands[b].mixer == kNone) return false;
  const Node& n = patch_.nodes[patch_.bands[b].mixer];
  const Point2 row = rowStart(patch_, b);
  doc::SetCircuitPlaces c;
  c.layout = *layout_;
  c.places.push_back({{track.value, doc::PlacePart::Mixer}, At{n.x + dx - row.x, n.y + dy - row.y}});
  const bool done = dispatchSteps("Move Mixer", {doc::Command(std::move(c))});
  sync();
  return done;
}

bool ProjectPatchView::moveIslands(std::span<const doc::TrackId> tracks, float dx, float dy) {
  sync();
  if (patch_.nudged || !layout_) return false;
  if (tracks.empty() || patch_.bandOf(tracks.front()) >= patch_.regions.size()) return false;
  const uint32_t in = patch_.regions[patch_.bandOf(tracks.front())].parent;  // (all of them are in there)
  const Point2 from = originOf(patch_, in), by = roomFor(patch_, tracks, in, {dx, dy});
  if (dropping_ && dropping_->here) dropping_->by = by;  // (what stands stays where it is on the screen)
  doc::SetCircuitPlaces c;
  c.layout = *layout_;
  for (const doc::TrackId t : tracks)
    if (const uint32_t b = patch_.bandOf(t); b < patch_.islands.size() && b != patch_.master) {
      const Point2 at = originOf(patch_, b);
      c.places.push_back({{t.value, doc::PlacePart::Island}, At{at.x + by.x - from.x, at.y + by.y - from.y}});
    }
  if (c.places.empty()) return false;
  const bool done = dispatchSteps(c.places.size() > 1 ? "Move Tracks" : "Move Track", {doc::Command(std::move(c))});
  sync();
  return done;
}

bool ProjectPatchView::moveTracksTo(std::span<const doc::TrackId> tracks, doc::TrackId group, doc::TrackId before, std::optional<Point2> by) {
  sync();
  const char* what = tracks.size() > 1 ? "Move Tracks" : "Move Track";
  doc::ops::EditResult e = doc::ops::moveTracks(*ctx_.doc(), tracks, group, before);
  if (e && layout_) {
    doc::SetCircuitPlaces c;
    c.layout = *layout_;
    const uint32_t into = group.valid() ? patch_.bandOf(group) : kNone;
    const Point2 in = originOf(patch_, into);
    if (by) *by = roomFor(patch_, tracks, into, *by);
    for (const doc::TrackId t : tracks) {
      const doc::PlaceKey key{t.value, doc::PlacePart::Island};
      const uint32_t b = patch_.bandOf(t);
      if (by && b < patch_.islands.size()) {
        const Point2 at = originOf(patch_, b);
        c.places.push_back({key, At{at.x + by->x - in.x, at.y + by->y - in.y}});
      } else if (placedByHand(key)) {
        c.places.push_back({key, std::nullopt});
      }
    }
    *e = doc::ops::withPlaces(std::move(*e), std::move(c));
  }
  return apply(e, what);
}

bool ProjectPatchView::putAt(std::span<const doc::DeviceId> devices, std::span<const Point2> middles, Point2 from) {
  sync();
  if (patch_.nudged || !layout_) return false;
  doc::SetCircuitPlaces c;
  c.layout = *layout_;
  for (size_t i = 0; i < devices.size() && i < middles.size(); ++i)
    if (const uint32_t n = topNode(patch_, devices[i]); n != kNone)
      c.places.push_back(blockAt(devices[i], middles[i].x - 0.5f * patch_.nodes[n].w - from.x, middles[i].y - 0.5f * patch_.nodes[n].h - from.y));
  return !c.places.empty() && dispatchSteps("Move Device", {doc::Command(std::move(c))});
}

doc::ops::Edit ProjectPatchView::withoutPlaces(doc::ops::Edit e, std::span<const doc::DeviceId> devices) const {
  if (patch_.nudged || !layout_) return e;
  doc::SetCircuitPlaces c;
  c.layout = *layout_;
  for (const doc::DeviceId d : devices)
    if (const doc::PlaceKey key{d.value, doc::PlacePart::Block}; placedByHand(key)) c.places.push_back({key, std::nullopt});
  return doc::ops::withPlaces(std::move(e), std::move(c));
}

void ProjectPatchView::resetIsland(doc::TrackId track) {
  if (!wholeSong()) return;
  (void)apply(doc::ops::resetCircuitLayout(*ctx_.doc(), *layout_, track), "Reset Layout");
  sync();
}

// ---- the picture at an undo --------------------------------------------------------------------------------------------

bool ProjectPatchView::viewIsOurs() const noexcept {
  return viewAnim_.active || framedNow() || (ownView_ && *ownView_ == canvas_->view());
}

void ProjectPatchView::frameAgain(const doc::Snapshot& now) {
  std::erase_if(framedAt_, [](const FramedAt& f) { return f.doc.expired(); });
  const auto at = std::find_if(framedAt_.rbegin(), framedAt_.rend(), [&](const FramedAt& f) { return f.doc.lock() == now; });
  if (at == framedAt_.rend() || framedNow() || (viewAnim_.active && animTarget_.on)) return;
  const FramedAt f = *at;
  if (std::vector<Level> to = f.framed.level ? pathTo(*f.framed.level) : f.levels; !to.empty()) (void)go(f.framed, std::move(to), true);
}

}  // namespace pq::views::project_patch
