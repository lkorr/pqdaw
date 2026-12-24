#pragma once

// BR25.B: copies of whole tracks — what Ctrl+D, Ctrl+C, Ctrl+X and Ctrl+V do with tracks selected (edit builders:
// edit_core.h). A copy has the track's clips, take lanes, automation, blocks, mixer, routing, tuning, groove and colour,
// and a name that is free ("Bass 2", then "Bass 3"; an automatic name: the next free automatic one). It is not armed.
//
// Cables: those among the copied tracks are copied with them (and so are sends and outputs from one to another); a cable
// that comes from any other track feeds the copy too. One that goes from a copied track into another track's blocks is
// not made again — copying a track changes no other track: an LFO would turn that knob twice — unless the original's
// is gone (the track was cut: it is put back). One into another track's mixer is an output, and is kept.
// Not copied: automation of a tuning or a groove (one per song, wherever its lane lies) and MIDI mappings.

#include <span>
#include <utility>
#include <vector>

#include "pq/document/edit_core.h"

namespace pq::doc::ops {

// What a copy holds: the tracks as they are (a group with its members; nothing is duplicated until the paste) and every
// cable with an end on them. It goes back into the project it is from (its cables, sends, samples and tunings name it).
struct TrackSet {
  std::vector<TrackPtr> tracks;  // the topmost of the selected ones: main tracks in tree order, then returns
  std::vector<Wire> wires;       // by id
  bool empty() const noexcept { return tracks.empty(); }
};
Result<TrackSet> copyTracks(const Project& p, std::span<const TrackId> tracks);  // the master is refused

// What the copies are copies of, besides Edit::copies: (the original's id, the copy's).
struct TrackCopies {
  std::vector<std::pair<TrackId, TrackId>> tracks;
  std::vector<std::pair<LaneId, LaneId>> lanes;
};

// The set once more, one undo step: its main tracks right after the last main track of `after` (in the group it is in; none:
// at the end), its returns likewise after its last return. Edit::tracks: the copies of the set's tracks.
EditResult pasteTracks(const Project& p, IdSource& ids, const TrackSet& set, std::span<const TrackId> after = {}, TrackCopies* made = nullptr);
// Ctrl+D: the tracks once more, right after the last of them.
EditResult duplicateTracks(const Project& p, IdSource& ids, std::span<const TrackId> tracks, TrackCopies* made = nullptr);

// The copies look as their originals do: height, fold, which lanes are shown, sizes and places in the circuit, folds of
// the panels (view state, no undo). Call it with the edit about to be dispatched; `forgetTrackViews` when it was refused.
void copyTrackViews(ViewState& view, const Edit& e, const TrackCopies& made);
void forgetTrackViews(ViewState& view, const Edit& e, const TrackCopies& made);

}  // namespace pq::doc::ops
