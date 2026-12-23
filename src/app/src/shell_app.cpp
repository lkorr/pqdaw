#include "shell_app.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>  // VP.6: ClientToScreen (the editors' popups)

#include "pq/app/midi_input.h"
#include "pq/app/mts_esp.h"
#include "pq/app/note_stage_render.h"
#include "pq/app/clip_waves.h"
#include "pq/views/note_preview.h"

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

#include "pq/views/devices/analysis.h"
#include "pq/app/startup.h"
#include "pq/compile/compile.h"
#include "pq/views/circuit/circuit_editor.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/mixer/mixer.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/recover_recordings.h"
#include "pq/app/audio_manager.h"
#include "pq/app/user_settings.h"
#include "pq/meta/user_defaults.h"
#include "pq/app/pipeline_cache.h"
#include "pq/views/browser/library.h"
#include "pq/views/browser/library_load.h"
#include "pq/views/panel/style_schemas.h"
#include "pq/app/clip_export.h"
#include "pq/app/export_service.h"
#include "pq/app/render_edits.h"
#include "pq/app/os_drag.h"
#include "pq/views/sample_analysis.h"
#include "pq/views/waveforms.h"
#include "pq/app/editor_host.h"

namespace pq::app {

namespace {

// Codes of the shell's SDL user event (SDL_UserEvent::code).
enum : int32_t {
  kDialogResult = 1, kIdleStart = 2, kIdleEnd = 3, kAudioChanged = 4, kRunOnUi = 5, kOsDrag = 6, kBugScript = 7,
  kSignalWake = 8,  // KB.3: ProjectLink::setSignalNotify (any thread) → ViewContext::signalWaking
  kMidiNotes = 9,   // TU.2b: ProjectLink::setMidiNoteNotify (the MIDI callback) → ProjectLink::drainMidiNotes
  kAutosave = 10,   // AS.1: the autosave policy's wake timer
  kPluginPump = 11,  // VP.4: a plugin's request (HostRequests waker) → ProjectLink::pumpPlugins
  kPluginPoll = 12,  // VP.4: the poll (50 ms while plugins exist, else 1 s): what an audio-thread request raised
  kEditorPump = 13,  // VP.6: the editor host's wake (a captured frame, a mode change: any thread) → EditorHost::pump
  kEditorTick = 14   // VP.6: its short timer while a press is followed / a PrintWindow capture is shown
};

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

void pushUser(uint32_t type, int32_t code, void* data1 = nullptr, void* data2 = nullptr) {
  SDL_Event ev{};
  ev.type = type;
  ev.user.code = code;
  ev.user.data1 = data1;
  ev.user.data2 = data2;
  ev.user.timestamp = SDL_GetTicksNS();
  if (!SDL_PushEvent(&ev)) {
    if (code == kDialogResult) delete static_cast<std::string*>(data1);
    if (code == kRunOnUi) delete static_cast<std::function<void()>*>(data1);
  }
}

Uint32 SDLCALL idleTimer(void* user, SDL_TimerID, Uint32) {
  const auto packed = reinterpret_cast<uintptr_t>(user);
  pushUser(static_cast<uint32_t>(packed >> 8), static_cast<int32_t>(packed & 0xFF));
  return 0;  // one shot
}

void startTimer(uint32_t eventType, int32_t code, double seconds) {
  const auto packed = (static_cast<uintptr_t>(eventType) << 8) | static_cast<uintptr_t>(code);
  SDL_AddTimer(static_cast<Uint32>(seconds * 1000.0 + 0.5), idleTimer, reinterpret_cast<void*>(packed));
}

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
  bool recycle(const std::string& path) override { return moveToRecycleBin(path); }
  views::SaveChoice askSaveChanges(std::string_view projectName) override {
    const std::string msg = "Save changes to \"" + std::string(projectName) + "\" before closing it?";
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

ShellApp::ShellApp(ui::UiTree& tree, SDL_Window* window) : tree_(tree), window_(window) {}

Result<std::unique_ptr<ShellApp>> ShellApp::create(ui::UiTree& tree, SDL_Window* window, const CliOptions& o) {
  std::unique_ptr<ShellApp> app(new ShellApp(tree, window));
  app->userEvent_ = SDL_RegisterEvents(1);
  if (app->userEvent_ == 0) return Error{ErrorCode::Device, std::string("SDL_RegisterEvents: ") + SDL_GetError(), {}};
  app->transport_ = std::make_unique<SimulatedTransport>([] { return static_cast<double>(SDL_GetTicksNS()) * 1e-9; });
  // T3.18: the audio settings (user settings file + this run's device flags) decide the engine's sample rate.
  std::vector<std::string> settingsWarnings;
  const views::AudioSettings audio = AudioDeviceManager::startupSettings(o, userSettingsPath(), &settingsWarnings);
  for (const std::string& w : settingsWarnings) std::fprintf(stderr, "pqdaw: settings: %s (default used)\n", w.c_str());
  {
    // T3.17: playback. The link compiles a default project first (the context's document follows at attach()).
    doc::IdSource ids;
    const double t0 = msSinceMainEntry();
    LinkConfig lc;
    lc.sampleRate = audio.sampleRate;
    lc.blockFrames = deviceImageBlock(audio.bufferFrames);  // PX.8 (the device manager follows the stream's buffer)
    lc.freeze = true;  // FZ.2: frozen tracks play their renders
    lc.sleepDir = flattenedDir();  // AF.3
    // BR.S / PB.8: an added plugin's block is painted ("Loading …") before the plugin loads; a project's plugins load
    // after it opened, one per frame.
    lc.deferPluginCreate = true;
    // T3.17-fix3 (M3 review M16): chance rolls differently every session (and every playback, every loop repeat).
    lc.chanceSeed = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()) ^
                    reinterpret_cast<uintptr_t>(app.get());
    auto link = ProjectLink::create(lc, doc::makeDefaultProject(ids));
    if (!link && audio.sampleRate != 48000) {  // a rate the engine cannot take: start at 48 kHz
      lc.sampleRate = 48000;
      link = ProjectLink::create(lc, doc::makeDefaultProject(ids));
    }
    if (link) {
      app->link_ = std::move(*link);
      markStartupPhase("playback engine (default project compiled)");
      std::printf("pqdaw: playback engine ready in %.1f ms\n", msSinceMainEntry() - t0);
    } else
      std::fprintf(stderr, "pqdaw: playback unavailable: %s\n", link.error().message.c_str());
  }
  if (app->link_)
    app->ctx_ = std::make_unique<views::ViewContext>(*app->link_);
  else
    app->ctx_ = std::make_unique<views::ViewContext>(*app->transport_);
  // T4.15: view preferences (the circuit editor's Inactive toggle), saved whenever they change.
  app->ctx_->setViewPrefs(loadViewPrefs(userSettingsPath()));
  if (app->link_) app->link_->setRecordOffsetMs(app->ctx_->viewPrefs().recordOffsetMs);  // T6.7b
  app->prefsSaver_ = std::make_unique<ViewPrefsSaver>(userSettingsPath());
  app->ctx_->setViewPrefsListener([link = app->link_.get(), saver = app->prefsSaver_.get()](const views::ViewPrefs& p) {
    if (link != nullptr) link->setRecordOffsetMs(p.recordOffsetMs);  // T6.7b: Preferences → Record
    saver->post(p);  // VS.0: written on its thread once the changes rest (a dragged splitter changes them every move)
  });
  // EX.2: File > Export Audio… renders on the export service's worker (a private link per job, at the chosen rate).
  app->export_ = std::make_unique<ExportService>([link = app->link_.get()] {
    return link != nullptr ? static_cast<uint32_t>(link->engine().config().sampleRate) : 48000u;
  });
  if (app->link_) {  // VP.4b: the live plugin states at the export's start; its instances made on this (main) thread
    ProjectLink* lk = app->link_.get();
    app->export_->setPlugins([lk] { return lk->capturePluginStates(); }, &lk->pluginMainThread());
  }
  if (app->link_) app->export_->onRunning = [lk = app->link_.get()](bool on) { lk->holdBackgroundRenders(on); };  // AF.3
  app->ctx_->setExportPort(app->export_.get());
  // VZ.1: the display modules' saved defaults (SAVE DEFAULT on their sheets): new instances start from them.
  loadMetaDefaults(userSettingsPath());
  meta::setUserDefaultsSink([](std::string_view type, const meta::DataPtr& d) {
    if (d == nullptr) return;
    if (Status s = saveMetaDefault(userSettingsPath(), type, *d); !s.ok()) std::fprintf(stderr, "pqdaw: %s\n", s.error().message.c_str());
  });
  app->dialogs_ = std::make_unique<SdlFileDialogs>(window, app->userEvent_);
  app->ctx_->setFileDialogs(app->dialogs_.get());
  // T5.8: background work (Collect All and Save's copy) comes back to the UI thread as a user event.
  app->ctx_->setUiPoster([type = app->userEvent_](std::function<void()> fn) {
    pushUser(type, kRunOnUi, new std::function<void()>(std::move(fn)));
  });
  // FZ.4: Flatten / Bounce to New Track / Consolidate on audio render on the service's worker (results posted back).
  if (app->link_) {
    app->renderEdits_ = std::make_unique<RenderEditService>(*app->link_, *app->ctx_);
    app->ctx_->setRenderEditPort(app->renderEdits_.get());
  }
  // T5.5: waveform overviews go to the project's cache/ folder, or (an untitled project) per user (LRU 1 GiB).
  app->ctx_->waveforms().setProjectCache(true);
  app->ctx_->sampleAnalysis().setProjectCache(true);  // T6.8: <project>/cache/analysis, shared with the link's Beats job
  if (const std::string dir = localCacheDir(); !dir.empty())
    app->ctx_->waveforms().setSharedCacheDir(std::filesystem::path(std::u8string(dir.begin(), dir.end())) / "waveforms");
  if (!o.project.empty()) {
    // SW.U4: in the window a project that does not open leaves the app on its new empty set, the status line saying why
    // and what to do next (ViewContext::openProject), instead of quitting before a window shows. A screenshot of
    // something else would be a wrong picture: an error there.
    if (Status s = app->ctx_->openProject(o.project); !s) {
      if (o.mode != Mode::Window) return std::move(s).error();
      std::fprintf(stderr, "pqdaw: %s\n", app->ctx_->status().c_str());
    } else {
      app->ctx_->fitTimeWindow();  // BR22.L: the song fills the arrangement's width
      markStartupPhase("project loaded");
    }
  }
  auto shell = views::Shell::create(tree, *app->ctx_);
  if (!shell) return std::move(shell).error();
  app->shell_ = std::move(*shell);
  markStartupPhase("views built");
  // T4.6: View > Open Device… lists the stock devices (the player is attached below once the playback link exists).
  if (app->link_) {
    const double t1 = msSinceMainEntry();
    // T5.4: a finished sample load republishes the audio sequences on the UI thread.
    app->link_->setUiPoster([type = app->userEvent_](std::function<void()> fn) {
      pushUser(type, kRunOnUi, new std::function<void()>(std::move(fn)));
    });
    app->link_->attach(*app->ctx_);
    app->link_->setInsideShown([ctx = app->ctx_.get()](std::vector<doc::TrackId>& out) { ctx->circuitsShown(out); });  // AF.2
    markStartupPhase("  link: attach");  // PX.0: the split of the link phase
    // KB.3: engine activity after the meters went quiet (a key, MIDI in) re-arms them; posted from the producer's
    // thread (the MIDI callback's too: no allocation here).
    app->link_->setSignalNotify([](void* self) { pushUser(static_cast<ShellApp*>(self)->userEvent_, kSignalWake); },
                                app.get());
    // VP.9: the document follows a controller's last move after the engine applied it (a short one-shot timer).
    app->link_->setControlPollTimer([type = app->userEvent_](double seconds) { startTimer(type, kMidiNotes, seconds); });
    app->link_->setMidiNoteNotify([](void* self) { pushUser(static_cast<ShellApp*>(self)->userEvent_, kMidiNotes); },
                                  app.get());
    // VP.4: plugins ask for the main thread (restart, latency, editor edits); a poll while any exist sees what an
    // audio-thread request raised (that one cannot wake the loop).
    app->link_->setPluginWaker(
        [](void* self) noexcept {
          auto* s = static_cast<ShellApp*>(self);
          if (s->pluginWake_.request()) pushUser(s->userEvent_, kPluginPump);  // AU.2: coalesced
        },
        app.get());
    // (the poll is armed by the first kPluginPump: the link wakes it when its first plugin instance exists, so an app
    // without plugins never wakes for it)
    app->ctx_->setDeviceLibrary(&app->link_->devices());  // T4.1: the device view's catalog (one load per process)
    app->ctx_->setModulationSource(app->link_.get());  // T4.7: the modulated knobs' live rings
    {  // TX.spectrum: the device displays' spectra and measured responses read the link's analysis taps
      ProjectLink* lk = app->link_.get();
      app->ctx_->setAnalysisSource([lk](doc::DeviceId d) { return lk->deviceAnalysisTap(d); },
                                   lk->engine().config().sampleRate);
      views::ViewContext* vc = app->ctx_.get();
      lk->onAnalysisTaps = [vc] { vc->analysisTapsChanged(); };
      // GU.7: a display placed on a panel reads the tap the lowering put on its signal
      app->ctx_->setSignalTapSource([lk](doc::DeviceId d, std::string_view path) { return lk->metaSignalTap(d, path, 0); });
      app->ctx_->setNoteStatusSource([lk](doc::DeviceId d) { return lk->noteStageStatus(d); });  // AP.6: the arp's panel
      app->ctx_->setConvolverIrSource([lk](doc::DeviceId d) { return lk->convolverIr(d); });  // CV.2: the IR display
      // AP.7: the roll preview / Flatten: the track's note devices offline (renderTrackNoteStages, on the preview's
      // worker: AP.8b, Flatten too), at the engine's rate and the link's chance seed.
      app->ctx_->notePreviews().setSource(app::notePreviewSource(), [lk] {  // AP.8b: read with every request
        return views::NoteRenderConfig{lk->sampleRate(), lk->chanceSeed(), lk->config().blockFrames};
      });
      // SX.4: time-stretch clips drawn from their render (the link's pool and settings, on the waveform cache's thread).
      app->ctx_->waveforms().setClipRenderer(app::clipWaveSource(*lk), [lk] { return app::clipWaveConfig(*lk); });
    }
    if (!o.project.empty()) std::printf("pqdaw: project sequences and params to the engine in %.1f ms (units compile on the worker)\n", msSinceMainEntry() - t1);
    if (views::MixerView* mixer = views::findMixer(*app->shell_)) mixer->setMeterSource(app->link_.get());
    (void)views::offerRecordingRecovery(*app->shell_);  // M6 review L13: takes an earlier (crashed) run left behind
    // AS.1: the autosave goes into this run's session folder (the parent of the untitled recordings folders).
    if (const std::string first = app->link_->unsavedRecordDir(); !first.empty()) {
      const std::filesystem::path session = std::filesystem::path(std::u8string(first.begin(), first.end())).parent_path();
      app->autosave_ = std::make_unique<Autosaver>(session / std::filesystem::path(kAutosaveFolderName), session);
    }
    if (auto* patch = views::findProjectPatch(*app->shell_)) {  // T4.13: wire readouts and the CPU cost labels
      patch->setMeterSource(app->link_.get());
      patch->setCostSource(app->link_.get());
      // TMM.5: the faces' voice dots read the link's voice taps.
      app->faceVoices_ = std::make_unique<FaceVoiceHub>(*app->link_);
      FaceVoiceHub* hub = app->faceVoices_.get();
      patch->faceVoices = [hub](doc::DeviceId d, std::string_view path) { return hub->voices(d, path); };
      // GU.7: group panels' rich elements (the engines' dots, the phase orbit's voices on the lowering's tap)
      app->ctx_->setFaceVoices([hub](doc::DeviceId d, std::string_view path) { return hub->voices(d, path); });
      patch->rebindFaces();
      app->faceView_ = patch;
      // TMM.10: chain meta devices' faces in the Device view read the same readers.
      if (views::DeviceChainView* chain = views::findDeviceChain(*app->shell_)) {
        chain->faceVoices = [hub](doc::DeviceId d, std::string_view path) { return hub->voices(d, path); };
        chain->rebuild();
        app->faceChain_ = chain;
      }
    }
    markStartupPhase("  link: views wired (faces, meters, recovery)");
    app->audio_ = std::make_unique<AudioDeviceManager>(*app->link_, audio, ManagerHooks{}, o.device);
    markStartupPhase("  link: audio device manager");
    // The output notifies from its threads: post to the UI thread, which polls the manager (follows a device rate
    // change, refreshes the preferences window).
    app->audio_->setUiNotify([](void* self) { pushUser(static_cast<ShellApp*>(self)->userEvent_, kAudioChanged); }, app.get());
    app->ctx_->setAudioPrefs(app->audio_.get());
    // T6.4: MIDI input ports (RtMidi, WinMM) into the link's live input rings; Preferences → MIDI through the manager.
    // While a port is open the output does not suspend in the background. $PQ_NO_MIDI=1 (test runs of the exe) opens
    // none: a WinMM input port is exclusive, and a test must not take the user's controller.
    const char* noMidi = std::getenv("PQ_NO_MIDI");
    if (noMidi == nullptr || *noMidi == '\0' || *noMidi == '0') {
      const std::string settingsPath = userSettingsPath();
      app->midi_ = std::make_unique<MidiInputService>(
          *app->link_, makeWinMmSource(), loadMidiSettings(settingsPath),
          [settingsPath](const std::vector<MidiPortSetting>& v) { (void)saveMidiSettings(settingsPath, v); });
      AudioOutput* out = &app->audio_->output();
      app->midi_->setOpenListener([out](bool on) { out->setKeepRunning(on); });
      app->audio_->setMidi(app->midi_.get());
      // PX.2: the ports are listed and opened right after the first frame (onFramePresented): WinMM's enumeration and
      // opens took ≈ 57 ms on the UI thread here, on the critical path once the views are built beside Vulkan.
    }
    // VP.11: the MTS-ESP master (LibMTS loaded when the switch is on or Preferences asks; registered when on).
    markStartupPhase("  link: MIDI inputs");
    app->mts_ = std::make_unique<MtsEspMaster>();
    app->audio_->setMtsEsp(app->mts_.get());
    // T4.4: the circuit editor's patch preview plays through the same device, attached only while it plays.
    PreviewConfig pc;
    pc.sampleRate = app->link_->engine().config().sampleRate;
    pc.jit = compile::jitUnitBackend(true);  // Q111 C: a voice-group image first, the pair image after it
    app->preview_ = std::make_unique<PatchPreview>(pc);
    app->previewCallback_ = app->preview_->callback();
    ShellApp* raw = app.get();
    app->preview_->onActiveChanged = [raw](bool on) {
      if (raw->audio_) raw->audio_->output().setExtraSource(on ? &raw->previewCallback_ : nullptr);
    };
    views::circuit::setPatchPlayer(*app->shell_, app->preview_.get());
    // T5.10: the browser's preview plays through the link's sample pool into the output's cue pair.
    app->browserPreview_ = std::make_unique<PreviewService>(
        app->link_->samplePool(), app->link_->engine().config().sampleRate, &app->audio_->output(),
        [type = app->userEvent_](std::function<void()> fn) { pushUser(type, kRunOnUi, new std::function<void()>(std::move(fn))); });
    app->ctx_->library().setPreview(app->browserPreview_.get());
    // VZ.3: the Spectrum's / Spectrogram's tone preview, out of the output's monitor pair (never the project).
    markStartupPhase("  link: MTS-ESP, patch preview, browser preview");
    app->tone_ = std::make_unique<ToneService>(app->audio_->output());
    app->ctx_->setTonePort(app->tone_.get());
    // VS.1: the Visualizer's sources (nothing is tapped and no thread wakes until its window opens).
    app->visualizer_ = std::make_unique<VisualizerService>(
        *app->link_, app->ctx_->doc(),
        VisualizerService::Options{.post = [type = app->userEvent_](std::function<void()> fn) {
          pushUser(type, kRunOnUi, new std::function<void()>(std::move(fn)));
        }});
    app->ctx_->setVisualizerPort(app->visualizer_.get());
    // VP.4: the plugin scan in the background (the cache first; children only for new or changed files), so the
    // Device view's + menu lists the plugins. $PQ_NO_PLUGIN_SCAN=1 (and test runs of the exe, $PQ_NO_MIDI=1) skip it.
    const char* noScan = std::getenv("PQ_NO_PLUGIN_SCAN");
    const char* noMidiRun = std::getenv("PQ_NO_MIDI");
    const bool off = (noScan != nullptr && *noScan != '\0' && *noScan != '0') ||
                     (noMidiRun != nullptr && *noMidiRun != '\0' && *noMidiRun != '0');
    if (!off) {
      PluginScanner::Config sc;
      const char* base = SDL_GetBasePath();  // UTF-8, ends with a separator
      sc.childExe = std::string(base != nullptr ? base : "") + "pqdaw.exe";
      sc.settingsFile = userSettingsPath();
      sc.defaultFolders = plugins::defaultScanFolders();
      sc.folders = loadPluginFolders(sc.settingsFile);
      // VP.7: a finished scan reaches the views on the UI thread (the browser's Plugins category, the + menu).
      sc.onFinished = [type = app->userEvent_, raw] {
        pushUser(type, kRunOnUi, new std::function<void()>([raw] { raw->ctx_->pluginCatalogChanged(); }));
      };
      app->pluginScan_ = std::make_unique<PluginScanner>(std::move(sc));
      PluginScanner* scan = app->pluginScan_.get();
      app->ctx_->setPluginCatalog([scan] { return scan->catalog(); });  // the last finished scan's
      app->ctx_->setPluginScanPort(scan);  // VP.7: Preferences → Plugins
      scan->start();
    }
    // T5.7: files a drag brings in start loading into the link's pool while they hover.
    ProjectLink* link = app->link_.get();
    app->ctx_->setSamplePreloader([link](const std::string& path) { link->preloadSample(path); });
    markStartupPhase("link attached, audio device opening in the background");
  }
  // T5.7: Explorer drops through our own OLE drop target (SDL's reports file names only at the drop and no key state:
  // pq/app/os_drop.h). Turning SDL's drop events off revokes its target; ours takes the window.
  for (SDL_EventType t : {SDL_EVENT_DROP_FILE, SDL_EVENT_DROP_TEXT, SDL_EVENT_DROP_BEGIN, SDL_EVENT_DROP_COMPLETE,
                          SDL_EVENT_DROP_POSITION})
    SDL_SetEventEnabled(t, false);
  if (void* hwnd = SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr)) {
    ShellApp* raw = app.get();
    auto drop = OsDropTarget::registerOn(hwnd, [raw](const OsDragEvent& e) { return raw->onOsDrag(e); });
    if (drop) app->drop_ = std::move(*drop);
    else std::fprintf(stderr, "pqdaw: file drops unavailable: %s\n", drop.error().message.c_str());
    // VP.6: the plugin editors (owned windows, node editors captured into their blocks).
    if (app->link_ && app->link_->pluginPool() != nullptr) {
      EditorHost::Config ec;
      ec.mainWindow = hwnd;
      ec.displayScale = std::max(0.5f, SDL_GetWindowDisplayScale(window));
      ec.toScreen = [hwnd](ui::Vec2 p) {
        POINT q{static_cast<LONG>(std::lround(p.x)), static_cast<LONG>(std::lround(p.y))};
        ClientToScreen(static_cast<HWND>(hwnd), &q);
        return ui::Vec2{static_cast<float>(q.x), static_cast<float>(q.y)};
      };
      ec.wake = [type = app->userEvent_] { pushUser(type, kEditorPump); };
      ec.appKey = [raw](const ui::KeyEvent& k) { (void)raw->tree_.dispatchKey(k); };
      // PB.3: the click that takes the activation back from a node editor is a click (SDL eats activation clicks)
      ec.clickThrough = [](bool on) { SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, on ? "1" : "0"); };
      // BR.S: the plugins' "always in a window" flags and "has an editor", from the scanner's memory (the cache file is
      // 12.6 MB here: it used to be parsed on this thread at every query, 0.75 – 1.6 s each, twice per opened editor).
      if (PluginScanner* scan = app->pluginScan_.get()) {
        ec.windowOnly = [scan](const std::string& key) { return scan->windowEditor(key); };
        ec.setWindowOnly = [scan](const std::string& key, bool on) { scan->setWindowEditor(key, on); };
        ec.editorHint = [scan](const std::string& key) { return scan->hasEditor(key); };
      }
      ec.wakeAfter = [type = app->userEvent_](double seconds) { startTimer(type, kEditorPump, seconds); };
      // VP.6b: the status line for a node editor that never drew (it opens in a Window).
      ec.status = [raw](const std::string& m) { raw->ctx_->setStatus(m); };
      // PB.6: a plugin's editor call that hangs the UI thread: the user is asked (from another thread) whether to quit.
      PluginWatchdog::Config wc;
      wc.window = hwnd;
      app->watchdog_ = std::make_unique<PluginWatchdog>(std::move(wc));
      app->editors_ = std::make_unique<EditorHost>(app->ctx_->store(), *app->link_->pluginPool(), std::move(ec));
      app->ctx_->setPluginEditors(app->editors_.get());
    }
  }
  {  // T5.10: the browser's places (persisted folders), index (background indexer) and tags
    views::Library& lib = app->ctx_->library();
    lib.setUserLibrary(userLibraryDir());
    // GU.8: the user's style schemas beside the User Library's other files.
    if (Status s = views::panel::StyleSchemas::shared().setFile(lib.userPath("Styles\\schemas.json")); !s)
      std::fprintf(stderr, "pqdaw: %s\n", s.error().message.c_str());
    lib.setFolders(loadLibraryFolders(userSettingsPath()));
    lib.setFoldersListener([](const std::vector<std::string>& folders) {
      if (Status s = saveLibraryFolders(userSettingsPath(), folders); !s)
        std::fprintf(stderr, "pqdaw: %s\n", s.error().message.c_str());
    });
    lib.setUserLibraryListener([](const std::string& root) {  // Preferences → Library
      if (Status s = saveUserLibrarySetting(userSettingsPath(), root); !s)
        std::fprintf(stderr, "pqdaw: %s\n", s.error().message.c_str());
    });
    lib.setSamplesFolder(samplesFolderDir());  // T5.x-samples-folder
    lib.setSamplesFolderListener([](const std::string& root) {
      if (Status s = saveSamplesFolderSetting(userSettingsPath(), root); !s)
        std::fprintf(stderr, "pqdaw: %s\n", s.error().message.c_str());
    });
    library::IndexerConfig ic;
    if (const std::string data = libraryDataDir(); !data.empty()) {
      ic.dataDir = std::filesystem::path(std::u8string(data.begin(), data.end()));
      if (Status s = lib.setTagFile(ic.dataDir / "tags.json"); !s)
        std::fprintf(stderr, "pqdaw: tags: %s\n", s.error().message.c_str());
      if (Status s = lib.setUsageFile(ic.dataDir / "usage.json"); !s)  // SP.1: use counts, beside the tags
        std::fprintf(stderr, "pqdaw: use counts: %s\n", s.error().message.c_str());
    }
    ic.places = lib.places();
    app->indexer_ = std::make_unique<library::Indexer>(std::move(ic));
    ShellApp* raw = app.get();
    app->indexer_->setOnChange([raw, type = app->userEvent_](uint64_t) {
      pushUser(type, kRunOnUi, new std::function<void()>([raw] { raw->ctx_->library().indexChanged(); }));
    });
    app->indexer_->start();
    lib.setIndexer(app->indexer_.get());
    // T5.12: Alt-drops of clips on a browser folder render them to WAV files there.
    if (app->link_) {
      ProjectLink* link = app->link_.get();
      views::ViewContext* ctx = app->ctx_.get();
      lib.setClipRenderer([link, ctx](const doc::ClipRef& clip, std::string_view folder) -> Result<std::string> {
        const std::filesystem::path dir(std::u8string(folder.begin(), folder.end()));
        const std::filesystem::path out = clipWavPath(*ctx->doc(), clip, dir);
        if (Status s = writeClipWav(*link, *ctx->doc(), clip, out, ctx->viewPrefs().dragOut24Bit); !s) return std::move(s).error();
        const std::u8string u = out.u8string();
        return std::string(u.begin(), u.end());
      });
    }
  }
  {  // T5.12: drags out of the window (OLE); the temporary WAV files of earlier sessions go now.
    cleanDragOutFolder();
    ShellApp* raw = app.get();
    tree.setDragOutHandler([raw](ui::DragPayload p) { raw->onDragOut(std::move(p)); });
  }
  // T5.x-bugreport: F12. Costs nothing until the key: a few stores per input event, an append per status change.
  app->bug_ = std::make_unique<BugReporter>(*app->shell_, app->link_.get(), app->audio_.get(), bugReportRoot());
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
  ShellApp* self = app.get();
  app->tempoSub_ =app->ctx_->subscribe([self](const doc::StoreEvent&) { self->onTempoMaybeChanged(); });
  app->onTempoMaybeChanged();
  app->titleSub_ = app->ctx_->observe([self](uint32_t what) {
    if (what & views::view_change::kProject) self->updateTitle();
  });
  app->updateTitle();
  // FS.1: F11 / View > Full Screen: SDL's borderless desktop mode (no display mode change, so plugin editor windows
  // still open above it and Alt+Tab is instant); leaving restores the size, position and maximised state.
  app->ctx_->setViewAction("view.toggleFullscreen", [self] {
    const bool on = (SDL_GetWindowFlags(self->window_) & SDL_WINDOW_FULLSCREEN) != 0;
    if (!SDL_SetWindowFullscreen(self->window_, !on)) self->ctx_->setStatus(std::string("Full screen failed: ") + SDL_GetError());
  });
  app->idleSeconds_ = o.idleCheckSeconds;
  return app;
}

ShellApp::~ShellApp() {
  if (watchdog_) watchdog_->setQuitting(true);  // PB.6: a plugin hanging the shutdown ends the process (no question)
  // AS.1: a clean quit (confirmQuit let it go ahead, or nothing differs from the saved file) deletes the autosave; any
  // other exit keeps what was written (the pending write still runs) for the recovery at the next start.
  if (autosave_ && ctx_ && (quitConfirmed_ || (ctx_->doc() == ctx_->savedSnapshot() && !ctx_->pluginStateDirty())))
    autosave_->close();
  autosave_.reset();
  drop_.reset();  // T5.7: no OLE callback reaches a half-destroyed shell
  tree_.setDragOutHandler(nullptr);  // T5.12
  cleanDragOutFolder();
  // The shell's widgets subscribe to the context: destroy them first.
  tree_.setRoot(std::make_unique<ui::Widget>());
  shell_.reset();
  if (ctx_) ctx_->setPluginEditors(nullptr);  // VP.6: every editor closed, its windows gone (the instances still live)
  editors_.reset();
  if (ctx_) ctx_->setAudioPrefs(nullptr);
  if (ctx_) ctx_->setExportPort(nullptr);
  if (ctx_) ctx_->setRenderEditPort(nullptr);
  renderEdits_.reset();  // FZ.4: a running render is cancelled (its files deleted) and its thread joined
  if (ctx_) ctx_->waveforms().setClipRenderer({});  // SX.4: a running clip render cancelled, its thread joined (it uses the link)
  export_.reset();  // EX.2: a running export is cancelled (its temp files deleted) and its thread joined
  if (ctx_) ctx_->setDeviceLibrary(nullptr);  // the link owns it
  if (ctx_) ctx_->setModulationSource(nullptr);
  if (preview_) preview_->onActiveChanged = nullptr;
  if (ctx_) {  // T5.10: the browser's services go before what they use (the output, the pool, the context)
    ctx_->library().setPreview(nullptr);
    ctx_->library().setIndexer(nullptr);
  }
  browserPreview_.reset();
  if (ctx_) ctx_->setVisualizerPort(nullptr);  // VS.1
  visualizer_.reset();
  if (ctx_) ctx_->setTonePort(nullptr);  // VZ.3
  tone_.reset();
  indexer_.reset();
  if (audio_) audio_->setMidi(nullptr);
  if (audio_) audio_->setMtsEsp(static_cast<MtsEspMaster*>(nullptr));  // VP.11: deregistered, the link lets go of it
  mts_.reset();
  midi_.reset();   // T6.4: the ports close (no callback pushes into the link's rings afterwards)
  audio_.reset();  // the device stops calling the engine (and the preview)
  if (link_) link_->detach();
}

// T5.12: an internal drag left the window. Browser items go out as their files; audio clips as WAV files rendered as
// they play (short ones now, long ones when the drop target asks: os_drag.h); MF.3: MIDI clips as .mid files in the
// last Export MIDI mode (clip_export.h dragOutClips).
// DoDragDrop's modal loop pumps the window's messages until the drop; the audio thread is not involved.
void ShellApp::onDragOut(ui::DragPayload p) {
  std::vector<std::string> files;
  std::vector<doc::ClipRef> lazy;
  const doc::Snapshot snap = ctx_->doc();
  const bool pcm24 = ctx_->viewPrefs().dragOut24Bit;
  std::string refused;
  if (p.kind == ui::DragKind::Files || p.kind == ui::DragKind::BrowserItems) {
    for (const std::string& f : p.paths) {
      std::error_code ec;
      if (views::catalogPatchOf(f).empty() && std::filesystem::exists(std::filesystem::path(std::u8string(f.begin(), f.end())), ec))
        files.push_back(f);
    }
  } else if (p.kind == ui::DragKind::Clips) {
    std::vector<doc::ClipRef> clips;
    for (const uint64_t packed : p.ids) clips.push_back(views::unpackClipRef(packed));
    ClipDragOut out = dragOutClips(link_.get(), *snap, clips, dragOutFolder(), pcm24, ctx_->viewPrefs().midiExportMode);
    files = std::move(out.files);
    lazy = std::move(out.lazy);
    refused = std::move(out.refused);
  }
  if (files.empty() && lazy.empty()) {
    if (!refused.empty()) ctx_->setStatus("Drag out: " + refused);
    return;
  }
  ProjectLink* link = link_.get();
  const ui::DropEffect fx = dragFilesOut([files, lazy, snap, link, pcm24]() {
    std::vector<std::string> all = files;
    for (const doc::ClipRef& ref : lazy) {
      const std::filesystem::path out = clipWavPath(*snap, ref, dragOutFolder());
      if (writeClipWav(*link, *snap, ref, out, pcm24)) {
        const std::u8string u = out.u8string();
        all.emplace_back(u.begin(), u.end());
      }
    }
    return all;
  });
  tree_.damage().addAll();  // the modal loop painted nothing: repaint once (meters and the playhead resume)
  ctx_->setStatus(fx == ui::DropEffect::None ? std::string("Drag out cancelled")
                                             : (refused.empty() ? std::string("Dragged out")
                                                                : "Dragged out (" + refused + ")"));
}

// T4.4: the project engine was rebuilt at another rate: the preview follows (it stops; the next edit or Play restarts it).
void ShellApp::syncPreviewRate() {
  if (!preview_ || !link_ || !audio_) return;
  const double rate = link_->engine().config().sampleRate;
  if (browserPreview_) browserPreview_->setSampleRate(rate);  // T5.10
  if (const views::devices::AnalysisHub* hub = ctx_->analysisHub(); hub != nullptr && hub->sampleRate() != rate) {
    ProjectLink* link = link_.get();  // TX.spectrum: the analysers follow the engine's rate
    ctx_->setAnalysisSource([link](doc::DeviceId d) { return link->deviceAnalysisTap(d); }, rate);
  }
  if (rate == preview_->sampleRate()) return;
  audio_->output().setExtraSource(nullptr);
  preview_->setSampleRate(rate);
}

void ShellApp::onTempoMaybeChanged() {
  if (link_) return;  // the engine follows the tempo map itself
  const auto& tl = ctx_->doc()->timeline;
  if (tl.get() == tempoTimeline_) return;
  tempoTimeline_ = tl.get();
  transport_->setTempoMap(tl->tempoMap);
}

void ShellApp::updateTitle() {
  const std::string title = "pqdaw \xE2\x80\x94 " + ctx_->projectName() + (ctx_->dirty() ? " *" : "");
  SDL_SetWindowTitle(window_, title.c_str());
}

// SDL delivers TEXT_INPUT only between SDL_StartTextInput / SDL_StopTextInput (and shows the IME then): on while a
// text-entry widget (a text field, a number box being typed into) has focus.
void ShellApp::syncTextInput() {
  const ui::Widget* f = tree_.focus();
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
  if (e.type == userEvent_) {
    switch (e.user.code) {
      case kDialogResult: dialogs_->deliver(e.user); break;
      case kRunOnUi: {
        std::unique_ptr<std::function<void()>> fn(static_cast<std::function<void()>*>(e.user.data1));
        if (fn && *fn) (*fn)();
        break;
      }
      case kOsDrag: drainOsDrags(); break;
      case kBugScript: runBugScriptStep(); break;
      case kSignalWake: ctx_->signalWaking(); break;
      case kMidiNotes:
        if (link_) link_->drainMidiNotes();
        break;
      case kEditorPump:  // VP.6
      case kEditorTick:
        if (e.user.code == kEditorTick) editorTickArmed_ = false;
        if (editors_) {
          editors_->pump();
          if (editors_->wantsTick() && !editorTickArmed_) {
            editorTickArmed_ = true;
            startTimer(userEvent_, kEditorTick, 1.0 / 60.0);
          }
        }
        break;
      case kPluginPump:  // VP.4
        if (link_) {
          pluginWake_.beginPump();
          (void)link_->pumpPlugins();
          pluginWake_.endPump();
          if (editors_) {
            editors_->pump();  // VP.6: the editors' resize requests (BR.S: a plugin just created: its editor's entry)
            if (editors_->wantsTick() && !editorTickArmed_) {
              editorTickArmed_ = true;
              startTimer(userEvent_, kEditorTick, 1.0 / 60.0);
            }
          }
          if (!pluginPollArmed_ && link_->pluginPollSeconds() > 0.0) {
            pluginPollArmed_ = true;
            startTimer(userEvent_, kPluginPoll, link_->pluginPollSeconds());
          }
        }
        break;
      case kPluginPoll:  // VP.4: one timer, re-armed while plugins exist
        pluginPollArmed_ = false;
        if (link_ && link_->pluginPollSeconds() > 0.0) {
          pluginWake_.beginPump();
          (void)link_->pumpPlugins();
          pluginWake_.endPump();
          if (editors_) {  // PB.8: a pending plugin created by the poll's pump: its editor's entry, as kPluginPump
            editors_->pump();
            if (editors_->wantsTick() && !editorTickArmed_) {
              editorTickArmed_ = true;
              startTimer(userEvent_, kEditorTick, 1.0 / 60.0);
            }
          }
          pluginPollArmed_ = true;
          startTimer(userEvent_, kPluginPoll, link_->pluginPollSeconds());
        }
        break;
      case kAutosave:
        autosaveTimer_ = false;
        pollAutosave();
        break;
      case kAudioChanged:
        if (audio_) audio_->poll();
        syncPreviewRate();
        ctx_->noteAudioStatus();  // SW.U4: no device / device lost on the status line
        break;
      case kIdleStart:
        // Settle: on a loaded machine the show/expose/focus events of a new window can arrive well after the first
        // frame. Measure only once a whole second passed without a frame or an event (other than this timer's),
        // checked for up to 30 s. SW.6 (SW-A-36): and no UI timer due within a second: after a load the meters poll for
        // kSignalWakeSeconds while the engine is awake, then stop; that is settling, not an idle leak.
        if ((frames_ != settleFrames_ || events_ != settleEvents_ + 1 || tree_.nextWakeTime() <= tree_.now() + 1.0) &&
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
      // Closing the last window queues both events for one click: answer them once.
      if (e.common.timestamp <= quitAskedAt_) return !quitAnswer_;
      quitAnswer_ = ctx_->confirmQuit([this] { pushUser(SDL_EVENT_QUIT, 0); });
      quitConfirmed_ = quitConfirmed_ || quitAnswer_;
      quitAskedAt_ = SDL_GetTicksNS();
      return !quitAnswer_;
    }
    case SDL_EVENT_WINDOW_FOCUS_LOST:
      // PB.5: a node editor's host took the activation (an editor grabs the keyboard focus on a press: JUCE's knobs):
      // the press goes on in the node, so its drag is not cancelled.
      if (shell_ && !(editors_ && editors_->nodeHostActive())) shell_->cancelInteraction();
      if (ctx_) ctx_->computerKeyboard().releaseAll();  // T6.4: its key-ups go to another window now
      if (audio_) audio_->output().setForeground(false);  // AU.stream: the stream may suspend after a long background idle
      return false;
    case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:  // FS.1
    case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
      ctx_->setFullscreen(e.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN);
      return false;
    case SDL_EVENT_WINDOW_MINIMIZED:
      if (ctx_) (void)ctx_->settledDoc();  // VS.5: no frames from now on, and those do the work: it plays on, and is autosaved
      if (audio_) audio_->output().setForeground(false);
      return false;
    case SDL_EVENT_WINDOW_DISPLAY_CHANGED:  // BR.S (audit finding 16): another monitor, another scale: the editors' too
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
      if (editors_) editors_->setDisplayScale(SDL_GetWindowDisplayScale(window_));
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
  for (const OsDragEvent& e : q) {
    const ui::Vec2 pos{e.x * k, e.y * k};
    switch (e.type) {
      case OsDragEvent::Type::Enter: {
        ui::DragPayload p;
        p.kind = ui::DragKind::Files;
        p.paths = e.paths;
        if (p.paths.size() == 1) {
          const size_t s = p.paths[0].find_last_of("/\\");
          p.label = s == std::string::npos ? p.paths[0] : p.paths[0].substr(s + 1);
        } else {
          p.label = std::to_string(p.paths.size()) + " files";
        }
        tree_.dragEnter(std::move(p), pos, e.mods);
        dropEffect_ = tree_.dropFeedback().effect;
        break;
      }
      case OsDragEvent::Type::Over: dropEffect_ = tree_.dragMove(pos, e.mods); break;
      case OsDragEvent::Type::Leave: tree_.dragExit(); break;
      case OsDragEvent::Type::Drop:
        (void)ctx_->settledDoc();  // VS.5: the one edit from outside that no press and no action comes before
        if (!tree_.dragging()) {  // the Enter was coalesced away or never seen: start the session here
          ui::DragPayload p;
          p.kind = ui::DragKind::Files;
          p.paths = e.paths;
          tree_.dragEnter(std::move(p), pos, e.mods);
        }
        (void)tree_.dragDrop(pos, e.mods);
        dropEffect_ = ui::DropEffect::None;
        break;
    }
  }
}

// AS.1: the autosave policy (pq/app/autosave.h). Idle: a few pointer compares. When it waits for a deadline that no
// frame may reach (the window idles), one one-shot timer wakes it.
void ShellApp::pollAutosave() {
  if (!autosave_) return;
  const double wait = autosave_->tick(*ctx_, static_cast<double>(SDL_GetTicksNS()) * 1e-9);
  if (wait >= 0.0 && !autosaveTimer_) {
    autosaveTimer_ = true;
    startTimer(userEvent_, kAutosave, wait + 0.05);
  }
}

void ShellApp::onFatalError(const std::string& why) {
  if (shell_) shell_->cancelInteraction();  // as when the window loses the focus: no half-done drag is kept
  if (link_) {
    link_->endRecording();
    link_->stop();
  }
  std::string text = "The graphics driver reported an error, so pqdaw has to close:\n" + why + "\n\n";
  if (autosave_) {
    const Result<bool> kept = autosave_->saveNow(*ctx_);
    if (!kept) text += "The changes since the last save could not be kept: " + kept.error().message;
    else if (*kept) text += "Your unsaved changes are kept: pqdaw offers them when you start it again.";
    else text += "There were no unsaved changes.";
  }
  const char* startupOnly = std::getenv("PQ_STARTUP_EXIT");
  if (idleSeconds_ > 0 || !bugScript_.empty() || (startupOnly != nullptr && *startupOnly)) return;  // nobody is there
  SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "pqdaw", text.c_str(), window_);
}

void ShellApp::onFramePresented() {
  ++frames_;
  if (link_) link_->pluginFramePresented();  // PB.8: the next pending plugin loads after this frame
  pollAutosave();
  // TMM.5: voices that started while no face animated (an audition, a note while stopped) wake the faces.
  if (faceView_ != nullptr && faceVoices_->anyFresh()) {
    faceView_->wakeFaces();
    // TMM.10. OP.2: wakeVoices, not wakeFaces: while a note sounds some tap is fresh at every frame (a face polled at
    // the readout rate, or one not shown at all), and wakeFaces damaged every panel each time: a frame per refresh.
    if (faceChain_ != nullptr) faceChain_->wakeVoices();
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
