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
// GL.7: a groove's automation lanes (ParamKind GrooveHardness / GrooveSwing / GrooveMode, owner = the groove, target =
// the layer; on any track) are sampled at every CYCLE START of each section (cycles of the section period, anchored at
// range.start): cycle c plays grooveLayersAt(section layers, lanes, c) — the values step per cycle (a mid-cycle change
// would break the cycle's continuity). One cycle table per distinct sampled layers (deduplicated by grooveLayersHash,
// then compared exactly), one WarpPiece per run of equal cycles. A section of more than kMaxAutomatedCycles cycles
// samples every `stride`-th cycle start (automatedCycleStride; measured: tests/document/test_region_groove.cpp "GL.7
// compile cost"), so a long fine section cannot blow up the compile or the span pool. These lanes are not runtime params
// and never warped themselves (laneWarpOwner: straight).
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
  // GL.7: an automation lane of a groove that plays (with points), by param; equal when its points are.
  struct LaneKey {
    ParamRef param;
    LanePtr lane;
    friend bool operator==(const LaneKey& a, const LaneKey& b) noexcept {
      return a.param == b.param && (a.lane == b.lane || (a.lane && b.lane && a.lane->points == b.lane->points));
    }
  };
  struct Key {
    std::vector<std::pair<uint32_t, std::vector<GrooveSection>>> grooves;  // by id
    std::vector<std::pair<uint32_t, uint32_t>> users;                      // (track, groove), by track
    std::vector<LaneKey> lanes;                                            // GL.7: the grooves' lanes, by param
    friend bool operator==(const Key&, const Key&) = default;
  };
  static Key keyOf(const Project& p);
  // The key of one track's groove alone (one groove, one user, its lanes; empty: the track plays straight).
  static Key keyOfTrack(const Project& p, TrackId t);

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

// BR25.C: whether `r` leaves every tick of [a, b] where it is (O(1) where it does not: the first cycle that meets it moves).
bool straightOver(const TimeWarp& r, Ticks a, Ticks b) noexcept;

// BR25.C: where clip `c` ends as heard, under its track's note warp `r`: its end, or later where the groove moves that (a
// pattern over several bars moves it by up to bars). A render that stops at the written end loses the notes in between.
Ticks playedEnd(const TimeWarp& r, const ClipSlot& c) noexcept;

// ---- GL.7: groove automation ----
inline constexpr int64_t kMaxAutomatedCycles = 2048;  // per section (see the top)
// Every how many cycles an automated section of `cycles` cycles samples its lanes (1 up to kMaxAutomatedCycles).
constexpr int64_t automatedCycleStride(int64_t cycles) noexcept {
  return cycles <= kMaxAutomatedCycles ? 1 : (cycles + kMaxAutomatedCycles - 1) / kMaxAutomatedCycles;
}
// The lanes of groove `g` that have points, on any track (at most one per param).
std::vector<const AutomationLane*> grooveLanes(const Project& p, GrooveId g);
// `base` (a section's layers) with `lanes` (one groove's) sampled at tick `at`: hardness, swing, mode set on their layer
// through the groove setters (the hand offsets stay; no MOS: hardness and mode change nothing). THE function the
// compile uses per cycle; the views use it to show the cycle that plays.
GrooveLayers grooveLayersAt(const GrooveLayers& base, std::span<const AutomationLane* const> lanes, Ticks at);
// The cycle start whose sampled values play at `t` inside section `s` (t clamped into the section; the stride above).
Ticks automatedCycleStart(const GrooveSection& s, Ticks t) noexcept;

// Whose automation warp lane `lane` (on track `home`) follows: home's id for a track or device-kind param, invalid
// (straight) for every other kind (tuning and GL.7 groove lanes).
TrackId laneWarpOwner(const Track& home, const AutomationLane& lane) noexcept;

}  // namespace pq::doc
