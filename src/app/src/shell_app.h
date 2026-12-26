#pragma once

// The DAW in the window (T3.7; TB.3): the open projects (ProjectTab: document, engine, views, widget tree), one of them
// shown (TB.5), and what the app has once beside them: the audio and MIDI devices, the plugin scan, the browser's index,
// the SDL file dialogs, the preferences file's writer, file drops, F12, quitting. The window loop (commands.cpp) treats the
// shown project's widget tree like any other and calls three hooks:
//   handleEvent(e, consumed)  after the tree saw an SDL event: dialog results, quit confirmation, SDL text input on/off
//                             with text focus; returns true when the loop must not act on the event itself
//   onFramePresented()        after each presented frame: first-frame timing log, the --idle-check measurement, the
//                             autosave policy (AS.1: pq/app/autosave.h; a one-shot timer wakes it when no frame comes)
//   exitCode(rc)              the process exit code (the idle check's verdict)
//
// A tab switch (activate; docs/plans/TB.md section 1): the shown project lets go (a drag, held keys, the transport; a
// recording's take goes into its document); the next one's link is unparked; the audio output fades over to its engine
// without a driver restart, the MIDI ports and the MTS-ESP master follow; the last one parks (its reverb tail is run off
// where nobody hears it, then it costs nothing); the window draws the other tree. What asks for a switch, an open or a
// close (an action, a menu) sits in the tree that goes away: the ProjectTabs functions post it.

#include <SDL3/SDL.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "pq/app/bug_reporter.h"
#include "pq/app/cli.h"
#include "pq/app/os_drop.h"
#include "pq/app/recording.h"
#include "pq/app/patch_preview.h"
#include "pq/app/plugin_scanner.h"
#include "pq/app/plugin_watchdog.h"
#include "pq/app/song_picture_maker.h"
#include "pq/app/startup.h"
#include "pq/app/tone_service.h"
#include "pq/app/user_settings.h"
#include "pq/core/result.h"
#include "pq/library/indexer.h"
#include "pq/ui/gpu.h"
#include "pq/ui/widget.h"
#include "project_tab.h"

namespace pq::app {

class SdlFileDialogs;
class AudioDeviceManager;
class MidiInputService;
class MtsEspMaster;
class SongFlight;
struct ReadProject;

// What the window loop does for the tabs (TB.5).
struct WindowHost {
  std::function<std::unique_ptr<ui::UiTree>()> makeTree;  // viewport, resources and clipboard set
  std::function<void(ui::UiTree*)> showTree;              // frames, input and the cursor are this tree's from now on (null: none)
  std::function<void()> drawNow;                          // a frame before the call returns (a question comes next)
  std::function<void(std::string_view, const ui::ThemeParts&)> applyTheme;  // TH.1
  views::FileDialogs* dialogs = nullptr;                  // tests; null: SDL's
  RecycleFn recycle;  // app-8: where discarded takes go (commands.cpp: recycleFiles). Empty: they stay (no test fills the user's bin)
  std::string songPictureExe;  // SS.2: the pqdaw that draws the songs' pictures; empty: none are drawn (a test must not start itself)
};

class ShellApp final : public views::ProjectTabs {
public:
  // The first tab, with options.project (if any), shown; then the devices.
  static Result<std::unique_ptr<ShellApp>> create(WindowHost host, SDL_Window* window, const CliOptions& options);
  ~ShellApp() override;
  ShellApp(const ShellApp&) = delete;
  ShellApp& operator=(const ShellApp&) = delete;

  bool handleEvent(const SDL_Event& e, bool consumedByTree);
  void onFramePresented();
  // VS.26: before every update of the tree: the time its frame is drawn for, seconds from now (ui::FrameClock).
  void setFrameTime(double fromNow) noexcept {
    if (ProjectLink* l = front().link()) l->setFrameTime(fromNow);
  }
  // AQ.21 (audit ui-core-8): a frame failed for good (the graphics driver was reset, or is out of memory) and the window loop
  // ends. A running take goes into the document, unsaved edits into the autosave (offered back at the next start), and
  // a message says what happened: the window used to vanish with up to a minute of work.
  void onFatalError(const std::string& why);
  int exitCode(int loopResult) const noexcept { return idleVerdict_ >= 0 ? idleVerdict_ : loopResult; }

  // TB.3: the project shown (there is always one).
  ProjectTab& front() noexcept { return *tabs_[front_]; }
  views::ViewContext& context() noexcept { return front().context(); }
  void invalidateTrees();  // TB.5: the theme changed: every tab's tree lays out and paints again when it is shown

  // ---- views::ProjectTabs (TB.5): posted, but tabs(), tabCount(), shows(), projectOpenIn() ----
  std::vector<Tab> tabs() const override;
  size_t tabCount() const override { return tabs_.size(); }
  bool shows(const views::ViewContext& asking) const override { return !tabs_.empty() && &tabs_[front_]->context() == &asking; }
  void showTab(uint32_t id) override;
  void stepTab(int by) override;
  void closeTab(uint32_t id) override;
  void newTab() override;
  void openTab(std::string dirUtf8) override;
  void importTab(std::string alsPathUtf8) override;
  void recoverTabs(Sessions sessions, Sessions rest) override;
  void flyTo(Flight f) override;  // SS.3: what is read meanwhile and when it is shown: song_flight.h
  FlightState flight() const override;
  void land() override;
  void cancelFlight() override;  // (this one is not posted: it replaces nothing)
  std::string projectOpenIn(std::string_view dirUtf8, const views::ViewContext& asking) const override;
  // ---- the same, now (not from inside a tree's dispatch) ----
  static constexpr size_t kNone = ~size_t{0};
  size_t indexOf(uint32_t id) const noexcept;  // kNone: closed
  ProjectTab* tabById(uint32_t id) noexcept;  // null: closed
  void activate(size_t tab);
  bool opening() const noexcept { return !opening_.empty(); }  // openTab: one is being read, or waits for its turn
  // "" an untitled project; `read`: it was read already (SS.3). false: it does not open; the status line says why.
  bool openNow(const std::string& dirUtf8, ReadProject* read = nullptr);
  bool importNow(const std::string& alsPathUtf8);
  void recoverNow(Sessions sessions, Sessions rest);
  void closeNow(uint32_t id);
  ui::DropEffect onOsDrag(const OsDragEvent& e);  // files over the window (T5.7; OsDropTarget's sink)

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
  ShellApp(WindowHost host, SDL_Window* window);
  void post(std::function<void()> fn);           // on the UI thread, when the event in hand is over
  void openNext();                               // OPT I7: the first of opening_ is read, then:
  void opened();                                 // it is open, or was refused
  Result<size_t> addTab(const std::string& project, ReadProject* read = nullptr);  // made and wired, not shown
  void endTake(ProjectTab& t);                   // before anything is asked of it: a drag, a take, what waited for them
  void leaveTab(size_t tab);                     // … nothing is asked any more: its files are left as a clean end leaves them, then:
  void destroyTab(size_t tab);                   // not the one shown
  void flown(uint32_t from, doc::Snapshot discarded);  // SS.4: a flight has arrived from that tab
  void closeGone(bool now = false);
  bool replaceable(ProjectTab& t);               // nothing in it would be missed
  uint32_t inputsBehind(const ProjectTab* shown) const;  // the input channels the other projects use
  void syncOpenProjects();                       // the browser's places: every open project's folder
  bool askAllToLeave();                          // quitting: true when every project may go
  void sayKept(ProjectTab& t);                   // app-8: the Recycle Bin did not take the takes it was to get
  void startDevices(ProjectLink& link, const views::AudioSettings& audio, const CliOptions& o);
  void startIndexer(const views::Library& lib);
  void updateTitle();
  void syncTextInput();
  void syncPreviewRate();
  // T5.7: files dragged in from Explorer (pq/app/os_drop.h): queued from the OLE callback, played into the tree here.
  void drainOsDrags();

  WindowHost host_;
  SDL_Window* window_;
  uint32_t userEvent_ = 0;  // the SDL event type of everything posted to the UI thread (shell_events.h)
  // What the app has once (AppServices lends it to the tabs). The destructor takes it apart around the tabs: their users
  // of the output and the index first, then the devices, then the links.
  AppServices services_;
  std::unique_ptr<ViewPrefsSaver> prefsSaver_;  // VS.0: the view preferences' writes (destroyed after the tabs, which post)
  std::unique_ptr<SdlFileDialogs> dialogs_;
  views::AudioSettings startAudio_;  // the settings the first engine was made for (without a device manager: every one)
  std::pair<std::string, ui::ThemeParts> theme_;  // TB.5: the choice applied last (each tab's context asks for its own)
  std::unique_ptr<PluginScanner> pluginScan_;  // VP.4: the background plugin scan (cache first); VP.7: its prefs port
  // T4.4: the circuit editor's patch preview, added into the device after the engine (declared before audio_: the
  // output stops calling it first).
  std::unique_ptr<PatchPreview> preview_;
  engine::AudioCallback previewCallback_{};
  std::unique_ptr<PluginWatchdog> watchdog_;  // PB.6: a hung editor call can be quit (lives until the tabs are gone)
  std::vector<std::unique_ptr<ProjectTab>> tabs_;  // TB.5: in the strip's order; never empty
  size_t front_ = 0;
  uint32_t lastTabId_ = 0;
  std::unique_ptr<AudioDeviceManager> audio_;  // T3.18: the device manager (owns the audio output; Ctrl+, prefs)
  std::unique_ptr<MidiInputService> midi_;     // T6.4: MIDI input ports (after audio_: closed first)
  std::unique_ptr<MtsEspMaster> mts_;          // VP.11: the MTS-ESP master (after audio_: deregistered first)
  std::unique_ptr<ToneService> tone_;          // VZ.3: the displays' tone preview (the output's monitor tone)
  std::unique_ptr<library::Indexer> indexer_;  // T5.10: the browser index of the places
  std::unique_ptr<BugReporter> bug_;           // T5.x-bugreport
  std::unique_ptr<SongFlight> flight_;         // SS.3
  // OPT I7: openTab reads and parses on a thread too, one project after the other, in the order they were asked for; the
  // window goes on meanwhile. What each does to the tabs is openNow's, when it was read.
  std::unique_ptr<SongFlight> reader_;
  std::vector<std::string> opening_;
  std::string openingText_;                    // … and the status line meanwhile
  std::unique_ptr<SongPictureMaker> pictureMaker_;  // SS.2; null: no pictures are drawn
  // SS.4: the tab the last flight left, while it was not shown since: closed at the next one, when nothing in it would be missed.
  uint32_t wayBack_ = 0;
  struct Gone {
    uint32_t tab = 0;
    doc::Snapshot discarded;  // "Don't Save" was said of this; null: only if there is nothing to save
  };
  std::vector<Gone> gone_;  // to be closed: that takes up to seconds (its plugins go), so once the view is at rest and the hands were for a moment
  uint64_t lastInput_ = 0;  // SDL_GetTicksNS
  // PQ_BUGREPORT_SCRIPT: the steps still to run (bug_reporter.h), one per timer tick.
  std::vector<std::string> bugScript_;
  double bugScriptEvery_ = 0.6;  // PF.9: seconds between its steps ("every:<s>")
  void runBugScriptStep();
  bool textInput_ = false;
  std::unique_ptr<OsDropTarget> drop_;  // T5.7
  std::vector<OsDragEvent> dropQueue_;
  ui::DropEffect dropEffect_ = ui::DropEffect::None;  // what the tree said last (the OLE callback's answer)
  std::vector<std::string> dropPaths_, dropProjects_;  // what is dragged; TB.6: ... as project folders, if they all are
  bool dropPosted_ = false;
  uint64_t quitAskedAt_ = 0;  // SDL ticks (ns) when the user was last asked about unsaved changes on quit
  bool quitAnswer_ = true;
  // TB.5: one quit's answers: the projects (and the state each was in) that go without a save, whether running work was
  // asked about. Kept over a Save As dialog, which starts the quit again when it has saved (quitAgain_).
  std::vector<std::pair<uint32_t, doc::Snapshot>> goUnsaved_;
  bool stopWork_ = false, quitAgain_ = false;
  bool quitConfirmed_ = false;  // AS.1: confirmQuit let a quit go ahead (a clean quit deletes the autosave)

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
