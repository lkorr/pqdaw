#pragma once

// GR.6 (docs/plans/GR.md "Two homes", "GR.6"): the project's groove regions (Timeline::grooveRegions) compiled once
// into region warps R (song ticks → song ticks) per track — the one place that says where a track's song ticks play.
// Used by ProjectLink (the live SequenceImage), the offline note-stage render (roll preview / Flatten), the MIDI
// export, the recording's inverse and the editors' display (GR.7 / GR.8: `RegionWarps(p).noteWarp(track)`).
//
// Nearest target, per time range. The levels of a track are its own regions, then those of each enclosing group from
// the nearest out, then the song's. At a song tick the NEAREST level with a region covering that tick governs; layers
// are never composed. So a track region over bars 5–8 under a song region plays the track's groove there and the song's
// elsewhere; a farther region cut by a nearer one keeps its own cycle phase (anchored at its own range.start) and a
// cycle cut by the nearer region's edge is identity (WarpPool::addWarp's whole-cycle rule), so the map stays monotone
// and continuous. A nearer region with amount 0 still governs (it says "straight here").
//
// Two warps per track: notes (every governing region) and automation (the governing regions with warpsAutomation: a
// nearer region that does not warp automation leaves its range straight for automation even under a farther one that
// does). Lanes of a track param or a device-kind param follow their home track's automation warp (laneWarpOwner);
// every other lane (tuning params, …) follows the song's (songAutomationWarp).
//
// Every track of the project is resolved (main tree, returns, master; a group's own lanes follow the group's warp).
// Tracks with the same governing pieces share one WarpRange, and every region's cycle table is compiled once and shared
// by all ranges (a song region over 100 tracks is one table and one span list). Not RT code; the lookups (TimeWarp)
// are RT-safe. Movable (the pool's buffers move with it: views stay valid).

#include <cstdint>
#include <span>
#include <vector>

#include "pq/core/time_warp.h"
#include "pq/document/model.h"

namespace pq::doc {

class RegionWarps {
public:
  struct TrackWarps {
    uint32_t track = 0;  // TrackId value
    WarpRange notes, automation;
  };

  RegionWarps() = default;  // no regions: identity everywhere
  explicit RegionWarps(const Project& p);
  RegionWarps(const RegionWarps&) = delete;
  RegionWarps& operator=(const RegionWarps&) = delete;
  RegionWarps(RegionWarps&&) noexcept = default;
  RegionWarps& operator=(RegionWarps&&) noexcept = default;

  bool empty() const noexcept { return tracks_.empty() && songAuto_.count == 0; }
  const WarpPool& pool() const noexcept { return pool_; }
  // Tracks with a non-identity warp (notes or automation), sorted by id. A track not listed is identity.
  std::span<const TrackWarps> tracks() const noexcept { return tracks_; }
  WarpRange notes(TrackId t) const noexcept;
  // An invalid id (laneWarpOwner of a lane without an owning track): the song's automation range.
  WarpRange automation(TrackId t) const noexcept;
  WarpRange songAutomation() const noexcept { return songAuto_; }

  TimeWarp noteWarp(TrackId t) const noexcept { return pool_.view(notes(t)); }
  TimeWarp automationWarp(TrackId t) const noexcept { return pool_.view(automation(t)); }
  TimeWarp songAutomationWarp() const noexcept { return pool_.view(songAuto_); }

private:
  const TrackWarps* find(TrackId t) const noexcept;
  WarpPool pool_;
  std::vector<TrackWarps> tracks_;
  WarpRange songAuto_;
};

// Whose automation warp lane `lane` (on track `home`) follows: home's id for a track or device-kind param, invalid (the
// song's) for every other kind.
TrackId laneWarpOwner(const Track& home, const AutomationLane& lane) noexcept;

}  // namespace pq::doc
