#pragma once

// Edit builders (BS.4: one part of the edit operations; what they are, their rules: edit_core.h).

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pq/core/grid.h"
#include "pq/document/edit_core.h"

namespace pq::doc::ops {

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
// BR25.D (Live's Ctrl + Shift-drag on a clip's content): what each clip plays moves `delta` ticks later (negative: earlier)
// under its bounds. Those stay, and so do the fades; the loop brace and the warp markers belong to the content and go with it:
// only the start marker changes. A clip playing its loop goes round it; other audio stops where its file ends at the clip's
// edge; notes go as far as they are taken. One Batch (empty: nothing moved). `from`: a drag that edits as it goes: `delta`
// counts from the clips as they were there (its press), so there and back is exact.
EditResult slideClipContents(const Project& p, std::span<const ClipRef> clips, Ticks delta, const Project* from = nullptr);
// How far one clip's content can go (`lo` ≤ 0 ≤ `hi`; both 0: nowhere, it plays all of its file).
struct SlideRange {
  Ticks lo = 0, hi = 0;
};
SlideRange clipSlideRange(const Project& p, const ClipRef& clip);
// A clip as slideClipContents leaves it (a drag's preview): a note clip's start marker, or the audio clip.
struct ClipSlid {
  Ticks contentStart = 0;
  AudioClipPtr audio;
};
ClipSlid slidClip(const Project& p, const ClipRef& clip, Ticks delta);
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
// BR25.C: the clips follow their track's groove from now on: one that holds a groove already (AudioClip::playedTime) lets
// go of it, and one that is not warped is warped as setWarpMode does (`warp`: a warped mode), so that what is inside it
// moves and not its start alone. One step for all.
EditResult moveWithGroove(const Project& p, std::span<const ClipRef> clips, AudioWarp warp);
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
// QZ.1: quantize audio, as Live does (manual, "Quantizing Audio"): onto every line of `grid` the hit nearest to it is moved,
// `amountPercent` of the way, by a warp marker; the audio between stretches. The hits are the sample's transients (`onsets`:
// source frames, ascending) and the clip's own warp markers; a transient has a line before a marker that is on none. Hits
// that get no line (a flam's second) go along with the audio around them, but one that has a marker keeps its place. One
// undo step for all the clips.
//   What moves   the hits the clip plays whose line is in `part` (song ticks; none: the whole clip; a clip it does not meet
//                stays). Everything else stays where it is, what the clip does not play included: markers hold it at both
//                ends (at the next transient where a hit takes the end itself). A hit whose line is before the clip's start
//                or at its end stays too: it would no longer be heard.
//   The lines    the song's: in a clip whose beats lie beside them (its start trimmed off the grid) the content's origin
//                moves by less than a cell, which nothing hears, so its own grid is the song's from then on.
//   An Off clip  is warped first (`offMode`), from the shape it has, as setWarpMode does.
// InvalidArgument: the grid is off, no clip has a hit to move, too many markers.
struct AudioQuantizeTarget {
  ClipRef clip;
  std::span<const double> onsets;
};
EditResult quantizeAudioClips(const Project& p, std::span<const AudioQuantizeTarget> targets, const Grid& grid, int amountPercent = 100,
                              std::optional<TickRange> part = std::nullopt, AudioWarp offMode = AudioWarp::Beats);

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
// `regions` of the render (file frame 0 = tick `origin`); `track` itself is left as it is (TA.1). Selection: the new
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

}  // namespace pq::doc::ops
