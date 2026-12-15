#pragma once

// GR.8 / GR.12 / GL.5: the groove warp R of ONE track (song ticks → song ticks) for the editors' display — the piano
// roll draws the clip's first pass through it (RollState::displayFwd). The warp itself is GR.6's compile
// (doc::RegionWarps: the sections of the groove the track uses, while it is enabled); this is only a cache that
// recompiles when that groove's sections, its enabled state, the track or its assignment change. A document change
// elsewhere (a note drag frame) costs one assignment lookup and one comparison of the groove's sections (a handful).
// Private to pq_views; UI thread only.

#include <string>
#include <vector>

#include "pq/core/grid.h"
#include "pq/core/time_warp.h"
#include "pq/document/model.h"
#include "pq/document/region_groove.h"

namespace pq::views {

// GM.2 (docs/plans/DR.md "GM.2"): the grid a track's groove sections declare — THE one function behind "the grid at
// this tick for this track": one pq::GridSection per section of `track` (its range moved by −shift: the roll's
// content ticks), sorted, into `out`. A view's grid is then Grid(ctx.grid(), sigs, zoom).withSections(out): the
// section's lines inside a section, the global grid elsewhere. GL.6: a section's grid is its metric grid
// (doc::grooveMeter: the bar layer's N beats as major lines, the beat layer's n sub-beats as minor ones — straight
// layers too; the Drum Sequencer's steps are the same grid).
void trackGridSections(const doc::Project& p, doc::TrackId track, Ticks shift, std::vector<GridSection>& out);
// The grid chip's text for a section's groove: "7 × 3 · 2+2+3" (doc::grooveMeterLabel), the bar layer's MOS after it
// ("8 × 2 · 3L 5s").
std::string trackGridLabel(const doc::GrooveLayers& l);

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
  // DF.2: the compile itself (every follow of the track: the Drum Sequencer's pattern view reads Both, Bar and Beat).
  const doc::RegionWarps& compiled() const noexcept { return compiled_; }

private:
  doc::RegionWarps::Key key_;
  doc::TrackId track_;
  doc::RegionWarps compiled_;
  TimeWarp warp_;
};

}  // namespace pq::views
