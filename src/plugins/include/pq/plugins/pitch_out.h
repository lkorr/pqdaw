#pragma once

// Pitch out (VP.5, docs/plans/VP.md D2; ARCHITECTURE "Plugin hosting" → "Pitch out"): how an instrument plugin hears
// pqdaw's notes. One PitchOut per HostedPlugin turns the unit's block of engine NoteEvents (note stages already applied:
// an arpeggiator plays in front of a plugin) into the block's PluginEvents, in one of three modes:
//
//   Mpe     MPE lower zone (pq/tuning/mpe.h): the zone setup (MCM = RPN 6 = 15 on channel 1, RPN 0 = ±48 st on every
//           member) at the first block and after a mode change / restart; every note on a member channel of its own
//           (tuning::MpeChannels: round-robin, the oldest stolen beyond 15 — its note-off sent there, so nothing
//           sticks), its key the nearest 12-TET key of its Hz, the channel's bend (14 bits at ±48 st: ≤ 0.293 ¢), CC 74
//           (timbre) and channel pressure set BEFORE its note-on when they differ from what the channel last had.
//           Pressure → channel pressure, timbre → CC 74 (7 bits), note gain: not sent (Q?-VP.5-b).
//   Tuning  the nearest 12-TET key, exact retune as a per-note tuning expression (VST3 kTuningTypeID, CLAP
//           NOTE_EXPRESSION_TUNING; semitones in a double) after the note-on at the same offset; pressure / timbre / note
//           gain as the pressure / brightness / volume expressions. Notes on one key share it on the lowest channel
//           that does not hold that key yet (two 31-EDO degrees near one key stay distinct notes).
//   Raw     the key alone (NoteEvent::key: a MIDI clip's Key note's own key, an Hz clip note's doc::midiKeyOf; none:
//           the nearest 12-TET key), channel 1, no retune, no expression (drum samplers, key-switches).
//   MtsEsp  VP.11 (ARCHITECTURE "Plugin hosting" → MTS-ESP): the plugin retunes itself from the MTS-ESP table of its MIDI
//           channel (setMts: engine::MtsOutput table k on channel k; 0 = the default table), so a note is a plain key:
//           the mapped table key whose Hz is nearest the note's (in cents), on that channel, no bend, no expression.
//           A note more than kMtsOffTableCents from its key's table Hz (an Hz clip note between the table's keys) plays
//           the table's pitch and is counted (offTable(): the device shows it). No table (none published, unused):
//           the nearest 12-TET key.
//
// Either clip mode feeds it the same way: a MIDI clip's Key notes and an Hz clip's notes are NoteEvents with a resolved
// Hz and a key, so a clip and its convertClipMode copy give the same stream (tests/app/test_pitch_out_link.cpp).
//
// Moving notes: a Pitch event with rampFrames (curves, bends, vibrato, JI glides as the sequencer lowers them; its shape
// as note_events.h's rampShapeAt) and Pressure / Timbre / Gain ramps make a note MOVING until its ramps end: it sends
// its value at every kPitchOutStride-th frame of the block (frames 0, 32, 64, …: the value of the ramp formula there),
// deduplicated against what it last sent. Static notes are in no list the block walks: after its note-on a note costs
// nothing until its next event (CPU rule, ARCHITECTURE "Pitch out"). Tuning modulation (a note following a tuning
// signal) is not followed: a plugin plays the note-on's Hz and the curves' (Q?-VP.5-a).
//
// Capacity: kMaxNotes held notes (more: the oldest is ended); points and expression give way first when the block's
// event table runs full (kPointReserve kept for notes, kOffReserve for note-offs), counted in dropped().
//
// Threads: run() on the plugin's audio worker (one at a time); reset() while the slot is suspended. RT-safe, no
// allocation (fixed tables).

#include <cstdint>

#include "pq/engine/mts_tables.h"
#include "pq/engine/note_events.h"
#include "pq/plugins/events.h"
#include "pq/tuning/mpe.h"

namespace pq::plugins {

enum class PitchOutMode : uint8_t { Mpe = 1, Tuning = 2, Raw = 3, MtsEsp = 4 };
inline constexpr uint32_t kPitchOutStride = 32;  // frames between the points of a moving note
inline constexpr double kMtsOffTableCents = 0.5;  // MtsEsp: farther than this from its key's table Hz: "off the table"

class PitchOut {
public:
  static constexpr uint32_t kMaxNotes = 256;
  static constexpr uint32_t kPointReserve = 64;  // table entries points / expression leave for notes
  static constexpr uint32_t kOffReserve = 16;    // ... note-ons leave for note-offs

  PitchOut() noexcept { reset(); }

  // Every note forgotten (no events: the plugin was deactivated), the channels' values unknown, the zone setup due.
  void reset() noexcept;  // RT-safe
  // One block (the header comment): `list` (may be null) → events appended to out[n … cap); returns the new count.
  // A `mode` other than the last block's first ends every held note in the old one at offset 0.
  uint32_t run(PitchOutMode mode, const engine::EventList* list, uint32_t frames, PluginEvent* out, uint32_t n,
               uint32_t cap) noexcept;  // RT-safe

  // VP.11, the audio thread before run(): the MTS-ESP output and the table / MIDI channel (0 … 15) MtsEsp notes use.
  void setMts(const engine::MtsOutput* out, uint8_t channel) noexcept {  // RT-safe
    mts_ = out;
    mtsChannel_ = static_cast<uint8_t>(channel & 15u);
  }

  PitchOutMode mode() const noexcept { return mode_; }
  uint32_t held() const noexcept { return numHeld_; }
  uint32_t moving() const noexcept { return numMoving_; }
  uint64_t dropped() const noexcept { return dropped_; }  // events left out (a full table)
  uint64_t stolen() const noexcept { return stolen_; }    // notes ended early (> 15 in Mpe, > kMaxNotes)
  uint64_t offTable() const noexcept { return offTable_; }  // MtsEsp: notes played at their key's table pitch

private:
  enum Quantity : uint8_t { kPitch, kPressure, kTimbre, kGain, kQuantities };
  struct Ramp {
    double from = 0, to = 0;  // pitch: semitones above the key's 12-TET pitch; else the value
    int64_t start = 0;        // absolute frame (clock_) the ramp starts at
    uint32_t len = 0;
    uint8_t shape = 0;        // engine::RampShape (pitch only)
    int8_t bend = 0;
    bool active = false;
    double at(int64_t t) const noexcept;  // RT-safe
  };
  struct Note {
    uint32_t id = 0;       // the engine's noteId
    int32_t outId = -1;    // the plugin's note id
    int16_t key = 0;
    uint8_t channel = 0;   // 0 … 15
    uint64_t order = 0;
    int32_t heldPos = -1, movingPos = -1;
    Ramp q[kQuantities];
    double sent[kQuantities] = {};  // Tuning: the last value sent per quantity
  };

  void releaseAll(uint32_t at) noexcept;
  void noteOn(const engine::NoteEvent* ev, uint32_t i, uint32_t count, uint32_t at) noexcept;
  void noteOff(uint32_t slot, uint32_t at, double velocity) noexcept;
  void expression(const engine::NoteEvent& e, uint32_t at) noexcept;
  void points(uint32_t at) noexcept;
  void send(Note& n, Quantity q, double v, uint32_t at) noexcept;
  void setup() noexcept;
  int32_t find(uint32_t id) const noexcept;
  void startMoving(uint32_t slot) noexcept;
  void stopMoving(uint32_t slot) noexcept;
  PluginEvent* push(uint32_t reserve) noexcept;

  PitchOutMode mode_ = PitchOutMode::Mpe;
  bool setupDue_ = true;
  int64_t clock_ = 0;   // frames since reset
  uint64_t order_ = 0;  // note-ons since reset
  uint64_t dropped_ = 0, stolen_ = 0, offTable_ = 0;
  const engine::MtsOutput* mts_ = nullptr;  // VP.11
  uint8_t mtsChannel_ = 0;
  // The block being written.
  PluginEvent* out_ = nullptr;
  uint32_t n_ = 0, cap_ = 0;
  // Notes: slots with stable indices, the held and moving ones as dense lists of slot indices.
  Note notes_[kMaxNotes];
  uint16_t free_[kMaxNotes];
  uint32_t numFree_ = 0;
  uint16_t held_[kMaxNotes];
  uint32_t numHeld_ = 0;
  uint16_t moving_[kMaxNotes];
  uint32_t numMoving_ = 0;
  // Mpe: the member allocation, each member's note (slot, −1 none), each channel's last bend / pressure / CC 74
  // (−1: unknown).
  tuning::MpeChannels members_;
  int32_t memberNote_[tuning::kMpeMembers];
  int32_t chBend_[16], chPressure_[16], chTimbre_[16];
  // Tuning: notes held per (channel, key).
  uint8_t keyUse_[16][128];
};

// The nearest 12-TET MIDI key of `hz` (A4 = 440 Hz = key 69), clamped to 0 … 127. RT-safe.
int16_t nearestKey(double hz) noexcept;
// VP.11: the mapped key of MTS-ESP table `table` whose Hz is nearest `hz` in cents (ties: the lower key), and how far
// `hz` is from it in cents (|·|); -1 when the table is unused or has no mapped key. RT-safe (128 compares).
int16_t nearestTableKey(const engine::MtsOutput& out, uint32_t table, double hz, double* centsOff = nullptr) noexcept;

}  // namespace pq::plugins
