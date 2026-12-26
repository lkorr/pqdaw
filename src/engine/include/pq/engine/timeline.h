#pragma once

// The engine timeline (T3.16): the audio-thread transport, the note sequencer and the automation renderer.
//
// ---- Threads -------------------------------------------------------------------------------------------------
//   publishSequence / publishAutomation / publishTempo, collect      any non-RT thread (one at a time)
//   post (commands), poll (reports)                                  the UI thread (one producer, one consumer)
//   process, apply, blockHook, eventSource, accessors                the audio thread (or an offline render loop)
// Images (SequenceImage, AutomationImage, TempoImage) are immutable and built off the audio thread. publish*()
// swaps an atomic pointer and retires the old image to an EpochReclaimer; the audio thread loads the pointers at
// the start of every block (never holding an old one across that point) and announces a quiescent state at the end
// of process(), so collect() frees retired images off the audio thread.
//
// ---- Transport -------------------------------------------------------------------------------------------------
// The song position is an int64 sample on the tempo map (TempoMap::ticksToSamples of the tick). Each block plays
// the song samples [P, P + frames) and the ticks [T0, T1) with T1 = firstTickAtOrAfterSample(P + frames), so a note
// at tick t sounds at exactly ticksToSamples(t), whatever the block size, and consecutive blocks partition the
// ticks. Play(t) / Locate(t) set P = ticksToSamples(t) and start the tick range at exactly t; Stop holds the
// position (Continue resumes there). Commands apply at the start of the next block (frame 0).
// Loop (arrangement loop [start, end) in ticks, Ableton semantics): when the playhead crosses ticksToSamples(end)
// from before it, the block is split at that sample — the wrap frame — and continues at ticksToSamples(start); ticks
// after firstTickAtOrAfterSample(loop end sample) (they round onto the wrap sample) are not played. A playhead
// already past the loop end plays on. Any number of wraps per block (a loop shorter than a block).
// Count-in (T6.6): Play / Record with countInBars = N > 0 locates to `tick` and holds there (playing() false,
// countingIn() true) for N bars of the signature at `tick` at the tempo at `tick` — frames = llround(N · beats per bar ·
// beat length in seconds · rate) — and the transport starts at exactly the frame where those bars end (inside a block:
// the frames before it hold, the frames from it play). Stop cancels it (the position stays at `tick`), Continue cancels
// it and plays, Locate moves where it will start. The block in which it ends describes frame 0 in its snapshot (still
// stopped); the next block's snapshot is playing.
// Recording (T6.7): Record also sets recording() and starts a new record session (recordSession() + 1); with
// TransportCommand::here while playing (or counting in) it only does that — the transport goes on where it is (Live's
// Record pressed during playback). RecordOff ends recording and keeps playing; Stop and Play end it too. What is
// recorded is the recorder's business (pq/engine/recorder.h: the song runs while recording()). SetPunch sets the punch
// region (ticks; recordWindow() gives it in samples, recomputed with every tempo map).
// A new tempo map keeps the musical position (the next tick to play) and recomputes the sample position from it.
// The ProcessContext snapshot (TransportSnapshot) describes frame 0 of the block: beat = fractional ticks / PPQ
// (quarter notes), bpm at that tick, beatsPerFrame = bpm / 60 / sr while playing, beatsPerBar and barStartBeat from
// the time-signature map. PX.8: the block's first jump of the song position — a loop wrap, or the start where a count-in
// ends — is in jumpFrame / jumpBeat / jumpBeatsPerFrame, so transport.beat's ramp (and barPhase, playing) jumps at that
// frame; a second wrap in one block (a loop shorter than the block) shows from the next block on.
//
// ---- Note events -------------------------------------------------------------------------------------------------
// Per track (the image's track index = the event slot; T3.17 wires slot k to instrument k): note-ons from the
// cursor, note-offs from a per-track heap of sounding notes, written in frame order into that track's event list
// (equal frames: offs before ons). A note-off at min(on + length, end of its clip pass). At a loop wrap, a locate or
// a stop, every sounding note gets a note-off at that frame (so locate releases all sounding voices; voices from other
// sources, e.g. live MIDI on the same instrument, are left alone). Note ids in events are per-track instance numbers
// (unique among sounding notes, below 0x80000000: AP.1's note stages own the ids above), not document ids.
// Chance and velocity range: SequenceImage's deterministic per-note-and-pass RNG (sequence.h).
// Image swap (sequence): sounding notes follow their track id. A sounding note that is still in the new image (same
// id, same start; findOccurrence) keeps sounding, with its note-off recomputed from the new length; if its pitch
// changed (Hz, PitchSource, ratio, harmonic: a tuning edit re-resolved it, or it was re-pitched) it is retuned at
// frame 0 by a Pitch event carrying its new identity (kNoteEventRetune, T2.6-fix3; bug-live-shape: its Hz glides, see
// "Note curves"), never cut. One that was removed
// gets a note-off at frame 0 of the first block of the new image. Notes of a track
// that disappeared are dropped (counted: its instrument goes away with the recompile). Cursors re-seek at the
// current tick: notes starting from it on play from the new image; notes that started earlier and are not sounding
// are not chased by a swap (an edit under the playhead does not start notes).
// Capacities: maxSoundingPerTrack (beyond it the earliest-ending note is cut early, counted) and maxEventsPerTrack
// per block (a note-on is only emitted while room remains for every pending note-off; dropped ons are counted).
// T7.16b (review M18): note-ons go before expression — when the list is too full for a note-on and its off, the
// block's newest plain curve events (Pitch / Gain ramps and steps; never a Sync, a conditional Gain or a retune) are
// dropped to make room (counted as droppedCurveEvents; they heal at the next breakpoint, see "Note curves"). Only
// when no such event is left is the note-on dropped.
//
// ---- Chase (T7.3, Q278: every note, as Live's "Chase MIDI Notes") ------------------------------------------------
// When the playhead JUMPS into the middle of a note while playing — Play / Record at a tick, Continue, a Locate while
// playing, the end of a count-in, an arrangement loop wrap — the note starts there: a fresh note-on at the jump's
// frame (after the note-offs of what sounded before), with the velocity and chance decision of its clip pass, its Hz
// and gain read from its curves at that tick and the ramps to their next breakpoints, and its note-off where it
// would have been. Its envelope starts at the jump (the voice does not know how long the note had sounded). Which
// notes: those of the clip pass under the new position whose start lies before it and whose end (cut at the pass
// end) after it — the notes that pass would be sounding had it played from its beginning; a clip-loop wrap is not a
// jump (notes are cut at it, as before). Found through the image's per-clip max-end tree (SequenceImage::covering:
// O((found + 1) · log notes) per track), at most maxSoundingPerTrack per track, in (start, id) order; a chased
// note-on needs the same room in the event list as any other (droppedNoteOns). A sequence swap does not chase.
//
// ---- Note curves (T7.1; sequence.h "Per-note curves") -------------------------------------------------------------
// A note with a pitch / gain curve starts at the curve's value at its note-on tick (NoteOn hz = hz · 2^(cents / 1200),
// NoteOn gain), wherever that tick lies in the curve, followed at the same frame by a Pitch / Gain ramp to the next
// breakpoint. VP.10b: pressure / timbre curves (voice.pressure / voice.timbre) work the same way with Pressure / Timbre
// events, except that the note-on carries no value: a curve whose value at the note-on is not the default (0 / 0.5)
// sends a step at the note-on's frame right after it; a changed curve on a swap steps to the new value (like gain).
// Every later breakpoint inside the note emits, at its exact sample (ticksToSamples of its tick), a ramp
// to the breakpoint after it — rampFrames = the samples between the two under the current tempo map — and a step
// first when the breakpoint is a jump; flat segments emit nothing. So the work is per breakpoint: the voice
// interpolates per sample (voices.h), and each ramp ends exactly on its breakpoint's value, so nothing accumulates.
// Events of one tick go out as offs, then curve events, then ons. Each sounding note keeps its curve cursor; a track
// keeps the tick of its next breakpoint, so a block without one costs the per-track compare it already paid for
// its next note. After its note-off a note gets no more curve events (its release tail finishes the running ramp).
// Synced unisons (T7.7; sequence.h): a gain point that lands with `sync` set sends its step as a conditional Gain
// event keyed by the event id of the sounding note `sync` on the track, after a Sync to that note when the jump's
// first point asks for one; when note `sync` is not sounding, neither is sent (the voice keeps its gain). The same
// when a note is re-synchronised inside such a span. After a chase, every chased note that landed in one is Synced.
// Seek / locate / loop: a chased note (see "Chase") starts at its curves' values at the new position; a note that
// starts after the new position starts mid-curve when its curve began earlier. Clip-loop passes replay the note and
// its curve.
// Image swap: a kept note (same id and start) whose curves are unchanged keeps its cursor and gets no event; if its
// curves changed it is re-synchronised at frame 0. Its PITCH glides (bug-live-shape: a drag that edits a sounding
// note's bend, vibrato or drawn curve sends a stream of swaps, one per UI frame; steps would staircase): a Pitch ramp
// from wherever the voice is to the new curve's value g samples on, g = kSwapGlideSeconds (5 ms) bounded by the rest
// of the block and by the curve's next point, then — when that point is later — the curve's own ramp from there to it
// as an event of the same block (frame g, put among the track's events in frame order at the block's end; past
// kMaxDeferred of them in one block the rest step as before), so no note keeps glide state; a retune (kNoteEventRetune: the identity
// moves at frame 0) glides the same way, with or without a curve. Its GAIN steps to the new curve's value at the
// playhead and ramps to the next breakpoint (T7.7's synced unisons key gain steps). A new tempo map re-sends the
// running ramps with their new lengths. Capacity: curve events are only emitted while room remains for every pending note-off, and a note-on
// (with its off) displaces the block's newest ones (T7.16b, see "Capacities"); a dropped one
// (TimelineStats::droppedCurveEvents) leaves the voice on its last ramp until the next breakpoint, whose ramp ends on
// the right value again. More than 4 · maxEventsPerTrack breakpoints and note-ons on one track in one block: the
// rest of the block's breakpoints collapse into one step per note at the block's last frame (bounded audio-thread
// time; TimelineStats::curveCollapses).
// Cost: an image without any curve runs the sequencer loop it ran before curves existed (playTrackImpl<false, …>).
//
// ---- Region warp (GR.4; sequence.h "Region warps", pq/core/time_warp.h) ------------------------------------------
// A track with a note warp R (SequenceImage::noteWarp) plays each note occurrence, whose clip semantics give it the
// unwarped song ticks u_on … u_off (u_off = min(u_on + length, pass end)), at song ticks R(u_on) … R(u_off) — the
// cursor turns content ticks into song ticks through R, and everything after it (frameOf, offTick: still at least one
// sample after the on, so a segment compressed to 0 ticks plays a one-sample note; the per-track next_ compare, the
// block's tick range, the idle compare) is unchanged. The cursor (passes, clips, notes), Sounding::on / shift and
// findOccurrence stay unwarped; nextOn and every heap off are song ticks. Seek: the first note with R(u) ≥ t is the
// first with u ≥ R⁻¹(t). Chase at song tick t: the notes with R(u_on) < t (⟺ u_on < R⁻¹(t)) whose warped end lies past
// t. Curves: a point at content tick p plays at R(p + shift) (nextCurveTick, ramp lengths, glides); a curve is read at
// the playhead through lastAt(t) (the last unwarped tick playing at or before t) and, at a sample, through the real
// inverse on the warp's piece. A ramp between two points is linear in samples, so inside a warp piece it follows the
// warped curve exactly and across a warp knot it bends (as across a tempo ramp). A swap gives every track its new
// warp before its sounding notes are carried (their offs and curves recompute through it) and resets the hints.
// Cost: one TrackClock per track (the warp and three WarpCursors); playTrackImpl<…, Warped> is compiled for warped
// tracks only — an image without any note warp runs the loops above unchanged; a warped track pays two cursor lookups
// per note-on (its on and its off: two compares and a division each, none on a slope-1 piece), one per curve point.
//
// ---- Automation ----------------------------------------------------------------------------------------------
// AutomationRenderer (automation.h) renders every lane per sample for the block's samples (same segments as the
// notes), or holds the value at the playhead while stopped. writeAutomatedParams() writes each lane's frame-0 value
// into a param block for param-rate consumers, and for a lane with an audio-rate consumer (AutomationLaneDesc::tap,
// T2.6-fix2) its buffer into the tap while the block moves (null while it is constant, and when the image is
// replaced or the timeline destroyed); automation(lane) is the audio-rate buffer. Lanes without a tap and with
// AutomationLaneDesc::perSample false render only their frame-0 value. T6.2: a lane with shiftFrames (its target unit
// is compensated by that many frames, pq/engine/latency_plan.h) is rendered while playing at the song samples that
// many frames earlier (AutomationRenderer::renderLane; T6.2b: per sample, so a tap's buffer is shifted too); while
// stopped it holds the playhead's value like every lane. After a loop wrap the frames whose song sample minus the shift
// lies before the loop start are rendered at the end of the previous pass (pos − shift + loop length, again while the
// passes go back that far: M6 review M1) — what the unit's delay lines replay then; before the first wrap since the
// playback started, at pos − shift as everywhere.
// GR.5 (groove regions that warp automation): a lane follows the automation warp R of its owner
// (AutomationLaneDesc::warpTrack: SequenceImage::automationWarpOf that track id; kNoWarpTrack: straight), resolved on
// every sequence / automation swap. A warped lane reads its points (unwarped ticks) at R⁻¹ of each sample's song tick
// — the real-valued inverse on R's linear pieces — so a point at u is reached at R(u). Such a lane is rendered on its
// own (AutomationRenderer::setSeparate, renderSeparateLane): its run splits at the samples of R's knots and each part
// is the lane's ordinary run at affinely mapped ticks (the renderer's fast paths stay; a ramping tempo maps its
// per-sample ticks). A shifted lane takes its shift in samples first, then R. While stopped it holds its value at
// R⁻¹(playhead). subBlocksAhead widens its motion test by the longest warp period. Unwarped lanes cost nothing more.
//
// ---- Audio clips (T5.4) -------------------------------------------------------------------------------------------
// The timeline owns the clip player (pq/engine/clip_player.h) and plays it on the same runs as the notes: every run of
// the playing transport plays the clips under [P, P + frames) of each clip slot; a stop, a locate and an arrangement
// loop wrap fade the sounding clips out (2 ms) and start the clips under the new position with a fade in; while
// stopped only those fades run. publishAudio swaps the AudioSequenceImage like the other images (an image whose voices
// still fade out after a swap stays held: hazards cur + prev). A tempo swap while playing fades the clips over too
// (their sample positions moved), except the Complex ones, which play on at the new tempo (ClipPlayer "Tempo changes while
// playing"); a new map and the clips built for it swap in one block, and a signature edit, which
// moves no sample, leaves the clips playing (AQ.21). clipPlayer() exposes the slots' audio for ProcessContext::clipIn. Pooled samples:
// the audio thread reads their residency (media::PooledSample::view) under TimelineConfig::sampleReclaimer, on which it
// announces a quiescent state at the end of every process() like on its own reclaimer.
//
// ---- Integration -----------------------------------------------------------------------------------------------
// process(sampleTime, frames) runs once per engine block (calls with the same engine sampleTime are no-ops, so the
// hooks below can all trigger it). blockHook() is an ImageRunner/ProgramHost/renderOffline BlockHook: it advances the
// timeline, writes the snapshot into ProcessContext::transport and the automated params. eventSource(k) is the
// EventSource for the VoiceEngine of track k: it copies track k's events of the block.

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <utility>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/core/epoch_reclaimer.h"
#include "pq/core/grown_buffer.h"
#include "pq/core/result.h"
#include "pq/core/spsc_ring.h"
#include "pq/core/time.h"
#include "pq/core/time_warp.h"
#include "pq/engine/audio_sequence.h"
#include "pq/engine/automation.h"
#include "pq/engine/clip_player.h"
#include "pq/engine/image_runner.h"
#include "pq/engine/note_events.h"
#include "pq/engine/program_image.h"
#include "pq/engine/sequence.h"

namespace pq::engine {

// The tempo and time-signature maps, as one immutable image.
class TempoImage {
public:
  TempoImage();  // 120 BPM, 4/4
  // Off the audio thread. Same rules as TempoMap::create / TimeSigMap::create (empty spans: the defaults).
  static Result<std::unique_ptr<TempoImage>> create(std::span<const TempoPoint> tempo,
                                                    std::span<const TimeSigChange> signatures);
  const TempoMap& tempo() const noexcept { return tempo_; }
  const TimeSigMap& signatures() const noexcept { return sig_; }
  // True when the tempo is one constant over [t0, t1] (both in one segment that does not ramp). RT-safe.
  bool constantBetween(double t0, double t1) const noexcept;
  // The tempo segment containing t: [*from, *to) (to = INT64_MAX for the last one); true when its BPM is constant.
  // RT-safe.
  bool segmentAt(Ticks t, Ticks* from, Ticks* to) const noexcept;
  // AU.1: a number unique to each image made (a copy keeps it: the same maps). Caches key on it, not on the address:
  // a freed image's address can come back for the next one. RT-safe.
  uint64_t serial() const noexcept { return serial_; }
  // AQ.21: equal keys = equal tempo points (a hash of them): only the signatures differ, no sample moves. RT-safe.
  uint64_t tempoKey() const noexcept { return tempoKey_; }

private:
  static uint64_t nextSerial() noexcept;  // off the audio thread (where images are made)
  uint64_t serial_ = nextSerial();
  uint64_t tempoKey_ = 0;  // (the default map's)
  TempoMap tempo_;
  TimeSigMap sig_;
  std::vector<Ticks> pointTick_;   // segment starts
  std::vector<uint8_t> ramps_;     // per segment: the BPM changes inside it
};

enum class TransportCommandKind : uint8_t {
  Play,      // locate to `tick` and play
  Stop,      // stop, holding the position
  Continue,  // play from the held position
  Locate,    // move to `tick` (playing or not)
  SetLoop,   // arrangement loop [loopStart, loopEnd), on when loopEnabled and loopEnd > loopStart
  // T6.6: the record entry point. Plays from `tick` like Play (after the count-in when countInBars > 0); T6.7: and
  // records (see "Recording" above).
  Record,
  RecordOff,  // T6.7: recording ends, the transport plays on
  SetPunch,   // T6.7: the punch region [punchIn, punchOut), on when punchEnabled and punchOut > punchIn
};

struct TransportCommand {
  TransportCommandKind kind = TransportCommandKind::Stop;
  bool loopEnabled = false;
  Ticks tick = 0;
  Ticks loopStart = 0, loopEnd = 0;
  // T6.6: Play / Record: this many bars of count-in first (0: none). See "Count-in" above.
  uint8_t countInBars = 0;
  // T6.7: Record while playing / counting in: record from here (no locate, no count-in). SetPunch: the region.
  bool here = false;
  bool punchEnabled = false;
  Ticks punchIn = 0, punchOut = 0;
};

// T6.7: the punch region in song samples (Timeline::recordWindow).
struct RecordWindow {
  bool punch = false;
  SampleTime in = 0, out = 0;
};

// T6.6: what the transport played in one process() call, as runs of consecutive samples (the metronome reads them,
// pq/engine/metronome.h). A Song run plays song samples [pos, pos + len) at block frames [frame, frame + len) (a loop
// wrap starts a new run); a CountIn run counts in frames [pos, pos + len) of the count-in at those block frames.
// DR.6: `wrap` marks the Song run that starts at the loop start right after a loop wrap (in the same block or the
// next one) — what tells a wrap from a locate.
struct TransportRun {
  enum Kind : uint8_t { Song, CountIn };
  uint32_t frame = 0, len = 0;
  SampleTime pos = 0;
  Kind kind = Song;
  bool wrap = false;
};

// T6.6: the count-in in progress (Timeline::countIn): `frames` long, `beats` clicks, beat k at frame
// llround(k · beatFrames) of it, an accent every `beatsPerBar` beats.
struct CountInState {
  bool active = false;
  SampleTime frames = 0;
  double beatFrames = 0.0;
  uint32_t beats = 0, beatsPerBar = 0;
  SampleTime pos = 0;  // frames counted so far
};

// What the UI hears back (lossy: when the ring is full the report is dropped; the UI keeps the newest it polled).
struct TransportReport {
  uint64_t block = 0;          // timeline blocks processed before this one
  Ticks tick = 0;              // the playhead at frame 0 of the block (the next tick to play)
  SampleTime songSample = 0;   // the same position in samples
  double bpm = 120.0;
  uint64_t loopWraps = 0;
  uint64_t commands = 0;       // commands taken from post() so far (T3.17: the UI knows which of its commands this
                               // report already reflects)
  bool playing = false;
  // T6.6: a count-in is running (playing is false; tick is where the transport will start): the beat it is on
  // (0-based, of countInBeats), with countInBeatsPerBar beats per bar.
  bool countingIn = false;
  uint32_t countInBeat = 0, countInBeats = 0, countInBeatsPerBar = 0;
  // T6.7: recording (see "Recording"), and the session it belongs to.
  bool recording = false;
  uint32_t recordSession = 0;
  // VS.26: what tells where the playhead is between two reports (pq/app/playhead_clock.h). `frame`: the engine frame of
  // the block's frame 0 (it only grows, whatever the transport does); hostTime: when the device takes it by the host's
  // clock, the callbacks' jitter taken out (HostClock; 0: unknown, as offline); lateFrames: how late a callback comes at
  // worst, lately. A count-in ends (the transport starts at `tick`) at the frame playsFrom. The loop it goes round in
  // (equal: none).
  int64_t frame = 0;
  double hostTime = 0.0;
  double lateFrames = 0.0;
  int64_t playsFrom = 0;
  Ticks loopStart = 0, loopEnd = 0;
};

// bug-live-shape (see "Image swap"): how long a kept note glides onto its new pitch / pitch curve after a swap, at
// most (the rest of the block, the curve's next point bound it). 5 ms: a step becomes a slope too short to hear as a
// portamento, and the voice is on the edited curve well within one UI frame (16.7 ms), so a drag's stream of edits
// does not lag behind the pointer.
inline constexpr double kSwapGlideSeconds = 0.005;

struct TimelineConfig {
  double sampleRate = 48000.0;
  uint32_t maxBlockFrames = 1024;
  uint32_t maxTracks = 64;              // images with more tracks are refused
  uint32_t maxEventsPerTrack = 512;     // note events per track per block
  uint32_t maxSoundingPerTrack = 256;   // notes sounding at once per track
  uint32_t maxAutomationLanes = 256;    // images with more lanes are refused
  uint32_t commandCapacity = 64;        // UI → audio commands in flight (power of two)
  uint32_t reportCapacity = 64;         // audio → UI reports (power of two)
  uint32_t reportEveryFrames = 256;     // while playing: a report at most every this many frames (0: every block);
                                        // transport commands always report at the next block
  // T5.4: the clip player (ClipPlayerConfig). clipSlots 0 = maxTracks.
  uint32_t clipSlots = 0;
  uint32_t maxClipVoices = 512;
  uint32_t clipStreamBuffers = 64;      // streamed clips playing at once (64 KiB of history each)
  double clipLookaheadSeconds = 0.5;
  double clipDeclickSeconds = 0.002;
  media::StreamPool* streams = nullptr;   // the sample pool's streams (null: streamed samples play their head only)
  EpochReclaimer* sampleReclaimer = nullptr;  // the sample pool's reclaimer (residency demotions); outlives the timeline
};

struct TimelineStats {
  uint64_t blocks = 0;
  uint64_t noteOns = 0, noteOffs = 0;
  uint64_t chanceSkips = 0;        // note-ons skipped by chance
  uint64_t droppedNoteOns = 0;     // no room in the track's event list this block
  uint64_t earlyOffs = 0;          // maxSoundingPerTrack exceeded: the earliest-ending note was cut
  uint64_t orphanedNotes = 0;      // sounding notes of a track missing from a new image
  uint64_t keptOnSwap = 0, stoppedOnSwap = 0;
  uint64_t retunedOnSwap = 0;      // kept notes whose pitch changed: a Pitch event (kNoteEventRetune) at frame 0
  uint64_t chasedNotes = 0;        // T7.3: note-ons (counted in noteOns too) of notes started in their middle
  uint64_t curveEvents = 0;        // T7.1: Pitch / Gain events emitted from note curves
  uint64_t droppedCurveEvents = 0; // T7.1: curve events without room in the track's event list
  uint64_t syncEvents = 0;         // T7.7: Sync events emitted (counted in curveEvents too)
  uint64_t curveResyncs = 0;       // T7.1: sounding notes re-synchronised to a changed curve (swap) or tempo map
  uint64_t curveCollapses = 0;     // T7.1: blocks whose breakpoints exceeded the per-block limit on a track
  uint64_t sequenceSwaps = 0, automationSwaps = 0, tempoSwaps = 0, audioSwaps = 0;
  uint64_t loopWraps = 0;
  uint64_t droppedReports = 0;
  uint64_t droppedRuns = 0;        // T6.6: runs beyond kMaxRuns in one block (a loop shorter than a block / 16)
  uint64_t countIns = 0;           // T6.6: count-ins started
};

class Timeline {
public:
  // Non-RT: allocates every buffer, ring and the reclaimer, registers the audio thread as its reader.
  explicit Timeline(const TimelineConfig& config);
  // Non-RT, after the audio thread stopped calling process(). Frees every image.
  ~Timeline();
  // TMM.13-fix1 L4: false when TimelineConfig::sampleReclaimer was given but had no reader slot left (the timeline
  // would then read what it protects unprotected; Engine::create refuses it).
  bool sampleReaderOk() const noexcept { return !sampleReaderFailed_; }
  Timeline(const Timeline&) = delete;
  Timeline& operator=(const Timeline&) = delete;

  // ---- Non-RT (one publishing thread at a time) ----
  // Errors: null image, more tracks / lanes than configured.
  Status publishSequence(std::unique_ptr<SequenceImage> image);
  Status publishAutomation(std::unique_ptr<AutomationImage> image);
  Status publishTempo(std::unique_ptr<TempoImage> image);
  // T5.4. Errors: null image, more clip slots than configured.
  // AQ.21: an image built for a tempo image that is not published yet (its tempoSerial) goes first, its tempo image
  // right after it: the audio thread takes the two in one block, and until then plays the old clips on the old map. The
  // other way round, a block between the two would play the old clips at the new map's positions.
  Status publishAudio(std::unique_ptr<AudioSequenceImage> image);
  // Frees retired images every reader has passed; returns how many. publish*() calls it too.
  size_t collect();
  size_t pendingImages() const { return reclaimer_.pending() + held_.size(); }
  // OPT E1: the per-track, per-lane and per-slot storage the images published so far made (the publishing thread's).
  size_t storageBytes() const noexcept {
    return (heapPool_[0].size() + heapPool_[1].size()) * sizeof(Sounding) + events_.size() * sizeof(NoteEvent) +
           automation_.bufferBytes() + clips_->storageBytes();
  }

  // ---- UI thread ----
  bool post(const TransportCommand& command) noexcept;  // false when the ring is full. RT-safe (wait-free)
  // Audio thread, before process(): what sounds on slot `track` ends and starts again at that block's frame 0 (as after
  // a locate to where the playhead stands: "Chase"). AF.2: a unit that was not running has none of it. RT-safe.
  void restartNotes(uint32_t track) noexcept {
    if (track < restart_.size()) restart_[track] = 1;
    restartAny_ = true;
  }
  bool poll(TransportReport& report) noexcept;          // the oldest unread report. RT-safe (wait-free)

  // ---- Audio thread ----
  // One engine block starting at engine time `sampleTime` (frames ≤ maxBlockFrames). A second call with the same
  // sampleTime does nothing (several hooks may trigger it). RT-safe.
  void process(int64_t sampleTime, uint32_t frames) noexcept;
  // MT.6: the end of the block for the reclaimers (images, pooled samples): at the end of process(), or, while the clip
  // player is deferred (ClipPlayer::setDeferred), after the clip slots' tasks rendered (the engine's clip finish).
  // RT-safe.
  void quiescent() noexcept;
  // Applies a command now (audio thread, or any thread while process() is not running: tests, offline). It acts at
  // frame 0 of the next block. RT-safe.
  void apply(const TransportCommand& command) noexcept;
  // VS.26: before process(): when the device takes that block's frame 0 (TransportReport::hostTime, lateFrames). RT-safe.
  void setHostTime(double host, double lateFrames) noexcept { host_ = host, late_ = lateFrames; }
  BlockHook blockHook() noexcept { return {&Timeline::onBlockHook, this, &paramWrites_}; }
  EventSource eventSource(uint32_t track) noexcept { return {&Timeline::onEventSource, &sources_[track]}; }
  // Lets collect() free images while the audio thread is not running (device stopped). RT-safe. The images the
  // audio thread holds (the ones its last block used: it keeps them across a stop) are never freed while they are
  // held, offline or not (T3.17-fix1: see Timeline::Hazard).
  void audioOffline() noexcept {
    reclaimer_.goOffline(reader_);
    if (sampleReclaimer_ != nullptr) sampleReclaimer_->goOffline(sampleReader_);
  }
  void audioOnline() noexcept {
    reclaimer_.goOnline(reader_);
    if (sampleReclaimer_ != nullptr) sampleReclaimer_->goOnline(sampleReader_);
  }

  // Results of the last block (audio thread). RT-safe.
  EventList events(uint32_t track) const noexcept {
    return {events_.data() + static_cast<size_t>(track) * cfg_.maxEventsPerTrack, eventCount_[track]};
  }
  // OP.4: process() ran for the block at `sampleTime` and left track `track` without a note event. RT-safe.
  bool noEventsAt(uint32_t track, int64_t sampleTime) const noexcept {
    return sampleTime == lastSampleTime_ && eventCount_[track] == 0;
  }
  uint32_t numTracks() const noexcept { return numTracks_; }
  const TransportSnapshot& snapshot() const noexcept { return snapshot_; }
  const AutomationRenderer& automation() const noexcept { return automation_; }
  // params[target] = frame-0 value, for every lane whose target < params.size(). RT-safe.
  void writeAutomatedParams(std::span<float> params) noexcept;
  // PX.8: whether the next block of `frames` frames (from the current song position, before process() takes the
  // commands posted since) should run as engine::kEngineSubBlockFrames sub-blocks (Engine::process), because
  // something the engine evaluates once per block changes in it and would be coarser at a large block: an automation
  // lane moves in it (AutomationImage::movesIn, shifted lanes included; any lane: its param-rate consumers read one
  // value per block), the arrangement loop wraps in it (or a shifted lane reads back across the loop start), or a
  // count-in ends in it. False while stopped. Conservative: a split only costs the per-block work three more times.
  // RT-safe.
  bool subBlocksAhead(uint32_t frames) const noexcept;
  // CP.10: the frame of the next block (from the current song position, as subBlocksAhead) at which another should begin; 0:
  // none. Params read their lanes at a block's first frame, so a value that steps inside a block is heard up to a block late,
  // by another amount in every lap of a loop. So: the first frame that is where the loop wraps (not in a loop shorter than
  // kEngineSubBlockFrames) or where a lane steps (AutomationImage::Steps; behind a latency: where it is heard, and where the
  // lanes there wrap; in a groove: where it moves the step), a step not before frame `least` (>= 1): an earlier one waits for
  // it. RT-safe.
  uint32_t cutAhead(uint32_t frames, uint32_t least = 1) const noexcept;

  // Audio-thread state (tests, inspection). RT-safe.
  bool playing() const noexcept { return playing_; }
  // T6.6: the count-in (active while it runs: the transport is held, playing() false) and the runs the last process()
  // played (song runs while playing, a count-in run while counting in; empty while stopped).
  bool countingIn() const noexcept { return countIn_.active; }
  const CountInState& countIn() const noexcept { return countIn_; }
  std::span<const TransportRun> runs() const noexcept { return {runs_, numRuns_}; }
  // T6.7: recording state (see "Recording").
  bool recording() const noexcept { return recording_; }
  // AP.8a (review M3): this block's first song run continues the last block's playhead under a NEW tempo map (a tempo
  // edit while playing: swapTempo keeps the tick, its song sample moved), not a locate. Note stages read it as
  // StageClock::remapped. RT-safe (valid after process()).
  bool tempoRemapped() const noexcept { return tempoRemapped_; }
  uint32_t recordSession() const noexcept { return recordSession_; }
  RecordWindow recordWindow() const noexcept { return punch_; }
  static constexpr uint32_t kMaxRuns = 16;
  Ticks position() const noexcept;                         // the next tick to play
  SampleTime songSample() const noexcept { return pos_; }  // its sample
  uint32_t soundingNotes(uint32_t track) const noexcept { return tracks_[track].heapSize; }
  const TimelineStats& stats() const noexcept { return stats_; }
  const SequenceImage* sequence() const noexcept { return seq_; }
  // GR.10: track `track`'s region warp as the cursor plays it (identity: none; an index past the tracks: identity).
  // Set on a sequence swap inside process(), read-only during the block. RT-safe.
  TimeWarp noteWarp(uint32_t track) const noexcept { return track < tracks_.size() ? tracks_[track].clock.warp : TimeWarp{}; }
  // GL.1: the note warp `follow` names (Both: noteWarp; Bar / Beat: one layer of the groove alone, for note stages).
  TimeWarp noteWarp(uint32_t track, WarpFollow follow) const noexcept {  // RT-safe
    if (track >= tracks_.size()) return TimeWarp{};
    const TrackClock& c = tracks_[track].clock;
    return follow == WarpFollow::Bar ? c.bar : follow == WarpFollow::Beat ? c.beat : c.warp;
  }
  const AudioSequenceImage* audio() const noexcept { return audio_; }
  // T5.4: the clip player (its outputs: channels() / active(); stats). The accessors are RT-safe; setStreamFill is not.
  ClipPlayer& clipPlayer() noexcept { return *clips_; }
  const ClipPlayer& clipPlayer() const noexcept { return *clips_; }
  const TempoImage& tempoImage() const noexcept { return *tempo_; }
  // AP.7: OFFLINE ONLY (pq/engine/note_stage_offline.h; never on the audio thread: it allocates): every note-on appends
  // (its event note id, the document note id it plays) to `log`. Null (the default): nothing (one branch per note-on).
  void setNoteLog(std::vector<std::pair<uint32_t, uint32_t>>* log) noexcept { noteLog_ = log; }

private:
  static constexpr Ticks kNever = INT64_MAX;
  std::vector<std::pair<uint32_t, uint32_t>>* noteLog_ = nullptr;  // AP.7

  // T7.1: note curves (see "Note curves"); VP.10b: Pressure / Timbre (voice.pressure / voice.timbre).
  enum class CurveKind : uint8_t { Pitch, Gain, Pressure, Timbre };
  static constexpr uint32_t kCurveKinds = 4;
  struct Sounding {
    Ticks off;
    // Tie-break: earlier note-ons end first at equal ticks. The low 32 bits of the track's note-on count, compared
    // with wrap-around (earlier(a, b)): sounding notes are never 2^31 note-ons apart. (VP.10b: 32 bits keep 64 bytes.)
    uint32_t order;
    uint32_t instance;    // the event note id
    Ticks on;
    // T7.1: arrangement tick of one of the note's curve points = its content tick + shift (= on − the note's start).
    Ticks shift;
    uint32_t noteId;      // the document note id
    float hz;             // the note's Hz (its curve's 0 ¢); an image swap retunes it when the image's note changed
    float releaseVelocity;
    // T7.1: the curve cursor. `curve` is the note's block in the image's curves() (NoteCurves::begin); *Next = the
    // first point not yet played (tick > the playhead).
    uint32_t curve;
    // Per CurveKind (Pitch, Gain, Pressure, Timbre; VP.10b the last two): points, and the next one not yet played.
    uint16_t cnt[kCurveKinds], nxt[kCurveKinds];
    uint16_t count(CurveKind k) const noexcept { return cnt[static_cast<uint32_t>(k)]; }
    uint16_t& next(CurveKind k) noexcept { return nxt[static_cast<uint32_t>(k)]; }
    uint16_t next(CurveKind k) const noexcept { return nxt[static_cast<uint32_t>(k)]; }
    // Where the curve of kind k starts in the image's curves(), relative to `curve` (the header is at 0).
    uint32_t offset(CurveKind k) const noexcept {
      const auto i = static_cast<uint32_t>(k);  // branch-free: 1 + the counts before kind k
      return 1u + (i > 0 ? cnt[0] : 0u) + (i > 1 ? cnt[1] : 0u) + (i > 2 ? cnt[2] : 0u);
    }
    bool anyCurve() const noexcept { return (cnt[0] | cnt[1] | cnt[2] | cnt[3]) != 0; }
    bool anyExpression() const noexcept { return (cnt[2] | cnt[3]) != 0; }
  };
  // One cache line (VP.10b's pressure / timbre cursors fit with a 32-bit `order`). The identity a note sounds with
  // (ratio, harmonic, PitchSource) is not copied here; a swap reads it from the image the note sounds from.
  static_assert(sizeof(Sounding) == 64);
  static bool laterOrder(uint32_t a, uint32_t b) noexcept { return static_cast<int32_t>(a - b) > 0; }
  struct Cursor {
    uint32_t clip = 0, clipEnd = 0;  // into the image's clips
    int64_t pass = 0;
    Ticks passStart = 0, passContent = 0, passEnd = 0;  // unwarped song ticks (GR.4: the clip's own frame)
    uint32_t note = 0, noteEnd = 0;
    Ticks nextOn = kNever;   // song tick of the next note-on (GR.4: R(nextOnU))
    Ticks nextOnU = kNever;  // GR.4: its unwarped tick (= nextOn on an unwarped track; only warped tracks read it)
  };
  // GR.4 (see "Region warp"): the track's note warp R (identity: unwarped) and its lookup hints — the cursor's
  // note-ons, the note-offs computed at note-ons, and everything else (curve points, seeks, chases). Reset when the
  // image is replaced.
  struct TrackClock {
    TimeWarp warp;
    TimeWarp bar, beat;  // GL.1: the groove's layers alone (the note stages' Follow; the cursor never reads them)
    WarpCursor on, off;
    mutable WarpCursor curve;
    Ticks song(Ticks u) const noexcept { return warp.fwd(u, curve); }  // RT-safe
    // The last unwarped tick that plays at or before song tick `at` (R(x) ≤ at ⟺ x ≤ lastAt(at)). RT-safe.
    Ticks lastAt(Ticks at) const noexcept { return warp.identity() ? at : warp.inv(at + 1, curve) - 1; }
    // The real-valued inverse at a fractional song tick (linear on the warp's piece). RT-safe.
    double unwarp(double y) const noexcept;
  };
  struct TrackState {
    Cursor cur;
    TrackClock clock;  // GR.4
    Sounding* heap = nullptr;  // min-heap by (off, order), capacity maxSoundingPerTrack
    uint32_t heapSize = 0;
    uint32_t id = 0;
    uint64_t order = 0;
    Ticks nextCurve = kNever;  // T7.1: the earliest next breakpoint of its sounding notes (may be early, never late)
  };
  struct SourceSlot {
    Timeline* timeline;
    uint32_t track;
  };

  static void onBlockHook(void* self, int64_t sampleTime, uint32_t frames, TransportSnapshot& transport,
                          std::span<float> params) noexcept;
  static void onEventSource(void* slot, int64_t sampleTime, uint32_t frames, EventBuffer& out) noexcept;

  void drainCommands() noexcept;
  void pickUpImages() noexcept;
  void swapSequence(const SequenceImage* next) noexcept;
  // withClips: the clips built for `next` are taken in this block too. True: they move with it (*move for setImage).
  bool swapTempo(const TempoImage* next, bool withClips, ClipPlayer::Move* move) noexcept;
  void updateLoopSamples() noexcept;
  void releaseTrack(uint32_t track, uint32_t frame) noexcept;
  void releaseAll(uint32_t frame) noexcept;           // note-offs for every sounding note at `frame`
  void seekAll(Ticks t) noexcept;
  void seek(uint32_t track, Ticks t) noexcept;  // t: song ticks (GR.4: the cursor seeks to R⁻¹(t))
  void setupPass0(Cursor& c) noexcept;
  template <bool Warped>
  void computeNextOn(Cursor& c, TrackClock& k) noexcept;
  void playBlock(uint32_t from, uint32_t frames) noexcept;  // plays block frames [from, frames)
  void startCountIn(Ticks tick, uint32_t bars) noexcept;    // T6.6
  void pushRun(uint32_t frame, uint32_t len, SampleTime pos, TransportRun::Kind kind) noexcept;
  Ticks resolveTick() noexcept;                       // nextTick_, computing it from pos_ when lazy
  void refreshMinNext() noexcept;
  // T7.1: the sequencer's loop, compiled twice: Curves = false for an image without any note curve (the loop as it
  // was before curves: no breakpoint compare, no curve lookup at a note-on), true otherwise.
  // GR.4: and twice more, Warped = true for a track with a region warp (the note-on / note-off ticks through R).
  template <bool Curves, bool Warped>
  void playTrackImpl(uint32_t track, uint32_t frame, SampleTime s0, uint32_t len, Ticks t0, Ticks t1) noexcept;
  void renderAutomation(uint32_t frame, SampleTime s0, uint32_t len, bool wholeBlock) noexcept;
  // GR.5: lane `l` (shifted and / or warped) over song samples [s, s + n) into frames [frame, frame + n).
  void renderSeparateLane(uint32_t l, SampleTime s, uint32_t n, uint32_t frame, bool wholeBlock) noexcept;
  // Every lane held at the playhead's value (stopped; GR.5: warped lanes at their own tick).
  void holdAutomation(uint32_t frame, uint32_t len, bool wholeBlock) noexcept;
  // CP.10: the lane tick that is read at song tick `y` under `w`, as renderSeparateLane maps it.
  static double laneTick(const TimeWarp& w, double y, WarpCursor& cur) noexcept;
  // GR.5: each lane's warp from the current sequence image (on a sequence or automation swap).
  void resolveLaneWarps() noexcept;
  // The ticks of song samples [s0, s0 + len) (tA, tB: those of s0 and s0 + len) for the automation renderer.
  TickSpan tickSpan(SampleTime s0, uint32_t len, double tA, double tB) noexcept;
  void computeSnapshot() noexcept;
  // Event output.
  bool pushEvent(uint32_t track, const NoteEvent& e) noexcept;
  // T7.16b: drops this block's newest plain curve events until a note-on and every pending off (`sounding` + 1) fit.
  // False: not enough of them (the note-on is dropped). Out of line: only on overflow.
  bool roomForNoteOn(uint32_t track, uint32_t sounding) noexcept;
  void emitOff(uint32_t track, const Sounding& s, uint32_t frame) noexcept;
  static void setIdentity(NoteEvent& e, const SequenceImage::Note& n) noexcept;  // ratio, harmonic, tuning identity
  enum class CurveSync : uint8_t {
    Breakpoint,  // the playhead is on the cursor's breakpoint: a step only at a jump, then the ramp to the next
    Step,        // a step to the curve's value at the playhead, then the ramp (a changed curve, a collapsed block)
    Resume,      // only the ramp, from wherever the voice is (a new tempo map; after a retune step)
  };
  // Where curve events go: the image the note's curves are in, the track's event list, the block frame and its song
  // sample, and how many note-offs are still to come on the track (room is kept for them).
  struct CurveOut {
    const SequenceImage* image;
    const TrackClock* clock;  // GR.4: the track's warp (the image's)
    uint32_t track, frame, pendingOffs;
    SampleTime sample;
    // T7.7: the sounding notes a `sync` note id is looked up in (null: the track's heap; a swap passes the old one).
    const Sounding* heap = nullptr;
    uint32_t heapSize = 0;
  };
  Ticks nextCurveTick(const SequenceImage& image, const TrackClock& k, const Sounding& s) const noexcept;
  // Moves the cursor of `kind` past tick `at` and returns the curve's value there, or (given a sample) at the tick of
  // song sample `sample`: where a re-synchronised voice really is (the tick `at` rounds onto that sample).
  float curveLocate(const SequenceImage& image, const TrackClock& k, Sounding& s, CurveKind kind, Ticks at,
                    SampleTime sample = INT64_MIN) const noexcept;
  // The ramp from `value` (the curve at the playhead) to the cursor's breakpoint, if there is one and it differs.
  void curveRamp(const CurveOut& o, const Sounding& s, CurveKind kind, float value) noexcept;
  void curveSync(const CurveOut& o, Sounding& s, CurveKind kind, CurveSync mode, Ticks at) noexcept;
  // The event that moves note `s` to `value` of a curve of `kind` (a step: ramp 0).
  static NoteEvent curveEvent(CurveKind kind, uint32_t frame, const Sounding& s, float value, uint32_t ramp) noexcept;
  // bug-live-shape (see "Image swap"): a kept note's new pitch — a changed pitch curve, a retune (`retune`: the event
  // also carries `n`'s identity) — as a glide from where the voice is to the new curve at the glide's end, then the
  // curve's ramp from there. `at`: the playhead tick.
  void swapGlide(const CurveOut& o, Sounding& s, const SequenceImage::Note& n, bool retune, Ticks at) noexcept;
  // The glides' follow-up ramps (frame g of the swap's block), put into their tracks' events in frame order once the
  // block's events are all out (a track's events are written in time order). kMaxDeferred per block; past it a note
  // steps as before the glide existed.
  struct Deferred {
    uint32_t track;
    NoteEvent e;
  };
  static constexpr uint32_t kMaxDeferred = 256;
  void insertDeferred() noexcept;
  // T7.7: the gain point the cursor of `s` landed on: its `sync` note (0: none) and, when it is the second point of
  // a jump, the first point's (0: none).
  struct SyncAt {
    uint32_t key = 0, copy = 0;
  };
  SyncAt syncAt(const SequenceImage& image, const Sounding& s) const noexcept;
  // The event id of document note `noteId` sounding on the track (the newest), or 0.
  uint32_t instanceOf(const CurveOut& o, uint32_t noteId) const noexcept;
  bool pushCurveEvent(const CurveOut& o, const NoteEvent& e) noexcept;
  // A note-on with curves (s.on its tick): the note-on with hz and gain from the curves there, the ramps to the next
  // breakpoints, and the sounding note (its cursor set) pushed on the track's heap.
  // `at`: the tick the note starts sounding at (s.on, or later for a chased note).
  void startCurvedNote(uint32_t track, NoteEvent e, Sounding s, uint32_t frame, SampleTime sample, Ticks at) noexcept;
  // T7.3 (see "Chase"): starts the notes of `track` under tick `t` that began before it, at `frame`.
  void chase(uint32_t track, Ticks t, uint32_t frame, SampleTime sample) noexcept;
  void chaseAll(Ticks t, uint32_t frame) noexcept;
  // Every breakpoint at tick `at` of the track's sounding notes; refreshes TrackState::nextCurve.
  void playCurves(uint32_t track, Ticks at, uint32_t frame, SampleTime sample, CurveSync mode) noexcept;
  void resyncCurvesToTempo() noexcept;
  // Heap.
  void heapPush(TrackState& t, const Sounding& s) noexcept;
  Sounding heapPop(TrackState& t) noexcept;
  void refreshNext(uint32_t track) noexcept;

  TimelineConfig cfg_;
  // Publication.
  std::atomic<SequenceImage*> pubSeq_{nullptr};
  std::atomic<AutomationImage*> pubAuto_{nullptr};
  std::atomic<TempoImage*> pubTempo_{nullptr};
  std::atomic<AudioSequenceImage*> pubAudio_{nullptr};  // T5.4
  // T6.x-fix-warp (M6 review H2, L15): stretchers publishAudio built for its images' Complex clips, handed to the clip
  // player at the next block before the image (a lock-free push; the audio thread takes the whole list).
  std::atomic<dsp::StretchPool::Slot*> pubStretch_{nullptr};
  std::mutex stretchMutex_;           // publishers: the planned counts
  uint32_t stretchPlanned_[2] = {0, 0};  // stereo, mono stretchers built so far
  // T3.17-fix1: which images the audio thread holds, per kind (sequence, automation, tempo): `cur` = the one it uses
  // (kept across blocks and across a device stop), `cand` = a newer one it is about to take (hazard-pointer
  // protocol: store the candidate, re-read the published pointer, take it only if it did not change; bounded, else
  // it tries again next block). A replaced image that is either one waits in held_ (publishing thread only), and goes
  // to the reclaimer once the audio thread has let go of it. Before, an image was retired as soon as it was
  // replaced, but the audio thread keeps using its current image until the next block's pick-up: a stopped
  // (offline) device, or a quiescent state between its pick-up and the publish, let collect() free an image the
  // next block read.
  struct Hazard {
    std::atomic<const void*> cur{nullptr};
    std::atomic<const void*> cand{nullptr};
  };
  Hazard hazard_[5];  // sequence, automation, tempo, audio, the audio image whose voices still fade out (T5.4)
  std::vector<std::pair<void*, void (*)(void*) noexcept>> held_;
  void retireImage(void* old, void (*deleter)(void*) noexcept);
  bool hazardous(const void* p) const noexcept;
  template <class T>
  const T* acquireImage(std::atomic<T*>& pub, Hazard& h, const T* cur, const T* ifNull) noexcept;
  EpochReclaimer reclaimer_{1};
  EpochReclaimer::ReaderId reader_{0};
  SpscRing<TransportCommand> commands_;
  SpscRing<TransportReport> reports_;
  std::unique_ptr<TempoImage> defaultTempo_;

  // Audio thread: current images.
  const SequenceImage* seq_ = nullptr;
  bool seqCurves_ = false;  // T7.1: seq_ has note curves (SequenceImage::hasCurves)
  bool seqWarped_ = false;  // GR.4: seq_ has a note warp (SequenceImage::hasNoteWarps)
  const AutomationImage* auto_ = nullptr;
  const TempoImage* tempo_ = nullptr;
  const AudioSequenceImage* audio_ = nullptr;  // T5.4
  std::unique_ptr<ClipPlayer> clips_;
  EpochReclaimer* sampleReclaimer_ = nullptr;
  EpochReclaimer::ReaderId sampleReader_{0};
  bool sampleReaderFailed_ = false;  // TMM.13-fix1 L4
  // Transport.
  double host_ = 0.0, late_ = 0.0;  // VS.26: setHostTime
  bool playing_ = false;
  bool releasePending_ = false;  // release every sounding note at the next block's frame 0 (stop, locate, wrap)
  bool seekPending_ = false;     // re-seek the cursors at nextTick_ before the next block plays
  bool tempoRemapped_ = false;   // AP.8a: this block's tempo swap moved a playing song position (tempoRemapped)
  bool snapshotDirty_ = true;
  bool reportPending_ = true;
  bool holdValid_ = false;       // stopped: the automation buffers hold the values at the playhead
  uint64_t paramWrites_ = 0;      // bumped by writeAutomatedParams when it changed a param (BlockHook::paramWrites)
  CountInState countIn_;         // T6.6
  TransportRun runs_[kMaxRuns];  // T6.6: the runs of the current block
  uint32_t numRuns_ = 0;
  bool recording_ = false;       // T6.7
  uint32_t recordSession_ = 0;
  bool punchEnabled_ = false;
  Ticks punchIn_ = 0, punchOut_ = 0;
  RecordWindow punch_;
  bool loopEnabled_ = false, loopOn_ = false;
  Ticks loopStart_ = 0, loopEnd_ = 0;
  SampleTime loopStartSample_ = 0, loopEndSample_ = 0;
  SampleTime pos_ = 0;           // song sample at frame 0 of the next block
  Ticks nextTick_ = 0;           // first tick of the next block's range (when !tickLazy_)
  // T3.17-fix3 (M3 review M16): chance and velocity range are drawn per (seed, note, clip pass, playback pass): the
  // playback pass counts transport starts (Play, Continue, a Locate while playing) and arrangement loop wraps, so
  // every playback and every loop repeat decides anew, and a given seed and command sequence (an offline render)
  // decides the same way every time.
  uint64_t playbackPass_ = 0;
  uint64_t loopWrapsInRun_ = 0;  // M6 review M1: loop wraps since the playback started (Play, Continue, a locate)
  uint64_t wrapsInRuns_ = 0;     // DR.6: loopWrapsInRun_ as of the last Song run pushed (TransportRun::wrap)
  // A note's off tick: at least one sample after its on sample (M3 review L4: a note shorter than a sample rounded its
  // off onto its on sample and never sounded).
  Ticks offTick(Ticks on, Ticks off) const noexcept;
  bool tickLazy_ = false;        // nextTick_ is firstTickAtOrAfterSample(pos_), not computed yet
  int64_t lastSampleTime_ = INT64_MIN;
  uint32_t blockFrames_ = 0;  // bug-live-shape: the frames of the block being processed (a swap's glide stays inside it)
  std::unique_ptr<Deferred[]> deferred_ = std::make_unique<Deferred[]>(kMaxDeferred);  // (allocated with the timeline)
  uint32_t deferredCount_ = 0;
  TransportSnapshot snapshot_;
  Ticks barStartTick_ = 0, barEndTick_ = 0;  // the bar containing the last snapshot's tick
  double beatsPerBar_ = 4.0;
  TimeSignature barSig_;
  Ticks bpmFrom_ = 0, bpmTo_ = 0;            // the constant-tempo segment of the last snapshot (empty: none)
  double bpmConst_ = 120.0;
  uint64_t framesSinceReport_ = UINT64_MAX / 2;
  uint64_t commandsPosted_ = 0;  // commands drained from the post() ring
  // Sequencer.
  uint32_t numTracks_ = 0;
  std::vector<uint8_t> restart_;  // per slot: restartNotes
  bool restartAny_ = false;
  uint32_t nextInstance_ = 1;    // event note ids: unique across tracks (wrap below 0x80000000, skipping 0: T6.4, AP.1)
  std::vector<TrackState> tracks_;
  std::vector<Ticks> next_;      // per track: min(next note-on, next note-off) — the per-track fast path
  SampleTime minNextSample_ = INT64_MAX;  // ticksToSamples(min over tracks of next_) — the per-block fast path
  bool minNextDirty_ = true;
  // OPT E1: maxTracks × maxSoundingPerTrack and × maxEventsPerTrack of address space, memory for the tracks of the largest
  // image published so far (publishSequence).
  GrownBuffer<Sounding> heapPool_[2];
  uint32_t heapPoolSide_ = 0;
  std::vector<TrackState> scratchTracks_;
  std::vector<uint8_t> matchedScratch_;
  std::vector<uint32_t> chaseScratch_;  // T7.3: note indices found by one chase (maxSoundingPerTrack)
  GrownBuffer<NoteEvent> events_;
  std::vector<uint32_t> eventCount_;
  bool anyEvents_ = false;
  std::vector<SourceSlot> sources_;
  // Automation.
  AutomationRenderer automation_;
  AlignedBuffer<double> tickBuf_;  // per-sample ticks while the tempo ramps
  // GR.5: per lane its warp (from seq_) and lookup hint; the lanes render() leaves to renderSeparateLane (shifted or
  // warped), ascending; how far a warp moves a tick at most (its longest period: subBlocksAhead widens by it).
  std::vector<TimeWarp> laneWarp_;
  std::vector<WarpCursor> laneCursor_;
  std::vector<uint32_t> separate_;
  uint32_t numSeparate_ = 0;
  // Per lane, for a shifted one: its buffer holds its value for whole blocks inside the song samples [from, to) (its own,
  // the shift taken off): no tick conversion there. from = INT64_MAX: not known.
  struct LaneRest {
    SampleTime from = INT64_MAX, to = INT64_MIN;
  };
  std::vector<LaneRest> laneRest_;
  void forgetLaneRests() noexcept;
  bool anyLaneWarp_ = false;
  Ticks laneWarpReach_ = 0;
  AlignedBuffer<double> warpTickBuf_;  // a warped lane's per-sample ticks while the tempo ramps
  struct WarpMap {                     // x = x0 + (tick − y0) · k on the current piece (TickSpan::exact of a warped run)
    double x0 = 0.0, y0 = 0.0, k = 1.0;
  } warpMap_;
  SampleTime exactFrom_ = 0;               // the run TickSpan::exact describes
  SampleTime lastTickSample_ = INT64_MIN;  // samplesToTicks cache: the last segment's end
  double lastTickValue_ = 0.0;
  TimelineStats stats_;
};

}  // namespace pq::engine
