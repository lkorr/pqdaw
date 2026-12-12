#pragma once

// GR.8 / GR.12: the groove warp R of ONE track (song ticks → song ticks) for the editors' display — the piano roll
// draws the clip's first pass through it (RollState::displayFwd). The warp itself is GR.6's compile (doc::RegionWarps:
// the track's own sections); this is only a cache that recompiles when the project's section list or the track changes.
// A document change elsewhere (a note drag frame) costs one comparison of the section list (a handful).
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
  doc::TrackId track_;
  doc::RegionWarps compiled_;
  TimeWarp warp_;
};

}  // namespace pq::views
