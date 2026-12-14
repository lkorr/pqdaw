#pragma once

// GR.6 / GR.12 (docs/plans/GR.md "Round 3"): the project's groove sections (Timeline::grooveRegions) compiled once
// into one warp R (song ticks → song ticks) per track — the one place that says where a track's song ticks play.
// Used by ProjectLink (the live SequenceImage), the offline note-stage render (roll preview / Flatten), the MIDI
// export, the recording's inverse and the editors' display (`RegionWarps(p).noteWarp(track)`).
//
// One groove lane per track: a track's warp is made of ITS OWN sections only (GrooveRegion::target), straight
// everywhere else. Nothing is inherited (a group's sections warp the group's own automation lanes, not its children)
// and nothing is stacked. Each section keeps its cycle phase (anchored at its range.start).
//
// GV.1: a section has two layers (pq/document/groove.h "Layers"); the notes warp is both composed (what clips, audio and
// a note stage following Both play), and two more note warps are each layer alone (a note stage following Bar or Beat
// only: notesBar / notesBeat; the same range as `notes` when the other layer is identity in every section).
// Two warps per track: notes (every section) and automation (the sections with warpsAutomation). Lanes of a track
// param or a device-kind param follow their home track's automation warp (laneWarpOwner); every other lane (tuning
// params, …) has no home track and is straight.
//
// Not RT code; the lookups (TimeWarp) are RT-safe. Movable (the pool's buffers move with it: views stay valid).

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
    WarpRange notesBar, notesBeat;  // GV.1: one layer alone
  };

  RegionWarps() = default;  // no regions: identity everywhere
  explicit RegionWarps(const Project& p);
  RegionWarps(const RegionWarps&) = delete;
  RegionWarps& operator=(const RegionWarps&) = delete;
  RegionWarps(RegionWarps&&) noexcept = default;
  RegionWarps& operator=(RegionWarps&&) noexcept = default;

  bool empty() const noexcept { return tracks_.empty(); }
  const WarpPool& pool() const noexcept { return pool_; }
  // Tracks with a non-identity warp (notes or automation), sorted by id. A track not listed is identity.
  std::span<const TrackWarps> tracks() const noexcept { return tracks_; }
  WarpRange notes(TrackId t) const noexcept;
  // GV.1: the note warp `follow` names (Both: notes(t)).
  WarpRange notes(TrackId t, WarpFollow follow) const noexcept;
  // An invalid id (laneWarpOwner of a lane without a home track): straight.
  WarpRange automation(TrackId t) const noexcept;

  TimeWarp noteWarp(TrackId t) const noexcept { return pool_.view(notes(t)); }
  TimeWarp noteWarp(TrackId t, WarpFollow follow) const noexcept { return pool_.view(notes(t, follow)); }
  TimeWarp automationWarp(TrackId t) const noexcept { return pool_.view(automation(t)); }

private:
  const TrackWarps* find(TrackId t) const noexcept;
  WarpPool pool_;
  std::vector<TrackWarps> tracks_;
};

// Whose automation warp lane `lane` (on track `home`) follows: home's id for a track or device-kind param, invalid
// (straight) for every other kind.
TrackId laneWarpOwner(const Track& home, const AutomationLane& lane) noexcept;

}  // namespace pq::doc
