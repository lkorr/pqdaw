// BR22.B (ticket 2026-12-21_22-04-16 "the group is wayyyy to big … compact and also workable/legible group"): what Ctrl+G
// does to the places of the blocks it groups — packed, left-to-right order and rough rows kept (packBlocks) — and what an
// undo or redo of it does to them (places are view state: the document's history does not hold them).
#include <algorithm>
#include <cmath>
#include <numeric>
#include <span>
#include <utility>
#include <vector>

#include "internal.h"
#include "pq/document/edit_devices.h"
#include "pq/views/project_patch/project_patch_view.h"

namespace pq::views::project_patch {

std::vector<graph::Point2> packBlocks(std::span<const LaneRect> blocks, std::span<const std::pair<uint32_t, uint32_t>> cables,
                                      float scale) {
  const float kWired = metrics::kNodeGap * scale, kBeside = 24.0f * scale, kUnder = std::max(20.0f, 24.0f * scale);  // (kWired, kUnder: a cable fits)
  const size_t n = blocks.size();
  std::vector<graph::Point2> out(n);
  std::vector<uint32_t> order(n);
  auto wired = [&](uint32_t a, uint32_t b) {
    return std::any_of(cables.begin(), cables.end(), [&](const auto& c) { return (c.first == a && c.second == b) || (c.first == b && c.second == a); });
  };
  // The rough rows, top to bottom: a block starts a new one when it lies wholly under the row so far (its mean bottom).
  std::vector<uint32_t> row(n, 0);
  std::iota(order.begin(), order.end(), 0u);
  std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return blocks[a].y0 < blocks[b].y0; });
  uint32_t rows = 0;
  float bottoms = 0.0f, count = 0.0f;
  for (const uint32_t i : order) {
    if (count > 0.0f && blocks[i].y0 >= bottoms / count) ++rows, bottoms = count = 0.0f;
    row[i] = rows;
    bottoms += blocks[i].y1, count += 1.0f;
  }
  // Across: each block as far left as what was left of it allows — right of one in its row or cabled to it, else not left
  // of one it was right of.
  std::iota(order.begin(), order.end(), 0u);
  std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return blocks[a].x0 < blocks[b].x0; });
  for (size_t i = 0; i < n; ++i) {
    const LaneRect& r = blocks[order[i]];
    float x = 0.0f;
    for (size_t j = 0; j < i; ++j) {
      const LaneRect& q = blocks[order[j]];
      const bool cable = wired(order[i], order[j]);
      const bool after = row[order[i]] == row[order[j]] || (cable && r.x0 >= q.x1);
      x = std::max(x, after ? out[order[j]].x + (q.x1 - q.x0) + (cable ? kWired : kBeside) : out[order[j]].x);
    }
    out[order[i]].x = x;
  }
  // Down: the rows under each other, a row's blocks level (their tops, so their main ports nearly).
  float y = 0.0f;
  for (uint32_t k = 0; k <= rows; ++k) {
    float h = 0.0f;
    for (size_t i = 0; i < n; ++i)
      if (row[i] == k) out[i].y = y, h = std::max(h, blocks[i].y1 - blocks[i].y0);
    y += h + kUnder;
  }
  return out;
}

bool ProjectPatchView::groupDevices(std::span<const doc::DeviceId> devices) {
  const doc::DeviceLibrary* lib = ctx_.deviceLibrary();
  if (lib == nullptr) {
    ctx_.setStatus("Group: no device library");
    return false;
  }
  sync();
  // The blocks as shown, in their own group's units (Node::frameScale), and the cables among them.
  std::vector<uint32_t> at, ids;  // their nodes and devices
  bool shownAll = true;
  for (const doc::DeviceId d : devices) {
    const uint32_t n = patch_.nodeOf(d);
    if (n == kNone || patch_.nodes[n].device != d || patch_.nodes[n].folded) shownAll = false;
    else if (std::find(at.begin(), at.end(), n) == at.end()) at.push_back(n), ids.push_back(d.value);
  }
  std::vector<LaneRect> rects;
  std::vector<std::pair<uint32_t, uint32_t>> cables;
  graph::Point2 corner{1e30f, 1e30f};
  float scale = 0.0f;  // the blocks' mean scale: the gaps' (small blocks, small gaps)
  if (shownAll) {
    for (const uint32_t n : at) {
      const Node& nd = patch_.nodes[n];
      const float k = nd.frameScale > 0.0f ? nd.frameScale : 1.0f;
      rects.push_back({nd.x / k, nd.y / k, (nd.x + nd.w) / k, (nd.y + nd.h) / k});
      scale += nd.group && nd.groupOpen ? 1.0f : nd.scale / k;
      corner.x = std::min(corner.x, nd.x), corner.y = std::min(corner.y, nd.y);
    }
    auto picked = [&](uint32_t n) {  // the picked block `n` is or sits in
      for (uint32_t guard = 0; n < patch_.nodes.size() && guard < 32; n = patch_.nodes[n].capsule, ++guard)
        if (const auto it = std::find(at.begin(), at.end(), n); it != at.end()) return static_cast<uint32_t>(it - at.begin());
      return kNone;
    };
    for (const Edge& e : patch_.edges)
      if (const uint32_t a = picked(e.from), b = picked(e.to); a != kNone && b != kNone && a != b) cables.emplace_back(a, b);
  }
  doc::ops::EditResult e = doc::ops::groupInCircuit(ctx_.doc(), ctx_.store().ids(), *lib, devices);
  if (!e) {
    ctx_.setStatus(e.error().message);
    return false;
  }
  const doc::DeviceId g = e->devices.empty() ? doc::DeviceId{} : e->devices.front();
  commitPlaces();  // BR.H: the places shown are the ones to go back to
  auto& nudges = ctx_.store().view().patchNudges;
  PlaceStep step;
  step.before = ctx_.doc();
  auto stored = [&](uint32_t id) -> std::optional<doc::PatchNudge> {
    const auto it = nudges.find(id);
    return it != nudges.end() ? std::optional(it->second) : std::nullopt;
  };
  if (const doc::Track* t = devices.empty() ? nullptr : ctx_.findDevice(devices.front()).track)
    for (const doc::DevicePtr& d : t->devices) step.places.emplace_back(d->id.value, stored(d->id.value));
  step.places.emplace_back(g.value, std::nullopt);
  const std::vector<Place> before = places();
  settleHeld_ = true;
  if (!apply(e, "Group")) {
    settleHeld_ = false;
    return false;
  }
  step.after = ctx_.doc();
  (void)keepPlaces(before);  // the blocks that stay outside stay where they are
  const uint32_t gn = patch_.nodeOf(g);
  if (shownAll && gn != kNone && patch_.nodes[gn].device == g && patch_.nodes[gn].groupOpen) {
    commitPlaces();
    const std::vector<graph::Point2> packed = packBlocks(rects, cables, std::clamp(scale / static_cast<float>(ids.size()), 0.4f, 1.0f));
    for (size_t i = 0; i < ids.size(); ++i) {
      doc::PatchNudge& nu = nudges[ids[i]];
      nu.placeIn = g.value;
      nu.dx = metrics::kCapsulePad + packed[i].x;
      nu.dy = metrics::kCapsuleTitle + metrics::kCapsulePad + packed[i].y;
    }
    relayout();
    // BR22.C: until its frame has its place it may lie past the band's left edge, and the layout holds the whole band
    // right for it (holdWall): a shift of this layout only — stored, it moved the other blocks for good at every Ctrl+G.
    float held = 0.0f;
    for (const ModelCache::Placed& pl : pendingPlaces_)
      if (pl.wall && pl.device == g.value) held = pl.x;
    if (held > 0.0f) std::erase_if(pendingPlaces_, [](const ModelCache::Placed& pl) { return pl.wall; });
    // Its frame where the blocks were: what it holds starts at their top-left corner, inside its band.
    const uint32_t now = patch_.nodeOf(g);
    if (now != kNone) {
      const Node& nd = patch_.nodes[now];
      graph::Point2 to{corner.x - nd.fitL, corner.y - nd.fitT};
      if (!patch_.scoped && nd.band < patch_.bands.size() && nd.capsule == kNone)
        to = {std::max(to.x, bandWall(patch_.bands[nd.band])), std::max(to.y, patch_.bands[nd.band].y + metrics::kTitle)};
      (void)holdFrame(g, {to.x + held, to.y});
      moved_.push_back(g.value);  // (it gives way most to what it meets)
    }
  }
  settleHeld_ = false;
  (void)settleOverlaps();
  std::erase_if(placeSteps_, [](const PlaceStep& s) { return s.before.expired() || s.after.expired(); });
  placeSteps_.push_back(std::move(step));
  notePlaceSteps();
  canvas_->clearSelection();
  selectGroup(g);
  ctx_.setStatus("Grouped: Ctrl+Shift+G ungroups");
  return true;
}

void ProjectPatchView::restorePlaces(const doc::StoreEvent& e) {
  if (e.kind != doc::StoreEventKind::Undo && e.kind != doc::StoreEventKind::Redo) return;
  const bool undo = e.kind == doc::StoreEventKind::Undo;
  for (PlaceStep& s : placeSteps_) {
    if (s.before.lock() != (undo ? e.after : e.before) || s.after.lock() != (undo ? e.before : e.after)) continue;
    auto& nudges = ctx_.store().view().patchNudges;
    const bool known = s.shownIn.lock() == e.before;
    for (auto& [id, place] : s.places) {  // swapped: the other direction finds the places there are now
      const auto it = nudges.find(id);
      std::optional<doc::PatchNudge> now = it != nudges.end() ? std::optional(it->second) : std::nullopt;
      if (known)
        if (const auto was = std::find_if(s.shown.begin(), s.shown.end(), [i = id](const auto& p) { return p.first == i; }); was != s.shown.end())
          now = was->second;
      if (place) nudges[id] = *place;
      else nudges.erase(id);
      place = std::move(now);
      restored_.push_back(id);
    }
    pendingPlaces_.clear();
    ctx_.viewStateChanged();
    return;
  }
}

void ProjectPatchView::notePlaceSteps() {
  if (placeSteps_.empty()) return;
  const doc::Snapshot& now = ctx_.doc();
  const auto& nudges = ctx_.store().view().patchNudges;
  for (PlaceStep& s : placeSteps_) {
    if (s.before.lock() != now && s.after.lock() != now) continue;
    s.shown.clear();
    for (const auto& [id, place] : s.places) {
      const auto it = nudges.find(id);
      s.shown.emplace_back(id, it != nudges.end() ? std::optional(it->second) : std::nullopt);
    }
    s.shownIn = now;
  }
}

void ProjectPatchView::movedByHand(uint32_t entity) {
  if (placeSteps_.empty()) return;
  if (const doc::Device* d = ctx_.findDevice(doc::DeviceId{entity}).device; d != nullptr && d->group.valid()) return;  // (a member: back to where it was)
  for (PlaceStep& s : placeSteps_) std::erase_if(s.places, [&](const auto& p) { return p.first == entity; });
}

}  // namespace pq::views::project_patch
