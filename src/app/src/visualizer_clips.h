#pragma once

// VS.31: which places of the song have lost the clips that sounded there: moved away, deleted, cut shorter, switched off. What the
// Visualizer has printed of them is not in the song any more, so it is hidden there at once, not only once the place was played again
// (dsp::PrintStore::hide). One thread, the analysis worker's, as visualizer_revisions.h.
//
//   whose      a track's print has its clips in it, a group's, a return's, the master's those of every track that is heard there
//              (RevisionTracker::Edges). A place is hidden only where none of these has an active clip now; where one still has, or where
//              one that the clip is not heard in sounds in its own print (notes played live, a tail), the print stays, as one from
//              before the edit. What came from no clip under the clip itself goes with it: that cannot be told apart in a print.
//   when       only what was printed while the clip was there (PrintStore::Stay, by revision): not what was before it, or is since.
//   what       a clip is one in its place: with other notes in it, it is still the one that lies there. Moved or cut, it is another.
//   back       the same clip at the same place again (an undo, `0` once more) brings back what was hidden with it, unless something was
//              printed there since; another clip does not.

#include <cstdint>
#include <vector>

#include "pq/document/model.h"
#include "visualizer_revisions.h"

namespace pq::app {

// In one print a clip left its place, or came to it.
struct ClipStep {
  bool left = false;                  // else it came, for the first time or again: only `track`, `clipTrack` and `id` count
  uint32_t track = 0;                 // whose print: a track, a group, a return, the master
  uint32_t clipTrack = 0;             // whose clip it is
  uint32_t id = 0;                    // of the clip in this place
  uint32_t uncovered = 0;             // PrintStore::Gone: of the clip that lay over it until now
  bool first = true;                  // (Gone, too)
  Ticks start = 0, end = 0;           // where it lay
  Ticks early = 0, from = 0, to = 0, until = 0;  // the part of it to hide (from = to: none, another clip is there)
  bool tail = false;                  // only what rings on at `from`, up to `until`: another clip lay there, over the tail
  bool cutLeft = false, cutRight = false;  // another clip ends at `from`, begins at `to`: not a column of it goes
  bool joined = false;                // one ended right before it
  std::vector<uint32_t> others;       // the tracks heard in the print that have nothing of the clip
};

class ClipPrints {
public:
  // What `now` changed against `before`. In the order it is to be done in: a print's others before itself.
  std::vector<ClipStep> changed(const doc::Snapshot& before, const doc::Snapshot& now, const RevisionTracker::Edges& edges);
  // A clip that left its place, and nothing was printed while it was there.
  void forget(uint32_t id);

private:
  struct Place {
    uint32_t track = 0;
    doc::ClipId clip;
    Ticks start = 0, end = 0;
    friend bool operator==(const Place&, const Place&) noexcept = default;
  };
  struct Known {
    uint32_t id = 0;
    Place place;
    bool gone = false;
  };
  static constexpr size_t kMostKnown = 8192;
  uint32_t idOf(const Place& p, bool gone);
  std::vector<Known> known_;  // those that left their place, or came to it, since the first call: the oldest first
  RevisionTracker::Edges edges_;  // of `before`
  uint32_t next_ = 1;
};

}  // namespace pq::app
