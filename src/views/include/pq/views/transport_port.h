#pragma once

// TransportPort (T3.7): how views start/stop playback and read the playhead without depending on the engine.
// `views` never includes `engine` (ARCHITECTURE §1); `app` implements this interface over the engine (T3.17) and,
// until then, over a wall-clock simulation (pq/app/sim_transport.h). Tests use FakeTransport
// (pq/views/fake_transport.h), which records every request.
//
// Plain data only: positions are int64 ticks (PPQ 221760), the loop is three numbers. The port is called on the UI
// thread; an engine implementation turns calls into EngineCommands (SPSC) and reads the playhead from the lossy
// EngineReport ring, so playhead() is a cheap copy of the last report and may lag the audio by up to a block.
//
// Semantics (Ableton Live's transport):
//   play(from)          start playback at `from` (Space plays from the start marker the views keep).
//   stop()              stop; the stopped position is remembered for continuePlayback().
//   continuePlayback()  Shift+Space: resume from where playback stopped (or the last locate while stopped).
//   locate(t)           jump: while playing, playback continues from t; while stopped, t becomes the position
//                       continuePlayback() resumes from.
//   setLoop(l)          the arrangement loop the transport wraps at while it is enabled (mirrors the document's
//                       LoopRegion; ViewContext keeps it in sync).
//   playhead()          the last known transport state. Views read it only while playing. What decides something asks
//                       it: whether it plays, records or counts in, where a stop resumes, which clip is live.
//   shownPlayhead()     VS.26: the same state, with the position at the time of the frame that is being drawn: it moves on
//                       every frame, evenly, whatever the audio's blocks (playhead() stands still between two reports).
//                       Every view asks it for what it DRAWS at the playhead, and all of one frame get the same answer.
//                       A jump (play, stop, locate, a loop's end) shows at its moment; while it plays on it never goes
//                       back. jumpsIn tells when the loop's end is due. Default: playhead().
//   auditionHz(hz, velocity, durationMs)
//                       T3.11: preview one pitch on the focused clip's track (a note clicked or drawn in the piano
//                       roll, a key pressed in its gutter): `hz` resolved from the note's pitch identity, velocity
//                       in (0, 127], the sound released after durationMs. Fire and forget, independent of playback;
//                       T3.17 implements it over the engine (the app's simulated transport ignores it).
//   releaseAuditions()  AU.voices: the press that auditioned ended (the pointer let go): every sounding audition is
//                       released now, or at its own end when that comes first (≥ 50 ms after its onset), so a note
//                       clicked in the piano roll sounds while it is held, at most its own length.
//   liveKey(equave, step, velocity, on)
//                       T6.4: the computer MIDI keyboard (`M`): degree `step` (0 … 35, KB.1) above equave offset `equave`
//                       (−3 … 3) went down (velocity 1 … 127) or up, into the armed tracks that listen to it (each in its
//                       own tuning and note input mode). A key-up repeats its key-down's equave and step.
//   setAutoArm(trackId)  KB.1: Live's arm on select: the MIDI track (document id; 0: none) that listens and records as if
//                       armed while no track is armed by hand (ViewContext keeps it: the selected MIDI track then).
//                       Not document state, not undoable. Default: nothing.
//   record(from)        T6.6 / T6.7: the Record button (F9). Stopped: the project's count-in (RecordSettings::countInBars;
//                       the transport holds at `from` meanwhile and playhead() reports countingIn), then playback and
//                       recording from `from` (the armed tracks' inputs: audio to WAV, notes; punch, loop takes).
//                       Playing: recording starts where the playhead is. Recording: recording ends, playback goes on
//                       (the session is committed as one undo step). Default: play(from).
//   captureMidi(insertMarker)
//                       T6.9: Capture MIDI (Ctrl+Shift+C): what the listening tracks played without recording becomes
//                       clips (one undo step): playing, at the song ticks it was played against; stopped, at the bar
//                       of `insertMarker`, looped, the tempo inferred from it (set when the project has no clips).
//                       False: nothing to capture. Default: false.
//   panic()             M6 review L16 (transport.panic, Ctrl+Shift+Space): all notes off on every instrument slot,
//                       every held live note released, every live source's pitch bend and sustain reset. Default:
//                       nothing.
//   resetDeviceState(id) MX.19: the running state of block `id` and everything inside it (a group's members at any
//                       depth, the cables between them: delays, filter memories, feedback, accumulators) back to what a
//                       fresh compile starts with, at the next audio block, without a recompile; the rest of the project
//                       keeps playing untouched. Not a document change (no undo step). False: nothing runs it now.
//                       Default: false.
//   outputLatencyMs()   T6.6: how late the output is behind the transport (the PDC total), ms. Default 0.
//   trackLatencyMs(id)  T6.6: how late track `id`'s output is (its compensated latency, Track Delay included), ms.
//   audioInputChannels()   T6.7: the open device's input channels (the strips' input chooser). Default 0.
//   recordingOverlay(out)  T6.7: what the running (or last) recording session made so far, for the arrangement's
//                       live overlay: false when nothing changed since `out` was filled (out.revision), else `out` is
//                       updated (its waveform appended). Default: false.
//   listenMidiNotes(on) / liveMidiNotes()
//                       TU.2b: the hardware MIDI-in notes held now on the tracks that listen (displays that light
//                       notes: the MOS circle). listenMidiNotes(true) / (false) are counted: while any listener is on,
//                       the MIDI callback also feeds the UI's own note ring and the app hands its notes over
//                       (ViewContext::liveMidiNotesChanged, view_change::kLiveNotes); off, the callback skips it.
//                       Default: none.
//   setMidiLearn(on)    VP.9 (MIDI Map mode): while on, every controller message (CC, pitch bend, channel pressure,
//                       note-on) from an open port reaches ViewContext::midiLearned on the UI thread. Default: none.

#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "pq/core/time.h"

namespace pq::views {

struct TransportLoop {
  Ticks start = 0;
  Ticks end = 0;
  bool enabled = false;
  friend constexpr bool operator==(const TransportLoop&, const TransportLoop&) noexcept = default;
};

struct PlayheadSnapshot {
  bool playing = false;
  Ticks tick = 0;          // playing: the current position; stopped: where continuePlayback() resumes
  uint64_t sequence = 0;   // increases with every new report, so a view can skip unchanged snapshots
  // T6.6: a count-in runs (playing is true, tick is where playback will start): beat countInBeat (0-based) of
  // countInBeats, countInBeatsPerBar per bar.
  bool countingIn = false;
  uint32_t countInBeat = 0, countInBeats = 0, countInBeatsPerBar = 0;
  bool recording = false;  // T6.7: the transport records (Record pressed, until Stop / Record again)
  // VS.26: seconds until it jumps back to the loop's start (infinite: it runs on, or the port cannot tell).
  double jumpsIn = std::numeric_limits<double>::infinity();
  friend constexpr bool operator==(const PlayheadSnapshot&, const PlayheadSnapshot&) noexcept = default;
};

// T6.7: a recording session as the arrangement draws it (plain data; ticks).
struct RecordingOverlay {
  uint64_t revision = 0;             // bumps whenever something below changed
  uint32_t session = 0;              // 0: none
  bool active = false;               // the session still records
  struct Region {                    // one pass on one track
    uint32_t trackId = 0;
    Ticks start = 0, end = 0;        // what it covers so far
    // Audio: the waveform: pairs (min, max) [peak0, peak0 + peakCount) of peaks[peakList] cover [audioStart, end).
    bool audio = false;
    Ticks audioStart = 0;
    uint32_t peakList = 0, peak0 = 0, peakCount = 0;
  };
  std::vector<Region> regions;
  std::vector<std::vector<float>> peaks;  // per recorded audio track: min, max per bucket of its file
  struct Note {
    uint32_t trackId = 0;
    Ticks start = 0, length = 0;     // a held note grows to the current end
    double hz = 0.0;
    float velocity = 0.0f;
  };
  std::vector<Note> notes;           // (added with add)
  // AQ.21: what the last read changed in them, so a long take costs what is new in it: notes [0, kept) are those of the
  // read before but for the lengths of `grown` (the held ones, and those let go since), the rest are new. kept 0: all are.
  struct Grown {
    uint32_t note = 0;
    Ticks was = 0;  // its length then
  };
  std::vector<Grown> grown;
  uint32_t kept = 0;
  struct Range {                     // a track's lowest and highest note: its bars are placed between them
    uint32_t trackId = 0;
    double lo = 0.0, hi = 0.0;       // Hz
    friend constexpr bool operator==(const Range&, const Range&) noexcept = default;
  };
  std::vector<Range> ranges;
  const Range* range(uint32_t trackId) const noexcept {
    for (const Range& r : ranges)
      if (r.trackId == trackId) return &r;
    return nullptr;
  }
  void add(const Note& n) {
    notes.push_back(n);
    if (!(n.hz > 0.0)) return;
    for (Range& r : ranges)
      if (r.trackId == n.trackId) {
        r.lo = std::min(r.lo, n.hz);
        r.hi = std::max(r.hi, n.hz);
        return;
      }
    ranges.push_back({n.trackId, n.hz, n.hz});
  }
};

// TU.2b: a hardware MIDI-in note held on one listening track (one per track a message reaches).
struct LiveMidiNote {
  uint32_t trackId = 0;
  uint8_t port = 0, channel = 0, key = 0;  // the source: MIDI port index, channel 0 … 15, key
  float noteDegree = std::numeric_limits<float>::quiet_NaN();  // absolute degree in the track's live tuning (NaN: none)
  float hz = 0.0f;                                             // what it sounds at (before pitch bend)
  friend constexpr bool operator==(const LiveMidiNote&, const LiveMidiNote&) noexcept = default;
};

class TransportPort {
public:
  virtual ~TransportPort() = default;
  virtual void play(Ticks from) = 0;
  virtual void stop() = 0;
  virtual void continuePlayback() = 0;
  virtual void locate(Ticks tick) = 0;
  virtual void setLoop(const TransportLoop& loop) = 0;
  virtual PlayheadSnapshot playhead() = 0;
  virtual PlayheadSnapshot shownPlayhead() { return playhead(); }
  virtual void auditionHz(float hz, float velocity, float durationMs) = 0;
  virtual void releaseAuditions() = 0;
  // DR.1: preview one note of MIDI key `key` (NoteEvent::key: what a drum pad answers; its pitch that key's 12-TET
  // Hz) on the track holding block `deviceId` (a document id) — a drum pad clicked on the Drum Sampler's face.
  // Velocity in (0, 127], released after durationMs or by releaseAuditions(). Fire and forget, as auditionHz. BR.AP: it
  // reaches the kit directly, past the track's note devices (a Drum Sequencer in front of it plays nothing for it).
  virtual void auditionKey(uint32_t deviceId, int32_t key, float velocity, float durationMs) {
    (void)deviceId, (void)key, (void)velocity, (void)durationMs;
  }
  virtual void liveKey(int32_t equave, int32_t step, float velocity, bool on) {
    (void)equave, (void)step, (void)velocity, (void)on;
  }
  virtual void setAutoArm(uint32_t trackId) { (void)trackId; }
  virtual void record(Ticks from) { play(from); }
  // AR.1: the song tick the transport records at now (nullopt: not recording, or counting in). Unlike playhead() it
  // never commits anything (a session's end), so it is safe inside a document notification.
  virtual std::optional<Ticks> recordingTick() { return std::nullopt; }
  virtual bool captureMidi(Ticks insertMarker) {
    (void)insertMarker;
    return false;
  }
  // BR.AN: what the last successful captureMidi did beyond the plain case, for the status line ("" nothing to say:
  // "3 loop passes as one 12-bar clip at bar 131 (after the track's clips)").
  virtual std::string captureNote() const { return {}; }
  virtual void panic() {}
  virtual bool resetDeviceState(uint32_t deviceId) {  // MX.19
    (void)deviceId;
    return false;
  }
  virtual double outputLatencyMs() { return 0.0; }
  virtual uint32_t audioInputChannels() { return 0; }
  virtual bool recordingOverlay(RecordingOverlay& out) {
    (void)out;
    return false;
  }
  virtual double trackLatencyMs(uint32_t trackId) {
    (void)trackId;
    return 0.0;
  }
  virtual void listenMidiNotes(bool on) { (void)on; }                   // TU.2b
  virtual std::span<const LiveMidiNote> liveMidiNotes() { return {}; }  // TU.2b
  virtual void setMidiLearn(bool on) { (void)on; }                    // VP.9
};

}  // namespace pq::views
