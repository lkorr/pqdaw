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
// Editor: 400 × 300 by default, resizable (minimum 200 × 150). Draws four quadrants (pq_test_plugin_pattern_rgb),
// logs mouse / key messages with client coordinates, opens a popup window (a real top-level WS_POPUP owned by the
// editor's root window) at the pointer on right-click; a click in the popup is logged and closes it.
// pq_test_fx: stereo out = in · 2v(gain, param 1) + sidechain (stereo aux input). pq_test_crash: crashes in its
// factory (VST3 GetPluginFactory, CLAP clap_entry.init). pq_test_hang (CLAP): never returns from init.

#include <cstdint>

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
};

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
}
// Export names: "pq_test_plugin_log", "pq_test_plugin_log_dropped", "pq_test_plugin_counter" (note-ons of the most
// recently created instance's state), "pq_test_plugin_editor_hwnd", "pq_test_plugin_popup_hwnd",
// "pq_test_plugin_pattern_rgb".
