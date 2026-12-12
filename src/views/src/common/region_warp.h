#pragma once

// GR.8: the region warp R of ONE track (song ticks → song ticks) for the editors' display — the piano roll composes it
// after the clip's groove for the clip's first pass (RollState::displayFwd). The warp itself is GR.6's compile
// (doc::RegionWarps: nearest target per time range — the track, its enclosing groups, the song); this is only a cache
// that recompiles when an input can have changed: the project's region list or the track's chain of enclosing groups.
// A document change elsewhere (a note drag frame) costs one comparison of the region list (a handful) and of the chain.
// Private to pq_views; UI thread only.

#include <vector>

#include "pq/core/time_warp.h"
#include "pq/document/model.h"
#include "pq/document/region_groove.h"

namespace pq::views {

class TrackRegionWarp {
public:
  TrackRegionWarp() = default;
  TrackRegionWarp(const TrackRegionWarp&) = delete;
  TrackRegionWarp& operator=(const TrackRegionWarp&) = delete;

  // The warp of `track` in `p` (an invalid track: identity). True when it may have changed (recompiled).
  bool update(const doc::Project& p, doc::TrackId track);
  void clear();
  const TimeWarp& warp() const noexcept { return warp_; }
  bool identity() const noexcept { return warp_.identity(); }

private:
  std::vector<doc::GrooveRegion> regions_;
  std::vector<doc::TrackId> chain_;  // the track, then its enclosing groups outward
  doc::RegionWarps compiled_;
  TimeWarp warp_;
};

}  // namespace pq::views
