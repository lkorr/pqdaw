#pragma once

// Edit operations library (T3.6): pure command builders, so views stay thin.
//
// Every builder reads a snapshot plus a selection and parameters and returns an `Edit`: one `Batch` (= exactly one
// history entry when dispatched) and the selection the view should show afterwards. Builders never mutate anything
// except the IdSource they are given (ids for new entities are drawn from it, as T3.4 requires: pass
// `store.ids()`). An Edit whose batch is empty changes nothing (dispatching it records no history entry).
//
//     auto e = ops::splitClips(*store.current(), store.ids(), selection, playhead);
//     if (e && !e->empty()) store.dispatch(e->command);   // one undo step; select e->clips
//
// Errors (Result): unknown ids, a selection the operation does not accept (e.g. consolidating clips with different
// tunings), parameters out of range. Nothing is half-built: an error returns no command.
//
// Cost: each builder is proportional to what it touches (the clips/notes/points it edits, plus a lookup per
// selected id), never to the project size, except the time edits (insert/delete/duplicate time), which by definition
// visit every track, lane and locator.
//
// Ableton semantics followed throughout (SPEC §6.1, §9.4, §9.6):
// - Clips on a track do not overlap: a clip placed, moved, pasted or grown over others overwrites them (covered
//   clips are removed, partly covered ones are trimmed or split).
// - Resizing a clip edge keeps every note at its absolute time (the start marker moves with the left edge).
// - Time edits (insert / delete / duplicate time) act on all tracks; clips across a cut are split.
//
// Not RT code (UI thread).

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "pq/dsp/conv_irs.h"
#include "pq/dsp/convolve.h"
#include "pq/dsp/curve.h"
#include "pq/dsp/imager.h"
#include "pq/core/grid.h"
#include "pq/core/result.h"
#include "pq/document/commands.h"
#include "pq/document/model.h"
#include "pq/document/module_enums.h"
#include "pq/document/racks.h"
#include "pq/document/store.h"
#include "pq/meta/type.h"
#include "pq/tuning/tuning.h"

namespace pq::doc {
class DeviceLibrary;  // devices.h (TX.groups: the group builders read port names)
}

namespace pq::doc::ops {

struct Edit {
  Command command;  // always a Batch labelled with the operation
  // The selection after the edit (created or surviving entities), for the view to adopt.
  std::vector<TrackId> tracks;
  std::vector<ClipRef> clips;
  ClipRef noteClip;               // the clip `notes` belong to
  std::vector<NoteKey> notes;     // keys as they are in the resulting snapshot
  std::vector<BreakpointId> points;
  std::vector<TuningId> tunings;  // main tunings created or kept (T3.19)
  std::vector<DeviceId> devices;  // devices created or kept (T4.1)
  std::vector<WireId> wires;      // wires created or kept (T4.7)
  std::vector<JiGroupId> jiGroups;  // JI groups created or changed, in `noteClip` (T7.13)
  std::vector<GrooveId> grooves;    // grooves created (GL.5)

  bool empty() const noexcept;    // the batch has no commands
  const Batch& batch() const noexcept;
};
using EditResult = Result<Edit>;

// ---- Tracks ----------------------------------------------------------------------------------------------------

// Ctrl+Shift+T (Midi) / Ctrl+T (Audio, T5.3) / Ctrl+Alt+G-style group / return. Inserted right after `after` among its
// siblings (invalid `after`: at the end of the top level; Return tracks always go to the returns list, after `after` if
// it is a return). An empty name gets Live-style defaults: "<n> MIDI", "<n> Audio", "<n> Group", "<letter> Return". A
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
// was. Tracks inside selected groups stay inside them.
EditResult groupTracks(const Project& p, IdSource& ids, std::span<const TrackId> tracks, std::string name = {});
// Replaces each selected group by its members.
EditResult ungroupTracks(const Project& p, std::span<const TrackId> groups);
EditResult setTracksActive(const Project& p, std::span<const TrackId> tracks, bool active);
// `0`: deactivates the selection if any selected track is active, else activates it all.
EditResult toggleTracksActive(const Project& p, std::span<const TrackId> tracks);

// ---- Mixer (T3.10) -----------------------------------------------------------------------------------------------
// Mute and solo are Param edits (Q15: the track activator is the mute, no recompile); T6.1: so is arm (the monitor gate).

// The track activator (Live's numbered button) = mute. The master has none (refused).
EditResult setTracksMute(const Project& p, std::span<const TrackId> tracks, bool mute);
// `0` with tracks selected, or a click on an activator: if any of the tracks is on (not muted) all are muted, else
// all are switched back on.
EditResult toggleTracksMute(const Project& p, std::span<const TrackId> tracks);
// A click on Solo (Live's Exclusive Solo, its default): on an unsoloed track it solos the track and unsolos every
// other track (main tree and returns); on a soloed track it unsolos just that track. `additive` (Ctrl-click) toggles
// only this track. The master is refused. What solo does to the sound is pq/document/audibility.h.
EditResult soloTrack(const Project& p, TrackId track, bool additive);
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

// ---- Clips -----------------------------------------------------------------------------------------------------

// Ctrl+Shift+M: an empty looped clip over [start, end) on a MIDI track (overwriting what was there).
EditResult insertEmptyClip(const Project& p, IdSource& ids, TrackId track, Ticks start, Ticks end,
                           std::string name = {});
// T6.9 Capture MIDI: ONE undo step ("Capture MIDI"). Per entry a note clip [start, start + length) on its MIDI track
// (overwriting what lies under it, as placeClip), its `notes` in content ticks (fresh ids), looped over its whole
// length when `loop`. `bpm` (optional): the song tempo becomes it first (the first tempo point, as the control bar's
// tempo box) — only for a project without any clip (main or take lanes), else InvalidArgument (the app infers it from
// what was played while stopped). Errors: unknown / non-MIDI tracks, invalid notes, an empty list.
struct CapturedClip {
  TrackId track;
  Ticks start = 0, length = kTicksPerWhole;
  bool loop = false;
  std::vector<Note> notes;
  std::string name;  // MF.2: the clip's name (empty: none)
  NoteClipMode mode = NoteClipMode::Hz;  // VP.1: the clip's mode (its notes must fit it)
  // VP.10b: the notes' curves (recorded bends, pressure, timbre); `note` = NoteId{index into `notes` + 1}, any order.
  std::vector<NoteCurves> curves;
};
EditResult captureClip(const Project& p, IdSource& ids, std::span<const CapturedClip> clips,
                       std::optional<double> bpm = std::nullopt);
// True when any track has a clip (main lane or a take lane).
bool projectHasClips(const Project& p) noexcept;
EditResult deleteClips(const Project& p, std::span<const ClipRef> clips);

struct ClipMove {
  ClipRef clip;
  TrackId toTrack;  // invalid = same track
  Ticks start = 0;  // new arrangement start
};
struct MoveClipsOptions {
  bool copy = false;  // Alt+drag: copies with fresh clip and note ids; the originals stay
  // Automation follows the clips (SPEC §9.6, Ableton's "lock envelopes" off): for clips that stay on their track,
  // every lane on that track moves its envelope over the clip's range with the clip (exactly, curves included);
  // the vacated range holds the value it had on its left; the destination range is overwritten.
  bool moveAutomation = false;
};
// Moves (or copies) clips, each to its own destination; destinations overwrite other clips.
EditResult moveClips(const Project& p, IdSource& ids, std::span<const ClipMove> moves, MoveClipsOptions opt = {});
// Convenience: every clip by the same time delta, staying on its track.
EditResult moveClipsBy(const Project& p, IdSource& ids, std::span<const ClipRef> clips, Ticks delta,
                       MoveClipsOptions opt = {});

enum class ClipEdge : uint8_t { Start, End };
// Moves one edge of each clip by `delta` (clamped so a clip keeps ≥ 1 tick). Notes keep their absolute time; a grown
// edge overwrites neighbouring clips.
EditResult resizeClips(const Project& p, IdSource& ids, std::span<const ClipRef> clips, ClipEdge edge, Ticks delta);
// Ctrl+E: splits every given clip at every cut point strictly inside it (a time selection passes its two edges).
// Absolute time and pitch identity of every note are kept: a non-looped clip's notes go to the piece they start in
// (same ids); a looped clip's later pieces get copies of its loop content (fresh ids), each piece playing exactly
// what the original played there.
EditResult splitClips(const Project& p, IdSource& ids, std::span<const ClipRef> clips, std::span<const Ticks> at);
// Ctrl+D: copies the clips right after the selection (per the selection's overall span [min start, max end)).
// LK.1 `withAutomation` (Project::lockEnvelopes off): each copy takes the envelopes of its source range on its track
// (MoveClipsOptions::moveAutomation, copying).
EditResult duplicateClips(const Project& p, IdSource& ids, std::span<const ClipRef> clips, bool withAutomation = false);
// LK.1: every automation lane of `track` copies its envelope over [from, from + length) to start at `to` (exactly,
// curves included; the destination range overwritten), per copy in order — what a pasted clip brings along on the
// track it was copied from. One Edit (empty when the track has no envelopes there).
struct AutomationCopy {
  Ticks from = 0, to = 0, length = 0;
};
EditResult copyTrackAutomation(const Project& p, IdSource& ids, TrackId track, std::span<const AutomationCopy> copies);
// Ctrl+J: per track, merges the selected clips (and any clip between them) into one clip spanning them. Every note
// that played keeps its absolute time and pitch identity; looped content is unrolled; notes are cut where playback
// cut them (clip end, loop wrap); notes of deactivated clips come in deactivated. The first occurrence of a note
// keeps its id, repeats get fresh ids. Refused if the clips' tuning assignments differ.
EditResult consolidateClips(const Project& p, IdSource& ids, std::span<const ClipRef> clips);
// A note clip's loop brace (the clip view's ruler brace and Loop switch). bug-loop-offset: a start marker on the loop
// start moves with it while the loop stays on (clip_time.h contentStartAfterLoop): one undo step.
EditResult setClipLoop(const Project& p, ClipRef clip, ClipLoop loop);
// Ctrl+L in the clip view: loop brace = content [start, end), loop on (setClipLoop's start marker rule).
EditResult loopClipToSelection(const Project& p, ClipRef clip, Ticks contentStart, Ticks contentEnd);
// Ctrl+L in the arrangement: arrangement loop = [start, end), on.
EditResult loopArrangementToSelection(const Project& p, Ticks start, Ticks end);

// ---- Audio clips (T5.3; model.h "Samples and audio clips") ----------------------------------------------------------
// The generic clip edits above (delete, move / Alt-copy, resize, split, duplicate, time edits) take audio clips too:
// every source frame keeps the absolute time it plays at (audio_clip.h), clips move only between tracks of their kind.
// Each builder below is one Batch = one undo step; a drag is several inside one store gesture. None compiles anything
// (ChangeSet Sequence: runtime data of the clip player).

// A clip to place: `sample` names an entry of the table or of `newSamples`; the clip plays the whole file, warp Off,
// from `start` (an empty name: the sample's display name; the colour: the track's).
struct NewAudioClip {
  TrackId track;
  Ticks start = 0;
  SampleId sample;
  std::string name;
};
// Adds `newSamples` to the table (their ids drawn by the caller from the store's IdSource) and the clips (fresh ids),
// each overwriting what lies under it on its audio track (Live's drop). Several files dropped at once are one step.
EditResult addAudioClips(const Project& p, IdSource& ids, std::span<const SampleRef> newSamples,
                         std::span<const NewAudioClip> clips);
// Clip gain in dB (clamped to [kMinClipGainDb, kMaxClipGainDb]; the floor is silence).
EditResult setAudioClipGain(const Project& p, std::span<const ClipRef> clips, float gainDb);
// Transpose (Cents clamped to ±kMaxTransposeCents; Steps to ±kMaxTransposeSteps; a Ratio must be positive and within
// ±kMaxTransposeCents: InvalidArgument otherwise) and detune (clamped to ±kMaxDetuneCents). Warp Off only plays them.
EditResult setAudioClipTranspose(const Project& p, std::span<const ClipRef> clips, AudioTranspose transpose);
EditResult setAudioClipDetune(const Project& p, std::span<const ClipRef> clips, float cents);
EditResult setAudioClipsReverse(const Project& p, std::span<const ClipRef> clips, bool reverse);
// Warp Off / Re-Pitch (sourceBpm: the source tempo for Re-Pitch, clamped to [kMinBpm, kMaxBpm]; also how a Re-Pitch
// clip's source BPM is changed): the audio at each clip's start stays (audio_clip.h withWarp).
EditResult setAudioClipWarp(const Project& p, std::span<const ClipRef> clips, AudioWarp warp, double sourceBpm = 120.0);
// Fade lengths clamped to [0, clip length] (the fade-in first), curves to [−1, 1].
EditResult setAudioClipFades(const Project& p, ClipRef clip, AudioFade fadeIn, AudioFade fadeOut);
// The crossfade with the clip ending exactly at this clip's start (0 removes it; clamped to both clips' lengths).
// Refused (InvalidArgument) when there is no such adjacent clip.
EditResult setAudioClipCrossfade(const Project& p, ClipRef clip, Ticks length);
// A warped clip's loop brace in content ticks (warp Off clips have none: InvalidArgument).
EditResult setAudioClipLoop(const Project& p, ClipRef clip, ClipLoop loop);
// T6.1: the warp mode (model.h AudioWarp), each clip keeping its song-time placement and the audio at its start
// (audio_clip.h withWarp; between warped modes only the mode changes). From Off a clip is warped from the shape it has:
// the source BPM is chosen so it plays at the speed it played (its duration, any varispeed transpose included; exact
// under a constant tempo, the mean tempo over the clip otherwise) and old warp markers are dropped. One step for all.
EditResult setWarpMode(const Project& p, std::span<const ClipRef> clips, AudioWarp warp);
// T6.1: the time-stretch modes' settings (InvalidArgument out of range: model.h WarpParams).
EditResult setAudioClipWarpParams(const Project& p, std::span<const ClipRef> clips, WarpParams params);
// T6.1: warp markers of a warped clip (an Off clip: InvalidArgument). Adding pins content tick `content` to the source
// frame it plays now (nothing sounds different; a marker already there: no change). Moving marker `index` to content
// tick `content` keeps its source frame (the audio between its neighbours stretches) and clamps it strictly between
// them. Removing drops it. Every other marker keeps its content tick, so its song time stays exactly.
EditResult addWarpMarker(const Project& p, ClipRef clip, Ticks content);
EditResult moveWarpMarker(const Project& p, ClipRef clip, size_t index, Ticks content);
EditResult removeWarpMarker(const Project& p, ClipRef clip, size_t index);
// T6.8 (the audio clip view): Ctrl-drag of a marker — marker `index` pinned to source frame `sourceFrame` with its
// content tick kept (the audio under it slides), clamped strictly between its neighbours' frames and to >= 0.
EditResult slideWarpMarker(const Project& p, ClipRef clip, size_t index, double sourceFrame);
// T6.8: Live's "Warp From Here": the markers before content tick `content` stay, one sits at `content` (where the
// source plays now), the later ones go, and from there on the source is read at `bpm` (a second marker one beat later;
// with no earlier marker the clip's source BPM becomes `bpm`, so the whole clip follows it). An Off clip:
// InvalidArgument. `bpm` in [kMinBpm, kMaxBpm].
EditResult warpFromHere(const Project& p, ClipRef clip, Ticks content, double bpm);
// T6.8: "Warp as N-Bar Loop": the source the clip plays now (its loop brace when looping, else from its start for its
// length; an Off clip: its window) becomes exactly `bars` bars of 4/4 — the markers replaced by one at the region's
// start, the source BPM set so the region spans the bars, the loop on over it, the clip `bars` bars long (kept short of
// the next clip on the track: these commands never overwrite). An Off clip
// switches to `offMode` (a warped mode) first. InvalidArgument when the tempo would leave [kMinBpm, kMaxBpm].
// `bars` (any whole number, 1..1024) of the time signature at the clip's start (M6 review M11).
EditResult warpAsLoop(const Project& p, ClipRef clip, int32_t bars, AudioWarp offMode = AudioWarp::Beats);
// T6.8: auto-warp (a long sample dropped with the "Auto-Warp long samples" preference on): each warp-Off clip switched
// to `warp` at source tempo `bpm`, its length re-derived so it still plays to the file's end (short of the next clip).
// Warped clips are left alone. One step.
EditResult autoWarpClips(const Project& p, std::span<const ClipRef> clips, AudioWarp warp, double bpm);

// ---- Take lanes and comping (T6.1; model.h "Take lanes") ------------------------------------------------------------
// One undo step each. Take lanes live on MIDI and audio tracks.

// A take lane after the track's others holding copies of `clips` (fresh clip and note ids; of the track's kind),
// named `name` ("" → "Take <n>"). A recording pass ends with one (T6.7). Edit::clips = the lane's clips.
EditResult addTakeLane(const Project& p, IdSource& ids, TrackId track, std::span<const ClipSlot> clips,
                       std::string name = {});
EditResult removeTakeLane(const Project& p, TrackId track, LaneId lane);
EditResult renameTakeLane(const Project& p, TrackId track, LaneId lane, std::string name);
// Plays take `lane` instead of the main lane (invalid: the main lane again). A Sequence change: nothing compiles.
EditResult setAuditionTake(const Project& p, TrackId track, LaneId lane);
// The take's clips become the main lane, the main lane's clips the take (PromoteTake).
EditResult promoteTake(const Project& p, TrackId track, LaneId lane);
// Comping: copies what take `lane` plays in [t0, t1) into the main lane as ordinary clips (fresh ids, ClipSlot::take =
// `lane`), cutting what the main lane had there (trimmed / split as any overwrite). Every note and every source frame
// keeps its absolute time; the take is unchanged (non-destructive). On an audio track each region edge where two clips
// now meet gets a crossfade of `crossfade` ticks (centred, clamped to both clips; 0: none). Edit::clips = the pieces.
inline constexpr Ticks kCompCrossfade = kPpq / 32;  // ≈ 16 ms at 120 BPM
EditResult compRegion(const Project& p, IdSource& ids, TrackId track, LaneId lane, Ticks t0, Ticks t1,
                      Ticks crossfade = kCompCrossfade);

// T6.7: what one recording session made, committed as ONE undo step ("Record"). `samples` are added to the table (ids
// drawn by the caller). Per track, `passes` = one clip per record pass (loop recording: one per loop pass), in order,
// of the track's kind (their clip / note ids are ignored: fresh ones; audio clips warp Off, synced here). Each pass
// becomes a take lane ("Take <n>", after the track's others) and the LAST pass is also copied into the main lane
// (overwriting what lies under it; ClipSlot::take = its lane). `overdub` (MIDI tracks): no take lanes — every note goes
// into the main-lane clip under its start (content ticks), and notes under no clip into a new clip per gap between the
// main lane's clips (spanning the recorded passes' range within the gap, and those notes). VP.10: a pass's note curves
// (NoteClip::curves: the recorded pitch bends) go with their notes either way. AR.1: `automation` (below) is written in
// the same step. GR.6 / GR.12: every recorded MIDI note (overdub or take: start, end, curve points) goes through the
// inverse of its track's groove (region_groove.h: R⁻¹ of the played song tick), and `quantize` (> 0:
// RecordSettings::recordQuantize; the caller leaves an overdubbed pass's starts unsnapped) then snaps each start to
// the song grid of that many ticks, ON THE WRITTEN TICKS (a swung played note lands on the written grid and plays
// swung; ends kept); a take's starts are snapped by `quantize` too, on the written ticks inside its pass (the caller leaves every start unsnapped);
// recorded automation goes through the inverse of the automation warp its lane follows. Errors: unknown tracks,
// clips of the wrong kind, invalid note curves, a parameter that cannot have a lane.
struct RecordedTrack {
  TrackId track;
  std::vector<ClipSlot> passes;
  bool overdub = false;
  Ticks quantize = 0;  // GR.2 / GR.6: record quantize on the written ticks (see above)
};
// AR.1 (docs/plans/TU.md "AR.1"): automation written while recording (Automation Arm on), committed in the same "Record"
// step. One touch of a parameter: its values at song ticks in the order they were set (`samples`: tick, value; ids
// ignored; ticks never decrease; on one tick the last value counts). A touch held by a gesture (a knob drag) ends at
// `end` (its release, >= the last sample): it overwrites the lane over [first sample, end], the existing envelope
// plays again from `end`. A `latch` touch (one edit outside a gesture: a click, a typed value) holds its value up to the
// lane's next point after it (none: for good). The samples are thinned first: the fewest that keep the touch's
// polyline within `tolerance` (the parameter's unit) of every sample.
struct RecordedTouch {
  std::vector<Breakpoint> samples;
  Ticks end = 0;
  bool latch = false;
};
// One parameter's touches, in the order they happened (a later touch overwrites an earlier one where they overlap, as
// loop passes do). The lane is the parameter's existing one (wherever it is), else a new lane on its home: a track
// param's own track, a device / wire param's laneHome, a tuning param's `home` (any track); a new lane holds `before`
// (the value before the first touch) up to the first touch. `paramName`: a DeviceParam's name (AutomationLane::paramName).
struct RecordedAutomation {
  ParamRef param;
  std::string paramName;
  TrackId home;
  double before = 0.0;
  double tolerance = 0.0;
  std::vector<RecordedTouch> touches;
};
// The fewest of `samples` (ticks increasing) whose polyline stays within `tolerance` of every sample (Ramer–Douglas–
// Peucker on the value axis; the first and last always kept). tolerance <= 0 keeps every value change.
std::vector<Breakpoint> thinAutomation(std::span<const Breakpoint> samples, double tolerance);
// MM.1: the command that sets param `r` to `value` — what a mapped controller's move dispatches (model.h "Control
// mappings"). `value` in the param's units (a DeviceParam: its knob position; `param` its name); a groove param sets
// that layer in every section of the groove. nullopt: nothing names it (paramTargetExists).
std::optional<Command> paramValueCommand(const Project& p, const ParamRef& r, std::string_view param, double value);
// BR.AI: the fewest of `samples` (ticks increasing) whose envelope — each segment with its own Breakpoint::curve
// (pq/core/automation_curve.h), the one that minimises its largest error — stays within `tolerance` of every sample.
// The error is measured through `display` (a value → the units the tolerance is in: a Log / Db lane's display position;
// empty: the values themselves). Segments are taken greedily from the start, each as long as it can be (the fewest
// for a stroke whose every sub-stroke of a fitting one fits too). The first and last samples are always kept (a kept
// point is its sample with the fitted curve; the last keeps its own). O(log) curve searches per segment, each over it.
std::vector<Breakpoint> fitAutomation(std::span<const Breakpoint> samples, double tolerance,
                                      const std::function<double(double)>& display = {});
struct RecordingCommit {
  std::vector<SampleRef> samples;
  std::vector<RecordedTrack> tracks;
  std::vector<RecordedAutomation> automation;  // AR.1
};
EditResult commitRecording(const Project& p, IdSource& ids, const RecordingCommit& commit);

// ---- Render edits (FZ.4; docs/plans/RB.md D5, "### FZ.4") ---------------------------------------------------------
// The app renders first — a frozen track's render, a track's own contribution, an audio track's clip player — into a
// WAV file, then builds one of these from it: one Batch, one undo step. `sample` is the file's table entry (id drawn by
// the caller from the store's IdSource; added unless the table holds that id; its rate is the render's). A REGION
// [start, end) becomes a warp-Off clip at `start` (gain 0 dB, no fades, no edge declick: AudioClip::noEdgeFade; name: the sample's display name; colour: the
// track's) playing file frame samples(t) − samples(origin) at tick t — the tempo map's tick → sample at the sample's
// rate — so the clips together play the render exactly where it was rendered: song sample k plays file frame
// k − samples(origin). Regions are sorted, disjoint, end > start ≥ origin. Errors: unknown tracks, a track of another
// kind, bad regions, a bad sample entry.
struct RenderRegion {
  Ticks start = 0, end = 0;
};
// Flatten (D5): a frozen (or not) MIDI or audio track becomes an AUDIO track in place — id, name, colour, mixer, sends,
// routing, mixer lanes and tuning lanes stay — playing `regions` of the render (origin: tick 0). FZ.x-fix (Q258): the
// blocks a frozen track keeps running because their output reaches another track (lower.h frozenKeep: with what feeds
// them on the track, and their enclosing groups) STAY, with their device lanes, the cables among them and those to
// and from other tracks, so every other track sounds the same; their cables into its own mixer go (that is in the
// render). Every other block goes (its cables and device lanes with it), and its clips, take lanes and the cables from
// its source; it is unfrozen; a fresh main link source → mixer is made; cables from other tracks into its mixer stay.
// Refused (flattenable) while its own notes / audio still play another track — a cable from its source into another
// track, or into a kept block (an instrument group kept for a member) — since a flattened track has neither.
// Selection: the track and its new clips.
EditResult flattenTrack(const Project& p, IdSource& ids, TrackId track, const SampleRef& sample,
                        std::span<const RenderRegion> regions);
// Whether flattenTrack can flatten `track` (whatever render it gets): its errors that do not depend on the render.
Status flattenable(const Project& p, TrackId track);
// Bounce to New Track: a new audio track right after `track` among its siblings ("<name> Bounce", its colour, its
// mixer — volume, pan, pan law, mute, sends, output, Track Delay; not solo, arm, monitoring or inputs) playing
// `regions` of the render (file frame 0 = tick `origin`); `track` is deactivated in the same step. Selection: the new
// track and its clips. Errors: `track` is not a MIDI or audio track.
EditResult bounceToNewTrack(const Project& p, IdSource& ids, TrackId track, const SampleRef& sample, Ticks origin,
                            std::span<const RenderRegion> regions);
// Consolidate on audio tracks: per track, what lies in [start, end) is replaced by one clip of its render (file frame 0
// = tick `start`; clips across the edges are trimmed there, as any clip placed over them). Selection: the new clips.
struct ConsolidatedAudio {
  TrackId track;
  SampleRef sample;
};
EditResult consolidateAudio(const Project& p, IdSource& ids, std::span<const ConsolidatedAudio> tracks, Ticks start,
                            Ticks end);

// ---- Notes -----------------------------------------------------------------------------------------------------

// The JI structure copied notes come from (T7.13): the groups and written identities of the source clip, or of a
// clipboard that kept them.
struct JiSource {
  std::span<const JiGroup> groups;
  std::span<const NoteWritten> written;
};
// Adds notes (fresh ids are assigned). Returns their keys. `curves` (a paste): the curves of the SOURCE notes,
// matched by the `id` each given note still carries (any order; the id is otherwise ignored): the new note gets a copy.
// T7.13 `ji` (a paste): a given note anchored to another GIVEN note (by the ids they carry) is anchored to its copy; a
// source group whose anchor and at least one member are among the given notes is copied (fresh id, same index and
// warps; Edit::jiGroups), and a copied member keeps its written identity. VP.1: a note that does not fit the clip's mode
// (a paste from a clip of the other mode, a degree drawn in a MIDI clip) is converted to it first (clip_mode.h
// notesForClip: into a MIDI clip the nearest key + residual, out of one the key's identity).
EditResult addNotes(const Project& p, IdSource& ids, ClipRef clip, std::span<const Note> notes,
                    std::span<const NoteCurves> curves = {}, const JiSource& ji = {});
EditResult deleteNotes(const Project& p, ClipRef clip, std::span<const NoteKey> notes);

// Identity-aware pitch steps (SPEC §6.1 microtonal Up/Down, T3.6).
enum class StepUnit : uint8_t {
  Grid,    // Up/Down: one display-grid step
  Equave,  // Shift+Up/Down: one equave
};
struct GroupStepFundamental {
  NoteId anchor;
  tuning::Rational fundamental{1};  // 1 / (index · m): doc::groupFundamental
};
// Every group of the clip (whose anchor is in it), sorted by anchor. O(groups · notes).
std::vector<GroupStepFundamental> groupStepFundamentals(const NoteClip& clip);
struct PitchStepContext {
  const tuning::Tuning* tuning = nullptr;     // the clip's effective tuning (required for Degree/Cents/Ratio-equave)
  const tuning::Edo* displayGrid = nullptr;   // optional EDO overlay (SPEC §3.2): Cents notes step on its lines
  // Reference-anchored Ratio notes: the clip's virtual fundamental (doc::virtualFundamental, T3.6-fix1); nullopt =
  // each note's own fundamental 1/d.
  std::optional<tuning::Rational> fundamental;
  // T7.13: the members of JI groups step on their group's harmonics: each group's fundamental as a ratio to its
  // anchor (groupStepFundamentals(clip)), sorted by anchor. A Ratio anchored to a note that is no group's anchor
  // steps on its own fundamental 1/d.
  std::span<const GroupStepFundamental> groups;
};
// One note's pitch after `steps` steps (negative = down). nullopt = the note cannot move that way (left unchanged):
//   Degree   Grid: ±1 degree of the tuning (one EDO step / one scale or MOS degree), carrying into the equave.
//            Equave: equave ± 1.
//   Cents    Grid: to the next display-grid line above/below (a line within 1e-6 ¢ counts as "on" it). The lines
//            are every degree of the tuning in every equave (degree d of equave e at centsOf(d, e), stretch
//            included), or the displayGrid EDO's steps if one is given. Equave: ± the tuning's equave in cents.
//   Ratio    Grid: next harmonic of the fundamental F' = gcd(n/d, F) (the largest fundamental the note and F are both
//            harmonics of; F = 1/D gives 1/lcm(d, D); without F: 1/d): n/d = m·F' → (m ± 1)·F', so on F = 1/4
//            5/4 → 6/4 (= 3/2) → 7/4. Fails below the first harmonic (m ± steps < 1).
//            Equave: × / ÷ the tuning's equave ratio (exact for EDO ratio equaves and Scala ratio equaves; a cents
//            equave within 0.001 ¢ of a ratio p/q with p, q ≤ 64 uses that ratio; otherwise fails).
//            A member of a JI group (anchored to its anchor; ctx.groups): F = the group's fundamental, so Up / Down is
//            the next / previous harmonic of the group (4:5:6, Up on the 6 → 7).
//   Key      (VP.1, a Midi clip) Grid: ±1 key; Equave: ±12 keys; the detune kept; fails outside 0 … 127.
std::optional<tuning::PitchId> stepPitch(const tuning::PitchId& pitch, int32_t steps, StepUnit unit,
                                         const PitchStepContext& ctx);

// Moves notes in time by `dt` and in pitch by `steps` display-grid steps (stepPitch). A note whose pitch cannot
// step keeps its pitch (it still moves in time).
// Both step reference-anchored Ratio notes on the clip's virtual fundamental (doc::virtualFundamental) and record in
// the same Batch (SetClipFundamental) the fundamental each stepped note was on when that is finer than its new
// reduced denominator (a HarmonicStep), so 5/4 → 3/2 → 7/4 keeps 1/4 (T3.6-fix1, Q40). T7.16a (M7 review H2 / M4):
// JI groups move as chords — a member whose anchor moves too keeps its ratio (it follows the anchor) and its written
// identity steps by the same amount, as does an anchor's own and those of its members that were not selected (they
// follow it in JI); a member stepped without its anchor goes to the next
// harmonic of its group and is re-written as the tuning's nearest step to its new pitch (a group Back to Tuning: it
// is the tempered note it sounds as, its written identity stepped, and leaves the group). SetNotesWritten in the same
// Batch. bug-ji-input: a group's ANCHOR moved without every member of its group moves alone, as a member: in pitch the
// group is first re-anchored (reanchorJiGroup, same Batch) onto its lowest staying member with that member's number —
// every staying note keeps its pitch, number and group, the fundamental stays — and the moved note then steps as a
// member does (the next harmonics; Back to Tuning: rows, out of the group); in time alone the group's warps stay where
// they are in the clip (shiftedWarps). InvalidArgument when no staying member has a number to carry the group.
EditResult moveNotes(const Project& p, ClipRef clip, std::span<const NoteKey> notes, Ticks dt, int32_t steps = 0,
                     const tuning::Edo* displayGrid = nullptr);
// Up/Down (unit Grid) and Shift+Up/Down (unit Equave), using the clip's effective tuning.
EditResult transposeNotes(const Project& p, ClipRef clip, std::span<const NoteKey> notes, int32_t steps,
                          StepUnit unit, const tuning::Edo* displayGrid = nullptr);
enum class NoteEdge : uint8_t { Start, End };
// Moves one edge of each note by `delta`; the other edge stays (length ≥ 1 tick).
EditResult resizeNotes(const Project& p, ClipRef clip, std::span<const NoteKey> notes, NoteEdge edge, Ticks delta);
// Sets a property on every note (value clamped to the property's range: velocity [1, 127], release [0, 127],
// chance [0, 1], velocity range [−127, 127]; Enabled: ≠ 0 enables).
EditResult setNotesProperty(const Project& p, ClipRef clip, std::span<const NoteKey> notes, NoteProperty prop,
                            float value);
// Adds `delta` to the property of every note (clamped per note), e.g. a velocity drag over a selection.
EditResult offsetNotesProperty(const Project& p, ClipRef clip, std::span<const NoteKey> notes, NoteProperty prop,
                               float delta);
// Ctrl+U: quantizes note starts (and ends in StartEnd mode) to `grid` (pq::quantize). The grid is evaluated at
// content tick + gridOrigin (0 = the clip's own bar grid; clip.start − clip.contentStart = the arrangement grid).
// An empty `notes` span quantizes every note of the clip.
EditResult quantizeNotes(const Project& p, ClipRef clip, std::span<const NoteKey> notes, const Grid& grid,
                         Ticks gridOrigin = 0, int amountPercent = 100, QuantizeMode mode = QuantizeMode::StartOnly);
// Ctrl+D in the clip view: copies the notes `offset` ticks later (0 = the selection's span, max end − min start).
// A copy has its source's curves. T7.13: a copied member whose anchor is copied too is anchored to the copy, and the
// group is copied with them (fresh id; Edit::jiGroups); a member copied without its anchor stays in its group.
EditResult duplicateNotes(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes,
                          Ticks offset = 0);
// BR.AK (Live's Legato / ×2 / ÷2 and an Arpeggiate). Each acts on `notes`, or on every note of the clip when `notes` is
// empty, and is one undo step.
// Legato: each note ends where the next LATER start of the set is (the notes of a chord end together); the notes that
// start last keep their length.
EditResult legatoNotes(const Project& p, ClipRef clip, std::span<const NoteKey> notes);
// Time × num / den (1 … kMaxTimeScale each) from the set's earliest start (the whole clip: from the earlier of that and
// the loop start — the content start when the clip does not loop). Starts and ends are scaled (exact integer rounding,
// half up; a length stays ≥ 1 tick), and so is everything counted in ticks on the notes: their drawn pitch / pressure /
// timbre curves, bend lengths, vibrato onset / fades / end (a Beats-rate vibrato's rate by den / num, clamped), and the
// warps of the JI groups whose anchor is in the set. The whole clip: its loop start and end too. ×2 then ÷2 is exact.
inline constexpr int32_t kMaxTimeScale = 64;
EditResult scaleNotesTime(const Project& p, ClipRef clip, std::span<const NoteKey> notes, int32_t num, int32_t den);
// Arpeggiate: every CHORD of the set (≥ 2 notes with one start) becomes one voice over the chord's span [start, its
// latest end): slots at the chord's start and then every `step.ticks` (> 0), or — step.ticks == 0 — at the lines of
// `step.grid` (evaluated at content tick + step.gridOrigin; an Off grid: InvalidArgument) inside the span; each slot
// plays the chord's notes in pitch order (`order`, cycling) and lasts to the next slot. A chord's notes are reused for
// their first slot (moved; a JI group's warps whose anchor moves stay where they are in the clip), later slots are
// copies (curves and JI as duplicateNotes), notes left without a slot are deleted (as deleteNotes). At most
// kMaxArpNotes notes made. Single notes are left alone.
enum class ArpOrder : uint8_t { Up, Down };
struct ArpStep {
  Ticks ticks = 0;           // > 0: a fixed step (e.g. kPpq / 5); 0: the grid's lines
  const Grid* grid = nullptr;
  Ticks gridOrigin = 0;
};
inline constexpr size_t kMaxArpNotes = 1u << 16;
EditResult arpeggiateNotes(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes,
                           const ArpStep& step, ArpOrder order = ArpOrder::Up);

// SPEC §3.1 explicit identity conversions. Degree and Ratio (reference-anchored) → Cents: the exact same pitch
// ("freeze"). Ratio/Cents → Degree: the nearest degree of the clip's tuning ("snap"). Degree/Cents → Ratio (T3.19):
// the simplest ratio (smallest denominator, the Stern–Brocot node nearest the root) within ratioSnapTolerance of the
// pitch, reference-anchored, so Degree → Ratio → Degree returns the same degree. Notes anchored to other notes (the
// members of JI groups: ops::removeJiGroup / untuneJiGroup detach them) are left alone. Curves stay (ids do not change).
EditResult convertNotes(const Project& p, ClipRef clip, std::span<const NoteKey> notes, tuning::PitchKind to);
// VP.1 (model.h "MIDI clip mode"): switches a note clip between Hz and MIDI, one undo step (SetClipMode; nothing when
// it already is in `to`): clip_mode.h clipInMode — Hz → MIDI the nearest key + residual, the originals kept; MIDI → Hz
// the originals back for untouched notes. `clamped` (optional): the notes put on an edge key (for the status line).
EditResult convertClipMode(const Project& p, ClipRef clip, NoteClipMode to, uint32_t* clamped = nullptr);
// Sets every note's pitch identity to `pitch` (a type-in, T3.19). A Ratio must be positive. A note whose pitch changes
// loses its written identity (T7.13).
EditResult setNotesPitch(const Project& p, ClipRef clip, std::span<const NoteKey> notes, const tuning::PitchId& pitch);

// The simplest positive ratio in [lo, hi] (smallest denominator, then numerator: the first Stern–Brocot node inside
// the interval), or nullopt (lo ≤ 0, hi < lo, or terms beyond 2^40). Exact integer arithmetic on the continued-fraction
// terms of the interval's ends; at most 64 terms. 2^(385/1200) … 2^(415/1200) → 5/4.
std::optional<tuning::Rational> simplestRatioBetween(double lo, double hi) noexcept;
// The simplest ratio within ±toleranceCents of `cents` (above the reference).
std::optional<tuning::Rational> simplestRatioNear(double cents, double toleranceCents) noexcept;
// How far a ratio snapped from a pitch may lie from it (T3.19): 0.45 × the smaller step to the neighbouring degrees of
// the tuning (so it stays nearer its degree than any other), clamped to [kRatioSnapMinCents, kRatioSnapMaxCents].
inline constexpr double kRatioSnapMinCents = 0.05;
inline constexpr double kRatioSnapMaxCents = 20.0;  // 12-EDO's 900 ¢ → 5/3 (15.6 ¢ off), 300 ¢ → 6/5
double ratioSnapTolerance(const tuning::Tuning& t, double cents) noexcept;

// ---- JI groups, warps and note curves (T7.13; model.h "JI groups, warps and note curves"; plan M7 R1–R4) -----------
// Every builder is one undo step. `Edit::jiGroups` names the group it made or changed; `Edit::notes` its notes.

// "Is Harmonic N": the note becomes the frozen anchor of a JI group with that index (1 … kMaxHarmonicIndex); its
// identity and pitch do not change. A note that already anchors a group: the group's index is set. Notes drawn on its
// guides are Ratio notes anchored to it (addGroupNote). Errors: NotFound (the note), InvalidArgument (the index).
EditResult makeJiGroup(const Project& p, IdSource& ids, ClipRef clip, NoteKey anchorNote, uint32_t index);
// T7.14 ("Is Harmonic N" on a note that already is a MEMBER; QUESTIONS Q297 b): `member` becomes the group's anchor
// with index `index`. Every note keeps the pitch it has in JI: the member is frozen at its JI pitch (the exact
// reference-anchored Ratio when the old anchor's pitch is one, else Cents; it keeps its written identity, which a
// group Back to Tuning plays: T7.16a M4), the old anchor becomes a member (the inverse ratio; what it was — Degree /
// Cents / reference Ratio — is remembered as its written identity, so Back to Tuning restores it) and the other
// members are re-expressed against the new anchor (ratio / the member's ratio). The group keeps its id and its warps
// (where they are in the clip: shifted to count from the new anchor); the numbers re-derive (groupHarmonics). Errors:
// NotFound (the group, the note), InvalidArgument (the index, the note is not a member of the group, a ratio out of
// range, a pitch that does not resolve).
EditResult reanchorJiGroup(const Project& p, ClipRef clip, JiGroupId group, NoteKey member, uint32_t index);
// Removes the group; its members keep sounding where they are: in JI (a tuned group) the exact reference-anchored
// Ratio when the anchor's pitch is one, else Cents; in a group Back to Tuning what they are written as (the anchor
// too). Their written identities are dropped.
EditResult removeJiGroup(const Project& p, ClipRef clip, JiGroupId group);
// T7.16a (M7 review M1 / M3): Tune to JI as a state the group keeps (model.h JiGroup::tuned). tuned = false ("Back
// to Tuning"): every note of the groups with a written identity sounds as written, exactly; a member without one
// (drawn on the guides, typed as a proportion, added at a ratio) is given the tuning's nearest step to its JI pitch as
// its written identity; the reading (the members' ratios, the index) and the warps stay. tuned = true: the same
// reading and warps sound again. Edit::jiGroups = the groups, Edit::notes = their notes. Errors: NotFound.
EditResult setJiGroupsTuned(const Project& p, ClipRef clip, std::span<const JiGroupId> groups, bool tuned);
// setJiGroupsTuned(p, clip, {group}, false).
EditResult untuneJiGroup(const Project& p, ClipRef clip, JiGroupId group);

// A reading of a chord as a proportion: one term per distinct pitch, ascending (the lowest first), in lowest terms.
struct JiCandidate {
  std::vector<int64_t> terms;
  double error = 0.0;  // cents: the sum over the pitches of how far the proportion is from what is written
  double worst = 0.0;  // cents: the largest of them
  double score = 0.0;  // what the list is ranked by (lower first): the mean error per pitch + kTuneToJiSimplicity ·
                       // the mean Tenney height log2(n · d) of the intervals between every two terms
  friend bool operator==(const JiCandidate&, const JiCandidate&) noexcept = default;
};
// A term may lie this far from the written pitch: admits the septimal readings of 12-EDO (7/4 is 31.2 ¢ from its
// minor seventh, 7/6 33.1 ¢ from its minor third) and nothing coarser.
inline constexpr double kTuneToJiToleranceCents = 34.0;
// Cents of mean error one doubling of the mean interval height is worth. Above 5.5 a 12-EDO dominant seventh reads
// 4:5:6:7 before 20:25:30:36 (nearer, but 36/25 and 9/5 are taller than 7/5 and 7/4), a minor triad 10:12:15 before
// 16:19:24 (nearer, prime 19) and 6:7:9; small enough that a clearly nearer reading still wins.
inline constexpr double kTuneToJiSimplicity = 12.0;
inline constexpr size_t kMaxJiCandidates = 8;
inline constexpr int64_t kMaxJiCandidateBase = 128;  // the lowest term of a proportion that is searched for
struct TuneToJiOptions {
  // The proportion to use (one term per distinct pitch of the notes, ascending, as a chooser lists them; it need not
  // be in lowest terms: 8:10:12 declares the anchor harmonic 8). Empty: the best candidate.
  std::vector<int64_t> proportion;
};
// The readings of the notes as a chord, best first (at most kMaxJiCandidates): the lowest note is the anchor (term
// a₀), every other distinct pitch the nearest whole term a₀ · 2^(cents / 1200) within kTuneToJiToleranceCents; a note
// that already is an exact ratio to the lowest (a Ratio anchored to it, or both exact ratios of the reference) keeps
// that ratio in every reading. A note that was tuned before (it has a written identity) is read as it was written, so
// the list is the same before and after tuning. 12-EDO C–E–G–B♭: 4:5:6:7, 20:25:30:36, …; a minor triad: 10:12:15,
// 6:7:9, 16:19:24. Empty: no reading within the tolerance. Errors: NotFound, no notes, an unresolvable note.
Result<std::vector<JiCandidate>> tuneToJiCandidates(const Project& p, ClipRef clip, std::span<const NoteKey> notes);
// "Tune to JI": the notes become ONE JI group. Its anchor is the lowest note (lowest pitch as written, then earliest):
// it keeps its identity and its Hz (a note that was a member of another group gets back what it was written as, else
// its exact pitch). Every other note becomes a Ratio member anchored to it — the proportion's term over the anchor's —
// and remembers what it was written as (NoteClip::written; a note that already had a written identity keeps it, a
// note that already was an exact ratio to the anchor has none and stays as it is). The group's index is the anchor's
// term. The lowest note's own group, when it has one, is the group (its id and warps are kept: choosing another
// proportion re-tunes it; it is tuned again, T7.16a). Without options.proportion: the best candidate, else each
// note's simplest ratio within ratioSnapTolerance. Two notes on one chain of note anchors keep their exact ratio (M9).
// Errors: NotFound, InvalidArgument (no notes, a proportion of another size or not ascending, a lowest term beyond
// kMaxHarmonicIndex, no proportion found).
EditResult tuneToJi(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes,
                    const TuneToJiOptions& options = {});
// T7.16a (M7 review M6): several chords at once (Ctrl+A over a progression), one undo step. Each chord of two or more
// notes that are not all of one group is tuned as tuneToJi with its best reading; a chord whose notes all belong to
// one group Back to Tuning tunes that group again (its own reading and warps, setJiGroupsTuned); one whose notes all
// belong to one tuned group stays as it is. The chords' notes must be distinct.
EditResult tuneChordsToJi(const Project& p, IdSource& ids, ClipRef clip, std::span<const std::vector<NoteKey>> chords);

// Where a new member goes: an exact ratio to the anchor, or (harmonic > 0) that harmonic of the group as it is
// numbered now (groupHarmonics: harmonic / the anchor's number).
struct GroupNotePitch {
  tuning::Rational ratio{1};
  int64_t harmonic = 0;
};
// "Add Note at Ratio…" / drawing on a guide: one new Ratio note anchored to the group's anchor. Edit::notes = it.
EditResult addGroupNote(const Project& p, IdSource& ids, ClipRef clip, JiGroupId group, const GroupNotePitch& pitch,
                        Ticks start, Ticks length, float velocity = 100.0f);
// Walk: every member's harmonic number and the anchor's shift by `steps` with the anchor's pitch fixed (22:26:30, −1 →
// 21:25:29: the index becomes 21, the members 25/21 and 29/21). Written identities and warps stay. Refused
// (InvalidArgument) when a number would fall below 1, the anchor's beyond kMaxHarmonicIndex, or a member has no number.
EditResult walkJiGroup(const Project& p, ClipRef clip, JiGroupId group, int32_t steps);
// A typed proportion as regular notes: one note per term over [start, start + length), the lowest the anchor at
// `bottomPitch` (any identity a note may have), the others Ratio members term / terms[0]; one group with index
// terms[0]. Terms: 1 … kMaxProportionTerms of them, strictly ascending, each ≥ 1, terms[0] ≤ kMaxHarmonicIndex.
// Edit::notes in term order, Edit::jiGroups = the group.
inline constexpr size_t kMaxProportionTerms = 64;
EditResult proportionNotes(const Project& p, IdSource& ids, ClipRef clip, Ticks start, Ticks length,
                           const tuning::PitchId& bottomPitch, std::span<const int64_t> terms, float velocity = 100.0f);
// Replaces the group's warps (model.h JiWarp: group ticks from the anchor's start, strictly ascending, alternating,
// glides not overlapping).
EditResult setJiWarps(const Project& p, ClipRef clip, JiGroupId group, std::vector<JiWarp> warps);

// Sets (empty: removes) a note's pitch curve: cents offsets over ticks from the note's start (NoteCurves).
EditResult setNoteCurve(const Project& p, ClipRef clip, NoteKey note, std::vector<Breakpoint> pitch);
// T7.11a (Q289 b; model.h NoteBend): the note glides in from (edge Start: NoteCurves::bendIn) or out to (edge End:
// bendOut) the pitch of note `other` of the same clip over `length` ticks (clamped to [1, the note's length]) with
// `shape`. The far end is derived from the two notes' current pitches wherever the curve is read, so nothing needs
// re-doing when either note moves. An invalid `other` (or length ≤ 0) removes that edge's bend. The free curve
// (NoteCurves::pitch) is untouched. Errors: NotFound (the note, `other`), InvalidArgument (`other` is the note itself,
// an invalid shape).
EditResult setNoteBend(const Project& p, ClipRef clip, NoteKey note, NoteEdge edge, Ticks length, GlideShape shape,
                       NoteId other);
// bug-bend-shape: the length and shape of bends that are there (the roll's bend shape node), on any number of notes:
// each keeps its neighbour (`other`); the length is clamped to [1, the note's length]. An edit of a note with no bend
// on that edge does nothing; both edges of one note may be named (one record). One SetNoteCurves: one undo step.
// Edit::notes = the notes named. Errors: NotFound (a note), InvalidArgument (an invalid shape, a note + edge named
// twice).
struct NoteBendShapeEdit {
  NoteKey note;
  NoteEdge edge = NoteEdge::End;
  Ticks length = 1;
  GlideShape shape;
};
EditResult shapeNoteBends(const Project& p, ClipRef clip, std::span<const NoteBendShapeEdit> edits);
// T7.14 (model.h NoteVibrato): sets each note's vibrato (depth 0: removes it); the free curve and the bends are
// untouched. Values are clamped to their ranges (depth to ±kMaxVibratoCents, negative = inverted; the rate to its unit's range, the
// onset to [0, the note's length − 1], an end at or beyond the note's end is stored as 0 = "the note's end", the
// fades to the vibrato's span). One SetNoteCurves: one undo step for any number of notes. Edit::notes = the notes.
// Errors: NotFound (a note), InvalidArgument (a value that is not finite, two entries for one note).
struct NoteVibratoEdit {
  NoteKey note;
  NoteVibrato vibrato;
};
EditResult setNoteVibrato(const Project& p, ClipRef clip, std::span<const NoteVibratoEdit> edits);
// Removes both bends of each note (the free curves and vibratos stay). Notes without bends are skipped; one undo step.
EditResult clearNoteBends(const Project& p, ClipRef clip, std::span<const NoteKey> notes);
// A copy of a note clip with fresh clip, note and JI group ids, whatever names a note re-pointed to its copy (note
// anchors, group anchors, written identities, harmonic steps, curves and bends): what every clip copy / paste /
// duplicate uses.
NoteClip cloneNoteClip(const NoteClip& c, IdSource& ids);

// ---- Grooves (GR.2 / GR.12 / GL.4 / GL.5; model.h "Grooves", docs/plans/BR14.md "GL.5") ------------------------
// A groove is a named project groove (GrooveSlot); tracks use it by assignment (Inherit → parent group → Master).
// Section edits target GROOVES (every track using one plays the edit).
// Adds `section` (layers normalised) to groove `g`: the range is snapped to whole section periods from range.start (the
// end to the nearest whole period, at least one) and replaces what it covers — a section it partly covers keeps its
// WHOLE cycles outside the new range, in their phase (a cycle the new range cuts is dropped: identity there), one it
// covers entirely goes. DF.1 (ticket 2026-12-14_23-48-34): a disabled groove is switched ON in the same step — a
// groove edited where it cannot be heard was never the intent (the Master starts disabled). One SetGroove. Errors: no
// layer with period ≥ 2 and ≥ 2 divisions, start < 0, no such groove.
EditResult addGrooveSection(const Project& p, GrooveId g, GrooveSection section);
// Removes groove `g`'s section starting at `start`. NotFound when there is none.
EditResult deleteGrooveSection(const Project& p, GrooveId g, Ticks start);
// The same section written to several grooves in ONE step (the strip's set): each groove's section at `removeStart`
// goes (the one being replaced; nullopt: none), then `tmpl` is added by addGrooveSection's rules (a disabled groove is
// switched on). One SetGroove per
// groove that changes, labelled `label` (an empty edit when nothing changes). The first refusal is returned as is.
EditResult setGrooveSections(const Project& p, std::span<const GrooveId> grooves, std::optional<Ticks> removeStart,
                             const GrooveSection& tmpl, std::string label);
// GL.4: THE write path of every groove editor (the arrangement's strip and rows, the circuit's groove block, the piano
// roll's Groove lane): `section` as the editor shows it (stored in each of `grooves` at section.range.start, or a draft
// not in the document yet) with its layer `layer` set to `groove` (grooveSectionWithLayer: one re-snap rule) replaces
// the grooves' sections there (setGrooveSections). A layer with period < 2 or < 2 divisions turns that layer OFF; when
// neither layer is left the sections there go (a draft: an empty edit).
EditResult setGrooveLayer(const Project& p, std::span<const GrooveId> grooves, const GrooveSection& section, GrooveLayer layer,
                          const Groove& groove, std::string label);
// `cur` with layer `layer` set to `g` (normalised; period < 2 or < 2 divisions: that layer off), the layers normalised
// and the range re-snapped when the section period changes: same start, the same length in whole section periods.
GrooveSection grooveSectionWithLayer(const GrooveSection& cur, GrooveLayer layer, const Groove& g);
// GL.5: the tracks (any kind; a group's members that Inherit follow it) assigned `a` in ONE step (one SetTrackGroove
// per track that changes). Edit::tracks = the tracks.
EditResult assignGroove(const Project& p, std::span<const TrackId> tracks, GrooveAssignment a, std::string label = "Track Groove");
// A new named groove ("Groove A", "Groove B", …), empty and enabled — or (`from`) an independent copy of a groove
// (its sections; enabled; "<name> Copy", a copy of the Master gets the next free name) — assigned to `assignTo` (Main),
// in ONE step. Edit::grooves = its id.
EditResult newGroove(const Project& p, IdSource& ids, const GrooveSlot* from, std::span<const TrackId> assignTo,
                     std::string label = "New Groove");
std::string nextGrooveName(const Project& p);
// A groove switched on / off (off: it plays straight, its sections kept).
EditResult setGrooveEnabled(const Project& p, GrooveId g, bool on);
// A groove deleted; the tracks assigned it inherit again (one step). Not the Master.
EditResult removeGroove(const Project& p, GrooveId g);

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

// ---- Automation ------------------------------------------------------------------------------------------------

// Adds one breakpoint (value clamped to the parameter's range, curve to [−1, 1]).
EditResult addBreakpoint(const Project& p, IdSource& ids, TrackId track, LaneId lane, Ticks tick, double value,
                         float curve = 0.0f);
// Moves breakpoints by (dt, dv) (values clamped per point).
EditResult moveBreakpoints(const Project& p, TrackId track, LaneId lane, std::span<const BreakpointId> points,
                           Ticks dt, double dv);
EditResult deleteBreakpoints(const Project& p, TrackId track, LaneId lane, std::span<const BreakpointId> points);
// Alt-drag: curvature of the segment that starts at `point` (clamped to [−1, 1]).
EditResult setSegmentCurve(const Project& p, TrackId track, LaneId lane, BreakpointId point, float curve);

enum class ShapeKind : uint8_t { RampUp, RampDown, Sine, Triangle, Square, Saw };
struct ShapeParams {
  ShapeKind kind = ShapeKind::Sine;
  double low = 0.0;   // parameter units (clamped to the parameter's range)
  double high = 1.0;
  int32_t cycles = 1;  // periods over the range (ramps ignore it), ≥ 1
};
// Replaces the envelope over [start, end) with a shape; the envelope outside the range is unchanged (exact).
// Sine uses 16 linear segments per cycle; Square and Saw use jumps.
EditResult insertShape(const Project& p, IdSource& ids, TrackId track, LaneId lane, Ticks start, Ticks end,
                       const ShapeParams& shape);
// BR.AE (draw mode): replaces the envelope over [stroke.front().tick, stroke.back().tick] with `stroke` (ticks never
// decreasing, at least two different; values clamped to the parameter's range; ids ignored: fresh ids in order, so
// same-tick steps keep their order; BR.AI: each point's curve kept, clamped to [−1, 1], the last one's 0: the stroke
// ends there); the envelope outside the range is unchanged (exact). One Batch.
EditResult drawAutomation(const Project& p, IdSource& ids, TrackId track, LaneId lane, std::span<const Breakpoint> stroke);

// ---- The main path (TX.all-free, SPEC §15 2026-11-03 "everything is free; the chain is just cables"; main_path.h) ----
// A track's blocks are a set and its audio path is its wires. These builders rewire it; each is one Batch = one undo
// step. A SLOT is a place on the main path: 0 right after the source, n after its n-th block (kAppend: last, before the
// mixer). kOffPath: a block added without wiring it (placed freely: the node menu, the free rack).
inline constexpr uint32_t kOffPath = 0xFFFFFFFEu;
// Wires every track that has no main link at all (none from its source's main port, none into its mixer) in series:
// its source → its blocks in list order (group members apart) → its mixer — exactly what the schema 16 → 17 migration
// does, in its order (tracks depth-first, returns, master). For builders and tests that make tracks from blocks.
EditResult wireSeries(const Project& p, IdSource& ids);
// Inserts block `device` (of a track, off its path) into its track's main path at `slot`: the link into that slot (the
// source's or a block's main output → the next block or the mixer) becomes link.from → device → link.to.
EditResult insertOnPath(const Project& p, IdSource& ids, DeviceId device, uint32_t slot);
// The Device view's reorder (and drag to another track's list): the device leaves its path where it is (its main
// sources joined to its main targets: "dissolved there", the path stays connected) and is spliced into `track`'s path
// (invalid: its own) at `slot` (counted with it in its old place, as the list shows it). `lib` names the main ports of
// wires drawn by name (null: kMainPort ends only).
EditResult moveOnPath(const Project& p, IdSource& ids, const DeviceLibrary* lib, DeviceId device, TrackId track, uint32_t slot);
// Dissolve (the circuit's and the Device view's Delete: BR21.D): removes the devices, each first joining every wire into
// its main input to every wire out of its main output (so a path through it stays connected; its other wires go with
// it). A device without a main input or output simply goes.
EditResult dissolveDevices(const Project& p, IdSource& ids, const DeviceLibrary* lib, std::span<const DeviceId> devices);
// Splice (the circuit's Shift-drag onto a cable): `device` goes between wire `wire`'s ends — wire.from.port → its main
// input, its main output → wire.to.param (the wire's reducer kept). A block of a path leaves it first (joined there); a
// link of another track's path takes the block to that track. A link spliced into stays a path: the block is on it.
EditResult spliceIntoWire(const Project& p, IdSource& ids, const DeviceLibrary* lib, DeviceId device, WireId wire);
// The circuit's "Take Off Path": each device of a main path leaves it (as moveOnPath does where it was: its main sources
// joined to its main targets) and stays as a block with its other wires. Devices off the path are skipped.
EditResult takeOffPath(const Project& p, IdSource& ids, const DeviceLibrary* lib, std::span<const DeviceId> devices);
// A block into group `group` (invalid: out of every group; SetDeviceGroup). BR.K: its signal path goes through the
// group's ports — out of a group at its head (its main input reads the In) it plays before the group, at its tail
// (it feeds the Out) after it, elsewhere its neighbours inside are joined; into a group right before / after it, the
// exact inverse; otherwise a block of the main path leaves it first (joined there: takeOffPath). Out of nested groups
// one level at a time. Other wires keep their ends. One step.
EditResult setDeviceGroup(const Project& p, IdSource& ids, const DeviceLibrary* lib, DeviceId device, DeviceId group);
// BR.L: several blocks into `group` at once (the circuit's drop of a selection into a group). Blocks beside the group
// join it as ONE unit right before / after it when the main wires crossing the selection's edge allow it (after: g's
// main output is its one way in and every way out leaves one block; before: the mirror) — what fed g's Out feeds the
// selection, its exit feeds the Out, and g feeds what the exit fed; the wires among them keep their ends (a VCA ↔ Delay
// loop after an instrument goes in before its Out, and runs per voice). Otherwise each goes in as setDeviceGroup takes
// it and the wires among them that went are put back. Joining round a block never wires a block onto itself. One step.
EditResult setDevicesGroup(const Project& p, IdSource& ids, const DeviceLibrary* lib, std::span<const DeviceId> devices,
                           DeviceId group);

// ---- Devices (T4.1; QUESTIONS Q129) -----------------------------------------------------------------------
// Each builder is one Batch = one undo step. Device kinds come from the catalog entry (devices.h). TX.all-free: on a
// track, `index` is a SLOT of its main path (above): the device is spliced in there (kOffPath: added unwired); in a rack
// chain it is the list position.

// Adds a new device of `patch` / `kind` (normally a catalog entry) to `track` at path slot `index` (kAppend: last; an
// effect at slot 0 goes after a stock instrument heading the path). An instrument takes the notes: slot 0; when the path
// starts with a stock instrument or Instrument Rack it replaces it (Live). Instruments only go on MIDI tracks.
// GU.9: `patch` kAudioEffectRack / kInstrumentRack adds a new rack (addRack: a group of parallel chain groups).
// GU.11: `patch` kModuleItemPrefix + a module's key ("module:utility") pastes that module's group preset (modules.h
// moduleBlocks, fresh ids) and puts its group on the path at `index` (kOffPath: off it); an instrument module takes
// the notes (slot 0), replacing the instrument group heading the path. The Edit's first device is the group.
EditResult addDevice(const Project& p, IdSource& ids, TrackId track, std::string patch, DeviceKind kind,
                     uint32_t index = kAppend);
// VP.4 (plugin_devices.h): a plugin device of `ref`. An effect goes onto the path at `index` (kOffPath: unwired); an
// instrument (a MIDI track's) replaces the instrument group heading the path, after its note devices, as an instrument
// module does. One undo step.
EditResult addPluginDevice(const Project& p, IdSource& ids, TrackId track, PluginRef ref, bool instrument,
                           uint32_t index = kAppend);
// Removes the devices (any tracks). T4.18: their automation lanes (and those of the wires that go with them) go in the
// same step.
EditResult deleteDevices(const Project& p, std::span<const DeviceId> devices);
// Moves a device to `toTrack` (invalid: its own track) at list position `index` (TX.all-free: on a track that only orders
// its blocks — moveOnPath moves along the path; wires stay). T4.18: its automation lanes move with it.
// TX.all-free: a move in the lists only — the block's cables stay as they are (a block of a main path moved to another
// track leaves that path broken; the views use takeOffPath, which joins it).
EditResult moveDevice(const Project& p, DeviceId device, TrackId toTrack, uint32_t index);
EditResult setDevicesActive(const Project& p, std::span<const DeviceId> devices, bool active);
// Deactivates the devices if any is active, else activates them all (Live's device activator on a selection).
EditResult toggleDevicesActive(const Project& p, std::span<const DeviceId> devices);
// Pastes copies (fresh ids, the same values) of `devices` into `track` at `index` (kAppend: the end). An instrument
// among them replaces the track's instrument (MIDI tracks only); the rest keep their order.
EditResult pasteDevices(const Project& p, IdSource& ids, TrackId track, std::span<const DevicePtr> devices,
                        uint32_t index = kAppend);
// Ctrl+D: copies of the devices right after the last of them in its list (instruments are not duplicated). DU.1: for
// both, Edit::devices is the copies of the given devices only (a copied group's members come along but are not listed).
EditResult duplicateDevices(const Project& p, IdSource& ids, std::span<const DeviceId> devices);
// A copy of `d` with a fresh id. GU.2: `remap` (optional) gets the (old, new) device id.
DevicePtr cloneDevice(const Device& d, IdSource& ids, std::vector<std::pair<DeviceId, DeviceId>>* remap = nullptr);

// ---- GU.2: block sets — copy / paste of a subgraph, group presets (docs/plans/GU.md "Phases" 2) ------------------
// BlockSet: model.h (a piece of a track's circuit with its wires).
// The blocks `devices` of ONE track's own list (not inside a rack) with everything inside the groups among them (any
// depth) and the wires among them; a picked block's group tag is kept only when that group is picked too. Error: a
// device that is not a track's block, blocks of several tracks.
Result<BlockSet> copyBlocks(const Project& p, std::span<const DeviceId> devices);
// `set` with fresh ids from `ids` (devices, racks' inner devices and chains, wires; group tags, wire ends and mapping
// targets follow the copies). `remap` (optional) gets every (old, new) device id.
BlockSet remapBlocks(const BlockSet& set, IdSource& ids, std::vector<std::pair<DeviceId, DeviceId>>* remap = nullptr);
// Ctrl+V / spawning a group preset: a fresh copy of `set` (remapBlocks) into `track`, off its main path (free blocks
// placed where the view puts them), its top-level blocks into group `intoGroup` (invalid: none). Instruments only on
// MIDI tracks. Edit::devices: the new top-level blocks first (set order), then everything inside them; Edit::wires: the
// new wires. One step; undo removes it all.
EditResult pasteBlocks(const Project& p, IdSource& ids, TrackId track, const BlockSet& set, DeviceId intoGroup = {});
// GU.8: spawning an instrument module (doc::ModuleInfo::instrument): pasteBlocks, and on a MIDI track whose main path
// holds no block the set's first top-level block goes onto it (source → it → mixer: it takes the notes, the
// instrument group). Elsewhere it stays off the path, as pasteBlocks leaves it. One step.
EditResult pasteBlocksAtNotes(const Project& p, IdSource& ids, TrackId track, const BlockSet& set);

// ---- GU.3: group panels (pq/document/panel.h) -----------------------------------------------------------------------
// Each one Meta step ("Edit Panel"; a panel is never lowered). Refused: `group` not a group, a panel failing
// checkPanel, a binding outside the group. An unchanged panel is an empty edit.
// The whole panel (null / empty: none).
EditResult setGroupPanel(const Project& p, DeviceId group, PanelPtr panel);
// `elements` appended (on top): an element with id 0 gets a fresh one (Panel::nextId onwards; `added`, optional, gets
// the ids in order), a non-zero id must be free. The panel grows to hold them (its size becomes at least each
// element's right / bottom edge + kPanelMargin); an empty panel starts at that size.
inline constexpr float kPanelMargin = 8.0f;
EditResult addPanelElements(const Project& p, DeviceId group, std::vector<PanelElement> elements,
                            std::vector<uint32_t>* added = nullptr);
// Element `element.id` replaced (its rect, style, bindings, condition).
EditResult setPanelElement(const Project& p, DeviceId group, PanelElement element);
// The elements removed (unknown ids ignored); conditions naming them dropped. The last one gone: no panel.
EditResult removePanelElements(const Project& p, DeviceId group, std::span<const uint32_t> elements);
// GU.6: BREAK APART — each of `elements` that embeds a child group's panel (panel.h kEmbedKind, a Panel binding) is
// replaced, at its place in the paint order, by copies of the child panel's elements: the same bindings, kinds, styles,
// rects mapped through the embed's fit (embedFit: nothing moves on screen), fresh ids (`added`, optional, gets them in
// order), visibility conditions among them renumbered (one naming an element not copied dropped). An embed inside the
// child stays an embed (one level at a time). Ids that are not embeds are ignored; a child without a panel just
// leaves. The panel grows to hold the copies. One step.
EditResult breakApartPanelElements(const Project& p, DeviceId group, std::span<const uint32_t> elements,
                                   std::vector<uint32_t>* added = nullptr);
// The panel's size (w, h > 0).
EditResult setPanelSize(const Project& p, DeviceId group, float width, float height);
// One param's knob position in [0, 1] (GU.1: what a param stores; a rack's macro or selector: its value 0 … 127;
// nullopt: back to the default — a value block's Device::defaultPosition where set, else the patch's). A drag is several of these inside one store gesture.
EditResult setDeviceParam(const Project& p, DeviceId device, std::string param, std::optional<double> position);
// GU.1: a param set by a value in its units (a typed value, a preset's, a script's): the knob position that gives it
// through the param's curve (the device's own, else the declared one: dsp::curvePosition — on a curve that goes up and
// back down the one nearest the knob's current position; a value the curve never reaches snaps to the nearest it
// does). A rack's params take the value itself. NotFound: no such device or param.
EditResult setDeviceParamValue(const Project& p, const DeviceLibrary& lib, DeviceId device, std::string param, double value);
// One structural setting (nullopt: the default).
EditResult setDeviceSetting(const Project& p, DeviceId device, std::string setting, std::optional<double> value);
// RD.1 (docs/plans/RD.md "RD.1"): RESET TO DEFAULT — module group `group` back to what a freshly placed module of its
// kind has. Its definition (model.h Device::module, modules.h moduleDefinition) is the OUTERMOST group around it
// (itself included) with one that holds it: a module made inside another (the Wavetable Synth's Envelope, an EQ's band)
// goes back to what a fresh enclosing module has there; one the enclosing definition does not hold (a band added
// later, a module the user put inside) to its own. Blocks are matched to the definition's by their place: under each
// matched group, children of one patch, name and definition key in list order, then the rest by patch and key (a
// renamed block). Matched blocks KEEP THEIR IDS — every cable, automation lane, mapping and position naming them stays —
// and take the definition's block whole: params, settings, curves, meta-module state (a Wavetable's table, a Sampler's
// sample, a Math circuit), panel, name, activation. Blocks the definition lacks go (with their cables); blocks it has
// that are missing come back with fresh ids. The group keeps its id, name, activation, kind, outer group and place.
// The cables inside become the definition's (one the group already has, by its ends, keeps its id and route); cables to
// the outside stay while their inside end does. One undo step "Reset to Default": only param writes when nothing but
// knobs moved (no compile), else one structural change (one compile). Already at its defaults: an empty edit.
// Errors: NotFound, InvalidArgument (not a group, or no definition holds it — canResetModule).
// canResetModule: whether resetModule can (a stamped group: one lookup; a group without a key inside a module: the
// enclosing definitions are built and matched).
bool canResetModule(const Project& p, DeviceId group) noexcept;
EditResult resetModule(const Project& p, IdSource& ids, DeviceId group);
// T4.17 (Live: Ctrl+R): the device's own name (Device::name; "" = the patch's default name). One Meta step; an unchanged
// name is an empty edit.
EditResult renameDevice(const Project& p, DeviceId device, std::string name);

// ---- Meta modules (TMM.3; model.h "Meta modules", commands.h) ------------------------------------------------------
// Each builder is one Batch = one undo step (a drag: several inside one store gesture, which commits as one).
// A chain meta device of type `type` ("phase_acc") into `track` (or rack chain `chain`) at `index`. Its "" instance
// holds the type's version and default data. TMM.10-fix1 ("a chain is wires"): any type, any position, any track. It
// lands at `index` with the kind its position says (metaDeviceKindAt; model.h "Meta modules"): first where instruments
// go it takes the note source — a stock instrument or Instrument Rack there is replaced (it takes no chain signal, so
// it could not follow), a chain meta device there moves on as an audio effect (AddDevice normalises the kinds) —;
// anywhere else its chain input takes the previous device's signal. A Wavetable that would receive audio starts in
// Shape mode.
Result<DeviceKind> metaDeviceKindAt(const Project& p, const meta::Type& type, TrackId track, uint32_t index = kAppend);
// GU.1 (model.h ControlCurve): the curve of `device`'s param `param` (nullopt, or a curve equal to the declared one:
// the declared curve, the entry removed). The knob position stays (the sound follows). One step: Structural when the
// curve's class changes against the curve it replaces (dsp::curveClass: a driven control's `curve` atom and the wire
// law follow it), else Param (no compile). Refused for a rack (its macros are 0 … 127), a group, an invalid curve or a
// param the device's patch does not have. "Knob Curve".
EditResult setParamCurve(const Project& p, const DeviceLibrary& lib, DeviceId device, std::string param,
                         std::optional<dsp::Curve> curve);
// The knob curve menus: `preset` over the param's declared range (doc::curveWithPreset; the declared preset: back to
// the declared curve).
EditResult setParamCurvePreset(const Project& p, const DeviceLibrary& lib, DeviceId device, std::string param,
                               dsp::CurvePreset preset);
EditResult addMetaDevice(const Project& p, IdSource& ids, TrackId track, std::string_view type, uint32_t index = kAppend);
// A param / setting / data of the instance (device, path; "" = the chain device itself). A nested call without state
// gets its default state in the same step (AddMetaInstance: no compile), so a drag on a fresh call is a param write;
// `type` is the call's type (used only then).
// GU.1: setMetaParam takes a knob position in [0, 1] (what a param stores), setMetaParamValue a value in the param's
// units (the position that gives it through its curve, nearest the current one: the type's declared curve, a chain
// device's own for path "").
EditResult setMetaParam(const Project& p, DeviceId device, std::string path, std::string_view type, std::string param,
                        std::optional<double> position);
EditResult setMetaParamValue(const Project& p, DeviceId device, std::string path, std::string_view type, std::string param,
                             double value);
EditResult setMetaSetting(const Project& p, DeviceId device, std::string path, std::string_view type, std::string setting,
                          std::optional<double> value);
EditResult setMetaData(const Project& p, DeviceId device, std::string path, std::string_view type, meta::DataPtr data);
// SM.3: a Sampler's sample (`sampler`: the Sampler group or its meta:sampler engine): the engine's data (the sample, the
// slice table — start frames, sorted, duplicates dropped; the other fields reset: they belonged to the old sample) and
// its root in ONE undo step. `rootHz`: the sample's detected root (views SampleAnalysisResult::pitch.hz once the
// analysis has it; an unpitched sample's is 261.63 Hz); nullopt (not analysed yet): 261.63 Hz (meta::kSamplerDefaultRoot).
// Errors: NotFound (no such device or sample), InvalidArgument (not a Sampler, a slice < 0 or not finite).
EditResult setSamplerSample(const Project& p, DeviceId sampler, SampleId sample, std::optional<double> rootHz,
                            std::vector<float> slices);
// CV.1: a Convolution Reverb's IR (`group`: the group or its meta:convolver engine): the engine's sample (invalid: its
// built-in IR; the built-in and prep params kept), and its prep params (pq/dsp/convolve.h ConvPrep, the IR kept). Data
// writes, one undo step each: no compile — the link re-prepares the IR off the audio thread and the new engine
// crossfades in (the face names the IR from the data: modules.h convolutionIrName). Errors: NotFound (no such device
// or sample), InvalidArgument (not a Convolution Reverb).
EditResult setConvolutionIr(const Project& p, DeviceId group, SampleId sample);
// SI.1: a Stereo Imager's pan curve (`group`: the group or its meta:imager_eq engine): its nodes (sanitised: sorted,
// clamped, at most dsp::kImagerMaxNodes; scale and boost kept), or a whole preset (modules.h imagerPresetCurve: nodes,
// scale 1, boost on). Data writes, one undo step each: no compile — the link re-designs the FIR pair off the audio
// thread and the new engine fades in. Errors: NotFound (no such device), InvalidArgument (not a Stereo Imager).
// SL.5 (lanes.h "Lane data"): with `lane`, lane `lane`'s own record instead (setMetaLaneData; the first edit of a lane
// starts from All's record: its nodes as All has them).
EditResult setImagerCurve(const Project& p, DeviceId group, std::vector<dsp::ImagerNode> nodes, std::optional<uint32_t> lane = std::nullopt);
EditResult setImagerPreset(const Project& p, DeviceId group, ImagerPreset preset, std::optional<uint32_t> lane = std::nullopt);
EditResult setConvolutionPrep(const Project& p, DeviceId group, const dsp::ConvPrep& prep);
// CV.2: PRESET `k` (modules.h convPreset) on Convolution Reverb `group` (the group itself): built-in IR k (no sample),
// the prep params back to the whole IR, and the preset's Predelay, Low Cut, High Cut, Width and Gain on the knobs (Mix
// stays) — ONE undo step, no compile. Errors: NotFound, InvalidArgument (not a Convolution Reverb group).
EditResult setConvolutionPreset(const Project& p, DeviceId group, dsp::ConvBuiltin k);
// SM.12 (docs/plans/SM.md "SM.12"): SLICING — how a Sampler's slice table is made, a data write (no recompile). The
// engine's data keeps the way (`sliceBy`) and its amounts (`sensitivity`, `sliceBeats`, `sliceCount`) for the panel.
//   Manual     the slices as they are (drawn in the editor)
//   Transient  the sample's onsets (views: the sample analysis, media::Transients) whose strength (× the file's median
//              flux above the local mean) reaches sliceThreshold(sensitivity): sensitivity 1 keeps every detected onset
//              (the drop's slices), 0 only those 8 × stronger
//   Beat       every `beats` content beats (1/16 note = 0.25 … 4 bars = 16) through the data's warp markers (none: the
//              engine's sampleBpm), as the stretch modes read the sample
//   Region     `count` equal parts
// Slice 1 always starts the sample (frame 0); at most kMaxSlices.
enum class SliceBy : uint8_t { Manual = 0, Transient = 1, Beat = 2, Region = 3 };
struct SliceSpec {
  SliceBy by = SliceBy::Transient;
  double sensitivity = 1.0;
  double beats = 1.0;
  uint32_t count = 8;
};
inline constexpr uint32_t kMaxSlices = 128;
inline constexpr double kSliceBaseThreshold = 5.0;  // media::TransientOptions' default threshold (sensitivity 1)
double sliceThreshold(double sensitivity) noexcept;
// The slice starts (frames, ascending) of a sample of `frames` at `rate` (Manual: empty). Pure.
std::vector<float> sliceStarts(const SliceSpec& spec, int64_t frames, double rate, std::span<const double> onsets,
                               std::span<const float> strengths, std::span<const float> markers, double sampleBpm);
// The Sampler's (`sampler`: the group or its engine) slices made by `spec` and the way stored (with that way's amount
// only), ONE undo step.
// `onsets` / `strengths`: the sample's transients (Transient only). Errors: not a Sampler, no sample (except Manual).
EditResult sliceSampler(const Project& p, DeviceId sampler, const SliceSpec& spec, std::span<const double> onsets = {},
                        std::span<const float> strengths = {});
// SLICE TO NOTES: a note clip on the Sampler's (MIDI) track at `at`, one note per slice in order, each from its slice's
// start to the next one's (the last to the sample's end): in content beats through the markers / sampleBpm while the
// warp is on, else in seconds from the first slice through the tempo map from `at`. Slice n's note is the identity
// whose key is 36 + n (DegreeKeyMap::degreeOf, the inverse of doc::midiKeyOf: 12-EDO degree n − 24 without a .kbm).
// One undo step ("Slice to Notes", overwriting what lies under the clip as a capture does). Errors: not a Sampler, not on
// a MIDI track, no sample or no slices, a key the track's .kbm maps to no degree.
inline constexpr int64_t kSliceKey0 = 36;
// The meta:sampler engine of `sampler` (the Sampler group or the engine itself); invalid: not a Sampler.
DeviceId samplerEngineOf(const Project& p, DeviceId sampler);
EditResult sliceToNotes(const Project& p, IdSource& ids, DeviceId sampler, Ticks at);
// ---- User library (T5.11; pq/document/library_files.h) -----------------------------------------------------------
// Hot-swap: `with` (a preset's device) replaces `device` in place: the same position and id (so wires, mappings and the
// engine's state key follow it); everything inside `with` (a rack's chains, mappings, inner devices) gets fresh ids.
// Wires into params the new device still has (`params`: its patch's params; a rack's macros and selector) and every
// wire out of it are kept, as are the mappings of the racks around it onto those params and (T4.18) the automation
// lanes of those params; the rest go. The kinds must match. One undo step ("Hot-Swap Preset").
EditResult replaceDevice(const Project& p, IdSource& ids, DeviceId device, const Device& with,
                         std::span<const std::string> params);
// A library clip placed at `start` on `track` (note clips on MIDI tracks, audio clips on audio tracks) with fresh ids,
// overwriting what lies under it (an audio clip's warp-Off length re-derived there; no crossfade). `newSample`: the
// audio clip's sample is new to the project (its id drawn by the caller) and is added in the same step; else the clip's
// own sample id must be in the table. Edit::clips = the new clip.
EditResult placeClip(const Project& p, IdSource& ids, TrackId track, const ClipSlot& clip, Ticks start,
                     const std::optional<SampleRef>& newSample = std::nullopt);

// ---- Modulation wires (T4.7; model.h "Modulation wires") ------------------------------------------------------------
// One Batch = one undo step each. Ports are not checked against the device patches (the views offer only real ones).
// Wires `from`.`port` (TX.patching: any output, an `out` or an export) to `to`.`param` (a param or an input); a second
// wire between the same two ports is refused. A RAW wire (WireLaw::Raw: adds in its target's units, no depth; model.h
// "Modulation wires") — the programmatic builder; the user's cables go through ops::connect (a Depth cable into a knob).
EditResult connectWire(const Project& p, IdSource& ids, DeviceId from, std::string port, DeviceId to, std::string param);
// TMM.10-fix2: wires the note source of MIDI track `track` (its note output `port`: kNoteOutputs) to `to`.`param`. Raw.
EditResult connectNoteWire(const Project& p, IdSource& ids, TrackId track, std::string port, DeviceId to, std::string param);
// TX.all-free: THE USER'S CABLE with the ends of `ends` (a device's port or a track's source — kMainPort its own signal,
// else a note output —; a device's param / input or a track's mixer; model.h "Modulation wires"). MD.1: it takes the
// new-cable law (wire_depth.h defaultLaw: a Depth cable at depth 0.5 and its source's natural polarity into a knob, Raw
// elsewhere); `ends`' own law is ignored. The views pass canonicalWire's ends, so a cable between two main ports is a
// main link. RT.1: onto an audio track's Audio In (Wire::recordInput) it is ops::setAudioFrom (audio_in.h): the cable
// replaces the old source in one step.
EditResult connect(const Project& p, IdSource& ids, Wire ends);
// MD.1: a Depth cable with depth `amount` (clamped to [−1, 1]) and polarity `bipolar` (none: its source's natural one).
EditResult connectDepthWire(const Project& p, IdSource& ids, DeviceId from, std::string port, DeviceId to,
                            std::string param, double amount = kDefaultWireAmount, std::optional<bool> bipolar = std::nullopt);
EditResult connectDepthNoteWire(const Project& p, IdSource& ids, TrackId track, std::string port, DeviceId to,
                                std::string param, double amount = kDefaultWireAmount,
                                std::optional<bool> bipolar = std::nullopt);
EditResult deleteWires(const Project& p, std::span<const WireId> wires);
// MD.1: a Depth cable's depth ([−1, 1], clamped; a Raw cable has none: refused). A drag is several of these inside one
// store gesture (Param: no compile).
EditResult setWireAmount(const Project& p, WireId wire, double amount);
// MD.1: a Depth cable's polarity (Param: its normalisation is runtime, no compile; a Raw cable: refused). One step.
EditResult setWirePolarity(const Project& p, WireId wire, bool bipolar);
// MD.1: a cable's law (the cable menu's Raw toggle; structural: a compile). To Depth: depth 0.5 and its source's
// natural polarity (or `bipolar`); to Raw: no depth. Refused onto a cable that must stay Raw (wire_depth.h knobTarget). One step.
EditResult setWireLaw(const Project& p, WireId wire, WireLaw law, std::optional<bool> bipolar = std::nullopt);
EditResult setWireReducer(const Project& p, WireId wire, WireReducer reducer);
// IG.1-2 (model.h Wire::single): a cable per note or single-signal with `reducer` (sum, max = Highest, newest = Last).
// One step.
EditResult setWireSignal(const Project& p, WireId wire, bool single, WireReducer reducer);
// IG.1-2 (model.h "Instrument groups"): an instrument group's polyphony as settings of the group device (each field
// written; one step).
EditResult setGroupPolyphony(const Project& p, DeviceId group, const GroupPolyphony& poly);
// The wires into `device`.`param` / out of `device`.`port` (any order of the project's list: by id).
std::vector<WireId> wiresInto(const Project& p, DeviceId device, std::string_view param);
std::vector<WireId> wiresFrom(const Project& p, DeviceId device, std::string_view port);

// ---- Cable sources (DY.2; SPEC §8 "sidechain"; the panel element `cablesource`, views/src/panel/cable_source.cpp) ----
// A SIDECHAIN is an ordinary cable from another track into a block's signal input (lower.h "Sidechains": compensated).
// What a picker offers per track (not the master; not the target's own track), in forEachTrack order:
//   Pre   the track's own signal before its blocks — a wire from its source with port "" (Wire::noteSource); a MIDI
//         track's own signal is its notes, so there the main output of its main path's first block (the instrument);
//   Post  the block feeding the track's mixer (the last block of a complete main path, its main output), when that
//         differs from Pre.
// BR21.G (ticket 2026-12-21_08-20-42): with `target` (the input the cable goes into, on track `except`), first the
// EARLIER POINTS OF ITS OWN CHAIN (`own`): that track's Pre (as above), then the main output of every block of its main
// path before the one holding `target` (`block`) — a cable from there is an ordinary forward wire of the track (no
// cross-track sidechain, no latency compensation needed: the block plays before). So a lone track can sidechain.
// `ends` holds the source end only (noteSource, or from + port kMainPort).
struct CableSource {
  TrackId track;
  bool post = false;
  bool own = false;   // BR21.G: an earlier point of the target's own chain
  DeviceId block;     // BR21.G: own, not Pre: the path block whose output it is
  Wire ends;
};
std::vector<CableSource> cableSources(const Project& p, TrackId except, DeviceId target = {});
// Whether two wires start at the same source end (device + port, or track source + port).
bool sameSourceEnd(const Wire& a, const Wire& b) noexcept;
// The track a wire's source end is on (null: none).
const Track* sourceTrackOf(const Project& p, const Wire& w) noexcept;
// The CABLE SOURCES' wires into `input`.`param` (`param` as written or as its main port, kMainPort: canonicalWire
// with `lib`), by id: every wire from another track, and (BR21.G) every wire from an earlier point of its own chain
// (cableSources' own entries).
std::vector<WireId> crossTrackWiresInto(const Project& p, const DeviceLibrary* lib, DeviceId input, std::string_view param);
// ONE undo step ("Cable Source"): every cable source's wire into `input`.`param` removed and, with a `source`,
// a wire from its source end into it connected (Add law, canonicalWire); with `on` (a control: a value block's
// `value`, `onParam`) it set to 1 when a source is picked, 0 when none. Picking what is already the one source is an
// empty edit. Refused: a source on `input`'s own track that is not an earlier point of its chain (BR21.G), an unknown
// device.
EditResult setCableSource(const Project& p, IdSource& ids, const DeviceLibrary* lib, DeviceId input, std::string param,
                          const std::optional<Wire>& source, DeviceId on = {}, std::string onParam = {});

// ---- Groups (TX.groups; model.h "Groups"; QUESTIONS Q?-TX.groups-a) ----------------------------------------------
// Ctrl+G in the circuit (the project patch view): the selected blocks of ONE track become the members of a new group.
// TX.all-free: blocks on the main path (they must be next to each other on it) are replaced on the path by the group
// (its links take the ids of the path links into the first and out of the last) and become members off the path, their series kept as CHAIN LINKS (Wire::chain; TX.groups-fix1) — the chain's flow as
// wires: the signal so far starts at In; a device whose chain is plugged in takes it (a link into its chain input) and
// gives its main output on, switched off too (a switched-off block off the path passes its main input there, lower.h
// "Free devices", as the path passes it by); an unplugged device takes nothing and gives its output on; the last signal goes
// to Out (the lowering's names: a device's first non-const `in` / a meta module's chain input, its first `out`), so the
// track sounds exactly the same. TX.groups-fix1: what reaches the group is what reached the first one — audio, voices
// (the group continues the run) or, at a MIDI track's note source, the notes (the group is the track's instrument; In
// gives each input it reaches the note's signal of that input's meaning). Selected blocks off the path move in as they
// are (a selection of those only makes a group off the path, wired to nothing). Every other wire stays exactly as it is: wires
// name devices, so modulation across the capsule's boundary keeps working. Refused, with the reason, when the result
// could sound different or could not be ungrouped: devices of several tracks or inside a rack, a rack, a stock
// instrument (its voices are summed at its output), an instrument group (GU.2: other groups nest), blocks of
// several capsules, a gap in the series; where the
// notes or voices reach, anything but a stretch of the voice run (a stock device or an unplugged device inside: the run
// is summed there; a switched-off device where the notes arrive; a stock effect at the note source); a switched-off
// device that is unplugged, an unplugged device whose output the next unplugged one drops (no link would place them);
// a wire already joining two series ports; a wire from a switched-off device's output that would start to play; or a
// feedback loop whose 1-sample delay would move (checked: every wire lowers as before). `lib` gives the port names
// (and the wire states). One step; the selection after = the group.
// GU.2 (model.h "Groups": groups nest): the selection may hold groups (they take their contents with them; not an
// instrument group, which stays outermost) and may sit inside a capsule — every block in the same group, or in none.
// Inside a capsule the new group is a member of that capsule's group and the selection its members, every wire as it
// is (nothing is on a path inside a group: the sound cannot change); ungroupInCircuit gives the members back to the
// group it sat in. At most kMaxGroupDepth deep.
EditResult groupInCircuit(const Snapshot& p, IdSource& ids, const DeviceLibrary& lib, std::span<const DeviceId> devices);
// Ctrl+Shift+G: the exact inverse. TX.groups-fix1: the series is the members the group's chain links touch, in list
// order, and its links must be exactly the ones that series makes (else refused: it was rewired); a group without chain
// links (schema 14) is read back from its wires as before — the one wire into Out, then along each device's chain input
// (exactly one wire from In or a member) back to In. TX.all-free: the series goes back onto the main path at the group's
// place, in that order (its links with the ids the group kept: groupInCircuit gave the group's own links and its inner
// chain links the ids of the path links they stand for); the other members stay where they are, off the path; the
// series' chain links go, every other wire stays. Refused (with the reason) when the wiring is not one series from In
// to Out (several wires into Out, In also feeding another input, a wire into or out of the group's own ports); a group
// off the path must have no In / Out wires. Ungrouping what groupInCircuit made gives back the same document. One step.
EditResult ungroupInCircuit(const Snapshot& p, IdSource& ids, const DeviceLibrary& lib, DeviceId group);

// ---- Racks (GU.9 v2; pq/document/racks.h: a rack is a set of parallel groups, derived from the wiring) ------------
// One Batch = one undo step each. `rack`: any chain group of the rack (or one of its macros, its selector); `chain`: a
// chain group. Each builds blocks and wires only (no lowering special case).
// A new rack: one chain ("Chain 1": a group with its chain mixer) spliced into `track`'s main path at slot `index`
// (kOffPath: unwired). An Instrument Rack takes the notes: it replaces a stock instrument or an instrument group heading
// the path (Live). Edit::devices: the chain.
EditResult addRack(const Project& p, IdSource& ids, TrackId track, bool instrument, uint32_t index = kAppend);
// A new empty chain ("Chain <n>") in parallel with the rack's chains (the same feed and sum), at `index` among them.
EditResult addChain(const Project& p, IdSource& ids, DeviceId rack, uint32_t index = kAppend, std::string name = {});
// A chain holding a new device of `patch` / `kind` (a device dropped on the rack's chain list: Live).
EditResult addChainWithDevice(const Project& p, IdSource& ids, DeviceId rack, std::string patch, DeviceKind kind);
// A new device into chain `chain`'s series at `index` among its devices (kAppend: last, before its zones / mixer). An
// instrument goes first in an Instrument Rack's chain, replacing its instrument; refused in an Audio Effect Rack.
EditResult addToChain(const Project& p, IdSource& ids, DeviceId chain, std::string patch, DeviceKind kind,
                      uint32_t index = kAppend);
// `device` (a block of the same track: on a path — joined there —, in another chain, or a whole rack when it is one of
// its chains) into chain `chain`'s series at `index`. Refused: a rack into itself, an instrument into an Audio Effect Rack.
EditResult moveIntoChain(const Project& p, IdSource& ids, DeviceId device, uint32_t index, DeviceId chain);
// `device` into a new chain of `rack` (a device dragged onto the rack's chain list).
EditResult moveDeviceToNewChain(const Project& p, IdSource& ids, DeviceId device, DeviceId rack);
// Removes the chains with everything inside. The last chain of a rack takes the rack with it (its macros, its selector;
// an Audio Effect Rack's feed joined to its sum, so the path stays connected).
EditResult deleteChains(const Project& p, IdSource& ids, std::span<const DeviceId> chains);
EditResult moveChain(const Project& p, DeviceId chain, uint32_t index);  // among the rack's chains (Track::devices order)
EditResult renameChain(const Project& p, DeviceId chain, std::string name);
EditResult duplicateChain(const Project& p, IdSource& ids, DeviceId chain);  // the copy goes right after it
// The chain mixer: Volume (dB; kMinVolumeDb = −∞: its Gate closes) and Pan, as knob positions of its value blocks (a
// drag is several of these inside one store gesture: param writes).
EditResult setChainMixer(const Project& p, DeviceId chain, float volumeDb, float pan);
EditResult setChainActive(const Project& p, DeviceId chain, bool active);  // kChainOnSetting; the Gates follow
EditResult setChainSolo(const Project& p, DeviceId chain, bool solo, bool exclusive = true);  // exclusive: others off
// A zone of the chain: off (its whole range) removes its zone group, on makes one (a select zone: the rack's selector
// with it, wired in), a change of an existing one writes its four value blocks (param writes).
EditResult setChainZone(const Project& p, IdSource& ids, DeviceId chain, ZoneKind kind, Zone zone);
EditResult setKeyZoneUnit(const Project& p, IdSource& ids, DeviceId rack, KeyZoneUnit unit);  // resets the key zones
// An Instrument Rack's chains: their effects per voice (the instrument stage's out wire per voice) or after the voices
// are summed (single-signal, the default).
EditResult setVoiceChains(const Project& p, DeviceId rack, bool perVoice);
// Maps macro `macro` (0 … 15; its block made when missing, at `macroValue` / 127 or else at the control's position, so
// nothing jumps) to `device`.`param` (inside the rack): a Travel wire, full travel (min 0, max 1). A control mapped by
// another macro of the rack is moved to this one. Edit::wires: the mapping.
EditResult mapMacro(const Project& p, IdSource& ids, DeviceId rack, uint32_t macro, DeviceId device, std::string param,
                    std::optional<double> macroValue = std::nullopt);
// The control keeps where the macro put it; a macro block nothing else reads goes.
EditResult unmapMacro(const Project& p, WireId mapping);
EditResult setMacroMapping(const Project& p, WireId mapping, double min, double max);  // knob positions in [0, 1]
EditResult setMacroValue(const Project& p, DeviceId rack, uint32_t macro, double value);  // 0 … 127 (unmapped: nothing)
EditResult setSelectorValue(const Project& p, DeviceId rack, double value);  // 0 … 127, whole steps (none yet: nothing)
EditResult renameMacro(const Project& p, DeviceId rack, uint32_t macro, std::string name);
// Macro variations (Live): store the macro values (as a new one, or over `index`), recall one (every macro: one step),
// delete one; Rand (those not excluded; `seed` makes it reproducible); exclude a macro from Rand.
EditResult storeVariation(const Project& p, DeviceId rack, uint32_t index = kAppend);
EditResult recallVariation(const Project& p, DeviceId rack, uint32_t index);
EditResult deleteVariation(const Project& p, DeviceId rack, uint32_t index);
EditResult randomizeMacros(const Project& p, DeviceId rack, uint64_t seed);
EditResult setMacroExcluded(const Project& p, DeviceId rack, uint32_t macro, bool excluded);
// The Device view's Ctrl+G (Live): neighbouring devices of a track's main path into a new rack of one chain holding them
// in their order, where they were (an instrument among them, heading the path: an Instrument Rack). They keep their ids
// (state, wires, lanes). Ctrl+Shift+G, the inverse for a rack of one chain: its devices take its place (its mixer,
// zones, macros and selector go).
EditResult groupDevices(const Project& p, IdSource& ids, std::span<const DeviceId> devices);
EditResult ungroupDevices(const Project& p, IdSource& ids, DeviceId rack);

// ---- EQ.3: the EQ's bands (pq/document/modules.h "the band and the EQ"; docs/plans/EQ.md "Ops") -------------------
// Each one undo step; the EQ's band strip is laid out again in the same step (modules.h layEqStrip) when the bands change.
// Bands are found by role (modules.h eqInfo / bandInfo). Type, Stages and Mode are structural (one recompile), as a
// knob on those blocks is.
// A band (eqBandBlocks: `type` a dsp::SvfMode index 0 … 7, Q √½, one stage) into chain `chain` (0 = A, 1 = B) of EQ
// `eq`, placed in the series by frequency (before the first band above `freqHz`). Refused past kMaxBandsPerChain (32).
// Edit::devices: the band's group first.
EditResult addBand(const Project& p, IdSource& ids, DeviceId eq, uint32_t chain, uint32_t type, double freqHz, double gainDb);
// The band and what is inside it; its chain closes over it. Removing the soloed band restores the others.
EditResult removeBand(const Project& p, IdSource& ids, DeviceId band);
EditResult setBandType(const Project& p, DeviceId band, uint32_t type);
EditResult setBandStages(const Project& p, DeviceId band, uint32_t stages);  // 1 … 64
// Mode (doc::EqMode). The first switch to L/R or M/S while chain B is empty copies chain A into it (fresh ids).
EditResult setEqMode(const Project& p, IdSource& ids, DeviceId eq, EqMode mode);
// The band group switched off (passes its input through) or on. While another band of its chain is soloed it only
// changes what unsoloing restores.
EditResult setBandBypass(const Project& p, DeviceId band, bool bypass);
// Solo: every other band of the chain switched off, each remembering its state (kSoloRestoreSetting), the band on and
// marked (kBandSoloSetting); soloing another band unsolos the first. Unsolo restores them. Settings: undo and save keep it.
EditResult setBandSolo(const Project& p, DeviceId band, bool solo);

// ---- MX.6 / MX.9: the Math module (pq/document/modules.h "the Math module"; math_expr.h; docs/plans/MX.md) ----------
// The equation of Math group `math` set to `text` (parseMathExpr; a text that does not parse is refused with the
// parser's message and offset, nothing changed): the equation's blocks (its direct atoms, unroled value blocks and —
// MX.9 — child groups with all inside them) removed, every cable into its Out with them, and mathEquationBlocks placed
// (a leaf's atoms; else one child Math module per operation, hand-placed positions not kept); a letter the new equation
// adds gets its side (child group, value 0, normal), a letter it no longer uses
// loses its side and every cable into it — BR17.F: unless exactly one letter went and one came, a RENAME: the side stays
// under the new letter with its value and cables; the chain input (modules.h mathChainLetter) keeps the In wire on its
// side, the cables following their letters —; surviving letters keep child group, value block and cables (ids unchanged),
// Tolerance and the wires from the group's Out stay; the Tolerance jack comes with == / != and goes without (MX.9:
// inside a Math module it is cabled from the enclosing one's, made there too where missing, up through every Math
// module around); the panel is rebuilt (mathPanel: the canonical text on its equation element; the compact face
// directly inside a Math module, the full one elsewhere — MX.10) — one undo step, a structural change (one recompile;
// the engine hot-swaps click-free). Edit::devices: the new blocks directly in `math`. The same text again rebuilds it (a
// hand-edited circuit restored; also a module in the no-equation state, MX.10). Typed into a module INSIDE a Math
// module, the texts of the modules around follow in the same step (apply.cpp finishMath). Refused where the children
// would nest past kMaxGroupDepth. MX.10: delays (X[-n], z^-n) become delay modules, y a cable back (modules.h).
EditResult setMathEquation(const Project& p, IdSource& ids, DeviceId math, std::string_view text);
// BR17.F (modules.h "ORDER"): the letters of Math module `math` in the order `letters` (a permutation of its letters):
// their places set, the first port (the group's In) moved to the new first letter with the cables following their
// letters, the face's rows and ports rebuilt in that order — one undo step. The same order: an empty edit.
EditResult setMathOrder(const Project& p, IdSource& ids, DeviceId math, std::span<const uint32_t> letters);
// MX.24 (modules.h MathFace): a single operation's FULL face on or off — the group's `mathOpen` and, while the text is one
// operation, its blocks built again: opened, the operation is ONE CHILD Math module inside (round; the circuit area draws
// it — a leaf's atom blocks are not drawn inside an area, only modules' faces are), closed, its atoms again. One undo
// step (a structural change only when the inside is rebuilt).
EditResult setMathOpen(const Project& p, IdSource& ids, DeviceId math, bool open);

// MX.17 (docs/plans/MX.md "MX.17"; bug 2026-12-08_20-57-19): programming inside a Math module by cables — a NEW INPUT
// of Math module `math`, cabled into input (`to`, `param`) of a block inside it (an inner module's jack). The letter is
// mathFreeLetter: the first of A, B, C, D, F … Z (never E: the constant; BR17.F: Y, Z first in a module with X; the new
// input goes last in the letters' order) that is no input of the module yet and no
// single-letter name of a module inside it (a line's variable). The edit adds that letter's side (its jack and typed
// value, 0; letter A also the module's chain input) and the cable; the module's text and face follow in the same undo
// step (finishMath: the letter appears in the line that reads it; a row on the face). `letter` (optional): the letter
// taken. Refused: not a Math module, `to` not inside it, no letter free. An input that later ends up read by nothing
// stays an input (its jack and row stay) until the module's text is typed again — setMathEquation drops the sides of
// letters the text does not read, as it always did.
std::optional<uint32_t> mathFreeLetter(const Project& p, DeviceId math);
EditResult addMathInput(const Project& p, IdSource& ids, DeviceId math, DeviceId to, std::string_view param, uint32_t* letter = nullptr);

// ---- MB.1: the Multiband Split's band count (pq/document/modules.h "the Multiband Split") ---------------------------
// `group` (multibandInfo) gets `bands` (2 … 5) bands in one undo step, destroying no work (QUESTIONS Q?-MB.1-a): each
// band added splits the widest band (octaves; the outer bands bounded at 20 Hz / 20 kHz) at its log-centre (≥ 1/6
// octave from its edges), the split band keeping its group as the lower half and a fresh group the upper; each band
// removed is the TOP one (its group and cables go with the highest crossover; the band below reaches 20 kHz). Every
// other band keeps its group (cables, Gain / Mute / Solo, automation) and every other crossover its value; the kept
// blocks get their new positions' roles and names (Low … High, Crossover n); the wiring inside is built again
// (multibandInside); Slope stays; the panel is rebuilt. The same count: an empty edit.
EditResult setMultibandBands(const Project& p, IdSource& ids, DeviceId group, uint32_t bands);

// ---- FD.2: lane cables (pq/document/modules.h "lane cables"; docs/plans/FD.md) -------------------------------------
// The lane count of lane module `module` (a Lanes, Merge, Unpack or Pack group: laneModuleInfo) set to `lanes` (2, 4,
// 8, 16): its inside rebuilt for that N (laneModuleInside), kLaneCountSetting and its panel set — one undo step, a
// structural change (one recompile). Unpack's / Pack's lane blocks of the lanes that stay are kept, so the cables on
// their jacks stay; the cables of the lanes that go go with them. The cables on the module's own In and Out stay.
// The same N again rebuilds it (a hand-edited inside restored). Edit::devices: the new blocks.
// FD.3: on a Spread (below) it is setSpread with that N.
// FD.9: N is the CABLE's. Every module with an N on the same lane cable as `module` (lanes.h laneCableModules: through
// the blocks in between and around a feedback loop, up to where the lane cable ends) is set to `lanes` in the same
// undo step — `module` itself always (as above), the others when their N differs. On a Reverb only the Reverb (its lane
// cables are inside it).
// SL.1: the cable's KIND stays (`module`'s kLaneStereoSetting; every module set takes it with the N): on a cable of
// stereo lanes N is 2, 4 or 8 — 16 is refused ("a cable of stereo lanes has 2, 4 or 8 lanes (16 channels)").
EditResult setLaneCount(const Project& p, IdSource& ids, DeviceId module, uint32_t lanes);
// SL.1 (docs/plans/SL.md; pq/document/lanes.h "STEREO LANES"): the KIND of the lane cable of `module` (a Lanes, Merge,
// Unpack, Pack, Matrix or Spread group) — stereo lanes (lane k = the channel pair 2k, 2k + 1) or mono lanes — set for
// EVERY module with an N on that cable (lanes.h laneCableModules) in one undo step, as setLaneCount sets N: each
// module's inside rebuilt for (N, kind), kLaneStereoSetting set (1) or removed (mono) and, for the lane modules, the
// panel. N — the lane count — STAYS, so the cable's channels double or halve (8 mono lanes ↔ 8 stereo lanes = 16
// channels); to Stereo from 16 lanes N becomes 8 (16 channels is the widest lane cable), and the lane offsets of
// lanes 8 … 15 go as on any smaller N. `module` is always rebuilt, the others when their N or kind differs (so a cable
// whose modules disagree — LaneWidths::conflicts — is healed by one call). Kept: the Matrix's stage groups, controls
// and what is cabled between its stages; a Spread's Min and Max; the cables on the modules' own In and Out; the cables
// on Unpack's / Pack's lane jacks (made again on the new lane blocks, fresh wire ids); lane masks, lane offsets and
// spreads (they index lanes). Structural: one recompile; every channel's state starts fresh where its block is new.
// Refused: not a lane module; a Reverb (its lanes are inside it).
EditResult setLaneStereo(const Project& p, IdSource& ids, DeviceId module, bool stereo);
// FD.5 (pq/document/lanes.h "Lane mask"): the lane mask of `module` (a group or an atom block) set to the off bits
// `off` (bit i: lane i is not processed; 0: every lane — the setting is removed). One command, Structural (one
// recompile; the lanes that stay processed keep their state: lower.h "Lane mask"). Nothing when it is `off` already.
EditResult setLaneMask(const Project& p, DeviceId module, uint32_t off);
// FD.10 / FD.11 (pq/document/lanes.h "Lane tabs"; docs/plans/FD.md "FD.11"): PER-LANE OFFSETS of a module's controls.
// setLaneParam: value block `block`'s lane `lane` (< kMaxLaneTabs) shown at knob position `position` (an edit on that
// lane's page): its offset becomes position − All − spread i (FD.12; nullopt: the offset removed — the lane is All
// plus its spread again). One
// SetDeviceParam on "value__l<lane>": making or removing an offset is Structural (one recompile: the lowering adds
// the lanes' offsets), changing one is a Param write (no compile), as a knob drag on All. An edit of All
// (setDeviceParam on `value`) changes All only, and so moves every lane. Refused for a block that is no value block or
// that lowers as a literal (a menu / switch choosing a branch, a constant: lower.h "Structural value blocks" — one
// value for every lane).
EditResult setLaneParam(const Project& p, DeviceId block, uint32_t lane, std::optional<double> position);
// The offsets of lane `lane` of every control of `module` (lanes.h laneTabBlocks) removed: the lane is All again.
EditResult resetLane(const Project& p, DeviceId module, uint32_t lane);
// Every lane of `module` as lane `lane` is now: each control with an offset or a spread takes that lane's position as
// All (clamp01(All + spread + offset)), and every control loses all its offsets and its spread (every lane equals
// All). One undo step.
EditResult copyLaneToAll(const Project& p, DeviceId module, uint32_t lane);
// Every offset of every control of `module` removed (each lane is All plus its spread: the spread stays). One undo step.
EditResult resetAllLanes(const Project& p, DeviceId module);
// FD.12 (pq/document/lanes.h "Lane tabs"; docs/plans/FD.md "FD.12"): the LIVE SPREAD of a control.
// setLaneSpread: value block `block`'s spread ends set to `lo` / `hi` (offsets from All, clamped to −1 … 1; SL.4: lo
// > hi is kept, the lanes in reversed order) — 0 / 0 keeps the spread on at zero width (a drag back to the middle; clearLaneSpread removes it).
// `shape` / `seed` (nullopt: as stored) set its shape and Random's seed (0 … kSpreadMaxSeed). One step: making the
// spread (its first end stored) is Structural (one recompile); moving an end, and (SW-B-09) a shape or seed change
// (its fractions are runtime params), are Param writes (no compile), as a knob drag on All. Refused for a block that is no value block or
// lowers as a literal (as setLaneParam).
struct LaneSpreadChange {
  std::optional<double> lo, hi;
  std::optional<SpreadShape> shape;
  std::optional<uint32_t> seed;
};
EditResult setLaneSpread(const Project& p, DeviceId block, const LaneSpreadChange& change);
// The spread of `block` removed (lo, hi, shape, seed; nothing when it has none) — or, with `block` invalid, of every
// control of module `module`. One undo step, Structural.
EditResult clearLaneSpread(const Project& p, DeviceId module, DeviceId block = {});
// SL.5 (pq/document/lanes.h "Lane data"; docs/plans/SL.md "SL.5"): the LANE DATA of native engine `engine` (a
// "meta:<type>" block; its own state, path ""), one SetMetaLanes each (MetaData: never a compile; the link prepares
// the lanes whose record changed). Refused (InvalidArgument) for a block that is no native engine, a lane at or past
// the N of the cable its module is on (a removal always goes), a field that is no data knob of its type.
// setMetaLaneData: lane `lane`'s own record (null: removed — the lane follows All); stored without the type's data
// knobs (they are All's: lanes.h). Data that equals what the lane plays from All alone is stored all the same (an own
// record stays the lane's until it is reset).
EditResult setMetaLaneData(const Project& p, DeviceId engine, uint32_t lane, meta::DataPtr data);
// Data knob `field` on lane `lane`'s page at knob position `position`: its offset becomes position − All − spread i
// (nullopt: removed), as setLaneParam does for a value block.
EditResult setMetaLaneField(const Project& p, DeviceId engine, const std::string& field, uint32_t lane, std::optional<double> position);
// Data knob `field`'s live spread, as setLaneSpread (ends −1 … 1; lo > hi is kept: the lanes in reversed order).
EditResult setMetaFieldSpread(const Project& p, DeviceId engine, const std::string& field, const LaneSpreadChange& change);
// The spread of data knob `field` (every data knob's with `field` empty) of `engine` removed.
EditResult clearMetaFieldSpread(const Project& p, DeviceId engine, const std::string& field = {});
// resetLane / copyLaneToAll / resetAllLanes / clearLaneSpread (module-wide) / setLaneCount / setLaneStereo treat the
// lane data of the module's engines (lanes.h laneDataEngines) as its controls' lane values: Reset Lane drops lane i's
// offsets and own record; Copy Lane to All makes lane i's resolved record (metaLaneData) All's and drops every lane's
// data and spread; a smaller N drops the lanes that are gone.

// ---- FD.3: Spread (pq/document/modules.h "Spread") -------------------------------------------------------------------
// What of Spread group `module` (spreadInfo) changes: its lane count (2, 4, 8, 16), its shape, its seed (0 …
// kSpreadMaxSeed); nullopt: as it is. One undo step, a structural change (one recompile): the constants, the packs and
// the lerp rebuilt (spreadInside) for the new values, the settings set. Min and Max, the cables into them and every
// cable from the module's output stay; its panel is unchanged. With nothing to change it rebuilds the inside as it is
// (a hand-edited inside restored). Edit::devices: the new blocks.
// ops::addWire (connect, connectWire): a cable from a Spread's output into a target whose signal meets a lane cable of
// N lanes (lanes.h laneWidthAhead) also sets the Spread to N, in the same step.
// SL.1: `stereo`: its lanes' kind (N stereo lanes: each value on a lane's two channels; N = 2, 4, 8); N on connect
// takes the kind of the cable met too (lanes.h laneShapeAhead).
struct SpreadChange {
  std::optional<uint32_t> lanes;
  std::optional<SpreadShape> shape;
  std::optional<uint32_t> seed;
  std::optional<bool> stereo;
};
EditResult setSpread(const Project& p, IdSource& ids, DeviceId module, const SpreadChange& change);
// ---- FD.4: the Matrix (pq/document/modules.h "the Matrix"; docs/plans/FD.md "FD.4"; QUESTIONS Q?-FD.4-a) -------------
// setLaneCount on a Matrix group (matrixInfo) sets its N; setMatrixStages its stage count (1 … 4). One undo step each,
// structural (one recompile). What they keep, so that what the user patched inside survives:
//   - the Mix and Smear blocks (values, automation, cables), the Guard group, and every stage group that stays — so the
//     cables between the stage groups and any module cabled in between them stay;
//   - N: only the INSIDE of each "Mix k" / "Delays k" group is rebuilt (an edit inside one of those is lost);
//   - more stages: "Delays S", "Mix S + 1" … are added after the last Mix, and every cable that left its main output
//     leaves the new last Mix instead;
//   - fewer stages: the stage groups past the new last Mix go with what is inside them and their cables; whatever fed
//     the first removed Delays is cabled to whatever the removed last Mix fed (a module that sat between two removed
//     stages stays in the Matrix, uncabled on those sides).
// When the chain is no longer all there (a stage group, a control or the Guard was deleted), or the same N / stage
// count is asked again, the WHOLE inside is rebuilt: everything in the Matrix but its Mix and Smear blocks is replaced
// (the Guard switch keeps its state). The cables on the Matrix's own In and Out always stay. Edit::devices: the new
// blocks.
EditResult setMatrixStages(const Project& p, IdSource& ids, DeviceId matrix, uint32_t stages);
// FD.9 (QUESTIONS Q?-FD.9-b): "Wrap in Lanes / Merge" — an explicit action for a module with an N that sits on a plain
// stereo cable (a Matrix of 8 placed straight after a Delay Tap: its cable is refused, lanes.h laneRefusal). Every
// cable that brings a stereo signal into the module's lane cable (lanes.h laneCableEdges: into the module, or into the
// loop it sits in) gets a Lanes module of the module's N on it, every cable from that lane cable into a mixer or
// another stereo-only input a Merge — one per source port, placed in the group the cable runs in. One undo step.
// Refused when there is nothing to wrap (the cable already starts at a Lanes and ends at a Merge). Edit::devices: the
// new blocks.
EditResult wrapInLanes(const Project& p, IdSource& ids, DeviceId module);
// ---- FD.6: the Reverb (pq/document/modules.h "the Reverb"; docs/plans/FD.md "FD.6"; QUESTIONS Q?-FD.6-a) -------------
// Another preset (Room / Hall / Plate) and / or lane count for Reverb group `reverb` (reverbInfo): one undo step,
// structural (one recompile). The INSIDE is rebuilt from reverbBlocks for that preset and N — whatever the user patched
// inside is replaced (undo brings it back) — except the six panel knobs' value blocks that are still there: they keep
// their ids, so automation and cables on them stay. A preset CHANGE sets Size, Decay, Damp, Mod and Predelay to the
// preset's values and leaves Mix; an N change (also ops::setLaneCount on a Reverb) or the same preset again leaves every
// knob where it is (the same preset again: the hand-edited inside restored). The cables on the Reverb's own In and Out
// stay. Edit::devices: the new blocks.
struct ReverbChange {
  std::optional<ReverbPreset> preset;
  std::optional<uint32_t> lanes;
};
EditResult setReverb(const Project& p, IdSource& ids, DeviceId reverb, const ReverbChange& change);

}  // namespace pq::doc::ops
