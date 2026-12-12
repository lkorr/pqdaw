#include "pq/document/region_groove.h"

#include <algorithm>

#include "pq/document/groove.h"

namespace pq::doc {

RegionWarps::RegionWarps(const Project& p) {
  const std::vector<GrooveRegion>& regs = p.timeline->grooveRegions;
  // Sections are stored sorted by (target, start): one contiguous run per track, already in time order.
  std::vector<WarpPiece> notes, automation;
  for (size_t i = 0; i < regs.size();) {
    size_t e = i;
    notes.clear();
    automation.clear();
    for (; e < regs.size() && regs[e].target == regs[i].target; ++e) {
      const GrooveRegion& r = regs[e];
      const WarpCycleId cycle = addGrooveCycle(pool_, r.groove);
      if (cycle == kIdentityCycle) continue;
      const WarpPiece w{cycle, r.range.start, r.range.end, r.range.start};
      notes.push_back(w);
      if (r.warpsAutomation) automation.push_back(w);
    }
    if (!notes.empty()) {
      TrackWarps w{regs[i].target.value, pool_.addWarp(notes), {}};
      if (automation.size() == notes.size()) w.automation = w.notes;
      else if (!automation.empty()) w.automation = pool_.addWarp(automation);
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

WarpRange RegionWarps::automation(TrackId t) const noexcept {
  const TrackWarps* w = find(t);
  return w != nullptr ? w->automation : WarpRange{};
}

TrackId laneWarpOwner(const Track& home, const AutomationLane& lane) noexcept {
  return isTrackParam(lane.param.kind) || isDeviceParamKind(lane.param.kind) ? home.id : TrackId{};
}

}  // namespace pq::doc
