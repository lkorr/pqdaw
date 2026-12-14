#include "pq/document/region_groove.h"

#include <algorithm>

#include "pq/document/groove.h"

namespace pq::doc {

RegionWarps::RegionWarps(const Project& p) {
  const std::vector<GrooveRegion>& regs = p.timeline->grooveRegions;
  // Sections are stored sorted by (target, start): one contiguous run per track, already in time order.
  std::vector<WarpPiece> notes, automation, bar, beat;
  for (size_t i = 0; i < regs.size();) {
    size_t e = i;
    notes.clear();
    automation.clear();
    bar.clear();
    beat.clear();
    bool layered = false;  // some section warps both layers (else each layer alone is `notes` where it warps)
    for (; e < regs.size() && regs[e].target == regs[i].target; ++e) {
      const GrooveRegion& r = regs[e];
      const WarpCycleId a = addGrooveCycle(pool_, r.groove, WarpFollow::Bar);
      const WarpCycleId b = addGrooveCycle(pool_, r.groove, WarpFollow::Beat);
      const bool two = a != kIdentityCycle && b != kIdentityCycle;
      layered |= two;
      // (one layer at identity: Both is the other one's table)
      const WarpCycleId both = two ? addGrooveCycle(pool_, r.groove, WarpFollow::Both) : a != kIdentityCycle ? a : b;
      if (a != kIdentityCycle) bar.push_back({a, r.range.start, r.range.end, r.range.start});
      if (b != kIdentityCycle) beat.push_back({b, r.range.start, r.range.end, r.range.start});
      if (both == kIdentityCycle) continue;
      const WarpPiece w{both, r.range.start, r.range.end, r.range.start};
      notes.push_back(w);
      if (r.warpsAutomation) automation.push_back(w);
    }
    if (!notes.empty()) {
      TrackWarps w{regs[i].target.value, pool_.addWarp(notes), {}, {}, {}};
      if (automation.size() == notes.size()) w.automation = w.notes;
      else if (!automation.empty()) w.automation = pool_.addWarp(automation);
      // (without a section warping both layers, a layer's pieces are the notes' pieces where it warps)
      w.notesBar = !layered && bar.size() == notes.size() ? w.notes : bar.empty() ? WarpRange{} : pool_.addWarp(bar);
      w.notesBeat = !layered && beat.size() == notes.size() ? w.notes : beat.empty() ? WarpRange{} : pool_.addWarp(beat);
      tracks_.push_back(w);
    }
    i = e;
  }
  std::sort(tracks_.begin(), tracks_.end(), [](const TrackWarps& a, const TrackWarps& b) { return a.track < b.track; });
}

const RegionWarps::TrackWarps* RegionWarps::find(TrackId t) const noexcept {
  const auto it = std::lower_bound(tracks_.begin(), tracks_.end(), t.value,
                                   [](const TrackWarps& x, uint32_t v) { return x.track < v; });
  return it != tracks_.end() && it->track == t.value ? &*it : nullptr;
}

WarpRange RegionWarps::notes(TrackId t) const noexcept {
  const TrackWarps* w = find(t);
  return w != nullptr ? w->notes : WarpRange{};
}

WarpRange RegionWarps::notes(TrackId t, WarpFollow follow) const noexcept {
  const TrackWarps* w = find(t);
  if (w == nullptr) return {};
  return follow == WarpFollow::Bar ? w->notesBar : follow == WarpFollow::Beat ? w->notesBeat : w->notes;
}

WarpRange RegionWarps::automation(TrackId t) const noexcept {
  const TrackWarps* w = find(t);
  return w != nullptr ? w->automation : WarpRange{};
}

TrackId laneWarpOwner(const Track& home, const AutomationLane& lane) noexcept {
  return isTrackParam(lane.param.kind) || isDeviceParamKind(lane.param.kind) ? home.id : TrackId{};
}

}  // namespace pq::doc
