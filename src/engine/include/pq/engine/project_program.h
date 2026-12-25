#pragma once

// The per-track project runner (T1.x-arch1, SPEC §7.4–§7.6, §15 2026-10-21): runs a project as N compile units, each
// with its own ProgramImage, state arena, swap slot and compile-cache key, in dependency order every block, passing
// signals between them through preallocated bus buffers. An edit recompiles one unit (pq/engine/project_compile.h)
// and publish(unit, …) swaps and crossfades only that unit; every other unit keeps running untouched.
//
// ---- Buses (the inter-unit ABI) ---------------------------------------------------------------------------------
// A bus is `width` planar channels of maxBlockFrames floats owned by the ProjectProgram (fixed addresses for its whole
// life). Exactly one unit writes it (ProjectLayout::busProducer; its image's global `out` slots point straight at the
// bus channels: no copy) and any LATER unit reads it (its image's global root `in` slots point at them). Units run in
// layout order, so a feed-forward path between units adds no latency: a reader sees its producer's output of the
// same block. Cycles never reach the runner: the partition merges them into one unit (pq/graph/project.h). Buses
// read zeros until their producer's first image is current.
//
// ---- Per-unit hot swap (T1.9's protocol, one slot per unit) -----------------------------------------------------
// publish(u, image) (non-RT, serialised) builds the transfer plan against the unit's last published image, the param
// remap by ParamSlot::key, the VoiceBinding (instrument units), the old image's crossfade scratch and the bus
// pointer tables, then pushes the packet through the unit's SPSC ring. At each image block, before the unit runs,
// the audio thread pops at most one packet for it (none while it fades) and swaps:
//   audible (SwapMode::Auto) = transport playing, or a voice of the unit sounding, or the unit's bus outputs of the
//   last block above silenceDb → crossfade for fadeMs: the old image runs beside the new one into its own scratch
//   (same inputs, events and voice table), then each bus channel = old + g · (new − old) (ProgramHost's linear,
//   bit-exact-where-equal fade). Else instant. Only that unit runs twice; the others are not touched, so their
//   outputs are bit-identical to a run without the swap (tested), and the CPU peak of an edit is one unit's cost.
// Retired images are freed off the audio thread (one EpochReclaimer for the project; collect()).
//
// ---- Parameters and the timeline --------------------------------------------------------------------------------
// Each image has its own param block (io().params; defaults, carried over by key at a swap). The project param block
// (ProjectConfig::numProjectParams floats; M4 review M4: reserveProjectParams() grows it while the program runs) is
// what the BlockHook writes (T3.16 Timeline::blockHook: transport and automation targets); UnitImage::paramLinks copy
// project params into unit slots at every block (O(links)). Note
// events come from ProjectConfig::eventSources[UnitLayout::eventSlot] (Timeline::eventSource(k)) into the unit's
// VoiceEngine.
//
// ---- Cost per block -----------------------------------------------------------------------------------------
// Per unit: one ring poll, the param links, one virtual ProgramImage::process (or VoiceEngine::process), nothing else:
// no copies between units. During a unit's fade: its old image once more plus one fused pass over its bus channels.
// Device output: one memcpy per device channel from the output bus. Per block one more ring poll for topologies.
//
// ---- Topology changes (T3.17: a track added or removed, a re-routing, a merge) ------------------------------------
// publishTopology(layout, units) replaces the unit list and the bus set while the program runs. Each unit of the new
// layout either CONTINUES a unit of the current layout (TopologyUnit::from: the same runtime unit — its current image,
// state, VoiceEngine and sounding voices — optionally with a new image) or is NEW (its first image). The non-RT call
// allocates everything: bus storage (a bus whose ProjectLayout::busKey and width match a current bus keeps that bus's
// storage, so a continued unit's image keeps reading and writing the same addresses and needs no rebinding), the new
// units, one packet per new image (transfer plan against the continued unit's last published image, as publish()).
// The audio thread switches at an image-block boundary, all at once: the unit order, the buses, and every new image
// of the topology (one T1.9 swap each, crossfaded when audible; a new unit's first image starts instantly). The
// switch waits (block by block) until none of the units that get a new image is fading or has packets still queued,
// so the plans run against exactly the images they were built for. Queued packets that need no fade (SwapMode::Instant:
// JIT images; a unit's first image) are made current at the switch itself, before the topology's own, so they never
// hold it (BIGSET-5: a new track whose first note starts in the block the switch waited for lost that note).
// A unit that is not continued (a removed track) keeps running as a ZOMBIE after the switch, in an order where it
// still feeds the old images of its readers, until each of those readers has made the topology's new image current
// and finished its crossfade: a removed track fades out through its readers' crossfades instead of cutting off. Then
// it stops and is freed off the audio thread (collect()). If no such order exists (a reversed dependency), zombies are
// dropped at the switch and the buses only they wrote read silence.
// While a topology is pending (published, not yet switched to), publish() refuses (ErrorCode::Overflow: retry).
//
// ---- Understudies (AF.2, docs/plans/AF.md) ----------------------------------------------------------------------
// A unit can have a second, cheap image that writes the same buses: a player of its own render before the same mixer on
// the same project params (setUnderstudy). While the unit sleeps, only that image runs: same buses, same latency, so its
// readers, meters and capture see no difference. The live image stays loaded and keeps taking new images (installed
// without a fade). askSleep moves it through SleepPhase, at block boundaries, never mid-block:
//   Live -> Listening -> FallingAsleep -> Asleep -> Hidden -> Waking -> Live
// While both sides run, the understudy's block is computed first, saved, and combined with the live one's per bus channel
// (channels the understudy does not write are the live side's). The two are measured against each other in windows of
// 50 ms; a unit falls asleep only after they agreed below -60 dB for half a second of sound, and wakes calmly only once
// they agree again. An urgent wake does not wait: its fade is levelled by the correlation measured while the live side
// ran hidden, 1 / sqrt(1 - 2 g (1 - g) (1 - r)): equal gain for what is alike, equal power for what is not.
// The disk may fall behind the render it plays: once the understudy's clips hold less than kSleepAheadSeconds for
// kSleepDrySeconds (a stream just claimed is empty for a moment), the unit wakes by itself, urgently, while what they
// hold still covers the change-over (SleepInfo::starved; it does not sleep again until asked to be live).
// Asleep, the live side is cleared off the audio thread (clearSleeper); a unit wakes from a cleared state only, its
// sounding notes started again by ProjectConfig::restartNotes. Its displays read the live image's taps from the first
// Hidden block on (the understudy's writes are muted). Without an understudy the cost is one load per block and, per
// unit, one compare on a line runUnit reads anyway.
//
// ---- Idle units (T3.17-fix2, M3 review H1: "silence is free", the unit-level start of T1.x-silence) -------------
// A unit whose image declares UnitImage::idleAfterBlocks (the compiler proves its outputs are zero when its input
// buses are silent and no voice sounds, and that its only state is smoothed gains) is not run in a block where every
// bus it reads is silent, it has no live voice and no note event, it is not fading, and its linked params have been
// unchanged for more than idleAfterBlocks blocks of that kind (so its gains have settled: running it would change
// nothing, the skip is bit-exact). Its bus channels are zeroed once and marked silent, so the units reading them can
// go idle too: a silent project costs a few compares per unit per block. Any event, param change, voice, new image
// or non-silent input runs it again at once. T5.4: a unit reading clip slots (clipPlayer atoms) is quiet only in blocks
// where none of its slots has audio (ProjectConfig::clipActive), so an audio track sleeps while no clip is under the
// playhead and wakes in the block its clip starts. BR.C: a skipped unit's watched analysis taps (UnitImage::signalTaps)
// go on at their last values (TapRing::hold; one relaxed load per tap unwatched): what it would have written — silence as
// 0, a knob's constant as that constant (BR22.F) — so a visualiser sees it at once instead of waiting out its no-data
// hold. BR22.F: in the block after a display began to look at a tap (ProjectConfig::views) every unit runs.
// T1.x-silence: a unit is skipped the same way while its image reported itself dormant after the last block it ran
// (ProcessContext::dormant: every sleepable region asleep — its reverbs' and delays' tails done —, its outputs
// silent, nothing else in it keeping state). Every run marks the buses the unit produces silent or not from its
// image's outSilent report, and each image gets its input buses' flags as ProcessContext::inSilent. quiet() is false
// while any unit reported a tail in progress (tailsDone false). CP.7: a bus such a unit hears only through gains that rest on
// 0 (a Return whose sends are all down; ProcessContext::inClosed) may sound meanwhile, and in the blocks it is skipped the
// unit's LFOs go on (ProgramImage::advanceIdle).
// M4 review L1: the linked params are compared only in blocks after a project param may have changed (a write through
// projectParams(), an adopted larger block, or a BlockHook whose paramWrites counter moved): a silent project with
// no param activity costs one compare of a generation per unit instead of one per link.
// Unit indices in every accessor are those of the last PUBLISHED layout.
//
// ---- Plugin-delay compensation (T6.2; the plan: pq/engine/latency_plan.h) ------------------------------------------
// setCompensation(plan) (non-RT, serialised with publish) hands the program a plan for its last published layout. The
// delay belongs to the READER: unit u's delayed input bus b gets a delay line (`width` channels, a power-of-two ring
// of at least delay + one block plus a mirror of its first block's worth of frames, preallocated here) that runs in
// u's own slot of the block, before u's image: it pushes the bus's block into the ring (one copy per channel), and
// the image reads the block `delay` frames old IN PLACE in the ring (ProcessContext::in; the mirror makes every tap
// contiguous). No new edge between units, no state shared between them (PF.5's parallel units need no change).
// T6.2b: the unit's own sources follow: each clip slot it plays (CompensationPlan::clipDelays: A_u plus its member's
// internal shift) gets a line of the same kind on ProjectConfig::clipIn / clipActive, and the unit's images read a
// clip table of their own (ProcessContext::clipIn); a voice unit gets its notes `eventDelay` frames late (a
// preallocated event delay). Timeline lanes are shifted by the app.
// The audio thread takes a plan at an image-block boundary, once it runs the topology the plan was made for (a plan
// for an older topology is dropped unused). A changed delay crossfades from the old tap to the new one over 10 ms
// (two reads and a write per channel during the fade); a delay line that a new plan drops fades to 0 first, then stops.
// BR22.N: a new delay longer than the line's history leaves a gap (inherent: the sound has to be delayed first); the sound
// comes back with a fade-in of at most 10 ms, not with a hard edge. A line
// whose input bus has been silent (ProjectProgram's silence flags) for the last delay + block frames reads silence:
// it reports its block silent and costs no copy once its ring is all zeros, so idle units stay idle. Lines of the
// same (reader, bus) carry over from plan to plan (their history and taps), and so does a dropped line while it still
// fades (M6 review M3: a second plan within the fade keeps fading it), as long as an image of its unit reads its bus.
// A line whose ring is too small for a new delay is replaced by a larger one (at least 1.5x the old ring) that copies
// the history over the next blocks (M6 review M2: twice the block's frames per line, more within a budget of
// kCopyFloatsPerFrame floats per frame shared by every line; the old line plays meanwhile, the new delay's fade starts
// once the copy is in; ProjectStats::lineCopies / lineCopyFloats / lineCopyBlockMax). A fresh ring is not cleared
// (it is zero). publishTopology() also hands over the running plan without the lines no image of their unit reads in
// the new topology (M6 review L7), taken in the same block as the topology.
// A voice unit's event delay (a ring of 4 · max(eventCapacity, 64) events) drops note-ons when full, never the off of a
// note it holds (an off takes the newest held on's place; the off of a dropped on is dropped: M6 review L10).
// M6 review L7: a delay of a bus that no image of its unit reads makes no line (nothing would read it, and the line
// would read a bus outside the unit's edges); the topology switch prunes such lines likewise (below).
// A project without latency publishes no plan (CompensationPlan::none()): no line exists and a unit's only cost is
// one pointer compare per block (output bit-identical to a program that never heard of PDC).
//
// ---- Track inputs (T6.7; RT.2) ----------------------------------------------------------------------------------------
// setUnitInputs (non-RT, for the last published layout) binds INPUT SLOTS of units to device input channels of the
// blocks process() is given (AudioBlock::in). A track's `trackInput(slot)` reads its slot's pair (ProcessContext::
// trackIn: 2 pointers per slot, slots < max(ProjectConfig::numClipSlots, 1); `track.in` is slot 0): `channels` = 1
// reads channel `first` on both, 2 reads `first`, `first + 1`; an unbound slot or a channel the device does not have
// reads silence. RT.2: a unit holds up to kMaxUnitInputs bindings (the tracks of a merged unit each have their own
// slot: the lowering uses the track's clip slot); one relaxed atomic word each (no compile: the channels are not part
// of the image). The pointers of a unit's slots are set just before it runs and cleared after (a slot is only ever
// read by its own unit). A unit with a bound input that the device has is never idle (its input is live audio).
// MT.1: the pointers live in the table of the thread that runs the unit (one per worker), never in a shared one.
//
// ---- Parallel units (MT.1; pq/engine/audio_workers.h, ARCHITECTURE "2. Threads" → "The audio task graph") ----------
// Every topology / image / compensation publish that changes what a unit may read builds a TASK GRAPH off the audio
// thread (Graph: [the events task: the voice units' note events, unless ProjectConfig::slotEvents] [MT.6: one task per
// clip slot a unit reads: ProjectConfig::clipTasks, edges to its readers] [unitBase + k: slot k of the run order]; for
// every bus, an edge orders its writer before every reader and every later writer, and a reader before a later writer,
// by run order — exactly what the serial loop did; the events task precedes every voice unit, or every unit when the
// config has no block hook). What a slot may read is the union of every not-yet-retired image of its unit and every
// delay line of every plan not yet retired (M6 review L7 for parallel units: a stale line's bus is an edge too). A
// packet or plan that needs a newer graph waits in its ring until the audio thread runs that graph (Packet::graphSeq,
// Compensation::graphSeq), so no task ever reads a bus outside its edges. Graphs go through a ring and are retired by
// the program's EpochReclaimer like topologies.
// Per image block: a serial PREAMBLE (the block hook, the topology / graph / plan switches, the zombies' end, one
// packet popped per unit — none while it fades —, a larger param block adopted when a popped image links past the
// current one, the delay lines' history-copy shares), the GRAPH (serially in task order, or on the worker pool), a
// serial POSTAMBLE (afterUnits, bus capture, bus values, the device output, stats). A slot's task also meters the
// buses its unit produces. Tasks measure their cost every kMeasureEvery-th block (TSC per frame, AF.0, EWMA, written by the task into
// its owner: Unit::cost); every kRankEvery blocks the graph is ranked (critical path first), and a block runs on the
// pool only while its measured work is at least ProjectConfig::parallelMinMicros and its critical path at most 60 % of
// it, or the work outside that path at least parallelMinMicros by itself (PX.3: on a device pool, also while its serial load nears the deadline: ProjectConfig::parallelLoadPercent), waking the threads it can use (total / critical path), and (MT.1b) while a trial on the pool measured the graph's
// wall time at least 10 % below the serial path's (task costs measured on the pool are cold; a few heavy units woken
// across parked workers can lose: voices16 paced). MT.5 (pq/engine/parallel_gate.h): every graph / topology change and
// every ParallelGate::kRetrialEvery blocks re-trial after a fresh serial sample (on a device pool under a load of 70 % of the
// period: at once, judged by the measured costs; no block is played serially to measure it); an overrun guard sends a graph whose
// blocks on the pool keep running late (a preempted worker) back to the serial path; a serial block whose wall time
// jumps while the gate is closed re-measures and re-ranks at once. Output is
// bit-identical at every thread count (the determinism oracle: tests/engine/test_parallel.cpp).
//
// ---- State reset (MX.19; pq/engine/state_transfer.h "State reset") -----------------------------------------------
// resetState(unit, keys, downstream) (non-RT, serialised with publish) hands the unit two lists of state keys. In the
// unit's own slot of the next image block in which it is not crossfading (MT.1: inside its task, so only the unit's
// own memory is written, whatever thread runs it), the audio thread resets every entry of its CURRENT image's layout
// with one of `keys` to the image's initial state (executeReset: every voice group, every channel) — and with one of
// `downstream` too when a bus channel the unit produced in the last block holds a non-finite sample (a NaN / inf that
// left the reset part has reached what it feeds and latched in its state; a finite output leaves them their state, a
// reverb's tail). Then it tells the image
// (ProgramImage::stateReset: its sleep marks and param pass start afresh) and runs the unit (an idle / dormant unit is
// woken). Nothing is compiled, swapped or faded; the other units and the rest of the unit keep their state. Keys are
// stable across recompiles, so a reset requested while an image of the unit is still queued resets the image current
// when it is taken (a later swap carries the reset state over). Hand-over: one pointer per unit (Unit::reset), taken
// by the unit's next run; a request while the previous one is untaken is refused (Overflow: retry). Cost: one atomic
// load per unit per block; a taken reset is one pass over the layout plus initState of the reset entries (and a scan
// of the unit's own bus channels' last block when `downstream` is not empty).

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/core/epoch_reclaimer.h"
#include "pq/core/result.h"
#include "pq/core/spsc_ring.h"
#include "pq/core/tap_activity.h"
#include "pq/engine/added_step.h"
#include "pq/engine/audio_block.h"
#include "pq/engine/image_runner.h"
#include "pq/engine/note_events.h"
#include "pq/engine/parallel_gate.h"
#include "pq/engine/program_host.h"
#include "pq/engine/program_image.h"
#include "pq/engine/state_transfer.h"
#include "pq/engine/voices.h"

namespace pq {
class TapRing;  // pq/core/tap_ring.h
}  // namespace pq

namespace pq::engine {
class AudioWorkers;  // pq/engine/audio_workers.h
}  // namespace pq::engine

namespace pq::engine {

struct SourceTaps;  // pq/engine/source_taps.h (VS.1)

inline constexpr uint32_t kNoBus = 0xFFFFFFFFu;

struct BusRef {
  uint32_t bus = kNoBus;
  uint16_t channel = 0;
  friend bool operator==(const BusRef&, const BusRef&) = default;
};

struct UnitLayout {
  std::string name;
  bool voices = false;          // run the unit's images through its own VoiceEngine
  uint32_t eventSlot = kNoSlot; // index into ProjectConfig::eventSources, or kNoSlot: no events (VP.4: a plain unit
                                // with a slot, an instrument plugin's, gets them as ProcessContext::events)
  VoiceConfig voice;            // doneSlot / monitorMask are per image (UnitImage::voiceSlots)
};

struct ProjectLayout {
  std::vector<UnitLayout> units;      // execution order
  std::vector<uint16_t> busWidth;     // channels per bus (≥ 1)
  std::vector<uint32_t> busProducer;  // writer unit per bus
  uint32_t outputBus = kNoBus;        // played on the device: channel c ← bus channel c (a mono bus on every channel)
  // Optional (empty, or one per bus): what each bus carries, e.g. "<track id>:<port>". publishTopology() keeps the
  // storage of a bus whose key and width are unchanged. Empty keys never match.
  std::vector<std::string> busKey;
  // Optional (empty, or one per bus): 1 = level-metered (peak and mean square of channels 0–1 per block; T3.17 track
  // meters). Metering costs one pass over the bus's first two channels per block.
  std::vector<uint8_t> busMetered;
  // AP.2b (optional: empty, or one per bus): a BUS VALUE index (< kMaxBusValues) or kNoBusValue. After every block
  // the bus's channel 0 last sample is stored at that index of the bus values (busValuesView), which the note stages
  // read at their next block start (lower.h "Note devices": a cable into a note device's param, one block late).
  // The index is the publisher's, stable across topologies.
  std::vector<uint32_t> busValue;
  // RT.2 (optional: empty, or one per bus): a RECORD SOURCE index (< max(ProjectConfig::numClipSlots, 1): the recording
  // track's clip slot) or kNoBusValue: what recordSource(index, c) reads (the recorder's internal capture sources,
  // recorder.h). The index is the publisher's, stable across topologies.
  std::vector<uint32_t> busRecord;
  // VS.1 (optional: empty, or one per bus): a SOURCE SLOT (< kMaxSourceSlots) or kNoSourceSlot: whose ring gets the bus
  // while somebody looks (setSourceTaps; pq/engine/source_taps.h). The slot is the publisher's, stable per track, and
  // means this bus only in the topology it came with: a list of bus indices beside it would name another track's bus
  // between a topology's publish and its going current.
  std::vector<uint32_t> busView;
};
inline constexpr uint32_t kMaxBusValues = 1024;
inline constexpr uint32_t kNoBusValue = 0xFFFFFFFFu;

// Levels of a metered bus since the previous readMeters() (linear; mean square over the frames).
struct BusLevel {
  uint8_t channels = 0;  // 0: not metered / no such bus
  float peak[2] = {0.0f, 0.0f};
  float meanSquare[2] = {0.0f, 0.0f};
  // SW.B4: blocks since the bus was made in which channel 0 or 1 held a NaN / ±inf (or squares beyond float range: a
  // blown-up signal). Never reset by a read: a reader compares it with what it saw before.
  uint32_t nonFinite = 0;
};

// One image for one unit, with its bindings (pq/engine/project_compile.h makes them).
struct UnitImage {
  std::unique_ptr<ProgramImage> image;
  std::vector<BusRef> in;   // per io().globalIn slot (kNoBus: reads silence)
  std::vector<BusRef> out;  // per io().globalOut slot (kNoBus: not routed, the write is skipped); must cover every
                            // channel of every bus the unit produces exactly once
  VoiceSlots voiceSlots;
  std::vector<std::pair<uint32_t, uint32_t>> paramLinks;  // (io().params slot, project param index)
  // VS.49: what the image was made of; read by publish() only, and only when a param that the unit's image before this one has too
  // is linked to another project param now. Its value is another one then, not one that has moved: the ramps and the smoothed
  // gains that follow it start there (state_transfer.h statesFollowing), the crossfade alone goes from the old one to the new. Null: they go on.
  std::shared_ptr<const graph::Schedule> schedule;
  uint64_t key = 0;         // compile-cache key (graph::unitHash), informational
  // Owners of resources the image points into (T2.6-fix4: its tuning tables), released with the image: when the
  // program frees a retired image (collect(), off the audio thread) or at its destruction.
  std::vector<std::shared_ptr<const void>> keepAlive;
  // T3.17-fix2 (idle units, see "Idle units" above): ≥ 1 when the image's outputs are exactly zero while every bus it
  // reads is silent and no voice sounds, and its state then only settles (smoothed gains); the number of such
  // blocks with unchanged params after which its state no longer changes either. 0: never skipped.
  uint32_t idleAfterBlocks = 0;
  // BR.C: the analysis taps (signal_tap) its image writes, alive while it is (keepAlive): while the unit is skipped as
  // idle they get its silence, a block of zeros per block, so the visualisers fall at once (bug 2026-11-19_19-55-51:
  // they froze for their no-data hold, 150 ms, each time a note's voice ended).
  std::vector<TapRing*> signalTaps;
};

struct ProjectConfig {
  double sampleRate = 48000.0;     // every image's io().sampleRate
  uint32_t maxBlockFrames = 1024;  // every image's io().maxBlockFrames
  uint32_t numOut = 2;             // device channels (≤ kMaxChannels)
  uint32_t maxPendingPerUnit = 4;  // packets published but not yet current, per unit (rounded up to a power of two)
  float silenceDb = -90.0f;        // SwapMode::Auto: unit outputs at or below this are silent
  // BR22.F: the engine's tap activity (pq/core/tap_activity.h; outlives the program). Null: none.
  const TapActivity* views = nullptr;
  BlockHook hook;                  // per image block, before any unit: transport + project params
  // RT.2: per image block, after every unit ran (the recorder's internal sources read the buses then). RT-safe.
  struct AfterUnits {
    void (*fn)(void* user, int64_t sampleTime, uint32_t frames) noexcept = nullptr;
    void* user = nullptr;
  } afterUnits;
  uint32_t numProjectParams = 0;
  std::vector<EventSource> eventSources;  // indexed by UnitLayout::eventSlot
  uint32_t eventCapacity = 1024;          // note events per unit per image block
  bool idleUnits = true;                  // skip idle units ("Idle units"; false: run every unit, for measurements)
  // T5.4: the clip players' audio (Timeline's ClipPlayer: channels and per-slot activity, fixed addresses for the
  // program's life), passed to every image as ProcessContext::clipIn. A unit whose clip slots have no audio in a block
  // counts as quiet (idle units) like one whose input buses are silent.
  const float* const* clipIn = nullptr;
  const uint8_t* clipActive = nullptr;
  uint32_t numClipSlots = 0;
  // MT.6 (review M3): the clip slots render in the graph instead of inside the block hook — a slot whose only reader
  // waits for no other task at the start of that unit's task, any other in a task of its own with edges to its
  // readers; the hook's clip player only records the block (ClipPlayer deferred mode). `slot` renders slot k on the
  // task's thread (worker < the pool's threads), `rest` renders, serially in the preamble after the hook, every slot
  // the graph does not render (hasTask[k] == 0 or k ≥ n), `finish` ends the block
  // in the postamble; `threads` (non-RT, the audio thread not running) tells the renderer how many threads may run
  // slot tasks at once. Null `slot`: no clip tasks (the hook renders the clips).
  struct ClipTasks {
    void (*slot)(void* user, uint32_t slot, uint32_t worker) noexcept = nullptr;   // RT-safe, any thread
    void (*rest)(void* user, const uint8_t* hasTask, uint32_t n) noexcept = nullptr;  // RT-safe, serial
    void (*finish)(void* user) noexcept = nullptr;                                 // RT-safe, serial
    void (*threads)(void* user, uint32_t threads) = nullptr;                       // non-RT
    void* user = nullptr;
  } clipTasks;
  // MT.6 (review M4, Q318): the event sources read and write only what belongs to their slot (the engine's onSlot:
  // per-slot auditions, live notes, note-stage chains), so each voice unit gathers its events at the start of its own
  // task (units whose sources share a `user` are ordered by run order) and there is no events task. False: one
  // events task gathers every unit's events in run order before the voice units (any EventSource).
  bool slotEvents = false;
  // AF.2: a waking unit's notes start again: the notes that sound now at event slot `slot` end and begin anew in the
  // hook's next run (Timeline::restartNotes). RT-safe, called right before the hook. Null: a woken voice unit plays from
  // its next note on.
  struct RestartNotes {
    void (*fn)(void* user, uint32_t slot) noexcept = nullptr;
    void* user = nullptr;
  } restartNotes;
  // AF.2: how many frames clip slot `slot` can still play without the disk (ClipPlayer::framesAhead). RT-safe, called
  // serially before the hook, for sleeping units only. Null: a sleeping unit's stream is not watched.
  struct ClipAhead {
    int64_t (*fn)(void* user, uint32_t slot) noexcept = nullptr;
    void* user = nullptr;
  } clipAhead;
  // MT.1 (MT.0 §5): a block runs on the worker pool (setWorkers) only while the measured work of its graph is at least
  // this (µs) and its critical path at most 60 % of it, or the work outside that path at least this (0: whenever a pool is set and the graph has more than one task
  // — tests). Tunable. MT.1b: the estimate is only the gate; a block that passes it runs a trial of kTrialBlocks on the
  // pool, and the graph stays serial (for kLossBlocks, doubling up to kLossBlocksMax) when its measured wall time there
  // is not at least 10 % below the serial path's (pq/engine/parallel_gate.h). MT.5: while the test builds' parallel
  // default is installed (pq/core/parallel_test.h), a program made with this default runs every block on a chaos pool
  // of its own (threshold 0) until setWorkers is called.
  static constexpr uint32_t kDefaultParallelMinMicros = 50;
  uint32_t parallelMinMicros = kDefaultParallelMinMicros;
  // PX.3 (X1, Q?-PX.0-a): on a device pool (setWorkers(…, deadline = true)) the gate also needs the serial path's load
  // to near the deadline: the EWMA of the serial graph's wall time at least parallelLoadPercent of the block's
  // real-time period to go parallel, and once on the pool the measured task costs at least parallelReleasePercent
  // (hysteresis) to stay (ParallelGate::loaded). The session scenario's serial block is ≈ 6 % of its period: the pool's
  // wake-ups cost it +80 % audio CPU for headroom it did not need. 0: no load condition. Offline pools keep the
  // wall-time rule alone (a render has no deadline, only throughput).
  static constexpr uint32_t kDefaultParallelLoadPercent = 40, kDefaultParallelReleasePercent = 25;
  uint32_t parallelLoadPercent = kDefaultParallelLoadPercent;
  uint32_t parallelReleasePercent = kDefaultParallelReleasePercent;  // (clamped to parallelLoadPercent)
};

struct UnitStats {
  uint64_t swaps = 0, instantSwaps = 0, crossfades = 0;
  uint64_t fadeBlocks = 0;      // image blocks in which this unit ran two images
  uint64_t transferBytes = 0;   // last swap
  uint64_t sequence = 0;        // the current image's publish sequence (1, 2, …)
  uint64_t idleBlocks = 0;      // image blocks skipped as an idle unit (T3.17-fix2)
  uint64_t resets = 0;          // MX.19: state resets taken
  uint32_t resetEntries = 0;    // MX.19: the last one's layout entries reset
  uint64_t resetBytes = 0;      // MX.19: … and the bytes it wrote
  uint64_t downstreamResets = 0;  // MX.19: resets that also reset the downstream keys (the output was non-finite)
};

struct ProjectStats {
  uint64_t blocks = 0;          // image blocks
  uint64_t fadeBlocks = 0;      // image blocks in which any unit faded
  uint32_t maxFadingUnits = 0;  // the most units fading in one block
  uint64_t topologySwitches = 0;
  uint64_t topologyWaitBlocks = 0;  // image blocks a pending topology waited for fades / queued packets
  uint64_t zombieRuns = 0;          // unit runs of removed units after a switch
  // T6.2 / M6 review M2, L10: delay lines that grew and copied their history, the floats copied (all, and the most in
  // one image block), and notes an event delay could not hold.
  uint64_t lineCopies = 0;
  uint64_t lineCopyFloats = 0;
  uint64_t lineCopyBlockMax = 0;
  uint64_t eventDelayDrops = 0;
  uint64_t parallelBlocks = 0;  // MT.1: image blocks whose graph ran on the worker pool
  uint64_t parallelLosses = 0;  // MT.1b: trials on the pool that were not faster than the serial path (then serial)
  // MT.5 (ParallelGate::Stats): trials judged, blocks on the pool over the overrun bound, back-offs to the serial path
  // they caused, fresh serial samples taken (graph / topology changes, the re-trial period, a trial with no reference).
  uint64_t parallelTrials = 0;
  uint64_t parallelLate = 0;
  uint64_t parallelBackoffs = 0;
  uint64_t parallelRetrials = 0;
  // AF.0: the graph's measured task costs (its units, clips and events) per frame, whatever the blocks' lengths: TSC
  // ticks, as of the last sum (every kRankEvery blocks; AF.1: with and without a pool; 0: none yet).
  double graphTicksPerFrame = 0.0;
};

inline constexpr uint32_t kNoUnit = 0xFFFFFFFFu;

// One unit of a new topology (publishTopology).
struct TopologyUnit {
  uint32_t from = kNoUnit;  // the unit of the current layout this one continues, or kNoUnit: a new unit
  bool hasImage = false;    // a new image (required for a new unit), made current at the switch
  UnitImage image;
  SwapPolicy policy;
};

struct TopologyInfo {
  uint64_t sequence = 0;            // 1 for the first topology change, then 2, …
  uint32_t newUnits = 0, continued = 0, newImages = 0, zombies = 0;
  uint32_t reusedBuses = 0, newBuses = 0;
  bool zombiesDropped = false;      // no order kept the removed units feeding their readers (see above)
};

// AF.2 (see "Understudies").
enum class SleepPhase : uint8_t {
  Live,           // the live side alone (the understudy, if there is one, costs nothing)
  Listening,      // both run, the live side is heard, they are compared
  FallingAsleep,  // both run, fading to the understudy
  Asleep,         // the understudy alone
  Hidden,         // both run, the understudy is heard: the live side warms up
  Waking,         // both run, fading to the live side
};
enum class SleepWant : uint8_t {
  Live,          // be live, or wake calmly: the fade waits until both sides agree
  Urgent,        // wake now: kSleepWarmSeconds hidden, then a fade
  Sleep,         // fall asleep once both sides agreed while they sounded
  SleepUnheard,  // fall asleep unmeasured: nothing of the unit is heard (a muted track)
};
struct SleepInfo {
  bool understudy = false;
  SleepPhase phase = SleepPhase::Live;
  bool cleared = false;           // Asleep: clearSleeper has run, the unit can wake
  uint32_t windows = 0;           // measured in this phase (kSleepWindowSeconds each) ...
  uint32_t agreed = 0;            // ... of them the last in a row that agree ...
  uint32_t sounded = 0;           // ... and sound
  float differenceDb = 0.0f;      // the last window that sounded: the difference's level against the louder side's
  bool starved = false;           // its render's stream ran short: it wakes by itself, urgently
  bool evicted = false;           // a topology took a bus from it: it went live and never sleeps again (drop it)
};
inline constexpr double kSleepWindowSeconds = 0.05;
inline constexpr double kSleepAgreePower = 1e-6;       // -60 dB
inline constexpr double kSleepFloorPower = 1e-11;      // -110 dBFS: a difference this small agrees whatever the level
inline constexpr double kSleepQuietPower = 1e-8;       // -80 dBFS: below, a window says nothing about a sound
inline constexpr uint32_t kSleepSoundingWindows = 10;  // before falling asleep
inline constexpr uint32_t kSleepCalmWindows = 2;       // before a calm wake, at least (silence agrees too)
inline constexpr double kSleepFadeSeconds = 0.02;
inline constexpr double kSleepWarmSeconds = 0.05;
inline constexpr double kSleepUrgentSeconds = 0.3;
inline constexpr double kSleepAheadSeconds = 0.75;     // an urgent wake takes 0.35 s; a full ring holds 1 s at 192 kHz
inline constexpr double kSleepDrySeconds = 0.1;
inline constexpr double kSleepKeySeconds = 0.005;      // a key played while it wakes

struct CompensationPlan;  // pq/engine/latency_plan.h

// T6.7: a track input of a unit (see "Track inputs").
struct UnitInput {
  uint32_t slot = 0;     // RT.2: the input slot its track reads (trackInput's constant)
  uint16_t first = 0;
  uint8_t channels = 0;  // 0: none, 1: mono (both channels of the slot), 2: stereo
  friend bool operator==(const UnitInput&, const UnitInput&) = default;
};
inline constexpr uint32_t kMaxUnitInputs = 8;  // RT.2: bindings per unit (more are ignored: silence)

class ProjectProgram {
public:
  // Non-RT. Errors: an invalid layout (no units, a bus without a valid producer, an output bus that does not exist,
  // more device channels than kMaxChannels).
  static Result<std::unique_ptr<ProjectProgram>> create(const ProjectConfig& config, ProjectLayout layout);
  // Non-RT, after the audio thread has stopped calling process(). Frees every image.
  ~ProjectProgram();
  ProjectProgram(const ProjectProgram&) = delete;
  ProjectProgram& operator=(const ProjectProgram&) = delete;

  // Non-RT (any thread; serialised). Hands `image` to unit `unit`, current from a block boundary (the first image of a
  // unit starts instantly). Errors: bad unit, null image, sample rate / block size / voice geometry other than the
  // unit's, bindings that do not match io() (counts, a bus the unit does not produce or a later unit's bus as input,
  // a channel ≥ the bus width, a produced bus channel left unwritten), a param link out of range, a plan error, too
  // many packets pending (ErrorCode::Overflow). Calls collect() first.
  Result<PublishInfo> publish(uint32_t unit, UnitImage image, const SwapPolicy& policy = {});
  // Non-RT (serialised with publish). See "Topology changes". `units` is parallel to layout.units. Errors: an invalid
  // layout (as create()), a `from` out of range or used twice, a continued unit whose `voices` differs, a new unit
  // without an image, an image whose bindings do not match (as publish()), a topology already pending (Overflow).
  Result<TopologyInfo> publishTopology(ProjectLayout layout, std::vector<TopologyUnit> units);
  // Non-RT: a published topology the audio thread has not switched to yet.
  bool topologyPending() const;
  // T6.2 (see "Plugin-delay compensation"). Non-RT (serialised with publish). The plan must be for the last published
  // layout (one entry per unit; buses of it). Errors: a plan of another layout (InvalidArgument), a delay ring above
  // 2^26 frames (InvalidArgument), too many plans pending (Overflow: retry after a block).
  Status setCompensation(const CompensationPlan& plan);
  // T6.7 (see "Track inputs"). Non-RT (serialised with publish). `perUnit` is parallel to the last published layout's
  // units (shorter: the rest get none); each unit's first kMaxUnitInputs bindings with channels > 0 are kept.
  void setUnitInputs(std::span<const std::vector<UnitInput>> perUnit);
  // The plan's total (CompensationPlan::total) of the last setCompensation: how late the output is. Any thread.
  uint32_t outputLatency() const noexcept { return outputLatency_.load(std::memory_order_acquire); }
  // Audio thread (tests): a delay line of the current plan reads unit `unit`'s input bus `bus` (of the topology it runs).
  bool compensating(uint32_t unit, uint32_t bus) const noexcept;
  // Non-RT: publish(unit, …) would not be refused for lack of room (no topology pending, the unit's ring not full).
  // A refused publish destroys the image it was given: wait for this first.
  bool canPublish(uint32_t unit) const;
  // Non-RT: images published to the unit that the audio thread has not taken yet (approximate).
  uint32_t queued(uint32_t unit) const;
  // Non-RT (serialised with publish; M4 review M4): the project param block holds at least `count` params from now on
  // (publish() accepts links below it). The audio thread adopts the larger block at its next block (or at once when an
  // image or a param write needs it), copying the current values over: RT-safe, one memcpy per growth. Blocks are
  // kept until the program is destroyed (doubling growth: at most twice the final size). Errors: none (allocation).
  void reserveProjectParams(uint32_t count);
  uint32_t projectParamCapacity() const;  // non-RT: what reserveProjectParams() guarantees so far
  // RT-safe (audio thread, or while it does not run): takes a block reserveProjectParams() made, if any.
  void adoptProjectParams() noexcept;
  // Non-RT (one reader thread): the levels of buses of the last published layout since the previous call, then a reset
  // request (the audio thread restarts the accumulation at its next block).
  void readMeters(std::span<const uint32_t> buses, std::span<BusLevel> out);
  // AF.1, non-RT (any number of readers): what each unit of the last published layout costs — its task and the clip
  // slots rendered for it (a frozen track's render, streamed or resident) — in % of the real-time period, i.e. of one
  // core: the unit of the CPU meter (audio callback time / wall time), but summed over the threads. EWMA over about 16
  // blocks, published every kRankEvery blocks; the last values while the audio thread does not run. `events`: the events
  // task (0 with slotEvents, where each unit's own holds it). The sum of all is ProjectStats::graphTicksPerFrame.
  struct Costs {
    std::vector<float> units;
    float events = 0.0f;
    uint64_t blocks = 0;  // image blocks run so far: unchanged since the last read = nothing was measured since
  };
  void readCosts(Costs& out) const;
  // Non-RT (any number of readers): Costs::blocks alone, so it moves every kRankEvery image blocks.
  uint64_t blocksRun() const noexcept { return pubBlocks_.load(std::memory_order_relaxed); }
  // Non-RT (SW.B4): only `channels` and `nonFinite` of the same buses, read without the reset request (any number of
  // readers: it changes no accumulation). The rest of each BusLevel stays zero.
  void readNonFinite(std::span<const uint32_t> buses, std::span<BusLevel> out) const;
  // RT-safe (audio thread): after the last process(), no unit was fading, no image or topology was waiting and no
  // voice was live in any running unit. Computed inside process() before the program tells its reclaimer that the
  // audio thread is quiescent (T3.17-fix1, M3 review C1): read after that, the units of the current topology's dead
  // zombie slots may already be freed by a concurrent collect(). False before the first process().
  bool quiet() const noexcept { return quiet_; }
  // Non-RT: frees retired images every reader has passed; returns how many.
  size_t collect();
  size_t imagesAlive() const;   // non-RT
  uint64_t imagesFreed() const;
  // Non-RT: the unit's last published image (its stateLayout() is the next compile's ScheduleOptions::previous).
  const ProgramImage* lastPublished(uint32_t unit) const;
  // MX.19 (see "State reset"). Non-RT (serialised with publish). The keys need not be sorted. Returns the request's
  // sequence (1, 2, … per unit). Errors: no such unit (InvalidArgument); its previous reset not taken yet (Overflow:
  // retry after a block).
  Result<uint64_t> resetState(uint32_t unit, std::span<const uint64_t> keys, std::span<const uint64_t> downstream = {});
  // Non-RT: the sequence of the unit's last reset the audio thread took (0: none yet).
  uint64_t resetsTaken(uint32_t unit) const;

  // AF.2 (see "Understudies"). Non-RT (serialised with publish); `unit` is one of the last published layout.
  // setUnderstudy: the image's bindings name buses of that layout; every bus it writes is the unit's (it need not write
  // them all). Errors: as publish(), one it has already, voices. dropUnderstudy: only while the unit is Live and was
  // asked for nothing else (else Overflow: retry); the image and what it holds are freed.
  Status setUnderstudy(uint32_t unit, UnitImage image);
  Status dropUnderstudy(uint32_t unit);
  // False: no understudy. `calmWindows`: how long both sides must agree in a row before a calm wake is heard; as long as
  // the unit remembers (between two echoes of a delay they agree although the live side still lacks the next one).
  bool askSleep(uint32_t unit, SleepWant want, uint32_t calmWindows = kSleepCalmWindows);
  SleepInfo sleepInfo(uint32_t unit) const;
  // Once Asleep, before it can wake: clears the live side's state (O(its bytes): milliseconds). True: it is cleared.
  bool clearSleeper(uint32_t unit);

  // One device block (any frame count: split into image blocks of maxBlockFrames). RT-safe; run it with FTZ/DAZ.
  void process(const AudioBlock& block) noexcept;
  AudioCallback callback() noexcept { return {&ProjectProgram::onBlock, this}; }

  // Audio thread (or while it is not running). RT-safe. A write through it must be followed by a block (the idle-unit
  // scan sees it: each call counts as a param change, M4 review L1).
  std::span<float> projectParams() noexcept {
    ++paramGen_;
    return {params_, numParams_};
  }
  // AP.1: the same block, read-only (not counted as a change: the note stages read their runtime params from it).
  std::span<const float> projectParamsView() const noexcept { return {params_, numParams_}; }
  // AP.2b: the bus values (ProjectLayout::busValue) as of the end of the previous block. RT-safe.
  std::span<const float> busValuesView() const noexcept { return {busValues_.data(), busValues_.size()}; }
  // PX.8: whether the next block's bus values (cables into note devices' params: the note stages read them once per
  // block, one block late) need it to run as 64-frame sub-blocks (Engine::process): while a value moves (it changed in
  // the last block), while a note stage is busy (`stagesBusy`: it may read a step at any time) and in the block that may
  // switch to a topology with such values. A value that rests while nothing plays costs nothing; its first step is
  // then read at the next whole block: up to 256 instead of 64 frames later (at most 4 ms more at 48 kHz). An arp step
  // that starts in that very block, from rest, keeps the old value for its length. The audio thread, between blocks.
  // RT-safe.
  bool busValuesNeedSubBlocks(bool stagesBusy) noexcept;
  // The unit's current image's param block (a write through it is seen at the next block: the call marks the block
  // as changed).
  std::span<float> params(uint32_t unit) noexcept;
  TransportSnapshot& transport() noexcept { return transport_; }
  // The last block's values (frames floats) of a bus of the topology the audio thread runs.
  const float* bus(uint32_t b, uint16_t channel) const noexcept;
  // RT.2: channel `channel` of the bus that ProjectLayout::busRecord gives record source `source` in the topology the
  // audio thread runs (a mono bus: its channel 0 on both), or null. RT-safe.
  const float* recordSource(uint32_t source, uint16_t channel) const noexcept;
  uint32_t numBuses() const noexcept;  // of the topology the audio thread runs
  // VS.1 (pq/engine/source_taps.h): from the next block on, the buses of these source slots go into their rings; null:
  // nobody looks (one load per block). Non-RT, any thread, while the program runs or not; the set replaced is freed by
  // collect() once the audio thread has passed it. A slot is listed once.
  // VS.52: with SourceTaps::solo the device hears what a chain adds instead of the output bus.
  void setSourceTaps(std::shared_ptr<const SourceTaps> taps);
  const ProgramImage* current(uint32_t unit) const noexcept;
  bool crossfading(uint32_t unit) const noexcept;
  VoiceEngine* voices(uint32_t unit) noexcept;
  const UnitStats& unitStats(uint32_t unit) const noexcept;
  const ProjectStats& stats() const noexcept { return stats_; }
  uint32_t numUnits() const noexcept { return static_cast<uint32_t>(units_.size()); }
  const ProjectLayout& layout() const noexcept { return layout_; }

  // ---- EX.1: bus capture (Engine::renderOffline's BusCapture) ----
  // While a capture list is set, every image block copies channel c of bus `bus` (of the topology the audio thread
  // runs) to dst[c] + captureOffset + the image block's offset in the device block, for c < min(width, the bus's
  // width): one memcpy per captured channel per image block, nothing while the list is empty. A bus index the running
  // topology does not have copies zeros. setCapture: non-RT, while the audio thread does not run process(); the
  // destinations must hold every frame the caller lets process() write; an empty span ends the capture.
  struct CaptureTap {
    uint32_t bus = kNoBus;
    uint16_t width = 0;
    float* const* dst = nullptr;  // width channel pointers
  };
  void setCapture(std::span<const CaptureTap> taps) { capture_.assign(taps.begin(), taps.end()); }
  // RT-safe: where in the destinations the next process() call's first frame goes.
  void setCaptureOffset(uint32_t frame) noexcept { captureAt_ = frame; }

  // MT.1 (see "Parallel units"). Non-RT, while the audio thread does not run process(): the pool the blocks may run
  // on (null: every block on the calling thread). The pool must outlive its use: set null before destroying it.
  // Setting the pool it already has changes nothing (MT.5, review L3: the gate's state is kept). `deadline` (PX.3): the
  // pool serves a real-time device, so the gate asks for the serial load to near the deadline (parallelLoadPercent).
  void setWorkers(AudioWorkers* workers, bool deadline = false);
  AudioWorkers* workers() const noexcept { return workers_; }
  // Audio thread (tests, benches): the last block ran on the pool; the tasks of the graph it runs.
  bool ranParallel() const noexcept { return parallel_; }
  uint32_t numTasks() const noexcept;
  bool clipTasks() const noexcept { return cfg_.clipTasks.slot != nullptr; }  // MT.6: the graph renders the clips

  // The audio thread stops / resumes calling process() (lets collect() free images meanwhile). RT-safe.
  void audioOffline() noexcept { reclaimer_.goOffline(reader_); }
  void audioOnline() noexcept { reclaimer_.goOnline(reader_); }

private:
  struct Packet;
  struct Unit;
  struct BusStore;
  struct Slot;
  struct Topology;
  struct DelayLine;
  struct EventDelay;
  struct Compensation;
  struct Graph;        // MT.1
  struct WorkerLocal;  // MT.1: what each thread of a block has for itself (its ProcessContext, its track inputs)
  struct Reset;        // MX.19
  struct Understudy;   // AF.2 (project_understudy.inl)
  ProjectProgram(const ProjectConfig& config, ProjectLayout layout);
  static void onBlock(void* self, const AudioBlock& b) noexcept { static_cast<ProjectProgram*>(self)->process(b); }
  // RT.2: its slots' input pointers (in the table of the thread that ran it) back to null. RT-safe
  static void clearTrackIn(const Unit& U, std::vector<const float*>& trackIn) noexcept;
  void recordsOf(Topology& t, const ProjectLayout& layout) const;  // RT.2: t.records from layout.busRecord
  static void ownStoresOf(Topology& t);                            // Slot::ownStores
  static void viewsOf(Topology& t, const ProjectLayout& layout);   // VS.1: t.views from layout.busView

  // Non-RT (mutex_ held).
  Result<std::unique_ptr<Packet>> makePacket(const Unit& U, uint32_t unitIndex, const ProjectLayout& layout,
                                             const std::vector<std::shared_ptr<BusStore>>& stores,
                                             const std::vector<float*>& ownChannels, UnitImage ui,
                                             const SwapPolicy& policy, PublishInfo& info);
  std::unique_ptr<Unit> makeUnit(const UnitLayout& cfg);
  void collectLocked();
  bool readsLocked(const Unit& u, const BusStore* bus) const;  // an image of u not retired yet reads the bus (null: yes)
  // MT.1 (mutex_ held): a graph for topology `t` from what every slot may read now (see "Parallel units").
  std::unique_ptr<Graph> makeGraph(const Topology& t, const Compensation* extra = nullptr) const;
  // MT.1 (mutex_ held): every bus in `reads` is one the last published graph lets unit `u` read.
  bool coveredLocked(const Unit& u, std::span<const BusStore* const> reads, std::span<const uint32_t> clips = {}) const;
  Status pushGraphLocked(std::unique_ptr<Graph> g);  // to the audio thread (Overflow: the ring is full)
  // RT.
  void install(Unit& u, const Slot& s, Packet* p, bool instant = false) noexcept;
  void stepUnderstudies(uint32_t frames) noexcept;  // AF.2
  bool installAsleep(Unit& u, const Slot& s, Understudy& us) noexcept;
  void evictUnderstudy(Unit& u) noexcept;
  void resumeLive(Unit& u) noexcept;
  bool runUnderstudy(Unit& u, const Slot& s, Understudy& us, uint32_t frames, int64_t time, WorkerLocal& w) noexcept;
  void maybeSwitchTopology() noexcept;
  void maybeSwitchCompensation() noexcept;                      // T6.2
  void runLine(DelayLine& l, uint32_t target, uint32_t frames) noexcept;
  void pushLine(DelayLine& l, uint32_t frames) noexcept;
  bool copyStep(DelayLine& l, uint32_t frames) noexcept;        // M6 review M2
  static void adoptLine(DelayLine& l, const DelayLine& from) noexcept;
  void delayEvents(Unit& u, EventDelay& d, uint32_t delay, uint32_t frames, int64_t time) noexcept;
  float unitPeak(const Slot& s) const noexcept;
  bool computeQuiet() const noexcept;
  bool runUnit(Unit& u, const Slot& s, uint32_t frames, int64_t time, WorkerLocal& w) noexcept;  // true: a fade
  void takeReset(Unit& u, const Slot& s) noexcept;  // MX.19: the unit's pending reset, if its image may take it now
  // MT.1, RT.
  void adoptGraphs() noexcept;
  void preamble(uint32_t frames, int64_t time) noexcept;  // the serial part before the graph
  void planCopies(uint32_t frames) noexcept;                // the delay lines' history-copy shares (M6 review M2)
  void runTask(uint32_t task, uint32_t worker) noexcept;
  void gatherEvents() noexcept;                             // the events task
  void judgeTrial(uint64_t ticks, uint32_t frames) noexcept;  // MT.1b / MT.5: the graph's wall time of the block
  // AF.0: costs and wall times are TSC ticks per frame, in fixed point (1/256 tick): blocks of 64 and 256 frames and a
  // device buffer's remainder are compared with each other.
  static constexpr uint32_t kCostShift = 8;
  // PX.3: `percent` of the real-time period as such a cost (0 off a deadline pool: no load condition). RT-safe.
  uint64_t loadCost(uint32_t percent) const noexcept {
    return deadline_ ? static_cast<uint64_t>(ticksPerFrame_ * (1u << kCostShift)) * percent / 100 : 0u;
  }
  // ProjectConfig::parallelMinMicros, a block's work, as such a cost at the usual block length. RT-safe.
  uint64_t minCost() const noexcept {
    return static_cast<uint64_t>(static_cast<double>(parallelMinTicks_) * (1u << kCostShift) / std::max(meanFrames_, 1.0f));
  }
  void meter(BusStore& b, uint32_t frames) noexcept;
  void playAdded(const SourceTaps* s, const AudioBlock& block, uint32_t off, uint32_t frames, uint32_t numOut) noexcept;  // VS.52: … after the output
  const SourceTaps* writeSourceTaps(uint32_t frames) noexcept;  // VS.1: the postamble, after afterUnits; what it wrote, or null
  static void onTask(void* self, uint32_t task, uint32_t worker) noexcept {
    static_cast<ProjectProgram*>(self)->runTask(task, worker);
  }

  ProjectConfig cfg_;
  ProjectLayout layout_;                            // last published
  std::vector<std::unique_ptr<Unit>> units_;        // last published layout order
  std::vector<std::vector<float*>> ownChannels_;    // per unit of units_: the bus channels it produces
  std::vector<std::shared_ptr<BusStore>> stores_;   // last published layout's buses
  std::vector<std::pair<uint64_t, std::unique_ptr<Unit>>> zombies_;  // removed units (topology sequence that removed them)
  uint32_t stride_ = 0;
  AlignedBuffer<float> zeros_;                      // one block of zeros, never written
  // The project param block (M4 review M4: grows). params_ / numParams_ are the audio thread's; blocks are owned by
  // paramBlocks_ (non-RT side, mutex_) until destruction; a reserved block waits in pendingParams_.
  struct ParamBlock {
    std::unique_ptr<float[]> data;
    uint32_t size = 0;
  };
  float* params_ = nullptr;
  uint32_t numParams_ = 0;
  std::array<float, kMaxBusValues> busValues_{};  // AP.2b: audio thread writes (end of a block), stages read
  std::vector<std::unique_ptr<ParamBlock>> paramBlocks_;
  std::atomic<ParamBlock*> pendingParams_{nullptr};
  uint32_t reservedParams_ = 0;                     // mutex_
  uint64_t paramGen_ = 0;                           // audio thread: bumped by every possible project param write
  uint64_t blockGen_ = 0;                           // audio thread: paramGen_ + the hook's paramWrites, this block
  uint64_t hookGen_ = 0;                            // audio thread: a hook without a paramWrites counter
  // Non-RT side.
  mutable std::mutex mutex_;
  std::atomic<uint64_t> freed_{0};
  EpochReclaimer reclaimer_{1};
  EpochReclaimer::ReaderId reader_{0};
  std::vector<Topology*> topoInflight_;             // published and not retired (owned), in sequence order
  uint64_t nextTopoSeq_ = 1;
  SpscRing<Topology*> topoRing_{4};
  std::atomic<uint64_t> topoCurrent_{0};            // sequence of the topology the audio thread runs
  std::atomic<uint32_t> meterGen_{0};               // readMeters() requests a restart of the accumulation
  // T6.2: compensation plans (non-RT side: mutex_; the ring hands them over).
  std::vector<Compensation*> compInflight_;         // published and not retired (owned), in sequence order
  Compensation* compLast_ = nullptr;                // the last published (mutex_)
  uint64_t nextCompSeq_ = 1;
  SpscRing<Compensation*> compRing_{8};
  std::atomic<uint64_t> compCurrent_{0};            // sequence of the plan the audio thread runs
  std::atomic<uint32_t> outputLatency_{0};
  // T6.7: the device block's inputs (audio thread) and the offset of the current image block in it.
  const float* const* blockIn_ = nullptr;
  uint32_t blockNumIn_ = 0;
  uint32_t seenArrivals_ = 0;  // BR22.F: ProjectConfig::views
  bool viewArrived_ = false;   // a display began to look since the last block: every unit runs
  uint32_t blockInOff_ = 0;
  uint32_t fadeFrames10ms_ = 1;
  // Audio thread.
  Compensation* comp_ = nullptr;
  Compensation* compPending_ = nullptr;             // popped, waiting for its topology
  Topology* topo_ = nullptr;
  Topology* topoPending_ = nullptr;                 // popped, waiting for fades / queued packets
  uint32_t lastFrames_ = 0;
  // M6 review M2: the history copies of grown delay lines share this budget per image block (MT.1: divided among the
  // lines in the preamble, in plan order, so a line's share does not depend on which thread runs first).
  static constexpr uint64_t kCopyFloatsPerFrame = 1024;
  // MT.1: tasks measure their cost in one block of kMeasureEvery; the graph is ranked every kRankEvery blocks. AF.1: also
  // without a pool (summed and published instead of ranked): two TSC reads per task in a quarter of the blocks.
  static constexpr uint32_t kMeasureEvery = 4;
  static constexpr uint32_t kRankEvery = 16;
  std::atomic<uint32_t> understudies_{0};           // AF.2: how many units have one (0: a block looks no further)
  bool quiet_ = false;                              // computeQuiet() at the end of the last process()
  float silence_ = 0.0f;
  TransportSnapshot transport_;
  // PF.4b: the units' ProcessContext (audio thread): what every unit shares is set once per block (process()), the
  // rest per unit (runUnit), instead of a fresh context per unit.
  ProcessContext unitCtx_;
  // RT.2: the input slots' channel pointers (2 per slot; ProcessContext::trackIn), set per unit while it runs.
  // MT.1: worker 0's table (locals_[0] points at it); every other thread of a block has its own.
  std::vector<const float*> trackIn_;
  // MT.1: the task graphs (non-RT side: mutex_; the ring hands them over; a topology's first graph goes with it).
  std::vector<Graph*> graphInflight_;               // published and not retired (owned), in sequence order
  Graph* graphLast_ = nullptr;                      // the last published (mutex_)
  uint64_t nextGraphSeq_ = 1;
  // MT.6: room for a graph per unit published before the audio thread takes any (a first publish of a unit that reads
  // buses or a clip slot needs a graph that lets it: an initial compile of many audio tracks, offline).
  SpscRing<Graph*> graphRing_;
  std::atomic<uint64_t> graphCurrent_{0};           // sequence of the graph the audio thread runs
  AudioWorkers* workers_ = nullptr;                 // set while the audio thread does not run
  std::vector<std::unique_ptr<WorkerLocal>> locals_;  // per thread of the pool (0: the caller of process())
  // Audio thread.
  Graph* graph_ = nullptr;
  Graph* graphPending_ = nullptr;                   // popped, made for a topology not switched to yet
  bool parallel_ = false;                           // this block runs on the pool
  bool measure_ = false;                            // this block measures its tasks' costs
  bool poolable_ = false;                           // a pool is set and the graph fits it (wall times are measured)
  bool gate_ = false;                               // the cost estimate's verdict (its hysteresis)
  bool deadline_ = false;                           // PX.3: the pool serves a device (the load condition applies)
  bool measureNow_ = false;                         // MT.5 (M5): a load jump: measure the next block's costs
  bool measureDue_ = false;                         // AF.0: kMeasureEvery blocks since the last (or a short one since)
  bool shortBlock_ = false;                         // AF.0: under half the usual length: neither measured nor judged
  float meanFrames_ = 0.0f;                         // the usual block length (EWMA)
  bool measureFresh_ = false;                       // this block's measurement replaces the costs (no EWMA)
  ParallelGate trial_;                              // MT.1b / MT.5: the wall-time verdicts (pq/engine/parallel_gate.h)
  double ticksPerFrame_ = 0;                        // TSC ticks per frame at the sample rate (a block's budget)
  std::unique_ptr<AudioWorkers> ownWorkers_;        // MT.5: the test builds' chaos pool (pq/core/parallel_test.h)
  uint32_t rankIn_ = 0;                             // blocks until the next rank (0: rank this block)
  uint32_t meterGenBlock_ = 0;                      // meterGen_ as of this block's preamble
  uint64_t blockStamp_ = 0;                         // this block (a worker refreshes its context once per block)
  uint32_t blockFrames_ = 0;
  int64_t blockTime_ = 0;
  uint64_t eventsCost_ = 0;                         // the events task's measured cost (as Unit::cost)
  std::atomic<uint64_t> pubEvents_{0}, pubBlocks_{0};  // AF.1: readCosts
  void sumCosts() noexcept;                         // AF.1: gathers the graph's costs and publishes them
  std::vector<uint64_t> clipCost_;                  // MT.6: per clip slot, its task's (numClipSlots)
  void gatherUnitEvents(Unit& U, const Slot& s) noexcept;  // MT.6 (slotEvents): one unit's, in its task
  uint64_t parallelMinTicks_ = 0;                   // ProjectConfig::parallelMinMicros in TSC ticks
  uint32_t fadingNow_ = 0;                          // units that faded this block (atomic_ref while parallel)
  ProjectStats stats_;
  std::atomic<const std::shared_ptr<const SourceTaps>*> sourceTaps_{nullptr};  // VS.1 (owned; retired by reclaimer_)
  AddedStep addedStep_;                             // VS.52 (audio thread)
  bool addedHides_ = false;                         // … the output bus sounds and is not heard: not quiet
  std::vector<CaptureTap> capture_;                 // EX.1 (set while process() does not run)
  uint32_t captureAt_ = 0;
  bool valuesMoved_ = true;                         // audio thread: a bus value changed in the last block (true: none ran)
};

}  // namespace pq::engine
