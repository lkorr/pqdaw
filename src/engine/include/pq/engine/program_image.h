#pragma once

// The audio-thread interface of a compiled patch (T1.7, ARCHITECTURE §3 "ProgramImage ABI"). One ABI for every
// backend: the interpreter (interpreter.h, T1.7) and the LLVM JIT (T1b) both produce a ProgramImage from a
// graph::Schedule, and the engine (voices T1.8, hot swap T1.9, offline render T1.10) only ever talks to this.
//
// ---- One block -----------------------------------------------------------------------------------------------
// process(ctx) runs the whole program once for ctx.frames frames (1 ≤ frames ≤ io().maxBlockFrames; 0 does
// nothing; more is rejected: every output is zeroed and rejectedBlocks() counts it). It is RT-safe: no allocation,
// locks, syscalls or exceptions, one virtual call per block (never per op or per sample). Callers run it with
// FTZ/DAZ set (pq::DenormalGuard; CallbackRunner does this for device callbacks).
//
// ---- Buffers in the context ----------------------------------------------------------------------------------
// Every signal buffer is float32. Global signals are planar: `frames` floats per channel. Voice signals are one
// buffer per voice GROUP (8 voices, the AVX2 lanes): `frames · 8` floats, frame-major with the voices interleaved
// (sample s of lane v at [s·8 + v]) — the kernel layout (pq/dsp/kernel.h), so the program reads and writes them
// in place without copies. Bool signals (voice.gate, a `bool` root input or output) are lane MASKS as in the
// kernels: all bits set = true, +0.0f = false (dsp::boolMask). A param-rate input (a root `in` inferred param, or
// a param-rate voice.* signal such as voice.velocity) is read at frame 0 of the block: its value is constant over
// the block (for voice signals frame 0 of the group buffer is exactly the 8-float per-voice pattern).
// Missing inputs (null pointers, or slots beyond the counts given) read silence / false; missing outputs are
// skipped.
//
// ---- Slots ---------------------------------------------------------------------------------------------------
// io() lists what each slot index means: root `in`s (global and voice), `out`s and `export`s (global and voice),
// one entry per channel, and the parameter slots (graph::ParamSlot, indexed like ProcessContext::params). Params
// are clamped by the program to their declared ranges every block (docs/QUESTIONS.md Q44: loop sub-blocks rely on
// it); NaN reads the default; bool params are any nonzero = true.

#include <cstddef>
#include <cstdint>
#include <vector>

#include "pq/graph/schedule.h"

namespace pq::engine {
struct InspectBinding;
class CostMeter;
}

namespace pq::engine {

// voice.* sources (SPEC §7.2 "Events and voices"), the index into VoiceGroupIO::signals.
// Degree / Equave (T2.6): a Degree note's degree and equave in its tuning signal (NaN for other notes), the inputs of
// the tuning node (`tuning_hz`). Tuning (T2.6-fix3): which tuning node of the track patch the note follows (1, 2, …;
// 0: a static pitch). NoteHz (T4.17): the note's Hz at its note-on, param rate (glides, Pitch events and retunes do not
// move it): what an Instrument Rack's key zones read, so a zone is decided at note-on and a zone edit fades over the
// rack's smoothing instead of stepping a sounding voice. NoteDegree (T4.17, M4 review M7): the note's absolute degree
// in its own tuning (NoteEvent::noteDegree; NaN: unknown), param rate, what an Instrument Rack's Degree zones read.
// Key (SM.1): the note's MIDI key (NoteEvent::key; −1: unknown), param rate, held from the note-on: what a Sampler's
// Slice mode picks its slice by.
enum class VoiceSignal : uint8_t {
  Hz, Cents, Gate, Trigger, Velocity, Release, Ratio, Harmonic, UnisonCount, Index, Degree, Equave, Tuning, NoteHz,
  NoteDegree, Key, Pressure, Timbre, Count_
};
inline constexpr uint32_t kVoiceSignalCount = static_cast<uint32_t>(VoiceSignal::Count_);

// The transport at frame 0 of the block (transport.* atoms). beat and barPhase are audio rate:
//   beat(t)     = beat + t · beatsPerFrame
//   barPhase(t) = frac((beat(t) − barStartBeat) / beatsPerBar)
// computed in double per frame, rounded to float32.
struct TransportSnapshot {
  double bpm = 120.0;
  double beat = 0.0;           // position in beats at frame 0 of this block
  double beatsPerFrame = 0.0;  // 0 while stopped
  double beatsPerBar = 4.0;    // > 0
  double barStartBeat = 0.0;   // a bar line (bar phase 0) at this beat
  int32_t barNumerator = 4, barDenominator = 4;  // AQ.21: that bar's time signature (hosted plugins; 7/8 is no 4/4)
  bool playing = false;
  // SW.1 (review SW-B-02): the song position in samples at frame 0 — the timeline's (TransportReport::songSample): 0 at
  // the song start, moved by a locate and a loop wrap; not ProcessContext::sampleTime (the engine's running count) —
  // and the arrangement loop (loopActive: on and not empty). What hosted plugins get as their position.
  int64_t songSample = 0;
  bool loopActive = false;
  double loopStartBeat = 0.0, loopEndBeat = 0.0;
  int64_t loopStartSample = 0, loopEndSample = 0;
  // PX.8: a jump of the song position inside the block — an arrangement-loop wrap, or the transport starting where a
  // count-in ends — at frame jumpFrame (kNoJump: none): from that frame the position is jumpBeat + (f − jumpFrame) ·
  // jumpBeatsPerFrame (and playing). transport.beat / bar phase follow it per frame (the first jump of a block: a loop
  // shorter than a block wraps again only from the next block on); the fields above still describe frame 0.
  static constexpr uint32_t kNoJump = 0xFFFFFFFFu;
  uint32_t jumpFrame = kNoJump;
  double jumpBeat = 0.0, jumpBeatsPerFrame = 0.0;
  // The song position in beats at block frame f (the ramp transport.beat carries). RT-safe.
  double beatAt(uint32_t f) const noexcept {
    return f < jumpFrame ? beat + static_cast<double>(f) * beatsPerFrame
                         : jumpBeat + static_cast<double>(f - jumpFrame) * jumpBeatsPerFrame;
  }
  bool playingAt(uint32_t f) const noexcept { return f < jumpFrame ? playing : true; }
};

// One voice group (8 lanes) for this block, filled by the VoiceEngine (voices.h, T1.8) or a test harness.
// A group whose laneMask is 0 is NOT run (T1.8): its state does not advance, its voice outputs are not written and
// it contributes nothing to reducers, so the cost of the voice stages is per occupied group, whatever numGroups is.
// voice.* buffers as the VoiceEngine provides them: Hz, Cents (float), Gate, Trigger (lane masks) audio rate
// (frames · 8); Velocity, Release, Ratio, Harmonic, UnisonCount, Index, Degree, Equave, Tuning, NoteHz, NoteDegree,
// Key, Pressure, Timbre param rate (8 floats: only frame 0 exists).
struct VoiceGroupIO {
  uint32_t laneMask = 0;                // bit v: lane v holds a voice (reducers and sends read only these); 0: skip
  const float* const* signals = nullptr;  // [kVoiceSignalCount] voice.* buffers (frames · 8), or null entries
  const float* const* in = nullptr;     // voice root `in` slots (io().voiceIn), frames · 8 each
  uint32_t numIn = 0;
  float* const* out = nullptr;          // voice `out`/`export` slots (io().voiceOut), frames · 8 each
  uint32_t numOut = 0;
  // Per-lane, per-sample gain (frames · 8; the VoiceEngine's: 0 before a note's onset and while free, the steal fade),
  // or null. Audio-rate voice_sum and voice sends add select(gain ≠ 0, x, 0) · gain over the laneMask lanes, and
  // voice_last reads its lane only at frames where its gain ≠ 0 (else the reduction's 0), so a pre-onset or idle
  // lane's NaN never leaves the group (Q61 option A). voice_highest / lowest / loudest and bool reductions keep the
  // block's laneMask (their comparisons skip NaN). Null: the laneMask alone (block granular).
  const float* gain = nullptr;
  // TX.smooth-fix1: lanes whose state was reset for this block (a note started on them; VoiceEngine): the image runs
  // this group's param ramps for the block, so those lanes' ramps start at their new values.
  uint32_t startMask = 0;
};

inline constexpr uint32_t kNoVoice = 0xFFFFFFFFu;

struct VoiceTable {
  const VoiceGroupIO* groups = nullptr;
  uint32_t numGroups = 0;               // groups run this block (≤ io().maxVoiceGroups; extra ones are ignored)
  uint32_t lastGroup = kNoVoice;        // the most recently started voice (voice_last), or kNoVoice
  uint32_t lastLane = 0;
  // DQ.1a: a free lane's state is reset before a note starts in it (VoiceConfig::resetOnNoteOn): what a free lane
  // holds or computes is never heard or read, so the voice cones (ImageHost::decideCones) look at occupied lanes only.
  bool freeLanesReset = false;
};

// A send bus (the `send(x, bus)` atom adds into it; the caller zeroes it before the block).
struct SendBus {
  float* const* channels = nullptr;     // frames floats each
  uint32_t numChannels = 0;
};

struct EventList;  // pq/engine/note_events.h (T1.8): the block's sorted note events; read by the VoiceEngine,
                   // never by a ProgramImage

// T5.4: channels per clip slot (a clip player plays stereo; a mono sample is on both).
inline constexpr uint32_t kClipChannels = 2;

struct ProcessContext {
  uint32_t frames = 0;
  double sampleRate = 0.0;              // informational: the program is specialised for io().sampleRate
  int64_t sampleTime = 0;               // engine frames before frame 0 of this block
  TransportSnapshot transport;
  const float* const* in = nullptr;     // global root `in` slots (io().globalIn)
  uint32_t numIn = 0;
  float* const* out = nullptr;          // global `out`/`export` slots (io().globalOut)
  uint32_t numOut = 0;
  const float* const* trackIn = nullptr;      // track.in channels
  uint32_t numTrackIn = 0;
  const float* const* sidechainIn = nullptr;  // sidechain.in channels
  uint32_t numSidechainIn = 0;
  // T5.4: the clip players' audio (pq/engine/clip_player.h): for clip slot k (a clipPlayer atom's `clip` constant),
  // channel c is clipIn[k · kClipChannels + c]. Null, a null entry or k ≥ numClipSlots: silence.
  const float* const* clipIn = nullptr;
  uint32_t numClipSlots = 0;
  const float* params = nullptr;        // the parameter block, indexed by ParamSlot (null: defaults)
  uint32_t numParams = 0;
  // T5.x-perf-audio: the caller knows `params` holds bit for bit the values of this image's previous block (AQ.16: per
  // unit; a param that moves elsewhere is none of its): the image may skip reading them. False: it reads them (always
  // correct). (A curve it reads is not a param: the image looks at those itself.)
  bool paramsUnchanged = false;
  // VP.4 (pq/engine/plugin_slot.h): the unit runs a second image after this one in this block (a crossfade): its
  // plugin slots keep a copy of their output (pluginCache), and that second image's plugin calls get the copy
  // (pluginTwin) instead of processing again. Both false outside a crossfade.
  bool pluginCache = false;
  bool pluginTwin = false;
  const EventList* events = nullptr;
  const VoiceTable* voices = nullptr;   // null or 0 groups: voice stages do not run (voice reducers read 0)
  const SendBus* sends = nullptr;       // indexed by bus number
  uint32_t numSends = 0;
  // ---- Silence (T1.x-silence, SPEC §7.7; optional) ----
  // In: per global in slot (io().globalIn), 1 = the caller knows the slot's buffer is exactly ±0 over this block (a
  // silent bus), so the image need not look at it. Null: the image checks what it needs.
  const uint8_t* inSilent = nullptr;
  // BR22.F: a display began to look at a tap since the last block: a sleep segment that writes one runs this block (its
  // tap gets the values there are).
  bool viewArrived = false;
  // Out: per global out slot (io().globalOut), set by process() to 1 when the slot's data of this block is exactly ±0.
  uint8_t* outSilent = nullptr;
  // Written by process() (false when it refused the block):
  bool tailsDone = false;  // every sleepable region of the image is asleep, or would be but for a display or the voices that
                           // read its phases (CP.7): no tail is in progress
  bool dormant = false;    // every sleepable region asleep, every global out silent, no voice group ran and nothing else in
                           // the image keeps state: the next block, with silent inputs and the same params, would change
                           // nothing but the phases ProgramImage::advanceIdle moves on
  // CP.7: per global in slot, written when `dormant` is: 1 = nothing of the slot is heard while the params stay what they are
  // (every gain that reads it rests on 0: a send turned all the way down), so it need not be silent. Null: not asked.
  uint8_t* inClosed = nullptr;
};

// T1.x-silence (SPEC §7.7): what an image does with its schedule's sleep plan (pq/graph/schedule.h "Sleep plan";
// pq/engine/image_host.h "sleep"). On: sleeping regions are skipped and their outputs zero-filled. Off: everything
// always runs. Shadow (tests): decisions and tail flushes as On, but every region runs; the interpreter checks that a
// region it would have skipped produced exactly the zeros its fills would have written (SleepStats::violations).
enum class SleepMode : uint8_t { Off, On, Shadow };

// The level below which a decaying tail's STATE is cut (and flushed) when a segment falls asleep: 2^-30 ≈ −180 dBFS,
// so that the output the cut residue would still have produced stays ≤ −120 dBFS through up to 60 dB of resonance or
// feedback gain (a 60 Hz low shelf, a comb at feedback 0.999; tests/stdlib's biquads measure it).
inline constexpr float kSleepEpsilon = 9.313225746154785e-10f;

struct SleepStats {
  uint64_t sleeps = 0;          // segment transitions awake → asleep
  uint64_t wakes = 0;           // asleep → awake
  uint64_t asleepBlocks = 0;    // segment-blocks spent asleep
  uint64_t flushes = 0;         // states set to 0 when falling asleep (a residue ≤ ε that was not 0 yet)
  uint64_t violations = 0;      // Shadow: a region that would have been skipped produced something other than ±0
  // TX.smooth-fix1: stage runs (a global stage, or one voice group of a voice stage) in their param-ramp mode, i.e.
  // not the ramp-free code (pq/graph/schedule.h "Param ramps"). Constant while nothing changes.
  uint64_t rampRuns = 0;
  // FD.1b: sub-blocks run by loops whose sub-block is found while they run (pq/graph/schedule.h "Run-time bounds"),
  // and how often they asked. Counted by the interpreter only (generated code keeps no count): tests and diagnostics.
  uint64_t loopSubBlocks = 0;
  uint64_t loopBoundQueries = 0;
  uint64_t coneSkips = 0;       // DQ.1a: voice cones found asleep (per voice group and block; ImageHost::decideCones)
  uint32_t delayWork = 0;       // AQ.23: the most ring frames of a segment's delay lines looked at, or zeroed, in one block
};

// One slot of the program's interface: a root `in`, `out` or `export` channel.
struct IoSlot {
  graph::NodeIndex node = graph::kNone;  // in the scheduled patch (Schedule::rewritten when set)
  uint16_t channel = 0;
  bool isExport = false;
  graph::Rate rate = graph::Rate::Audio;  // inputs: param-rate slots are read at frame 0
  uint32_t ordinal = 0;                   // inputs: the root `in`'s ordinal (InferOptions::inputs order)
};

// Which backend built an image (informational: tests, diagnostics, the T1b.5 interpreter → JIT swap's statistics).
enum class ImageBackend : uint8_t { Unknown, Interpreter, Jit };

struct ImageInterface {
  ImageBackend backend = ImageBackend::Unknown;
  double sampleRate = 0.0;
  uint32_t maxBlockFrames = 0;
  uint32_t maxVoiceGroups = 0;
  std::vector<IoSlot> globalIn, voiceIn, globalOut, voiceOut;
  std::vector<graph::ParamSlot> params;
  bool hasVoiceStages = false;
  // T1.x-silence: frames a released voice may still sound after its outputs fell silent (the voice stages' longest
  // delay line, graph::SleepPlan::voiceTailFrames): the VoiceEngine's silence window is at least this long.
  uint32_t voiceTailFrames = 0;
  // T5.4: the clip slots the image's clipPlayer atoms read (ProcessContext::clipIn), sorted, unique. A unit whose
  // clip slots have no audio this block can stay idle (pq/engine/project_program.h).
  std::vector<uint32_t> clipSlots;
};

// Where the program's state lives (for T1.9's state transfer by graph::StateLayout): the global arena and one
// block of StateLayout::voiceBytes per voice group, voiceStride bytes apart.
struct StateArena {
  std::byte* global = nullptr;
  std::byte* voice = nullptr;
  uint32_t voiceStride = 0;
  uint32_t voiceGroups = 0;
  // TX.smooth-fix1: the ramp side table (graph::StateEntry::side): a global part and one block per voice group,
  // sideVoiceStride bytes apart (null / 0: the layout has none).
  std::byte* sideGlobal = nullptr;
  std::byte* sideVoice = nullptr;
  uint32_t sideVoiceStride = 0;
};

class ProgramImage {
public:
  virtual ~ProgramImage() = default;
  // One block. RT-safe.
  virtual void process(ProcessContext& ctx) noexcept = 0;
  // RT-safe accessors.
  virtual const graph::StateLayout& stateLayout() const noexcept = 0;
  virtual const ImageInterface& io() const noexcept = 0;
  virtual StateArena stateArena() noexcept = 0;
  // Blocks refused because ctx.frames exceeded io().maxBlockFrames.
  virtual uint64_t rejectedBlocks() const noexcept = 0;
  // T1.x-silence: the image's sleep statistics (null: the image does not sleep). RT-safe.
  virtual const SleepStats* sleepStats() const noexcept { return nullptr; }
  // MX.19: entries of stateArena() were just put back to their initial state (executeReset, at a block boundary on the
  // audio thread): the image drops whatever it derived from the old state (sleep marks, a delay's scan positions) and
  // runs its next block as a fresh image runs its first. RT-safe.
  virtual void stateReset() noexcept {}
  // CP.7: whether time passes in the image although it is dormant (a free-running LFO), and the call a caller who does not run
  // it then makes for every block it skips: afterwards its phases are exactly where running it would have left them. RT-safe.
  virtual bool movesIdle() const noexcept { return false; }
  virtual void advanceIdle(uint32_t /*frames*/) noexcept {}
  // T4.5 (pq/engine/inspect.h): binds the image's probes (Schedule::probes, by id) to their taps and the image to a
  // cost meter. Not RT-safe: call before the image is published (the bound taps and meter must outlive it). False:
  // the image cannot be inspected (nothing is bound).
  virtual bool bindInspect(const InspectBinding& /*binding*/) { return false; }
  // The cost meter bindInspect bound (null: none). For lifetime checks in tests (M4 review H2).
  virtual const CostMeter* boundMeter() const noexcept { return nullptr; }
  // A curve the image reads (dsp::CurveSlot) was published since its last block: a unit at rest runs. RT-safe.
  virtual bool curvesMoved() const noexcept { return false; }
};

}  // namespace pq::engine
