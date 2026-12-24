#pragma once

// AF.1: whether a loop lap holds a note that surely plays: what resets a track's state in every lap (project_link_awake.cpp).
#include <algorithm>

#include "pq/core/time_warp.h"
#include "pq/engine/sequence.h"

namespace pq::app {

// Whether a note that always plays starts in [lo, hi) (song ticks) as it is heard: moved by `groove`, its track's note warp.
// BR25.C: exactly there, however far a pattern over several bars moves it (once: an eighth allowed for on either side).
inline bool noteStarts(const engine::TrackSequenceDesc& d, const TimeWarp& groove, Ticks lo, Ticks hi) {
  if (!groove.identity()) lo = groove.inv(lo), hi = groove.inv(hi);  // (heard at or after t: written at or after inv(t))
  for (const engine::ClipDesc& c : d.clips) {
    if (!c.active) continue;
    const Ticks from = std::max(lo, c.start), to = std::min(hi, c.start + c.length);
    if (from >= to) continue;
    const bool loops = c.loopEnabled && c.loopEnd > c.loopStart;
    const Ticks len = c.loopEnd - c.loopStart;
    for (const engine::NoteDesc& n : c.notes) {
      if (!n.enabled || n.chance < 1.0f) continue;
      Ticks at = c.start + (n.start - c.contentStart);
      if (n.start >= c.contentStart && (!loops || n.start < c.loopEnd) && at >= from && at < to) return true;
      if (!loops || n.start < c.loopStart || n.start >= c.loopEnd) continue;
      at = c.start + (c.loopEnd - c.contentStart) + (n.start - c.loopStart);  // the second pass; then every `len`
      if (at < from) at += (from - at + len - 1) / len * len;
      if (at < to && at >= from) return true;
    }
  }
  return false;
}

}  // namespace pq::app
