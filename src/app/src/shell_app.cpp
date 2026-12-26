#include "shell_app.h"

#include "pq/app/midi_input.h"
#include "pq/app/mts_esp.h"

#include <algorithm>
#include <cstring>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <vector>
#include <string_view>
#include <utility>

#include "pq/app/audio_manager.h"
#include "pq/app/editor_host.h"
#include "pq/app/editor_sizes.h"
#include "pq/app/os_drag.h"
#include "pq/app/pipeline_cache.h"
#include "pq/app/startup.h"
#include "pq/app/user_settings.h"
#include "pq/compile/compile.h"
#include "pq/core/file_io.h"
#include "pq/meta/user_defaults.h"
#include "pq/ui/code_editor.h"
#include "pq/views/browser/library.h"
#include "pq/views/circuit/patch_player.h"
#include "pq/views/panel/style_schemas.h"
#include "pq/views/shell/recover_recordings.h"
#include "pq/views/song_space.h"
#include "shell_events.h"
#include "song_flight.h"

namespace pq::app {

namespace {

// File dialogs run their callback on another thread on some platforms: results are posted to the UI thread as a
// user event carrying the path (owned by the event until delivered) and the request id.
struct Ticket {
  uint32_t eventType;
  uint32_t request;
};

// AL.1: Open also takes an Ableton Live Set (imported as a new project).
const SDL_DialogFileFilter kProjectFilter[] = {{"pqdaw project (project.pqd)", "pqd"}, {"Ableton Live Set (*.als)", "als"}};
const SDL_DialogFileFilter kAlsFilter[] = {{"Ableton Live Set (*.als)", "als"}};
const SDL_DialogFileFilter kScalaFilter[] = {{"Scala scale (*.scl)", "scl"}};
const SDL_DialogFileFilter kMidiFilter[] = {{"MIDI file (*.mid)", "mid;midi"}};
const SDL_DialogFileFilter kPatchFilter[] = {{"pqdaw patch (*.pqp)", "pqp"}};  // T4.2: View > Open Patch in Circuit View

}  // namespace

// --- SDL file dialogs -----------------------------------------------------------------------------------

class SdlFileDialogs final : public views::FileDialogs {
public:
  SdlFileDialogs(SDL_Window* window, uint32_t eventType) : window_(window), eventType_(eventType) {}

  void chooseProjectToOpen(PathCallback done) override {
    pending_ = std::move(done);
    SDL_ShowOpenFileDialog(&SdlFileDialogs::onResult, new Ticket{eventType_, ++request_}, window_, kProjectFilter, 2, nullptr,
                           false);
  }
  void chooseAbletonSet(PathCallback done) override {  // AL.1: File > Import Ableton Set
    pending_ = std::move(done);
    SDL_ShowOpenFileDialog(&SdlFileDialogs::onResult, new Ticket{eventType_, ++request_}, window_, kAlsFilter, 1, nullptr,
                           false);
  }
  void showReport(std::string_view title, std::string_view text) override {  // AL.1: the import report
    const std::string t(title), m(text);
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, t.c_str(), m.c_str(), window_);
  }
  void chooseProjectToSave(std::string_view suggestedName, PathCallback done) override {
    pending_ = std::move(done);
    const std::string where(suggestedName == "Untitled" ? std::string_view{} : suggestedName);
    SDL_ShowSaveFileDialog(&SdlFileDialogs::onResult, new Ticket{eventType_, ++request_}, window_, kProjectFilter, 1,
                           where.empty() ? nullptr : where.c_str());
  }
  void chooseScalaFile(PathCallback done) override {
    pending_ = std::move(done);
    SDL_ShowOpenFileDialog(&SdlFileDialogs::onResult, new Ticket{eventType_, ++request_}, window_, kScalaFilter, 1, nullptr,
                           false);
  }
  void chooseScalaFileToSave(std::string_view suggestedName, PathCallback done) override {  // VP.8: Export .scl/.kbm
    pending_ = std::move(done);
    const std::string where(suggestedName);
    SDL_ShowSaveFileDialog(&SdlFileDialogs::onResult, new Ticket{eventType_, ++request_}, window_, kScalaFilter, 1,
                           where.empty() ? nullptr : where.c_str());
  }
  void chooseMidiFileToSave(std::string_view suggestedName, PathCallback done) override {  // MF.3: Export MIDI
    pending_ = std::move(done);
    const std::string where(suggestedName);
    SDL_ShowSaveFileDialog(&SdlFileDialogs::onResult, new Ticket{eventType_, ++request_}, window_, kMidiFilter, 1,
                           where.empty() ? nullptr : where.c_str());
  }
  void chooseFolder(PathCallback done) override {  // T5.8: Relink Missing Samples
    pending_ = std::move(done);
    SDL_ShowOpenFolderDialog(&SdlFileDialogs::onResult, new Ticket{eventType_, ++request_}, window_, nullptr, false);
  }
  void choosePatchFile(PathCallback done) override {
    pending_ = std::move(done);
    SDL_ShowOpenFileDialog(&SdlFileDialogs::onResult, new Ticket{eventType_, ++request_}, window_, kPatchFilter, 1, nullptr,
                           false);
  }
  // T5.10: the browser's context menu (pq/app/os_drop.h).
  void showInExplorer(const std::string& path) override { app::showInExplorer(path); }
  Status recycle(const std::string& path) override { return recycleFiles({pathFromUtf8(path)}); }
  views::SaveChoice askSaveChanges(std::string_view projectName) override {
    return askSave("Save changes to \"" + std::string(projectName) + "\" before closing it?");
  }
  views::SaveChoice askSave(const std::string& msg) {
    const SDL_MessageBoxButtonData buttons[] = {
        {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 0, "Save"},
        {0, 1, "Don't Save"},
        {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 2, "Cancel"},
    };
    SDL_MessageBoxData box{};
    box.flags = SDL_MESSAGEBOX_WARNING;
    box.window = window_;
    box.title = "pqdaw";
    box.message = msg.c_str();
    box.numbuttons = 3;
    box.buttons = buttons;
    int id = 2;
    if (!SDL_ShowMessageBox(&box, &id)) return views::SaveChoice::Cancel;
    return id == 0 ? views::SaveChoice::Save : id == 1 ? views::SaveChoice::Discard : views::SaveChoice::Cancel;
  }
  views::SaveChoice askSaveUntitled(std::string_view projectName, size_t recordings) override {
    return askSave("Save changes to \"" + std::string(projectName) + "\" before closing it?\n\n" + views::untitledTakesText(recordings));
  }
  void tell(std::string_view text) override {
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "pqdaw", std::string(text).c_str(), window_);
  }
  bool confirm(std::string_view question, std::string_view yes) override {  // TB.5
    const std::string msg(question), go(yes);
    const SDL_MessageBoxButtonData buttons[] = {
        {0, 0, go.c_str()},
        {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Cancel"},
    };
    SDL_MessageBoxData box{};
    box.flags = SDL_MESSAGEBOX_WARNING;
    box.window = window_;
    box.title = "pqdaw";
    box.message = msg.c_str();
    box.numbuttons = 2;
    box.buttons = buttons;
    int id = 1;
    return SDL_ShowMessageBox(&box, &id) && id == 0;
  }
  // TB.5: a project closed: what a dialog still open would answer to is gone.
  void forget() noexcept { pending_ = nullptr; }

  // UI thread: hands a result to the waiting callback (stale or cancelled requests are dropped).
  void deliver(const SDL_UserEvent& e) {
    std::unique_ptr<std::string> path(static_cast<std::string*>(e.data1));
    const auto request = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(e.data2));
    if (request != request_ || !pending_) return;
    PathCallback cb = std::move(pending_);
    pending_ = nullptr;
    cb(path ? *path : std::string());
  }

private:
  static void SDLCALL onResult(void* user, const char* const* files, int /*filter*/) {
    std::unique_ptr<Ticket> t(static_cast<Ticket*>(user));
    auto* path = new std::string(files && files[0] ? files[0] : "");
    if (!files) std::fprintf(stderr, "pqdaw: file dialog failed: %s\n", SDL_GetError());
    pushUser(t->eventType, kDialogResult, path, reinterpret_cast<void*>(static_cast<uintptr_t>(t->request)));
  }

  SDL_Window* window_;
  uint32_t eventType_;
  uint32_t request_ = 0;
  PathCallback pending_;
};

// --- ShellApp -------------------------------------------------------------------------------------------

std::string firstFrameReport() {
  char buf[160];
  std::snprintf(buf, sizeof buf, "first frame %.1f ms after main() (%.1f ms after process creation)", msSinceMainEntry(),
                msSinceProcessCreation());
  return buf;
}

ShellApp::ShellApp(WindowHost host, SDL_Window* window) : host_(std::move(host)), window_(window) {}

Result<std::unique_ptr<ShellApp>> ShellApp::create(WindowHost host, SDL_Window* window, const CliOptions& o) {
  std::unique_ptr<ShellApp> app(new ShellApp(std::move(host), window));
  app->userEvent_ = SDL_RegisterEvents(1);
  if (app->userEvent_ == 0) return Error{ErrorCode::Device, std::string("SDL_RegisterEvents: ") + SDL_GetError(), {}};
  // T3.18: the audio settings (user settings file + this run's device flags) decide the engine's sample rate.
  std::vector<std::string> settingsWarnings;
  const views::AudioSettings audio = AudioDeviceManager::startupSettings(o, userSettingsPath(), &settingsWarnings);
  for (const std::string& w : settingsWarnings) std::fprintf(stderr, "pqdaw: settings: %s (default used)\n", w.c_str());
  app->startAudio_ = audio;
  app->prefsSaver_ = std::make_unique<ViewPrefsSaver>(userSettingsPath());
  // VZ.1: the display modules' saved defaults (SAVE DEFAULT on their sheets): new instances start from them.
  loadMetaDefaults(userSettingsPath());
  meta::setUserDefaultsSink([](std::string_view type, const meta::DataPtr& d) {
    if (d == nullptr) return;
    if (Status s = saveMetaDefault(userSettingsPath(), type, *d); !s.ok()) std::fprintf(stderr, "pqdaw: %s\n", s.error().message.c_str());
  });
  app->dialogs_ = std::make_unique<SdlFileDialogs>(window, app->userEvent_);
  ShellApp* raw = app.get();
  AppServices& sv = app->services_;
  sv.window = window;
  sv.hwnd = SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
  sv.userEvent = app->userEvent_;
  sv.dialogs = app->host_.dialogs != nullptr ? app->host_.dialogs : app->dialogs_.get();
  sv.prefsSaver = app->prefsSaver_.get();
  sv.titleChanged = [raw](ProjectTab& t) {
    if (&t == &raw->front()) raw->updateTitle();
    raw->syncOpenProjects();
    raw->notifyTabs();
  };
  sv.tabs = raw;
  sv.sleepUsers = std::make_shared<SleepFolderUsers>();
  if (auto lib = loadDeviceLibrary()) sv.devices = std::move(*lib);  // SS.8 (else each link loads its own, and says why it cannot)
  sv.sampleMemory = std::make_shared<media::PoolBudget>();
  sv.recycle = app->host_.recycle;
  sv.handBusy = [raw] {  // SS.8
    constexpr uint64_t kPause = 250'000'000;
    return (raw->lastInput_ != 0 && SDL_GetTicksNS() - raw->lastInput_ < kPause) || SDL_GetMouseState(nullptr, nullptr) != 0;
  };
  sv.sessionUsed = [raw](uint32_t id, const std::string& dir) {
    return std::any_of(raw->tabs_.begin(), raw->tabs_.end(), [&](const auto& t) { return t->id() != id && t->context().usesSession(dir); });
  };
  sv.clipboards = std::make_shared<views::Clipboards>();
  sv.clipboards->setFolder(clipboardFolder());
  sv.editorSizes = std::make_shared<EditorSizes>(editorSizesFile());  // SS.2
  // SS.1: read on its own worker when someone looks out past the song.
  sv.songSpace = std::make_shared<views::SongSpace>(songPlacesFile(), songsFolderDir(), [raw](std::function<void()> fn) { raw->post(std::move(fn)); }, songPicturesDir());
  // SS.2: a second pqdaw draws them, as they are looked at.
  if (!app->host_.songPictureExe.empty()) app->pictureMaker_ = std::make_unique<SongPictureMaker>(app->host_.songPictureExe, [raw](const views::SongPictures::Wanted& song, bool ok, const std::string& why) {
    raw->post([raw, song, ok, why] {
      if (!ok) std::fprintf(stderr, "pqdaw: no picture of a song: %s\n", why.c_str());
      if (raw->services_.songSpace) raw->services_.songSpace->pictures().made(song, ok);
    });
  });
  sv.songSpace->pictures().setMaker(app->pictureMaker_.get());
  sv.songSpace->onFolder = [](const std::string& dir) {
    if (const Status s = saveSongsFolderSetting(userSettingsPath(), dir); !s.ok()) std::fprintf(stderr, "pqdaw: %s\n", s.error().message.c_str());
  };
  // SS.3
  const auto isOpen = [raw](const std::string& dir) {
    return std::any_of(raw->tabs_.begin(), raw->tabs_.end(), [&](const auto& t) { return views::sameFolder(t->context().projectDir(), dir); });
  };
  app->reader_ = std::make_unique<SongFlight>(SongFlight::Host{  // OPT I7
      [raw](std::function<void()> fn) { raw->post(std::move(fn)); },
      isOpen,
      [] {},  // (a take that runs goes on until the project is there: openNow puts this one away then, as ever)
      [raw](const Flight& f, ReadProject* read) {
        (void)raw->openNow(f.path, read);
        raw->opened();
        return std::string();
      },
      sv.devices});
  app->flight_ = std::make_unique<SongFlight>(SongFlight::Host{
      [raw](std::function<void()> fn) { raw->post(std::move(fn)); },
      isOpen,
      [raw] { raw->endTake(raw->front()); },
      [raw](const Flight& f, ReadProject* read) {
        const uint32_t from = raw->front().id();
        const doc::Snapshot discarded = f.discards && f.discards() ? raw->front().context().doc() : nullptr;
        const bool shown = f.liveSet ? raw->importNow(f.path) : raw->openNow(f.path, read);
        if (shown) raw->notifyTabs();  // (it may have been this very tab: saved there since)
        if (shown) raw->flown(from, discarded);
        return shown ? std::string() : raw->front().context().status();
      },
      sv.devices});
  // TH.1; TB.5: a tab shown again takes over the choice another tab made (ProjectTab::follow), which is applied already.
  sv.applyTheme = [raw](std::string_view id, const ui::ThemeParts& parts) {
    if (raw->theme_.first == id && raw->theme_.second == parts) return;
    raw->theme_ = {std::string(id), parts};
    if (raw->host_.applyTheme) raw->host_.applyTheme(id, parts);
  };
  // FS.1: F11 / View > Full Screen: SDL's borderless desktop mode (no display mode change, so plugin editor windows
  // still open above it and Alt+Tab is instant); leaving restores the size, position and maximised state.
  sv.toggleFullscreen = [raw] {
    const bool on = (SDL_GetWindowFlags(raw->window_) & SDL_WINDOW_FULLSCREEN) != 0;
    if (!SDL_SetWindowFullscreen(raw->window_, !on))
      raw->front().context().setStatus(std::string("Full screen failed: ") + SDL_GetError());
  };
  // TB.3: the project, its views and its engine; then what the app has once, which needs an engine; then the two joined.
  auto tab = ProjectTab::create(sv, ++app->lastTabId_, app->host_.makeTree(),
                                {.project = o.project, .mustLoad = o.mode != Mode::Window}, audio);
  if (!tab) return std::move(tab).error();
  app->tabs_.push_back(std::move(*tab));
  ProjectTab& first = app->front();
  app->host_.showTree(&first.tree());
  app->theme_ = {first.context().viewPrefs().theme, first.context().viewPrefs().themeParts};
  if (first.link() != nullptr) app->startDevices(*first.link(), audio, o);
  // T5.7: Explorer drops through our own OLE drop target (SDL's reports file names only at the drop and no key state:
  // pq/app/os_drop.h). Turning SDL's drop events off revokes its target; ours takes the window.
  for (SDL_EventType t : {SDL_EVENT_DROP_FILE, SDL_EVENT_DROP_TEXT, SDL_EVENT_DROP_BEGIN, SDL_EVENT_DROP_COMPLETE,
                          SDL_EVENT_DROP_POSITION})
    SDL_SetEventEnabled(t, false);
  if (sv.hwnd != nullptr) {
    auto drop = OsDropTarget::registerOn(sv.hwnd, [raw](const OsDragEvent& e) { return raw->onOsDrag(e); });
    if (drop) app->drop_ = std::move(*drop);
    else std::fprintf(stderr, "pqdaw: file drops unavailable: %s\n", drop.error().message.c_str());
    if (first.link() != nullptr && first.link()->pluginPool() != nullptr) {
      // PB.6: a plugin's editor call that hangs the UI thread: the user is asked (from another thread) whether to quit.
      PluginWatchdog::Config wc;
      wc.window = sv.hwnd;
      app->watchdog_ = std::make_unique<PluginWatchdog>(std::move(wc));
    }
  }
  first.connect();
  app->startIndexer(first.context().library());
  first.setIndexer(app->indexer_.get());
  cleanDragOutFolder();  // T5.12: the temporary WAV files of earlier sessions' drags go now
  // T5.x-bugreport: F12. Costs nothing until the key: a few stores per input event, an append per status change.
  app->bug_ = std::make_unique<BugReporter>(first.shell(), first.link(), app->audio_.get(), bugReportRoot());
  app->bug_->setPoster([type = app->userEvent_](std::function<void()> fn) { postToUi(type, 0, std::move(fn)); });
  app->bug_->describeTabs = [raw] {  // TB.5
    std::string s;
    for (const Tab& t : raw->tabs())
      if (!t.shown) s += (s.empty() ? "- other open projects: \"" : ", \"") + t.name + "\"" + (t.changed ? " (unsaved changes)" : "");
    return s.empty() ? s : s + "\n";
  };
  if (const char* script = std::getenv("PQ_BUGREPORT_SCRIPT"); script && *script) {
    std::string_view s(script);
    while (!s.empty()) {
      const size_t semi = s.find(';');
      std::string step(s.substr(0, semi));
      if (!step.empty()) app->bugScript_.push_back(std::move(step));
      s = semi == std::string_view::npos ? std::string_view{} : s.substr(semi + 1);
    }
    std::reverse(app->bugScript_.begin(), app->bugScript_.end());  // popped from the back
  }
  app->updateTitle();
  app->idleSeconds_ = o.idleCheckSeconds;
  return app;
}

// The audio output, MIDI, MTS-ESP, the monitor sources and the plugin scan: once per app, around the first engine.
void ShellApp::startDevices(ProjectLink& link, const views::AudioSettings& audio, const CliOptions& o) {
  audio_ = std::make_unique<AudioDeviceManager>(link, audio, ManagerHooks{}, o.device);
  markStartupPhase("  link: audio device manager");
  // The output notifies from its threads: post to the UI thread, which polls the manager (follows a device rate
  // change, refreshes the preferences window).
  audio_->setUiNotify([](void* self) { pushUser(static_cast<ShellApp*>(self)->userEvent_, kAudioChanged); }, this);
  services_.audio = audio_.get();
  // T6.4: MIDI input ports (RtMidi, WinMM) into the link's live input rings; Preferences → MIDI through the manager.
  // While a port is open the output does not suspend in the background. $PQ_NO_MIDI=1 (test runs of the exe) opens
  // none: a WinMM input port is exclusive, and a test must not take the user's controller.
  const char* noMidi = std::getenv("PQ_NO_MIDI");
  const bool midiOff = noMidi != nullptr && *noMidi != '\0' && *noMidi != '0';
  if (!midiOff) {
    const std::string settingsPath = userSettingsPath();
    midi_ = std::make_unique<MidiInputService>(
        link, makeWinMmSource(), loadMidiSettings(settingsPath),
        [settingsPath](const std::vector<MidiPortSetting>& v) { (void)saveMidiSettings(settingsPath, v); });
    AudioOutput* out = &audio_->output();
    midi_->setOpenListener([out](bool on) { out->setKeepRunning(on); });
    audio_->setMidi(midi_.get());
    // PX.2: the ports are listed and opened right after the first frame (onFramePresented): WinMM's enumeration and
    // opens took ≈ 57 ms on the UI thread here, on the critical path once the views are built beside Vulkan.
  }
  markStartupPhase("  link: MIDI inputs");
  // VP.11: the MTS-ESP master (LibMTS loaded when the switch is on or Preferences asks; registered when on).
  mts_ = std::make_unique<MtsEspMaster>();
  audio_->setMtsEsp(mts_.get());
  // T4.4: the circuit editor's patch preview plays through the same device, attached only while it plays.
  PreviewConfig pc;
  pc.sampleRate = link.engine().config().sampleRate;
  pc.jit = compile::jitUnitBackend(true);  // Q111 C: a voice-group image first, the pair image after it
  preview_ = std::make_unique<PatchPreview>(pc);
  previewCallback_ = preview_->callback();
  preview_->onActiveChanged = [this](bool on) {
    if (audio_) audio_->output().setExtraSource(on ? &previewCallback_ : nullptr);
  };
  services_.patchPreview = preview_.get();
  markStartupPhase("  link: MTS-ESP, patch preview");
  // VZ.3: the Spectrum's / Spectrogram's tone preview, out of the output's monitor pair (never the project).
  tone_ = std::make_unique<ToneService>(audio_->output());
  services_.tone = tone_.get();
  // VP.4: the plugin scan in the background (the cache first; children only for new or changed files), so the
  // Device view's + menu lists the plugins. $PQ_NO_PLUGIN_SCAN=1 (and test runs of the exe, $PQ_NO_MIDI=1) skip it.
  const char* noScan = std::getenv("PQ_NO_PLUGIN_SCAN");
  if (!midiOff && (noScan == nullptr || *noScan == '\0' || *noScan == '0')) {
    PluginScanner::Config sc;
    const char* base = SDL_GetBasePath();  // UTF-8, ends with a separator
    sc.childExe = std::string(base != nullptr ? base : "") + "pqdaw.exe";
    sc.settingsFile = userSettingsPath();
    sc.defaultFolders = plugins::defaultScanFolders();
    sc.folders = loadPluginFolders(sc.settingsFile);
    // VP.7: a finished scan reaches the views on the UI thread (the browser's Plugins category, the + menu).
    sc.onFinished = [type = userEvent_, this] {
      postToUi(type, 0, [this] {
        for (const auto& t : tabs_) t->context().pluginCatalogChanged();
      });
    };
    pluginScan_ = std::make_unique<PluginScanner>(std::move(sc));
    services_.pluginScan = pluginScan_.get();
    pluginScan_->start();
  }
  markStartupPhase("link attached, audio device opening in the background");
}

// T5.10: the browser's index of its places (background indexer), beside the tags and use counts.
void ShellApp::startIndexer(const views::Library& lib) {
  // GU.8: the user's style schemas beside the User Library's other files.
  if (Status s = views::panel::StyleSchemas::shared().setFile(lib.userPath("Styles\\schemas.json")); !s)
    std::fprintf(stderr, "pqdaw: %s\n", s.error().message.c_str());
  library::IndexerConfig ic;
  if (const std::string data = libraryDataDir(); !data.empty())
    ic.dataDir = std::filesystem::path(std::u8string(data.begin(), data.end()));
  ic.places = lib.places();
  indexer_ = std::make_unique<library::Indexer>(std::move(ic));
  indexer_->setOnChange([this, type = userEvent_](uint64_t) {
    postToUi(type, 0, [this] {
      for (const auto& t : tabs_) t->indexChanged();
    });
  });
  indexer_->start();
}

ShellApp::~ShellApp() {
  flight_.reset();  // SS.3: its thread has ended
  reader_.reset();
  if (services_.songSpace) services_.songSpace->pictures().setMaker(nullptr);
  pictureMaker_.reset();  // SS.2: … and the helper
  if (host_.showTree) host_.showTree(nullptr);
  if (watchdog_) watchdog_->setQuitting(true);  // PB.6: a plugin hanging the shutdown ends the process (no question)
  // AS.1: a clean quit (confirmQuit let it go ahead, or nothing differs from the saved file) deletes the autosave; any
  // other exit keeps what was written (the pending write still runs) for the recovery at the next start.
  for (const auto& t : tabs_) t->closeAutosave(quitConfirmed_);
  drop_.reset();  // T5.7: no OLE callback reaches a half-destroyed shell
  cleanDragOutFolder();
  if (preview_) preview_->onActiveChanged = nullptr;
  for (const auto& t : tabs_) t->disconnect();  // the views, the plugin editors, what uses the output or the index
  bug_.reset();
  tone_.reset();
  indexer_.reset();
  if (audio_) audio_->setMidi(nullptr);
  if (audio_) audio_->setMtsEsp(static_cast<MtsEspMaster*>(nullptr));  // VP.11: deregistered, the link lets go of it
  mts_.reset();
  midi_.reset();   // T6.4: the ports close (no callback pushes into the link's rings afterwards)
  for (const auto& t : tabs_)
    if (t->link() != nullptr) t->link()->unpark();  // TB.5: (its worker may be waiting for the output to let its engine go)
  audio_.reset();  // the device stops calling the engine (and the preview)
  tabs_.clear();   // the links
}

ProjectTab* ShellApp::tabById(uint32_t id) noexcept {
  const size_t i = indexOf(id);
  return i != kNone ? tabs_[i].get() : nullptr;
}

// ---- Tabs (TB.5) ----------------------------------------------------------------------------------------------------

size_t ShellApp::indexOf(uint32_t id) const noexcept {
  for (size_t i = 0; i < tabs_.size(); ++i)
    if (tabs_[i]->id() == id) return i;
  return kNone;
}

void ShellApp::post(std::function<void()> fn) { postToUi(userEvent_, 0, std::move(fn)); }

std::vector<views::ProjectTabs::Tab> ShellApp::tabs() const {
  std::vector<Tab> v;
  for (size_t i = 0; i < tabs_.size(); ++i) {
    const views::ViewContext& c = tabs_[i]->context();
    v.push_back({tabs_[i]->id(), c.projectName(), c.projectDir(), c.dirty(), i == front_});
  }
  return v;
}

std::string ShellApp::projectOpenIn(std::string_view dir, const views::ViewContext& asking) const {
  for (const auto& t : tabs_)
    if (&t->context() != &asking && views::sameFolder(t->context().projectDir(), dir)) return t->context().projectName();
  return {};
}

void ShellApp::showTab(uint32_t id) {
  post([this, id] {
    if (const size_t i = indexOf(id); i != kNone) activate(i);
  });
}
void ShellApp::stepTab(int by) {
  post([this, by] {
    const auto n = static_cast<int64_t>(tabs_.size());
    activate(static_cast<size_t>(((static_cast<int64_t>(front_) + by) % n + n) % n));
  });
}
void ShellApp::closeTab(uint32_t id) {
  post([this, id = id != 0 ? id : front().id()] { closeNow(id); });
}
void ShellApp::newTab() {
  post([this] { openNow({}); });
}
void ShellApp::openTab(std::string dir) {
  post([this, dir = std::move(dir)] {
    flight_->end();
    opening_.push_back(dir);
    if (opening_.size() == 1) openNext();
  });
}
void ShellApp::openNext() {
  Flight f;
  f.path = opening_.front();
  f.stopped = [this](const std::string&) {  // it cannot be read: openNow says so where it always did
    (void)openNow(opening_.front());
    opened();
  };
  openingText_ = "Opening " + views::projectNameOf(f.path) + "\xE2\x80\xA6";
  front().context().setStatus(openingText_);
  reader_->start(std::move(f));
  reader_->land();
}
void ShellApp::opened() {
  for (const auto& t : tabs_)
    if (t->context().status() == openingText_) t->context().setStatus({});
  opening_.erase(opening_.begin());
  if (!opening_.empty()) post([this] { openNext(); });
}
void ShellApp::recoverTabs(Sessions sessions, Sessions rest) {
  post([this, s = std::move(sessions), r = std::move(rest)]() mutable { recoverNow(std::move(s), std::move(r)); });
}
void ShellApp::importTab(std::string als) {
  post([this, als = std::move(als)] { importNow(als); });
}

// SS.3
void ShellApp::flyTo(Flight f) {
  post([this, f = std::move(f)] { flight_->start(f); });
}
views::ProjectTabs::FlightState ShellApp::flight() const { return flight_ != nullptr ? flight_->state() : FlightState{}; }
void ShellApp::land() {
  post([this] { flight_->land(); });
}
void ShellApp::cancelFlight() {
  if (flight_ != nullptr) flight_->cancel();
}

uint32_t ShellApp::inputsBehind(const ProjectTab* shown) const {
  uint32_t n = 0;
  for (const auto& t : tabs_)
    if (t.get() != shown && t->link() != nullptr) n = std::max(n, t->link()->usedAudioInputs());
  return n;
}

void ShellApp::syncOpenProjects() {
  std::vector<std::string> dirs;
  for (const auto& t : tabs_)
    if (const std::string& d = t->context().projectDir(); !d.empty()) dirs.push_back(d);
  for (const auto& t : tabs_) t->context().library().setOpenProjects(dirs);
}

void ShellApp::invalidateTrees() {
  for (const auto& t : tabs_) t->tree().invalidateAll();
}

void ShellApp::activate(size_t i) {
  if (i >= tabs_.size() || i == front_) return;
  flight_->end();
  ProjectTab& old = front();
  ProjectTab& next = *tabs_[i];
  if (next.id() == wayBack_) wayBack_ = 0;
  std::erase_if(gone_, [&](const Gone& g) { return g.tab == next.id(); });
  old.letGo();
  if (preview_) preview_->stop();
  if (audio_ && audio_->testTone()) audio_->setTestTone(false, -20.0f, 440.0f);  // a switch stops everything that sounds
  next.follow(old);
  // The order is AudioOutput::swapEngine's and ProjectLink::park's: a tail run of the next engine ends before the audio
  // thread takes it; the old one's starts when the audio thread has let go of it.
  next.unpark();
  front_ = i;
  if (audio_ && next.link() != nullptr) {
    audio_->retarget(*next.link(), inputsBehind(&next));
    if (midi_) midi_->retarget(*next.link());
  }
  old.park(audio_ ? std::function<void()>([out = &audio_->output()] { out->waitSwapped(); }) : std::function<void()>());
  if (bug_) bug_->retarget(next.shell(), next.link());
  host_.showTree(&next.tree());
  next.context().setFullscreen((SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) != 0);
  syncPreviewRate();
  updateTitle();
  syncTextInput();
  notifyTabs();
}

Result<size_t> ShellApp::addTab(const std::string& project, ReadProject* read) {
  const views::AudioSettings audio = audio_ ? audio_->settings() : startAudio_;
  auto made = ProjectTab::create(services_, ++lastTabId_, host_.makeTree(),
                                 {.project = project, .mustLoad = true, .playback = front().link() != nullptr, .like = &front(), .read = read}, audio);
  if (!made) return std::move(made).error();
  tabs_.push_back(std::move(*made));
  ProjectTab& t = *tabs_.back();
  t.connect();
  syncOpenProjects();  // (one list for all before the index hears of it)
  t.setIndexer(indexer_.get());
  notifyTabs();
  return tabs_.size() - 1;
}

bool ShellApp::replaceable(ProjectTab& t) {
  return t.context().untouched() && !t.working() && (t.link() == nullptr || (!t.link()->recordingActive() && !t.link()->takeWaits()));
}

bool ShellApp::openNow(const std::string& dir, ReadProject* read) {
  flight_->end();
  if (!dir.empty()) {
    for (size_t i = 0; i < tabs_.size(); ++i)
      if (views::sameFolder(tabs_[i]->context().projectDir(), dir)) {
        activate(i);
        front().context().setStatus(front().context().projectName() + " is open already");
        return true;
      }
    if (replaceable(front())) {  // as a new window's empty page: nobody wants it kept beside
      front().letGo();
      if (read != nullptr) {
        read->giveTo(front().context(), read->project.project);
        front().context().openProject(dir, std::move(read->project), read->repairs);
      } else if (!front().context().openProject(dir).ok()) return false;
      front().context().fitTimeWindow();
      return true;
    }
  }
  const Result<size_t> made = addTab(dir, read);
  if (!made) {
    front().context().setStatus(dir.empty() ? "Could not open another project: " + made.error().message : made.error().message);
    return false;
  }
  activate(*made);
  if (dir.empty()) front().context().fitTimeWindow();  // BR22.L: (the default zoom)
  front().context().setStatus(dir.empty() ? std::string("New project") : front().context().status());
  return true;
}

bool ShellApp::importNow(const std::string& als) {
  flight_->end();
  const bool here = replaceable(front());
  size_t at = front_;
  if (!here) {
    const Result<size_t> made = addTab({});
    if (!made) {
      front().context().setStatus("Could not open another project: " + made.error().message);
      return false;
    }
    at = *made;
  }
  views::ViewContext& c = tabs_[at]->context();
  if (c.importAbletonSetFile(als, true)) {
    c.fitTimeWindow();
    activate(at);
    return true;
  }
  if (!here) {
    const std::string why = c.status();
    destroyTab(at);
    front().context().setStatus(why);
  }
  return false;
}

void ShellApp::recoverNow(Sessions sessions, Sessions rest) {
  flight_->end();
  uint32_t show = 0;  // the first one recovered
  std::vector<uint32_t> done;
  Sessions left;  // still offered
  std::string failed;
  for (const views::ViewContext::StaleRecordings& s : sessions) {
    const std::string origin = s.autosave ? s.autosave->originDir : std::string();
    size_t at = tabs_.size();
    for (size_t i = 0; i < tabs_.size() && !origin.empty(); ++i)
      if (views::sameFolder(tabs_[i]->context().projectDir(), origin)) at = i;
    bool made = false, ok = false;
    if (at < tabs_.size()) {
      // Open already (a folder is open once): replaced there, unless that is one just recovered: the same project from two
      // crashes, the user picks.
      const auto went = std::make_shared<std::optional<bool>>();
      if (std::find(done.begin(), done.end(), tabs_[at]->id()) == done.end()) {
        activate(at);
        front().letGo();
        if (host_.drawNow) host_.drawNow();  // the question is about what is on the screen
        front().context().guardUnsaved([this, id = front().id(), s, went] {  // (by value: a Save As would answer later)
          if (const size_t i = indexOf(id); i != kNone) *went = tabs_[i]->context().recoverAutosave(s);
        });
      }
      if (!*went) {
        left.push_back(s);
        continue;
      }
      ok = **went;
    } else {
      at = front_;
      if (replaceable(front())) {
        front().letGo();
      } else {
        const Result<size_t> t = addTab({});
        if (!t) {
          failed = "Could not open another project: " + t.error().message;
          left.push_back(s);
          continue;
        }
        at = *t;
        made = true;
      }
      views::ViewContext& c = tabs_[at]->context();
      ok = s.autosave ? c.recoverAutosave(s) : c.recoverStaleRecordings(s);
    }
    if (ok) {
      done.push_back(tabs_[at]->id());
      if (show == 0) show = done.back();
      if (made) tabs_[at]->park({});  // it was never in front: its engine runs nowhere until it is shown
    } else {  // it stays on disk and is offered at the next start
      failed = tabs_[at]->context().status();
      if (made) destroyTab(at);
    }
  }
  if (const size_t i = indexOf(show); i != kNone) activate(i);
  if (done.size() > 1) front().context().setStatus("Recovered " + std::to_string(done.size()) + " projects");
  if (!failed.empty()) front().context().setStatus(failed);
  left.insert(left.end(), std::make_move_iterator(rest.begin()), std::make_move_iterator(rest.end()));
  (void)views::offerRecordingRecovery(front().shell(), std::move(left));
}

void ShellApp::endTake(ProjectTab& t) {
  t.shell().cancelInteraction();  // (a take waits while a control is held, a preview is not to be saved)
  if (t.link() != nullptr) t.link()->endRecording();  // the take is in the document before anything is asked
  t.takeFinished();                                   // ... and what waited for the drag that ends here (a bounce, dropped files)
}

void ShellApp::closeNow(uint32_t id) {
  size_t i = indexOf(id);
  if (i == kNone) return;
  if (i == front_) flight_->end();
  ProjectTab& t = *tabs_[i];
  endTake(t);
  if (tabs_.size() == 1 && replaceable(t)) return;    // the one empty project: there is nothing to close
  if (t.working() || t.context().asksToLeave()) {
    activate(i);
    if (host_.drawNow) host_.drawNow();  // the question is about what is on the screen
  }
  if (const char* what = t.working(); what != nullptr && !services_.dialogs->confirm("\"" + t.context().projectName() + "\" is still " + what + ". Closing it cancels that.", "Close"))
    return;
  if (t.context().askToLeave([this, id] { closeTab(id); }) == views::ViewContext::Leave::Stay) return;
  if (tabs_.size() == 1) {
    if (const Result<size_t> made = addTab({}); !made) {
      t.context().setStatus("Could not open another project: " + made.error().message);
      return;
    }
  }
  if (i == front_) activate(i + 1 < tabs_.size() ? i + 1 : i - 1);
  leaveTab(i);
}

void ShellApp::leaveTab(size_t i) {
  ProjectTab& t = *tabs_[i];
  t.context().leave();
  sayKept(t);
  t.closeAutosave(true);
  destroyTab(i);
}

// SS.4. The song that was left stays, stopped: the way back is instant and has its undo steps. Its tab goes when a third song has come, or, its changes
// with it, when that is what was said of it.
void ShellApp::flown(uint32_t from, doc::Snapshot discarded) {
  if (const uint32_t before = std::exchange(wayBack_, 0); before != 0 && before != from) gone_.push_back({before, nullptr});
  if (from != front().id()) {
    if (discarded != nullptr) gone_.push_back({from, std::move(discarded)});
    else if (!tabById(from)->context().asksToLeave()) wayBack_ = from;
  }
  closeGone();
}

void ShellApp::closeGone(bool now) {
  constexpr uint64_t kHandsOff = 1'000'000'000;
  if (gone_.empty()) return;
  if (!now && ((services_.songSpace && !services_.songSpace->arriving.expired()) || (lastInput_ != 0 && SDL_GetTicksNS() - lastInput_ < kHandsOff)))
    return startTimer(userEvent_, kCloseGone, 0.1);
  for (const Gone& g : std::exchange(gone_, {})) {
    const size_t i = indexOf(g.tab);
    if (i == kNone || i == front_) continue;
    ProjectTab& t = *tabs_[i];
    t.takeFinished();
    if (const char* what = t.working(); what != nullptr) {
      if (g.discarded != nullptr) front().context().setStatus("\"" + t.context().projectName() + "\" is still " + what + ": it stays in its tab");
      continue;
    }
    if (g.discarded != nullptr ? g.discarded == t.context().doc() : !t.context().asksToLeave()) leaveTab(i);
  }
}

void ShellApp::destroyTab(size_t i) {
  std::unique_ptr<ProjectTab> gone = std::move(tabs_[i]);
  tabs_.erase(tabs_.begin() + static_cast<std::ptrdiff_t>(i));
  if (front_ > i) --front_;
  if (dialogs_) dialogs_->forget();
  // The audio thread may still be fading its engine out, and a link that goes away does not wait for that itself (its
  // worker may not have come to it): AudioOutput::swapEngine's rule, an engine outlives the swap away from it.
  if (audio_) audio_->output().waitSwapped();
  gone.reset();
  syncOpenProjects();
  if (audio_ && front().link() != nullptr) audio_->retarget(*front().link(), inputsBehind(&front()));  // its inputs may close
  notifyTabs();
}

// Every changed project is shown and asked about in turn, the one shown first. Any Cancel keeps all of them as they are.
bool ShellApp::askAllToLeave() {
  flight_->end();
  closeGone(true);  // (answered already)
  if (!std::exchange(quitAgain_, false)) {
    goUnsaved_.clear();
    stopWork_ = false;
  }
  const auto again = [this] {
    quitAgain_ = true;
    pushUser(SDL_EVENT_QUIT, 0);
  };
  std::vector<uint32_t> ids{front().id()};
  for (const auto& t : tabs_)
    if (t->id() != ids.front()) ids.push_back(t->id());
  for (const uint32_t id : ids) {
    ProjectTab& t = *tabById(id);
    endTake(t);  // as closeNow
    if (const char* what = t.working(); what != nullptr && !stopWork_) {
      activate(indexOf(id));
      if (host_.drawNow) host_.drawNow();
      stopWork_ = services_.dialogs->confirm("\"" + t.context().projectName() + "\" is still " + what + ". Quitting cancels that.", "Quit");
      if (!stopWork_) return false;
    }
    if (!t.context().asksToLeave()) continue;
    const auto known = std::find_if(goUnsaved_.begin(), goUnsaved_.end(), [&](const auto& g) { return g.first == id; });
    if (known != goUnsaved_.end() && known->second == t.context().doc()) continue;  // answered before the Save As dialog
    if (id != front().id()) {
      activate(indexOf(id));
      if (host_.drawNow) host_.drawNow();
    }
    switch (t.context().askToLeave(again)) {
      case views::ViewContext::Leave::Stay: return false;
      case views::ViewContext::Leave::Unsaved: goUnsaved_.emplace_back(id, t.context().doc()); break;
      case views::ViewContext::Leave::Saved: break;
    }
  }
  for (const auto& t : tabs_) {  // only now
    t->context().leave();
    sayKept(*t);
  }
  return true;
}

void ShellApp::sayKept(ProjectTab& t) {
  if (t.link() == nullptr) return;
  if (const std::string why = t.link()->takeUnsavedKept(); !why.empty())
    services_.dialogs->tell("The recordings of \"" + t.context().projectName() + "\" could not go to the Recycle Bin (" + why +
                            "). Nothing was deleted: what is not in the Recycle Bin is still there, and pqdaw offers it at the next start.");
}

// T4.4: the project engine was rebuilt at another rate: the preview follows (it stops; the next edit or Play restarts it).
void ShellApp::syncPreviewRate() {
  ProjectLink* link = front().link();
  if (!preview_ || link == nullptr || !audio_) return;
  front().engineRateChanged();
  const double rate = link->engine().config().sampleRate;
  if (rate == preview_->sampleRate()) return;
  audio_->output().setExtraSource(nullptr);
  preview_->setSampleRate(rate);
}

void ShellApp::updateTitle() {
  const views::ViewContext& ctx = front().context();
  const std::string title = "pqdaw \xE2\x80\x94 " + ctx.projectName() + (ctx.dirty() ? " *" : "");
  SDL_SetWindowTitle(window_, title.c_str());
}

// SDL delivers TEXT_INPUT only between SDL_StartTextInput / SDL_StopTextInput (and shows the IME then): on while a
// text-entry widget (a text field, a number box being typed into) has focus.
void ShellApp::syncTextInput() {
  const ui::Widget* f = front().tree().focus();
  const bool want = f && f->acceptsTextInput();
  if (want == textInput_) return;
  textInput_ = want;
  if (want)
    SDL_StartTextInput(window_);
  else
    SDL_StopTextInput(window_);
}

bool ShellApp::handleEvent(const SDL_Event& e, bool /*consumedByTree*/) {
  ++events_;
  if (e.type >= SDL_EVENT_KEY_DOWN && e.type <= SDL_EVENT_MOUSE_WHEEL) lastInput_ = SDL_GetTicksNS();
  if (e.type == userEvent_) {
    switch (e.user.code) {
      case kDialogResult: dialogs_->deliver(e.user); break;
      case kRunOnUi: {
        std::unique_ptr<std::function<void()>> fn(static_cast<std::function<void()>*>(e.user.data1));
        const uint32_t tab = tabOf(e.user);  // TB.3: what a closed tab's services posted is dropped
        if (fn && *fn && (tab == 0 || tabById(tab) != nullptr)) (*fn)();
        break;
      }
      case kOsDrag: drainOsDrags(); break;
      case kBugScript: runBugScriptStep(); break;
      case kCloseGone: closeGone(); break;
      case kSignalWake:
      case kMidiNotes:
      case kEditorPump:
      case kEditorTick:
      case kPluginPump:
      case kPluginPoll:
      case kSleepPoll:
      case kAutosave:
        if (ProjectTab* t = tabById(tabOf(e.user))) t->onEvent(e.user.code);
        break;
      case kAudioChanged:
        if (audio_) audio_->poll();
        syncPreviewRate();
        front().context().noteAudioStatus();  // SW.U4: no device / device lost on the status line
        break;
      case kIdleStart:
        // Settle: on a loaded machine the show/expose/focus events of a new window can arrive well after the first
        // frame. Measure only once a whole second passed without a frame or an event (other than this timer's),
        // checked for up to 30 s. SW.6 (SW-A-36): and no UI timer due within a second: after a load the meters poll for
        // kSignalWakeSeconds while the engine is awake, then stop; that is settling, not an idle leak.
        if ((frames_ != settleFrames_ || events_ != settleEvents_ + 1 || front().tree().nextWakeTime() <= front().tree().now() + 1.0) &&
            ++settleTries_ < 30) {
          settleFrames_ = frames_;
          settleEvents_ = events_;
          startTimer(userEvent_, kIdleStart, 1.0);
          break;
        }
        threadsAtStart_ = threadCycles();  // first: the snapshot itself costs UI-thread time
        framesAtStart_ = frames_;
        eventsAtStart_ = events_;
        cpuAtStart_ = processCpuMs();
        cyclesAtStart_ = processCycles();
        tscAtStart_ = tscNow();
        uiCyclesAtStart_ = currentThreadCycles();
        wallAtStart_ = static_cast<double>(SDL_GetTicksNS()) * 1e-6;
        if (gpuTotals_) gpuAtStart_ = *gpuTotals_;
        startTimer(userEvent_, kIdleEnd, idleSeconds_);
        break;
      case kIdleEnd: {
        const uint32_t frames = frames_ - framesAtStart_;
        const double coarseCpu = processCpuMs() - cpuAtStart_;
        const uint64_t cycles = processCycles() - cyclesAtStart_;
        const uint64_t tsc = tscNow() - tscAtStart_;
        const uint64_t uiCycles = currentThreadCycles() - uiCyclesAtStart_;
        const double wall = static_cast<double>(SDL_GetTicksNS()) * 1e-6 - wallAtStart_;
        // QueryProcessCycleTime counts TSC ticks: CPU ms = cycles × (wall ms / TSC ticks) over this same interval.
        auto ms = [&](uint64_t c) { return tsc ? static_cast<double>(c) * wall / static_cast<double>(tsc) : 0.0; };
        // Attribution (the snapshot comes after the UI thread was read: it costs UI-thread time itself). Threads that
        // started in another module than ours (the executable, ntdll/kernel thread pools) belong to that module,
        // in practice the GPU driver's Vulkan ICD: its idle housekeeping is the same for any Vulkan window.
        std::vector<ThreadCycles> threads = threadCycles();
        for (ThreadCycles& t : threads)
          for (const ThreadCycles& s0 : threadsAtStart_)
            if (s0.threadId == t.threadId) t.cycles -= std::min(t.cycles, s0.cycles);
        const uint32_t self = static_cast<uint32_t>(SDL_GetCurrentThreadID());
        std::erase_if(threads, [self](const ThreadCycles& t) { return t.threadId == self || t.cycles == 0; });
        std::sort(threads.begin(), threads.end(), [](const ThreadCycles& x, const ThreadCycles& y) { return x.cycles > y.cycles; });
        std::wstring exe = processModuleName();
        auto ours = [&](const ThreadCycles& t) {
          return t.module.empty() || _wcsicmp(t.module.c_str(), exe.c_str()) == 0 || _wcsicmp(t.module.c_str(), L"ntdll.dll") == 0 ||
                 _wcsicmp(t.module.c_str(), L"kernel32.dll") == 0 || _wcsicmp(t.module.c_str(), L"KernelBase.dll") == 0 ||
                 _wcsicmp(t.module.c_str(), L"ucrtbase.dll") == 0;
        };
        // AU.stream: the audio stream keeps running while the app is in use (it used to stop after 1 s of engine sleep,
        // and every Play then restarted the driver: a click on FL Studio ASIO). Its thread (WasapiDevice names it; an
        // ASIO driver's thread is the driver's module) has its own budget: an asleep engine's buffers, ≈ 0.26 % of a
        // core at 256 frames on WASAPI shared (190 wakes/s, mostly the wake and the endpoint calls).
        auto audio = [](const ThreadCycles& t) { return t.description.rfind(L"pqdaw audio", 0) == 0; };
        uint64_t ownCycles = uiCycles, audioCycles = 0, foreignCycles = 0;
        for (const ThreadCycles& t : threads) (audio(t) ? audioCycles : ours(t) ? ownCycles : foreignCycles) += t.cycles;
        const double cpu = tsc ? ms(cycles) : coarseCpu;
        const double pct = 100.0 * cpu / wall, ownPct = 100.0 * ms(ownCycles) / wall;
        const double audioPct = 100.0 * ms(audioCycles) / wall;
        const bool ok = frames == 0 && ownPct < 0.1 && audioPct < 0.5;
        std::printf("idle check: %u frames drawn in %.2f s; pqdaw's threads %.3f ms CPU = %.4f %% of one core (UI thread "
                    "%.3f ms); the running audio stream %.3f ms = %.4f %%; whole process %.3f ms = %.4f %% "
                    "(GetProcessTimes: %.1f ms) -> %s\n",
                    frames, wall * 1e-3, ms(ownCycles), ownPct, ms(uiCycles), ms(audioCycles), audioPct, cpu, pct,
                    coarseCpu, ok ? "ok" : "FAILED (want 0 frames, < 0.1 % for pqdaw's threads, < 0.5 % for the audio stream)");
        // PX.0: every thread that ran (up to 12) with its share of one core, so the whole-process figure splits by thread.
        std::printf("  UI thread: %.3f ms = %.3f %%\n", ms(uiCycles), 100.0 * ms(uiCycles) / wall);
        for (size_t i = 0; i < threads.size() && i < 12; ++i)
          std::printf("  thread %u [%ls]%s%ls: %.3f ms = %.3f %%\n", threads[i].threadId, threads[i].module.c_str(),
                      threads[i].description.empty() ? "" : " ", threads[i].description.c_str(), ms(threads[i].cycles),
                      100.0 * ms(threads[i].cycles) / wall);
        if (gpuTotals_) {  // PX.0: GPU time of the frames read back meanwhile (a frame or two late at each end)
          const uint64_t gf = gpuTotals_->frames - gpuAtStart_.frames;
          const double draw = gpuTotals_->drawMs - gpuAtStart_.drawMs, copy = gpuTotals_->copyMs - gpuAtStart_.copyMs;
          const double n = static_cast<double>(gf);
          if (gf != 0)
            std::printf("  GPU: %llu frames timed, %.3f ms per frame (draw %.3f + copy %.3f), %.2f ms per s, %.0f fragments per frame\n",
                        static_cast<unsigned long long>(gf), (draw + copy) / n, draw / n, copy / n, 1000.0 * (draw + copy) / wall,
                        static_cast<double>(gpuTotals_->fragments - gpuAtStart_.fragments) / n);
          else
            std::printf("  GPU: no frame timed\n");
        }
        const uint64_t outsideEvents = events_ - eventsAtStart_ - 1;  // minus this timer's
        std::printf("  %llu SDL events reached the shell during the measurement\n",
                    static_cast<unsigned long long>(outsideEvents));
        std::fflush(stdout);
        // An event means something outside pqdaw acted on the window (focus, occlusion, input): what followed was a
        // response, not idling. Measure again (up to 3 windows); the last window is judged whatever happened in it.
        if (outsideEvents != 0 && ++idleAttempts_ < 3) {
          std::printf("  (window disturbed by outside events: measuring again)\n");
          std::fflush(stdout);
          settleFrames_ = frames_;
          settleEvents_ = events_;
          settleTries_ = 0;
          startTimer(userEvent_, kIdleStart, 1.0);
          break;
        }
        idleVerdict_ = ok ? 0 : 1;
        pushUser(SDL_EVENT_QUIT, 0);
        break;
      }
      default: break;
    }
    return true;
  }
  syncTextInput();
  switch (e.type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED: {
      if (idleVerdict_ >= 0) return false;  // the idle check's own quit
      // Closing the last window queues both events for one click: answer them once. (TB.5: a quit started again by its
      // own Save As is no such second event.)
      if (!quitAgain_ && e.common.timestamp <= quitAskedAt_) return !quitAnswer_;
      quitAnswer_ = askAllToLeave();
      quitConfirmed_ = quitConfirmed_ || quitAnswer_;
      quitAskedAt_ = SDL_GetTicksNS();
      return !quitAnswer_;
    }
    case SDL_EVENT_WINDOW_FOCUS_LOST:
      // PB.5: a node editor's host took the activation (an editor grabs the keyboard focus on a press: JUCE's knobs):
      // the press goes on in the node, so its drag is not cancelled.
      if (EditorHost* ed = front().editors(); ed == nullptr || !ed->nodeHostActive()) front().shell().cancelInteraction();
      front().context().computerKeyboard().releaseAll();  // T6.4: its key-ups go to another window now
      if (audio_) audio_->output().setForeground(false);  // AU.stream: the stream may suspend after a long background idle
      return false;
    case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:  // FS.1
    case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
      front().context().setFullscreen(e.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN);
      return false;
    case SDL_EVENT_WINDOW_MINIMIZED:
      (void)front().context().settledDoc();  // VS.5: no frames from now on, and those do the work: it plays on, and is autosaved
      if (audio_) audio_->output().setForeground(false);
      return false;
    case SDL_EVENT_WINDOW_DISPLAY_CHANGED:  // BR.S (audit finding 16): another monitor, another scale: the editors' too
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
      if (EditorHost* ed = front().editors()) ed->setDisplayScale(SDL_GetWindowDisplayScale(window_));
      return false;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:  // T5.10: network / removable places have no watch: rescan them now
      if (indexer_) indexer_->rescanUnwatched();
      if (audio_) audio_->output().setForeground(true);  // AU.stream: a suspended stream starts (and pre-rolls) now
      return false;
    case SDL_EVENT_KEY_DOWN:
      return true;  // the shell's keys are all in its keymap; the test scenes' window keys (Esc quits, A animates) are off
    default: return false;
  }
}

// T5.7: called by OLE on the UI thread from inside the message pump; must return at once. Moves coalesce (the latest
// position wins); the loop plays them into the tree (drainOsDrags) and the answer is what the tree said last.
ui::DropEffect ShellApp::onOsDrag(const OsDragEvent& e) {
  if (e.type == OsDragEvent::Type::Enter) dropEffect_ = ui::DropEffect::Copy;  // until the tree has seen it
  if (e.type == OsDragEvent::Type::Over && !dropQueue_.empty() && dropQueue_.back().type == OsDragEvent::Type::Over)
    dropQueue_.back() = e;
  else
    dropQueue_.push_back(e);
  if (!dropPosted_) {
    dropPosted_ = true;
    pushUser(userEvent_, kOsDrag);
  }
  return e.type == OsDragEvent::Type::Drop ? ui::DropEffect::Copy : dropEffect_;
}

void ShellApp::drainOsDrags() {
  dropPosted_ = false;
  std::vector<OsDragEvent> q;
  q.swap(dropQueue_);
  const float density = SDL_GetWindowPixelDensity(window_);
  const float k = density > 0 ? density : 1.0f;
  ui::UiTree& tree = front().tree();
  // TB.6: a project opens in a tab wherever it is dropped, but for the browser: there a folder becomes a place.
  const auto opens = [&](ui::Vec2 pos) {
    if (dropProjects_.empty()) return false;
    for (const ui::Widget* w = tree.hitTest(pos); w != nullptr; w = w->parent())
      if (w->name() == "browser") return false;
    return true;
  };
  const auto enter = [&](ui::Vec2 pos, ui::Mods mods) {
    ui::DragPayload p;
    p.kind = ui::DragKind::Files;
    p.paths = dropPaths_;
    if (p.paths.size() == 1) {
      const size_t s = p.paths[0].find_last_of("/\\");
      p.label = s == std::string::npos ? p.paths[0] : p.paths[0].substr(s + 1);
    } else {
      p.label = std::to_string(p.paths.size()) + " files";
    }
    tree.dragEnter(std::move(p), pos, mods);
    dropEffect_ = tree.dropFeedback().effect;
  };
  for (const OsDragEvent& e : q) {
    const ui::Vec2 pos{e.x * k, e.y * k};
    if (e.type == OsDragEvent::Type::Enter || e.type == OsDragEvent::Type::Drop) {
      dropPaths_ = e.paths;
      dropProjects_ = views::droppedProjects(dropPaths_);
    }
    switch (e.type) {
      case OsDragEvent::Type::Enter:
      case OsDragEvent::Type::Over:
        if (opens(pos)) {
          if (tree.dragging()) tree.dragExit();
          dropEffect_ = ui::DropEffect::Copy;
        } else if (tree.dragging()) {
          dropEffect_ = tree.dragMove(pos, e.mods);
        } else {
          enter(pos, e.mods);
        }
        break;
      case OsDragEvent::Type::Leave:
        if (tree.dragging()) tree.dragExit();
        dropProjects_.clear();
        break;
      case OsDragEvent::Type::Drop:
        (void)front().context().settledDoc();  // VS.5: the one edit from outside that no press and no action comes before
        if (opens(pos)) {
          if (tree.dragging()) tree.dragExit();
          for (const std::string& dir : dropProjects_) openTab(dir);
        } else {
          if (!tree.dragging()) enter(pos, e.mods);  // the Enter was coalesced away or never seen: start the session here
          (void)tree.dragDrop(pos, e.mods);
        }
        dropProjects_.clear();
        dropEffect_ = ui::DropEffect::None;
        break;
    }
  }
}

void ShellApp::onFatalError(const std::string& why) {
  front().shell().cancelInteraction();  // as when the window loses the focus: no half-done drag is kept
  if (ProjectLink* link = front().link()) {
    link->endRecording();
    link->stop();
  }
  std::string text = "The graphics driver reported an error, so pqdaw has to close:\n" + why + "\n\n";
  bool any = false;  // TB.5: of every open project
  std::string lost;
  for (const auto& t : tabs_)
    if (Autosaver* autosave = t->autosave()) {
      const Result<bool> kept = autosave->saveNow(t->context());
      if (!kept) lost += "The changes to " + t->context().projectName() + " since the last save could not be kept: " + kept.error().message + "\n";
      else any = any || *kept;
    }
  text += lost;
  if (any) text += "Your unsaved changes are kept: pqdaw offers them when you start it again.";
  else if (lost.empty()) text += "There were no unsaved changes.";
  const char* startupOnly = std::getenv("PQ_STARTUP_EXIT");
  if (idleSeconds_ > 0 || !bugScript_.empty() || (startupOnly != nullptr && *startupOnly)) return;  // nobody is there
  SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "pqdaw", text.c_str(), window_);
}

void ShellApp::onFramePresented() {
  ++frames_;
  front().framePresented();
  const bool autosaves = front().context().viewPrefs().autosave;
  for (const auto& t : tabs_) {
    if (t->context().viewPrefs().autosave != autosaves) t->follow(front());  // switched just now, for every open project
    t->pollAutosave();
  }
  if (frames_ != 1) return;
  std::printf("pqdaw: %s\n", firstFrameReport().c_str());
  if (startupLogEnabled()) std::printf("%s", startupPhaseReport().c_str());
  std::fflush(stdout);
  if (midi_) midi_->refresh();  // PX.2: the MIDI inputs open after the first frame (see create)
  // T0.7-fix6: tools/bench/startup.ps1 times repeated starts; PQ_STARTUP_EXIT=1 quits after the first frame.
  if (const char* e = std::getenv("PQ_STARTUP_EXIT"); e && *e && *e != '0') {
    SDL_Event q{};
    q.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&q);
  }
  if (idleSeconds_ > 0) {  // settle (show/expose) before measuring
    settleFrames_ = frames_;
    settleEvents_ = events_;
    startTimer(userEvent_, kIdleStart, 1.0);
  }
  if (!bugScript_.empty()) startTimer(userEvent_, kBugScript, 1.5);  // the window settles first
}

bool ShellApp::wantsGpuProfile() const noexcept {
  if (idleSeconds_ > 0) return true;
  const char* e = std::getenv("PQ_GPU_PROFILE");
  return e && *e && *e != '0';
}

// PQ_BUGREPORT_SCRIPT (pq/app/bug_reporter.h): one step per tick, through the same paths as a user (F12 and pointer
// events go through the SDL queue and the window loop).
void ShellApp::runBugScriptStep() {
  if (bugScript_.empty() || !bug_) return;
  std::string step = bugScript_.back();
  const float density = SDL_GetWindowPixelDensity(window_) > 0 ? SDL_GetWindowPixelDensity(window_) : 1.0f;
  auto value = [&](std::string_view prefix) { return step.substr(prefix.size()); };
  auto pushKey = [&](SDL_Keycode k, SDL_Keymod mod) {
    for (bool down : {true, false}) {
      SDL_Event ev{};
      ev.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
      ev.key.windowID = SDL_GetWindowID(window_);
      ev.key.key = k;
      ev.key.mod = mod;
      ev.key.down = down;
      ev.key.timestamp = SDL_GetTicksNS();
      SDL_PushEvent(&ev);
    }
  };
  auto pushMouse = [&](Uint32 type, float x, float y, Uint8 clicks = 1) {
    SDL_Event ev{};
    ev.type = type;
    if (type == SDL_EVENT_MOUSE_MOTION) {
      ev.motion.windowID = SDL_GetWindowID(window_);
      ev.motion.x = x / density;
      ev.motion.y = y / density;
      ev.motion.timestamp = SDL_GetTicksNS();
    } else {
      ev.button.windowID = SDL_GetWindowID(window_);
      ev.button.button = SDL_BUTTON_LEFT;
      ev.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN;
      ev.button.clicks = clicks;
      ev.button.x = x / density;
      ev.button.y = y / density;
      ev.button.timestamp = SDL_GetTicksNS();
    }
    SDL_PushEvent(&ev);
  };
  auto xy = [&](std::string_view v, float& x, float& y) {
    const size_t c = v.find(',');
    x = std::strtof(std::string(v.substr(0, c)).c_str(), nullptr);
    y = c == std::string_view::npos ? 0.0f : std::strtof(std::string(v.substr(c + 1)).c_str(), nullptr);
  };
  views::bugreport::BugReportPanel* panel = bug_->panel();
  std::printf("pqdaw: bug report script: %s\n", step.c_str());
  bool again = false;  // run this step again at the next tick (waiting for a write)
  if (step == "f12") {
    pushKey(SDLK_F12, SDL_KMOD_NONE);
  } else if (step == "shift+f12") {
    pushKey(SDLK_F12, SDL_KMOD_LSHIFT);
  } else if (step.rfind("move:", 0) == 0) {
    float x = 0, y = 0;
    xy(value("move:"), x, y);
    pushMouse(SDL_EVENT_MOUSE_MOTION, x, y);
  } else if (step.rfind("click:", 0) == 0) {
    float x = 0, y = 0;
    xy(value("click:"), x, y);
    pushMouse(SDL_EVENT_MOUSE_MOTION, x, y);
    pushMouse(SDL_EVENT_MOUSE_BUTTON_DOWN, x, y);
    pushMouse(SDL_EVENT_MOUSE_BUTTON_UP, x, y);
  } else if (step.rfind("dclick:", 0) == 0) {  // SM.17: a double-click
    float x = 0, y = 0;
    xy(value("dclick:"), x, y);
    pushMouse(SDL_EVENT_MOUSE_MOTION, x, y);
    for (const Uint8 n : {Uint8{1}, Uint8{2}}) {
      pushMouse(SDL_EVENT_MOUSE_BUTTON_DOWN, x, y, n);
      pushMouse(SDL_EVENT_MOUSE_BUTTON_UP, x, y, n);
    }
  } else if (step.rfind("down:", 0) == 0 || step.rfind("up:", 0) == 0) {  // SM.17: a drag is down, move …, up
    const bool down = step[0] == 'd';
    float x = 0, y = 0;
    xy(value(down ? "down:" : "up:"), x, y);
    pushMouse(SDL_EVENT_MOUSE_MOTION, x, y);
    pushMouse(down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP, x, y);
  } else if (step.rfind("wheel:", 0) == 0) {  // SM.17: "wheel:x,y,notches" (up positive) at a point
    const std::string v = value("wheel:");
    float x = 0, y = 0;
    xy(v, x, y);
    const size_t c = v.rfind(',');
    pushMouse(SDL_EVENT_MOUSE_MOTION, x, y);
    SDL_Event ev{};
    ev.type = SDL_EVENT_MOUSE_WHEEL;
    ev.wheel.windowID = SDL_GetWindowID(window_);
    ev.wheel.y = c != std::string::npos && c != v.find(',') ? std::strtof(v.c_str() + c + 1, nullptr) : 1.0f;
    ev.wheel.mouse_x = x / density;
    ev.wheel.mouse_y = y / density;
    ev.wheel.timestamp = SDL_GetTicksNS();
    SDL_PushEvent(&ev);
  } else if (step.rfind("mods:", 0) == 0) {  // WF.1: the modifiers held from here on ("mods:ctrl", "mods:shift", "mods:none")
    const std::string v = value("mods:");
    SDL_SetModState(static_cast<SDL_Keymod>((v.find("ctrl") != std::string::npos ? SDL_KMOD_LCTRL : SDL_KMOD_NONE) |
                                            (v.find("shift") != std::string::npos ? SDL_KMOD_LSHIFT : SDL_KMOD_NONE) |
                                            (v.find("alt") != std::string::npos ? SDL_KMOD_LALT : SDL_KMOD_NONE)));
  } else if (step.rfind("type:", 0) == 0) {  // SM.17: typed text into whatever has the focus
    static std::string typed;  // (the event points at it until it is handled)
    typed = value("type:");
    SDL_Event ev{};
    ev.type = SDL_EVENT_TEXT_INPUT;
    ev.text.windowID = SDL_GetWindowID(window_);
    ev.text.text = typed.c_str();
    ev.text.timestamp = SDL_GetTicksNS();
    SDL_PushEvent(&ev);
  } else if (step.rfind("keydown:", 0) == 0 || step.rfind("keyup:", 0) == 0) {  // PF.9: a key held across the steps that follow
    const bool down = step[3] == 'd';
    SDL_Event ev{};
    ev.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    ev.key.windowID = SDL_GetWindowID(window_);
    ev.key.key = SDL_GetKeyFromName(value(down ? "keydown:" : "keyup:").c_str());
    ev.key.down = down;
    ev.key.timestamp = SDL_GetTicksNS();
    SDL_PushEvent(&ev);
  } else if (step.rfind("every:", 0) == 0) {  // PF.9: seconds between the steps from here on ("every:0.01": a drag at 100 Hz)
    bugScriptEvery_ = std::clamp(std::strtod(value("every:").c_str(), nullptr), 0.001, 10.0);
  } else if (step.rfind("key:", 0) == 0) {  // one key by name ("key:space"); DU.1: with modifiers ("key:ctrl+d", "key:ctrl+shift+q")
    std::string k = value("key:");
    int mod = SDL_KMOD_NONE;
    for (bool more = true; more;) {
      more = false;
      for (const auto& [name, m] : {std::pair{"ctrl+", SDL_KMOD_LCTRL}, std::pair{"shift+", SDL_KMOD_LSHIFT}, std::pair{"alt+", SDL_KMOD_LALT}})
        if (k.size() > std::strlen(name) && k.rfind(name, 0) == 0) {
          mod |= m;
          k = k.substr(std::strlen(name));
          more = true;
        }
    }
    pushKey(SDL_GetKeyFromName(k.c_str()), static_cast<SDL_Keymod>(mod));
  } else if (step.rfind("text:", 0) == 0 && panel) {
    bug_->draft().text = value("text:");
    panel->description().setText(bug_->draft().text, static_cast<uint32_t>(bug_->draft().text.size()));
  } else if (step.rfind("tag:", 0) == 0 && panel) {
    panel->addTag(value("tag:"));
  } else if (step.rfind("ticket:", 0) == 0 && panel) {
    panel->selectTicket(std::atoi(value("ticket:").c_str()));
  } else if (step == "dictate" && panel) {
    bug_->dictate(panel->dictation().state == views::bugreport::DictationView::State::Off);
  } else if (step == "suggestions" && panel) {
    panel->setSuggestions(true);
  } else if (step == "bugs" && panel) {
    panel->setSuggestions(false);
  } else if (step == "add") {
    bug_->addAnother();
  } else if (step == "close") {
    bug_->close();
  } else if (step == "submit") {
    bug_->submit();
  } else if (step == "discard") {
    bug_->discard();
  } else if (step == "quit") {
    if (bug_->writing()) again = true;
    else pushUser(SDL_EVENT_QUIT, 0);
  } else if (step != "wait") {
    std::fprintf(stderr, "pqdaw: PQ_BUGREPORT_SCRIPT: step \"%s\" not understood (or no panel open)\n", step.c_str());
  }
  if (!again) bugScript_.pop_back();
  if (!bugScript_.empty()) startTimer(userEvent_, kBugScript, bugScriptEvery_);
}

}  // namespace pq::app
