#pragma once

// GR.6 / GR.12 / GL.5 (docs/plans/BR14.md "GL.5"): the project's grooves compiled once into one warp R (song ticks →
// song ticks) per track — the one place that says where a track's song ticks play. Used by ProjectLink (the live
// SequenceImage), the offline note-stage render (roll preview / Flatten), the MIDI export, the recording's inverse and
// the editors' display (`RegionWarps(p).noteWarp(track)`).
//
// A track's warp is the sections of the groove it USES (its GrooveAssignment resolved: Inherit → parent group → the
// Master; Off: straight), straight everywhere else; a disabled groove plays straight. Each groove that plays is
// compiled ONCE and every track using it points at the same tables (tracks sharing a groove share them). Each section
// keeps its cycle phase (anchored at its range.start).
//
// GL.1: a section has two layers (pq/document/groove.h "Layers"); the notes warp is both composed (what clips, audio and
// a note stage following Both play), and two more note warps are each layer alone (a note stage following Bar or Beat
// only: notesBar / notesBeat; the same range as `notes` when the other layer is identity in every section).
// Two warps per track: notes (every section) and automation (the sections with warpsAutomation). Lanes of a track
// param or a device-kind param follow their home track's automation warp (laneWarpOwner); every other lane (tuning
// params, …) has no home track and is straight.
//
// Not RT code; the lookups (TimeWarp) are RT-safe. Movable (the pool's buffers move with it: views stay valid).

#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "pq/core/time_warp.h"
#include "pq/document/model.h"

namespace pq::doc {

class RegionWarps {
public:
  struct TrackWarps {
    uint32_t track = 0;  // TrackId value
    WarpRange notes, automation;
    WarpRange notesBar, notesBeat;  // GL.1: one layer alone
    uint32_t groove = 0;            // GL.5: the GrooveId value it uses (its tables are that groove's)
  };
  // GL.5: what the compile depends on — the grooves that play (id, sections) and every track using one — so a cache
  // (ProjectLink, the views) recompiles only when it changes. One tree walk to make.
  struct Key {
    std::vector<std::pair<uint32_t, std::vector<GrooveSection>>> grooves;  // by id
    std::vector<std::pair<uint32_t, uint32_t>> users;                      // (track, groove), by track
    friend bool operator==(const Key&, const Key&) = default;
  };
  static Key keyOf(const Project& p);

  RegionWarps() = default;  // no grooves: identity everywhere
  explicit RegionWarps(const Project& p);
  explicit RegionWarps(const Key& k);
  RegionWarps(const RegionWarps&) = delete;
  RegionWarps& operator=(const RegionWarps&) = delete;
  RegionWarps(RegionWarps&&) noexcept = default;
  RegionWarps& operator=(RegionWarps&&) noexcept = default;

  bool empty() const noexcept { return tracks_.empty(); }
  const WarpPool& pool() const noexcept { return pool_; }
  // Tracks with a non-identity warp (notes or automation), sorted by id. A track not listed is identity.
  std::span<const TrackWarps> tracks() const noexcept { return tracks_; }
  WarpRange notes(TrackId t) const noexcept;
  // GL.1: the note warp `follow` names (Both: notes(t)).
  WarpRange notes(TrackId t, WarpFollow follow) const noexcept;
  // An invalid id (laneWarpOwner of a lane without a home track): straight.
  WarpRange automation(TrackId t) const noexcept;

  TimeWarp noteWarp(TrackId t) const noexcept { return pool_.view(notes(t)); }
  TimeWarp noteWarp(TrackId t, WarpFollow follow) const noexcept { return pool_.view(notes(t, follow)); }
  TimeWarp automationWarp(TrackId t) const noexcept { return pool_.view(automation(t)); }

private:
  void compile(const Key& k);
  const TrackWarps* find(TrackId t) const noexcept;
  WarpPool pool_;
  std::vector<TrackWarps> tracks_;
};

// Whose automation warp lane `lane` (on track `home`) follows: home's id for a track or device-kind param, invalid
// (straight) for every other kind.
TrackId laneWarpOwner(const Track& home, const AutomationLane& lane) noexcept;

}  // namespace pq::doc
