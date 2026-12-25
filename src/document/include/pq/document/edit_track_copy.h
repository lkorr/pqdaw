#pragma once

// BR25.B: copies of whole tracks — what Ctrl+D, Ctrl+C, Ctrl+X and Ctrl+V do with tracks selected (edit builders:
// edit_core.h). A copy has the track's clips, take lanes, automation, blocks, mixer, routing, tuning, groove and colour,
// and a name that is free ("Bass 2", then "Bass 3"; an automatic name: the next free automatic one). It is not armed.
//
// Cables: those among the copied tracks are copied with them (and so are sends and outputs from one to another). One from
// or to any other track is there a second time, beside the original's, with the automation of its depth: the copy hears and
// drives what the original does. Where the other end takes one cable only, or is frozen, the copy does without it and
// says so (TrackCopies::leftOut).
// Automation of a tuning or a groove is there once per song, wherever its lane lies: the copy follows it as the original
// does. A pasted track brings it back if it went with a cut one.
// What other tracks have to do with a cut track is put back with it: their sends to a return and the sends' automation,
// their Send blocks, their output into a group. So are the MIDI mappings that went with it. While the original is there
// they stay with it: a copied return is empty, a knob of the hardware turns one thing.

#include <span>
#include <string>
#include <utility>
#include <vector>

#include "pq/document/circuit_places.h"
#include "pq/document/edit_core.h"

namespace pq::doc::ops {

// What a copy holds: the tracks as they are (a group with its members; nothing is duplicated until the paste) and every
// cable with an end on them. It goes back into the project it is from (its cables, sends, samples and tunings name it).
struct TrackSet {
  std::vector<TrackPtr> tracks;  // the topmost of the selected ones: main tracks in tree order, then returns
  std::vector<Wire> wires;       // by id
  // What is on the other tracks (first: which one) and is about these: the automation of the depth of a cable from here and
  // of a send to one of these returns; those sends; the group of these the track plays into.
  std::vector<std::pair<TrackId, LanePtr>> lanes;
  std::vector<std::pair<TrackId, Send>> sends;
  std::vector<std::pair<TrackId, TrackId>> outputs;
  std::vector<ControlMapping> mappings;  // the MIDI mappings that go when these tracks do: onto them, their cables, sends to them
  TrackId mtsEsp;  // the one of them that is the project's MTS-ESP source
  // (the original's id, the copy's) of every paste of this set so far (whoever keeps the set adds TrackCopies::tracks): a
  // cut track that is back is not put back a second time, a further paste is a copy of it.
  std::vector<std::pair<TrackId, TrackId>> pasted;
  CircuitPlaces places;  // IS.7: what the user moved in the circuit, of them and in them (by the ids they had)
  bool empty() const noexcept { return tracks.empty(); }
};
Result<TrackSet> copyTracks(const Project& p, std::span<const TrackId> tracks);  // the master is refused

// What the copies are copies of, besides Edit::copies: (the original's id, the copy's).
struct TrackCopies {
  std::vector<std::pair<TrackId, TrackId>> tracks;
  std::vector<std::pair<LaneId, LaneId>> lanes;
  std::vector<std::string> leftOut;  // what the copies do without, and why: "the cable onto Vox's Audio In (it takes one)"
};

// The set once more, one undo step: its main tracks right after the last main track of `after` (in the group it is in; none:
// at the end), its returns likewise after its last return. Edit::tracks: the copies of the set's tracks. IS.7: what the user
// moved inside them in the circuit is moved in the copies too; the copies themselves go where the app puts them.
EditResult pasteTracks(const Project& p, IdSource& ids, const TrackSet& set, std::span<const TrackId> after = {}, TrackCopies* made = nullptr);
// Ctrl+D: the tracks once more, right after the last of them.
EditResult duplicateTracks(const Project& p, IdSource& ids, std::span<const TrackId> tracks, TrackCopies* made = nullptr);

// The copies look as their originals do: height, fold, which lanes are shown, sizes and places in the circuit, folds of
// the panels (view state, no undo). Call it with the edit about to be dispatched; `forgetTrackViews` when it was refused.
void copyTrackViews(ViewState& view, const Edit& e, const TrackCopies& made);
void forgetTrackViews(ViewState& view, const Edit& e, const TrackCopies& made);

}  // namespace pq::doc::ops
