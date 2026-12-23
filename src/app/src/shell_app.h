#pragma once

// The DAW shell in the window (T3.7): owns the ViewContext (project), the app's TransportPort (SimulatedTransport
// until T3.17), the SDL file dialogs, and the Shell built into the window loop's UiTree. The window loop
// (commands.cpp) treats the shell like any widget tree and calls three hooks:
//   handleEvent(e, consumed)  after the tree saw an SDL event: dialog results, quit confirmation, SDL text input on/off
//                             with text focus; returns true when the loop must not act on the event itself
//   onFramePresented()        after each presented frame: first-frame timing log, the --idle-check measurement, the
//                             autosave policy (AS.1: pq/app/autosave.h; a one-shot timer wakes it when no frame comes)
//   exitCode(rc)              the process exit code (the idle check's verdict)

#include <SDL3/SDL.h>

#include <cstdint>
#include <memory>
#include <string>

#include "pq/app/user_settings.h"
#include "pq/app/autosave.h"
#include "pq/app/bug_reporter.h"
#include "pq/app/face_voices.h"
#include "pq/app/cli.h"
#include "pq/app/os_drop.h"
#include "pq/app/patch_preview.h"
#include "pq/app/preview_service.h"
#include "pq/app/tone_service.h"
#include "pq/app/visualizer_service.h"
#include "pq/library/indexer.h"
#include "pq/app/project_link.h"
#include "pq/app/plugin_scanner.h"
#include "pq/app/plugin_wake.h"
#include "pq/app/plugin_watchdog.h"
#include "pq/app/sim_transport.h"
#include "pq/app/startup.h"
#include "pq/core/result.h"
#include "pq/ui/gpu.h"
#include "pq/ui/widget.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"

namespace pq::views {
class DeviceChainView;
}
namespace pq::views::project_patch {
class ProjectPatchView;
}

namespace pq::app {

class SdlFileDialogs;
class AudioDeviceManager;
class MidiInputService;
class MtsEspMaster;
class ExportService;
class RenderEditService;

class EditorHost;  // VP.6 (pq/app/editor_host.h)

class ShellApp {
public:
  // Builds the shell into `tree` (viewport and resources already set) and loads options.project (if any).
  static Result<std::unique_ptr<ShellApp>> create(ui::UiTree& tree, SDL_Window* window, const CliOptions& options);
  ~ShellApp();
  ShellApp(const ShellApp&) = delete;
  ShellApp& operator=(const ShellApp&) = delete;

  bool handleEvent(const SDL_Event& e, bool consumedByTree);
  void onFramePresented();
  // AQ.21 (audit ui-core-8): a frame failed for good (the graphics driver was reset, or is out of memory) and the window loop
  // ends. A running take goes into the document, unsaved edits into the autosave (offered back at the next start), and
  // a message says what happened: the window used to vanish with up to a minute of work.
  void onFatalError(const std::string& why);
  int exitCode(int loopResult) const noexcept { return idleVerdict_ >= 0 ? idleVerdict_ : loopResult; }

  views::ViewContext& context() noexcept { return *ctx_; }

  // PX.0: GPU time per frame in `--idle-check` (and the F12 report): the window profiles its frames (timestamp queries,
  // read back a frame or two late, never waited for) when the check runs or PQ_GPU_PROFILE=1, and hands the shell its
  // running totals (owned by the swapchain, which outlives the shell).
  bool wantsGpuProfile() const noexcept;
  void setGpuTotals(const ui::GpuTimeTotals* totals) noexcept { gpuTotals_ = totals; }

  // T5.x-bugreport: the F12 bug report (pq/app/bug_reporter.h); the window loop calls it for F12 and records every
  // input event the tree dispatched into it.
  BugReporter* bugReporter() noexcept { return bug_.get(); }
  void recordInput(const ui::InputEvent& e) noexcept {
    if (bug_) bug_->recordInput(e);
  }

private:
  ShellApp(ui::UiTree& tree, SDL_Window* window);
  void updateTitle();
  void syncTextInput();
  void onTempoMaybeChanged();
  void syncPreviewRate();
  // T5.7: files dragged in from Explorer (pq/app/os_drop.h): queued from the OLE callback, played into the tree here.
  ui::DropEffect onOsDrag(const OsDragEvent& e);
  void drainOsDrags();
  // T5.12: an internal drag left the window: files (browser items) or clips (rendered to WAV) go out as an OLE drag.
  void onDragOut(ui::DragPayload p);

  ui::UiTree& tree_;
  SDL_Window* window_;
  // T3.17: the transport is the playback link (the engine); the simulated one only if the link cannot start.
  // Declared before ctx_ (the context holds a reference to the port); audio_ after link_ (it calls the engine).
  std::unique_ptr<SimulatedTransport> transport_;
  std::unique_ptr<ProjectLink> link_;
  std::unique_ptr<PluginScanner> pluginScan_;  // VP.4: the background plugin scan (cache first); VP.7: its prefs port
  // TMM.5: the meta faces' voice readers over the link's taps (after link_; before the views that bind them).
  std::unique_ptr<FaceVoiceHub> faceVoices_;
  views::project_patch::ProjectPatchView* faceView_ = nullptr;  // the view whose faces it feeds (owned by shell_)
  views::DeviceChainView* faceChain_ = nullptr;  // TMM.10: the Device view (chain meta devices' faces; owned by shell_)
  // T4.4: the circuit editor's patch preview, added into the device after the engine (declared before audio_: the
  // output stops calling it first).
  std::unique_ptr<PatchPreview> preview_;
  engine::AudioCallback previewCallback_{};
  std::unique_ptr<AudioDeviceManager> audio_;  // T3.18: the device manager (owns the audio output; Ctrl+, prefs)
  std::unique_ptr<MidiInputService> midi_;     // T6.4: MIDI input ports (after audio_: closed first)
  std::unique_ptr<MtsEspMaster> mts_;          // VP.11: the MTS-ESP master (after audio_: deregistered first)
  std::unique_ptr<PreviewService> browserPreview_;  // T5.10: the browser's preview (the output's cue source)
  std::unique_ptr<ToneService> tone_;               // VZ.3: the displays' tone preview (the output's monitor tone)
  std::unique_ptr<VisualizerService> visualizer_;   // VS.1: the Visualizer's sources (goes before the link)
  std::unique_ptr<library::Indexer> indexer_;      // T5.10: the browser index of the places
  std::unique_ptr<ViewPrefsSaver> prefsSaver_;  // VS.0: the view preferences' writes (destroyed after ctx_, which posts)
  std::unique_ptr<views::ViewContext> ctx_;
  std::unique_ptr<ExportService> export_;  // EX.2: the Export Audio job (its worker); destroyed before the context
  std::unique_ptr<RenderEditService> renderEdits_;  // FZ.4: flatten / bounce / consolidate renders (its worker)
  std::unique_ptr<SdlFileDialogs> dialogs_;
  std::unique_ptr<views::Shell> shell_;
  std::unique_ptr<BugReporter> bug_;  // T5.x-bugreport (after shell_: destroyed first)
  // PQ_BUGREPORT_SCRIPT: the steps still to run (bug_reporter.h), one per timer tick.
  std::vector<std::string> bugScript_;
  double bugScriptEvery_ = 0.6;  // PF.9: seconds between its steps ("every:<s>")
  void runBugScriptStep();
  views::ViewContext::Subscription titleSub_, tempoSub_;
  const void* tempoTimeline_ = nullptr;
  bool textInput_ = false;
  uint32_t userEvent_ = 0;  // SDL user event type for dialog results and idle-check timers
  std::unique_ptr<OsDropTarget> drop_;  // T5.7
  std::vector<OsDragEvent> dropQueue_;
  ui::DropEffect dropEffect_ = ui::DropEffect::None;  // what the tree said last (the OLE callback's answer)
  bool dropPosted_ = false;
  uint64_t quitAskedAt_ = 0;  // SDL ticks (ns) when the user was last asked about unsaved changes on quit
  bool quitAnswer_ = true;
  bool quitConfirmed_ = false;  // AS.1: confirmQuit let a quit go ahead (a clean quit deletes the autosave)
  // AS.1: the autosave of this run's session folder (null without the playback link: no session folder).
  std::unique_ptr<Autosaver> autosave_;
  bool autosaveTimer_ = false;
  std::unique_ptr<PluginWatchdog> watchdog_;  // PB.6: a hung editor call can be quit (lives until the end)
  std::unique_ptr<EditorHost> editors_;  // VP.6: the plugin editors (windows, node editors); before link_ goes
  bool editorTickArmed_ = false;          // VP.6: the kEditorTick timer is armed
  bool pluginPollArmed_ = false;  // VP.4: the kPluginPoll timer is armed
  PluginWake pluginWake_;         // AU.2: at most one kPluginPump event queued
  void pollAutosave();

  // First frame + --idle-check.
  uint32_t frames_ = 0;
  double idleSeconds_ = 0;
  uint32_t framesAtStart_ = 0;
  uint64_t events_ = 0, eventsAtStart_ = 0;
  double cpuAtStart_ = 0, wallAtStart_ = 0;
  uint64_t cyclesAtStart_ = 0, tscAtStart_ = 0, uiCyclesAtStart_ = 0;
  std::vector<ThreadCycles> threadsAtStart_;
  const ui::GpuTimeTotals* gpuTotals_ = nullptr;
  ui::GpuTimeTotals gpuAtStart_{};
  int idleVerdict_ = -1;
  // T0.x-flake: the measurement starts only after 1 s without frames or events (settle), and a window that SDL
  // events reached (another program's windows taking focus or covering ours) is measured again.
  uint32_t settleFrames_ = 0;
  uint64_t settleEvents_ = 0;
  int settleTries_ = 0, idleAttempts_ = 0;
  friend class SdlFileDialogs;
};

// Startup log line printed once the first frame is presented (also used by the idle check).
std::string firstFrameReport();

}  // namespace pq::app
