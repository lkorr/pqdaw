#pragma once

// The engine (T3.17, ARCHITECTURE §3 "Engine"): one object the app drives a project through, on the device and
// offline, by exactly the same code.
//
//   Timeline (T3.16)        transport, note sequencer, automation renderer; its blockHook runs before every unit
//   ProjectProgram (T1.x-arch1 + T3.17)   the per-track units, per-unit hot swap, topology swaps, bus meters
//   param ring              UI → audio project-param writes (a knob, a fader, a mute: no recompile, SPEC §2)
//   audition ring           UI → audio one-off notes on an instrument slot (the piano roll's click preview), and
//                           releaseAuditions() (the press ended), in order
//   live input (T6.4)       MIDI ports and the computer keyboard → notes of the routed slots (live_input.h), drained
//                           at the start of every block, merged into a slot's events after the timeline's and the
//                           auditions'
//   metronome (T6.6)        the click (pq/engine/metronome.h): scheduled from the timeline's runs in the block hook,
//                           mixed after the project's output (see "Per block" 4)
//   recorder (T6.7)         device inputs → capture rings with song time, and the tracks' monitor gates
//                           (pq/engine/recorder.h); run from the block hook
//   idle gate               see below
//   note stages (AP.1)      per slot an optional NoteStageChain (pq/engine/note_stage.h: an arpeggiator, …) between
//                           the slot's merged events and its VoiceEngine; setNoteStages hands one over lock-free
//
// ---- Threads ---------------------------------------------------------------------------------------------------
//   setProgram                       non-RT, before the audio thread runs (or while it is offline)
//   program() publish / publishTopology, timeline() publish*         the compile / UI threads (their own rules)
//   post, setParam, audition, wake   ONE producer thread (the UI thread): wait-free SPSC pushes
//   process, callback                the audio thread (or the offline render loop)
//   audioOffline / audioOnline       the device's owner, while the audio thread does not run process(); audioOnline
//                                    also on the audio thread itself, before its first process() (AU.stream's pre-roll)
// Time: process() keeps its own sample count (time()), so the units and the timeline see one monotonic time base
// across device reopens; a device block's frameTime is not used (T3.17-fix1).
//
// ---- Per block (process) ------------------------------------------------------------------------------------
// 1. Drain the param ring into the project param block and the audition ring into the audition slots; the live
//    input drains its rings (anything arriving counts as activity: it wakes a sleeping engine).
// 2. Idle gate: while asleep the block is silence and nothing runs (no units, no timeline). The engine falls asleep
//    after `sleepAfterMs` of quiet blocks — transport stopped, ProjectProgram::quiet() (no fades, nothing queued, no
//    live voice in any unit, and no tail in progress: every unit's sleepable regions asleep, T1.x-silence, so a
//    delay or reverb tail is never frozen mid-way, M3 review M15a), output peak ≤ −120 dBFS — and wakes on any
//    transport command, param write, audition or wake() (a publish). So a stopped project costs one check per device
//    block (SPEC §7.7's per-region sleep is in every image, pq/engine/image_host.h; this is the whole-engine case).
//    BR22.F: nor while a display ON SCREEN looks at a tap that moves (EngineConfig::views, pq/core/tap_activity.h), or
//    moved within TapActivity::kHoldSeconds: an oscillator that reaches no output is still drawn. A display that begins
//    to look wakes it. Asked only when everything above is quiet.
//    Off with EngineConfig::sleepAfterMs = 0 (offline renders).
// 3. ProjectProgram::process: per image block the hook (Timeline::process: transport, automation → project params,
//    note events), then every unit; an instrument unit's events come from slotSource(k) = the timeline's track k
//    plus the audition notes of slot k plus the live notes routed to slot k (T6.4). The gate also waits while live
//    notes are held or queued. AP.1: a slot with a note stage chain merges those into the chain's input instead and
//    the chain writes the unit's events (the clock: the timeline's runs of the block as ClockSegments, its tempo
//    map, the snapshot's bpm; the project param block); the gate also waits while any chain holds or sounds notes.
// 4. T6.6: the metronome. The engine's block hook runs the timeline's, then (metronome on, or a count-in running, and
//    not rendering offline) queues the clicks of that image block's runs at beat + ProjectProgram::outputLatency().
//    After the program, queued clicks are added into the main pair (outputs 0 / 1), or — when the owner set
//    setClickPair(true) for this device block and it has numOut + 2 channels — written into channels numOut and
//    numOut + 1 (the click pair: zeroed, then the clicks; the app's audio output adds it into the cue pair). Off and
//    idle: one flag per image block, one per device block. The gate stays awake while a count-in runs or clicks wait.
//    Offline renders (renderOffline) never click.
// 5. T6.7: the recorder. Every device block first hands it the block (its input channels); the block hook, after the
//    timeline's, writes the monitor gates (Recorder::monitor: a changed gate counts as a param write for the idle-unit
//    scan) and captures the image block's song runs while the timeline records (Recorder::capture). The tracks'
//    `track.in` reads the device inputs through ProjectProgram (ProjectProgram::setUnitInputs). The gate stays awake
//    while recording (the transport plays).
//
// ---- Offline (SPEC §9.8 "same Program, deterministic") -----------------------------------------------------------
// renderOffline drives process() from a loop at a fixed device block, chunk by chunk into an AudioSink, under
// DenormalGuard and an RtScope per chunk (the same as engine::renderOffline for one image).

#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "pq/core/mpsc_queue.h"
#include "pq/core/result.h"
#include "pq/core/spsc_ring.h"
#include "pq/core/tap_activity.h"
#include "pq/engine/audio_block.h"
#include "pq/engine/audio_workers.h"
#include "pq/engine/live_input.h"
#include "pq/engine/metronome.h"
#include "pq/engine/mts_tables.h"
#include "pq/engine/note_stage.h"
#include "pq/engine/offline_render.h"
#include "pq/engine/project_compile.h"
#include "pq/engine/project_program.h"
#include "pq/engine/recorder.h"
#include "pq/engine/timeline.h"

namespace pq::engine {

struct EngineConfig {
  double sampleRate = 48000.0;
  uint32_t blockFrames = 64;        // the image block (ProjectConfig::maxBlockFrames, TimelineConfig::maxBlockFrames)
  uint32_t numOut = 2;
  uint32_t numProjectParams = 4096; // project param slots (mixer params, automation targets)
  uint32_t maxSlots = 128;          // instrument event slots = timeline tracks
  uint32_t paramRing = 4096;        // param writes in flight (power of two)
  uint32_t auditionRing = 64;
  uint32_t maxAuditions = 32;       // audition notes at once (beyond it: the oldest is released, the new one dropped)
  float sleepAfterMs = 250.0f;      // idle gate (0: never sleep)
  bool idleUnits = true;            // ProjectConfig::idleUnits
  TimelineConfig timeline;          // sampleRate / maxBlockFrames / maxTracks are set from the fields above
  // T6.4: live input. `livePorts` are the producer rings (shared with the app's MIDI service; null: the engine makes
  // its own); live.sampleRate / maxSlots are set from the fields above.
  std::shared_ptr<LivePorts> livePorts;
  LiveInputConfig live;
  // BR22.F: what the taps this engine's images write share (the owner makes them with it). Null: none.
  std::shared_ptr<TapActivity> views;
  // VP.11: the MTS-ESP output the engine's MtsTables write (pq/engine/mts_tables.h; shared with the app's master and
  // every engine its link makes). Null: none (offline renders).
  std::shared_ptr<MtsOutput> mts;
  // MT.1: renderOffline runs the program's task graph on a pool of its own (made at the first render, parked between
  // renders, normal priority): threads 0 = every logical core but AudioWorkers::kReservedCores (MT.5, review L4: an
  // offline render beside a playing device leaves the UI and the compiler room), 1 = the render thread alone. The
  // device's pool is the owner's (setWorkers).
  // MT.5: while the test builds' parallel default is installed (pq/core/parallel_test.h), an engine made with these
  // defaults (threads 0 without a chaos seed; the default threshold) renders on its chaos pool at threshold 0, and its
  // blocks run on a chaos pool of its own while no device pool is set.
  AudioWorkers::Config offlineWorkers{.threads = 0, .realtime = false};
  uint32_t parallelMinMicros = ProjectConfig::kDefaultParallelMinMicros;  // ProjectConfig::parallelMinMicros
  // MT.6: the clip slots as tasks of the graph (ProjectConfig::clipTasks) and each voice unit gathering its own events
  // (ProjectConfig::slotEvents). false: the block hook renders the clips / one events task (measurements, A/B).
  bool clipTasks = true;
  bool slotEvents = true;
};

struct EngineStats {
  uint64_t blocks = 0;          // device blocks
  uint64_t asleepBlocks = 0;    // device blocks answered with silence while asleep
  uint64_t wakes = 0;
  uint64_t paramWrites = 0;
  uint64_t auditions = 0;
  uint64_t auditionOffs = 0;    // audition note-offs sent
  uint64_t panics = 0;          // M6 review L16: panic() requests taken
  uint64_t subBlockSplits = 0;  // PX.8: blocks run as kEngineSubBlockFrames sub-blocks (Timeline::subBlocksAhead)
  uint64_t cuts = 0;            // CP.10: sub-blocks begun where the loop wraps or a lane steps (Timeline::cutAhead)
  uint64_t nonFiniteBlocks = 0; // SW.B3: blocks whose output had a NaN / ±inf sample (written as 0 instead)
};

class Engine {
public:
  // Non-RT. Errors: bad config.
  static Result<std::unique_ptr<Engine>> create(const EngineConfig& config);
  ~Engine();  // non-RT, after the audio thread stopped
  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;

  // ProjectConfig for a ProjectProgram run by this engine (hook, event sources, sizes). For ProjectProgram::create.
  ProjectConfig projectConfig() noexcept;
  // Non-RT, while the audio thread does not call process(): the program to run (built with projectConfig()).
  void setProgram(std::unique_ptr<ProjectProgram> program);
  // MT.1, non-RT, while the audio thread does not call process(): the device's worker pool (ProjectProgram::setWorkers;
  // kept for every later program). Null: blocks run on the audio thread alone (MT.5, test builds: on the engine's
  // chaos pool, EngineConfig::offlineWorkers). The pool must outlive its use.
  void setWorkers(AudioWorkers* workers);
  AudioWorkers* workers() const noexcept { return workers_; }
  ProjectProgram* program() noexcept { return program_.get(); }
  Timeline& timeline() noexcept { return *timeline_; }
  const Timeline& timeline() const noexcept { return *timeline_; }
  const EngineConfig& config() const noexcept { return cfg_; }
  // T6.4: the live input (publish its routes, set its latency, read its record tap on the UI thread; see live_input.h).
  LiveInput& liveInput() noexcept { return *live_; }
  // VP.11: the MTS-ESP tables (publish / collect on the UI thread; processed in the block hook; mts_tables.h).
  MtsTables& mtsTables() noexcept { return *mts_; }
  // T6.6: the metronome (its settings from any thread; see metronome.h).
  Metronome& metronome() noexcept { return *metronome_; }
  // T6.6, audio thread (the device's owner, before each device block it runs through the engine): channels numOut,
  // numOut + 1 of the blocks are the click pair (the cue output) instead of nothing. RT-safe.
  void setClickPair(bool on) noexcept { clickPair_ = on; }
  // T6.7: the recorder (capture sets, monitor images and latencies from the UI thread; its segments from the consumer
  // thread; see recorder.h).
  Recorder& recorder() noexcept { return *recorder_; }

  // ---- UI thread (one producer) ----
  // The pushes are wait-free SPSC; each then calls wake() (and so the wake hook, which may take a lock): UI thread.
  bool post(const TransportCommand& c) noexcept;            // transport (wakes the engine)
  bool setParam(uint32_t index, float value) noexcept;      // project param write
  // MD.5: several writes that land in ONE audio block (all of them or — the ring full — none): a cable's scale and
  // offset on a polarity flip, which one at a time could straddle a block (a jump of up to the depth for that block).
  struct ParamWrite {
    uint32_t index;
    float value;
  };
  bool setParams(std::span<const ParamWrite> writes) noexcept;
  // M4 review M4: the param ring holds at least `capacity` writes from now on (a larger ring is chained behind the
  // current one: the audio thread drains the old ring first, so the writes stay in order). Allocates. The program's
  // param block itself grows with ProjectProgram::reserveProjectParams (any non-RT thread).
  void growParamRing(uint32_t capacity);
  uint32_t paramRingCapacity() const noexcept;
  // A note on instrument slot `slot` for durationFrames frames (velocity 0..127).
  // DR.1: `key` is the note's NoteEvent::key (voice.key: a drum pad's key; −1: unknown).
  // BR.AP: `direct` — the note goes to the slot's instrument past its note stages (a drum pad's click is the pad's own
  // key, not a note for the Drum Sequencer or an arpeggiator in front of the kit); otherwise it enters the stages as a
  // drawn note does (the piano roll's preview: what the clip would play).
  bool audition(uint32_t slot, float hz, float velocity, uint32_t durationFrames, int16_t key = -1, bool direct = false) noexcept;
  // AU.voices: every audition requested so far is released now (the piano roll's pointer let go), or at its own end
  // when that comes first; a note always sounds for kAuditionMinMs at least (a click is still heard). In order with
  // audition(): one requested before this call is released by it.
  bool releaseAuditions() noexcept;
  // M6 review L16 (transport.panic): at the next block every slot gets an AllNotesOff (its voices release), every held
  // live note is released and every live source's pitch bend and sustain pedal are reset (LiveInput::requestPanic), and
  // the auditions end. Wakes the engine.
  void panic() noexcept;
  static constexpr double kAuditionMinMs = 50.0;
  // After a publish (and inside post / setParam / audition). Calls the wake hook, if any: never call it from the
  // audio thread.
  void wake() noexcept {
    wake_.fetch_add(1, std::memory_order_release);
    if (auto fn = wakeHook_.load(std::memory_order_acquire)) fn(wakeUser_.load(std::memory_order_relaxed));
    if (auto fn = wakeListener_.load(std::memory_order_acquire)) fn(wakeListenerUser_.load(std::memory_order_relaxed));
  }
  // Non-RT: called on the producer's thread by every wake() (T3.17: the audio output restarts an idle device).
  // fn must be thread-safe and return quickly; null removes it.
  void setWakeHook(void (*fn)(void*), void* user) noexcept {
    wakeUser_.store(user, std::memory_order_relaxed);
    wakeHook_.store(fn, std::memory_order_release);
  }
  // KB.3: a second hook every wake() calls after the wake hook, on the same thread: the app's signal displays (meters,
  // cable glow, faces) re-arm their polls, which stop while the engine sleeps. Same contract as setWakeHook.
  void setWakeListener(void (*fn)(void*), void* user) noexcept {
    wakeListenerUser_.store(user, std::memory_order_relaxed);
    wakeListener_.store(fn, std::memory_order_release);
  }
  bool asleep() const noexcept { return asleep_.load(std::memory_order_relaxed); }
  uint64_t droppedParams() const noexcept { return droppedParams_.load(std::memory_order_relaxed); }  // ring full
  // Non-RT: frees retired timeline images and program packets (AP.1: and replaced note stage chains).
  void collect();

  // AP.1 (note_stage.h "Handover"), one non-RT publisher thread (the UI / compile thread): slot `slot`'s note stage
  // chain from its next block on; null or an empty chain removes it. A chain published before the audio thread took
  // the previous one replaces it (that one is freed here). The audio thread takes it at the slot's next block start:
  // the old chain's generated notes end at frame 0, its key-held source notes go on into the new chain (or to the
  // voices), and the old chain waits for collect(). Build the chain with the unit's event capacity
  // (ProjectConfig::eventCapacity). False for a slot ≥ maxSlots.
  bool setNoteStages(uint32_t slot, std::unique_ptr<NoteStageChain> chain);
  // AP.7 (tests, diagnostics): every event slot `slot` hands its VoiceEngine (after its note stages) is appended to
  // `probe` — engine time, song sample (−1: stopped), the event — up to the capacity reserved in probe->entries (beyond:
  // counted in `dropped`, never allocated). Null removes it. Non-RT: set while the audio thread does not run (offline
  // renders); the probe outlives its use.
  struct EventProbe {
    struct Entry {
      int64_t time = 0;
      SampleTime song = -1;
      NoteEvent e;
    };
    std::vector<Entry> entries;  // reserve() the capacity
    uint64_t dropped = 0;
  };
  void setEventProbe(uint32_t slot, EventProbe* probe);

  // ---- Audio thread ----
  // One engine block (any frame count up to the config's blockFrames). PX.8: a block larger than
  // kEngineSubBlockFrames in which the timeline foresees a change that one value per block would make coarser
  // (Timeline::subBlocksAhead), or before which a cable into a note device's param moves or may be read by a busy stage
  // (ProjectProgram::busValuesNeedSubBlocks), runs as consecutive sub-blocks of kEngineSubBlockFrames
  // (the last one shorter), each exactly as a device calling with that block would run it. CP.10: a block of any size is cut
  // where the loop wraps and where a lane steps (Timeline::cutAhead), so that the step is heard on its own frame and all laps
  // of a loop are alike; the block goes on in kEngineSubBlockFrames from there. A step less than kCutApart frames after a cut
  // waits for that frame. RT-safe.
  void process(const AudioBlock& block) noexcept;  // RT-safe
  AudioCallback callback() noexcept { return {&Engine::onBlock, this}; }
  const EngineStats& stats() const noexcept { return stats_; }
  // SW.B4: EngineStats::nonFiniteBlocks for any thread (the app's status line polls it). RT-safe.
  uint64_t nonFiniteBlocks() const noexcept { return nonFinitePub_.load(std::memory_order_relaxed); }
  // The device stopped calling process() (lets collect() free while nothing runs; sounding auditions end with the
  // next block: T3.17-fix1) / starts calling it again. Called by the device's owner while the audio thread does not
  // run process(); AU.stream: audioOnline may also come from the audio thread itself just before its first process()
  // (AudioOutput's cold-start pre-roll keeps the engine offline until the driver has settled). RT-safe.
  void audioOffline() noexcept;
  void audioOnline() noexcept;
  // Any thread: audioOffline() was the last of the two calls (the owner stopped the device and nothing runs
  // process() now). False for an engine whose owner never called either (tests and offline renders drive process()
  // themselves). The compile path uses it to stop waiting for an audio thread that is not there (T3.17-fix1, L11).
  bool audioStopped() const noexcept { return audio_.load(std::memory_order_acquire) == kAudioStopped; }
  // Audio thread (or after it): the engine time of the next block. Monotonic: process() ignores the device's
  // AudioBlock::frameTime (a reopened device restarts it at 0) and counts the frames it was given.
  int64_t time() const noexcept { return nextTime_; }

  // ---- Offline ----
  // Renders `frames` frames at device blocks of `blockFrames` (a multiple of the image block is cheapest) into
  // `sink`, numOut channels. Must not run concurrently with a device. Not RT-safe as a whole (the sink does I/O).
  // EX.1: `capture` (optional) also writes the listed buses of the program's layout to their sinks, chunk by chunk
  // (ProjectProgram::setCapture: one memcpy per captured channel per image block into chunk buffers preallocated
  // here; the sinks are written between chunks, outside the RtScope). Errors as without, plus a bus the layout does
  // not have, a null sink, buses / sinks of different counts.
  Result<RenderStats> renderOffline(uint64_t frames, AudioSink& sink, uint32_t blockFrames = 0,
                                    uint32_t chunkFrames = 8192, const BusCapture* capture = nullptr);
  // MT.5 (review L3), non-RT, nestable: a run of renderOffline calls (ProjectLink::settleOffline's 10 ms chunks) puts
  // the program on the offline pool once, not twice per call (each switch resets the program's rank and trial).
  void beginOffline();
  void endOffline();
  // TB.2 (project tabs), non-RT: runs the engine into nothing until it sleeps (voices released, tails over), for at most
  // `maxSeconds` of audio or until `stop` is set (looked at once per block). For an engine its device was taken from in
  // the middle of a tail: left as it is, it would play the rest of the tail when it is driven again. The transport
  // should be stopped. Counts as the audio thread: nothing else runs process() meanwhile, and it goes online for the run
  // and offline after it. Returns whether it sleeps.
  bool settle(double maxSeconds, const std::atomic<bool>* stop = nullptr);
  // VP.13a (review M13): called on the render thread between renderOffline's chunks (outside the RtScope, after
  // collect): the offline link pumps its plugin pool there. Null: none. Set while no render runs.
  // `nextFrame`: the engine time the next chunk starts at.
  void setOfflineBetween(void (*fn)(void* user, int64_t nextFrame), void* user) noexcept {
    offlineBetween_ = fn;
    offlineBetweenUser_ = user;
  }

private:
  struct Audition {
    uint32_t slot, id;
    float hz, velocity;
    int64_t offTime;  // engine sample time of the note-off
    bool started;
    int64_t onTime;   // engine sample time of the note-on (AU.voices: the earliest release is kAuditionMinMs after it)
    bool ended;       // MT.6: its note-off went out (its slot's task); removed after the block, in order
    int16_t key = -1; // DR.1: NoteEvent::key of its note-on
    bool direct = false;  // BR.AP: past the slot's note stages (audition())
  };
  static constexpr uint32_t kReleaseAuditions = 0xFFFFFFFFu;  // AuditionRequest::slot of a releaseAuditions()
  struct AuditionRequest {
    uint32_t slot;
    float hz, velocity;
    uint32_t frames;
    int16_t key = -1;
    bool direct = false;
  };
  struct SlotSource {
    Engine* engine;
    uint32_t slot;
  };
  // AP.1: a slot's note stages. `next`: published, not taken yet (UI ↔ audio, exchange); `cur`: the audio thread's.
  struct SlotStages {
    std::atomic<NoteStageChain*> next{nullptr};
    NoteStageChain* cur = nullptr;
  };
  explicit Engine(const EngineConfig& config);
  static void onBlock(void* self, const AudioBlock& b) noexcept { static_cast<Engine*>(self)->process(b); }
  struct CaptureRun;  // EX.1: renderOffline's bus capture
  static void onCaptureBlock(void* self, const AudioBlock& b) noexcept;  // RT-safe
  static void onSlot(void* slot, int64_t sampleTime, uint32_t frames, EventBuffer& out) noexcept;
  // MT.6: the timeline's clip slots as tasks of the program's graph (ProjectConfig::clipTasks).
  static void onClipSlot(void* self, uint32_t slot, uint32_t worker) noexcept;
  static void onClipRest(void* self, const uint8_t* hasTask, uint32_t n) noexcept;
  static void onClipFinish(void* self) noexcept;
  static void onClipThreads(void* self, uint32_t threads);
  void probe(EventProbe& p, const EventList& l, int64_t sampleTime) noexcept;  // AP.7
  void runStages(NoteStageChain& chain, uint32_t slot, int64_t sampleTime, uint32_t frames, EventBuffer& out) noexcept;  // AP.1
  static void onAfterUnits(void* self, int64_t sampleTime, uint32_t frames) noexcept;            // RT.2
  static const float* readSource(void* self, uint32_t source, uint16_t channel) noexcept;        // RT.2
  static void onHook(void* self, int64_t sampleTime, uint32_t frames, TransportSnapshot& transport,
                     std::span<float> params) noexcept;  // T6.6: the timeline's hook, then the metronome
  void mixClicks(const AudioBlock& block) noexcept;     // T6.6
  void processBlock(const AudioBlock& block) noexcept;  // PX.8: process() for one (sub-)block. RT-safe.

  EngineConfig cfg_;
  std::unique_ptr<Timeline> timeline_;
  std::unique_ptr<ProjectProgram> program_;
  std::unique_ptr<LiveInput> live_;  // T6.4
  std::unique_ptr<MtsTables> mts_;   // VP.11
  std::unique_ptr<Metronome> metronome_;  // T6.6
  std::unique_ptr<Recorder> recorder_;    // T6.7
  AudioWorkers* workers_ = nullptr;       // MT.1: the device's pool (the owner's)
  std::unique_ptr<AudioWorkers> offlineWorkers_;  // MT.1: renderOffline's (made at the first render)
  std::unique_ptr<AudioWorkers> testWorkers_;     // MT.5: the test builds' device stand-in (pq/core/parallel_test.h)
  uint32_t offlineDepth_ = 0;                     // MT.5: beginOffline nesting
  uint64_t hookWrites_ = 0;               // T6.7: the hook's param-write counter (the timeline's + monitor writes)
  uint64_t monitorWrites_ = 0;
  BlockHook timelineHook_{};              // T6.6: the timeline's own hook (onHook calls it)
  bool clickPair_ = false;                // T6.6: audio thread
  bool offline_ = false;                  // T6.6: renderOffline is running (no clicks)
  CaptureRun* capture_ = nullptr;         // EX.1: renderOffline's bus capture (while it runs)
  void (*offlineBetween_)(void*, int64_t) = nullptr;  // VP.13a: setOfflineBetween
  void* offlineBetweenUser_ = nullptr;
  // Param writes (UI → audio). M4: a chain of rings; the producer pushes to the newest, the audio thread drains each
  // ring before following its `next`. collect() frees the rings the audio thread has left.
  struct ParamRing {
    explicit ParamRing(uint32_t capacity) : ring(capacity) {}
    SpscRing<ParamWrite> ring;
    std::atomic<ParamRing*> next{nullptr};
  };
  std::vector<std::unique_ptr<ParamRing>> paramRings_;  // UI thread (oldest first)
  ParamRing* paramProducer_ = nullptr;                  // UI thread
  ParamRing* paramConsumer_ = nullptr;                  // audio thread
  std::atomic<ParamRing*> paramConsumed_{nullptr};      // the ring the audio thread reads (for collect)
  SpscRing<AuditionRequest> auditionIn_;
  std::vector<SlotSource> slots_;
  std::unique_ptr<SlotStages[]> stages_;              // AP.1: per slot
  std::unique_ptr<std::atomic<EventProbe*>[]> probes_;  // AP.7: per slot (tests)
  // AP.1: audio threads → collect(). MT.6: the slots' event gathering runs in the units' tasks, so several threads push
  // (MPSC); retireHeld_ counts the chains in it plus the room a slot reserved before taking a new chain (2).
  MpscQueue<NoteStageChain*> retiredStages_;
  std::atomic<uint32_t> retireHeld_{0};
  bool stagesBusy_ = false;  // AP.1: a chain held / sounded notes this block (MT.6: set by any task, relaxed atomic_ref)
  std::atomic<uint32_t> wake_{0};
  std::atomic<void (*)(void*)> wakeHook_{nullptr};
  std::atomic<void*> wakeUser_{nullptr};
  std::atomic<void (*)(void*)> wakeListener_{nullptr};  // KB.3
  std::atomic<void*> wakeListenerUser_{nullptr};
  std::atomic<bool> asleep_{false};
  std::atomic<uint64_t> droppedParams_{0};
  static constexpr uint8_t kAudioUnknown = 0, kAudioRunning = 1, kAudioStopped = 2;
  std::atomic<uint8_t> audio_{kAudioUnknown};
  // Audio thread.
  std::vector<Audition> auditions_;  // capacity maxAuditions
  uint32_t numAuditions_ = 0;
  uint32_t nextAuditionId_ = 0;
  uint32_t seenWake_ = 0;
  std::atomic<uint32_t> panicReq_{0};  // L16: requests (UI) / the one taken (audio thread)
  uint32_t panicSeen_ = 0;
  bool panicNow_ = false;              // this block sends AllNotesOff to every slot
  uint64_t quietFrames_ = 0;
  uint64_t sleepFrames_ = 0;
  uint32_t seenViews_ = 0;       // BR22.F: arrivals seen
  uint64_t viewStill_ = 0;       // frames since a looked-at tap moved, an arrival or the last block that was not quiet
  int64_t nextTime_ = 0;  // engine time of the next block (its own count of frames: monotonic)
  EngineStats stats_;
  std::atomic<uint64_t> nonFinitePub_{0};  // SW.B4: stats_.nonFiniteBlocks, published (audio thread writes)
};

}  // namespace pq::engine
