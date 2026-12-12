#include "pq/document/clip_groove.h"

#include "pq/document/groove.h"

namespace pq::doc {

ClipGrooveWarp::ClipGrooveWarp(const NoteClip& c) {
  if (c.groove.period < 2 || c.groove.nodes.empty()) return;
  const WarpCycleId cycle = addGrooveCycle(pool_, c.groove);
  if (cycle == kIdentityCycle) return;
  WarpPiece pieces[2];
  size_t n = 0;
  if (c.loop.enabled) {
    pieces[n++] = {cycle, 0, c.loop.start, 0};
    pieces[n++] = {cycle, c.loop.start, c.loop.end, 0};
  } else {
    pieces[n++] = {cycle, 0, c.contentStart + c.length, 0};
  }
  warp_ = pool_.view(pool_.addWarp(std::span<const WarpPiece>(pieces, n)));
}

}  // namespace pq::doc
