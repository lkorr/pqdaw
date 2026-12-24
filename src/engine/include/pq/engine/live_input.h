#pragma once

// Live note input (T6.4; docs/plans/M6.md "### T6.4", "The two note worlds"): MIDI ports and the computer keyboard →
// note events of instrument slots, at a constant latency, with exactly the NoteEvent fields the timeline gives the same
// note drawn in a clip (so a live note sounds as the drawn one, tuning-as-signal included).
//
//   LivePorts       the producer side: one SPSC ring of RawMidi per MIDI port (the app's MIDI service pushes from each
//                   port's callback: stamp + push, nothing else) and one for the computer keyboard (the UI thread).
//                   Shared (std::shared_ptr) by the producers and the engine that consumes it, so a new engine (a
//                   sample-rate change) keeps the same rings.
//   LiveRouteImage  immutable, built off the audio thread (the app's ProjectLink, from the document): per (source,
//                   channel) the target slots; per target the 128-key pitch table (doc::InputPitchMap, lowered to the
//                   NoteEvent fields) and the computer keyboard's table. Published by atomic pointer swap; one indexed
//                   load per event.
//   LiveInput       the consumer, owned by the Engine: process() once per engine block drains the rings, maps each
//                   stamp to engine time, routes it, and queues NoteEvents; emit() hands a slot its due events from
//                   Engine::onSlot (after the timeline's and the auditions'). Held notes are tracked per (source,
//                   channel, key, slot), so a note-off reaches the slot its note-on went to whatever was re-routed in
//                   between; held notes survive transport stop (monitoring while stopped).
//
// ---- Time ---------------------------------------------------------------------------------------------------------
// Stamps are host-clock ticks (LiveInputConfig::clockHz; the app: qpcNow100ns, 1e7 Hz). Every device callback stamps
// its start (AudioBlock::hostTime, CallbackRunner); with AudioBlock::hostOffset that pairs a host time with an engine
// time. A first-order clock filter smooths the callback jitter (it tracks the device clock's drift; a jump > 10 ms
// re-anchors). An event plays at engineTime(stamp) + latencyFrames (the app: one device period), so the latency is
// constant (no block-size jitter): frame = that − blockStart, clamped into the block (late events at frame 0). Without
// a host time (offline, tests that do not stamp) events play at the start of the block that drains them.
//
// ---- Never a stuck note ---------------------------------------------------------------------------------------------
// A port ring that overflowed (the engine did not run for a while) releases every held note of that port, after what the
// ring still held was played: a note-on in there may be the one whose note-off was lost. A release is never timed before
// its note's note-on, which may wait for the latency to pass. The pending
// queue keeps room for every held note's note-off (a note-on is admitted only while there is room for it, and the
// held-note table is bounded). Events stamped more than staleSeconds before the block (rings filled while the device was
// stopped) play their note-offs and drop their note-ons. The EventBuffer itself never loses a note-off (note_events.h).
//
// ---- Note ids -------------------------------------------------------------------------------------------------------
// Live notes use 0xE0000000 | n (n < 2^28); the timeline's instances stay below 0x80000000, note stages' generated
// notes use 0x80000000 … 0xDFFFFFFF (AP.1, note_stage.h) and auditions 0xF0000000 | n, so the spaces are disjoint in a
// slot.
//
// ---- Threads --------------------------------------------------------------------------------------------------------
//   LivePorts::push(port)          that port's producer thread (one per port); wait-free
//   publish, collect, setLatency, popRecord, setRecording   the UI thread (one)
//   process, emit                  the audio thread (Engine::process / onSlot). RT-safe.
//   CaptureRing::read, engineNow   the UI thread (any one reader)
//
// ---- Capture MIDI (T6.9) ----------------------------------------------------------------------------------------------
// Every listening track keeps what it played, always (no Record needed): its LiveTrackDesc::capture ring (owned by the
// app, allocated off the audio thread the first time the track listens, shared with every route image that routes to
// it) gets one CapturedNote per note-on the track played, written in place by the audio thread (onNoteOn; the note-off
// stamps its end into the same slot, whatever was re-routed between: a held note keeps its ring while the current image
// still routes its (source, channel) to its slot, else it ends uncaptured). The ring is overwritten oldest first; the
// reader copies a range and drops what the writer overwrote meanwhile (sequence numbers, seqlock style).
//
// ---- Control mappings (VP.9; pq/document/model.h "Control mappings") -----------------------------------------------
// A route image also holds the project's control mappings, sorted by (source kind, number): a CC, the pitch wheel,
// channel pressure or a key's note-on (velocity) from the mapping's sources (bit s: port s; never the keyboard) and
// channel (0: any) moves a project param. process() (the engine preamble, before the graph: ARCHITECTURE "The
// integration contract" item 3) turns the controller's value x ∈ [0, 1] into a knob position in [min, max] by the
// mapping's takeover (Pickup: only once the controller crossed the param's position; Scale: Live's Value Scaling — the
// param moves toward the controller's end in proportion until they meet; None: jumps), keeps it in the mapping's
// ControlState, and queues a param write (the position, or the control's curve at it for an undriven control:
// `curved`); the Engine writes the queued values into the project param block right after process() (controlWrites:
// the last value per param of the block; a binary search per message, no allocation). Each applied position goes to
// the UI through the control ring (popControl: the document follows, one undo step per gesture). The ControlState is
// shared with the UI thread (std::shared_ptr, kept by the images that route it): the UI stores the param's position when
// it changed elsewhere (a mouse drag, undo, automation) and bumps `gen`; the audio thread then takes it as the new
// position and Pickup waits for the controller again. A mapping without a param slot (`param` = kNoControlParam: a
// control that compiles as a literal) only reports its position.
//
// ---- MPE (VP.10; docs/plans/VP.md "### VP.10") ------------------------------------------------------------------------
// Each MIDI port has an MPE mode (LiveRouteDesc::mpe; Preferences -> MIDI): Auto (zones only once the controller sends
// an MPE Configuration Message), Off (never: every channel is an ordinary channel) or On (the lower zone with 15 member
// channels from the start; an MCM may still reshape it). An MCM is RPN 6 (CC 101 = 0, CC 100 = 6, CC 6 = n) on channel
// 1 (the lower zone: master channel 1, members 2 … n + 1) or 16 (the upper zone: master 16, members 16 − n … 15);
// n = 0 removes that zone, and a zone that would overlap the other shrinks the other (MPE 1.0). An MCM resets the
// zone's member bend range to 48 semitones and its master's to the port's range (Preferences); RPN 0 (CC 6 semitones,
// CC 38 cents) on a member channel then sets every member's range, on the master channel the master's. Outside a zone
// RPN 0 is ignored (the port's range, as before VP.10). A note on a member channel follows that channel's pitch bend —
// notes on other channels do not move — plus its zone's master-channel bend, which moves every note of the zone (a
// note on the master channel itself: the master bend only). Keys mode: the voice moves from the key's Degree pitch;
// Hz mode: from its frozen Hz (the bend at the note-on is frozen into a recording's identity, as before). Zones are
// per port, audio-thread state; a port whose mode or owner (LiveRouteDesc::portSerial: another device took its ring
// index) changed starts again from its mode's default.
// Control mappings (VP.9) on a member channel: pitch bend, channel pressure and CC 74 are per-note expression there,
// so they move only mappings that name that channel explicitly (QUESTIONS Q?-VP.10-a); other CCs map as everywhere.
// Per-note expression (VP.10b): on a member channel, channel pressure moves voice.pressure and CC 74 voice.timbre of
// that channel's held notes (v / 127; Pressure / Timbre events gliding over bendRampMs like a bend); poly aftertouch
// moves voice.pressure of the held notes of its (port, channel, key) on any port, MPE or not. A note struck on a
// member channel starts at that channel's latest pressure / CC 74 (MPE: controllers send them before the note-on;
// events right after the NoteOn); elsewhere at 0 / 0.5. A key's release on a member channel resets the channel to
// 0 / 0.5 (a controller that sends nothing before its next note there starts it from the defaults); the released voice
// keeps its last values through its release (QUESTIONS Q?-VP.10b-a). Channel pressure / CC 74 on a non-member channel
// (an MPE master, a port with MPE off) are not per-note: they reach only control mappings, as before.
// Recording (T6.7): every pitch movement of a held note is a LiveNoteRecord of kind Bend (the note's whole bend in
// cents: its channel's + its master's), every expression movement one of kind Pressure / Timbre; the app turns them
// into the note's NoteCurves::pitch / pressure / timbre (app::bendCurve). Capture MIDI keeps them too: the ring's
// point list (CaptureRing::point).
// VP.13b (VP review M10 / M11 / L17) — MPE rates (~1 message / ms / dimension / finger):
//   queue    a note's Pressure / Timbre movement replaces its own still-queued one of the same block (voice.pressure /
//            voice.timbre are block-rate: only the last counts), a Pitch movement its own queued one less than a glide
//            (bendRampMs) earlier; the replaced event keeps its time and glides to the newest value. Ten fingers ×
//            three dimensions stay far under the track's event buffer and emit()'s scan.
//   record   Bend / Pressure / Timbre records are dropped (counted in recordDrops) once the record ring is 3/4 full:
//            the rest is headroom for On / Off, so a UI stall never loses a note's end.
//   capture  a note's movement of one kind less than kCapturePointSpacing after its last captured point is held back
//            and written at the end of the block (or at a later point / the note's end), newest value wins: what the
//            capture curves' own spacing (app::kBendCurveSpacingSeconds) would merge anyway.

#include <array>
#include <atomic>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <vector>

#include "pq/core/result.h"
#include "pq/core/spsc_ring.h"
#include "pq/dsp/curve.h"
#include "pq/engine/note_events.h"
#include "pq/tuning/pitch_id.h"

namespace pq::engine {

inline constexpr uint32_t kLivePorts = 16;                // MIDI input ports
inline constexpr uint32_t kLiveKeyboard = kLivePorts;     // the computer keyboard's source index
inline constexpr uint32_t kLiveSources = kLivePorts + 1;  // ports + the keyboard
inline constexpr uint32_t kLiveChannels = 16;
// The computer keyboard (T6.4: Live's letter rows; KB.1: the mos-explorer layouts too): 36 steps (degrees 0 … 35 above
// the equave offset: Continuous mode's 35 keys above A without wrapping, in any tuning) at equave offsets
// kKeyboardMinEquave … kKeyboardMaxEquave (7 × 36 = 252 keys: one byte). A keyboard event's key byte is
// keyboardKey(equave, step).
inline constexpr int32_t kKeyboardSteps = 36;
inline constexpr int32_t kKeyboardMinEquave = -3, kKeyboardMaxEquave = 3;
inline constexpr uint32_t kKeyboardKeys = static_cast<uint32_t>((kKeyboardMaxEquave - kKeyboardMinEquave + 1) * kKeyboardSteps);
static_assert(kKeyboardKeys <= 256, "a keyboard key is one byte (RawMidi::d1)");
constexpr uint8_t keyboardKey(int32_t equave, int32_t step) noexcept {
  return static_cast<uint8_t>((equave - kKeyboardMinEquave) * kKeyboardSteps + step);
}
constexpr int32_t keyboardEquave(uint8_t key) noexcept { return key / kKeyboardSteps + kKeyboardMinEquave; }
constexpr int32_t keyboardStep(uint8_t key) noexcept { return key % kKeyboardSteps; }

// One raw MIDI message as a port's callback saw it (16 bytes). Running status is resolved by the producer; SysEx,
// clock and other system messages are not pushed. The computer keyboard pushes 0x90 / 0x80 with key = keyboardKey().
struct RawMidi {
  int64_t stamp = 0;  // host clock ticks (LiveInputConfig::clockHz)
  uint8_t port = 0;   // source index (< kLiveSources)
  uint8_t status = 0, d1 = 0, d2 = 0;
  uint32_t pad_ = 0;
};
static_assert(sizeof(RawMidi) == 16);

class LivePorts {
public:
  explicit LivePorts(uint32_t ringCapacity = 4096);
  // The port's producer thread (one per port; the keyboard: the UI thread). Wait-free. False: the ring is full (the
  // message is lost; the consumer then releases that port's held notes).
  bool push(uint32_t port, const RawMidi& m) noexcept;  // RT-safe
  SpscRing<RawMidi>& ring(uint32_t port) noexcept { return *rings_[port]; }
  // Messages lost to a full ring, per port (monotonic).
  uint64_t overflows(uint32_t port) const noexcept { return overflow_[port].load(std::memory_order_acquire); }
  // Bumped (release) after every push or overflow: the consumer skips the rings while it is unchanged, so an idle block
  // costs one load instead of one per ring.
  uint64_t activity() const noexcept { return activity_.load(std::memory_order_acquire); }

private:
  std::array<std::unique_ptr<SpscRing<RawMidi>>, kLiveSources> rings_;
  std::array<std::atomic<uint64_t>, kLiveSources> overflow_{};
  alignas(64) std::atomic<uint64_t> activity_{0};
};

// A key's pitch on one target track: the NoteEvent fields the timeline sets for the same note drawn in that track
// (Timeline::setIdentity), and the identity a recording stores.
struct LivePitch {
  tuning::PitchId id;      // Keys: a Degree identity; Hz: the key's Hz frozen as Cents (before a note-on bend)
  float hz = 0.0f;         // static Hz; 0: the key plays nothing
  float degree = std::numeric_limits<float>::quiet_NaN();  // voice.degree (follow Degree), else NaN
  float equave = std::numeric_limits<float>::quiet_NaN();  // voice.equave
  float tuning = 0.0f;     // voice.tuning: the track patch's tuning node the note follows (0: static)
  float noteDegree = std::numeric_limits<float>::quiet_NaN();  // voice.noteDegree
  int16_t key = -1;        // SM.1: voice.key (MIDI: the raw key; the computer keyboard: doc::midiKeyOf of its pitch)
  bool mapped() const noexcept { return hz > 0.0f; }
};

// ---- Capture MIDI (T6.9; see "Capture MIDI" above) ----
inline constexpr uint32_t kCaptureNotes = 32768;   // per track: 64k events (each note's on and off), …
// VP.10b: per track, the notes' bend / pressure / timbre movements (24 B each, 1.5 MB). VP.13b (L17): thinned to one per
// (note, kind) per kCapturePointSpacing (and block), that is ≥ 20 s of ten fingers moving all three dimensions without
// pause, far more for normal playing; a Capture whose notes are older than the points kept says so (CaptureRing::
// pointsLostBefore, the app's status line).
inline constexpr uint32_t kCapturePoints = 65536;
inline constexpr double kCapturePointSpacing = 0.001;  // seconds (app::kBendCurveSpacingSeconds)
inline constexpr double kCaptureSeconds = 600.0;   // … of which the reader keeps the last 10 minutes
inline constexpr int64_t kCaptureOpen = std::numeric_limits<int64_t>::max();  // the end of a note still held

// One captured note as the reader copies it out.
struct CapturedNote {
  uint64_t seq = 0;          // its sequence number in the ring (0, 1, …)
  int64_t engineTime = 0;    // the note-on: when it played (engine samples; as LiveNoteRecord::engineTime)
  int64_t songSample = -1;   // the transport's song sample then (-1: stopped; as LiveNoteRecord::songSample)
  int64_t endTime = kCaptureOpen;  // the note-off's engine time (kCaptureOpen: still held)
  float velocity = 0.0f;     // 1 … 127
  float release = 0.0f;      // release velocity 0 … 127 (once ended)
  float bendCents = 0.0f;    // the source's pitch bend at the note-on (Hz mode freezes it: InputPitchMap::atNoteOn)
  float pressure = 0.0f;     // VP.10b: voice.pressure / voice.timbre at the note-on
  float timbre = kDefaultTimbre;
  tuning::PitchId id;        // the key's identity on the track (LivePitch::id: Keys a Degree, Hz a frozen Cents)
  RawMidi raw;               // the note-on as received (port, channel, key, velocity, stamp)
};
// VP.10b: one movement of a captured note: its whole bend (cents, as LiveNoteRecord::bendCents), pressure or timbre
// (0 … 1) from `engineTime` on (gliding there over the live input's bendRampMs).
enum class CaptureMove : uint8_t { Bend, Pressure, Timbre };
struct CapturedPoint {
  uint64_t note = 0;         // the note's sequence number (CapturedNote::seq)
  int64_t engineTime = 0;
  float value = 0.0f;
  CaptureMove kind = CaptureMove::Bend;
};

class CaptureRing {
public:
  explicit CaptureRing(uint32_t capacity = kCaptureNotes);  // allocates (off the audio thread); a power of two
  CaptureRing(const CaptureRing&) = delete;
  CaptureRing& operator=(const CaptureRing&) = delete;
  // Audio thread (the one writer). A note-on; returns its sequence number. RT-safe.
  uint64_t begin(int64_t engineTime, int64_t songSample, float velocity, float bendCents, const tuning::PitchId& id,
                 const RawMidi& raw, float pressure = 0.0f, float timbre = kDefaultTimbre) noexcept;
  // VP.10b, audio thread: note `seq` moved (its bend, pressure or timbre). Overwritten oldest first. RT-safe.
  void point(uint64_t seq, int64_t engineTime, CaptureMove kind, float value) noexcept;
  // Audio thread: note `seq` ended at `engineTime` (nothing when it was overwritten already). RT-safe.
  void end(uint64_t seq, int64_t engineTime, float release) noexcept;
  // Notes begun so far (any thread).
  uint64_t written() const noexcept { return written_.load(std::memory_order_acquire); }
  uint32_t capacity() const noexcept { return mask_ + 1; }
  // The reader (one at a time): appends the notes with sequence numbers in [from, written()) that are still in the ring
  // (older ones were overwritten), in order. Not RT code (appends to `out`).
  void read(uint64_t from, std::vector<CapturedNote>& out) const;
  // VP.10b, the reader: appends the points still in the ring whose note is ≥ `fromNote`, in order (seqlock as read()).
  void readPoints(uint64_t fromNote, std::vector<CapturedPoint>& out) const;
  // VP.13b (L17), any thread: notes with a sequence number below this may have lost points (the ring overwrote them);
  // 0: none lost.
  uint64_t pointsLostBefore() const noexcept { return lostBefore_.load(std::memory_order_acquire); }

private:
  struct Slot {
    int64_t engineTime = 0, songSample = -1;
    std::atomic<int64_t> end{kCaptureOpen};  // stored (release) after `release`
    std::atomic<float> release{0.0f};
    float velocity = 0.0f, bendCents = 0.0f, pressure = 0.0f, timbre = kDefaultTimbre;
    tuning::PitchId id;
    RawMidi raw;
  };
  std::unique_ptr<Slot[]> slots_;
  uint32_t mask_ = 0;
  std::unique_ptr<CapturedPoint[]> points_;  // VP.10b: kCapturePoints (a power of two)
  uint32_t pointMask_ = 0;
  std::atomic<uint64_t> pointsWritten_{0}, pointsBegun_{0};
  std::atomic<uint64_t> lostBefore_{0};  // L17: 1 + the newest note an overwritten point belonged to
  std::atomic<uint64_t> written_{0};
  std::atomic<uint64_t> begun_{0};  // notes whose writing started (written_ + 1 while one is being written)
};

// ---- Control mappings (VP.9; see "Control mappings" above) ----
enum class ControlSource : uint8_t { Cc, PitchBend, ChannelPressure, NoteVelocity };  // doc::ControlSourceKind's order
enum class ControlTakeover : uint8_t { Pickup, Scale, None };                         // doc::ControlTakeover's order
// MM.1: a CC's values (doc::ControlEncoding's order): absolute, or a relative encoder's steps — two's complement
// (1 … 63 up, 127 … 65 down) or binary offset (around 64). A relative step moves the position by span / 127 per unit
// from where it is (no takeover), clamped to the mapping's range.
enum class ControlEncoding : uint8_t { Absolute, TwosComplement, BinaryOffset };
inline constexpr uint32_t kNoControlParam = 0xFFFFFFFFu;

// ---- MPE (VP.10; see "MPE" above) ----
enum class LiveMpe : uint8_t { Auto, Off, On };
// A port's MPE zones: member channel counts (0: no zone) of the lower zone (master channel index 0, members 1 … lower)
// and the upper zone (master 15, members 15 − upper … 14).
struct MpeZones {
  uint8_t lower = 0, upper = 0;
  friend bool operator==(const MpeZones&, const MpeZones&) = default;
};

// One mapping's position, shared by the UI thread and the audio thread (lock-free).
struct ControlState {
  std::atomic<float> external{0.0f};  // UI: the param's position when it moved elsewhere …
  std::atomic<uint32_t> gen{0};       // … bumped (release) after `external`
  // Audio thread only.
  uint32_t seenGen = ~0u;  // the first block takes `external` as the position
  float position = 0.0f;   // the param's knob position as the mapping last left it
  float lastIn = -1.0f;    // the controller's previous value (< 0: none yet)
  bool picked = false;     // Pickup: the controller has met the param
};

struct LiveControlDesc {
  uint32_t sources = 0;   // bit s: port s (kLiveKeyboard's bit is ignored)
  uint8_t channel = 0;    // 0: any; 1 … 16
  ControlSource kind = ControlSource::Cc;
  uint8_t number = 0;     // CC number / key (0 for pitch bend / pressure)
  uint32_t param = kNoControlParam;  // project param slot
  float min = 0.0f, max = 1.0f;      // the knob-position range the controller sweeps
  ControlTakeover takeover = ControlTakeover::Pickup;
  ControlEncoding encoding = ControlEncoding::Absolute;  // MM.1 (a CC only)
  bool curved = false;    // the slot holds curve(position) (an undriven control), else the position itself
  dsp::Curve curve;
  uint32_t tag = 0;       // the UI's index of the mapping (ControlFeedback::tag)
  std::shared_ptr<ControlState> state;  // required
  // VP.13b (L13 / L11): set by LiveRouteImage::build (ignored in a desc): the dense index of `param` among the image's
  // distinct params and of this mapping among its mappings (O(1) per-block dedup of writes and feedback).
  uint32_t writeIndex = 0xFFFFFFFFu, feedIndex = 0xFFFFFFFFu;
};

// Audio → UI: a mapping moved its param (to `position`; `value` = what the slot got).
struct ControlFeedback {
  uint32_t tag = 0;
  float position = 0.0f;
  float value = 0.0f;
};

struct LiveTrackDesc {
  uint32_t slot = 0;                   // instrument event slot
  bool hzMode = false;                 // doc::NoteInputMode::Hz (informational: the table already holds the mode)
  uint32_t sources = 0;                // bit s: listens to source s (bit kLiveKeyboard: the computer keyboard)
  uint8_t channel = 0;                 // 0: every channel; 1 … 16: that MIDI channel only (the keyboard is channel 1)
  std::vector<LivePitch> keys;         // 128 entries (MIDI keys)
  std::vector<LivePitch> keyboard;     // kKeyboardKeys entries (empty: the keyboard plays nothing here)
  std::shared_ptr<CaptureRing> capture;  // T6.9: where the track's notes are captured (null: nowhere)
};
struct LiveRouteDesc {
  std::vector<LiveTrackDesc> tracks;
  std::vector<LiveControlDesc> controls;  // VP.9
  std::array<float, kLiveSources> bendSemitones{};  // per source: the pitch bend range (0: default 2 semitones)
  std::array<LiveMpe, kLiveSources> mpe{};          // VP.10: per port (the computer keyboard: always Off)
  std::array<uint32_t, kLiveSources> portSerial{};  // VP.10: changes when another device takes the port's index
};

class LiveRouteImage {
public:
  struct Target {
    uint32_t slot;
    const LivePitch* keys;      // 128
    const LivePitch* keyboard;  // kKeyboardKeys, or null
    CaptureRing* capture;       // T6.9: the track's capture ring, or null (the image keeps it alive)
  };
  // Off the audio thread (allocates). Errors: a track with a key table that is not 128 entries, a keyboard table of the
  // wrong size, a channel > 16.
  static Result<std::unique_ptr<const LiveRouteImage>> build(const LiveRouteDesc& desc);
  // The targets of (source, channel 0 … 15). RT-safe.
  std::span<const Target> targets(uint32_t source, uint32_t channel) const noexcept {
    const Range r = ranges_[source * kLiveChannels + (channel & 15u)];
    return {targetList_.data() + r.begin, r.end - r.begin};
  }
  float bendCents(uint32_t source) const noexcept { return bendCents_[source]; }  // full-scale bend in cents
  LiveMpe mpe(uint32_t source) const noexcept { return mpe_[source]; }  // VP.10
  uint32_t portSerial(uint32_t source) const noexcept { return portSerial_[source]; }
  // VP.9: the mappings of (kind, number) (sorted by that key). RT-safe.
  std::span<const LiveControlDesc> controls(ControlSource kind, uint8_t number) const noexcept;
  uint32_t numControls() const noexcept { return static_cast<uint32_t>(controls_.size()); }
  uint32_t numTracks() const noexcept { return static_cast<uint32_t>(tables_.size()); }

private:
  struct Range {
    uint32_t begin = 0, end = 0;
  };
  std::vector<std::vector<LivePitch>> tables_;  // per track: 128 keys then the keyboard's
  std::vector<std::shared_ptr<CaptureRing>> captures_;  // T6.9: the tracks' capture rings (kept alive while routed)
  std::vector<Target> targetList_;
  std::array<Range, kLiveSources * kLiveChannels> ranges_{};
  std::array<float, kLiveSources> bendCents_{};
  std::array<LiveMpe, kLiveSources> mpe_{};
  std::array<uint32_t, kLiveSources> portSerial_{};
  std::vector<LiveControlDesc> controls_;  // VP.9: sorted by controlKey
  std::vector<uint32_t> controlKeys_;      // controlKey of each, for the search
};

// A note the live input played, for recording (T6.7): written only while setRecording(true). (Capture MIDI, T6.9, has
// its own always-on per-track rings: CaptureRing.)
// VP.10: a Bend record is one pitch movement of a held note (raw: the port, 0xE0 | the note's channel, its key; the slot
// and pairing as its On's), bendCents its whole bend from then on (it glides there over LiveInputConfig::bendRampMs).
// VP.10b: a Pressure / Timbre record is one expression movement of a held note (raw as a Bend's, status 0xD0 / 0xB0 |
// channel), `pressure` / `timbre` its value from then on (gliding there over bendRampMs). An On record carries the
// note's start values in both.
struct LiveNoteRecord {
  enum class Kind : uint8_t { On, Off, Bend, Pressure, Timbre };
  Kind kind = Kind::On;
  uint32_t slot = 0;
  int64_t engineTime = 0;    // when it plays (engine samples)
  int64_t songSample = -1;   // the transport's song sample then (-1: stopped); block-accurate across a loop wrap
  float velocity = 0.0f;     // 1 … 127 (note-off: release velocity 0 … 127)
  float bendCents = 0.0f;    // the note's pitch bend at the event (its channel's + an MPE master's), in cents
  float pressure = 0.0f;     // VP.10b: On: the note's start values; Pressure / Timbre: the new value
  float timbre = kDefaultTimbre;
  LivePitch pitch;           // On: the key's pitch on that track (Hz mode: freeze the bend with InputPitchMap::atNoteOn)
  RawMidi raw;               // the message as received (port, status, key, velocity, stamp)
};

struct LiveInputConfig {
  double sampleRate = 48000.0;
  double clockHz = 1e7;        // stamp ticks per second (the app: qpcNow100ns)
  uint32_t maxSlots = 512;     // instrument event slots (Engine: maxSlots)
  uint32_t maxHeld = 1024;     // held (source, channel, key, slot) notes
  uint32_t maxPending = 4096;  // queued events besides the held notes' note-offs
  uint32_t recordRing = 4096;  // LiveNoteRecords in flight (power of two)
  double staleSeconds = 1.0;   // events older than this when drained: note-offs only
  double bendRampMs = 2.0;     // a pitch-bend (VP.10b: pressure / timbre) step glides over this (no zipper noise)
  uint32_t controlRing = 1024;  // VP.9: ControlFeedback in flight (power of two)
  uint32_t maxControlWrites = 256;  // VP.9: distinct params a block's mappings may write (VP.13b: and mappings whose
                                    // feedback a block keeps; beyond them writes / feedback are dropped, counted)
};

struct LiveInputStats {
  uint64_t messages = 0;      // raw messages drained
  uint64_t noteOns = 0, noteOffs = 0, bends = 0;  // events queued (per target)
  uint64_t expressions = 0;   // VP.10b: Pressure / Timbre events queued (per target)
  uint64_t droppedOns = 0;    // note-ons not played (held table / pending queue full, stale)
  uint64_t lateEvents = 0;    // events that came after their time (played at frame 0)
  uint64_t overflowReleases = 0;  // held notes released because their port's ring overflowed
  uint64_t recordDrops = 0;   // LiveNoteRecords lost to a full record ring
  uint64_t retuned = 0;       // TU.1: held notes moved to a new route image's pitch (a tuning that needed a new table)
  uint64_t controls = 0;      // VP.9: mapped messages that moved a param
  uint64_t controlDrops = 0;  // VP.9: feedback lost to a full ring / writes beyond maxControlWrites
  uint64_t mpeConfigs = 0;    // VP.10: MPE Configuration Messages applied
  uint64_t coalesced = 0;     // VP.13b (M10): movements that replaced a queued one of their note
};

class LiveInput {
public:
  LiveInput(const LiveInputConfig& config, std::shared_ptr<LivePorts> ports);
  ~LiveInput();
  LiveInput(const LiveInput&) = delete;
  LiveInput& operator=(const LiveInput&) = delete;

  // ---- UI thread ----
  // The routes from now on (null: none). The previous image is freed by collect() once the audio thread left it.
  void publish(std::unique_ptr<const LiveRouteImage> image);
  // Frees retired images the audio thread no longer reads (all of them when `audioStopped`).
  void collect(bool audioStopped);
  // Before `audioStopped` may be said (Engine::audioOffline; the audio thread runs no process()): the held notes end in
  // their capture rings at `time` and let go of them, for their images may be freed at once from here on. The keys stay
  // held: their note-offs still arrive.
  void audioOffline(int64_t time) noexcept { recaptureHeld(nullptr, time); }
  // Frames from a stamp's engine time to when it plays (the app: one device period). Any thread.
  void setLatency(uint32_t frames) noexcept { latency_.store(frames, std::memory_order_relaxed); }
  uint32_t latency() const noexcept { return latency_.load(std::memory_order_relaxed); }
  // Recording tap (audio → UI): written only while on.
  void setRecording(bool on) noexcept { recording_.store(on, std::memory_order_release); }
  bool popRecord(LiveNoteRecord& out) noexcept { return record_.tryPop(out); }
  // VP.9: what the mappings moved (audio → UI; one reader). VP.13b (L11): at most one entry per mapping per block (its
  // newest), pushed at the block's end; what a full ring refuses waits for the next block (newer values replacing it),
  // so the newest position always arrives.
  bool popControl(ControlFeedback& out) noexcept { return control_.tryPop(out); }
  LivePorts& ports() noexcept { return *ports_; }
  const std::shared_ptr<LivePorts>& sharedPorts() const noexcept { return ports_; }
  // M6 review L16: at the next process() every held note is released (note-offs; capture notes end) and every
  // source's pitch bend and sustain pedal are reset. Any thread (Engine::panic).
  void requestPanic() noexcept { panicReq_.fetch_add(1, std::memory_order_release); }

  // ---- Audio thread ----
  struct Block {
    int64_t start = 0;        // engine time of the block's first frame
    uint32_t frames = 0;
    int64_t hostTime = 0;     // AudioBlock::hostTime (0: none)
    int32_t hostOffset = 0;   // AudioBlock::hostOffset
    bool playing = false;     // the transport, for LiveNoteRecord::songSample
    int64_t songSample = 0;   // the transport's song sample at `start`
  };
  // Drains the rings and queues the block's events. True when anything arrived (activity for the idle gate). RT-safe.
  bool process(const Block& b) noexcept;
  // Pushes slot `slot`'s events due in [sampleTime, sampleTime + frames) into `out`. RT-safe.
  void emit(uint32_t slot, int64_t sampleTime, uint32_t frames, EventBuffer& out) noexcept;
  // VP.9: the param writes of the last process() (the last value per param), for the Engine to apply. RT-safe.
  struct ParamWrite {
    uint32_t index;
    float value;
  };
  std::span<const ParamWrite> controlWrites() const noexcept { return {controlWrites_.data(), numControlWrites_}; }
  // Nothing held, nothing queued (the engine may sleep). RT-safe.
  bool idle() const noexcept { return numHeld_ == 0 && numPending_ == 0; }
  bool anyPending() const noexcept { return numPending_ != 0; }  // OP.4: emit() would look at something. RT-safe.
  uint32_t heldNotes() const noexcept { return numHeld_; }
  // VP.10: port `source`'s MPE zones now (audio thread, or after it).
  MpeZones mpeZones(uint32_t source) const noexcept { return mpe_[source].zones; }
  // VP.10: how long a bend step glides (LiveInputConfig::bendRampMs), in frames. Any thread.
  uint32_t bendRampFrames() const noexcept { return bendRamp_; }
  const LiveInputStats& stats() const noexcept { return stats_; }  // audio thread (or after it)
  // Engine time of host time `stamp` (the filter's current map; before any host time: blockStart). Audio thread.
  int64_t engineTimeOf(int64_t stamp) const noexcept;
  // T6.9: the engine time at the end of the last block process() saw (any thread; relaxed).
  int64_t engineNow() const noexcept { return now_.load(std::memory_order_relaxed); }

private:
  struct Held {
    uint8_t source, channel, key;
    bool sustained;  // released while the sustain pedal was down: the note-off waits for the pedal
    bool raw;        // M6 review L3: an Hz-input note (a raw pitch, not a degree): never retuned while held
    uint32_t slot, noteId;
    float hz;        // the key's unbent static Hz (a bend moves the voice from it)
    CaptureRing* capture;  // T6.9: the ring its note-on went to (null: none), and its sequence number there
    uint64_t captureSeq;
    int64_t start;  // the note-on's time: no release is queued before it (it may still be pending)
    // VP.13b, per movement kind (Pitch / Bend, Pressure, Timbre): M10 the pending_ index of its latest queued movement
    // (checked before use: pending_ is compacted every block); L17 its last captured point's time and the one held
    // back (capDirty bit k).
    std::array<uint32_t, 3> moved{};
    std::array<int64_t, 3> capLast{};
    std::array<int64_t, 3> capAt{};
    std::array<float, 3> capVal{};
    uint8_t capDirty = 0;
  };
  struct Pending {
    int64_t time;
    uint32_t slot;
    uint32_t done;   // emitted
    NoteEvent e;
  };
  void handle(const RawMidi& m, int64_t time, bool stale, const LiveRouteImage* img, const Block& b) noexcept;
  void onNoteOn(const RawMidi& m, int64_t time, const LiveRouteImage& img, const Block& b) noexcept;
  void onNoteOff(uint32_t source, uint32_t channel, uint32_t key, float releaseVelocity, int64_t time, const RawMidi& m,
               const Block& b) noexcept;
  void releaseHeld(uint32_t i, float releaseVelocity, int64_t time, const RawMidi* m, const Block& b) noexcept;
  void releaseSource(uint32_t source, int64_t time, const Block& b) noexcept;
  void bend(uint32_t source, uint32_t channel, float position, int64_t time, const Block& b) noexcept;
  // VP.10b: the held notes of (source, channel) — `key` < 128: only that key's (poly aftertouch) — move their
  // voice.pressure / voice.timbre (`kind` Pressure or Timbre) to `value`.
  void expression(NoteEventKind kind, uint32_t source, uint32_t channel, uint32_t key, float value, int64_t time,
                  const Block& b) noexcept;
  // VP.10: MPE (see "MPE" above).
  struct Role {
    int8_t zone;  // 0 lower, 1 upper, -1: not in a zone
    bool master;
  };
  Role role(uint32_t source, uint32_t channel) const noexcept;
  bool member(uint32_t source, uint32_t channel) const noexcept {  // an MPE member channel
    const Role r = role(source, channel);
    return r.zone >= 0 && !r.master;
  }
  float rangeCents(uint32_t source, uint32_t channel, Role r) const noexcept;
  float channelBend(uint32_t source, uint32_t channel) const noexcept;  // a note's whole bend on that channel, cents
  void dataEntry(uint32_t source, uint32_t channel, uint8_t value, bool fine) noexcept;
  void setZone(uint32_t source, uint32_t zone, uint32_t members) noexcept;
  void resetMpe(uint32_t source, LiveMpe mode, uint32_t serial) noexcept;
  void resetChannelExpression(uint32_t source, uint32_t channel) noexcept {  // VP.10b
    chanPressure_[source * kLiveChannels + channel] = 0.0f;
    chanTimbre_[source * kLiveChannels + channel] = kDefaultTimbre;
  }
  bool queue(int64_t time, uint32_t slot, const NoteEvent& e, bool off) noexcept;
  // VP.13b: a held note's movement `e` (kind k: 0 Pitch, 1 Pressure, 2 Timbre), coalesced (M10); its record (M11, the
  // ring's headroom); its capture point, thinned (L17).
  bool queueMove(Held& h, uint32_t k, int64_t time, const NoteEvent& e) noexcept;
  void pushMove(const LiveNoteRecord& r) noexcept;
  void capturePoint(Held& h, uint32_t k, int64_t time, float value) noexcept;
  void flushCapture(Held& h) noexcept;
  void record(LiveNoteRecord::Kind kind, uint32_t slot, int64_t time, float velocity, const LivePitch* pitch,
              const RawMidi& m, const Block& b, float pressure = 0.0f, float timbre = kDefaultTimbre) noexcept;
  void updateClock(const Block& b) noexcept;
  void retuneHeld(const LiveRouteImage& img, const Block& b) noexcept;
  void control(ControlSource kind, uint32_t source, uint32_t channel, uint8_t number, float x,
               const LiveRouteImage& img, bool explicitOnly = false) noexcept;
  void recaptureHeld(const LiveRouteImage* img, int64_t time) noexcept;

  LiveInputConfig cfg_;
  std::shared_ptr<LivePorts> ports_;
  // Images: the UI thread publishes (current_, epoch_); the audio thread acknowledges the epoch it read at its block
  // start in done_ once that block's process() is over.
  std::atomic<const LiveRouteImage*> current_{nullptr};
  std::atomic<uint64_t> epoch_{0};
  std::atomic<uint64_t> done_{0};
  struct Retired {
    std::unique_ptr<const LiveRouteImage> image;
    uint64_t until;  // freed once done_ ≥ until
  };
  std::unique_ptr<const LiveRouteImage> owned_;  // UI thread: the current image
  std::vector<Retired> retired_;                 // UI thread
  std::atomic<uint32_t> latency_{0};
  std::atomic<bool> recording_{false};
  std::atomic<int64_t> now_{0};
  std::atomic<uint32_t> panicReq_{0};  // L16
  uint32_t panicSeen_ = 0;             // audio thread
  SpscRing<LiveNoteRecord> record_;
  SpscRing<ControlFeedback> control_;  // VP.9
  std::vector<ParamWrite> controlWrites_;  // VP.9: audio thread
  uint32_t numControlWrites_ = 0;
  // VP.13b (L11 / L13), audio thread: per-block stamps by LiveControlDesc::writeIndex / feedIndex (the entry's index
  // when stamped this block), the block's feedback (plus what the ring refused before), the block serial.
  std::vector<uint32_t> writeStamp_, writeAt_, feedStamp_, feedAt_;
  std::vector<ControlFeedback> feed_;
  uint32_t numFeed_ = 0, controlSerial_ = 0;
  void flushFeedback() noexcept;
  // Audio thread.
  std::vector<Held> held_;
  uint32_t numHeld_ = 0;
  std::vector<Pending> pending_;
  uint32_t numPending_ = 0, numPendingOffs_ = 0;
  std::array<float, kLiveSources * kLiveChannels> bendPos_{};  // the wheel per (source, channel), -1 … 1
  // VP.10b: a member channel's latest channel pressure / CC 74 (0 … 1): what its next note starts at.
  std::array<float, kLiveSources * kLiveChannels> chanPressure_{}, chanTimbre_{};
  // VP.10: MPE per port.
  struct MpeState {
    MpeZones zones;
    std::array<float, 2> memberCents{4800.0f, 4800.0f};  // per zone: the member channels' bend range
    std::array<float, 2> masterCents{-1.0f, -1.0f};      // per zone: the master's (< 0: the port's range)
    LiveMpe mode = LiveMpe::Auto;
    uint32_t serial = 0;
  };
  std::array<MpeState, kLiveSources> mpe_{};
  std::array<float, kLiveSources> portCents_{};  // the port's bend range (the current route image's), in cents
  std::array<uint16_t, kLiveSources * kLiveChannels> rpn_{};  // the selected RPN per (source, channel): MSB << 7 | LSB
  std::array<uint8_t, kLiveSources * kLiveChannels> sustain_{};  // pedal down per (source, channel)
  std::array<uint64_t, kLiveSources> seenOverflow_{};
  uint64_t seenActivity_ = 0;
  const LiveRouteImage* seenRoute_ = nullptr;  // TU.1: the image of the last block (a new one retunes held notes)
  uint64_t seenRouteEpoch_ = 0;  // AU.1: with seenRoute_ (a freed image's address can come back for the next one)
  uint32_t nextNote_ = 0;
  // Clock filter: engine time anchorTime_ ↔ host time anchorHost_ (double: sub-tick).
  bool anchored_ = false;
  int64_t anchorTime_ = 0;
  double anchorHost_ = 0.0;
  int64_t lastHost_ = 0;
  double ticksPerFrame_ = 0.0, framesPerTick_ = 0.0;
  int64_t blockStart_ = 0;
  int64_t blockFrames_ = 1;     // VP.13b: the current block's length (M10's "same block")
  int64_t captureSpacing_ = 1;  // VP.13b: kCapturePointSpacing in frames
  bool captureDirty_ = false;   // a held note holds back a capture point
  uint32_t bendRamp_ = 0;
  int64_t staleFrames_ = 0;
  LiveInputStats stats_;
};

}  // namespace pq::engine
