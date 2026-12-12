#pragma once

// GR.2 / GR.3 (docs/plans/GR.md "Two homes", "GR.3"): a note clip's groove (NoteClip::groove) compiled once into a
// TimeWarp of its content ticks — the one place that says where a clip's written ticks play. Used by the lowering
// (app: lowerClipDesc), the bake (ops::commitClipGroove), the MIDI export, the recording's inverse and the editors.
//
// The loop / end rule: cycles are anchored at content 0 (origin 0). Loop on: the pieces [0, loop start) and
// [loop start, loop end); off: [0, content start + length) (the content end). WarpPool::addWarp clips each piece to its
// whole cycles, so a cycle cut by the loop start, the loop end or the content end is identity; content outside every
// piece (after the loop end, or past the content end) is identity too. Whole cycles map into themselves, so a warped
// note never crosses a loop or clip edge.
//
// Exactness (time_warp.h): fwd(x) is exact on cycle nodes; inv(y) is the smallest x with fwd(x) ≥ y, so a played tick
// on a warped grid line (fwd of a written grid line) inverts to that written line exactly. Not RT code (compiles
// allocate); the lookups themselves are RT-safe TimeWarp calls.

#include <algorithm>

#include "pq/core/time_warp.h"
#include "pq/document/model.h"

namespace pq::doc {

class ClipGrooveWarp {
public:
  ClipGrooveWarp() = default;  // identity
  explicit ClipGrooveWarp(const NoteClip& c);
  ClipGrooveWarp(const ClipGrooveWarp&) = delete;
  ClipGrooveWarp& operator=(const ClipGrooveWarp&) = delete;
  ClipGrooveWarp(ClipGrooveWarp&&) noexcept = default;  // the pool's buffers move with it: the view stays valid
  ClipGrooveWarp& operator=(ClipGrooveWarp&&) noexcept = default;

  bool identity() const noexcept { return warp_.identity(); }
  const TimeWarp& warp() const noexcept { return warp_; }

private:
  WarpPool pool_;
  TimeWarp warp_;
};

// A note's written [start, start + length) → its played start and length: (G(start), max(1, G(end) − G(start))).
struct WarpedSpan {
  Ticks start = 0;
  Ticks length = 1;
};
inline WarpedSpan warpNoteSpan(const TimeWarp& g, Ticks start, Ticks length, WarpCursor& c) noexcept {
  const Ticks s = g.fwd(start, c);
  const Ticks e = g.fwd(start + std::max<Ticks>(length, 1), c);
  return {s, std::max<Ticks>(1, e - s)};
}

}  // namespace pq::doc
