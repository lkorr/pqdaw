#pragma once

// The test plugins' introspection API (VP.3): what pq_test_synth received, read in-process by tests through
// GetProcAddress on the loaded .vst3 / .clap (each file has its own log). Plain C ABI.
//
// pq_test_synth: a sine per note at 440 · 2^((key + tuning + bend · 48 − 69) / 12) Hz, × velocity × 0.2 × gain,
// mono into every output channel, delayed by `latency` frames.
//   params (VST3 ParamID = CLAP clap_id):
//     1 gain     normalised 0 … 1 → linear 2 · v (default 0.5 = unity)
//     2 latency  4096 steps: frames = round(v · 4096), reported as the plugin's latency (default 0)
//     3 state    read-only: the note-on counter / 1000 (the counter is in the plugin state, exact)
//     100 + ch   (VST3 only, hidden) channel ch's pitch bend through IMidiMapping (−1 … 1 ↔ 0 … 1)
// Editor: 400 × 300 by default, resizable (minimum 200 × 150); CLAP: gui.set_scale accepted (VP.6: the host then sets
// the size). Draws four quadrants (pq_test_plugin_pattern_rgb),
// logs mouse / key messages with client coordinates, opens a popup window (a real top-level WS_POPUP owned by the
// editor's root window) at the pointer on right-click; a click in the popup is logged and closes it.
// VP.6b: initialisation (VST3 initialize, CLAP init) fails unless the thread is an OLE STA (as Serum 2 needs it);
// making the editor (VST3 createView, CLAP gui.create) uses 3 MB of stack (as Lucid's does); editor windows made are
// counted (pq_test_plugin_editors_created); pq_test_plugin_set_editor_draw(2) makes the editor draw nothing (as
// OpenGL editors in a hidden host), (3) one flat colour repainted every 30 ms (a meter with no signal), (6) its pattern
// with an OpenGL surface (a child window with a pixel format, never drawn into) over the bottom half, (0) its pattern
// (the default). VP.6c: (4) / (5) its pattern with an OpenGL child over the bottom half rendered by its own thread every
// 30 ms (4) or on demand — sized, painted (5): the child's upper half yellow | magenta, lower half cyan | orange
// (pq_test_plugin_gl_pattern_rgb in the child's coordinates); swaps counted (pq_test_plugin_gl_frames), GL state not
// restored by a capture around SwapBuffers counted (pq_test_plugin_gl_state_errors). (7) like (4) over the whole editor.
// pq_test_fx: stereo out = in · 2v(gain, param 1) + sidechain (stereo aux input). VP.13a: its state starts with the
// magic "PQFX"; a state without it (another plugin's) is refused and logged (kPqFxForeignState), a good one logged
// (kPqFxLoadState); (VST3) param 4 "Peak", read-only: the processor reports its output's block peak as an output
// parameter change, so the edit controller knows it only through the host. VP.4b: its lifecycle log
// (pq_test_fx_lifecycle: create / activate / deactivate / destroy / the first process call after each activation, with
// the calling thread, the rate and the offline mode) and (VST3) param 3 "Tail": frames = round(v · 48000), reported as
// its tail. AQ.13: pq_test_fx_set_mono(PqTestFxMono): the instances made from then on have a one-channel In and Out.
// pq_test_crash: crashes in its
// factory (VST3 GetPluginFactory, CLAP clap_entry.init). pq_test_hang (CLAP): never returns from init.

#include <cstdint>

enum PqTestFxMono : uint32_t {
  kPqFxStereo = 0,
  kPqFxMonoOnly = 1,     // mono In and Out, any other arrangement refused (VST3)
  kPqFxMonoAtFirst = 2,  // mono In and Out until it is asked for stereo (VST3; a CLAP stays mono)
};
using PqTestFxMonoFn = void (*)(uint32_t);  // pq_test_fx_set_mono

enum PqTestLogKind : uint32_t {
  kPqLogNoteOn = 1,
  kPqLogNoteOff,
  kPqLogExpression,   // expr = NoteExpr-style index (0 volume, 1 pan, 2 tuning, …); value: tuning in semitones
  kPqLogBend,         // value −1 … 1
  kPqLogPressure,     // value 0 … 1 (channel pressure; poly pressure: noteId / key set)
  kPqLogCc,           // key = controller, value 0 … 1
  kPqLogParam,        // paramId, value normalised
  kPqLogMouse,        // msg = WM_*, x / y client coordinates of the editor, wparam
  kPqLogKey,          // msg = WM_KEYDOWN / WM_KEYUP / WM_CHAR, wparam
  kPqLogPopupOpen,    // x / y: screen position of the popup
  kPqLogPopupClick,   // x / y: popup client coordinates
  kPqLogMainThread,   // CLAP on_main_thread ran (after request_callback from a note-on)
  kPqLogActivate,     // VP.13a: activated (CLAP activate / VST3 setActive(true))
  kPqLogMouseRejected,  // PB.3: a mouse message ignored in kPqModeHitTest (the screen does not show the editor there)
  kPqLogDrag,           // PB.5: kPqModeScreenDrag's drag offset (x / y, client px)
};

// VP.13a: pq_test_synth's test modes ("pq_test_plugin_set_mode", PqTestSetModeFn; a bit set, 0 = none, per file):
enum PqTestMode : uint32_t {
  kPqModeLatencyEveryActivate = 1,  // announces its latency in every activation (CLAP latency.changed in activate, as
                                    // CLAP allows; VST3 restartComponent(kLatencyChanged) in setActive)
  kPqModeIgnoreTuning = 2,          // CLAP: ignores CLAP_NOTE_EXPRESSION_TUNING (a note-dialect synth that does not
                                    // follow it)
  kPqModeHitTest = 4,               // PB.3: the editor takes a mouse message only where WindowFromPoint finds it (as
                                    // JUCE editors do); else it logs kPqLogMouseRejected
  kPqModeFixedSize = 8,             // PB.5: the editor cannot resize (CLAP can_resize false, VST3 canResize kResultFalse)
  kPqModeScreenDrag = 16,           // PB.5: a left drag is measured as JUCE does: the press's SCREEN point, mapped
                                    // back through the window's live position at each move; logs kPqLogDrag (x / y:
                                    // the move's offset from the press in client px)
  // PB.6: misbehaving editors.
  kPqModeForwardKeys = 32,    // keys (WM_KEYDOWN / WM_KEYUP) are logged, then POSTED to the parent window, as JUCE posts
                              // every key it does not consume (forwardMessageToParent)
  kPqModeResizeEcho = 64,     // every size the host sets is answered with a request one px wider (VST3 resizeView from
                              // inside onSize; CLAP request_resize from inside set_size): without end
  kPqModeBlockEditor = 128,   // the host setting the editor's size blocks for kPqBlockEditorMs (a busy editor call)
  kPqModeCrashEditor = 256,   // the host setting the editor's size crashes (writes through a null pointer)
  kPqModeModalEditor = 512,   // the host setting the editor's size runs a message loop of its own for kPqBlockEditorMs
                              // (as a plugin's modal dialog does: busy, not hung)
  kPqModeSlowLoad = 1024,     // PB.8: initialising an instance (VST3 initialize, CLAP init) blocks for kPqSlowLoadMs
};
inline constexpr unsigned kPqBlockEditorMs = 1500;
inline constexpr unsigned kPqSlowLoadMs = 120;

struct PqTestLogEntry {
  uint32_t kind = 0;
  uint32_t offset = 0;   // sample offset in the block (audio events)
  uint64_t block = 0;    // process call index (audio events)
  int32_t key = -1;
  int32_t channel = -1;
  int32_t noteId = -1;
  int32_t expr = -1;
  uint32_t paramId = 0;
  int32_t x = 0, y = 0;
  uint32_t msg = 0;
  uint64_t wparam = 0;
  double value = 0;
};

extern "C" {
// Drains up to `max` entries (oldest first) into `out`; returns how many. The log keeps 8192 entries (newer ones are
// dropped when full; pq_test_plugin_log_dropped counts them).
typedef uint32_t (*PqTestLogFn)(PqTestLogEntry* out, uint32_t max);
typedef uint64_t (*PqTestCounterFn)();
typedef void* (*PqTestHwndFn)();
typedef uint32_t (*PqTestPatternFn)(int32_t x, int32_t y, int32_t w, int32_t h);  // 0xRRGGBB
typedef void (*PqTestSetModeFn)(uint32_t mode);
}

// VP.4b: pq_test_fx's lifecycle log ("pq_test_fx_lifecycle", same drain contract as the log above; 1024 entries).
enum PqTestFxLifeKind : uint32_t {
  kPqFxCreate = 1,
  kPqFxActivate,      // sampleRate, offline, maxBlock as set up
  kPqFxDeactivate,
  kPqFxDestroy,
  kPqFxFirstProcess,  // the first process call after an activation
  kPqFxLoadState,     // VP.13a: its own state loaded (VST3 setState / CLAP state.load)
  kPqFxForeignState,  // VP.13a: a state that is not pq_test_fx's was offered (and refused)
};
struct PqTestFxLife {
  uint32_t kind = 0;
  uint32_t thread = 0;  // GetCurrentThreadId() of the call
  double sampleRate = 0;
  uint32_t offline = 0;
  uint32_t maxBlock = 0;
};
extern "C" {
typedef uint32_t (*PqTestFxLifeFn)(PqTestFxLife* out, uint32_t max);
}
// SW.1: pq_test_synth's transport log ("pq_test_plugin_transport", same drain contract; 4096 entries): what each process
// call was given. VST3: ProcessContext (samplePos = projectTimeSamples); CLAP: clap_event_transport_t (samplePos =
// song_pos_seconds · the activation's rate, rounded; steadyPos = steady_time).
enum PqTestTransportFlag : uint32_t {
  kPqTrPlaying = 1,
  kPqTrLoop = 2,      // VST3 kCycleActive / CLAP IS_LOOP_ACTIVE
  kPqTrSamplePos = 4, // CLAP HAS_SECONDS_TIMELINE (VST3 has no flag: always set)
  kPqTrBar = 8,       // VST3 kBarPositionValid (CLAP: with HAS_BEATS_TIMELINE)
};
struct PqTestTransport {
  uint32_t flags = 0;
  int64_t samplePos = 0;
  int64_t steadyPos = 0;
  double ppq = 0, barStartPpq = 0, loopStartPpq = 0, loopEndPpq = 0;
  int64_t loopStartSample = 0, loopEndSample = 0;  // CLAP loop_*_seconds · rate (VST3: none)
  int32_t sigNumerator = 0, sigDenominator = 0;    // AQ.21
};
extern "C" {
typedef uint32_t (*PqTestTransportFn)(PqTestTransport* out, uint32_t max);
}
// Export names: "pq_test_plugin_log", "pq_test_plugin_log_dropped", "pq_test_plugin_counter" (note-ons of the most
// recently created instance's state), "pq_test_plugin_editor_hwnd", "pq_test_plugin_popup_hwnd",
// "pq_test_plugin_editors_created" (PqTestCounterFn),
// "pq_test_plugin_pattern_rgb", "pq_test_plugin_gl_frames", "pq_test_plugin_gl_state_errors" (PqTestCounterFn),
// "pq_test_plugin_gl_pattern_rgb" (PqTestPatternFn).
