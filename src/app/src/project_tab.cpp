// One open project of the window (TB.3): project_tab.h describes it. Moved out of ShellApp, which had exactly one.
#include "project_tab.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>  // VP.6: ClientToScreen (the editors' popups)

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <utility>
#include <vector>

#include "pq/app/audio_manager.h"
#include "pq/app/clip_export.h"
#include "pq/app/clip_waves.h"
#include "pq/app/editor_host.h"
#include "pq/app/editor_sizes.h"
#include "pq/app/export_service.h"
#include "pq/app/note_stage_render.h"
#include "pq/app/os_drag.h"
#include "pq/app/patch_preview.h"
#include "pq/app/pipeline_cache.h"
#include "pq/app/plugin_scanner.h"
#include "pq/app/render_edits.h"
#include "pq/app/startup.h"
#include "pq/app/tone_service.h"
#include "pq/app/user_settings.h"
#include "pq/views/browser/library.h"
#include "pq/views/browser/library_load.h"
#include "pq/views/circuit/circuit_editor.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/devices/analysis.h"
#include "pq/views/mixer/mixer.h"
#include "pq/views/note_preview.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/sample_analysis.h"
#include "pq/views/shell/recover_recordings.h"
#include "pq/views/song_space.h"
#include "pq/views/waveforms.h"
#include "shell_events.h"
#include "song_flight.h"

namespace pq::app {

ProjectTab::ProjectTab(const AppServices& app, uint32_t id, std::unique_ptr<ui::UiTree> tree)
    : app_(app), id_(id), tree_(std::move(tree)) {}

std::function<void(std::function<void()>)> ProjectTab::poster() const {
  return [type = app_.userEvent, id = id_](std::function<void()> fn) { postToUi(type, id, std::move(fn)); };
}

Result<std::unique_ptr<ProjectTab>> ProjectTab::create(const AppServices& app, uint32_t id, std::unique_ptr<ui::UiTree> tree,
                                                       const Open& o, const views::AudioSettings& audio) {
  std::unique_ptr<ProjectTab> t(new ProjectTab(app, id, std::move(tree)));
  t->like_ = o.like;
  t->transport_ = std::make_unique<SimulatedTransport>([] { return static_cast<double>(SDL_GetTicksNS()) * 1e-9; });
  if (o.playback) {
    // T3.17: playback. The link compiles a default project first (the context's document follows at attach()).
    doc::IdSource ids;
    const double t0 = msSinceMainEntry();
    LinkConfig lc;
    lc.sampleRate = audio.sampleRate;
    lc.blockFrames = deviceImageBlock(audio.bufferFrames);  // PX.8 (the device manager follows the stream's buffer)
    lc.freeze = true;  // FZ.2: frozen tracks play their renders
    lc.sleepDir = flattenedDir();  // AF.3
    lc.sleepUsers = app.sleepUsers;
    lc.devices = app.devices;
    lc.recycle = app.recycle;
    lc.pool.budget = app.sampleMemory;
    // BR.S / PB.8: an added plugin's block is painted ("Loading …") before the plugin loads; a project's plugins load
    // after it opened, one per frame.
    lc.deferPluginCreate = true;
    lc.announcePlugins = true;  // BIGSET-1: each is named in the status line, in a presented frame, before it loads
    // T3.17-fix3 (M3 review M16): chance rolls differently every session (and every playback, every loop repeat).
    lc.chanceSeed = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()) ^
                    reinterpret_cast<uintptr_t>(t.get());
    auto link = ProjectLink::create(lc, doc::makeDefaultProject(ids));
    if (!link && audio.sampleRate != 48000) {  // a rate the engine cannot take: start at 48 kHz
      lc.sampleRate = 48000;
      link = ProjectLink::create(lc, doc::makeDefaultProject(ids));
    }
    if (link) {
      t->link_ = std::move(*link);
      if (o.like == nullptr) markStartupPhase("playback engine (default project compiled)");  // (a later tab is no startup)
      std::printf("pqdaw: playback engine ready in %.1f ms\n", msSinceMainEntry() - t0);
    } else if (o.like != nullptr) {
      return std::move(link).error();  // TB.5: every tab has an engine, or none has
    } else {
      std::fprintf(stderr, "pqdaw: playback unavailable: %s\n", link.error().message.c_str());
    }
  }
  if (t->link_)
    t->ctx_ = std::make_unique<views::ViewContext>(*t->link_);
  else
    t->ctx_ = std::make_unique<views::ViewContext>(*t->transport_);
  views::ViewContext& ctx = *t->ctx_;
  // T4.15: view preferences (the circuit editor's Inactive toggle), saved whenever they change.
  ctx.setViewPrefs(o.like != nullptr ? o.like->context().viewPrefs() : loadViewPrefs(userSettingsPath()));
  if (t->link_) t->link_->setRecordOffsetMs(ctx.viewPrefs().recordOffsetMs);  // T6.7b
  ctx.setViewPrefsListener([link = t->link_.get(), saver = app.prefsSaver](const views::ViewPrefs& p) {
    if (link != nullptr) link->setRecordOffsetMs(p.recordOffsetMs);  // T6.7b: Preferences → Record
    saver->post(p);  // VS.0: written on its thread once the changes rest (a dragged splitter changes them every move)
  });
  // EX.2: File > Export Audio… renders on the export service's worker (a private link per job, at the chosen rate).
  t->export_ = std::make_unique<ExportService>([link = t->link_.get()] {
    return link != nullptr ? static_cast<uint32_t>(link->engine().config().sampleRate) : 48000u;
  });
  if (t->link_) {  // VP.4b: the live plugin states at the export's start; its instances made on this (main) thread
    ProjectLink* lk = t->link_.get();
    t->export_->setPlugins([lk] { return lk->capturePluginStates(); }, &lk->pluginMainThread());
    t->export_->onRunning = [lk](bool on) { lk->holdBackgroundRenders(on); };  // AF.3
  }
  ctx.setExportPort(t->export_.get());
  ctx.setFileDialogs(app.dialogs);
  ctx.setProjectTabs(app.tabs);  // TB.5
  if (app.clipboards) ctx.setClipboards(app.clipboards);
  ctx.setSongSpace(app.songSpace);  // SS.1
  if (app.sessionUsed) ctx.setUsedElsewhere([used = app.sessionUsed, id](const std::string& dir) { return used(id, dir); });
  if (app.applyTheme) ctx.setThemeApplier(app.applyTheme);
  // T5.8: background work (Collect All and Save's copy) comes back to the UI thread as a user event.
  ctx.setUiPoster(t->poster());
  // FZ.4: Flatten / Bounce to New Track / Consolidate on audio render on the service's worker (results posted back).
  if (t->link_) {
    t->renderEdits_ = std::make_unique<RenderEditService>(*t->link_, ctx);
    ctx.setRenderEditPort(t->renderEdits_.get());
  }
  // T5.5: waveform overviews go to the project's cache/ folder, or (an untitled project) per user (LRU 1 GiB).
  ctx.waveforms().setProjectCache(true);
  ctx.sampleAnalysis().setProjectCache(true);  // T6.8: <project>/cache/analysis, shared with the link's Beats job
  if (const std::string dir = localCacheDir(); !dir.empty())
    ctx.waveforms().setSharedCacheDir(std::filesystem::path(std::u8string(dir.begin(), dir.end())) / "waveforms");
  const doc::Snapshot readAs = o.read != nullptr ? o.read->project.project : nullptr;
  if (!o.project.empty()) {
    // SW.U4: in the window a project that does not open leaves the app on its new empty set, the status line saying why
    // and what to do next (ViewContext::openProject), instead of quitting before a window shows. A screenshot of
    // something else would be a wrong picture: an error there.
    if (o.read != nullptr) {
      ctx.openProject(o.project, std::move(o.read->project), o.read->repairs);
      ctx.fitTimeWindow();
    } else if (Status s = ctx.openProject(o.project); !s) {
      if (o.mustLoad) return Error{s.error().code, ctx.status(), {}};
      std::fprintf(stderr, "pqdaw: %s\n", ctx.status().c_str());
    } else {
      ctx.fitTimeWindow();  // BR22.L: the song fills the arrangement's width
      if (o.like == nullptr) markStartupPhase("project loaded");
    }
  }
  auto shell = views::Shell::create(*t->tree_, ctx);
  if (!shell) return std::move(shell).error();
  t->shell_ = std::move(*shell);
  if (o.like == nullptr) markStartupPhase("views built");
  if (app.toggleFullscreen) ctx.setViewAction("view.toggleFullscreen", app.toggleFullscreen);
  if (t->link_) t->attachLink(!o.project.empty(), o.like == nullptr, msSinceMainEntry(), readAs, o.read);
  return t;
}

// The link follows the document from here on, and the views read it.
// `read`: what was made of `readAs` on the thread that read it.
void ProjectTab::attachLink(bool projectLoaded, bool firstTab, double startMs, const doc::Snapshot& readAs, ReadProject* read) {
  ProjectLink* lk = link_.get();
  views::ViewContext* vc = ctx_.get();
  lk->setUiPoster(poster());  // T5.4: a finished sample load republishes the audio sequences on the UI thread
  // T4.1: the device view's catalog; before the document is announced: the link and the circuits share one cable plan of it then
  // (ProjectLink::cablePlan). The displays wait for the link's lowering, as attach() tells them.
  vc->setLoweringProvided(true);
  vc->setDeviceLibrary(&lk->devices());
  if (read != nullptr) read->giveTo(*vc, readAs);  // SS.8 (it has been opened: with a sample found elsewhere it is another one by now, and made anew)
  lk->attach(*vc);
  lk->setInsideShown([vc](std::vector<doc::TrackId>& out) {
    vc->circuitsShown(out);    // AF.2
    vc->liveTracksShown(out);  // CP.13a
  });
  if (firstTab) markStartupPhase("  link: attach");  // PX.0: the split of the link phase
  // KB.3: engine activity after the meters went quiet (a key, MIDI in) re-arms them; posted from the producer's
  // thread (the MIDI callback's too: no allocation here).
  lk->setSignalNotify([](void* self) {
    auto* t = static_cast<ProjectTab*>(self);
    pushUser(t->app_.userEvent, kSignalWake, nullptr, tabTag(t->id_));
  }, this);
  // VP.9: the document follows a controller's last move after the engine applied it (a short one-shot timer).
  lk->setControlPollTimer([type = app_.userEvent, id = id_](double seconds) { startTimer(type, kMidiNotes, seconds, id); });
  lk->setSleepPollTimer([type = app_.userEvent, id = id_](double seconds) { startTimer(type, kSleepPoll, seconds, id); });  // AF.5
  lk->setMidiNoteNotify([](void* self) {
    auto* t = static_cast<ProjectTab*>(self);
    pushUser(t->app_.userEvent, kMidiNotes, nullptr, tabTag(t->id_));
  }, this);
  // VP.4: plugins ask for the main thread (restart, latency, editor edits); a poll while any exist sees what an
  // audio-thread request raised (that one cannot wake the loop).
  lk->setPluginWaker(
      [](void* self) noexcept {
        auto* t = static_cast<ProjectTab*>(self);
        if (t->pluginWake_.request()) pushUser(t->app_.userEvent, kPluginPump, nullptr, tabTag(t->id_));  // AU.2: coalesced
      },
      this);
  // (the poll is armed by the first kPluginPump: the link wakes it when its first plugin instance exists, so an app
  // without plugins never wakes for it)
  vc->setModulationSource(lk);  // T4.7: the modulated knobs' live rings
  // TX.spectrum: the device displays' spectra and measured responses read the link's analysis taps
  vc->setAnalysisSource([lk](doc::DeviceId d) { return lk->deviceAnalysisTap(d); }, lk->engine().config().sampleRate);
  lk->onAnalysisTaps = [vc] { vc->analysisTapsChanged(); };
  // GU.7: a display placed on a panel reads the tap the lowering put on its signal
  vc->setSignalTapSource([lk](doc::DeviceId d, std::string_view path) { return lk->metaSignalTap(d, path, 0); });
  vc->setNoteStatusSource([lk](doc::DeviceId d) { return lk->noteStageStatus(d); });  // AP.6: the arp's panel
  vc->setConvolverIrSource([lk](doc::DeviceId d) { return lk->convolverIr(d); });     // CV.2: the IR display
  // AP.7: the roll preview / Flatten: the track's note devices offline (renderTrackNoteStages, on the preview's
  // worker: AP.8b, Flatten too), at the engine's rate and the link's chance seed.
  vc->notePreviews().setSource(app::notePreviewSource(), [lk] {  // AP.8b: read with every request
    return views::NoteRenderConfig{lk->sampleRate(), lk->chanceSeed(), lk->config().blockFrames};
  });
  // SX.4: time-stretch clips drawn from their render (the link's pool and settings, on the waveform cache's thread).
  vc->waveforms().setClipRenderer(app::clipWaveSource(*lk), [lk] { return app::clipWaveConfig(*lk); });
  if (projectLoaded)
    std::printf("pqdaw: project sequences and params to the engine in %.1f ms (units compile on the worker)\n",
                msSinceMainEntry() - startMs);
  views::setMeterSource(*vc, lk);
  // M6 review L13: takes an earlier (crashed) run left behind; TB.5: asked once, at the start.
  if (firstTab) (void)views::offerRecordingRecovery(*shell_);
  // AS.1: the autosave goes into this project's session folder (the parent of the untitled recordings folders).
  if (const std::string first = lk->unsavedRecordDir(); !first.empty()) {
    const std::filesystem::path session = std::filesystem::path(std::u8string(first.begin(), first.end())).parent_path();
    autosave_ = std::make_unique<Autosaver>(session / std::filesystem::path(kAutosaveFolderName), session);
  }
  if (auto* patch = views::findProjectPatch(*shell_)) {  // T4.13: wire readouts and the CPU cost labels
    patch->setMeterSource(lk);
    patch->setCostSource(lk);
    // TMM.5: the faces' voice dots read the link's voice taps.
    faceVoices_ = std::make_unique<FaceVoiceHub>(*lk);
    FaceVoiceHub* hub = faceVoices_.get();
    patch->faceVoices = [hub](doc::DeviceId d, std::string_view path) { return hub->voices(d, path); };
    // GU.7: group panels' rich elements (the engines' dots, the phase orbit's voices on the lowering's tap)
    vc->setFaceVoices([hub](doc::DeviceId d, std::string_view path) { return hub->voices(d, path); });
    patch->rebindFaces();
    faceView_ = patch;
    // TMM.10: chain meta devices' faces in the Device view read the same readers.
    if (views::DeviceChainView* chain = views::findDeviceChain(*shell_)) {
      chain->faceVoices = [hub](doc::DeviceId d, std::string_view path) { return hub->voices(d, path); };
      chain->rebuild();
      faceChain_ = chain;
    }
  }
  if (firstTab) markStartupPhase("  link: views wired (faces, meters, recovery)");
}

void ProjectTab::connect() {
  connected_ = true;
  if (link_) {
    ProjectLink* link = link_.get();
    ctx_->setAudioPrefs(app_.audio);
    views::circuit::setPatchPlayer(*shell_, app_.patchPreview);  // T4.4
    // T5.10: the browser's preview plays through the link's sample pool into the output's cue pair.
    browserPreview_ = std::make_unique<PreviewService>(link->samplePool(), link->engine().config().sampleRate,
                                                       &app_.audio->output(), poster());
    ctx_->library().setPreview(browserPreview_.get());
    ctx_->setTonePort(app_.tone);  // VZ.3
    // VS.1: the Visualizer's sources (nothing is tapped and no thread wakes until its window opens).
    visualizer_ = std::make_unique<VisualizerService>(*link, ctx_->doc(), VisualizerService::Options{.post = poster()});
    ctx_->setVisualizerPort(visualizer_.get());
    if (PluginScanner* scan = app_.pluginScan) {
      ctx_->setPluginCatalog([scan] { return scan->catalog(); });  // the last finished scan's
      ctx_->setPluginScanPort(scan);                               // VP.7: Preferences → Plugins
    }
    // T5.7: files a drag brings in start loading into the link's pool while they hover.
    ctx_->setSamplePreloader([link](const std::string& path) { link->preloadSample(path); });
  }
  if (app_.hwnd != nullptr && link_ && link_->pluginPool() != nullptr) makeEditors();
  setUpLibrary(std::exchange(like_, nullptr));
  tree_->setDragOutHandler([this](ui::DragPayload p) { onDragOut(std::move(p)); });  // T5.12
  tempoSub_ = ctx_->subscribe([this](const doc::StoreEvent&) { onTempoMaybeChanged(); });
  onTempoMaybeChanged();
  titleSub_ = ctx_->observe([this](uint32_t what) {
    if ((what & views::view_change::kProject) && app_.titleChanged) app_.titleChanged(*this);
  });
}

// VP.6: the plugin editors (owned windows, node editors captured into their blocks).
void ProjectTab::makeEditors() {
  EditorHost::Config ec;
  void* const hwnd = app_.hwnd;
  ec.mainWindow = hwnd;
  ec.displayScale = std::max(0.5f, SDL_GetWindowDisplayScale(app_.window));
  ec.toScreen = [hwnd](ui::Vec2 p) {
    POINT q{static_cast<LONG>(std::lround(p.x)), static_cast<LONG>(std::lround(p.y))};
    ClientToScreen(static_cast<HWND>(hwnd), &q);
    return ui::Vec2{static_cast<float>(q.x), static_cast<float>(q.y)};
  };
  ec.wake = [type = app_.userEvent, id = id_] { pushUser(type, kEditorPump, nullptr, tabTag(id)); };
  ec.appKey = [this](const ui::KeyEvent& k) { (void)tree_->dispatchKey(k); };
  // PB.3: the click that takes the activation back from a node editor is a click (SDL eats activation clicks)
  ec.clickThrough = [](bool on) { SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, on ? "1" : "0"); };
  // BR.S: the plugins' "always in a window" flags and "has an editor", from the scanner's memory (the cache file is
  // 12.6 MB here: it used to be parsed on this thread at every query, 0.75 – 1.6 s each, twice per opened editor).
  if (PluginScanner* scan = app_.pluginScan) {
    ec.windowOnly = [scan](const std::string& key) { return scan->windowEditor(key); };
    ec.setWindowOnly = [scan](const std::string& key, bool on) { scan->setWindowEditor(key, on); };
    ec.editorHint = [scan](const std::string& key) { return scan->hasEditor(key); };
  }
  if (app_.editorSizes) {
    ec.usualSize = [sizes = app_.editorSizes](const std::string& key) { return sizes->of(key); };
    ec.sizeMeasured = [sizes = app_.editorSizes](const std::string& key, ui::Vec2 size) { sizes->opened(key, size); };
  }
  ec.wakeAfter = [type = app_.userEvent, id = id_](double seconds) { startTimer(type, kEditorPump, seconds, id); };
  // VP.6b: the status line for a node editor that never drew (it opens in a Window).
  ec.status = [this](const std::string& m) { ctx_->setStatus(m); };
  editors_ = std::make_unique<EditorHost>(ctx_->store(), *link_->pluginPool(), std::move(ec));
  ctx_->setPluginEditors(editors_.get());
}

// T5.10: the browser's places (persisted folders), tags and use counts. The index: setIndexer.
void ProjectTab::setUpLibrary(ProjectTab* like) {
  views::Library& lib = ctx_->library();
  if (like != nullptr) {
    lib.follow(like->context().library());  // TB.5
  } else {
    lib.setUserLibrary(userLibraryDir());
    lib.setFolders(loadLibraryFolders(userSettingsPath()));
    lib.setSamplesFolder(samplesFolderDir());  // T5.x-samples-folder
  }
  lib.setFoldersListener([](const std::vector<std::string>& folders) {
    if (Status s = saveLibraryFolders(userSettingsPath(), folders); !s)
      std::fprintf(stderr, "pqdaw: %s\n", s.error().message.c_str());
  });
  lib.setUserLibraryListener([](const std::string& root) {  // Preferences → Library
    if (Status s = saveUserLibrarySetting(userSettingsPath(), root); !s)
      std::fprintf(stderr, "pqdaw: %s\n", s.error().message.c_str());
  });
  lib.setSamplesFolderListener([](const std::string& root) {
    if (Status s = saveSamplesFolderSetting(userSettingsPath(), root); !s)
      std::fprintf(stderr, "pqdaw: %s\n", s.error().message.c_str());
  });
  if (const std::string data = libraryDataDir(); like == nullptr && !data.empty()) {
    const std::filesystem::path dir(std::u8string(data.begin(), data.end()));
    if (Status s = lib.setTagFile(dir / "tags.json"); !s)
      std::fprintf(stderr, "pqdaw: tags: %s\n", s.error().message.c_str());
    if (Status s = lib.setUsageFile(dir / "usage.json"); !s)  // SP.1: use counts, beside the tags
      std::fprintf(stderr, "pqdaw: use counts: %s\n", s.error().message.c_str());
  }
  // T5.12: Alt-drops of clips on a browser folder render them to WAV files there.
  if (link_)
    lib.setClipRenderer([this](const doc::ClipRef& clip, std::string_view folder) -> Result<std::string> {
      const std::filesystem::path dir(std::u8string(folder.begin(), folder.end()));
      const std::filesystem::path out = clipWavPath(*ctx_->doc(), clip, dir);
      if (Status s = writeClipWav(*link_, *ctx_->doc(), clip, out, ctx_->viewPrefs().dragOut24Bit); !s) return std::move(s).error();
      const std::u8string u = out.u8string();
      return std::string(u.begin(), u.end());
    });
}

void ProjectTab::setIndexer(library::Indexer* indexer) { ctx_->library().setIndexer(indexer); }

void ProjectTab::indexChanged() {
  if (parked_) indexMissed_ = true;
  else ctx_->library().indexChanged();
}

const char* ProjectTab::working() const {
  if ((renderEdits_ && renderEdits_->busy()) || (export_ && export_->status().state == views::ExportStatus::State::Running)) return "rendering audio";
  return ctx_ && ctx_->collecting() ? "collecting its samples" : nullptr;
}

void ProjectTab::takeFinished() {
  if (renderEdits_) (void)renderEdits_->poll();
  if (ctx_) ctx_->applyWaitingEdits();
}

void ProjectTab::closeAutosave(bool clean) {
  if (autosave_ && ctx_ && link_ && clean && ctx_->projectDir().empty()) {
    (void)autosave_->saveNow(*ctx_);
    autosave_.reset();
    link_->recycleAutosave();
    return;
  }
  if (autosave_ && ctx_ && (clean || (ctx_->doc() == ctx_->savedSnapshot() && !ctx_->pluginStateDirty()))) autosave_->close();
  autosave_.reset();
}

void ProjectTab::disconnect() {
  connected_ = false;
  closeAutosave(false);
  tree_->setDragOutHandler(nullptr);  // T5.12
  // The shell's widgets subscribe to the context: destroy them first.
  tree_->setRoot(std::make_unique<ui::Widget>());
  shell_.reset();
  faceView_ = nullptr;  // (they were the shell's)
  faceChain_ = nullptr;
  if (ctx_) ctx_->setPluginEditors(nullptr);  // VP.6: every editor closed, its windows gone (the instances still live)
  editors_.reset();
  if (!ctx_) return;
  ctx_->setAudioPrefs(nullptr);
  ctx_->setExportPort(nullptr);
  ctx_->setRenderEditPort(nullptr);
  renderEdits_.reset();  // FZ.4: a running render is cancelled (its files deleted) and its thread joined
  ctx_->waveforms().setClipRenderer({});  // SX.4: a running clip render cancelled, its thread joined (it uses the link)
  export_.reset();  // EX.2: a running export is cancelled (its temp files deleted) and its thread joined
  ctx_->setDeviceLibrary(nullptr);  // the link owns it
  ctx_->setModulationSource(nullptr);
  // T5.10: the browser's services go before what they use (the output, the pool, the context)
  ctx_->library().setPreview(nullptr);
  ctx_->library().setIndexer(nullptr);
  browserPreview_.reset();
  ctx_->setVisualizerPort(nullptr);  // VS.1
  visualizer_.reset();
  ctx_->setTonePort(nullptr);  // VZ.3
}

ProjectTab::~ProjectTab() {
  disconnect();
  if (link_) link_->detach();
}

// ---- Events ---------------------------------------------------------------------------------------------------------

void ProjectTab::onEvent(int32_t code) {
  switch (code) {
    case kSignalWake: ctx_->signalWaking(); break;
    case kMidiNotes:
      if (link_) link_->drainMidiNotes();
      break;
    case kEditorTick: editorTickArmed_ = false; [[fallthrough]];
    case kEditorPump: pumpEditors(); break;  // VP.6
    case kPluginPump:                        // VP.4
      if (!link_) break;
      if (arriving()) {  // (what asked for the pump goes on asking until there is one)
        startTimer(app_.userEvent, kPluginPump, 0.05, id_);
        break;
      }
      pumpPlugins();
      if (!pluginPollArmed_ && link_->pluginPollSeconds() > 0.0) {
        pluginPollArmed_ = true;
        startTimer(app_.userEvent, kPluginPoll, link_->pluginPollSeconds(), id_);
      }
      break;
    case kPluginPoll:  // VP.4: one timer, re-armed while plugins exist
      pluginPollArmed_ = false;
      if (!link_ || !(link_->pluginPollSeconds() > 0.0)) break;
      if (!arriving()) pumpPlugins();
      pluginPollArmed_ = true;
      startTimer(app_.userEvent, kPluginPoll, link_->pluginPollSeconds(), id_);
      break;
    case kSleepPoll:  // AF.5
      if (link_) link_->pollSleep();
      break;
    case kAutosave:
      autosaveTimer_ = false;
      pollAutosave();
      break;
    default: break;
  }
}

void ProjectTab::pumpEditors() {
  if (!editors_) return;
  editors_->pump();
  if (editors_->wantsTick() && !editorTickArmed_) {
    editorTickArmed_ = true;
    startTimer(app_.userEvent, kEditorTick, 1.0 / 60.0, id_);
  }
}

// VP.4. Then the editors': their resize requests (BR.S: a plugin just created, also a pending one (PB.8): its editor's
// entry).
// SS.3: the circuit comes to rest on the song that was gone to: half a second in which no plugin loads (one takes up to seconds, and the view would
// stand still half way). A minimised window has no frames for it to come to rest in.
bool ProjectTab::arriving() const {
  return app_.songSpace && !app_.songSpace->arriving.expired() && !(app_.hwnd != nullptr && IsIconic(static_cast<HWND>(app_.hwnd)) != 0);
}

void ProjectTab::pumpPlugins() {
  pluginWake_.beginPump();
  if (PluginPool* pool = link_->pluginPool()) {  // BIGSET-1: a minimised window presents nothing to wait for
    pool->setNoFrames(app_.hwnd == nullptr || IsIconic(static_cast<HWND>(app_.hwnd)) != 0);
    pool->setHandBusy(app_.handBusy && app_.handBusy());
  }
  (void)link_->pumpPlugins();
  pluginWake_.endPump();
  pumpEditors();
}

// AS.1: the autosave policy (pq/app/autosave.h). Idle: a few pointer compares. When it waits for a deadline that no
// frame may reach (the window idles), one one-shot timer wakes it.
void ProjectTab::pollAutosave() {
  if (!autosave_) return;
  const double wait = autosave_->tick(*ctx_, static_cast<double>(SDL_GetTicksNS()) * 1e-9);
  if (wait >= 0.0 && !autosaveTimer_) {
    autosaveTimer_ = true;
    startTimer(app_.userEvent, kAutosave, wait + 0.05, id_);
  }
}

void ProjectTab::framePresented() {
  if (link_) link_->pluginFramePresented();  // PB.8: the next pending plugin loads after this frame
  // TMM.5: voices that started while no face animated (an audition, a note while stopped) wake the faces.
  if (faceView_ != nullptr && faceVoices_->anyFresh()) {
    faceView_->wakeFaces();
    // TMM.10. OP.2: wakeVoices, not wakeFaces: while a note sounds some tap is fresh at every frame (a face polled at
    // the readout rate, or one not shown at all), and wakeFaces damaged every panel each time: a frame per refresh.
    if (faceChain_ != nullptr) faceChain_->wakeVoices();
  }
}

void ProjectTab::letGo() {
  shell_->cancelInteraction();
  if (views::PreferencesWindow* w = views::openPreferencesWindow(shell_->overlay())) shell_->overlay().close(*w);  // the user's, not a project's
  ctx_->computerKeyboard().releaseAll();
  if (link_) link_->endRecording();
  if (ctx_->transport().playhead().playing) ctx_->transport().stop();
  (void)ctx_->settledDoc();  // VS.5: (no frames from now on, and those do the work)
}

void ProjectTab::follow(ProjectTab& other) {
  ctx_->setViewPrefs(other.context().viewPrefs());
  ctx_->library().follow(other.context().library());
}

void ProjectTab::park(std::function<void()> released) {
  parked_ = true;
  tagsSeen_ = ctx_->library().tags().version();
  tree_->setPresented(false);  // AQ.9: its displays let go of what they read
  if (editors_) editors_->setFront(false);
  if (browserPreview_) {
    browserPreview_->stop();
    browserPreview_->setOutput(nullptr);  // (the one cue source is the shown tab's)
  }
  if (visualizer_) {
    visualizerLooked_ = visualizer_->looking();
    visualizer_->park();
  }
  if (views::devices::AnalysisHub* hub = ctx_->analysisHub()) hub->setPaused(true);
  if (link_) link_->park(std::move(released));
}

void ProjectTab::unpark() {
  parked_ = false;
  if (link_) link_->unpark();
  if (browserPreview_) browserPreview_->setOutput(&app_.audio->output());
  if (editors_) {
    editors_->setDisplayScale(SDL_GetWindowDisplayScale(app_.window));
    editors_->setFront(true);
  }
  if (std::exchange(indexMissed_, false) || tagsSeen_ != ctx_->library().tags().version()) ctx_->library().indexChanged();
  if (views::devices::AnalysisHub* hub = ctx_->analysisHub()) hub->setPaused(false);
  if (std::exchange(visualizerLooked_, false) && visualizer_) visualizer_->look(true);
}

void ProjectTab::engineRateChanged() {
  if (!link_) return;
  const double rate = link_->engine().config().sampleRate;
  if (browserPreview_) browserPreview_->setSampleRate(rate);  // T5.10
  if (const views::devices::AnalysisHub* hub = ctx_->analysisHub(); hub != nullptr && hub->sampleRate() != rate) {
    ProjectLink* link = link_.get();  // TX.spectrum: the analysers follow the engine's rate
    ctx_->setAnalysisSource([link](doc::DeviceId d) { return link->deviceAnalysisTap(d); }, rate);
  }
}

void ProjectTab::onTempoMaybeChanged() {
  if (link_) return;  // the engine follows the tempo map itself
  const auto& tl = ctx_->doc()->timeline;
  if (tl.get() == tempoTimeline_) return;
  tempoTimeline_ = tl.get();
  transport_->setTempoMap(tl->tempoMap);
}

// T5.12: an internal drag left the window. Browser items go out as their files; audio clips as WAV files rendered as
// they play (short ones now, long ones when the drop target asks: os_drag.h); MF.3: MIDI clips as .mid files in the
// last Export MIDI mode (clip_export.h dragOutClips).
// DoDragDrop's modal loop pumps the window's messages until the drop; the audio thread is not involved.
void ProjectTab::onDragOut(ui::DragPayload p) {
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
  tree_->damage().addAll();  // the modal loop painted nothing: repaint once (meters and the playhead resume)
  ctx_->setStatus(fx == ui::DropEffect::None ? std::string("Drag out cancelled")
                                             : (refused.empty() ? std::string("Dragged out")
                                                                : "Dragged out (" + refused + ")"));
}

}  // namespace pq::app
