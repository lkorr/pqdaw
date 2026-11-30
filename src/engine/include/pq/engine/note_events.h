#pragma once

// Note events of one engine block (T1.8, SPEC §7.1 "event" rate). Producers — the timeline sequencer (T3.16),
// MIDI input, the computer keyboard, `pqdaw --play`'s test sequence — push them into an EventBuffer on the audio thread
// before the block; the VoiceEngine (voices.h) turns them into voice allocations and per-sample voice.* buffers.
// The ProgramImage itself never reads events (ProcessContext::events is informational for it).
//
// Contract of an EventList handed to VoiceEngine::process:
//   - events[i].frame is the sample offset inside the block (an event at frame k takes effect at sample k);
//     frames ≥ the block length are clamped to the last frame (counted in VoiceStats::lateEvents);
//   - sorted by frame, ties in push order (EventBuffer::push keeps this order).
//
// Pitch: every note is float32 Hz, resolved upstream from its pitch identity and tuning (SPEC §3.1). The
// identity-derived per-voice values (voice.ratio, voice.harmonic, unison count/index) travel with the note-on.
// Expression: a Pitch event moves a sounding note to a new Hz, as a step or as a glide over rampFrames samples
// (glides, pitch curves). AP.3: the glide's shape is `rampShape` (RampShape) with `rampBend` (a signed byte, read
// as int8 −127 … 127): with c0 / c1 the cents at `frame` / the target and u = n / rampFrames (n samples into the
// glide), cents(n) = c0 + (c1 − c0) · s(u), Hz = Hz0 · 2^((cents − c0) / 1200), and the target exactly from
// frame + rampFrames on:
//   Linear       s = u: linear in cents (exponential in Hz). rampBend unused. The default: every producer that does
//                not set a shape gets the glide it always had (bit for bit).
//   Exponential  s = (1 − e^(−k·u)) / (1 − e^(−k)), k = rampBend / 16 (|k| ≤ 7.9; k > 0 fast then settling, k < 0
//                slow then fast; k = 0 is Linear). Monotonic.
//   SCurve       s = u² · (3 − 2u) (smoothstep: zero slope at both ends). rampBend unused. Monotonic.
//   Overshoot    s = 1 + (a + 1)(u − 1)³ + a (u − 1)², a = 4 · |rampBend| / 127 (one spring: past the target once,
//                peak overshoot 4a³ / (27 (a + 1)²) of the interval — 10 % at a ≈ 1.70 — and back with zero slope).
// Tuning as a signal (T2.6): a note-on may carry its Degree identity (`degree`, `equave`; NaN = none) as
// voice.degree / voice.equave; a patch's tuning node (`tuning_hz` bound with `tune_voices`) then derives the
// voice's Hz per sample from the modulated tuning, and `hz` is only the fallback for lanes without a degree.
// T2.6-fix3: `tuning` (voice.tuning) names which of the track patch's tuning nodes the note follows (a reference-
// relative note has a tuning but no degree), and a Pitch event with kNoteEventRetune moves a held note to a new
// static Hz AND identity (a re-resolved note: the timeline's sequence swap retunes instead of cutting it).
// Pitch identity = degree identity × exact ratio (AP.8a; docs/reviews/AP.md H1): a producer that plays a note at a
// ratio r of another note's pitch (an arpeggiator's Ratio / Harmonics step, a walk element, a layer; a JI note
// anchored to a Degree note, T2.6-fix3) sends the OTHER note's degree / equave / tuning with hz = its static Hz · r.
// The tuning node derives the voice's Hz as ref · 2^(tc / 1200) · E with E = hz / hz₀ (hz₀ = that degree's static
// pitch): E = r, so the note sounds at exactly r over the degree's live pitch and follows every tuning modulation
// per sample. No extra field: the identity is (degree, equave, tuning) and the ratio rides in hz (float32 within an
// ulp; the exact integers stay with the producer, e.g. ArpExact). A note without a degree but with a tuning is
// reference-relative (it moves with the reference only); with neither it is a static pitch.
// Note gain (T7.1): a note-on carries a linear gain (`gain`, default 1) and a Gain event moves a sounding note's
// gain to a new value, as a step or as a linear ramp over rampFrames samples (per-note gain curves; a voice parked
// at gain 0 is invisible to the mix and the patch's reducers). The voice's lane gain is its steal fade × this gain
// (voices.h "Gain, stealing, mixing"). Pitch and Gain ramps start from the note's current value at `frame` and
// reach the target exactly at frame + rampFrames; a later event of the same kind replaces a running ramp.
// Sync (T7.7): makes a sounding note a CLONE of another one: at the END of the block the event is in, the source
// voice's lane state (every per-lane state word of the patch, the reachable part of its delay rings), its pitch
// (Hz, a running glide) and its note-on signals (velocity, ratio, harmonic, degree, equave, tuning, noteHz,
// noteDegree) are copied into the note's lane; the note keeps its id, gate, gain and unison count / index. From the
// next block on the two lanes compute the same samples for as long as they get the same events (two voices that
// merged into a unison sum coherently). The producer parks the note first (gain 0): a copy into a sounding lane is a
// phase jump. A Sync is REFUSED (VoiceStats::refusedSyncs; nothing is copied) when either note is not sounding or the
// block's delay-ring copies would exceed VoiceConfig::moveBudgetFrames.
// A Gain step flagged kNoteEventIfSynced is the other half: it takes effect at frame 0 of the NEXT block (after the
// block's Syncs were done; the note's later events of this block wait with it, in order) and only if a Sync from
// source `sourceNoteId` succeeded in this block and none from that source was refused. So the producer sends, at one
// frame, Sync(merging voice ← keeper) and conditional steps to 1/k for every voice of the unison, keyed by the
// keeper: either all of them move at one frame, on identical lanes, or none does (the merging voice stays parked, the
// others keep their level: no jump either way).
// Per-note expression (VP.10b; MPE): a Pressure / Timbre event moves a sounding note's voice.pressure / voice.timbre
// (0 … 1; the value travels in `gain`) as a step or a linear ramp over rampFrames, like Gain. A note starts at
// pressure 0 and timbre kDefaultTimbre (MPE's CC 74 default); a producer that knows other initial values sends the
// events right after the NoteOn at the same frame. Both are param-rate voice signals (voices.h).

#include <cmath>
#include <cstdint>
#include <limits>

#include "pq/core/aligned_buffer.h"

namespace pq::engine {

enum class NoteEventKind : uint8_t {
  NoteOn,       // noteId, hz, velocity, ratio, harmonic, unisonCount, unisonIndex
  NoteOff,      // noteId, velocity = release velocity
  Pitch,        // noteId, hz = new Hz, rampFrames (0: step at `frame`)
  Gain,         // noteId, gain = new linear gain (≥ 0), rampFrames (0: step at `frame`) (T7.1)
  Sync,         // noteId, sourceNoteId: the note's lane becomes a copy of the source's at the block's end (T7.7)
  Pressure,     // noteId, gain = new voice.pressure (0 … 1), rampFrames (0: step at `frame`) (VP.10b)
  Timbre,       // noteId, gain = new voice.timbre (0 … 1), rampFrames (0: step at `frame`) (VP.10b)
  AllNotesOff,  // release every held voice; deferred starts are dropped (transport stop / locate)
  AllSoundOff,  // fast-fade every sounding voice (panic, project close); pending starts are dropped
};

// NoteEvent::rampShape (Pitch events, AP.3; see "Expression" above).
enum class RampShape : uint8_t { Linear, Exponential, SCurve, Overshoot, Count };
// AP.10: THE ramp formula (s(u) above), shared by every reader: the VoiceEngine's shaped loop (SCurve / Overshoot call
// these kernels per sample; Exponential walks e^(-k·u) by its per-sample factor, the same curve), the roll preview's
// curves (pq/app/note_stage_render.h), the arpeggiator's sketch and the panel's drawings (pq/engine/arp_sketch.h).
inline double rampSCurve(double u) noexcept { return u * u * (3.0 - 2.0 * u); }  // RT-safe
inline double rampOvershoot(double u, double a) noexcept {                         // RT-safe
  const double x = u - 1.0;
  return 1.0 + (a + 1.0) * x * x * x + a * x * x;
}
inline double rampOvershootA(int8_t bend) noexcept { return 4.0 * std::fabs(static_cast<double>(bend)) / 127.0; }
// s(u) of `shape` with rampBend `bend` (−127 … 127) at u (clamped to 0 … 1). RT-safe.
inline double rampShapeAt(RampShape shape, int8_t bend, double u) noexcept {
  u = u < 0.0 ? 0.0 : (u > 1.0 ? 1.0 : u);
  switch (shape) {
    case RampShape::Exponential: {
      const double k = static_cast<double>(bend) / 16.0;
      if (bend == 0) return u;
      return (1.0 - std::exp(-k * u)) / (1.0 - std::exp(-k));
    }
    case RampShape::SCurve: return rampSCurve(u);
    case RampShape::Overshoot: return rampOvershoot(u, rampOvershootA(bend));
    default: return u;
  }
}
// The rampBend byte of a bend −1 … 1 (the arpeggiator's Bend params).
inline int8_t rampBendOf(float bend) noexcept {
  const float b = bend < -1.0f ? -1.0f : (bend > 1.0f ? 1.0f : bend);
  return static_cast<int8_t>(std::lround(b * 127.0f));
}

// NoteEvent::flags.
inline constexpr uint8_t kNoteEventRetune = 1;  // Pitch: also replace the note's identity (ratio, harmonic, degree,
                                                // equave, tuning): a held note re-resolved by an edit (T2.6-fix3)
inline constexpr uint8_t kNoteEventIfSynced = 2;  // Gain (a step): only if the block's Syncs from sourceNoteId
                                                  // succeeded; at frame 0 of the next block (T7.7, see above)
inline constexpr uint8_t kNoteEventGone = 4;  // NoteOff (AP.8a): the note is gone (its producer left: a note stage
                                              // removed at a handover), not a key release — a stage holding it as a
                                              // source drops it even with Hold on (pq/engine/arp.h)

struct NoteEvent {
  uint32_t frame = 0;             // sample offset in the block
  NoteEventKind kind = NoteEventKind::NoteOn;
  uint8_t flags = 0;              // kNoteEventRetune
  uint16_t unisonCount = 1;       // NoteOn: voice.unisonCount (voices sounding one pitch together; 1 if none)
  uint32_t noteId = 0;            // the producer's handle for this note (note-off and expression find it by id)
  float hz = 0.0f;                // NoteOn: initial Hz (> 0); Pitch: target Hz (> 0)
  float velocity = 0.0f;          // NoteOn: velocity 0..1; NoteOff: release velocity 0..1
  float ratio = 1.0f;             // NoteOn: voice.ratio (pitch as a ratio of its anchor; 1 if none)
  float harmonic = 0.0f;          // NoteOn: voice.harmonic (the note's number in its JI group; 0 if none)
  uint16_t unisonIndex = 0;       // NoteOn: voice.index (index within its unison group)
  uint8_t rampShape = 0;          // Pitch: the glide's RampShape (AP.3; 0 = Linear)
  uint8_t rampBend = 0;           // Pitch: the shape's bend, an int8 stored as its byte (AP.3)
  union {
    uint32_t rampFrames = 0;      // Pitch, Gain, Pressure, Timbre: glide / ramp length in samples (0 = step)
    uint32_t sourceNoteId;        // Sync: the note to copy; Gain with kNoteEventIfSynced: the Syncs' source (T7.7)
  };
  float degree = std::numeric_limits<float>::quiet_NaN();  // NoteOn: voice.degree (T2.6; NaN = no Degree identity)
  float equave = std::numeric_limits<float>::quiet_NaN();  // NoteOn: voice.equave
  float tuning = 0.0f;            // NoteOn: voice.tuning (T2.6-fix3: the tuning node the note follows; 0 = none)
  // NoteOn: voice.noteDegree (T4.17, M4 review M7): the note's absolute degree (equave · size + degree) in its own
  // tuning, fractional between degrees for a pitch that is not one; NaN = unknown (an Instrument Rack's Degree zones
  // then see degree 0).
  float noteDegree = std::numeric_limits<float>::quiet_NaN();
  // T7.1: NoteOn: the note's initial gain; Gain: the target gain. Linear, ≥ 0 (negative / NaN read as 0).
  // VP.10b: Pressure / Timbre: the target value, 0 … 1 (clamped; NaN reads as 0).
  float gain = 1.0f;
  // SM.1: NoteOn: voice.key, the note's MIDI key (doc::midiKeyOf for drawn notes, the raw key for live MIDI; 0 … 127,
  // −1 = unknown). Held from the note-on (a Pitch event, a retune, never moves it).
  int16_t key = -1;
};
static_assert(sizeof(NoteEvent) == 60);

inline NoteEvent noteOn(uint32_t frame, uint32_t noteId, float hz, float velocity) noexcept {  // RT-safe
  NoteEvent e;
  e.frame = frame;
  e.kind = NoteEventKind::NoteOn;
  e.noteId = noteId;
  e.hz = hz;
  e.velocity = velocity;
  return e;
}
inline NoteEvent noteOff(uint32_t frame, uint32_t noteId, float releaseVelocity = 0.5f) noexcept {  // RT-safe
  NoteEvent e;
  e.frame = frame;
  e.kind = NoteEventKind::NoteOff;
  e.noteId = noteId;
  e.velocity = releaseVelocity;
  return e;
}
inline NoteEvent notePitch(uint32_t frame, uint32_t noteId, float hz, uint32_t rampFrames = 0) noexcept {  // RT-safe
  NoteEvent e;
  e.frame = frame;
  e.kind = NoteEventKind::Pitch;
  e.noteId = noteId;
  e.hz = hz;
  e.rampFrames = rampFrames;
  return e;
}
// AP.3: a glide of the given shape and bend (−127 … 127).
inline NoteEvent notePitch(uint32_t frame, uint32_t noteId, float hz, uint32_t rampFrames, RampShape shape,
                           int8_t bend = 0) noexcept {  // RT-safe
  NoteEvent e = notePitch(frame, noteId, hz, rampFrames);
  e.rampShape = static_cast<uint8_t>(shape);
  e.rampBend = static_cast<uint8_t>(bend);
  return e;
}

// T7.1: moves note `noteId`'s gain to `gain` (linear, ≥ 0): a step at `frame`, or a linear ramp over rampFrames.
inline NoteEvent noteGain(uint32_t frame, uint32_t noteId, float gain, uint32_t rampFrames = 0) noexcept {  // RT-safe
  NoteEvent e;
  e.frame = frame;
  e.kind = NoteEventKind::Gain;
  e.noteId = noteId;
  e.gain = gain;
  e.rampFrames = rampFrames;
  return e;
}

// VP.10b: moves note `noteId`'s voice.pressure / voice.timbre (`kind` Pressure or Timbre) to `value` (0 … 1): a step
// at `frame`, or a linear ramp over rampFrames.
inline constexpr float kDefaultTimbre = 0.5f;  // voice.timbre before any Timbre event (MPE: CC 74 at 64)
inline NoteEvent noteExpression(NoteEventKind kind, uint32_t frame, uint32_t noteId, float value,
                                uint32_t rampFrames = 0) noexcept {  // RT-safe
  NoteEvent e;
  e.frame = frame;
  e.kind = kind;
  e.noteId = noteId;
  e.gain = value;
  e.rampFrames = rampFrames;
  return e;
}

// T7.7: note `noteId` becomes a clone of the sounding note `sourceNoteId` at the end of the block (see "Sync").
inline NoteEvent noteSync(uint32_t frame, uint32_t noteId, uint32_t sourceNoteId) noexcept {  // RT-safe
  NoteEvent e;
  e.frame = frame;
  e.kind = NoteEventKind::Sync;
  e.noteId = noteId;
  e.sourceNoteId = sourceNoteId;
  return e;
}
// T7.7: a gain step that happens only with the block's Syncs from `sourceNoteId` (see "Sync").
inline NoteEvent noteGainIfSynced(uint32_t frame, uint32_t noteId, float gain, uint32_t sourceNoteId) noexcept {  // RT-safe
  NoteEvent e;
  e.frame = frame;
  e.kind = NoteEventKind::Gain;
  e.flags = kNoteEventIfSynced;
  e.noteId = noteId;
  e.gain = gain;
  e.sourceNoteId = sourceNoteId;
  return e;
}

// A view of one block's events (what ProcessContext::events points at).
struct EventList {
  const NoteEvent* events = nullptr;
  uint32_t count = 0;
};

// Preallocated event storage for one block. Construct off the audio thread; push/clear are RT-safe.
//
// Overflow (a full buffer) never loses a note-off (M1 review M7: a lost NoteOff is a stuck note), and expression goes
// before notes (T7.16b, M7 review L16 / old L4: a note that never starts is worse than a missed glide step):
//   1. an incoming expression event (Pitch, Gain, Sync, Pressure, Timbre) is dropped;
//   2. an incoming NoteOn takes the place of the newest expression event in the buffer, else it is dropped;
//   3. an incoming off takes the place of the newest expression event, else of the newest NoteOn (its note never
//      starts);
//   4. the buffer holds only offs (NoteOff / AllNotesOff / AllSoundOff) and another off arrives: if an All* event at
//      or before its frame already covers it, it is redundant (no NoteOn is in the block, so every held note is
//      released by it); otherwise the newest event and the incoming one are merged into one AllNotesOff (AllSoundOff
//      if either is one) at the earlier of their frames: notes may be released early, never left hanging.
// dropped() counts dropped NoteOn / expression events; mergedOffs() counts offs absorbed by rule 4.
class EventBuffer {
public:
  EventBuffer() = default;
  explicit EventBuffer(uint32_t capacity) : storage_(capacity), capacity_(capacity) { list_.events = storage_.data(); }

  // Inserts keeping the list sorted by frame (after every event with frame ≤ e.frame): O(1) for events pushed in
  // time order. Returns false when the event itself was dropped or merged (see above). RT-safe.
  bool push(const NoteEvent& e) noexcept {
    if (capacity_ == 0) {
      ++dropped_;
      return false;
    }
    if (list_.count >= capacity_) {
      if (expression(e.kind)) {
        ++dropped_;
        return false;
      }
      if (removeNewest(true)) {
        ++dropped_;
      } else if (e.kind == NoteEventKind::NoteOn) {
        ++dropped_;
        return false;
      } else if (removeNewest(false)) {
        ++dropped_;
      } else {
        mergeOff(e);
        return false;
      }
    }
    insert(e);
    return true;
  }
  void clear() noexcept { list_.count = 0; }  // RT-safe

  const EventList& list() const noexcept { return list_; }
  uint32_t size() const noexcept { return list_.count; }
  uint32_t capacity() const noexcept { return capacity_; }
  uint64_t dropped() const noexcept { return dropped_; }
  uint64_t mergedOffs() const noexcept { return merged_; }

private:
  void insert(const NoteEvent& e) noexcept {  // RT-safe; count < capacity
    NoteEvent* ev = storage_.data();
    uint32_t i = list_.count;
    while (i > 0 && ev[i - 1].frame > e.frame) {
      ev[i] = ev[i - 1];
      --i;
    }
    ev[i] = e;
    ++list_.count;
  }
  static bool expression(NoteEventKind k) noexcept {
    return k == NoteEventKind::Pitch || k == NoteEventKind::Gain || k == NoteEventKind::Sync ||
           k == NoteEventKind::Pressure || k == NoteEventKind::Timbre;
  }
  // RT-safe: removes the last expression event (or the last NoteOn): latest frame, latest push.
  bool removeNewest(bool expr) noexcept {
    NoteEvent* ev = storage_.data();
    for (uint32_t i = list_.count; i > 0; --i)
      if (expr ? expression(ev[i - 1].kind) : ev[i - 1].kind == NoteEventKind::NoteOn) {
        for (uint32_t j = i; j < list_.count; ++j) ev[j - 1] = ev[j];
        --list_.count;
        return true;
      }
    return false;
  }
  void mergeOff(const NoteEvent& e) noexcept {  // RT-safe; the buffer is full of offs, e is an off
    ++merged_;
    NoteEvent* ev = storage_.data();
    const bool sound = e.kind == NoteEventKind::AllSoundOff;
    for (uint32_t i = 0; i < list_.count && ev[i].frame <= e.frame; ++i)  // already covered?
      if (ev[i].kind == NoteEventKind::AllSoundOff || (!sound && ev[i].kind == NoteEventKind::AllNotesOff)) return;
    NoteEvent last = ev[--list_.count];
    NoteEvent all;
    all.kind = sound || last.kind == NoteEventKind::AllSoundOff ? NoteEventKind::AllSoundOff : NoteEventKind::AllNotesOff;
    all.frame = last.frame < e.frame ? last.frame : e.frame;
    insert(all);
  }

  AlignedBuffer<NoteEvent> storage_;
  uint32_t capacity_ = 0;
  EventList list_;
  uint64_t dropped_ = 0;
  uint64_t merged_ = 0;
};

}  // namespace pq::engine
