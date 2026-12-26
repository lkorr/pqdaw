#pragma once

// One hosted plugin (VP.3, docs/plans/VP.md D3): a non-virtual facade over a Vst3Instance or a ClapInstance. The RT
// entry point is process(): a switch on the format, then the format's own per-block call (one indirect call into the
// plugin per block, never per sample). Everything else runs on the main thread unless marked.
//
// Threads: create / activate / deactivate / state / params / editor / pumpMainThread on the main thread; process()
// on any one audio thread at a time (never concurrently for one instance; it may move between workers block to block).
//
// RT: process() is RT-safe in pqdaw's own code: the event and parameter tables are fixed-capacity, made at
// activate. The plugin's own call is third-party code that may allocate or lock: it runs under pq::RtTrapSuspend
// (ARCHITECTURE "2. Threads" → "The integration contract"), our host callbacks it makes during process re-enter an
// RtScope. MXCSR (FTZ / DAZ, rounding) is restored after the call.

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "pq/core/result.h"
#include "pq/plugins/descriptor.h"
#include "pq/plugins/events.h"
#include "pq/plugins/host_requests.h"

namespace pq::plugins {

class Vst3Instance;
class ClapInstance;

// Capacities fixed at activate (the RT translation tables). Events beyond them in one block are dropped and counted.
inline constexpr uint32_t kMaxEventsPerBlock = 1024;
inline constexpr uint32_t kMaxParamQueuesPerBlock = 256;  // distinct parameters changed in one block (VST3)
inline constexpr uint32_t kMaxPointsPerParam = 64;        // points per parameter per block (VST3)

struct EditorSize {
  uint32_t width = 0;
  uint32_t height = 0;
};

class PluginInstance {
public:
  // Loads the file (shared per path), creates and initialises the class `d.uid` in it. Main thread.
  static Result<std::unique_ptr<PluginInstance>> create(const PluginDescriptor& d);
  ~PluginInstance();
  PluginInstance(const PluginInstance&) = delete;
  PluginInstance& operator=(const PluginInstance&) = delete;

  PluginFormat format() const noexcept { return format_; }
  const PluginDescriptor& descriptor() const noexcept { return desc_; }

  // Main thread. Allocates the RT tables; the plugin is ready for process() after it returns ok. activate twice =
  // deactivate first. `offline` (VP.4): an offline render (VST3 kOffline, CLAP render offline): the plugin may take
  // as long as it needs per block.
  Status activate(double sampleRate, uint32_t maxBlockFrames, bool offline = false);
  void deactivate();
  bool active() const noexcept { return active_; }

  // RT-safe (see the header comment). Buses with fewer channels than the plugin's are padded with silence /
  // scratch outputs; frames ≤ maxBlockFrames. Parameter values set with setParam since the last block are delivered
  // first, at offset 0.
  ProcessStatus process(const ProcessBlock& block) noexcept;  // RT-safe
  uint64_t droppedEvents() const noexcept;
  // VP.4b: a setParam value waits for the next block (the audio thread that calls process). RT-safe.
  bool hasPendingParams() const noexcept;  // RT-safe

  // State: the component + controller state (VST3) / state.save (CLAP) as one blob that names its plugin
  // (stateIdentity; VP.13a, review H1): loadState refuses another plugin's blob before the plugin sees a byte of it.
  // Main thread.
  Result<std::vector<uint8_t>> saveState();
  Status loadState(std::span<const uint8_t> blob);

  // Parameters, values normalised 0 … 1. Main thread. setParam updates the plugin's controller now and the audio
  // processor at the start of the next block (or at once through CLAP params.flush while inactive).
  uint32_t paramCount();
  Result<ParamInfo> paramInfo(uint32_t index);
  // The params that stand for a MIDI controller, aftertouch or the bend (VST3 IMidiMapping), ascending; CLAP: none.
  std::vector<uint32_t> midiParams();
  double getParam(uint32_t id);
  void setParam(uint32_t id, double normalised);
  // BR.S: the plugin's OWN text for a normalised value of param `id` ("-12.0 dB", "Saw"; VST3 getParamStringByValue +
  // the param's units, CLAP params.value_to_text). "": the plugin gives none (the caller formats the number).
  std::string paramText(uint32_t id, double normalised);
  // BR.S: the param's name as the plugin reports it NOW (VST3 getParameterInfo's title, CLAP get_info's name; "": no
  // such param). The names are read once per paramInfoSerial (a table by id), not per call.
  std::string paramName(uint32_t id);
  // BR.S: counts the plugin's "my parameter names / infos changed" (VST3 restartComponent(kParamTitlesChanged), CLAP
  // params.rescan(INFO / ALL)), as taken by rebuildParams: what shows the names compares it.
  uint32_t paramInfoSerial() const noexcept { return infoSerial_; }
  // VP.13a (review M3): a value the processor already has (a param point it was given, an output value it reported)
  // told to the VST3 edit controller only, so its editor shows it (CLAP: nothing, one object). Main thread.
  void setControllerParam(uint32_t id, double normalised);
  // VP.13a (review M4): CLAP params.rescan(INFO / ALL): the id → cookie / range table read again. Main thread, with
  // no process() call running (the caller suspends the slot). VST3: nothing. BR.S: both: the names are read again
  // (paramName, paramInfoSerial).
  void rebuildParams();

  // Latency and tail as the plugin reports them now (main thread; latency is valid while active).
  uint32_t latency();
  uint32_t tail();  // kInfiniteTail = never silent

  // Requests the plugin made (any thread raises, the main thread drains).
  HostRequests& requests() noexcept { return requests_; }
  // Main thread: takes the pending request flags, runs what the instance can handle itself (CLAP on_main_thread for
  // kCallback, params.flush for kParamFlush while inactive) and returns the flags taken, for the caller to act on the
  // rest (restart, latency, gui resize, edits via requests().popEdit).
  uint32_t pumpMainThread();

  // Editor (the plugin's own GUI as a child of `parentHwnd`). Main thread.
  //
  // PB.6 GUARD: every call into the editor below (and sendToEditor) is watched and contained:
  //   crash  a structured exception inside it (an access violation, a stack overflow, a C++ exception that leaves the
  //          plugin) is caught (SEH); the editor is ABANDONED: never called again, its objects leaked (no destroy /
  //          removed call into a plugin in an unknown state), editorFault() Crashed.
  //   hang   while a call runs, editorCallBusy() tells a watchdog thread (app::PluginWatchdog) which plugin holds the
  //          UI thread and since when; the watchdog decides it is a hang (the UI thread stopped taking messages for its
  //          limit × the call's `patience`: openEditor and a plugin's load get 4 × and 6 ×, since a first createView or
  //          a sample library can take seconds; a plugin's own modal dialog, which pumps messages, is not one) and lets
  //          the user quit (the UI thread cannot). BR.S (audit finding 6): only a call the user gave up on is marked
  //          (markEditorCallHung: the answer was "quit" and the process is still there) and its editor then Hung and
  //          abandoned the same way when it returns; a call the user waited for that then finishes is a slow success
  //          and its editor stays (it used to be abandoned for the session after any 5 s open).
  //   after  a faulted editor: hasEditor() false, openEditor an error, the rest no-ops; processing is untouched.
  // Nested calls (a plugin's own message loop running ours) are watched as the outermost one.
  bool hasEditor();
  Status openEditor(void* parentHwnd);
  void closeEditor();
  bool editorOpen() const noexcept;
  EditorSize editorSize();
  bool editorCanResize();
  // Asks the editor for w × h; returns the size it took (after its constraints).
  EditorSize setEditorSize(uint32_t w, uint32_t h);
  // VP.6: asks the editor to draw at `scale` (1 = 96 dpi; CLAP gui.set_scale, VST3 IPlugViewContentScaleSupport::
  // setContentScaleFactor). False: the editor does not support it (it keeps its pixels).
  bool setEditorScale(double scale);
  // PB.6: a message sent to one of the editor's windows (forwarded input), under the guard. 0 when faulted or caught.
  intptr_t sendToEditor(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp);

  enum class EditorFault : uint8_t { None, Crashed, Hung };
  EditorFault editorFault() const noexcept { return fault_; }
  // The fault for a status line ("<plugin>'s editor crashed (access violation in setEditorSize); it is closed").
  const std::string& editorFaultText() const noexcept { return faultText_; }
  // The watchdog: the call that started at `startedNs` is a hang (its editor is abandoned when it returns). Any thread.
  static void markEditorCallHung(uint64_t startedNs) noexcept;
  // The editor call running on the UI thread now: since when (steady_clock ns; 0: none) and the plugin's name.
  // Any thread (the watchdog's); the name is valid while startedNs is the value read.
  struct BusyCall {
    uint64_t startedNs = 0;
    char plugin[96] = {};
    char what[32] = {};
    uint8_t patience = 1;  // BR.S: the watchdog's limit is multiplied by it (a call known to be slow)
  };
  static BusyCall editorCallBusy() noexcept;
  // BR.S (audit finding 3): a plugin's LOAD (create, state, activate: PluginPool::make) watched like an editor call:
  // while one lives, editorCallBusy() names the plugin ("load"), so a load that hangs the UI thread can be quit. No
  // crash containment here: a load runs under the module tables' locks and leaves a half-initialised module behind;
  // the scanner's child process is what vets a plugin's load. Main thread; nests inside / around editor calls.
  class LoadWatch {
  public:
    explicit LoadWatch(const std::string& plugin) noexcept;
    ~LoadWatch();
    LoadWatch(const LoadWatch&) = delete;
    LoadWatch& operator=(const LoadWatch&) = delete;

  private:
    bool outer_ = false;
  };
  static constexpr uint8_t kOpenPatience = 4, kLoadPatience = 6;
  static uint64_t steadyNowNs() noexcept;  // the clock of startedNs
  // Whether this thread is inside a guarded editor call now (a plugin's own message loop may dispatch ours).
  static bool inEditorCall() noexcept;

  // The scanner: buses, note ports and note-expression tuning support into `d` (params, editor, latency and tail
  // come from the calls above).
  void describeInto(PluginDescriptor& d);
  // VP.13a (review L5): the buses / ports read again from the plugin (VST3 kReloadComponent / kIoChanged, CLAP
  // audio-ports / note-ports rescan, request_restart). Main thread, deactivated.
  void rescanBuses();

  // VP.13a (review L1, CLAP): stop_processing belongs on the audio thread. requestStop() asks the next process() to
  // stop instead of processing (stopPending until it did); deactivate() still stops from the main thread when no
  // audio call came (the device closed, an offline render). RT-safe but requestStop (main thread).
  void requestStop() noexcept;
  bool stopPending() const noexcept;      // RT-safe
  bool processingStarted() const noexcept;  // RT-safe: start_processing ran and stop_processing did not since
  void stopOnAudioThread() noexcept;      // RT-safe: honours a requestStop now (process() does it itself)

private:
  PluginInstance() = default;
  // PB.6: runs fn under the guard (above); false: the editor is faulted (now or before) and fn did not finish.
  template <class F>
  bool guard(const char* what, F&& fn, uint8_t patience = 1) {
    if (fault_ != EditorFault::None) return false;
    return guardThunk(what, [](void* c) { (*static_cast<F*>(c))(); }, &fn, patience);
  }
  bool guardThunk(const char* what, void (*thunk)(void*), void* ctx, uint8_t patience);
  void abandonEditor(EditorFault f, const std::string& text);

  PluginFormat format_ = PluginFormat::Vst3;
  PluginDescriptor desc_;
  HostRequests requests_;
  std::unique_ptr<Vst3Instance> vst3_;
  std::unique_ptr<ClapInstance> clap_;
  bool active_ = false;
  EditorFault fault_ = EditorFault::None;
  std::string faultText_;
  uint32_t infoSerial_ = 0;  // BR.S (paramInfoSerial)
};

// RAII: marks the calling thread as an audio thread for CLAP's thread_check (process() opens one itself; an audio
// worker may hold one for its lifetime). Nestable. RT-safe.
class AudioThreadScope {
public:
  AudioThreadScope() noexcept;
  ~AudioThreadScope() noexcept;
  AudioThreadScope(const AudioThreadScope&) = delete;
  AudioThreadScope& operator=(const AudioThreadScope&) = delete;
};

// VP.13a (review H1): the "<format>:<uid>" a state blob of PluginInstance::saveState names ("" when it is not one).
std::string stateIdentity(std::span<const uint8_t> blob);

// The VST3 class id of a descriptor's uid as 32 hex digits.
std::string vst3UidHex(const uint8_t tuid[16]);

}  // namespace pq::plugins
