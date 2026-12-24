#pragma once

// Edit builders (BS.4: one part of the edit operations; what they are, their rules: edit_core.h).

#include <array>
#include <optional>
#include <span>
#include <string>

#include "pq/document/edit_core.h"

namespace pq::doc::ops {

// ---- Tracks ----------------------------------------------------------------------------------------------------

// BR22.A: a name for a new track that no track of the project has: `wanted` ("Kick", then "Kick 2", "Kick 3", …), or with
// none the kind's next free numbered one ("<n> MIDI", "<n> Audio", "<n> Group", "<letter> Return"; n from the kind's track
// count + 1 up). Every builder that adds a track names it through this (insert, group, import, a dropped sample, bounce).
std::string freeTrackName(const Project& p, TrackKind kind, std::string wanted = {});

// BR25.B: the colours new tracks and groups get: the vivid row of every theme's clip palette without its grey
// (tests/views/test_track_colours.cpp holds the two together).
inline constexpr std::array<uint32_t, 13> kTrackColours = {0xEF7B7B, 0xEB805F, 0xE68632, 0xCF921A, 0xB39E16, 0x90A815, 0x4BB416,
                                                           0x16B64C, 0x16B293, 0x18ADC4, 0x46A5E8, 0x8499F0, 0xBB86F0};
// The one of them that looks least like the project's tracks, above all like those around the new one: `beside` = the tracks
// it goes next to or groups (their neighbours and their group count too); none: at the end of the top level. The same
// project always gives the same colour. O(tracks). Whatever makes a track for the user and has no colour for it asks
// here (insert, group, bounce, import, a dropped sample or clip); a copy of a track keeps the track's colour.
Colour freeTrackColour(const Project& p, std::span<const TrackId> beside = {});
inline Colour freeTrackColour(const Project& p, TrackId after) {
  return after.valid() ? freeTrackColour(p, std::span<const TrackId>(&after, 1)) : freeTrackColour(p);
}

// Ctrl+Shift+T (Midi) / Ctrl+T (Audio, T5.3) / Ctrl+Alt+G-style group / return. Inserted right after `after` among its
// siblings (invalid `after`: at the end of the top level; Return tracks always go to the returns list, after `after` if
// it is a return). The name goes through freeTrackName. A
// MIDI track starts with the default instrument, an audio track with an empty chain (audio effects only).
EditResult createTrack(const Project& p, IdSource& ids, TrackKind kind, TrackId after = {}, std::string name = {},
                       Colour colour = {});
// Deletes the tracks (a selected group takes its members with it). The master is refused.
EditResult deleteTracks(const Project& p, std::span<const TrackId> tracks);
EditResult renameTrack(const Project& p, TrackId track, std::string name);
EditResult setTracksColour(const Project& p, std::span<const TrackId> tracks, Colour colour);
// Moves the tracks (kept in their tree order) under `parent` (invalid: top level) right before sibling `before`
// (invalid: at the end). Tracks inside other selected groups move with their group.
EditResult moveTracks(const Project& p, std::span<const TrackId> tracks, TrackId parent, TrackId before = {});
// Ctrl+G: wraps the selection (any parents, nesting allowed) in a new group placed where the first selected track
// was. Tracks inside selected groups stay inside them. Without a `colour` the group gets a free one (freeTrackColour).
EditResult groupTracks(const Project& p, IdSource& ids, std::span<const TrackId> tracks, std::string name = {},
                       std::optional<Colour> colour = {});
// Replaces each selected group by its members.
EditResult ungroupTracks(const Project& p, std::span<const TrackId> groups);
EditResult setTracksActive(const Project& p, std::span<const TrackId> tracks, bool active);
// `0`: deactivates the selection if any selected track is active, else activates it all.
EditResult toggleTracksActive(const Project& p, std::span<const TrackId> tracks);

// ---- Mixer (T3.10) -----------------------------------------------------------------------------------------------
// Mute and solo are Param edits (Q15: the track activator is the mute, no recompile); T6.1: so is arm (the monitor gate).

// The track activator (Live's numbered button) = mute. The master has none (refused).
EditResult setTracksMute(const Project& p, std::span<const TrackId> tracks, bool mute);
// `0` with tracks selected, or a click on an activator: if any of the tracks is on (active and not muted) all are
// muted, else all are switched back on: unmuted and, TA.1, activated (older projects hold deactivated tracks: bounce used
// to leave its source so; that step is structural: one recompile).
EditResult toggleTracksMute(const Project& p, std::span<const TrackId> tracks);
// A click on Solo (Live's Exclusive Solo, its default): on an unsoloed track it solos the track and unsolos every
// other track (main tree and returns); on a soloed track it unsolos just that track. `additive` (Ctrl-click) toggles
// only this track. The master is refused. What solo does to the sound is pq/document/audibility.h.
EditResult soloTrack(const Project& p, TrackId track, bool additive);
// BR22.A: the S key: solos exactly `tracks` (every other track unsoloed, as a click), or, when all of them are soloed,
// unsolos them. The master is skipped; refused when nothing else is selected. VS.19: `additive` as for a click, and with `soloed` as
// if these were soloed instead (ViewContext::listening): the project then has what is heard.
EditResult toggleTracksSolo(const Project& p, std::span<const TrackId> tracks, bool additive = false, const std::vector<TrackId>* soloed = nullptr);
// The arm button, same exclusive / additive rule over the MIDI and audio tracks (Live's Exclusive Arm).
EditResult armTrack(const Project& p, TrackId track, bool additive);
// A return's Pre/Post switch (Live): every other track's send to `ret` taps before or after its fader (Structural:
// the tap point moves). Tracks without a send (the master) are skipped.
EditResult setReturnSendsPreFader(const Project& p, TrackId ret, bool preFader);
// True when every track that can send to `ret` sends pre-fader (what the switch shows). False for no senders.
bool returnSendsPreFader(const Project& p, TrackId ret) noexcept;

// Fold is view state (Q15/Q26): not undoable, so it edits the store's ViewState directly and returns nothing.
void setFolded(ViewState& view, TrackId track, bool folded);
bool toggleFolded(ViewState& view, TrackId track);  // returns the new state

// ---- Main tunings (T3.19, SPEC §3.2) ---------------------------------------------------------------------------

// A new main tuning at the end of the list (one AddTuning; Structural: a new tuning signal). Edit::tunings = its id.
EditResult addMainTuning(const Project& p, IdSource& ids, std::string name, TuningDef def, Colour colour);
// Removes a main tuning in one step: every track and clip assigned to it (TuningMode::Main) is reassigned to
// `replacement` (invalid: the first other main tuning) first, and so is the project default when it was this one
// (SetDefaultTuning), then RemoveTuning (which drops its automation lanes).
// Refused for the last main tuning. Edit::tunings = {replacement}, Edit::tracks = the reassigned tracks (and clips'
// tracks).
EditResult removeMainTuning(const Project& p, TuningId tuning, TuningId replacement = {});

// ---- Time selection (all tracks) ------------------------------------------------------------------------------
// T6.1: take lanes are edited exactly as their track's main lane (a changed lane is replaced whole in the same step),
// and the punch region moves as the loop does.

// Ctrl+I: inserts `length` ticks of silence at `at`. Clips across `at` are split; clips, automation (exactly: the
// envelope holds its value through the gap), locators, the loop, tempo points and time-signature changes after `at`
// move later by `length`.
EditResult insertTime(const Project& p, IdSource& ids, Ticks at, Ticks length);
// Deletes [start, end) and closes the gap: clips inside are removed, clips across the edges trimmed/split, later
// material moves earlier; locators inside are removed; automation keeps its values on both sides (a jump at the
// seam where they differ).
EditResult deleteTime(const Project& p, IdSource& ids, Ticks start, Ticks end);
// Ctrl+Shift+D: inserts a copy of [start, end) right after it (clips trimmed to the range, automation exact).
EditResult duplicateTime(const Project& p, IdSource& ids, Ticks start, Ticks end);

}  // namespace pq::doc::ops
