#pragma once

// GR.8: the region warp R of ONE track (song ticks → song ticks) for the editors' display — the piano roll composes it
// after the clip's groove for the clip's first pass (RollState::displayFwd). Rule (docs/plans/GR.md "Two homes", GR.6's
// "nearest target, per time range"): the levels of a track are its own regions, then those of each enclosing group from
// the nearest out, then the song's; at a song tick the NEAREST level with a region covering it governs (layers are never
// composed; a nearer region with amount 0 still governs). A farther region cut by a nearer one keeps its own cycle phase
// (anchored at its range.start); WarpPool::addWarp makes a cycle the cut splits identity.
//
// Q?-GR.8-a: this duplicates the rule GR.6 compiles for playback (doc::RegionWarps) for one track; fold it into that
// once it is on main. Private to pq_views; UI thread only. Cost: a scan of the project's regions per update (a handful),
// the pool rebuilt only when the governing pieces changed.

#include <vector>

#include "pq/core/time_warp.h"
#include "pq/document/groove.h"
#include "pq/document/model.h"

namespace pq::views {

class TrackRegionWarp {
public:
  TrackRegionWarp() = default;
  TrackRegionWarp(const TrackRegionWarp&) = delete;
  TrackRegionWarp& operator=(const TrackRegionWarp&) = delete;

  // The warp of `track` in `p` (an invalid track: identity). True when it changed.
  bool update(const doc::Project& p, doc::TrackId track);
  void clear();
  const TimeWarp& warp() const noexcept { return warp_; }
  bool identity() const noexcept { return warp_.identity(); }

private:
  struct Part {
    Ticks begin = 0, end = 0, origin = 0;
    doc::Groove groove;
    friend bool operator==(const Part&, const Part&) = default;
  };
  std::vector<Part> parts_;
  WarpPool pool_;
  TimeWarp warp_;
};

}  // namespace pq::views
