#pragma once

// IS.3: what the project remembers of each track and block in the circuit view (doc::PatchNudge, by track or device id): the
// one way to it in this module (ProjectPatchView::saved(); the model reads it through Builder::nudgeEntry). View state: saved
// with the project, not undoable by itself. UI thread.
//
//   THE SAME IN EVERY LAYOUT: a size, pinned ports, folds, a lane's height, an opened group's slot, and the place of a block
//   INSIDE a device group (placeIn: from the group's corner, in its units). An entry is read with find, changed with at.
//   EACH LAYOUT'S OWN: where a track, its mixer, or a block that is in no group stands. Strips keep it in the same entry (dx,
//   dy: world units from where the arranger puts it; mixerPlaced). Only the functions under "a place" know that: the layouts
//   of doc::CircuitLayout, whose places are in the project (doc::circuitSpot, SetCircuitPlaces), answer there (IS.7). Until
//   then such a place is where the layout puts it: there is none here (`strips` false), and none is written.

#include <cmath>
#include <cstdint>
#include <iterator>
#include <optional>
#include <unordered_map>

#include "pq/document/store.h"
#include "pq/graph/types.h"

namespace pq::views::project_patch {

class SavedPlaces {
public:
  using Entries = std::unordered_map<uint32_t, doc::PatchNudge>;
  explicit SavedPlaces(Entries& entries, bool strips = true) noexcept : entries_(entries), strips_(strips) {}

  // ---- an entry
  bool empty() const noexcept { return entries_.empty(); }
  const doc::PatchNudge* find(uint32_t id) const noexcept {  // null: nothing is remembered
    const auto it = entries_.find(id);
    return it != entries_.end() ? &it->second : nullptr;
  }
  doc::PatchNudge& at(uint32_t id) { return entries_[id]; }  // made where there is none
  void tidy(uint32_t id) {                                   // after a change: an entry that says nothing goes
    if (const auto it = entries_.find(id); it != entries_.end() && it->second.empty()) entries_.erase(it);
  }
  void drop(uint32_t id) { entries_.erase(id); }
  std::optional<doc::PatchNudge> copy(uint32_t id) const {
    const doc::PatchNudge* n = find(id);
    return n != nullptr ? std::optional(*n) : std::nullopt;
  }
  void putBack(uint32_t id, const std::optional<doc::PatchNudge>& entry) {  // what copy() gave
    if (entry) entries_[id] = *entry;
    else entries_.erase(id);
  }

  // ---- a place
  graph::Point2 placeOf(uint32_t id) const noexcept {  // (0, 0): where the layout puts it
    const doc::PatchNudge* n = find(id);
    return n != nullptr && (strips_ || n->placeIn != 0) ? graph::Point2{n->dx, n->dy} : graph::Point2{0.0f, 0.0f};
  }
  // Moved by (dx, dy) world units; `unit`: how many of them one unit of its place is (ProjectPatchView::placeUnit).
  void move(uint32_t id, float dx, float dy, float unit) {
    if (strips_ || inGroup(id)) add(entries_[id], dx, dy, unit);
  }
  // The same of a block that is in no group now: a place in the one it was in is none.
  void moveTop(uint32_t id, float dx, float dy) {
    if (!strips_ && !inGroup(id)) return;
    doc::PatchNudge& n = entries_[id];
    if (n.placeIn != 0) n.placeIn = 0, n.byHand = false, n.dx = n.dy = 0.0f;
    if (strips_) add(n, dx, dy, 1.0f);
  }
  // At (x, y) in device group `group` (its units, from its corner): the app's doing.
  void putIn(uint32_t id, uint32_t group, float x, float y) {
    doc::PatchNudge& n = entries_[id];
    n.byHand = n.byHand && n.placeIn == group;
    n.placeIn = group;
    n.dx = x;
    n.dy = y;
  }
  // IS.8c: its place in its group is the user's from now on (doc::PatchNudge::byHand).
  void byHand(uint32_t id, bool on = true) {
    if (const auto it = entries_.find(id); it != entries_.end()) it->second.byHand = on && it->second.placeIn != 0;
  }
  // … group `group`'s slot is its layouter's again.
  void dropSlot(uint32_t group) {
    const auto it = entries_.find(group);
    if (it == entries_.end()) return;
    it->second.pinTop = it->second.slotW = it->second.slotH = 0.0f;
    if (it->second.empty()) entries_.erase(it);
  }
  // Where the layout puts it again (BR.H: in a group: its layouter); what else is remembered stays. False: nothing was.
  bool home(uint32_t id) {
    const auto it = entries_.find(id);
    if (it == entries_.end() || (!strips_ && it->second.placeIn == 0)) return false;
    it->second.placeIn = 0;
    it->second.byHand = false;
    it->second.dx = it->second.dy = 0.0f;
    if (it->second.empty()) entries_.erase(it);
    return true;
  }
  // TX.mixer-look: track `id`'s mixer at (x, y) from its band's top-left corner; back in the layout's place. False: it is.
  bool mixerPlaced(uint32_t id) const noexcept {
    const doc::PatchNudge* n = find(id);
    return strips_ && n != nullptr && n->mixerPlaced;
  }
  bool placeMixer(uint32_t id, float x, float y) {
    if (!strips_) return false;
    doc::PatchNudge& n = entries_[id];
    if (n.mixerPlaced && n.mixerX == x && n.mixerY == y) return false;
    n.mixerPlaced = true;
    n.mixerX = x;
    n.mixerY = y;
    return true;
  }
  bool unplaceMixer(uint32_t id) {
    const auto it = entries_.find(id);
    if (!strips_ || it == entries_.end() || !it->second.mixerPlaced) return false;
    it->second.mixerPlaced = false;
    it->second.mixerX = it->second.mixerY = 0.0f;
    if (it->second.empty()) entries_.erase(it);
    return true;
  }
  // Reset Layout: every place where the layout puts it, in groups and out of them. False: they all were.
  bool homeAll() {
    bool changed = false;
    for (auto it = entries_.begin(); it != entries_.end();) {
      if (!strips_ && it->second.placeIn == 0) {  // (what Strips remembers of it)
        ++it;
        continue;
      }
      if (it->second.dx != 0.0f || it->second.dy != 0.0f || it->second.mixerPlaced || it->second.placeIn != 0) changed = true;
      it->second.dx = it->second.dy = 0.0f;
      it->second.placeIn = 0;  // BR.H: a group's members where its layouter puts them
      it->second.byHand = false;
      if (it->second.pinTop != 0.0f) changed = true;
      it->second.pinTop = it->second.slotW = it->second.slotH = 0.0f;
      it->second.mixerPlaced = false;  // TX.mixer-look: back to the band's top right
      it->second.mixerX = it->second.mixerY = 0.0f;
      it = it->second.empty() ? entries_.erase(it) : std::next(it);
    }
    return changed;
  }
  static void add(doc::PatchNudge& n, float dx, float dy, float unit) {
    // A world move: in the block's group's units (BR.H: a member's place scales with its group); whole units at 1, else
    // hundredths (a place in a small group still lands where it was dropped).
    if (unit == 1.0f) {
      n.dx = std::round(n.dx + dx);
      n.dy = std::round(n.dy + dy);
      return;
    }
    n.dx = std::round((n.dx + dx / unit) * 100.0f) / 100.0f;
    n.dy = std::round((n.dy + dy / unit) * 100.0f) / 100.0f;
  }

private:
  bool inGroup(uint32_t id) const noexcept {
    const doc::PatchNudge* n = find(id);
    return n != nullptr && n->placeIn != 0;
  }
  Entries& entries_;
  bool strips_ = true;
};

}  // namespace pq::views::project_patch
