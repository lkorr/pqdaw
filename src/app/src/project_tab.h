#pragma once

// One open project of the window (TB.3, docs/plans/TB.md): its widget tree's shell, its ViewContext (the document), its
// playback link (engine, compiler, plugins, samples) and the services that work for that project alone. What belongs to
// the machine or the user (the window, the audio and MIDI devices, the plugin scan, the preferences file, the browser's
// index) is the ShellApp's and lent through AppServices. UI thread, except where a service posts (shell_events.h).
//
// Life:  create()      the link, the context, the project (Open::project), the views, the link attached to them
//        connect()     once the app's services exist: they are handed to the context, and what needs both is built
//        park()        another tab is shown (TB.5): it stays loaded, and does nothing until unpark()
//        disconnect()  everything that uses the app's services is gone; the engine may still be driven
//        ~ProjectTab   no device may drive the engine any more: the link lets go of the context and is destroyed

#include <SDL3/SDL.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "pq/app/autosave.h"
#include "pq/app/cli.h"
#include "pq/app/face_voices.h"
#include "pq/app/plugin_wake.h"
#include "pq/app/preview_service.h"
#include "pq/app/project_link.h"
#include "pq/app/sim_transport.h"
#include "pq/app/visualizer_service.h"
#include "pq/core/result.h"
#include "pq/library/indexer.h"
#include "pq/ui/widget.h"
#include "pq/views/prefs/audio_prefs.h"
#include "pq/views/project_tabs.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"

namespace pq::views {
class DeviceChainView;
}
namespace pq::views::project_patch {
class ProjectPatchView;
}

namespace pq::app {

class AudioDeviceManager;
class EditorHost;
class ExportService;
class PatchPreview;
class EditorSizes;
class PluginScanner;
class ProjectTab;
class RenderEditService;
struct ReadProject;  // song_flight.h
class ToneService;
class ViewPrefsSaver;

// What the app has once and every tab uses (ShellApp owns all of it; null: not there, e.g. no playback).
struct AppServices {
  SDL_Window* window = nullptr;
  void* hwnd = nullptr;
  uint32_t userEvent = 0;  // the registered event type (shell_events.h)
  views::FileDialogs* dialogs = nullptr;
  ViewPrefsSaver* prefsSaver = nullptr;
  AudioDeviceManager* audio = nullptr;
  PatchPreview* patchPreview = nullptr;
  ToneService* tone = nullptr;
  PluginScanner* pluginScan = nullptr;
  std::function<void(ProjectTab&)> titleChanged;  // its project's name or its unsaved mark
  views::ProjectTabs* tabs = nullptr;             // TB.5
  std::shared_ptr<SleepFolderUsers> sleepUsers;   // AF.3: one folder of renders for all tabs
  std::shared_ptr<media::PoolBudget> sampleMemory;  // TB.8: one limit for all tabs
  std::shared_ptr<views::Clipboards> clipboards;    // TB.9: a copy in one tab is pasted in another
  std::shared_ptr<EditorSizes> editorSizes;         // SS.2: how large the plugins' editors are
  std::shared_ptr<const doc::DeviceLibrary> devices;  // SS.8: one for all tabs' links, and for a song read for the next tab. Null: each link's own
  std::shared_ptr<views::SongSpace> songSpace;      // SS.1: the songs folder, the same map in every tab
  std::function<bool(uint32_t id, const std::string& dir)> sessionUsed;  // TB.7: a tab but `id` needs that Unsaved folder
  std::function<void(std::string_view, const ui::ThemeParts&)> applyTheme;  // TH.1
  std::function<void()> toggleFullscreen;                                   // FS.1
  std::function<bool()> handBusy;                                           // SS.8: PluginPool::setHandBusy
  RecycleFn recycle;                                                        // app-8: LinkConfig::recycle
};

class ProjectTab {
public:
  struct Open {
    std::string project;       // "" a new untitled one
    bool mustLoad = false;     // a project that does not open is an error (else: the new untitled one, and the status line)
    bool playback = true;      // false: the app has no engine (the first tab's could not start)
    ProjectTab* like = nullptr;  // TB.5: an open tab: preferences, library stores as it has them (null: the first tab)
    ReadProject* read = nullptr;  // SS.3: `project`, read on another thread already (it is taken)
  };
  // Builds the shell into `tree` (viewport and resources already set) and loads the project (if any). `id` ≥ 1 is
  // never used again in this run. `app` outlives the tab. The engine runs at `audio`'s rate.
  static Result<std::unique_ptr<ProjectTab>> create(const AppServices& app, uint32_t id, std::unique_ptr<ui::UiTree> tree,
                                                    const Open& open, const views::AudioSettings& audio);
  ~ProjectTab();
  ProjectTab(const ProjectTab&) = delete;
  ProjectTab& operator=(const ProjectTab&) = delete;

  void connect();
  void disconnect();
  void setIndexer(library::Indexer* indexer);  // the browser's index, made from the first tab's places
  void indexChanged();                         // it published (a parked tab looks when it is shown again)

  uint32_t id() const noexcept { return id_; }
  ui::UiTree& tree() noexcept { return *tree_; }
  views::ViewContext& context() noexcept { return *ctx_; }
  views::Shell& shell() noexcept { return *shell_; }
  ProjectLink* link() noexcept { return link_.get(); }  // null: the playback engine could not start
  EditorHost* editors() noexcept { return editors_.get(); }
  Autosaver* autosave() noexcept { return autosave_.get(); }

  void onEvent(int32_t code);  // a (tab) code of shell_events.h but kRunOnUi
  void framePresented();       // after each frame of this tab: the next pending plugin, the faces
  void pollAutosave();  // after each frame of any tab (TB.7: an edit just before a switch, a document recovered behind)
  // TB.5: another tab is about to be shown: drags, held keys, the transport and a recording (its take goes into this
  // document) end.
  void letGo();
  // TB.5: ... the user's preferences and library stores as `other` has them now.
  void follow(ProjectTab& other);
  // TB.4: the window shows another tab from now on / this one again (ProjectLink::park, unpark: the order around
  // AudioOutput::swapEngine is theirs). What looks at the sound stops, its plugin editors go; the autosave goes on.
  void park(std::function<void()> released);
  void unpark();
  void engineRateChanged();    // the engine was rebuilt at another rate: what plays or measures beside it follows
  // The autosave ends: `clean` (the user let it go, or nothing differs from the saved file) deletes what was written;
  // otherwise it stays for the recovery at the next start. app-8: an untitled project's is written once more, as the
  // project is now, and goes to the Recycle Bin beside its takes.
  void closeAutosave(bool clean);
  // TB.5: what closing the project would cancel, for "is still ...": an export or a bounce, a Collect All and Save. Null: nothing.
  const char* working() const;
  // Before closing asks: a render that is done (its post may not have run yet: a dialog about another project was open) and the
  // edits that waited for the drag closing has just ended (ViewContext::applyFromBackground) go into the project.
  void takeFinished();

private:
  ProjectTab(const AppServices& app, uint32_t id, std::unique_ptr<ui::UiTree> tree);
  void attachLink(bool projectLoaded, bool firstTab, double startMs, const doc::Snapshot& readAs, ReadProject* read);
  void makeEditors();
  void setUpLibrary(ProjectTab* like);
  void pumpEditors();
  bool arriving() const;
  void pumpPlugins();
  void onTempoMaybeChanged();
  // T5.12: an internal drag left the window: files (browser items) or clips (rendered to WAV) go out as an OLE drag.
  void onDragOut(ui::DragPayload p);
  std::function<void(std::function<void()>)> poster() const;

  const AppServices& app_;
  const uint32_t id_;
  std::unique_ptr<ui::UiTree> tree_;  // TB.5: its own, so a switch only changes which one is drawn (destroyed last)
  ProjectTab* like_ = nullptr;        // Open::like, until connect()
  // T3.17: the transport is the playback link (the engine); the simulated one only if the link cannot start. Declared
  // before ctx_ (the context holds a reference to the port).
  std::unique_ptr<SimulatedTransport> transport_;
  std::unique_ptr<ProjectLink> link_;
  // TMM.5: the meta faces' voice readers over the link's taps (after link_; before the views that bind them).
  std::unique_ptr<FaceVoiceHub> faceVoices_;
  views::project_patch::ProjectPatchView* faceView_ = nullptr;  // the view whose faces it feeds (owned by shell_)
  views::DeviceChainView* faceChain_ = nullptr;  // TMM.10: the Device view (chain meta devices' faces; owned by shell_; null while it is shelved, SV.1)
  std::unique_ptr<PreviewService> browserPreview_;  // T5.10: the browser's preview (the output's cue source)
  std::unique_ptr<VisualizerService> visualizer_;   // VS.1: the Visualizer's sources (goes before the link)
  std::unique_ptr<views::ViewContext> ctx_;
  std::unique_ptr<ExportService> export_;  // EX.2: the Export Audio job (its worker); destroyed before the context
  std::unique_ptr<RenderEditService> renderEdits_;  // FZ.4: flatten / bounce / consolidate renders (its worker)
  std::unique_ptr<views::Shell> shell_;
  views::ViewContext::Subscription titleSub_, tempoSub_;
  const void* tempoTimeline_ = nullptr;
  // AS.1: the autosave of this project's session folder (null without the playback link: no session folder).
  std::unique_ptr<Autosaver> autosave_;
  bool autosaveTimer_ = false;
  std::unique_ptr<EditorHost> editors_;  // VP.6: the plugin editors (windows, node editors); before link_ goes
  bool editorTickArmed_ = false;         // VP.6: the kEditorTick timer is armed
  bool pluginPollArmed_ = false;         // VP.4: the kPluginPoll timer is armed
  PluginWake pluginWake_;                // AU.2: at most one kPluginPump event queued
  bool connected_ = false;
  bool visualizerLooked_ = false;        // TB.4: its window was open when the tab was parked
  bool parked_ = false;
  bool indexMissed_ = false;             // TB.5: the index published while it was parked
  uint64_t tagsSeen_ = 0;                // TB.5: the tag store's version when it was parked
};

}  // namespace pq::app
