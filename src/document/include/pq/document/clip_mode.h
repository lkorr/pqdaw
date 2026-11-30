#pragma once

// VP.1: a note clip in the other mode (model.h "MIDI clip mode"; docs/plans/VP.md D1) — the ONE conversion that
// ops::convertClipMode, a paste into a clip of the other mode (ops::addNotes) and MIDI import use.
//   Hz → Midi  each note's pitch where it starts (pitch_resolve.h: its clip's effective tuning, anchors, warps) goes to
//              the key of the track's note input map nearest in cents (InputPitchMap::nearestKey) with the residual as
//              its offset; `converted` records what it was. An unresolvable note (a missing anchor) goes to key 60.
//   Midi → Hz  a note whose pitch is still exactly its record's Key gets the original back (exact: a Ratio anchored to a
//              note of the clip included); any other note gets InputPitchMap::keyIdentity; `converted` is cleared.
// Groups, written identities and curves are untouched. Not RT code (resolves the clip, builds the key map).

#include <cstdint>
#include <span>
#include <vector>

#include "pq/core/result.h"
#include "pq/document/model.h"

namespace pq::doc {

struct ClipInMode {
  NoteClip clip;          // `c` with its mode, its notes' pitches and its converted table replaced
  uint32_t clamped = 0;   // Hz → Midi: notes outside the keys' range (or unresolvable) put on the nearest key / key 60
};
// `c` as a clip of the track at `path` in mode `to` (unchanged when it already is). Errors: the track's key map does
// not build (no such MIDI track, a dangling tuning).
Result<ClipInMode> clipInMode(const Project& p, const TrackPath& path, const NoteClip& c, NoteClipMode to);

// `notes` (carrying ids of their own: a note anchored to another of them resolves through it) as notes for `target`, a
// clip of the track at `path`: each that does not fit the target's mode converted as above (no record is kept: the
// copies are new notes). `clamped` (optional) counts the Hz → Midi clamps. Known limit (VP review L18, by design for
// now): the given notes are resolved with the TARGET's curves and groups only — a given note anchored to another given
// note whose own curve / warp moves its start takes its key from that anchor's plain start pitch (what a paste carries
// is notes, not their source clip's curve and group records).
Result<std::vector<Note>> notesForClip(const Project& p, const TrackPath& path, const NoteClip& target,
                                       std::span<const Note> notes, uint32_t* clamped = nullptr);

}  // namespace pq::doc
