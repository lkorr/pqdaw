#pragma once

// BR25.C: what the grooves of some tracks MOVE over a range, and what holds the rest back — so that the groove window can
// say it (a groove that moves nothing sounds like a broken one). Read from the document and the compiled warps alone
// (region_groove.h, the ones that play): no rule per kind of track. Not RT code.

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

#include "pq/core/time.h"
#include "pq/document/commands.h"
#include "pq/document/model.h"

namespace pq::doc {

// The hits of a sample (source frames, ascending; pq/media/transients.h), null: not analysed. The caller's, so that the
// document library reads no audio.
using SampleHits = std::function<std::shared_ptr<const std::vector<double>>(SampleId)>;

// Moved: by at least a five-hundredth of a beat (1 ms at 120 BPM); less is no groove to an ear.
inline constexpr Ticks kGrooveHeard = kPpq / 500;

struct GrooveReach {
  // What starts to play in the range: active notes of active clips, active audio clips, active Drum Sequencers.
  uint32_t notes = 0, notesMoved = 0;
  uint32_t clips = 0, clipsMoved = 0;  // a warped clip moves when a hit inside it does (not analysed: any point of it)
  uint32_t sequencers = 0;             // (they play the groove wherever there is one)
  double maxMs = 0.0;                  // the furthest of them
  bool grooved = false;                // a groove bends time somewhere in the range on one of the tracks
  // Audio clips a groove plays over that do not follow it, or with their start alone:
  std::vector<ClipRef> held;      // they hold the groove they were recorded or rendered under (AudioClip::playedTime)
  std::vector<ClipRef> unwarped;  // Warp Off and a bar or longer: a loop, whose hits stay where they are
  uint32_t moved() const noexcept { return notesMoved + clipsMoved + (grooved ? sequencers : 0u); }
  uint32_t all() const noexcept { return notes + clips + sequencers; }
};
// Linear in what plays in the range on `tracks`, plus one compile of the project's grooves.
GrooveReach grooveReach(const Project& p, std::span<const TrackId> tracks, TickRange range, const SampleHits& hits = {});

// How many steps a beat's pattern (`beat` ticks, from range.start) wants for what plays there: at most `grid`, 4 at most,
// and 2 rather than 4 unless a third of what is off the beat is on the 16ths — a swing moves every second step, so finer
// steps than the material has leave all of it where it is. Audio whose hits are not known (Warp Off, not analysed) gets 2
// too, unless clips START on the 16ths: with 2 everything off the beat moves, the 16ths as well. `grid` (halved to at most
// 4) where nothing plays yet.
int64_t grooveSteps(const Project& p, std::span<const TrackId> tracks, TickRange range, Ticks beat, int64_t grid, const SampleHits& hits = {});

}  // namespace pq::doc
