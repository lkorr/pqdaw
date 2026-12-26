#pragma once

// The playback link (T3.17): document snapshots → engine, and the engine → views (transport, playhead, meters).
//
// ---- What a document change does (doc::ChangeSet, T3.4) -----------------------------------------------------------
//   Param        (volume, pan, mute, solo, sends, tuning params) the param values of the whole snapshot are
//                recomputed (doc::lowerParams, O(tracks): solo changes other tracks' gates) and only the changed ones
//                are written to the engine's project param block (Engine::setParam, a wait-free SPSC push). No
//                compile. A tuning param (generator, period, stretch, reference, EDO equave) reaches the tuning
//                nodes of the tracks that follow it the same way (T2.6-fix1), so every note following it (Degree
//                notes, Ratio notes on them, reference-relative Ratio / Cents notes: T2.6-fix3), held ones too, moves
//                at the next block; only tracks whose notes keep static pitches in that tuning are lowered again,
//                and republished only if one of them changed (held notes then retuned by Pitch events, not cut).
//   Sequence     the note sequences of the touched tracks are lowered again (a per-track cache keyed by the
//                track's snapshot node and the definitions its clips resolve in: sequenceKey; T7.16b: inside a
//                touched track only the clips whose node / definition changed are lowered, the others keep their
//                descriptions), the SequenceImage is rebuilt and published at
//                once (Timeline::publishSequence): a moved note or a velocity change plays from the next block,
//                with no compile.
//   Automation   the AutomationImage is rebuilt and published (targets = project param slots).
//   Timeline     the TempoImage is published (the loop reaches the transport through TransportPort::setLoop). T7.16b:
//                clips whose lowering reads the tempo map (curves: a Hz vibrato's period in ticks, the 1 ms
//                thinning) are keyed on the timeline node, so a tempo / signature change lowers those clips again.
//   Structural   a debounced (≈ 50 ms, SPEC §7.5) compile on the compile worker thread: doc::lower → the tracks
//                whose generated patch text changed → ProjectCompiler::update (only those tracks' units, hot swap
//                per unit, T1.9) or, when the partition / buses changed (a track added, removed or re-routed),
//                ProjectCompiler::rebuild + ProjectProgram::publishTopology (only new and changed units compile;
//                unchanged units keep running untouched). Param, sequence and automation work of the same change
//                happens at once on the UI thread, as above.
// T1b.5, the interpreter → JIT live swap: every compile publishes interpreted images (an edit is audible at once,
// QUESTIONS Q86), then asks the background compiler (pq/engine/background_compile.h: ONE worker thread at
// below-normal priority, newest wants replace the queue) for the JIT image of every unit schedule that has none yet.
// A finished JIT image is published into its unit if the unit still runs that schedule (ProjectCompiler::unitOf;
// else it is stale and dropped), with an Instant swap: interpreter and JIT images are bit-identical by default
// (T1b.1-fix1) and the swap transfers every state word, so the output is sample-exact through it (tested). The JIT
// publish does not wake a sleeping engine: the packet waits for the next block that runs.
// M4 review M1: a JIT image that cannot be published yet (the output is stopped, earlier compile results wait for the
// audio thread, the unit's queue is full) is PARKED, not dropped: the compile worker (or flush() / waitForJit())
// publishes it after the deferred results, while its unit still runs that schedule. M3: the interpretBudget hold also
// covers topology rebuilds — a rebuilt unit that continues an earlier one playing a JIT image (the same member tracks;
// e.g. Operator's `voices` setting, which makes a new unit) and would cost more than the budget interpreted keeps the
// whole topology change queued until that unit's JIT image arrives; the change is then published with the JIT image in
// place of the interpreted one (a later compile, or a failed JIT, publishes it interpreted).
//
// ---- Threads ------------------------------------------------------------------------------------------------------
//   UI thread      onDocumentChange (or attach()'s subscription), the TransportPort and MeterSource calls
//   compile worker structural compiles (LinkConfig::compileThread; otherwise flush() compiles on the caller)
//   audio thread   Engine::process through callback() (a device, a NullDevice, or renderOffline)
//
// ---- Ids --------------------------------------------------------------------------------------------------------
// Project param slots and note-event slots are assigned per stable key (param key / track id) and never move while
// the key exists; slots of removed keys are reused only after a later compile (a removed unit may still be fading).
//
/// ---- Tuning tables (T2.6-fix1, T2.6-fix4) ---------------------------------------------------------------------------
// Every main tuning with a signal (doc::hasTuningSignal) has one SLOT of the kTuningTables (256) of Resources::tunings for
// as long as it stays an EDO or stays a MOS, and in it the tuning node table (engine::makeTuningTable) of its current
// TableKey (EDO n; MOS n, periods per equave, the mode as the root's chain position, the region hint: T2.6-fix2). The slot
// number is a constant of the patches that follow the tuning; everything about the table is data the node reads per block.
// So another size, mode or region replaces the table behind the slot and compiles nothing (a drag over the regions of a
// MOS used to compile every track of the tuning at each one). The new table goes with the next sequence image
// (engine::TuningSwap): the audio thread puts it into the slot in the block that takes the notes' new static Hz, so every
// unit reads the old one whole or the new one whole. A table is a shared SHAPE (the interval table of a chain length: one
// per (kind, n) while any table uses it) plus its definition.
// Ownership (T2.6-fix4, M3 review M8): the current document (`heldUse_`; a Reset — File > New / Open — gives every tuning
// a new slot, so a new project never plays an older project's table, whatever its tuning ids), the running compile and
// every unit image that reads it (ProjectCompileOptions::keepAlive → UnitImage::keepAlive, freed with the image by the
// program's epoch reclaimer) hold a slot's token (TuningSlotState::use). While one does, the slot keeps its table and each
// sequence image brings it; a slot nobody holds, that no published sequence image still writes to, is reused. With every
// slot in use a tuning's node gets no table (static pitches) and the link reports it (LinkStats::tablesExhausted, the
// status line). An EDO that becomes a MOS (or back) is another patch: a new slot and a compile. Automation lanes on a tuning's params drive the node per sample through the slot's
// TuningLiveInputs (AutomationLaneDesc::tap; T2.6-fix2, M3 review M6); every other lane is rendered one value per
// block (AutomationLaneDesc::perSample false: its consumers read params). A
// continuous change (a param) never rebuilds a table, so the table's definition values can lag the document's: the
// static NoteDesc::hz of a note following the node is resolved in the TABLE's definition, which is what the
// node passes through bit for bit while its inputs equal those values (pq/dsp/tuning_table.h), and the node
// computes the pitch from the params otherwise. Unmodulated projects therefore render bit-identically to static
// pitches; after a live edit the pitch is computed from the float32 param (a float32 generator is within half an ulp,
// ~3e-5 ¢ at 700 ¢, so degree k is within k times that: ~7e-4 ¢ at k = 24; QUESTIONS Q105.4).
//
// ---- Audio clips (T5.4; src/app/src/project_link_audio.cpp) ---------------------------------------------------------
// The link owns the sample pool (media::SamplePool, its disk thread, and the epoch reclaimer its residency demotions
// retire through; the engine's timeline reads samples as one of its readers). Every audio track with a clip slot
// (the event-slot allocator: LowerOptions::clipSlotOf) is lowered by doc::lowerAudioTrack (cached per track: track
// node, tempo map, tunings, sample table, resolution) into the engine's AudioSequenceImage, published at once like the
// note sequences: on Sequence and Timeline changes, a sample relocation or re-resolution (views::view_change::kSamples),
// and when a tuning param changes (a Steps transpose follows its tuning; republished only if a description changed).
// No clip edit compiles anything. Samples are loaded by the link's loader thread (SamplePool::load: probe + decode or
// head + stream); a clip whose sample is still loading plays silence and the image is published again when it is in
// (the UI poster runs that on the UI thread; without one, flush() / playhead() pick it up). A missing sample (the
// context's resolution; without a context, LinkConfig::projectDir) plays silence.
// Streaming: the link engages the disk thread while the transport plays, prefetches the streams of the clips under
// the playhead when it is located while stopped (and at the loop start) so Play starts with data ready, and offline
// renders install a blocking fill (SamplePool::waitFilled) so they never depend on disk speed. diskUnderruns() feeds
// the control bar's disk indicator (AudioPrefsPort::diskUnderruns); the status line names a burst.
//
// ---- Plugin-delay compensation (T6.2; src/app/src/project_link_latency.cpp) -----------------------------------------
// Every compile result carries a compensation plan (engine::planCompensation of the compiler's unit latencies,
// ProjectCompiler::latencies()), handed to the program right after that result's images / topology are published
// (ProjectProgram::setCompensation; skipped when it equals the last one, so a project without latency never makes one).
// Automation lanes whose param belongs to a compensated unit are shifted by that unit's A_u plus its track's internal
// shift (T6.2b; a param several tracks read, like a tuning's, by the smallest; taps too)
// (AutomationLaneDesc::shiftFrames): when the shifts change, the automation image is republished on the UI thread
// (posted with setUiPoster's poster; flush() and playhead() pick it up too). outputLatency() is the master's total.
// T6.6: Track Delay (Mixer::trackDelayMs, d frames = round(ms · rate / 1000)) is the plan's unitOffset of the track's
// unit, negated: a positive delay makes the track's output d frames EARLY in the plan, so its reader delays it by d
// (the track plays d later, the total is unchanged); a negative one makes it |d| late, so every other input of its
// readers is delayed instead (the track plays |d| earlier against them; the total grows by |d|). A merged unit takes
// its members' delay of the largest magnitude. A Track Delay edit is Meta: no compile, the compile path plans again
// (replanLatency, after the worker / flush drains). trackLatencyMs: the track's own latency (L of its out bus in the
// plan last handed over, without its Track Delay).
// The metronome (on, level, cue pair) and count-in follow RecordSettings (syncRecording; record() posts the count-in).
//
// ---- Live input (T6.4; src/app/src/project_link_input.cpp) ---------------------------------------------------------
// The link owns the live input's producer rings (engine::LivePorts: the MIDI service pushes into them; every engine the
// link makes consumes them) and builds the engine's LiveRouteImage from the document: every MIDI track that listens
// (Monitor In, or Auto while armed) and has an event slot gets its sources (MidiInput All = every open port whose notes
// may reach the tracks (setLivePorts: `tracks`) and the computer keyboard; Port = that port by name (livePortsNamed),
// doc::kComputerKeyboardPort = the keyboard), its channel, and its pitch
// tables — doc::buildInputPitchMap (resolved in the node table's definition, as lowerTrack resolves drawn notes) lowered
// to engine::LivePitch exactly as lowerTrack lowers a drawn note (node index, Degree / Reference), the keyboard's table
// from InputPitchMap::pitchForDegree. KB.2: a track's tables play in the tuning of its live clip (doc::liveClip: the
// clip open in the clip view when it is on the track, else its clip under the playhead — stopped: the start marker —
// else the track's own tuning), as the keyboard's layout does (ViewContext::liveClipOf). Rebuilt (per-track tables
// cached on the effective tuning definition, its node table and its NoteInput) on a Reset, a structural / Meta / Param /
// Sequence change, a port list change, a new engine, and when the clip view's clip changes or the playhead / start
// marker leaves the span its live clips were resolved for (checked on playhead() and the view's detail / layout /
// transport notifications: two comparisons); published only when a route changed. liveKey (TransportPort) stamps the computer keyboard's notes into its ring.
// TU.2b: the UI's own MIDI-in note feed (TransportPort::listenMidiNotes / liveMidiNotes; the MOS circle lights them; the
// engine reports live notes only while recording). While a view listens, the MIDI service's callback also calls
// feedMidiNote: note on / off and All Notes / Sound Off go into a second set of per-port SPSC rings (256 messages
// each; nothing else: no routing, no allocation; the notify (setMidiNoteNotify) only on the first message after a
// drain). The shell's posted event calls drainMidiNotes on the UI thread: it routes each message as the published
// routes do (the same per-track sources, channel and 128-key tables: liveCache_), keeps the held notes per (track,
// port, channel, key) and notifies the views (ViewContext::liveMidiNotesChanged). A ring that overflowed drops its
// port's held notes (as the engine does); a closed port's All Notes Off reaches it too. No audio-thread work.
//
// ---- Recording (T6.7; src/app/src/project_link_record.cpp, pq/app/recording.h) --------------------------------------
// Inputs: every audio track with an input reads its device channels through `track.in` (ProjectProgram::setUnitInputs
// after every compile; a channel change compiles nothing that differs). Its monitor gate is the engine's
// (engine::MonitorImage: param slot, mode, arm, clip slot; rebuilt on Param / Meta / structural changes), so Auto
// follows the transport. The capture channels (the armed audio tracks' inputs) get their rings when the first track
// is armed (RecordingService::prepareChannels). The punch region reaches the timeline (SetPunch) when it changes.
// record(): stopped → a session begins (the armed tracks: an audio track with an input records a WAV into
// recordDir(), a MIDI track its live notes), then Record with the count-in; playing → a session begins at the playhead
// (Record `here`); recording → RecordOff. playhead() polls the session: its notes, an automatic RecordOff once the
// playhead passes the punch-out (+ the record latency) without a loop, and its end (the report says the transport no
// longer records, after the Record command was taken), which commits it: ONE undo step (doc::ops::commitRecording):
// per pass of each track a take lane, the last pass also in the main lane (MIDI with overdub: merged into the main
// lane). Audio takes: warp Off clips of the session's file; a pass's take is exactly the input frames PLAYED in it (the
// recorder places every captured frame on the song sample played record-latency earlier, across loop wraps too:
// engine::Recorder "Capture"), so consecutive loop takes are contiguous regions of one file and each covers its pass;
// the frames of the last `offset` before Stop are not captured. Its length is the file's as probed back (a write error
// shortens it; > 4 GiB is RF64). Each clip starts on the tick whose sample is exactly its first sample (the file frame
// there is whole: sample-exact copies). Notes: a note's song sample = the song time the transport played at its stamp
// (engine time − the live latency − the output latency, through the session's runs) minus the PDC total; identities
// from the record tap's stored id and the note-on bend (doc::playedIdentity: a Degree stays the key's degree, a Cents
// id gets the bend added; never re-read from the tuning or the track's mode now: M6 review M4 / M5);
// RecordSettings::recordQuantize snaps starts. WAV names are unique within a session (M6 review L11).
// recordDir(): <project>/samples/recorded, or for an untitled project its own folder (M6 review C1): every untitled
// document — at start, and each New — gets a fresh <base>/<n> (base: %LOCALAPPDATA%/pqdaw/Unsaved/<pid-time>, one per
// link of the run (TB.4: with k projects opened, time + k), or
// LinkConfig::unsavedDir), handed to the attached ViewContext (views::ViewContext::UnsavedRecordings), which moves its
// files into the project at the first save and asks discardUnsavedRecordings(dir) to delete it when the untitled document
// is discarded. A take still recording into it when the project became titled (saved during the take) is moved into the
// project when it is committed.
// AR.1: with Automation Arm on (RecordSettings::automationArm) a session begins even with no armed track, and its commit
// also writes the attached ViewContext's recorded touches (ViewContext::takeRecordedAutomation, the open ones ending at
// the session's last tick) into their lanes, in the same undo step. recordingTick() is report_'s tick while the engine
// records (the song position hand-made changes are written at: what the engine plays now).
//
// ---- Frozen tracks (FZ.2; pq/app/freeze_service.h, project_link_audio.cpp; docs/plans/RB.md D2, D3) -----------------
// With LinkConfig::freeze the link owns a FreezeService. Every change that can move a frozen track's render key (a Reset,
// a structural change, any change while a track is frozen: tempo, tunings, an upstream knob) syncs it on the UI thread
// (an unrelated edit costs a render-document compare per frozen track, never a serialisation: AU.app H3); planning,
// cache lookups and renders run on its thread, and
// their results come back through the UI poster (or collectIdle / waitForFreeze). Each frozen track's newest render is
// a one-clip audio sequence (warp Off, its file's rate, no edge declick: song sample k = file frame k) in a clip slot
// of its own (the event-slot allocator, keyed apart from the track's own clip slot), published with the audio image;
// a file still loading leaves the slot's previous render in place. LowerOptions::frozenSlotOf names the slot only while
// the CURRENT key's render is in the published image (frozenReady_), so a missing, stale or failed render plays live;
// a change of that set republishes the wire states (doc::wireStates with frozenSlotOf) and asks for one structural
// compile. A new file of a track that plays its render (a copy after Save As) keeps the old one playing until it loads. Unfreezing (or deleting) a track keeps its last render in its slot until a compile begun after it has
// published (no gap while the live circuit compiles), then frees the slot; the cache file stays. A Reset drops every
// slot at once. A sample-rate change re-keys every render (they play live until re-rendered).
// ---- Capture MIDI (T6.9; project_link_input.cpp, pq/app/midi_capture.h) ----------------------------------------------
// Every MIDI track the live routes listen with gets an engine::CaptureRing (kCaptureNotes notes, allocated here the
// first time the track listens, kept while the track exists; a Reset drops them all) in its LiveTrackDesc: the engine
// writes each note the track plays into it, always (no Record needed). captureMidi(insertMarker) (TransportPort; the
// command transport.captureMidi) reads every listening track's ring from its last capture on, plans the clips
// (planCapture: Record's placement while playing, the inferred tempo while stopped), dispatches them as ONE undo step
// (doc::ops::captureClip, to the attached ViewContext's store or setRecordStore's) and marks the notes captured.
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <cstdint>
#include <memory>
#include <limits>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <map>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "pq/core/result.h"
#include "pq/document/audio_sequence.h"
#include "pq/document/devices.h"
#include "pq/document/lower.h"
#include "pq/document/model.h"
#include "pq/document/region_groove.h"
#include "pq/document/samples.h"
#include "pq/document/store.h"
#include "pq/core/tap_ring.h"
#include "pq/core/grain_tap.h"
#include "pq/core/voice_tap.h"
#include "pq/dsp/conv_irs.h"
#include "pq/dsp/curve.h"
#include "pq/dsp/frame_table_slot.h"
#include "pq/dsp/sample_slot.h"
#include "pq/dsp/tuning_table.h"
#include "pq/engine/arp.h"
#include "pq/engine/background_compile.h"
#include "pq/engine/block_adapter.h"
#include "pq/engine/engine.h"
#include "pq/engine/project_compile.h"
#include "pq/engine/sequence.h"
#include "pq/app/freeze_service.h"
#include "pq/app/note_stage_render.h"
#include "pq/app/playhead_clock.h"
#include "pq/app/plugin_pool.h"
#include "pq/app/sleep_policy.h"
#include "pq/app/meter_ballistics.h"
#include "pq/app/recording.h"
#include "pq/media/sample_pool.h"
#include "pq/meta/table_builder.h"
#include "pq/tuning/tuning.h"
#include "pq/views/arrangement/automation.h"
#include "pq/views/device_chain/wiring.h"
#include "pq/views/mixer/mixer.h"
#include "pq/views/project_patch/device_cost.h"
#include "pq/views/transport_port.h"
#include "pq/views/view_context.h"

namespace pq::dsp {
class ConvKernel;  // pq/dsp/convolve.h (SL.3: a prepared IR, shared by the engines that read it)
}

namespace pq::app {

class MtsEspMaster;
class SourceWatch;  // pq/app/source_watch.h (VS.1)

// The stdlib directory: $PQ_STDLIB_DIR, else <exe dir>/stdlib, else the source tree's stdlib/.
std::string stdlibDir();
// T4.1: the device library the lowering calls (doc::loadDeviceLibrary: the stock devices, BasicSynth first) and its
// catalog (the views' device menu and panels). Not RT-safe (file I/O, parsing); fixed address (the library points
// into it).
Result<std::unique_ptr<doc::DeviceLibrary>> loadDeviceLibrary(const std::string& stdlib = stdlibDir());

// T5.12 / SX.4: how one audio clip renders alone (ProjectLink::renderClip; the arrangement's rendered waveforms,
// pq/app/clip_waves.h). `envelope` false: the clip's content only — warp, transpose, detune, reverse, markers, the mode's
// settings — without its gain, fades, crossfade and edge declicks (the waveform multiplies those in at draw time), and a
// deactivated clip renders as if active. `cancel` is polled per engine block (true: an error, nothing returned).
struct ClipRenderSettings {
  double sampleRate = 48000.0;
  uint32_t blockFrames = 64;       // the engine block (blocks are aligned to it from song sample 0, as in playback)
  double lookaheadSeconds = 0.5;   // LinkConfig::clipLookaheadSeconds
  bool edgeDeclick = true;         // LinkConfig::edgeDeclick
  bool envelope = true;
  const std::atomic<bool>* cancel = nullptr;
  // BR.R: the most threads one render uses (the caller's included). 1: one pass, start to end (exports: the frames of
  // playback). More: a clip over a resident sample longer than threads × kClipRenderMinRangeSeconds renders as that
  // many ranges at once, each on its own clip player started kClipRenderRunInSeconds early — the same frames in Beats
  // and Texture, the same sound but not the same frames in Complex / Complex Pro; Tones always renders in one pass (the
  // rendered waveforms: clip_waves.h).
  // BR.V: with more than `threads` × kClipRenderMaxRangeSeconds of clip the ranges are shorter than a thread's share
  // (at most kClipRenderMaxRangeSeconds each) and the threads take them in turn: first those meeting frames
  // [focusFrom, focusTo) of the result (what the caller shows), nearest `focusPoint` first (< 0: the middle of the
  // focus; no focus: from the start). A render that stays on one thread although `threads` > 1 (a streamed sample)
  // and has a `progress` renders from the focus to the end, then the start (not Tones).
  uint32_t threads = 1;
  int64_t focusFrom = 0, focusTo = 0, focusPoint = -1;
  // BR.V: called with every finished part of the result (a range; in a one-pass render every
  // kClipRenderMaxRangeSeconds), on the thread that rendered it, one call at a time: frames [frame0, frame0 + frames) of
  // the `totalFrames` × `channels` result, valid during the call. Not called once `cancel` is set.
  struct Part {
    int64_t totalFrames = 0;
    uint32_t channels = 0;
    int64_t frame0 = 0, frames = 0;
    const float* const* planar = nullptr;
  };
  std::function<void(const Part&)> progress;
};
inline constexpr double kClipRenderMinRangeSeconds = 2.0;
inline constexpr double kClipRenderMaxRangeSeconds = 4.0;
inline constexpr double kClipRenderRunInSeconds = 0.25;
// The threads a rendered waveform uses: half the logical cores, 1 … 6 (the audio workers and the UI keep theirs).
uint32_t clipWaveThreads() noexcept;
// The clip `ref` of `p` through a private clip player (the engine's code, offline) over `pool` (thread-safe; the sample
// is loaded into it, streamed reads waited for; a Beats-at-transients clip whose onsets are not analysed yet is analysed
// here). `samplePath`: the sample's absolute path (resolved by the caller). Frames of the clip's body at the settings'
// rate, one channel per channel of the sample (at most 2). Any thread but the audio thread.
Result<std::vector<std::vector<float>>> renderClipAlone(const doc::Project& p, doc::ClipRef ref, const std::string& samplePath,
                                                        media::SamplePool& pool, const ClipRenderSettings& settings);

struct LinkConfig {
  double sampleRate = 48000.0;
  // The images' block (their maxBlockFrames: 64 or 256) and the block of this link's offline renders (clip waves,
  // note previews, exports). PX.8: the app sets it from the device buffer (pq/app/audio_output.h deviceImageBlock;
  // ProjectLink::setBlockFrames when it changes) and the engine runs engine::engineBlockFor's block (≤ this) in it.
  uint32_t blockFrames = 64;
  uint32_t maxVoices = 24;        // polyphony per MIDI track (one more voice group of steal headroom)
  bool compileThread = true;      // false: structural compiles run in flush() on the caller's thread (tests)
  double debounceMs = 50.0;       // structural changes: compile this long after the last one (SW.J5: 20 ms, at most this,
                                  // for an edit after a quiet spell: a click compiles 30 ms sooner, a drag as before)
  float sleepAfterMs = 250.0f;    // the engine's idle gate (0: off)
  std::string stdlib;             // empty: stdlibDir()
  // SS.8: the device library, shared with other links (the app's tabs, and what is made of a song for a tab that is still to come). Null: one of
  // its own, from `stdlib`.
  std::shared_ptr<const doc::DeviceLibrary> devices;
  // T3.17-fix3 (M3 review M16): the chance / velocity-range seed (engine::SequenceBuildOptions). Each playback and
  // each arrangement loop repeat draws anew from it (the timeline's playback pass); a given seed renders the same
  // way every time (offline: `--render --seed`). The window sets a random one per session.
  uint64_t chanceSeed = 0;
  // Automation lanes the engine renders at once (engine::TimelineConfig::maxAutomationLanes): one block of floats each,
  // 256 B at 64 frames and 1 KB at 256. Beyond it the lanes that play keep playing and the status line says how many do not.
  uint32_t maxAutomationLanes = 4096;
  // Skip idle units (pq/engine/project_program.h; bit-exact). false: run every unit (measurements, tests).
  bool idleUnits = true;
  // FD.1 / FD.1b (engine::ProjectCompileOptions): 1 schedules every feedback loop per sample (the reference of the
  // sub-blocked schedule: tests, A/B); false takes compile-time loop bounds only.
  uint32_t maxLoopSubBlock = 0;
  bool runtimeLoopBounds = true;
  bool voiceCones = true;  // DQ.1a: graph::ScheduleOptions::voiceCones (false: A/B and reference renders only)
  // T1b.5: swap every unit to its JIT image once the background compile has it (false: interpreter images only).
  bool jit = true;
  // T1b.x-perf (the T4.12-fix1 follow-up): an edit of a unit that plays a JIT image keeps that image playing, instead
  // of publishing the interpreted one, when the interpreted image would cost more than this fraction of a core
  // (engine::estimateInterpretedNsPerFrame at the unit's full polyphony; e.g. Operator with a Newton filter at 64
  // voices): the edit becomes audible when its JIT image arrives (a cache hit: about a millisecond; a compile: tens to
  // hundreds of ms), crossfaded like any edit. A failed JIT publishes the interpreted image then (M4 review M2: through
  // the deferred queue). M4 review M3: a topology change holds the same way for a rebuilt unit with the same member
  // tracks as one playing a JIT image (the whole change waits for that image); new units publish interpreted images.
  // ≤ 0: never hold.
  float interpretBudget = 0.25f;
  // T1b.4: what builds the JIT images (fn null: compile::jitUnitBackend(true), the process compiler and its cache, with
  // T1b.x-perf's quick first images: QUESTIONS Q111 option C); tests and the AOT seed pass
  // compile::jitUnitBackend(&theirCompiler[, quickFirst]).
  engine::UnitBackend jitBackend;
  // PF.4: the background compiler's worker threads (0: engine::defaultCompileThreads(), min(6, cores − 2)).
  uint32_t jitThreads = 0;
  // MT.1: offline renders' worker pool (engine::EngineConfig::offlineWorkers: threads 0 = every logical core, 1 = the
  // render thread alone; tests: the determinism oracle's chaos) and the engine's parallel threshold (µs).
  engine::AudioWorkers::Config offlineWorkers{.threads = 0, .realtime = false};
  uint32_t parallelMinMicros = engine::ProjectConfig::kDefaultParallelMinMicros;
  bool clipTasks = true, slotEvents = true;  // MT.6: engine::EngineConfig::clipTasks / slotEvents (false: A/B)
  // Test hook (the "simulated slow compile"): called on a JIT worker before each compile; may block.
  void (*jitBeforeCompile)(void* user) = nullptr;
  void* jitUser = nullptr;
  // T5.4: audio clips.
  bool edgeDeclick = true;           // 2 ms fades at clip edges without a longer fade or a crossfade (plan "Decisions")
  std::string projectDir;            // without a ViewContext (--render): resolves the project's sample paths
  // VP.4: an offline render's link: its plugin instances run in offline mode (VST3 kOffline, CLAP render offline).
  bool offlinePlugins = false;
  // VP.4b: an offline render's plugin instances start from these states (the live instances' when it began) before the
  // project's saved ones, and their lifecycle calls run on the main thread through `pluginMainThread` (null: on the
  // calling thread). makeOfflineLink's OfflinePlugins.
  std::shared_ptr<const PluginStates> pluginStates;
  MainThreadCalls* pluginMainThread = nullptr;
  double (*pluginClock)() = nullptr;  // SW.1: the plugin pool's clock (PluginPool::Config::clock; tests)
  uint64_t (*hostClock)() noexcept = &engine::qpcNow100ns;  // VS.26: the clock the audio callbacks are stamped with (tests)
  // BR.S / PB.8: plugin devices a command adds or a loaded project brings are created at later plugin pumps, one per
  // presented frame, after their block was painted with a "Loading …" placeholder (PluginPool::Config::deferCreate;
  // the app's live link). Off: created inside the dispatch / the load.
  bool deferPluginCreate = false;
  // BIGSET-1: each of those is named in the status line first and waits for the frame that shows it (Config::announce);
  // while the project is parked none is created: its window part is not on screen. The app's live link.
  bool announcePlugins = false;
  // T6.7: where an untitled project records (empty: %LOCALAPPDATA%/pqdaw/Unsaved/<pid-time>/samples/recorded).
  std::string unsavedDir;
  RecycleFn recycle;  // app-8: where discarded takes go (the app: recycleFiles). Empty: they stay
  media::PoolConfig pool;            // the sample pool (its reclaimer is the link's)
  double clipLookaheadSeconds = 0.5; // a streamed clip claims its stream this long before it starts
  // FZ.2 ("Frozen tracks" in the file comment): the link renders its frozen tracks (a FreezeService) and plays them from
  // those renders. The app's playback link only: the private links of exports and renders play every track live.
  bool freeze = false;
  // AF.3: where sleeping tracks' renders go (empty: `cache/sleep` of the project's folder); the app has one folder for all
  // projects. `policyClock`: the clock setAutoSleep's times are counted by (seconds; null: the steady clock; tests).
  std::string sleepDir;
  std::shared_ptr<SleepFolderUsers> sleepUsers;  // TB.5: the same for every link with this sleepDir (null: the only one)
  std::function<bool()> otherInstance;  // FreezeCacheRules::otherInstance (null: the PC's processes; tests)
  double (*policyClock)() = nullptr;
  uint64_t spareSampleBytes = 128ull << 20;  // OPT I9: what files the song no longer names may keep in memory (letGoOfSamples)
  // FZ.2: the tracks whose own contribution is exported as bus "<id>:own" (doc::LowerOptions::captureOwn; the freeze
  // render's private link, makeOfflineLink). Empty: none.
  std::vector<doc::TrackId> captureOwn;
};

// T1b.5 counters (written by the JIT worker; jitStats() returns a consistent copy).
struct JitStats {
  uint64_t wanted = 0;      // unit schedules queued for a JIT image
  uint64_t built = 0;       // JIT images compiled
  uint64_t published = 0;   // ... and published into their unit
  uint64_t stale = 0;       // ... dropped: the unit had moved on to another schedule (or room never came)
  uint64_t errors = 0;      // JIT compiles that failed (the unit stays interpreted)
  // T1b.x-perf (Q111 option C): of the published images, the quick first ones (voice groups, no pair functions);
  // each is followed by a refinement build: the final image, published with an Instant swap (`refined`), dropped when
  // its unit moved on (`refineStale`) or failed (`refineErrors`: the first image keeps playing). The counters above
  // count first images and final images built at once (a cache hit, nothing to pair); refinements only these three.
  uint64_t firstImages = 0;
  uint64_t refined = 0, refineStale = 0, refineErrors = 0;
  uint64_t superseded = 0;  // BR22.P: parked first images dropped because their final image was published before them
  double totalCompileMs = 0.0;
};

struct LinkStats {
  uint64_t compiles = 0;           // structural compile jobs run (each after its debounce)
  uint64_t unitCompiles = 0;       // units compiled by them
  uint64_t topologyChanges = 0;    // jobs that changed the partition / buses
  uint64_t unitPublishes = 0;
  uint64_t sequencePublishes = 0, automationPublishes = 0, tempoPublishes = 0;
  uint64_t noteStagePublishes = 0;  // AP.2: note chains published (one per track whose chain changed; null included)
  uint64_t noteTablePosts = 0;      // AP.2b: tuning edits handed to running note chains (no republish)
  uint64_t trackLowerings = 0;     // tracks whose note sequence was lowered again (the per-track cache missed)
  uint64_t clipLowerings = 0;      // T7.16b: clips of those tracks lowered again (the per-clip cache missed)
  uint64_t regionCompiles = 0;     // GR.6: groove sections compiled into per-track warps (once per section-list change)
  double sequenceMs = 0.0;         // T7.16b: time in publishSequences (keys, lowering, the image build and publish)
  double lowerMs = 0.0;            // T7.3: time spent in them (notes, curves, JI groups → engine descriptions)
  uint64_t tableSwaps = 0;         // tuning node tables replaced behind their slot (no compile)
  uint64_t tablesExhausted = 0;    // tunings left without a node table (every Resources::tunings slot in use)
  uint64_t paramWrites = 0;
  uint64_t compileErrors = 0;
  // T3.17-fix1 (M3 review L11): compile results that could not be handed to the program at once because the audio
  // thread was not running (the output stopped) and an earlier image / topology was still waiting for it; they are
  // published in order once it runs again (deferredPublishes counts the compiles that waited this way).
  uint64_t deferredPublishes = 0;
  // T3.17-fix3 (M3 review M5, M2): MIDI tracks beyond the engine's event slots (not played; the status line says
  // so), and sends lowered with an automatic 1-sample delay (they close a loop), at the last change.
  uint32_t tracksWithoutSlot = 0;
  uint32_t audioTracksWithoutSlot = 0;  // audio tracks: they take the same slots
  uint32_t lanesWithoutPlace = 0;       // automation lanes beyond LinkConfig::maxAutomationLanes, at the last publish
  uint32_t delayedSends = 0;
  // T4.7: wires lowered with an automatic 1-sample delay (they close a loop) and wires refused (a cycle through two
  // instrument tracks), at the last structural change.
  uint32_t delayedWires = 0;
  uint32_t refusedWires = 0;
  // WI.2 (docs/plans/RB.md D1): wires cut from the compile because type inference blamed their signal (doc::WireRefusal::
  // Type), after the last compile; and the compile rounds re-run after cutting (0 while every compile is clean).
  uint32_t typeCutWires = 0;
  uint64_t typeRetries = 0;
  uint64_t heldForJit = 0;  // T1b.x-perf: unit edits that kept the JIT image playing (LinkConfig::interpretBudget)
  uint64_t heldTopologies = 0;  // M4 review M3: topology changes queued for a continued unit's JIT image
  uint64_t parkedJit = 0;       // M4 review M1: JIT images parked until they could be published
  // M4 review M4: the project param slots in use, and the capacity of the engine's param block (it grows on demand).
  uint32_t paramSlots = 0, paramCapacity = 0;
  // T4.4-fix1: wires left out because a port they connect is not on the device (an edit of a user device removed it).
  uint32_t invalidWires = 0;
  // T5.4: audio sequence images published; audio tracks lowered again (the per-track cache missed); sample loads.
  uint64_t audioPublishes = 0, audioLowerings = 0;
  uint64_t samplesLoaded = 0, sampleLoadErrors = 0;
  uint64_t prefetches = 0;           // streams prefetched for a locate / the loop start
  // OPT: work an edit or a tick may leave out, counted for the tests: the passes over every param (H1; the others write the mixers' and
  // the tunings' only), the conditional sends' key (H10), the drains of the program's meters (A8), the looks at every Sampler slot (I10).
  uint64_t fullParamPasses = 0, sendKeys = 0, meterReads = 0, sampleRefreshes = 0;
};

// AF.1: a reason for a track to stay live (ProjectLink::readTrackAwake; docs/plans/AF.md "Rules").
enum class StayLive : uint8_t {
  // its output is not proven to depend on the song position only
  Noise, VoiceNoise, FreePhase, HeldState, Feedback, Plugin, LiveInput, Unknown,
  NoReset, NoteChance, NoteModulation, Override, Upstream,
  // it is played, or its inside is read
  // (Reads: a cable from another track into it. Asleep nobody would read what that track puts out for it: another program.)
  Frozen, Armed, Monitored, Merged, Cable, Sidechain, Reads, Watched, Shown,
  Count
};
inline constexpr uint32_t kSongReasons = (1u << static_cast<uint32_t>(StayLive::Frozen)) - 1u;
std::string_view toText(StayLive s) noexcept;

enum class Unheard : uint8_t;  // CP.6b (src/sleep_reasons.h)

class ProjectLink final : public views::TransportPort,
                          public views::MeterSource,
                          public views::ModulationSource,
                          public views::project_patch::DeviceCostSource {
public:
  // Builds the engine and compiles `initial` synchronously (the first program is set before any audio runs).
  static Result<std::unique_ptr<ProjectLink>> create(const LinkConfig& config, const doc::Snapshot& initial);
  ~ProjectLink() override;  // stops the worker; the audio device must have stopped calling callback()
  ProjectLink(const ProjectLink&) = delete;
  ProjectLink& operator=(const ProjectLink&) = delete;

  // UI thread: follow a ViewContext (its store's changes; its detail clip for auditions). The context must outlive
  // the link or detach() first.
  void attach(views::ViewContext& ctx);
  void detach();
  // UI thread: a committed document change.
  void onDocumentChange(const doc::StoreEvent& e);
  // Any thread but the audio thread: runs the pending structural compile now (no debounce) and returns when no
  // compile is pending or running. With compileThread = false it compiles on the calling thread.
  void flush();
  // Tests (SW.1): the next compile fails after the plugin pool's sync, before lowering — as a real failure does,
  // nothing is published and the earlier compile's images keep running.
  void failNextCompile() noexcept { failNextCompile_.store(true, std::memory_order_relaxed); }
  // VS.49 (tests): every compile takes that much longer (a big song's), and the slots older graphs may still read (OldSlot).
  void slowCompiles(double seconds) noexcept { compileSleep_.store(seconds, std::memory_order_relaxed); }
  size_t oldParamSlots() const { return oldSlots_.size(); }  // UI thread
  // Tests (BR22.M): the next publish is refused (the compiler has moved on, the program has not); VS.49: … or the one after `units` of them.
  void failNextPublish(int units = 0) noexcept { failNextPublish_.store(units, std::memory_order_relaxed); }
  // Any thread but the audio thread: flush(), then waits until the background JIT has compiled (and published or
  // dropped) every image wanted so far; false on timeout. A JIT publish waits for room in the unit's queue, which an
  // audio thread (or the caller driving the engine) makes: with a stopped engine and a full queue it times out.
  bool waitForJit(double timeoutSeconds = 60.0);
  JitStats jitStats() const;
  // SW.B3: units whose current schedule plays a quick first JIT image (Q111 C / SW.J7's quick tier) whose final image
  // is not published yet; 0 once every refinement is in. Any thread but the audio thread (takes the compile lock).
  uint32_t quickTierUnits();
  // BR22.P: what the JIT still owes, in words: its queue, the builds that run, parked images, held edits (AQ.21), and each
  // unit not on its final image with where that image is. For test failures, logs and the F12 report, which passes
  // `wait` = false: a compile that is running (or stuck) is named instead of waited for. Not the audio thread.
  std::string jitStateText(bool wait = true);

  // T3.18: another sample rate (the audio preferences, a driver that changed its clock). Every compiled image has
  // the rate folded in (`sr` constants, durations in samples, the timeline's tick ↔ sample map, the smoothing
  // coefficients), so the engine and the compiler are rebuilt at `rate` and the current document is compiled again
  // synchronously; slots, sequences, automation, tempo, params and the transport (playing / position / loop) carry
  // over. UI thread, and no device may call callback() during the call (the audio output is closed): the old
  // engine is destroyed here. Afterwards engine() is the new engine (the audio output must be rebound to it).
  // Errors: a rate outside [8 kHz, 768 kHz], a compile error (the engine then plays silence until the next compile).
  Status setSampleRate(double rate);
  // PX.8: another engine block (the images' maxBlockFrames: the device's block, pq/app/audio_output.h
  // deviceImageBlock): the same rebuild as setSampleRate (the images' buffers are sized by the block), same contract.
  // Errors: a block outside [1, 4096], a compile error.
  Status setBlockFrames(uint32_t blockFrames);
  Status setEngine(double rate, uint32_t blockFrames);  // both at once (one rebuild)

  engine::AudioCallback callback() noexcept { return engine_->callback(); }
  engine::Engine& engine() noexcept { return *engine_; }
  const LinkStats& stats() const noexcept { return stats_; }  // read after flush() (written by the compile path)
  // FD.8: structural compiles whose results were handed to the program (any thread; stats() is the compile path's).
  uint64_t compilesPublished() const noexcept { return compilesPublished_.load(std::memory_order_acquire); }
  // BR22.N: compiles begun (each takes the newest document), and the one that published last (1 = the first). Any thread.
  uint64_t compilesBegun() const noexcept { return compileStarts_.load(std::memory_order_acquire); }
  uint64_t lastCompilePublished() const noexcept { return compiledFrom_.load(std::memory_order_acquire); }
  // T6.2: how late the output is behind the transport (the master's compensated latency, frames). Any thread.
  uint32_t outputLatency() const noexcept;
  // The last error any path reported (compile, sequence build, tuning tables). Any thread (T3.17-fix1, M3 review
  // L12: the compile worker and the UI thread both write it).
  std::string lastError() const;
  // Frees retired engine images (timeline and program). UI thread. The link also calls it by itself while the UI
  // polls the playhead or the meters (at most every 200 ms), and the compile worker collects the program's retired
  // images after a compile (T3.17-fix1, M3 review L13), so nothing waits for the next publish to be freed.
  void collect();
  // AP.2b: the bus value index of a cable into a note-device param (engine::kNoBusValue when all kMaxBusValues are
  // taken; AP.8a L8: a deleted wire's index is freed at the next structural edit and reused). Any thread.
  uint32_t busValueIndex(doc::WireId w);
  const LinkConfig& config() const noexcept { return cfg_; }
  // T4.1: the device library the link lowers with (the window gives its catalog to the views: one load per process).
  const doc::DeviceLibrary& devices() const noexcept { return *devices_; }
  // Offline render of the current state from `fromTick` (transport playing) for `frames` frames into `sink`; must not
  // run while a device drives the engine. Flushes pending compiles first. T5.4: waits for the samples being loaded;
  // streamed samples are read with blocking fills (deterministic whatever the disk). `blockFrames` = the device block
  // the render loop drives the engine with (0: the engine block).
  Result<engine::RenderStats> renderOffline(Ticks fromTick, uint64_t frames, engine::AudioSink& sink,
                                            uint32_t blockFrames = 0);
  // EX.1 (pq/app/export_render.h): the same render, with `capture`'s buses written to their sinks beside the output
  // (engine::Engine::renderOffline).
  Result<engine::RenderStats> renderOffline(Ticks fromTick, uint64_t frames, engine::AudioSink& sink,
                                            uint32_t blockFrames, const engine::BusCapture* capture);
  // EX.1: with the transport stopped at `atTick`, renders into nothing until the program is quiet (pending images and
  // plans taken, their crossfades over, no voice, tails done) and the output silent (≤ −120 dBFS): at least
  // `minSeconds`, at most `maxSeconds`. Gives an offline render from `atTick` a defined start (an export pass after
  // another, the JIT images in place, automated params already at their values there). Same rules as renderOffline.
  // Returns the frames rendered.
  Result<uint64_t> settleOffline(Ticks atTick, double minSeconds, double maxSeconds);
  // EX.1: the bus of track `id`'s post-fader output ("<id>:out") in the last published layout (engine::kNoBus: none),
  // and a bus's compensated latency L(b) in frames (T6.2's plan; 0 without one). Any thread but the audio thread.
  uint32_t trackOutBus(doc::TrackId id) const;
  // SW.B3 (tests): the raw level of track `id`'s meter bus (what its meter reads) since the previous read, from
  // engine::ProjectProgram::readMeters (channels 0: no such bus). Like every meter read it restarts the accumulation of
  // every bus: never beside a MeterSource reader (a window). Any thread but the audio thread.
  engine::BusLevel readTrackLevel(doc::TrackId id);
  double busLatency(uint32_t bus) const;
  // ---- VS.1: the Visualizer's sources (project_link_sources.cpp; pq/engine/source_taps.h) ----
  // The track's source slot: its number in every layout's busView, the same from the edit that adds it to the one that
  // deletes it (engine::kNoSourceSlot: no such track). The master's: what leaves its chain and fader (VS.12). Any thread.
  uint32_t sourceSlot(doc::TrackId id) const;
  // How late the slot's bus is against the song, frames (the plan of the last published layout; a Track Delay counts: a
  // track played later than written is printed where it is heard). Any thread. The serial rises when one changes.
  double sourceLatency(uint32_t slot) const;
  // … and what of that is its Track Delay, turned round: what is written at a place in the song is heard that much later
  // (frames; below 0: earlier), its lanes with it. Tracks played by one unit share one. As new as sourceLatency.
  double sourceDelay(uint32_t slot) const;
  uint64_t sourceLatencySerial() const noexcept { return sourceLatencySerial_.load(std::memory_order_acquire); }
  // UI thread: everything edited so far is what the audio thread plays, crossfades and smoothers aside (about 20 ms): no
  // compile or sample load is on its way, no image or topology waits. False too while the last compile failed (the song
  // plays as it was) and while no audio runs that could take what waits; an image that waits for a sleeping engine wakes it.
  bool editsLanded() { return landedUpTo() == asks_; }
  // VS.54, UI thread: the compiles that were asked for so far, counted (the first program's is 1), and up to which of them what was asked
  // for is what plays, in the sense of editsLanded(): one that is still on its way, or that failed, holds back only what it is for (the song
  // plays as before it). An edit that asks for none plays at once. 0: not known just now.
  uint64_t compilesAsked() const noexcept { return asks_; }
  uint64_t landedUpTo();
  doc::Snapshot playedDoc() const;  // the newest document that is known to have been heard as a whole (null: none yet). Any thread
  // VS.49: something is heard that is still being made (a stroke of the EQ brush, doc::LateEdits::growing): what is printed of it is no state of the song.
  bool editGrowing() const noexcept;
  void setSourceWatch(SourceWatch* watch);  // UI thread; null: none. Not owned
  // VS.54, UI thread: the plugin devices that have no instance yet (PluginPool "deferred"; one that did not load has: the missing one).
  std::vector<doc::DeviceId> pendingPlugins() const { return plugins_ ? plugins_->pendingDevices() : std::vector<doc::DeviceId>{}; }
  // VS.4b, UI thread: the automation that does not play, overridden by hand; sorted. None without a ViewContext.
  std::span<const doc::ParamRef> overriddenAutomation() const noexcept;
  // VS.27, UI thread: the EQs of a track: the view context's reading (ViewContext::trackEqs), one of its own without one. Never null.
  std::shared_ptr<const doc::TrackEqs> trackEqs(const doc::Project& p, doc::TrackId track) const;
  // VS.19, UI thread: who is heard as if soloed (ViewContext::listening). Null: as the project has it; without a ViewContext, too.
  const std::vector<doc::TrackId>* listening() const noexcept;

  // T5.12: one audio clip rendered as it plays alone — gain, fades, transpose, reverse, warp, the edge declicks; no
  // crossfade with a neighbour, no track devices, no mixer — through its own clip player (the engine's code, offline:
  // its sample loaded into the pool, streamed reads waited for). The frames of the clip's body [start, end) at the engine
  // rate, one channel per channel of the sample (at most 2). Blocks are aligned to the engine block from song sample 0,
  // as in a render of the project, so the frames equal what the clip's track plays when it is alone in the project.
  // Any thread except the audio thread (the link's pool is thread-safe; nothing of the playing engine is touched).
  // SX.4: `o.envelope` false renders the content only (ClipRenderSettings above); `o.cancel` stops it.
  struct ClipRenderOptions {
    bool envelope = true;
    const std::atomic<bool>* cancel = nullptr;
  };
  Result<std::vector<std::vector<float>>> renderClip(const doc::Project& p, doc::ClipRef clip, const ClipRenderOptions& o);
  Result<std::vector<std::vector<float>>> renderClip(const doc::Project& p, doc::ClipRef clip) { return renderClip(p, clip, ClipRenderOptions{}); }
  // SX.4: the settings renderClip renders with (the engine's rate, block, look-ahead, declick).
  ClipRenderSettings clipRenderSettings() const noexcept;
  // FZ.4 (consolidate on audio): what audio track `track`'s clip player plays over [from, to) — its played clips (main
  // lane or audition take) with gains, fades, crossfades, warp and the edge declicks; no devices, no mixer — through a
  // private clip player (the engine's code, offline, its samples loaded into the pool and streamed reads waited for),
  // into `sink`: begin(2 channels when a clip in the range plays a stereo sample, else 1; the engine rate; frames) →
  // write per engine block → end. Frame k = song sample samples(from) + k (BR22.M: under the track's groove R, which
  // moves the clips here as in playback: samples(R(from)) + k). The player starts at the earliest play start
  // (minus the look-ahead) of the clips sounding in the range, so a clip that began before `from` plays exactly as it
  // does in a render of the project from its start (a stretch voice's grid is fixed by its start). `paths`: the samples'
  // absolute paths (samplePaths(), resolved on the UI thread; a missing one plays silence, as in playback). Any thread
  // but the audio thread (the pool is thread-safe; nothing of the playing engine is touched). `cancel` is polled per
  // block (true: Ok, sink ended early); `progress` 0 … 1. Errors: not an audio track, an empty range, no sample pool.
  using SamplePaths = std::unordered_map<uint32_t, std::string>;  // sample id → absolute path ("" missing)
  SamplePaths samplePaths(const doc::Project& p, doc::TrackId track);  // UI thread
  Status renderClips(const doc::Project& p, doc::TrackId track, Ticks from, Ticks to, const SamplePaths& paths,
                     engine::AudioSink& sink, const std::atomic<bool>* cancel = nullptr,
                     std::atomic<float>* progress = nullptr);
  double sampleRate() const noexcept { return cfg_.sampleRate; }
  uint64_t chanceSeed() const noexcept { return cfg_.chanceSeed; }  // AP.7: the offline note-stage renders' seed

  // ---- T5.4: audio clips (see the file comment) ----
  media::SamplePool& samplePool() noexcept { return *pool_; }
  // Spans that read silence because the disk thread was late, since the link was created. Any thread.
  uint64_t diskUnderruns() const;
  // T6.x-fix-warp (M6 review H2): Complex / Complex Pro voices that found no free stretcher and played as Tones (until
  // a retry got one), since the engine was made. Any thread.
  uint64_t stretchFallbacks() const;
  // Posts work to the UI thread (the window: an SDL user event): a finished sample load republishes the audio
  // sequences there. Null: flush() and playhead() pick finished loads up.
  void setUiPoster(std::function<void(std::function<void()>)> post);
  // UI thread: waits (at most the timeout) until every sample load requested so far has finished, then publishes the
  // audio sequences again if any did, and until the mips those publishes asked for are built (T5.x-perf-audio: a
  // render reads the same frames whatever the timing). flush() calls it. BR.X: and until the IR prep jobs are done.
  // False on timeout.
  bool waitForSamples(double timeoutSeconds = 60.0);
  // T5.7: starts loading a file a drag brings in (the views' sample preloader: ViewContext::setSamplePreloader), so it
  // is in the pool when the drop commits and plays at once. `absPath` is in doc::absoluteSamplePath form (the path a
  // later publish asks for). UI thread. BR25: one that is loaded already is loaded again when something has written to the
  // file since (its size and time, looked at on the loader's thread); what plays it gets the new one when it is there.
  void preloadSample(const std::string& absPath) { requestLoad(absPath, true); }
  // Whether the load of `absPath` has finished (successfully or not). Any thread (tests).
  bool sampleLoadFinished(const std::string& absPath) const;
  // The audio sequence image the link published last (owned by the engine's timeline; valid until the next publish).
  // UI thread (tests).
  const engine::AudioSequenceImage* audioImage() const noexcept { return lastAudio_; }

  static constexpr uint32_t kNoSlot = 0xFFFFFFFFu;
  // Event slots: MIDI and audio tracks the engine can play at once (T3.17-fix3, M3 review M5: was 128, silently). A track
  // beyond it is lowered without notes or clips and the status line names the limit.
  static constexpr uint32_t kEventSlots = 512;
  // Slot lookups (tests, tools; UI thread). kNoSlot when unknown. A tuning param's key names the slot of the
  // document's current table (paramSlotKey).
  uint32_t paramSlot(const std::string& key) const;
  uint32_t eventSlot(doc::TrackId track) const;
  // Tuning tables (see the file comment): the index into Resources::tunings of main tuning `id` as an EDO / a MOS, whichever
  // `def` is (the compile path: the running compile then holds that slot), or kTuningTables (no table); the slots in use
  // (held by the document, a compile or an image), and the shapes alive.
  static constexpr uint32_t kTuningTables = 256;
  uint32_t tuningTable(doc::TuningId id, const doc::TuningDef& def);
  uint32_t tuningTablesBuilt() const;
  uint32_t tuningShapesAlive() const;
  // The document's table of main tuning `id`, or null (none, or it is not of `def`'s kind) (tests, tools).
  const dsp::TuningTableView* tuningView(doc::TuningId id, const doc::TuningDef& def) const;

  // ---- Meta-module resources (TMM.2; docs/plans/MM.md "Table slots", "Voice taps") ----
  // The link owns every slot a meta instance's expansion reads: LowerOptions::metaSlotOf gives each (device, name
  // path, request index) a stable id (from 1; 0 = none, the engine's built-in default) for as long as the lowering
  // lists it in LoweredProject::metaResources, and the link creates the object the request asks for: a
  // dsp::FrameTableSlot (holding a one-frame sine at the link's rate until a table is published), a VoiceTap, a TapRing
  // or (SM.2) a dsp::SampleSlot (silent until refreshMetaSamples publishes the data's pinned sample into it). All
  // are Resources entries (frameTables / voiceTaps), kept alive by every image that reads them
  // (ProjectCompileOptions::keepAlive). Freed ids are reused in the order they were freed (FIFO), before fresh ones
  // (what a freed one held goes kFreedSlotSeconds after the compile without it: metaGone_). A Reset (New / Open) frees every
  // id: device ids restart per project, so none of the old project's slots is the new one's (TMM.13-fix1 H2). Taps: one group per voice group of a MIDI
  // track's polyphony, a record per engine block. Any thread (mutex_).
  static constexpr uint32_t kMetaSlots = 4096;
  static constexpr double kFreedSlotSeconds = 1.0;
  uint32_t metaSlot(doc::DeviceId device, std::string_view path, uint32_t index) const;  // 0: none
  // ---- Control curves (GU.1; pq/document/lower.h "Modulation wires") ----
  // A DRIVEN control's `curve` atom reads a dsp::CurveSlot the link owns: LowerOptions::curveSlotOf gives each (device,
  // param) a stable id (from 1; Resources::curves) while the lowering lists it in LoweredProject::curves; every compile
  // publishes the listed curves into them, and a param change of a driven control (ChangeSet Param: SetParamCurve of the
  // same class) publishes its new curve — no compile. The slot objects are kept alive by the images that read them
  // (keepAlive). An undriven control has none: its value is written as its param (the curve evaluated here).
  static constexpr uint32_t kCurveSlots = 4096;
  uint32_t curveSlot(doc::DeviceId device, std::string_view param) const;  // 0: none (tests)
  // AQ.8: a control a CABLE drives (LoweredProject::taps) also has a ring: how far its cables move it, for its knob's live
  // ring and ghost (readModulation below). It is signal-tap slot kRingSlotBase + the control's curve slot (LowerOptions::
  // ringSlotBase): made, kept by the images and given up with that. The engine writes it while somebody asks for it
  // (TapRing::ask).
  static constexpr uint32_t kRingSlotBase = kMetaSlots;
  // TMM.13-fix1 M12: bumps whenever the meta slots change (a compile's syncMetaSlots, a Reset): what metaSlot /
  // metaVoiceTap / metaFrameTable return can only differ after it moved. Any thread.
  uint64_t metaGeneration() const noexcept { return metaGen_.load(std::memory_order_acquire); }
  // TMM.13-fix1 M11 (tests): table refreshes run; data values hashed outside the link's mutex and under it.
  struct MetaRefreshStats {
    uint64_t refreshes = 0, hashes = 0, hashesLocked = 0;
  };
  MetaRefreshStats metaRefreshStats() const noexcept {
    return {metaRefreshes_.load(std::memory_order_relaxed), metaHashes_.load(std::memory_order_relaxed),
            metaHashesLocked_.load(std::memory_order_relaxed)};
  }
  std::shared_ptr<dsp::FrameTableSlot> metaFrameTable(doc::DeviceId device, std::string_view path, uint32_t index) const;
  // The tap of a VoiceTap request, or the tap of a FrameTable request's slot (what its wavetable_pos writes); null.
  std::shared_ptr<VoiceTap> metaVoiceTap(doc::DeviceId device, std::string_view path, uint32_t index) const;
  // TX.spectrum: the analysis tap of a SignalTap request (a Spectrum native engine's): kAnalysisTapChannels ×
  // kAnalysisTapFrames, written per engine block; null: none.
  std::shared_ptr<TapRing> metaSignalTap(doc::DeviceId device, std::string_view path, uint32_t index) const;
  // The device's analysis tap: a Spectrum native engine's (its face's).
  std::shared_ptr<TapRing> deviceAnalysisTap(doc::DeviceId device) const;
  // AP.6: the status a note device's stage writes for its panel (pq/core/note_stage_status.h: the lanes' current steps,
  // the pattern), one per note device of a published note chain, kept across republishes; null: none. UI thread.
  std::shared_ptr<const NoteStageStatus> noteStageStatus(doc::DeviceId device) const;
  // CV.2: what the face of Convolution Reverb engine `device` (its meta:convolver block) shows of its IR — the source's
  // envelope and length, the prepared IR's measured RT60 (pq/dsp/conv_irs.h ConvIrSummary), made where the IR is
  // prepared (the IR prep job) and stamped with meta::convolverIrKey of the data it was prepared from; null: none yet.
  // Any thread (a short lock).
  std::shared_ptr<const dsp::ConvIrSummary> convolverIr(doc::DeviceId device) const;
  // SL.3 (doc lower.h "Replicated groups"): what the convolution engines of engine block `device` hold — one engine per
  // lane instance (a Convolution Reverb or a Stereo Imager on N stereo lanes: N; else 1), each on a slot of its own
  // with its own history, all reading ONE prepared IR (dsp::ConvKernel: `kernels` 1, its bytes counted once). Tests and
  // diagnostics: call it without a compile thread, or while holdIrPrep(true) (it reads the slots' current engines).
  struct ConvolverMemory {
    uint32_t engines = 0;     // slots with an engine
    uint32_t kernels = 0;     // distinct prepared IRs among them
    size_t kernelBytes = 0;   // of the distinct IRs
    size_t historyBytes = 0;  // of every engine
  };
  ConvolverMemory convolverMemory(doc::DeviceId device) const;
  // BR.X tests: holds the IR prep thread (jobs wait, latest wins per slot) / lets it go; the preparations it has run.
  void holdIrPrep(bool hold);
  uint64_t irPrepsRun() const;
  // AP.7 (tests: Engine::setEventProbe): the event slot track `id` plays in; nullopt: none yet.
  std::optional<uint32_t> eventSlotOf(doc::TrackId id) const;
  static constexpr uint32_t kAnalysisTapFrames = 16384;
  // Posted to the UI thread (setUiPoster) after a compile that made new analysis taps (the views look again). Set once,
  // before the first compile.
  std::function<void()> onAnalysisTaps;
  // TMM.16: the instance's frame-table slot together with the params its live path applies (from the last lowering),
  // read under one lock (the Wavetable face draws the published table with those applied). Null slot: none.
  std::shared_ptr<dsp::FrameTableSlot> metaFrameTable(doc::DeviceId device, std::string_view path, uint32_t index,
                                                      std::vector<uint8_t>& modulated) const;
  // Publishes `table` (built for the link's sample rate) into the instance's frame-table slot: its readers crossfade
  // to it within 64 samples, no compile. The replaced table is retired through the link's reclaimer (the engine
  // timeline's audio thread is its reader). Errors: no such slot, a null table, another sample rate.
  Status publishFrameTable(doc::DeviceId device, std::string_view path, uint32_t index,
                           std::shared_ptr<const dsp::FrameTable> table);
  uint32_t metaSlotsInUse() const;
  // SM.2: the instance's sample slot (a Sampler's request `index`), or null.
  std::shared_ptr<dsp::SampleSlot> metaSampleSlot(doc::DeviceId device, std::string_view path, uint32_t index) const;
  // SM.6: the instance's grain tap (a Granular Sampler's request `index`, 2), or null: the face's GrainTapReader.
  std::shared_ptr<GrainTap> metaGrainTap(doc::DeviceId device, std::string_view path, uint32_t index = 2) const;
  // TMM.5: the instances' own tables. For every frame-table slot whose type builds one (meta::Type::frameTable), the
  // link derives a TableJob from the instance's state in the newest snapshot (its data, its baked params' values, its
  // settings, the link's rate) and, when the job's key differs from the one last requested for the slot, hands it to
  // its TableBuilder (one worker thread, below normal priority, newest wins per slot, identical specs share one
  // table). A finished table is published into the slot (a crossfade of kFrameTableFadeSeconds, never a compile) if the slot still
  // wants that key. Triggers: a MetaData change, a param change (a baked knob: fold / warp / sync go to the builder,
  // their runtime params are never read), every compile (a new instance, a setting such as the warp mode, a rate).
  // Offline renders wait for pending builds (renderOffline). Any thread but the audio thread.
  bool waitForMetaTables(double timeoutSeconds = 60.0);
  meta::TableBuilder::Stats metaTableStats() const;

  // What a tuning node table depends on besides the tuning's continuous values (T2.6-fix2): the shape (kind, n),
  // periods per equave, the mode as the root's chain position, the region hint.
  struct TableKey {
    dsp::TuningTableKind kind = dsp::TuningTableKind::Edo;
    int32_t n = 0;
    int32_t periodsPerEquave = 1;
    int32_t rootChain = 0;
    bool hasHint = false;
    dsp::TuningHint hint{};
    friend bool operator==(const TableKey& a, const TableKey& b) noexcept {
      return a.kind == b.kind && a.n == b.n && a.periodsPerEquave == b.periodsPerEquave &&
             a.rootChain == b.rootChain && a.hasHint == b.hasHint &&
             (!a.hasHint || (a.hint.perPeriodSize == b.hint.perPeriodSize && a.hint.lowCents == b.hint.lowCents &&
                             a.hint.highCents == b.hint.highCents));
    }
  };
  static std::optional<TableKey> tableKey(const doc::TuningDef& def);  // nullopt: no tuning signal

  // ---- views::TransportPort (UI thread) ----
  void play(Ticks from) override;
  void stop() override;
  void continuePlayback() override;
  void locate(Ticks tick) override;
  void setLoop(const views::TransportLoop& loop) override;
  views::PlayheadSnapshot playhead() override;
  // VS.26 (pq/app/playhead_clock.h): the position at the time of the frame being drawn. Everything playhead() does besides
  // (reports, takes, sleep) it does too.
  views::PlayheadSnapshot shownPlayhead() override;
  // The window loop, before every update: the time its frame is drawn for, seconds from now (ui::FrameClock). What is asked
  // in that update gets the position then; without one, the position now.
  void setFrameTime(double fromNow) noexcept;
  void auditionHz(float hz, float velocity, float durationMs) override;
  void auditionKey(uint32_t deviceId, int32_t key, float velocity, float durationMs) override;  // DR.1
  void releaseAuditions() override;
  void liveKey(int32_t equave, int32_t step, float velocity, bool on) override;  // T6.4: the computer keyboard
  // KB.1: the auto-armed MIDI track (Live's arm on select; 0: none): it listens and records as if armed.
  void setAutoArm(uint32_t trackId) override;
  uint32_t autoArm() const noexcept { return autoArm_; }
  bool captureMidi(Ticks insertMarker) override;  // T6.9: see "Capture MIDI" in the file comment
  std::string captureNote() const override { return captureNote_; }  // BR.AN
  void listenMidiNotes(bool on) override;          // TU.2b: see "Live input" in the file comment
  std::span<const views::LiveMidiNote> liveMidiNotes() override { return midiHeld_; }
  void panic() override;                          // M6 review L16: engine::Engine::panic
  // MX.19 (project_link_reset.cpp): TransportPort::resetDeviceState — the keys of every node the block, its members at
  // any depth and the cables into them lowered to (in each unit running its track), reset at the unit's next block
  // (engine::ProjectProgram::resetState). UI thread. Handed over at once unless a compile holds the compile path, then
  // by the next drain (the worker's, or flush()).
  bool resetDeviceState(uint32_t deviceId) override;
  // MX.19: what a reset of a block hands one unit: the keys of the block's own nodes, and of the nodes its signal
  // reaches downstream in that unit (reset only while the unit's output is non-finite: ProjectProgram "State reset").
  struct ResetKeys {
    uint32_t unit = 0;
    std::vector<uint64_t> own, downstream;  // sorted, disjoint
  };
  std::vector<ResetKeys> resetKeys(uint32_t deviceId);  // (tests) UI thread
  // T6.6 / T6.7: Record (see "Recording" in the file comment).
  void record(Ticks from) override;
  std::optional<Ticks> recordingTick() override;  // AR.1: see "Recording" in the file comment
  double outputLatencyMs() override;                 // T6.6: outputLatency() in ms
  double trackLatencyMs(uint32_t trackId) override;  // T6.6: the track's own latency, ms (see above)

  // ---- Live input (T6.4; see the file comment) ----
  // UI thread: the MIDI service's open ports (index = engine::LivePorts port, at most kLivePorts; "" = unused) and
  // their pitch-bend ranges in semitones (0: 2) and (VP.10) MPE modes (missing: Auto). AQ.15 (bit i: port i): `tracks` the
  // ports whose notes reach the tracks that listen, `remote` those whose controllers move what they are mapped to and can
  // be learned (Preferences → MIDI "Track", "Remote"); `tell` those whose next note is told in the status line, because it
  // reaches no track and nobody chose that (once per port name while the link lives; not a note that MIDI Map learns or
  // that moves what it is mapped to). The routes are rebuilt.
  void setLivePorts(std::vector<std::string> names, std::vector<float> bendSemitones,
                    std::vector<engine::LiveMpe> mpe = {}, uint32_t tracks = ~0u, uint32_t remote = ~0u,
                    uint32_t tell = 0);
  // AQ.15: the open ports a project means by a port's name (bit i: port i). The one of that name; if none has it, the one
  // that has it without the number at its end: that number only tells equal devices apart (midi_input.h
  // uniquePortNames), and which of them has which depends on what else is plugged in.
  uint32_t livePortsNamed(std::string_view name) const;
  // AQ.15: for a bug report: the open ports with what they do, and the notes held now (a note-on that no note-off
  // followed), with the port, channel and key they came from, their track and for how long. From the tracks' capture
  // rings: nothing is asked of the audio thread.
  std::string describeLiveInput() const;
  // BIGSET-1, UI thread (F12): the plugins that did not accept their saved settings, a line each ("" none).
  std::string describeRefusedPluginStates() const { return plugins_ ? plugins_->describeRefused() : std::string(); }
  const std::shared_ptr<engine::LivePorts>& livePorts() const noexcept { return livePorts_; }
  // The tracks the last published route image listens with (tests).
  uint32_t liveRouteTracks() const noexcept { return liveTracks_; }
  uint64_t liveRoutePublishes() const noexcept { return livePublishes_; }
  // T6.9: track `id`'s capture ring (null: it never listened). UI thread.
  const engine::CaptureRing* captureRing(doc::TrackId id) const;
  // TU.2b: the UI's MIDI-in note feed (see the file comment). feedMidiNote: the MIDI callback (port `port`'s thread);
  // wait-free, nothing while no view listens (but setLivePorts' `tell`: one note at a time). setMidiNoteNotify: called (any thread) on the first message after a
  // drain; must be thread-safe. drainMidiNotes: UI thread.
  void feedMidiNote(uint32_t port, const engine::RawMidi& m) noexcept;  // RT-safe
  void setMidiNoteNotify(void (*fn)(void*), void* user) noexcept {
    midiNotifyUser_.store(user, std::memory_order_relaxed);
    midiNotify_.store(fn, std::memory_order_release);
  }
  void drainMidiNotes();
  // ---- VP.9: control mappings (see "Control mappings" in the file comment) ----
  void setMidiLearn(bool on) override;  // UI thread
  // UI thread: the mappings' applied positions (engine::LiveInput::popControl) into the document — SetDeviceParam per
  // moved control, coalesced (one undo step per controller gesture: messages less than kControlGestureGap apart).
  // drainMidiNotes calls it; tests too. True when the document changed.
  bool pollControls();
  static constexpr double kControlGestureGap = 0.5;
  // Called (UI thread) with a delay in seconds: the shell runs drainMidiNotes then (a one-shot timer), so the document
  // follows a controller whose last message the engine had not processed yet when the feed was drained. Null: none.
  void setControlPollTimer(std::function<void(double)> fn) { controlTimer_ = std::move(fn); }
  uint32_t controlMappingsRouted() const noexcept { return static_cast<uint32_t>(controls_.size()); }  // tests
  // BR21.F (tests): how often a mapping's takeover was re-armed because its param moved by something else.
  uint64_t controlRearms() const noexcept { return controlRearms_; }

  // ---- views::MeterSource (UI thread) ----
  // True while the engine runs (it never sleeps while playing), and afterwards until every meter the views read has decayed
  // to the floor (T3.17-fix1, M3 review L13: the meters' last poll after a stop shows them falling, not frozen lit).
  // KB.3: also for kSignalWakeSeconds after any engine activity (signalActivity), so a poll made before the audio thread
  // has woken the engine (a block away; a suspended stream's restart + pre-roll: ≤ ~1.4 s) keeps polling.
  bool live() const noexcept override;
  // ---- KB.3: signal displays re-arm on engine activity ----
  // The views poll meters / cable glow / faces / cost labels only while the engine is live and stop when it sleeps; only
  // the transport used to re-arm them, so a computer-keyboard or MIDI note (or an audition) after a stop played with the
  // meters dark. Every engine wake() (Engine::setWakeListener) and every MIDI-in message (MidiInputService) calls
  // signalActivity: the first one after a live() / modulationLive() / costLive() returned false calls the notify
  // (`fn(user)`, once per such edge; the shell posts an SDL event and its handler calls ViewContext::signalWaking, the
  // views' view_change::kSignal). Any thread (the MIDI callback's: two atomics, the notify only on that edge); `fn` must
  // be thread-safe. Null: none.
  static constexpr double kSignalWakeSeconds = 2.0;
  void setSignalNotify(void (*fn)(void*), void* user) noexcept {
    signalNotifyUser_.store(user, std::memory_order_relaxed);
    signalNotify_.store(fn, std::memory_order_release);
  }
  void signalActivity() noexcept;
  void read(std::span<const doc::TrackId> ids, std::span<ui::MeterLevels> out) noexcept override;
  void resetClip(doc::TrackId id) noexcept override;

  // ---- views::ModulationSource (UI thread; T4.7) ----
  // How far the cables move the modulated controls asked for (AQ.8: their rings, "Control curves" above): the sweep since
  // this call's last (readModulation), the newest value (both). Asking keeps a ring written for about a second; the first
  // ask after a pause gives 0 (what the ring holds is old), the next poll the values.
  bool modulationLive() const noexcept override;
  void readModulation(std::span<const views::ModTarget> targets, std::span<views::ModSweep> out) noexcept override;
  void readModulationNow(std::span<const views::ModTarget> targets, std::span<views::ModSweep> out) noexcept override;

  // ---- views::project_patch::DeviceCostSource (UI thread; T4.13, src/app/src/project_link_cost.cpp) ----
  // One engine::CostMeter per unit schedule, bound to each of its images (interpreter, JIT) as it is published; off
  // (the default) the images only read the meter's flag per block. A reading is split among each member track's nodes
  // by T4.5's attribution (views::circuit::attributeCost): a device call `d<id>` gets its whole instance. A compile in
  // progress (compileMutex_ busy) makes a read return the last values instead of waiting.
  void setCostMetering(bool on) override;
  bool costLive() const noexcept override;
  void readDeviceCosts(std::span<const doc::DeviceId> devices, std::span<float> nsPerFrame) override;
  size_t costMeters();  // tests: the schedules (each with its meter) kept for their images
  // AF.1: what every track costs while it runs, in % of one core (engine::ProjectProgram::readCosts: the CPU meter's
  // unit, summed over the threads), smoothed over kTrackCostSeconds of running engine; always measured. A unit of
  // several tracks (a sidechain, a cable, a loop between them) is told in equal parts, `members` of them. A frozen
  // track's is its render's playback. UI thread; the last values while a compile holds the compile path, a topology
  // waits for the audio thread or the engine sleeps. Shadow tracks (RT.2) count for the track they repeat.
  struct TrackCost {
    doc::TrackId track;
    float percent = 0.0f;
    uint32_t members = 1;
    float steady = 0.0f;  // without what preemption adds (steady_cost.h): decide by this one, show the other
  };
  static constexpr double kTrackCostSeconds = 2.0;
  std::span<const TrackCost> readTrackCosts();
  // AF.1 (project_link_awake.cpp): why each MIDI / audio track must stay live, all reasons (0: it may sleep). UI thread;
  // empty while a compile holds the compile path or a topology waits: ask again. Walks only units that changed.
  struct TrackAwake {
    doc::TrackId track;
    uint32_t why = 0;        // bits of StayLive
    double settle = 0.0;     // s: what its feedback loops need to fade by 60 dB at most (a safe bound, often far too long)
    bool convolves = false;  // … plus its impulse response's length
    bool may() const noexcept { return why == 0; }
  };
  views::TransportLoop loop() const noexcept { return loop_; }  // UI thread: as the engine was told last
  std::span<const TrackAwake> readTrackAwake();
  uint64_t awakeWalks() const noexcept;  // graph walks made so far (tests)
  uint64_t unheardWalks() const noexcept;  // CP.6b: walks over every cable to tell who is heard, so far (tests)
  // After readTrackAwake: what the signal graph refused on `track` itself, one "reason: atom in device" each (a tooltip,
  // the survey). UI thread; empty while a compile holds the compile path.
  std::vector<std::string> awakeDetails(doc::TrackId track);
  // The tracks whose inside a view shows beyond the selected one (the open circuit's bands): appended by `f`.
  void setInsideShown(std::function<void(std::vector<doc::TrackId>&)> f) { insideShown_ = std::move(f); }
  // ---- AF.2 (project_link_sleep.cpp; docs/plans/AF.md): tracks that sleep, playing a render of themselves --------------
  // A state of the link: no undo step, nothing saved. UI thread. Nothing sleeps unless asked; needs LinkConfig::freeze.
  // requestSleep: false when the track must stay live (`why` says it). It is rendered, then sleeps while the transport
  // runs inside what was rendered and both sides agree; `asked` stays set until something touches the track, which uses the
  // request up (AF.3 asks again). requestWake: `urgent` false waits for the live side to agree with the render (10 s).
  enum class TrackSleepState : uint8_t { Live, Rendering, Ready /* rendered; it plays live */, Asleep, Waking };
  struct TrackSleep {
    TrackSleepState state = TrackSleepState::Live;
    bool asked = false;
    std::string why;            // it was refused, or what woke it
    SleepEnd end = SleepEnd::Woken;  // ... of which kind
    float progress = 0.0f;      // Rendering
    float differenceDb = 0.0f;  // the last sounding 50 ms both sides ran: difference / level
    SleepRenderStats stats;
    bool cached = false;        // the render was found, not made
    double renderSeconds = 0.0, buildMs = 0.0, clearMs = 0.0;  // what falling asleep cost in the background
    uint64_t frames = 0;        // of the render
    uint32_t channels = 0;
  };
  bool requestSleep(doc::TrackId track);
  void requestWake(doc::TrackId track, bool urgent);
  TrackSleep trackSleep(doc::TrackId track) const;
  // ---- AF.3 (project_link_autosleep.cpp): heavy tracks fall asleep by themselves (sleep_policy.h says which and when) -----
  // Off by default. UI thread, once a second with playhead(). None starts while a session records or backgroundHold.
  struct AutoSleep {
    bool on = false;
    float trackPercent = 0.3f;     // a track that costs this much of a core, once it played long enough (sleep_policy.h)
    float projectPercent = 40.0f;  // the load from which on the dearest go after 15 s, until a quarter less runs
    uint64_t diskBytes = kSleepDiskBytes;
    friend bool operator==(const AutoSleep&, const AutoSleep&) = default;
  };
  void setAutoSleep(const AutoSleep& a);  // off: what sleeps by itself wakes
  const AutoSleep& autoSleep() const noexcept { return autoSleep_; }
  // The CPU meter's reading over the time since the last call (%; < 0: none). Null: no load is known.
  void setEngineLoad(std::function<double()> fn) { engineLoad_ = std::move(fn); }
  // What the CPU meter would show with every track awake; < 0 while none sleeps.
  double awakeLoad() const;
  void holdBackgroundRenders(bool on);  // an export runs
  // AF.5: what waits, is rendered or wakes goes on whether or not anything reads the playhead or shows it: `fn` is asked for
  // one pollSleep() after that many seconds, again and again while there is such a track, else never. UI thread.
  void setSleepPollTimer(std::function<void(double)> fn) { sleepTimer_ = std::move(fn), armSleepPoll(); }
  void pollSleep();
  std::string sleepDir();
  std::optional<uint64_t> sleepDiskBytes() const { return freeze_ != nullptr ? freeze_->sleepBytes() : std::nullopt; }
  void countSleepRenders();             // for sleepDiskBytes, in the background
  // Every render no track plays, of this project or another open one; what plays one here wakes first, then its render goes.
  void clearSleepRenders();
  // The wires as the last lowering placed them (doc::wireStates; UI thread, after a structural change).
  std::span<const doc::WireState> wireStates() const noexcept { return wireStates_; }
  // WI.2 (docs/plans/RB.md D1, ARCHITECTURE "Cut wires"): why wire `w` is cut from the compile — the type error the
  // compiler blamed on it — or "" when it is not. Any thread.
  std::string wireError(doc::WireId w) const;

  // ---- FZ.2: frozen tracks (see "Frozen tracks" in the file comment) ----
  // What the track header shows (FZ.3): None (not frozen, or no freeze service), Rendering (queued / running, with
  // progress; also while a finished file loads), Ready (its render plays), Failed (plays live; `error`). Any thread.
  FreezeStatus freezeStatus(doc::TrackId track) const;
  // Bumps whenever any track's freeze status may have changed (renders queued, progress, results). Any thread.
  // FZ.3: also when a render's slot is published or dropped (frozenReady_: Rendering → Ready without a service change).
  uint64_t freezeGeneration() const noexcept {
    return (freeze_ ? freeze_->generation() : 0) + frozenReadyGen_.load(std::memory_order_acquire);
  }
  // The render track `track` plays now (Ready), or nullopt: FZ.4's flatten takes this file. UI thread.
  std::optional<FreezeService::Render> frozenRender(doc::TrackId track) const;
  // The clip slot the track plays its render from (what frozenSlotOf gives the lowering), or kNoSlot (live). Any thread.
  uint32_t frozenSlot(doc::TrackId track) const;
  // UI thread: waits until no render is queued or running (at most the timeout), takes the results, waits for their
  // samples and runs the compile that follows (flush). False on timeout. Tests, tools.
  bool waitForFreeze(double timeoutSeconds = 120.0);
  FreezeService* freezeService() noexcept { return freeze_.get(); }  // null without LinkConfig::freeze
  // The last compile's lowering (tests, tools). Takes the compile lock.
  std::shared_ptr<const doc::LoweredProject> lastLowering();

  // ---- VP.4: plugins (pq/app/plugin_pool.h; ARCHITECTURE "Plugin hosting") ----
  // UI thread: the plugins' main-thread turn — restarts, latency changes (a compile: a new PDC plan), editor edits
  // into the document (SetDeviceParam, one undo step per gesture). True: something changed. The app calls it on the
  // waker's event and on a 50 ms poll while plugins exist (pluginPollSeconds). BR25: while a gesture is open in the song (a
  // drag, a Transform preview) what a plugin says of its values (a preset that has finished loading) waits for its end
  // (ViewContext::applyFromBackground) and is then taken in as if it came then: never a part of the drag. But a plugin whose
  // own param the drag moves answers it (it rounds the value, or moves a param linked to it): that belongs to the drag.
  bool pumpPlugins();
  double pluginPollSeconds() const noexcept {  // (TB.4: once a second while parked)
    if (!plugins_ || !plugins_->needsPump()) return 0.0;  // (BIGSET-1: only switched-off ones: the waker starts it)
    return background_.load(std::memory_order_relaxed) ? 1.0 : 0.05;
  }

  // ---- TB.4: a project in the background (docs/plans/TB.md) ----
  // park(), UI thread: the output plays another project's engine from now on (AudioOutput::swapEngine was called). The
  // transport stops. The compile worker calls `released`, which returns once no device drives this engine any more
  // (AudioOutput::waitSwapped), and runs the engine into nothing until its tails are over (Engine::settle, at most
  // kSettleSeconds of audio): otherwise the rest of a tail would sound at the return. From then on nothing here polls:
  // compile results that need an audio thread wait for unpark, impulse responses likewise, plugins are pumped once a
  // second. Compiles, JIT builds and sample loads under way go on to their end.
  // unpark(), UI thread, BEFORE the output is given this engine again: ends a tail run (within a block) and publishes what
  // waited. Edits, saves and exports work in both states.
  static constexpr double kSettleSeconds = 15.0;
  void park(std::function<void()> released = {});
  void unpark();
  bool parked() const noexcept { return background_.load(std::memory_order_relaxed); }
  bool waitSettled(double timeoutSeconds);  // tests, tools: until the tail run of a park is over; false: timeout
  uint64_t workerWakeups() const noexcept { return workerWakeups_.load(std::memory_order_relaxed); }  // tests
  // Any thread: called by a plugin's request (HostRequests::Waker); set before the first document.
  void setPluginWaker(plugins::HostRequests::Waker w, void* user) noexcept {
    pluginWaker_ = w;
    pluginWakerUser_ = user;
    pluginMain_.setWaker(w, user);  // VP.4b: an offline render's call wakes the pump too
    if (plugins_) plugins_->setWaker(w, user);
    if (plugins_ && plugins_->size() > 0 && w != nullptr) w(user);  // (a project opened with plugins: start the poll)
  }
  // UI thread: every plugin's state written into `<dir>/plugins/` (a save), the keys by device.
  Result<std::vector<std::pair<doc::DeviceId, std::string>>> savePluginStates(const std::string& dir);
  // VP.4b, UI thread: every live plugin's state as it is now (an autosave, an export's start: Q330).
  PluginStates capturePluginStates() {
    return plugins_ ? plugins_->captureStates() : PluginStates{};  // (PB.8: a pending device's is its saved blob)
  }
  // PB.8, UI thread: the app presented a frame: the next pending plugin's turn to load (PluginPool "deferred").
  void pluginFramePresented() {
    if (plugins_) plugins_->framePresented();
  }
  // BIGSET-1, UI thread: whether the device's plugin is still on its way (its placeholder plays: a pass-through, a silent
  // instrument). False for one that is switched off, missing or there. SourceWatch::onPluginMade says when it has it.
  bool pluginLoading(doc::DeviceId d) const { return plugins_ && plugins_->pending(d); }
  size_t pluginsLoading() const noexcept { return plugins_ ? plugins_->pendingCount() : 0; }
  // VP.4b: the main-thread queue offline renders' plugin pools call through (LinkConfig::pluginMainThread); drained by
  // pumpPlugins, woken by the plugin waker. Made on the thread that creates the link (the app's main thread).
  MainThreadCalls& pluginMainThread() noexcept { return pluginMain_; }
  PluginPool* pluginPool() noexcept { return plugins_.get(); }  // tests

  // ---- MTS-ESP (VP.11; project_link_mts.cpp, pq/engine/mts_tables.h, pq/app/mts_esp.h) ----
  // The link's tables: the SOURCE (Project::mtsEspSource's key map, else the project's default tuning through the
  // default note input) as table 0; every instrument plugin in MtsEsp mode on a track whose key map differs gets a
  // table of its own (1 … 15, the tracks in document order; tracks with equal tables share one) and plays on that MIDI
  // channel (PluginPool::setMts); more than 15: table 0 (the device says so). Built while the master is registered or a
  // plugin is in MtsEsp mode (else none, no audio-thread work), on a Reset, a compile, a Param or a Meta change (maps
  // cached on the effective definition, its node table and the note input: a knob drag rebuilds nothing), and for a
  // new engine; published (Engine::mtsTables) only when a table changed.
  // UI thread: the master (null: none) and a change of its registration (Preferences): the tables are republished.
  void setMtsMaster(MtsEspMaster* master);
  void mtsMasterChanged();
  // The output every engine of this link writes (the master pushes it). Any thread.
  const std::shared_ptr<engine::MtsOutput>& mtsOutput() const noexcept { return mtsOut_; }
  // UI thread (tests, the device line): the table / MIDI channel of plugin device `d` (0: the default table) and
  // whether it fell back to 0 for want of a free channel; the tables the last image published.
  uint8_t mtsChannelOf(doc::DeviceId d) const;
  uint32_t mtsTablesPublished() const noexcept { return mtsTableCount_; }
  // VP.13a (review M13): an offline render of this link played MtsEsp plugins while its MTS-ESP tables moved: those
  // plugins heard the live master's (system-wide) table, not the render's. Export Audio says so.
  bool mtsTuningMoved() const noexcept { return mtsMoved_; }
  uint64_t mtsPublishes() const noexcept { return mtsPublishes_; }
  // What the device's line says about plugin `d` in MtsEsp mode ("" nothing); `wrong`: it does play wrong, not only may.
  std::string mtsProblem(doc::DeviceId d, bool* wrong = nullptr);
  // SW.B4 (UI thread; the idle poll calls it, tests may): when engine::Engine::nonFiniteBlocks() rose, the status line
  // names the tracks whose output went non-finite (their meter buses' BusLevel::nonFinite rose; a track before the
  // master) and that the device got silence there, and that Reset State on the block that blew up clears it. At most
  // once per 5 s. Returns the message ("" none this call).
  std::string reportNonFinite();

private:
  struct TuningTableEntry {
    doc::TuningId id;
    TableKey key;
    doc::TuningDef def;                    // the definition the table was built from
    std::optional<tuning::Tuning> built;   // `def` built (UI thread: the static Hz of the node's Degree notes)
    uint32_t slot = 0;                     // its index into Resources::tunings
    dsp::TuningTable table;                // its view points at live_[slot]
  };
  using EntryPtr = std::shared_ptr<const TuningTableEntry>;
  // One index into Resources::tunings (mutex_). `use` expires once nothing holds the slot; `entry` is its table until then,
  // `last` that table after it: an image that would still write it into the slot is not gone before `last` expires.
  using SlotToken = std::shared_ptr<const uint32_t>;  // the slot's index
  struct TuningSlotState {
    std::weak_ptr<const uint32_t> use;
    EntryPtr entry;
    std::weak_ptr<const TuningTableEntry> last;
    doc::TuningId id;  // invalid: another project's (a Reset)
  };
  // T7.16b (review M17): what one played clip's description was lowered from.
  struct SeqClipKey {
    const doc::NoteClip* clip = nullptr;
    const void* tuning = nullptr;  // sequenceKey's per-clip definition / node table
    const void* tempo = nullptr;   // the timeline node when the clip's lowering reads the tempo map (H5); else null
    doc::NoteInput keys;           // VP.1: a MIDI clip's: the track's note input (its keys' pitches); else the default
    friend bool operator==(const SeqClipKey&, const SeqClipKey&) noexcept = default;
  };
  struct SeqCacheEntry {
    const doc::Track* track = nullptr;
    std::vector<const void*> key;  // sequenceKey: the definitions (or node tables) its clips resolve in
    doc::Snapshot from;  // keeps `track` and the keyed definitions alive, so no address can be reused by a later node
    std::vector<EntryPtr> tables;  // … and the keyed tables
    std::vector<SeqClipKey> clips;  // per played clip, aligned with seqDescs_[slot].clips
    uint32_t slot = 0;              // its description is seqDescs_[slot]
  };

  explicit ProjectLink(const LinkConfig& config);
  Status init(const doc::Snapshot& initial);
  Status makeEngine();  // engine_ + compiler_ at cfg_.sampleRate
  // UI thread.
  void applyParams(const doc::Project& p, bool forceAll);
  std::shared_ptr<const doc::CablePlan> cablePlan(const doc::Project& p);  // VS.27: the view context's when `p` is its document
  // T4.1: a change of device params only (a knob drag): writes just those, O(changed params).
  void applyDeviceParams(const doc::Project& p, std::span<const doc::ParamRef> params);
  // T4.8: writes `value` to the slot linked to `key`, if the lowered patches declare it (no slot is allocated).
  void writeLinked(const std::string& key, float value);
  // onlyIfChanged: publish only when a track's description changed (after a tuning param change).
  void publishSequences(const doc::Project& p, bool onlyIfChanged = false);
  // GR.6 / GL.5: regionWarps_ for `p`, compiled again only when RegionWarps::keyOf(p) changed. True: recompiled.
  bool refreshRegionWarps(const doc::Project& p);
  void publishLiveRoutes(const doc::Project& p, bool force = false);  // T6.4 (project_link_input.cpp)
  void publishMtsTables(const doc::Project& p, bool force = false);   // VP.11 (project_link_mts.cpp)
  bool armed(const doc::Track& t) const noexcept;  // KB.1: armed by hand, or the auto-armed MIDI track
  bool lowerTrack(const doc::Project& p, const doc::TrackPath& path, const doc::Track& t, std::span<const SeqClipKey> keys,
                  std::span<const SeqClipKey> oldKeys, engine::TrackSequenceDesc& desc, bool hadOld);
  std::vector<const void*> sequenceKey(const doc::Project& p, const doc::TrackPath& path, const doc::Track& t,
                                       std::vector<EntryPtr>* tables = nullptr,
                                       std::vector<SeqClipKey>* clipKeys = nullptr) const;
  // UI thread: the tables of the snapshot's signal tunings become the held set (`fresh`: a Reset, build new ones even
  // for an unchanged key, in new slots); true when a tuning has another slot than before, or none, or first has one (its
  // number is in the patches: a compile). A table replaced behind its slot sets tablesMoved_ instead: the next
  // publishSequences takes it to the audio thread.
  bool updateTuningTables(const doc::Project& p, bool fresh = false);
  // The document's table of tuning `id`, null when that is of another kind than `def`: a compile of an older snapshot
  // finds the slot whatever the size is by now. Caller holds mutex_.
  const EntryPtr* tuningEntry(doc::TuningId id, const doc::TuningDef& def) const;
  void pruneTuningSlots();  // mutex_ held: slots nothing holds let go of their table
  // UI thread (T2.6-fix2). *slot: the table slot whose live inputs it drives (L18).
  const float** liveTap(const doc::Project& p, const doc::ParamRef& ref, uint32_t* slot = nullptr);
  void publishAutomation(const doc::Project& p, bool landed = false);
  // ---- VS.49: slots of a graph's own ----
  // An edit that asks for a compile may change a device's circuit and its values at once: the brush lets a band go and the one beside it
  // takes over its work. The graph that still plays must not hear such values without the new circuit, and no moment to tell them would be
  // right: the lanes are one image for the whole song, the graphs land unit by unit. So where such an edit tells the param of a device or a
  // cable something else than its slot was told (a value or a lane), the param gets another slot, which only the graphs from that compile
  // on are linked to. The old ones read theirs, which keeps what it was told; both are written at once, and what is heard between them is
  // the swap's crossfade (the new image's ramps and gains start at the new value: engine::UnitImage::schedule). What the edit does not change keeps
  // its slot, and a knob turned while the compile runs reaches the older ones too (followSlot).
  // Each graph that is still to be played has its own: the one that plays, each that is compiled and waits for its turn, the one that is
  // being compiled, and the newest document. What limits them: edits before the next compile begins share one, an edit that goes back to
  // what the graph before has gets that one's slot back, compiles come one after the other, and a slot is given back once no graph can read
  // it any more (dropOldSlots). Beyond kMostOldSlots an edit writes in place; of the lanes the newest document's go into the engine's image
  // first, then those of what plays, as far as there is room (publishAutomation). Mixer and tuning params are written in place, as before,
  // and what a note stage reads (an arpeggiator's Rate): it is published with the edit, not with the graph, and keeps the slots it was
  // built with.
  struct ToldLane {  // a lane as it was published
    uint32_t slot = 0;
    doc::LanePtr lane;
    doc::ParamRange range;
    uint32_t warpTrack = engine::kNoWarpTrack, shift = 0;
    bool splits = false;  // (splitsSlots(its key))
  };
  struct OldSlot {
    uint32_t slot = 0;              // what the graphs of the compiles since <= ask < until read (compilesAsked())
    uint32_t now = 0;               // the slot its param has instead; the same one: the newest document reads no such param; ~0u: its device is gone
    uint64_t since = 0, until = 0;
    ToldLane lane;                  // what goes on in it (lane.lane null: a value, which stands in the engine's params)
    double over = 0.0;              // when it was seen that no such graph plays any more
  };
  bool splitsSlots(const std::string& key) const { return (key.starts_with("dev") || key.starts_with("wire")) && stageParams_.count(key) == 0; }
  // Its param's key, "" while it plays nothing; `device`: what a device param's lane is of.
  std::string playedLane(const doc::Project& p, const doc::AutomationLane& lane, const doc::Device** device = nullptr) const;
  void splitLanes(const doc::Project& p);  // UI thread, first thing of such an edit: the lanes it changes, adds and takes away
  // UI thread: the slot of `key`, which has s, for something else than s was told (`was`: a lane, null: a value), namely `lane` or `value`.
  uint32_t splitSlot(const std::string& key, uint32_t s, const ToldLane* was, const doc::AutomationLane* lane, float value);
  // UI thread: s is told `value` by an edit without a compile: what the older graphs' slots of its param are to be told.
  std::vector<engine::Engine::ParamWrite> olderWrites(uint32_t s, float value, bool* any = nullptr);  // (`any`: there are such slots)
  bool followSlot(uint32_t s, float value);  // … and tells them; true: there are such slots
  bool dropOldSlots(uint64_t landed);        // UI thread: true: lanes went
  void clearOldSlots();                      // UI thread: no graph of before is left (a Reset, a new engine)
  // The slots compile `ask` links for its document's `keys`, all seen at one moment (locks mutex_: the UI thread moves params on meanwhile).
  std::vector<uint32_t> slotsForParams(std::span<const std::string> keys, uint64_t ask);
  uint32_t slotForParamLocked(const std::string& key);  // slotForParam, mutex_ held
  uint32_t newParamSlotLocked();                        // … kNone: there is none
  // AP.2 (lower.h "Note devices"): each MIDI track's note chain (doc::lowerNoteChains) → an engine::NoteStageChain on its
  // event slot (Engine::setNoteStages), only where its structure changed (a knob drag never republishes: its slot
  // plays it); a track whose chain went away publishes null. UI thread.
  void publishNoteStages(const doc::Project& p, bool reset = false);  // AP.8a: reset (New / Open) adopts nothing
  bool drumStagesTouched(const doc::Project& p, const doc::ChangeSet& c) const;  // DR.3 (project_link.cpp)
  void pruneBusValues(const doc::Project& p, bool reset);             // AP.8a (L8): deleted wires free their index
  doc::DeviceLoc deviceAt(const doc::Project& p, doc::DeviceId id) const;  // doc::findDevice; the context's index when `p` is its document (UI thread)
  void reportDelayedSends(const doc::Project& p);
  void reportMissingDevices(const doc::Project& p);  // UI thread (T4.1): the status line names a bypassed device  // UI thread: the status line names a newly delayed send
  void reportWires(const doc::Project& p);  // UI thread (T4.7): a newly delayed or refused wire, in the status line
  // FZ.2 (project_link_audio.cpp). UI thread.
  bool syncFreeze(bool reset);       // the service follows current_; true: renders changed (publishAudio)
  void takeFreezeResults();          // finished renders → publishAudio
  std::string freezeCacheDir();      // the project's folder, or the untitled document's
  void requestCompile();             // a structural compile of current_ (debounced like an edit)
  // BIGSET-1: ... because a plugin arrived. While more are on their way it waits until kPluginCompileSeconds after the last
  // compile (on the worker: the UI thread may stand in the next plugin's load); the last one's, or an edit's, does not.
  static constexpr double kPluginCompileSeconds = 1.0;
  void requestPluginCompile();
  void showPluginProgress(const std::string& text);  // UI thread: PumpResult::loading in the status line
  void releaseFrozenSlot(uint32_t track);  // mutex_ held
  // The tracks' meters: one program read of every metered bus (it restarts all of them) per tick (OPT A8), kept per bus; `out` gets
  // what came since the last drain before which each was read here: all readers of one tick get the same.
  void readLevels(std::span<const uint32_t> buses, std::span<engine::BusLevel> out);
  // AQ.21: makes the tempo image of a new timeline; publishAudio, which every caller calls after it, builds the clips
  // for it and hands over both, the clips first: the engine takes the two in one block (Timeline::publishAudio).
  void publishTempo(const doc::Project& p);
  void handOverTempo();
  void postTransport(const engine::TransportCommand& c);
  // T5.4 (project_link_audio.cpp). UI thread.
  // Publishes the audio sequence image when a description or a sample changed (force: always; a new engine).
  void publishAudio(const doc::Project& p, bool force = false);
  // OPT I9: gives back the memory of files that nothing plays and the song no longer names (publishAudio's end).
  void letGoOfSamples(const doc::Project& p);
  std::string samplePathOf(const doc::Project& p, doc::SampleId id);  // "" = missing
  void requestLoad(const std::string& path, bool check = false);
  void tellSamplesRead(std::span<const std::pair<std::string, std::string>> done);  // BR25: the song's entries for them (loadsDone_)
  // T5.x-perf-audio (Q151 item 1): decimated copies for a resident sample some clip reads faster than rate 2, built
  // on the loader thread (the player uses them from the block after they are published; until then it reads the
  // sample itself, at the stretched kernel's cost). AQ.19: also its copy at the engine's rate, for a clip that plays a
  // file of another rate at its own speed (the levels word names the job: project_link_audio.cpp).
  void requestMips(const media::SampleRef& s, uint32_t levels);
  // What the published image's samples need of the loader: those copies, and a sample back in memory that another project's
  // took it from (media::SamplePool::promote). At a publish and at unpark(): there without `evict`, only into free room, or
  // two projects at the budget's edge would take their samples from each other at every switch.
  void requestCopies(const engine::AudioSequenceImage& image, bool evict);
  void loaderMain();
  void takeLoadedSamples();       // UI thread: republish if loads finished
  // SM.2 (see "Meta-module resources"): publishes into every Sample slot what its instance's data names — the sample
  // resolved, loaded and pinned on the loader first (asked here, published on the next call: takeLoadedSamples), its
  // slices; silence while there is none (or it is missing, or refused: longer than 10 minutes, a status message).
  // Unchanged bindings publish nothing. UI thread (or the thread that runs the compiles when there is no compile
  // thread); scheduleSampleRefresh() gets it there from a compile.
  void refreshMetaSamples();
  void sweepMetaSamples();
  std::shared_ptr<const dsp::ConvIr> convBuiltin(dsp::ConvBuiltin k, double rate);  // CV.2: built-in k at `rate` (kept)
  // BR.X: a Convolution Reverb's IR prep (prepareIr, its summary, ConvEngine::build, setConvolver), off the UI thread:
  // refreshMetaSamples submits one job per slot — a newer one replaces a waiting one (latest wins: a run of data edits
  // prepares once per job the thread gets to) — and the IR prep thread runs it; without a compile thread (tests,
  // export) the caller runs it at once. The thread also sweeps slots whose new engine waits for a running fade
  // (SampleSlot::setConvolver) until it is in.
  struct ConvJob {
    uint32_t meta = 0;                      // the instance's meta slot id (its summary is kept while it is live)
    std::shared_ptr<dsp::SampleSlot> slot;
    std::shared_ptr<const void> owner;      // keeps ch alive (the published sample's pin)
    const float* ch[2]{};
    uint32_t channels = 0, frames = 0;      // 0 channels and builtin 0: silence
    double rate = 48000.0, engineRate = 48000.0;
    dsp::ConvBuiltin builtin{};             // ≠ 0: the built-in IR (no sample)
    dsp::ConvPrep prep;
    uint64_t key = 0;
    uint32_t device = 0;
    uint8_t imager = 0;        // SI.1: ≠ 0: a Stereo Imager's FIR pair (1 Linear, 2 Minimum) designed from `curve`
    std::vector<float> curve;  //       (meta::imagerPrepVector) instead of an IR
  };
  void submitConvJob(ConvJob job);
  void runConvJob(const ConvJob& job);
  // SL.3: the prepared IRs in use, by what they were prepared from — a job whose IR some engine already reads builds
  // only an engine (its history) on that kernel: the N lane instances of one Convolution Reverb, and any two reverbs
  // with the same IR and prep, share one. Held weakly (an IR no engine reads any more is gone); the IR prep thread's
  // (the caller's without one), like convEnv_.
  struct ConvKernelCache {
    uint64_t key = 0;        // meta::convolverIrKey of the binding, or the hash of an imager's curve vector
    uint8_t imager = 0;
    double engineRate = 0.0;
    const float* data = nullptr;  // the source's first channel (null: an imager, silence)
    uint32_t channels = 0, frames = 0;
    double rate = 0.0;
    std::weak_ptr<const void> owner;  // (the source is still the one `data` named)
    bool owned = false;
    std::weak_ptr<const dsp::ConvKernel> kernel;
    std::weak_ptr<const dsp::ConvFamily> family;        // BR.AA: an imager's (its Scale family) instead of `kernel`
    std::shared_ptr<const dsp::ConvIrSummary> summary;  // an IR's (null: an imager)
    uint32_t latency = 0;                               // an imager's
  };
  std::vector<ConvKernelCache> convKernels_;
  void convMain();
  dsp::ConvIrEnvelope convEnvelope(const float* const* ch, uint32_t channels, uint32_t frames, double rate,
                                   const std::shared_ptr<const void>& owner);
  void scheduleSampleRefresh();
  std::vector<std::pair<std::shared_ptr<dsp::SampleSlot>, bool>> unswept_;  // sweepMetaSamples (UI thread); second: it convolves
  std::atomic<bool> sampleRefreshDue_{false};
  void prefetchAt(Ticks tick);    // UI thread: streams for the clips under `tick` (and the loop start)
  void engageDisk(bool on);
  void reportDisk();              // UI thread: a burst of underruns names itself in the status line
  // Compile path (worker or flush()).
  // `serial`: the ViewContext's docSerial() of `s` (0: none): the lowering is handed to the context with it (EQ.4b).
  Status compileNow(const doc::Snapshot& s, uint64_t serial, uint64_t ask);  // `ask`: which of compilesAsked() it is
  // EQ.4b: a compile's lowering to the attached context (UI thread: directly without a compile thread, else posted).
  void handLowering(const doc::Snapshot& s, uint64_t serial, const std::shared_ptr<const doc::LoweredProject>& lowered);
  // WI.2: the cut set (wire id → why and the tracks of its ends: an edit of either re-tries it). compileNow works on a
  // copy and adds the wires the compiler's blames map to (cutBlamed); onDocumentChange drops entries (cutMutex_).
  struct CutWire {
    std::string message;
    doc::TrackId from, to;
  };
  using CutSet = std::map<uint32_t, CutWire>;
  bool cutBlamed(const doc::Project& p, const doc::LoweredProject& lp, CutSet& cut, std::vector<uint32_t>& added) const;
  void handWireErrors(const CutSet& cut, std::string status);  // to the attached context (as handLowering)
  // T6.2 (project_link_latency.cpp): a compile's compensation plan and the automation shift per param slot.
  struct LatencyJob {
    engine::CompensationPlan plan;
    std::vector<uint32_t> shift;
    std::vector<std::vector<engine::UnitInput>> inputs;  // T6.7: per unit, its track inputs (RT.2: one per member)
    std::vector<std::pair<uint32_t, uint32_t>> sourceOffsets;  // RT.2: (internal source, capture offset frames)
    std::vector<std::pair<uint32_t, float>> taps;  // VS.11: (SignalTap slot, TapRing::latency)
    std::vector<int32_t> delays;  // VS.15: per unit, its tracks' Track Delay, frames (empty: none)
  };
  // `lp`: the lowering the compiler just built (its trackIds name the partition's tracks: Track Delay, T6.6).
  LatencyJob planLatency(const doc::LoweredProject& lp);  // compile path (compileMutex_), after the build
  Status applyLatency(const LatencyJob& job);    // compile path, after the publishes it belongs to
  void takeLatencyShifts();                      // UI thread: republishes automation when the shifts changed
  void trimLanes();                              // UI thread (CP.8): … when lanes nothing reads any more are still rendered
  // RT.2: the internal capture sources' offsets into the recording service (kept: the first compile runs before it).
  void applySourceOffsets(std::vector<std::pair<uint32_t, uint32_t>> offsets);
  std::vector<std::pair<uint32_t, uint32_t>> sourceOffsets_;  // compile path (init before the worker)
  // T6.6 (project_link_latency.cpp), UI thread: the metronome's settings (RecordSettings) into the engine, and the
  // tracks' Track Delay: when one changed, the compile path plans again without a compile (latencyReplan_, picked up
  // by drainDeferred).
  void syncRecording(const doc::Project& p);
  void replanLatency();  // compileMutex_ held, nothing deferred: a new plan for the current layout (Track Delay)
  // A compile's result for the program, published in order (compileMutex_).
  struct Deferred {
    bool topology = false;
    engine::TopologyBuild topo;                      // topology
    std::unordered_map<uint32_t, uint32_t> meterMap;  // topology: track id → bus of its `out`
    std::unordered_map<uint32_t, uint32_t> levelMap;  // topology (BR.K): track id → the bus its meter reads
    std::vector<engine::UnitUpdate> units;           // otherwise: the changed units' images, in order
    // M4 review M3 (topology): schedules of continued heavy units whose JIT image replaces the interpreted one in
    // topo.units before the topology is published; drainDeferred stops at it while any is waited for.
    std::vector<std::shared_ptr<const graph::Schedule>> waiting;
    std::optional<LatencyJob> latency;               // T6.2: applied after the publishes above
  };
  // M4 review M1: a JIT image waiting for room (compileMutex_).
  struct ParkedJit {
    std::shared_ptr<const graph::Schedule> schedule;
    bool first = false, refine = false;
    std::unique_ptr<engine::ProgramImage> image;
  };
  enum class JitPublish { Published, Failed, Stale, NoRoom };
  // compileMutex_ held: publishes a JIT image of `schedule` into the unit running it, if there is room now (never waits).
  JitPublish publishJit(const std::shared_ptr<const graph::Schedule>& schedule, bool first, bool refine,
                        std::unique_ptr<engine::ProgramImage>& image);
  void parkImage(ParkedJit p);  // compileMutex_ held
  void notifyWorker();     // compileMutex_ may be held: wakes the compile worker for deferred / parked work
  // Publishes deferred_ front to back (compileMutex_ held). While the audio thread runs it waits (bounded) for the
  // room a publish needs; when it does not run (Engine::audioStopped), it stops at the first publish that needs it
  // and leaves the rest queued: ok() with `drained` false. An error drops the queue (a compile then rebuilds).
  Status drainDeferred(bool& drained);
  // MX.19: a reset asked for: the track holding the block and the document entities whose nodes it resets (sorted).
  struct ResetRequest {
    uint32_t track = 0;
    std::vector<uint32_t> entities;
  };
  ResetRequest resetRequest(uint32_t deviceId) const;  // UI thread (current_); entities empty: no such block
  // compileMutex_ held: the keys of the request per unit of the current compile.
  std::vector<ResetKeys> resetKeysLocked(const ResetRequest& r) const;
  bool drainResets();  // compileMutex_ held: hands the queued requests over; true: none left waiting
  void setError(std::string message);
  void toUi(std::function<void()> fn);      // BR22.M: compile path: runs fn on the UI thread (dropped with the link)
  Status compileFailed(const Error& e);     // BR22.M: compile path: counts, keeps and shows the error
  void compileWorked();                     // ... and takes it back once a compile has published
  std::string compileError_;                // compileMutex_: the error compileFailed set last, "" once a compile worked
  std::string compileStatus_;               // UI thread: what the status line was given for it
  // What of the newest document the engine does not play, one sentence each ("": it plays all). tellUnplayed (UI thread)
  // says a new one once in the status line, puts another number only where the last sentence still stands, and takes it
  // away once everything plays again; attach says what already holds.
  enum Unplayed : uint8_t { kUnplayedTracks, kUnplayedNotes, kUnplayedAudioTracks, kUnplayedAudio, kUnplayedLanes, kUnplayedAutomation, kUnplayedKinds };
  void tellUnplayed(Unplayed what, std::string sentence);
  void tellRefused(Unplayed what, const Status& s);  // an image that was not built or not taken: the one before it plays on
  static std::string tracksNotPlayed(uint32_t count, const char* kind, const std::string& first);  // kUnplayed...Tracks' sentence
  void sayUnplayed();  // what holds already, again (a view context attached, a project opened)
  std::array<std::string, kUnplayedKinds> unplayed_;
  void collectIdle();  // UI thread: collect() at most every 200 ms
  bool holdForJit(uint32_t unit, const std::shared_ptr<const graph::Schedule>& previous);  // compileMutex_ held
  void wantJit();  // compile path, compileMutex_ held: the schedules without a JIT image → the background compiler
  static void deliverJit(void* self, const engine::BackgroundJob& job, Result<std::unique_ptr<engine::ProgramImage>> img);
  static void beforeJit(void* self, const engine::BackgroundJob& job);
  void workerMain();
  uint32_t slotForParam(const std::string& key);  // allocates (mutex_); grows the engine's param block (M4)
  uint32_t paramSlotIfAny(const std::string& key) const;  // MD.5: the key's slot, kNone: it has none (never allocates)
  std::unordered_map<uint32_t, bool> wirePolarity_;  // MD.5: a Depth cable's polarity as its scale / offset were last written (UI thread)
  // M6 review L4: the slot key of lowered param `key` in project `p`. A tuning param ("tuning:<id>:<name>") gets one
  // slot per table slot ("…#t<slot>"): an EDO that becomes a MOS writes the new values into the new slot's params, which
  // only the images compiled with that slot read, so the playing image keeps its table AND its params until the new
  // one is published: no third pitch in between (Q?-TU.1-a). A new table behind the same slot (a MOS size with its
  // generator) writes them together with the sequence image that brings it (movedParams_); an edit that keeps the
  // table (a Generator drag) at once. Locks mutex_.
  std::string paramSlotKey(const doc::Project& p, const std::string& key) const;
  // UI thread (M4): written_ / automated_ cover slot s, and the engine's param ring the slots in use.
  void coverSlot(uint32_t s);
  // UI thread: writes `value` to slot `s` (no automation, unchanged values skipped); false: the ring was full.
  bool writeParam(uint32_t s, float value);
  uint32_t slotForTrack(doc::TrackId id);         // allocates (mutex_)

  // T4.13 (project_link_cost.cpp): the cost meters. Declared before engine_ so they outlive every image bound to them.
  struct CostState;
  struct CostStateDeleter {
    void operator()(CostState* s) const noexcept;
  };
  static CostState* newCostState();
  // AF.2 (project_link_sleep.cpp)
  struct Sleeper;
  struct SleepState;
  struct SleepStateDeleter {
    void operator()(SleepState* s) const noexcept;
  };
  static SleepState* newSleepState();
  std::unique_ptr<SleepState, SleepStateDeleter> sleep_{newSleepState()};  // UI thread
  Unheard unheard(const doc::Track& t) const;  // whyUnheard as the document and listening() are now, kept while they are
  struct FrozenPub;
  struct SleepJob {   // for the compile path: build the understudy, or clear the live side
    bool build = false;
    uint32_t track = 0;
    uint64_t serial = 0;
    uint32_t slot = 0;
    bool mono = false;
  };
  struct SleepAnswer {
    uint32_t track = 0;
    uint64_t serial = 0;
    bool built = false;
    std::string error;
    const graph::Schedule* of = nullptr;
    double ms = 0.0;
    bool delays = false;  // its circuit holds a second or more of sound (a delay line)
  };
  std::vector<SleepJob> sleepJobs_;        // mutex_
  std::vector<SleepAnswer> sleepAnswers_;  // mutex_
  doc::Snapshot loweredFrom_;              // compileMutex_: what lowered_ was made of
  void pumpSleep();                                  // UI thread: playhead()
  // AF.5: tells the views what each track's render does (ViewContext::renders), when that changed; `anew`: in any case.
  void tellRenders(bool anew = false);
  void armSleepPoll();
  std::function<void(double)> sleepTimer_;
  bool sleepPollArmed_ = false;
  void forgetFailure(uint32_t track);                // what failed is another track now (0: every one's)
  std::vector<std::pair<uint32_t, uint32_t>> sleepNever_;  // heavy ones that stay live, and why (kLastingReasons), likewise
  std::vector<uint32_t> sleepDue_;                   // whose turn has come (SleepPolicy::due), as of the policy's last tick
  void sleepOnChange();                              // before a document change is applied
  void sleepOnTransport(const engine::TransportCommand& c);  // before it is posted
  void wakeSleeper(Sleeper& s, bool urgent, std::string why, SleepEnd end = SleepEnd::Failed);
  void leaveSleep(Sleeper& s, bool urgent);
  void giveSleeper(Sleeper& s);
  void clearSleepers();
  struct AutoState;                                  // AF.3
  struct AutoStateDeleter {
    void operator()(AutoState* s) const noexcept;
  };
  static AutoState* newAutoState();
  std::unique_ptr<AutoState, AutoStateDeleter> auto_{newAutoState()};  // UI thread
  AutoSleep autoSleep_;
  std::function<double()> engineLoad_;
  bool backgroundHold_ = false, sleepClearing_ = false;
  void pumpAutoSleep();                              // UI thread: playhead()
  void forgetAutoSleep();
  void dropSleepers() noexcept;                      // the destructor's
  bool calmTurn(const Sleeper& s) const;
  uint32_t sleepUnit(doc::TrackId track) const;      // in the running layout
  void sleepSlots(const std::function<void(const FrozenPub&, Ticks from, Ticks to)>& add);  // publishAudio
  void postSleepJob(const SleepJob& j);
  void runSleepJob(const SleepJob& j);               // compile path
  std::string buildUnderstudy(const SleepJob& j, SleepAnswer& a);
  void clearLiveSide(doc::TrackId track);
  bool sleepDelayed(uint32_t unit) const;
  struct AwakeState;  // AF.1 (project_link_awake.cpp)
  struct AwakeStateDeleter {
    void operator()(AwakeState* s) const noexcept;
  };
  static AwakeState* newAwakeState();
  std::unique_ptr<AwakeState, AwakeStateDeleter> awake_{newAwakeState()};
  std::function<void(std::vector<doc::TrackId>&)> insideShown_;
  // compileMutex_. Returns the meter (null: none), which the image keeps alive (UnitImage::keepAlive).
  std::shared_ptr<const void> bindCost(engine::ProgramImage& image, const std::shared_ptr<const graph::Schedule>& schedule);
  LinkConfig cfg_;
  std::unique_ptr<CostState, CostStateDeleter> cost_{newCostState()};
  // T5.4: the sample pool and the reclaimer its demotions retire through (the timeline is a reader). Declared before
  // the engine: they outlive every image and voice that reads a sample.
  EpochReclaimer sampleReclaimer_{16};  // the engine(s), and who else reads frames (SamplePool::Reading: loader, renders)
  std::unique_ptr<media::SamplePool> pool_;
  struct LoadedSample {
    media::SampleRef ref;
    bool done = false;
    bool again = false;  // BR25: queued once more (`ref` plays on meanwhile)
    std::string error;
    // SM.2: a Sampler plays it: pinned resident on the loader (refreshMetaSamples asks; dropped when no Sampler wants
    // the path any more — the published slot entries hold their own references until they are retired).
    bool pinAsked = false, pinDone = false;
    uint32_t pinLevels = 0;  // OPT F4: the reduced copies the pin was asked with (a reverb reads none)
    media::PinRef pin;
    std::string pinError;
    double unnamedSince = -1.0;  // OPT I9: when letGoOfSamples first found it held here alone and named by nothing (< 0: it is not)
  };
  struct PinJob {
    std::string path;
    media::SampleRef sample;
    uint32_t levels = 0;
  };
  mutable std::mutex loadMutex_;
  std::condition_variable loadCv_;
  std::deque<std::string> loadQueue_;
  std::deque<std::pair<media::SampleRef, uint32_t>> mipQueue_;  // (sample, levels) for the loader (loadMutex_)
  std::deque<PinJob> pinQueue_;  // SM.2: samples to pin (loadMutex_)
  std::unordered_map<std::string, LoadedSample> loaded_;  // by absolute path (loadMutex_)
  std::vector<std::pair<std::string, std::string>> loadsDone_;  // BR25: (path, why it failed) the loader has looked at since takeLoadedSamples (loadMutex_)
  std::vector<std::string> samplesGone_;    // ... and of these the paths whose sample is another one than before (or none was)
  double samplesLookedAt_ = -1e9;           // UI thread: letGoOfSamples' last look
  bool checkSamples_ = false;               // UI thread: another song: its files may have changed since they were loaded
  uint32_t loadsPending_ = 0;
  bool loaderQuit_ = false;
  std::atomic<bool> samplesArrived_{false};
  std::thread loader_;
  std::function<void(std::function<void()>)> post_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);  // posted callbacks check it (the link may be gone)
  struct AudioCacheEntry {
    const doc::Track* track = nullptr;
    const void* tempo = nullptr;
    const void* tunings = nullptr;
    const void* samples = nullptr;
    uint64_t resolution = 0;
    doc::Snapshot from;  // keeps the keyed nodes alive (no address reuse)
    doc::AudioTrackDesc desc;
  };
  std::unordered_map<uint32_t, AudioCacheEntry> audioCache_;  // track id (UI thread)
  uint64_t resolution_ = 1;             // bumped when sample resolution changes what can play
  std::vector<std::pair<uint32_t, doc::AudioTrackDesc>> audioKey_;  // the last published descriptions, by slot
  std::vector<const void*> audioSamplesKey_;                       // ... and their samples
  const engine::AudioSequenceImage* lastAudio_ = nullptr;
  std::vector<doc::SampleResolution> resolved_;  // without a context: resolveSamples(LinkConfig::projectDir)
  const void* resolvedFor_ = nullptr;
  bool engaged_ = false;
  Ticks prefetchedAt_ = INT64_MIN;  // the tick the current prefetches are for
  uint64_t diskSeen_ = 0;
  double diskReported_ = -1e9;
  uint64_t nonFiniteSeen_ = 0;                                // SW.B4: Engine::nonFiniteBlocks() last seen
  double nonFiniteReported_ = -1e9;
  std::unordered_map<uint32_t, uint32_t> nonFiniteByTrack_;  // SW.B4: track id → BusLevel::nonFinite last seen
  std::shared_ptr<const doc::DeviceLibrary> devices_;
  std::vector<doc::DeviceId> missingReported_;   // UI thread: devices the status line named as missing
  // T6.4: live input (declared before engine_: every engine the link makes consumes these rings).
  // BR22.F (pq/core/tap_activity.h): shared by every tap made here and the engine: a display on screen keeps its signal.
  std::shared_ptr<TapActivity> tapActivity_ = std::make_shared<TapActivity>();
  std::shared_ptr<engine::LivePorts> livePorts_ = std::make_shared<engine::LivePorts>();
  // VP.11: MTS-ESP (declared before engine_: every engine writes the output).
  std::shared_ptr<engine::MtsOutput> mtsOut_ = std::make_shared<engine::MtsOutput>();
  MtsEspMaster* mtsMaster_ = nullptr;
  struct MtsCacheEntry {
    const void* def = nullptr;    // the effective TuningDef (kept alive by `from`)
    const void* table = nullptr;  // the node table entry (null: static)
    doc::NoteInput input;
    doc::Snapshot from;
    EntryPtr held;
    engine::MtsTableDesc desc;    // keys and view (the param slots are looked up at each publish)
    doc::TuningId tuning;         // eff.main
    bool edo = false;
    std::string name;             // the tuning's name (the master's scale name)
  };
  std::unordered_map<uint32_t, MtsCacheEntry> mtsCache_;  // track id (0: the default tuning); UI thread
  std::vector<engine::MtsTableDesc> mtsPublished_;        // what the current image holds (UI thread)
  bool mtsHasImage_ = false;
  std::map<uint32_t, std::pair<uint8_t, bool>> mtsDevices_;  // MtsEsp plugin device → (channel, fell back)
  uint32_t mtsTableCount_ = 0;
  bool mtsMoved_ = false;  // VP.13a: mtsTuningMoved
  // VP.13a (review M13): renderOffline / settleOffline pump an offline link's plugin pool between chunks.
  struct OfflinePump {
    explicit OfflinePump(ProjectLink& l);
    ~OfflinePump();
    OfflinePump(const OfflinePump&) = delete;
    OfflinePump& operator=(const OfflinePump&) = delete;
    ProjectLink& link;
    bool set = false;
  };
  int64_t offlinePumped_ = std::numeric_limits<int64_t>::min() / 2;  // the engine frame of the last offline pump
  uint64_t mtsPublishes_ = 0;
  const MtsCacheEntry* mtsEntry(const doc::Project& p, const doc::Track* t, const doc::Snapshot& snap);
  std::array<std::string, engine::kLivePorts> livePortNames_;
  std::array<float, engine::kLiveSources> liveBend_{};
  std::array<engine::LiveMpe, engine::kLiveSources> liveMpe_{};  // VP.10
  std::array<uint32_t, engine::kLiveSources> livePortSerial_{};  // VP.10: bumped when an index gets another port
  uint32_t livePortTracks_ = ~0u, livePortRemote_ = ~0u;         // AQ.15: setLivePorts' `tracks`, `remote`
  void tellUnplayedNote(uint32_t note);     // UI thread (AQ.15, setLivePorts' `tell`)
  std::atomic<uint32_t> tellPorts_{0};      // the ports to tell of (bit i: port i), read by their threads
  std::atomic<uint32_t> unplayedNote_{0};   // a port's note for the drain: 1 << 31 | port << 16 | channel << 8 | key; 0: none
  std::vector<std::string> toldPorts_;      // UI thread: the names already told
  struct LiveCacheEntry {
    const void* def = nullptr;    // the effective TuningDef (keeps its address: `from` holds it)
    const void* table = nullptr;  // the node table entry its static Hz resolve in (null: none)
    doc::NoteInput input;
    std::vector<doc::TuningId> signals;
    doc::Snapshot from;
    EntryPtr held;
    std::vector<engine::LivePitch> keys, keyboard;
    uint32_t sources = 0;  // TU.2b: the route's sources and channel (as LiveTrackDesc) at the last publish
    uint8_t channel = 0;
  };
  std::unordered_map<uint32_t, LiveCacheEntry> liveCache_;  // track id (UI thread)
  // TU.2b: the UI's MIDI-in note feed (see the file comment).
  bool routeMidiNote(const engine::RawMidi& m);  // UI thread: true when midiHeld_ changed
  void discardMidiNotes() noexcept;              // UI thread: empties the rings
  std::unique_ptr<engine::LivePorts> midiFeed_ = std::make_unique<engine::LivePorts>(256);
  std::atomic<bool> midiFeedOn_{false};
  std::atomic<bool> midiFeedIdle_{true};  // drained since the last notify: the next message notifies
  std::atomic<void (*)(void*)> midiNotify_{nullptr};
  std::atomic<void*> midiNotifyUser_{nullptr};
  int32_t midiListeners_ = 0;                              // UI thread
  std::array<uint64_t, engine::kLivePorts> midiOverflow_{};  // UI thread: the rings' overflow counts seen
  std::vector<views::LiveMidiNote> midiHeld_;              // UI thread
  // VP.9: control mappings (project_link_input.cpp). The route image's mappings (tag = ControlEntry::tag), their shared
  // states by target, and the UI side of following them.
  struct ControlEntry {
    doc::ParamRef target;
    std::string param;
    uint32_t slot = 0xFFFFFFFFu;
    uint32_t tag = 0;
    float lastSeen = std::numeric_limits<float>::quiet_NaN();  // the document's position at the last sync
    float followed = std::numeric_limits<float>::quiet_NaN();  // the position the controller last put there
    // BR21.F: the VALUE the controller last wrote (a device param: its position). A non-device param's lane law can
    // move with the value (a MOS generator's span follows its region hint), so the document is compared in value.
    double followedValue = std::numeric_limits<double>::quiet_NaN();
    std::shared_ptr<engine::ControlState> state;
    views::ParamDisplay display;  // MM.1: a non-device param's lane law (its position ↔ its value)
  };
  // MM.1: where a mapping's position lives (project_link_input.cpp controlTarget).
  struct ControlTarget {
    float position = 0.0f;       // the param's position now
    uint32_t slot = kNoSlot;     // its project param slot (kNoSlot: the document alone)
    bool curved = false;         // the slot holds curve(position)
    dsp::Curve curve;
    views::ParamDisplay display;
  };
  std::optional<ControlTarget> controlTarget(const doc::Project& p, const doc::ControlMapping& m) const;
  void controlDescs(const doc::Project& p, std::vector<engine::LiveControlDesc>& out);  // also fills controls_
  void syncControlPositions(const doc::Project& p);  // a position that moved elsewhere re-arms takeover
  std::vector<ControlEntry> controls_;
  std::vector<engine::LiveControlDesc> publishedControls_;  // what the image holds (compared for a republish)
  std::map<std::string, std::pair<uint32_t, std::shared_ptr<engine::ControlState>>> controlStates_;  // by mapping (L12)
  uint64_t controlRearms_ = 0;  // BR21.F (tests)
  uint32_t nextControlTag_ = 1;
  std::atomic<bool> midiLearn_{false};
  std::atomic<bool> controlsMapped_{false};  // a mapping is routed: the feed wakes the UI for controller messages
  double controlLastMsg_ = -1e9, controlLastFollow_ = -1e9;
  uint64_t controlGesture_ = 0;
  double controlTimerDue_ = -1e9;
  std::function<void(double)> controlTimer_;
  struct CaptureState {  // T6.9: a track's capture ring and how far Capture MIDI took its notes
    std::shared_ptr<engine::CaptureRing> ring;
    uint64_t mark = 0;
  };
  std::unordered_map<uint32_t, CaptureState> capture_;  // track id (UI thread)
  std::string captureNote_;  // BR.AN: CapturePlan::note of the last capture (UI thread)
  std::vector<uint64_t> liveRouteKey_;                      // what the published image routes (UI thread)
  const void* liveEngine_ = nullptr;                        // the engine it was published to
  uint32_t liveTracks_ = 0;
  uint32_t autoArm_ = 0;  // KB.1: setAutoArm
  // KB.2: what the published routes' live clips were resolved from (publishLiveRoutes): the clip view's clip and the
  // span of the playhead / start marker over which every listening track's live clip stays (doc::LiveClip::from / to).
  doc::ClipRef liveEdited_{};
  Ticks liveFrom_ = std::numeric_limits<Ticks>::min(), liveTo_ = std::numeric_limits<Ticks>::max();
  Ticks liveClipAt() const noexcept;  // the playhead while playing, else the start marker (ViewContext::liveClipAt)
  void followLiveClips();             // re-publishes when the clip view's clip or the position left the span
  uint64_t livePublishes_ = 0;
  // VP.4: the plugin instances (declared before the engine: destroyed after it, so no block calls a gone slot).
  std::unique_ptr<PluginPool> plugins_;
  plugins::HostRequests::Waker pluginWaker_ = nullptr;
  void* pluginWakerUser_ = nullptr;
  MainThreadCalls pluginMain_;  // VP.4b
  uint64_t pluginGesture_ = 0;
  void tellRefusedStates();       // BIGSET-1: once all are loaded: which plugins did not accept their saved settings
  bool pluginEditsIn_ = false;    // BIGSET-1: pumpPlugins writes a plugin's own edits into the document
  std::string pluginProgress_;  // BIGSET-1: what showPluginProgress put into the status line ("": nothing), and what was there
  std::pair<std::string, views::StatusAction> statusBefore_;
  std::pair<uint32_t, uint32_t> pluginOpenGesture_{0, 0};  // PB.7: (device, param) of the gesture open now
  struct PluginEdit {
    doc::DeviceId device;
    uint32_t param = 0;
    double value = 0.0;
    plugins::ParamEdit::Kind kind = plugins::ParamEdit::Kind::Value;
    std::optional<double> was;  // the song's value when it came (none: not set)
  };
  bool takePluginEdit(doc::DocumentStore& store, const PluginEdit& e);  // true: the song changed
  void keepPluginEdit(PluginEdit e);                                    // BR25: until the open gesture has ended
  void takeLatePluginEdits();
  // BR25: those kept, in order. A param is in it once however often it is turned (one gesture with the last value), so it
  // never grows past three per param.
  std::vector<PluginEdit> pluginLate_;
  std::unordered_map<uint64_t, std::array<size_t, 3>> pluginLateAt_;  // (device << 32 | param) -> 1 + place in pluginLate_, by Kind (0: none)
  std::string pluginDir() const;  // the project's folder (the plugins' saved states)
  std::unique_ptr<engine::Engine> engine_;
  // AP.2: the note chains the engine plays (publishNoteStages) and the event slot each went to. UI thread.
  struct PublishedNotes {
    doc::LoweredNoteChain chain;
    uint32_t slot = 0;
    std::vector<NoteStageBoxes> boxes;  // AP.2b / DR.3: per stage, where a tuning edit's tables / a new drum image go
  };
  std::vector<PublishedNotes> noteChains_;
  std::unordered_map<uint32_t, std::shared_ptr<NoteStageStatus>> noteStatus_;  // AP.6: by device id. UI thread
  // CV.2: the built-in IRs at the engine rate (generated once each, on first use), and each convolver's IR summary
  // by device id (convIrMutex_).
  std::mutex convBuiltinMutex_;  // BR.X: the IR prep thread's (and the caller's without one)
  std::array<std::shared_ptr<const dsp::ConvIr>, dsp::kConvBuiltinCount> convBuiltins_{};
  double convBuiltinRate_ = 0.0;
  // BR.X: the IR prep thread's queue (convMutex_), the slots it sweeps for a waiting engine and its envelope cache
  // (its own).
  mutable std::mutex convMutex_;
  std::condition_variable convCv_;
  std::vector<ConvJob> convJobs_;
  bool convQuit_ = false, convBusy_ = false, convHold_ = false;
  bool convParked_ = false;  // TB.4: parked: no sweeps (a waiting engine waits for the audio thread)
  uint64_t convRuns_ = 0;
  std::thread convThread_;
  std::vector<std::shared_ptr<dsp::SampleSlot>> convWaiting_;
  struct ConvEnvCache {
    std::weak_ptr<const void> owner;  // (expired: the data may be gone, the entry is stale)
    const float* data = nullptr;
    uint32_t channels = 0, frames = 0;
    double rate = 0.0;
    dsp::ConvIrEnvelope env;
  };
  std::vector<ConvEnvCache> convEnv_;  // the newest last, at most a few
  mutable std::mutex convIrMutex_;
  std::unordered_map<uint32_t, std::shared_ptr<const dsp::ConvIrSummary>> convIr_;
  uint32_t noteEpoch_ = 0;  // AP.8a (M9): bumped per project reset; in the high half of every published stage's key
  std::mutex busValueMutex_;
  std::unordered_map<uint32_t, uint32_t> busValueOf_;  // AP.2b: wire id → bus value index
  std::vector<uint32_t> busValueFree_;                 // AP.8a (L8): indices of deleted wires, reused first
  uint32_t busValueNext_ = 0;
  std::unique_ptr<engine::ProjectCompiler> compiler_;
  std::shared_ptr<const doc::LoweredProject> lowered_;  // compile path (EQ.4b: shared with the response displays)
  doc::Snapshot current_;                        // UI thread: the snapshot the engine follows

  // Slots (mutex_).
  mutable std::mutex mutex_;
  std::unordered_map<std::string, uint32_t> paramSlots_;
  std::vector<uint32_t> freeParams_;
  std::vector<OldSlot> oldSlots_;       // VS.49 (mutex_; it grows and shrinks on the UI thread alone)
  std::vector<uint32_t> spareParams_;   // what dropOldSlots gave back: the next ones
  std::atomic<uint64_t> taken_{0};      // the newest compile that has begun (written with mutex_)
  std::atomic<uint64_t> refused_{0};    // up to that compile units may play an image though its publish was refused at a later unit
  bool editing_ = false;                // an edit replaces the snapshot that waits: no compile begins with it any more
  std::unordered_map<uint32_t, uint32_t> trackSlots_;  // track id → event slot
  std::vector<uint32_t> freeSlots_;               // FIFO: the least recently freed first
  std::unordered_map<uint32_t, uint32_t> meterBus_;    // track id → bus index of its `out` in the published layout
  // BR.K: track id → the bus its meter reads (its `meter` export: before the mute / solo gate; the master's `out`).
  std::unordered_map<uint32_t, uint32_t> levelBus_;
  uint64_t layoutSerial_ = 0;                         // bumped with every new bus map (readLevels drops its pending)
  // SW.P1: a consumer's last query (readModulation's, readModulationNow's) resolved to curve slots (0: no ring) at
  // ringSerial_: the rings and the ghosts ask for the same targets every frame; a string key built and hashed per target
  // per frame was a sixth of the UI thread's busy time while playing.
  struct ModQuery {
    std::vector<views::ModTarget> targets;
    std::vector<uint32_t> slots;
    uint64_t serial = 0;
  };
  ModQuery modQuery_[2];     // UI thread
  uint64_t ringSerial_ = 1;  // moves when a control gets a ring or gives it up
  const std::vector<uint32_t>& ringSlotsLocked(ModQuery& q, std::span<const views::ModTarget> targets) const;
  views::ModSweep readRingLocked(uint32_t slot, bool sweep, bool asleep);
  uint32_t nextParam_ = 0, nextSlot_ = 0;
  uint32_t paramCapacity_ = 0;  // M4: the engine's param block (grows: reserveProjectParams)
  bool paramsExhausted_ = false;  // kMaxProjectParams reached (the status line says so once)
  bool paramsReported_ = false;   // UI thread
  // Tuning tables (mutex_; see the file comment). tuningViews_ (= resources_.tunings) are the addresses of slotViews_, the
  // same for the link's life. slotViews_[i] is written by this link while nothing names slot i (no image, no published
  // sequence), afterwards by the audio thread only (engine::TuningSwap); live_[i] is the audio thread's (automation taps).
  std::vector<EntryPtr> held_;                                        // the current document's tables
  std::vector<SlotToken> heldUse_;                                    // ... and their slots
  std::unordered_map<uint32_t, SlotToken> compileHeld_;              // the last compile's (+ the running one's)
  std::unordered_map<uint32_t, SlotToken> jobHeld_;                  // the running compile's
  std::array<TuningSlotState, kTuningTables> slots_;
  std::array<dsp::TuningTableView, kTuningTables> slotViews_{};
  std::vector<std::pair<uint64_t, std::weak_ptr<const dsp::TuningShape>>> shapes_;  // (kind, n) → shape
  std::array<const dsp::TuningTableView*, kTuningTables> tuningViews_{};
  std::array<dsp::TuningLiveInputs, kTuningTables> live_{};
  // M4 review L18: the table slots whose live inputs the last published automation image drives (UI thread); a slot is
  // not given to a new table while it is in here.
  std::array<uint8_t, kTuningTables> tapped_{};
  // TMM.2: meta-module resource slots (mutex_; see "Meta-module resources"). Ids index metaSlots_ and the two view
  // arrays the Resources span (fixed arrays: an entry is written before any lowering can name its id).
  struct MetaSlot {
    meta::ResourceKind kind = meta::ResourceKind::FrameTable;
    std::shared_ptr<dsp::FrameTableSlot> table;
    std::shared_ptr<VoiceTap> tap;  // the VoiceTap, or the frame-table slot's own tap
    std::shared_ptr<TapRing> ring;  // TX.spectrum: a SignalTap request's analysis tap
    bool live = false;              // an instance holds the id (else it is free, its objects in metaGone_ or freed)
    // TMM.5: what the slot's table is built from (frame-table slots of a type with Type::frameTable).
    const meta::Type* type = nullptr;
    doc::DeviceId device;
    std::string path;
    uint32_t index = 0;
    // SL.5: the lane instance it serves of a replicated group of `lanes` lanes (0 / 0: the engine itself): its data is
    // that lane's record (doc::metaLaneData), resolved again from each newer document without a compile.
    uint32_t instance = 0, lanes = 0;
    uint64_t wanted = 0;     // the key of the job last submitted (0: none)
    // TMM.16: the keys of the jobs submitted most recently for this slot (a ring). A delivered table is published when
    // its key is one of them: the builder delivers per slot in submission order, so a table for an older state that
    // arrives while a newer job is pending (a drag whose steps come faster than its previews build) is still closer to
    // the newest state than what plays — dropping it left the audio unchanged until the drag stopped. A table whose
    // key is not among them (an id given to another instance, a rate change) is dropped.
    static constexpr uint32_t kRecentKeys = 256;
    std::vector<uint64_t> recent;
    uint32_t recentHead = 0;
    meta::DataPtr data;      // the data last hashed, and its hash (data values are immutable: hashed once each)
    uint64_t dataHash = 0;
    std::vector<uint8_t> modulated;  // TMM.8: the params its live path applies (not baked), from the last lowering
    // SM.2: a Sample request's slot and what was last published into it (the resolved path, the binding, the rate).
    std::shared_ptr<dsp::SampleSlot> sample;
    std::string samplePath;
    meta::SampleBinding binding;
    double sampleRate = 0;
    bool samplePublished = false;
    uint32_t stretchLanes = 0;  // SM.5: the stretchers its lowering asks for (0: none)
    bool convolve = false;      // CV.1: the slot carries a convolution engine (built after each publish)
    uint8_t imager = 0;         // SI.1: that engine is a Stereo Imager's FIR pair (1 Linear, 2 Minimum; 0: an IR)
    std::shared_ptr<GrainTap> grainTap;  // SM.6: a GrainTap request's tap (hung on its instance's sample slot)
  };
  using MetaKey = std::tuple<uint32_t, std::string, uint32_t>;  // device, path, request index
  uint32_t metaSlotFor(doc::DeviceId device, std::string_view path, uint32_t index);  // compile path (allocates)
  uint32_t metaIdLocked(doc::DeviceId device, std::string_view path, uint32_t index) const;  // mutex_ held
  // TMM.13-fix1 M11 (tests): refreshMetaTables runs, data values hashed outside mutex_, and under it (a race).
  std::atomic<uint64_t> metaRefreshes_{0}, metaHashes_{0}, metaHashesLocked_{0};
  std::atomic<uint64_t> metaGen_{1};  // TMM.13-fix1 M12 (metaGeneration)
  bool metaReset_ = false;  // TMM.13-fix1 H2: a Reset arrived; the next compile drops every slot first (mutex_)
  void resetMetaSlotsLocked();  // mutex_ held
  // TMM.8-fix: the frame-table slots the last syncMetaSlots made (compile path). TMM.13-fix1 H4: the compile waits for
  // these slots' first tables only (TableBuilder::waitFor), not for the whole builder.
  std::vector<uint32_t> metaFresh_;
  bool tapsFresh_ = false;  // TX.spectrum: the last syncMetaSlots made a new analysis tap (compile path)
  void syncMetaSlots(const std::vector<doc::LoweredProject::MetaResource>& resources);  // compile path, after lower
  // SM.5 (compile path, after syncMetaSlots): the stretchers of the Samplers that play Complex / Complex Pro (their
  // Sample request's `stretch`): a stretcher per voice lane of the instance's track (voiceGroupsFor(its polyphony) ·
  // 8), built before any image of the lowering is built, freed when no request asks; ensureStretch (also after a
  // sample publish, on the UI thread: the channel count follows the sample) builds, keeps or frees one slot's, one
  // caller at a time (stretchMutex_: it reads the bank the other could replace and free).
  void syncMetaStretchers(const doc::LoweredProject& lp);
  void ensureStretch(dsp::SampleSlot& slot, uint32_t lanes);
  std::mutex stretchMutex_;
  std::shared_ptr<const dsp::FrameTable> metaDefaultTable();                            // mutex_ held
  VoiceTapConfig metaTapConfig() const;
  // TMM.5: submits a build for every frame-table slot whose job key changed (metaDoc_; takes mutex_).
  void refreshMetaTables(bool onUi = false);  // OPT I10: `onUi`: the caller is the UI thread (deviceAt)
  void deliverMetaTable(uint32_t id, uint64_t key, std::shared_ptr<const dsp::FrameTable> table);  // builder thread
  // Publishes into a frame-table slot and remembers it until collect() has trimmed what a drag left on its chain
  // (FrameTableSlot::trim). Any non-RT thread.
  void publishTable(const std::shared_ptr<dsp::FrameTableSlot>& slot, std::shared_ptr<const dsp::FrameTable> table);
  void trimTables();
  std::mutex tableTrimMutex_;
  std::vector<std::weak_ptr<dsp::FrameTableSlot>> tableTrim_;  // tableTrimMutex_
  doc::Snapshot metaDoc_;  // the newest snapshot the link was given (mutex_): what tables are built from
  std::map<MetaKey, uint32_t, std::less<>> metaIds_;
  std::vector<MetaSlot> metaSlots_ = std::vector<MetaSlot>(kMetaSlots);
  std::vector<uint32_t> metaTouched_;  // ids this lowering named (compile path)
  std::deque<uint32_t> metaFree_;
  std::vector<uint32_t> metaDead_;  // ids freed since a compile last published: their objects go then (freeMetaSlots)
  // What freed ids held, with the time it was taken out (oldest first). It waits because a JIT worker that builds the
  // image of a schedule nobody wants any more reads a view array's entry and looks into the slot behind it without a lock
  // (ImageHost::tapLayout), and no image holds the slot for it (that one is never bound). freeGoneSlots frees it
  // kFreedSlotSeconds later, once no JIT build runs either: a build begun after it was taken out no longer finds it.
  static constexpr uint32_t kFreedSlotsPerCollect = 8;  // (freeing a closed project's slots is spread over the collects)
  std::deque<std::pair<double, MetaSlot>> metaGone_;
  void retireMetaSlotLocked(MetaSlot& m);  // leaves `m` empty; the caller empties or replaces its view entries
  void freeGoneSlots();                    // UI thread and the compile worker (takes mutex_)
  uint32_t metaNext_ = 1;
  std::shared_ptr<const dsp::FrameTable> metaDefault_;  // a one-frame sine at metaDefaultRate_
  double metaDefaultRate_ = 0;
  std::array<const dsp::FrameTableSlot*, kMetaSlots> frameTableViews_{};
  std::array<VoiceTap*, kMetaSlots> voiceTapViews_{};
  std::array<TapRing*, kMetaSlots + kCurveSlots> signalTapViews_{};  // TX.spectrum; from kRingSlotBase: the knobs' rings
  std::array<const dsp::SampleSlot*, kMetaSlots> sampleViews_{};  // SM.2
  // GU.1: the control curves' slots (mutex_; see "Control curves").
  struct CurveEntry {
    std::shared_ptr<dsp::CurveSlot> slot;
    bool live = false;
    // AQ.8: its ring (null until a cable first drives it), whether one does in the newest lowering, and what is read of
    // it (UI thread): from the frame it was asked for, on from where readModulation stopped.
    std::shared_ptr<TapRing> ring;
    bool modulated = false;
    uint64_t from = 0, at = 0;
  };
  uint32_t ringFrames() const;  // a ring's frames: more than pass between two polls, at any rate
  std::map<std::pair<uint32_t, std::string>, uint32_t, std::less<>> curveIds_;
  std::vector<CurveEntry> curveSlots_ = std::vector<CurveEntry>(kCurveSlots);
  std::vector<uint32_t> curveTouched_;  // ids this lowering named (compile path)
  std::deque<uint32_t> curveFree_;
  uint32_t curveNext_ = 1;
  std::array<const dsp::CurveSlot*, kCurveSlots> curveViews_{};
  uint32_t curveSlotFor(doc::DeviceId device, std::string_view param);           // compile path (allocates)
  void syncCurveSlots(const doc::LoweredProject& lp);                            // compile path, after lower
  void freeMetaSlots();  // BR22.M: compile path, after the publish: the meta and curve ids its lowering did not name
  void publishCurve(doc::DeviceId device, std::string_view param, const dsp::Curve& curve);  // UI thread
  // GU.1: the device params the last lowering drives ("dev<id>:<name>": their knob position goes to the "@pos" key).
  std::set<std::string, std::less<>> drivenKeys_;
  engine::Resources resources_;
  // TMM.5: the frame-table builder (its worker publishes into metaSlots_; stopped first in the destructor).
  std::unique_ptr<meta::TableBuilder> tables_;

  // UI thread state.
  // Tables replaced behind their slot since the last sequence image, and the tuning params that belong to them.
  bool tablesMoved_ = false;
  std::vector<engine::Engine::ParamWrite> movedParams_;
  std::vector<float> written_;                   // per param slot: the value last written (NaN: never)
  std::vector<uint8_t> automated_;               // per param slot: an automation lane drives it
  std::unordered_map<uint32_t, SeqCacheEntry> seqCache_;  // track id
  std::vector<engine::TrackSequenceDesc> seqDescs_;        // by event slot (T7.16b: published without a copy)
  const doc::Timeline* seqTimeline_ = nullptr;             // the timeline node the sequences were last published with
  // GR.6 / GL.5: the track grooves compiled (doc::RegionWarps), kept while its key (the grooves that play and their
  // users) is the same.
  doc::RegionWarps regionWarps_;
  doc::RegionWarps::Key regionKey_;
  // GR.9: bumped whenever refreshRegionWarps changes regionWarps_ (publishSequences and publishAudio each compare it
  // with the generation they last published, so either may refresh first).
  uint64_t regionGen_ = 0, seqRegionGen_ = 0;
  // GR.13: the clip warps of the published audio image: (slot, clip, range) of every warped clip, and their pool.
  std::vector<uint64_t> audioWarpKey_;
  WarpPool audioWarps_;
  const void* tempoTimeline_ = nullptr;
  std::unique_ptr<engine::TempoImage> nextTempo_;  // made, not handed over yet
  uint64_t tempoSerial_ = 0;                       // the newest one's
  views::ViewContext* ctx_ = nullptr;
  views::ViewContext::Subscription sub_;
  views::ViewContext::Subscription observer_;  // the context's automation overrides (T3.17-fix3, M3 review M4)
  std::optional<std::vector<doc::TrackId>> heard_;  // VS.19: listening(), as it was applied
  std::vector<uint64_t> conditionalSends_;     // doc::conditionalSendsKey of current_
  std::vector<doc::DelayedSend> delayed_;      // doc::delayedSends of current_ (reported when it changes)
  std::string inertReported_;                  // the tuning whose inert lanes the status line last named
  uint64_t commandsPosted_ = 0;
  PlayheadClock shownClock_;  // VS.26
  views::PlayheadSnapshot shown_;
  int64_t frameTime_ = 0;     // on cfg_.hostClock
  engine::TransportReport report_;
  views::PlayheadSnapshot optimistic_;
  views::TransportLoop loop_{};  // the last loop sent (re-sent to a rebuilt engine)
  bool loopSent_ = false;
  uint64_t reportSeq_ = 0;
  std::unordered_map<uint32_t, MeterBallistics> meters_;
  struct LevelAcc {
    float peak[2] = {0.0f, 0.0f};
    double msTime[2] = {0.0, 0.0};  // Σ mean square × seconds
    double seconds = 0.0;
    uint8_t channels = 0;
    bool read = false;  // OPT A8: somebody has had it: the next drain begins anew
  };
  std::unordered_map<uint32_t, LevelAcc> pendingLevels_;  // by bus (UI thread)
  std::vector<uint32_t> meterBuses_, readBuses_;          // OPT A8: readLevels' and read's, kept between calls
  std::vector<engine::BusLevel> meterLevels_, readLevels_;
  uint64_t levelsSerial_ = 0;
  double lastLevelRead_ = 0.0;
  std::vector<doc::WireState> wireStates_;  // T4.7 (UI thread)
  // FZ.2 ("Frozen tracks" in the file comment). Declared after everything its notify reaches; destroyed first.
  std::unique_ptr<FreezeService> freeze_;
  static constexpr uint32_t kFrozenSlotKey = 0x80000000u;  // trackSlots_ key of track id t's render: t | this
  static constexpr uint32_t kSleepSlotKey = 0x40000000u;   // AF.2: ... of its sleep render: t | both
  std::unordered_map<uint32_t, uint32_t> frozenReady_;    // track id → slot | kFrozenMonoBit: frozenSlotOf (mutex_)
  std::atomic<uint64_t> frozenReadyGen_{0};               // FZ.3: bumps with every change of frozenReady_
  static constexpr uint32_t kFrozenMonoBit = 0x40000000u;  // the render has one channel (LowerOptions::frozenMono)
  // CP.6a: how this link lowers a document: every option but cutWires. The compile and the understudies (buildUnderstudy) both
  // take it from here: an understudy's project must lower every other track to the very patch that plays, or the track is
  // refused its sleep. `frozen`: the tracks that play a render, as in frozenReady_. compileMutex_ held; locks mutex_.
  doc::LowerOptions lowerOptions(std::unordered_map<uint32_t, uint32_t> frozen);
  struct FrozenPub {  // a render in the published audio image (UI thread)
    FreezeService::Render render;
    media::SampleRef ref;  // null: still loading
    uint32_t slot = 0;
    uint64_t retireAfter = 0;  // retiring: freed once a compile begun after this one (compileStarts_) has published
  };
  std::unordered_map<uint32_t, FrozenPub> frozenPub_;  // by track id
  std::vector<FrozenPub> retiring_;
  // AF.0 (UI thread): the tracks of frozenReady_ → the compiles begun when they became ready: once a later one has
  // published, no unit reads an audio track's own clips (unless its source feeds another track) and publishAudio leaves
  // them out; they come back in the publish that takes the track out of frozenReady_, before its live compile.
  struct FrozenQuiet {
    uint64_t after = 0;
    bool quiet = false;  // left out of the published image
  };
  std::unordered_map<uint32_t, FrozenQuiet> frozenQuiet_;
  std::vector<uint64_t> frozenKey_;  // (slot, clip, sample) of the published frozen clips
  std::atomic<uint64_t> compileStarts_{0}, compiledFrom_{0};  // compiles begun; the one whose publish ran last
  std::atomic<uint64_t> compilesPublished_{0};  // FD.8: compileNow calls that ended well (compilesPublished())
  std::vector<uint32_t> frozenDevices_;  // compile path: the blocks of the frozen tracks it lowers from renders (sorted)
  mutable std::mutex cutMutex_;  // WI.2: cut_, cutTouched_, cutReset_, cutPosted_
  CutSet cut_;
  std::vector<uint32_t> cutTouched_;  // tracks and wires a structural edit touched since the running compile began
  bool cutReset_ = false;             // … or a Reset (the running compile's new cuts are not kept)
  CutSet cutPosted_;                  // what the attached views were last given
  std::vector<doc::WireId> wiresReported_;  // delayed / refused wires the status line last named
  bool metersLit_ = false;  // a meter read last time is above its floor (live() keeps the views polling)
  // KB.3 (signalActivity / signalLive): activity_ is bumped by any thread; the rest belongs to the UI thread's live().
  bool signalLive(bool lit) const noexcept;
  static void onEngineWake(void* self) noexcept { static_cast<ProjectLink*>(self)->signalActivity(); }
  std::atomic<uint64_t> signalActivity_{0};
  std::atomic<double> signalActivityAt_{0.0};  // PX.2: nowSeconds() of the last activity (stored before the count)
  mutable std::atomic<bool> signalIdle_{false};  // a live() returned false since the last notify: the next activity notifies
  std::atomic<void (*)(void*)> signalNotify_{nullptr};
  std::atomic<void*> signalNotifyUser_{nullptr};
  mutable uint64_t signalSeen_ = 0;       // UI thread
  mutable double signalUntil_ = 0.0;      // UI thread: live until then (kSignalWakeSeconds after the last activity seen)
  double lastCollect_ = 0.0;

  // Compile worker (cv_ with mutex_).
  std::condition_variable cv_;
  std::thread worker_;
  bool quit_ = false, pending_ = false, busy_ = false, flushNow_ = false;
  // TB.4: park (mutex_, but the atomics).
  std::atomic<bool> background_{false};    // parked: nothing polls
  std::atomic<bool> settleStop_{false};    // the tail run ends at the next block
  bool settleAsked_ = false, settling_ = false;
  std::function<void()> engineReleased_;   // of the park that waits
  void settleParked(std::function<void()> released);
  void stopSettle();                       // UI thread: no tail run waits or runs after it
  // Deferred work the worker should look at: none while parked (without an audio thread it can never be published).
  bool deferredDue() const noexcept {
    return anyDeferred_.load(std::memory_order_acquire) && !background_.load(std::memory_order_acquire);
  }
  doc::Snapshot pendingSnap_;
  uint64_t pendingSerial_ = 0;  // EQ.4b: its ViewContext::docSerial()
  double pendingSince_ = 0.0;   // seconds (steady clock) of the last structural change
  double pendingFirst_ = 0.0;   // SW.J5: ... and of the first one of the pending batch
  bool forPlugins_ = false;     // BIGSET-1: the pending compile is only for plugins that arrived, with more to come
  double lastCompileEnd_ = -1e300;  // SW.J5: when the worker's last compile ended
  std::atomic<uint64_t> workerWakeups_{0};  // TB.4: turns of the compile worker and the impulse worker
  LinkStats stats_;
  mutable std::mutex errorMutex_;
  std::string lastError_;
  std::atomic<bool> failNextCompile_{false};  // SW.1 (tests)
  std::atomic<double> compileSleep_{0.0};     // VS.49 (tests)
  std::atomic<int> failNextPublish_{-1};       // BR22.M (tests): that many more are taken first; -1: off

  // BR22.M (compileMutex_): the next compile continues no unit (ProjectCompiler::rebuild): a publish was refused, so the
  // program does not run what the compiler last built, or a Reset gave the resource slots new objects.
  bool continueNone_ = false;
  void freeDeadSlotsLocked(const doc::Project* compiled);

  // T6.2: the last plan handed to the program (compileMutex_), the automation shift per param slot (mutex_), and a
  // flag for the UI thread (takeLatencyShifts).
  std::optional<engine::CompensationPlan> lastPlan_;
  bool planStale_ = false;  // M6 review L6: a topology was published since lastPlan_ was sent: the next plan goes out
  std::optional<LatencyJob> pendingLatency_;  // a plan the program had no room for yet (compileMutex_)
  std::vector<uint32_t> paramShift_;
  std::atomic<bool> shiftsChanged_{false};
  // CP.8 (UI thread), per param slot: whether the newest document lowers it (applyParams), and whether the published image
  // renders its lane (publishAutomation). A lane is rendered while something reads it: the lanes of a switched-off track or
  // device rest, and one that is switched on has its values before the compile that brings it in. `laneExtra_`: some lane is
  // rendered only because a unit from before the last edits may still read it (trimLanes); `laneMissing_`: one that is read
  // now rests (applyParams; a structural edit publishes at once, anything else at the next trimLanes).
  std::vector<uint8_t> paramRead_, laneRuns_;
  std::vector<ToldLane> told_;  // VS.49 (UI thread): the document's lanes as they were published last
  std::unordered_set<std::string> stageParams_;  // … the params this project's note stages have asked for
  bool splitting_ = false;      // … inside an edit that asks for a compile
  bool laneExtra_ = false, laneMissing_ = false;
  // T6.6 (mutex_): Track Delay per track id (ms; tracks without one are absent), a replan it asks for, and the per-bus
  // latencies of the last plan handed over (frames) for the strips' readouts.
  std::unordered_map<uint32_t, float> trackDelayMs_;
  bool latencyReplan_ = false;
  std::vector<double> busLatency_;
  // VS.1 (project_link_sources.cpp). mutex_: the tracks' source slots, those of deleted tracks that may still sound, the
  // free ones (sorted, the lowest last), the slots' latencies (0: not listed).
  std::unordered_map<uint32_t, uint32_t> sourceSlots_;
  std::vector<uint32_t> sourceRetired_, sourceFree_;
  uint32_t sourceNext_ = 0;
  struct SourceTime {
    double latency = 0.0, delay = 0.0;
    friend bool operator==(const SourceTime&, const SourceTime&) = default;
  };
  std::unordered_map<uint32_t, SourceTime> sourceLatency_;
  std::atomic<uint64_t> sourceLatencySerial_{0};
  std::atomic<bool> compileBroken_{false};  // compileFailed … compileWorked
  SourceWatch* sourceWatch_ = nullptr;      // UI thread
  bool imageWoken_ = false;  // editsLanded (UI thread): the engine was woken for the images that wait
  void syncSourceSlots(const doc::Project& p, bool reset);
  void viewBuses(engine::ProjectLayout& layout) const;
  void sourceLatenciesLocked(const engine::ProjectLayout& layout, const std::vector<double>& busLatency, const std::vector<int32_t>& delays);
  void tapLatenciesLocked(const std::vector<std::pair<uint32_t, float>>& taps);  // VS.11: LatencyJob::taps to their rings
  // T1b.5. compileMutex_ serialises the compile path's use of compiler_ / program publishes with JIT deliveries.
  std::mutex compileMutex_;
  std::deque<Deferred> deferred_;                 // compileMutex_; see drainDeferred
  std::vector<ParkedJit> parked_;                 // compileMutex_ (M4 review M1)
  std::atomic<bool> anyDeferred_{false};          // deferred_ or parked_ (MX.19: or resetQueue_) is not empty (read by the worker unlocked)
  std::vector<ResetRequest> resetQueue_;          // MX.19 (mutex_): resets not handed to the program yet
  std::vector<std::shared_ptr<const graph::Schedule>> jitDone_;  // schedules with a JIT image (or a failed JIT)
  std::vector<std::shared_ptr<const graph::Schedule>> jitFirst_;  // ... with a quick first JIT image only (Q111 C)
  // Schedules whose unit plays a JIT image: published ones, and held ones (interpretBudget: the unit still plays an
  // earlier schedule's JIT image until this one's arrives; published then with a crossfade, not Instant).
  std::vector<std::shared_ptr<const graph::Schedule>> jitLive_, jitHeld_;
  mutable std::mutex jitStatsMutex_;
  JitStats jitStats_;
  std::unique_ptr<engine::BackgroundCompiler> jit_;  // destroyed first (~ProjectLink): no delivery after it
  engine::BackgroundCompiler* jitWorker_ = nullptr;  // jit_, for its own worker's deliveries (never reassigned)

  // ---- T6.7: recording (project_link_record.cpp; "Recording" in the file comment) ----
public:
  // Where a committed session goes when no ViewContext is attached (tests, tools). UI thread.
  void setRecordStore(doc::DocumentStore* store) noexcept { recordStore_ = store; }
  RecordingService& recording() noexcept { return *recording_; }
  std::string recordDir() const;
  // M6 review C1: where the current untitled document records (see "Recording"); a new one for each untitled document.
  const std::string& unsavedRecordDir() const noexcept { return unsavedDir_; }
  std::string unsavedRoot() const;  // every untitled folder lies under it (Save As refuses targets inside it: H1)
  std::string freshUnsavedDir();    // a new untitled document's folder (becomes unsavedRecordDir()). UI thread.
  // T6.7b / M6 review C1: an untitled document's folder `dir` was discarded (the ViewContext checked that nothing still
  // references it): a session recording into it ends without a commit, then the folder is deleted — only through
  // removeUnsavedFolder's guard (inside this run's base). Returns the entries removed. UI thread.
  uint64_t discardUnsavedRecordings(const std::string& dir);
  // M6 review L13: the Unsaved session folders of earlier runs that ended without cleaning up (findStaleUnsaved under
  // unsavedRoot(), this run's excluded), and the delete of one the user chose to discard: only a direct child of
  // unsavedRoot() named like a session whose process is gone, through removeUnsavedFolder's guard. UI thread.
  std::vector<views::ViewContext::StaleRecordings> staleRecordings() const;
  // app-8: discardUnsavedRecordings, and recycleStaleRecordings (the user's Discard), go through recycleUnsavedFolder: the
  // takes and the autosave are in the Recycle Bin afterwards, or still there. discardStaleRecordings deletes: for what
  // another file holds by then (a recovered session's autosave) and for sessions without a file of the user's.
  bool discardStaleRecordings(const std::string& dir);
  Status recycleStaleRecordings(const std::string& dir);
  void recycleAutosave();        // this session's autosave of an untitled project that was not saved; then its folder, if empty
  std::string takeUnsavedKept();  // why the last discard kept the takes ("": it did not), once
  uint64_t recordCommits() const noexcept { return recordCommits_; }
  // T6.7b: the manual record offset (Preferences → Record, ViewPrefs::recordOffsetMs): ms, signed; the engine's recorder
  // gets it in frames at the current rate (kept across a sample-rate change). UI thread.
  void setRecordOffsetMs(double ms);
  double recordOffsetMs() const noexcept { return recordOffsetMs_; }
  // T6.7b: the device inputs the tracks use — max over the audio tracks with an input (armed or not, active or not: an
  // arm or a monitor change must not reopen the device) of firstChannel + channels; the audio device manager opens that
  // many (bounded by the device). The listener runs on the UI thread when it changes, and once more when a recording
  // session ends (a reopen is held back while one runs: recordingActive()).
  uint32_t usedAudioInputs() const noexcept { return inputsUsed_; }
  void setInputUseListener(std::function<void()> fn) { inputUseFn_ = std::move(fn); }
  bool recordingActive() const noexcept { return recording_ && recording_->active(); }
  // BR22.M: a take of a session that ended waits for an open gesture (it is not in the document yet).
  bool takeWaits() const noexcept { return !pendingTakes_.empty(); }
  // AQ.21, UI thread: a running session ends here; its take, and those that wait, are in the document on return (the app or
  // the project is closing) unless a gesture is still open.
  void endRecording();
  // T6.7b: the input channels the device has (whatever the stream opened): the strips' input chooser lists them.
  void setAvailableInputs(uint32_t n) noexcept { availableInputs_ = n; }
  uint32_t audioInputChannels() override;                        // views::TransportPort
  bool recordingOverlay(views::RecordingOverlay& out) override;  // views::TransportPort

private:
  std::string unsavedBase() const;                                // this link's folder of untitled folders
  mutable std::string session_;                                   // TB.4: its name (made when first asked for; UI thread)
  bool insideUnsaved(const std::filesystem::path& p) const;       // lexically inside unsavedRoot()
  std::filesystem::path staleSession(const std::string& dir) const;  // an ended session's folder, or its autosave's; else empty
  std::string unsavedKept_;
  bool takesStay_ = false;  // the last discard kept the takes: the autosave that names them stays with them
  void syncRecordInputs(const doc::Project& p, bool force);       // UI thread
  // BR22.Q, UI thread: a take from Resampling starts: the second master it records (made when its track was armed) is
  // playing when this returns, with its plugins and impulse responses. At once when it already is.
  void readyResampling();
  // BR22.Q, UI thread: the tracks on Resampling the running take records (none: it ended): they keep the second master
  // until then, also when disarmed meanwhile. Compiles when one of them no longer needs it.
  void holdResampling(std::vector<doc::TrackId> takes);
  std::vector<std::vector<engine::UnitInput>> unitInputs(const doc::LoweredProject& lp) const;  // compile path (compileMutex_)
  bool drainReports();     // UI thread: the engine's transport reports into report_ (true: a new one)
  void pollRecording();    // UI thread (playhead())
  // BR22.M: a finished session on its way into the document (what its commit needs of the engine it was recorded with).
  struct PendingTake {
    RecordingResult result;
    std::vector<doc::ops::RecordedAutomation> automation;
    uint32_t pdc = 0;
    int64_t noteBack = 0;
  };
  // VS.15: recorded automation from the playhead's ticks to its lane's, `r` the session it was recorded in.
  void toLanePlaces(doc::ops::RecordedAutomation& a, const doc::Project& p, const RecordingResult& r) const;
  void finishRecording();  // UI thread: the session's end; its take is committed at once, or when an open gesture closes
  void commitTakes();
  void commitTake(doc::DocumentStore& store, const PendingTake& take);
  std::vector<PendingTake> pendingTakes_;
  std::unique_ptr<RecordingService> recording_;
  doc::DocumentStore* recordStore_ = nullptr;
  uint64_t recordCommand_ = 0;        // commandsPosted_ once the session's Record was posted
  bool recordOffSent_ = false;        // the automatic punch-out RecordOff
  std::vector<uint64_t> monitorKey_;  // what the published MonitorImage was built from
  std::optional<doc::PunchRegion> punchSent_;
  uint64_t recordCommits_ = 0;
  double recordOffsetMs_ = 0.0;  // T6.7b
  uint32_t inputsUsed_ = 0;       // T6.7b: usedAudioInputs()
  uint32_t availableInputs_ = 0;
  std::function<void()> inputUseFn_;
  RecordingService::Live recLive_;    // the overlay's copy
  std::string unsavedDir_;             // M6 review C1: the current untitled document's folder
  uint32_t unsavedSerial_ = 0;
  uint64_t overlayRevision_ = 0;
  int64_t overlaySongEnd_ = 0;
  struct OverlayNotes {  // AQ.21: the overlay's notes so far, and what they were placed by
    uint32_t session = 0;
    size_t passes = 0;
    int64_t noteBack = 0, latency = 0;
    std::shared_ptr<const doc::Timeline> timeline;
    std::vector<uint32_t> midi;  // the armed MIDI tracks
    size_t read = 0;             // the records of recLive_.notes taken
    struct Held {
      uint32_t track = 0;
      uint8_t port = 0, channel = 0, key = 0;
      uint32_t note = 0;  // into RecordingOverlay::notes
    };
    std::vector<Held> held;
  } overlayNotes_;
  std::vector<doc::TrackId> resampleTakes_;  // BR22.Q (holdResampling); mutex_, written on the UI thread
  // VS.27: the cable plan every param was last written from, only to know it again: the link does not keep it, so who replaces it says
  // where it is taken apart. And those of the projects the view context does not have.
  std::weak_ptr<const doc::CablePlan> paramsPlan_;
  // OPT H1: the engine has what current_ says of every block and cable, and current_ has the nodes of paramsPlan_: only the mixers' and
  // tunings' params can be other ones (doc::CablePlan::liveParams). False where in doubt: the next change then writes them all.
  bool paramsTold_ = false;
  doc::CablePlans cablePlans_;

  // ---- VS.54: compilesAsked(), landedUpTo() ----
  uint64_t asks_ = 1;                       // UI thread
  uint64_t pendingAsk_ = 0;                 // mutex_: asks_ at pendingSnap_
  std::atomic<uint64_t> compiled_{0};       // the last compile that worked; written with compileMutex_, as the next two
  uint64_t played_ = 0;                     // … of which nothing waited any more in deferred_ or jitHeld_
  doc::Snapshot playedDoc_;                 // its document (mutex_ too)
  std::atomic<uint64_t> heldMeanwhile_{0};  // while a compile has compileMutex_: played_ where something is in jitHeld_, else max; 0: none has
  void notePlayed();                        // compileMutex_ held

  // VS.53: a frozen track that plays its render, lowered by itself for the response displays (GroupResponses::setAskTrack): on the compile
  // path when nothing waits to be compiled.
  struct AloneJob {
    doc::Snapshot of;
    doc::TrackId track;
  };
  std::vector<AloneJob> aloneJobs_;  // mutex_
  void runAloneJobs(std::unique_lock<std::mutex>& lock);  // mutex_ held, not while they run
};

}  // namespace pq::app
