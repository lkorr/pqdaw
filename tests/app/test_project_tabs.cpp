// TB.5: several projects open in one window — the app's own shell (ShellApp) over SDL's dummy video driver (no window on
// the desktop, no GPU, no audio device, no MIDI, no plugin scan), its events pumped by the test, its dialogs scripted.
// The audio side of a switch: test_engine_swap.cpp, test_project_parking.cpp, test_audio_manager.cpp "TB.5".

#include <doctest/doctest.h>

#include <SDL3/SDL.h>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "../support/fake_bin.h"
#include "pq/app/audio_manager.h"
#include "pq/app/autosave.h"
#include "pq/app/project_link.h"
#include "pq/app/render_edits.h"
#include "pq/app/user_settings.h"
#include "pq/document/commands.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/samples.h"
#include "pq/document/serialize.h"
#include "pq/app/sim_transport.h"
#include "pq/ui/input.h"
#include "pq/ui/widget.h"
#include "pq/views/browser/library.h"
#include "pq/views/export/export_port.h"
#include "pq/views/project_tabs.h"
#include "pq/views/render_edit_port.h"
#include "pq/views/shell/recover_recordings.h"
#include "pq/views/view_context.h"
#include "shell_app.h"

using namespace pq;
using namespace pq::app;
namespace fs = std::filesystem;
namespace mod = pq::ui::mod;
namespace key = pq::ui::key;

namespace {

std::string utf8(const fs::path& p) {
  const std::u8string u = p.generic_u8string();
  return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

fs::path freshDir(const char* tag) {
  std::random_device rd;
  fs::path d = fs::temp_directory_path() / (std::string(tag) + std::to_string(rd()));
  fs::create_directories(d);
  return d;
}

// Environment variables for one test, put back after it.
struct Env {
  std::vector<std::pair<std::string, std::optional<std::string>>> before;
  void set(const char* name, const std::string& value) {
    const char* was = std::getenv(name);
    before.emplace_back(name, was != nullptr ? std::optional<std::string>(was) : std::nullopt);
    _putenv_s(name, value.c_str());
  }
  ~Env() {
    for (auto it = before.rbegin(); it != before.rend(); ++it) _putenv_s(it->first.c_str(), it->second.value_or("").c_str());
  }
};

struct Dialogs final : views::FileDialogs {
  std::map<std::string, views::SaveChoice> choice;  // by project name (none: Cancel)
  std::vector<std::string> asked;                   // the projects asked about
  std::vector<std::string> questions;               // confirm()
  std::vector<size_t> takes;                        // app-8: askSaveUntitled()
  std::vector<std::string> told;                    // tell()
  views::SaveChoice askSaveUntitled(std::string_view name, size_t recordings) override {
    takes.push_back(recordings);
    return askSaveChanges(name);
  }
  void tell(std::string_view text) override { told.emplace_back(text); }
  std::string openPath, alsPath, savePath;
  bool yes = true;
  std::function<void()> onAsk;
  void chooseProjectToOpen(PathCallback done) override { done(openPath); }
  void chooseProjectToSave(std::string_view, PathCallback done) override { done(savePath); }
  void chooseAbletonSet(PathCallback done) override { done(alsPath); }
  views::SaveChoice askSaveChanges(std::string_view name) override {
    asked.emplace_back(name);
    if (onAsk) onAsk();
    const auto it = choice.find(asked.back());
    return it != choice.end() ? it->second : views::SaveChoice::Cancel;
  }
  bool confirm(std::string_view q, std::string_view) override {
    questions.emplace_back(q);
    return yes;
  }
};

struct App {
  fs::path home = freshDir("pq_tb5_");
  Env env;
  Dialogs dialogs;
  test_support::FakeBin bin{home / "bin"};
  SDL_Window* window = nullptr;
  ui::UiTree* shown = nullptr;  // what the window would draw
  uint32_t themes = 0;          // applyTheme calls
  bool quit = false;
  std::unique_ptr<ShellApp> app;

  explicit App(const std::string& project = {}, const std::function<void(App&)>& before = {}) {
    env.set("PQ_SETTINGS_DIR", utf8(home / "settings"));
    env.set("LOCALAPPDATA", (home / "local").string());
    env.set("PQ_USER_LIBRARY", utf8(home / "library"));
    env.set("PQ_BUG_REPORTS_DIR", utf8(home / "reports"));
    env.set("PQ_NO_MIDI", "1");
    env.set("PQ_NO_AUDIO_DEVICE", "1");
    env.set("PQ_NO_PLUGIN_SCAN", "1");
    fs::create_directories(home / "local");
    if (before) before(*this);
    SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, "dummy", SDL_HINT_OVERRIDE);
    REQUIRE(SDL_InitSubSystem(SDL_INIT_VIDEO));
    REQUIRE(std::string(SDL_GetCurrentVideoDriver()) == "dummy");
    window = SDL_CreateWindow("tabs", 1280, 800, SDL_WINDOW_HIDDEN);
    REQUIRE(window != nullptr);
    WindowHost h;
    h.makeTree = [] {
      auto t = std::make_unique<ui::UiTree>();
      t->setViewport(1280, 800, ui::UiScale(1.0f));
      return t;
    };
    h.showTree = [this](ui::UiTree* t) { shown = t; };
    h.applyTheme = [this](std::string_view, const ui::ThemeParts&) { ++themes; };
    h.dialogs = &dialogs;
    h.recycle = bin;
    CliOptions o;
    o.scene = "shell";
    o.project = project;
    auto made = ShellApp::create(std::move(h), window, o);
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    app = std::move(*made);
    pump();
  }
  ~App() {
    app.reset();
    CHECK(shown == nullptr);
    if (window != nullptr) SDL_DestroyWindow(window);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
    std::error_code ec;
    fs::remove_all(home, ec);
  }
  // The window loop: every event to the shell (what the tree would get is dispatched by the test itself).
  void pump() {
    SDL_Event e;
    do {  // (SDL ends a round of polling before what the round itself pushed)
      while (SDL_PollEvent(&e)) {
        const bool kept = app->handleEvent(e, false);
        if (!kept && (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)) quit = true;
      }
    } while (!quit && SDL_HasEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST));
    if (shown != nullptr) shown->update(static_cast<double>(SDL_GetTicksNS()) * 1e-9);
  }
  ui::KeyResult press(ui::Key k, ui::Mods m = mod::kNone) {
    ui::KeyEvent e;
    e.key = k;
    e.mods = m;
    const ui::KeyResult r = shown->dispatchKey(e);
    pump();
    return r;
  }
  bool askQuit() {
    SDL_Delay(2);  // (a later time than the last answer's)
    SDL_Event e{};
    e.type = SDL_EVENT_QUIT;
    e.common.timestamp = SDL_GetTicksNS();
    SDL_PushEvent(&e);
    pump();
    return quit;
  }
  views::ViewContext& ctx() { return app->context(); }
  ProjectTab& tab(size_t i) {
    const uint32_t id = app->tabs().at(i).id;
    const uint32_t was = app->front().id();
    app->activate(i);
    ProjectTab& t = app->front();
    app->activate(app->indexOf(was));
    REQUIRE(t.id() == id);
    return t;
  }
  void change(views::ViewContext& c, int bars = 6) {
    REQUIRE(c.store().dispatch(doc::SetLoop{{0, bars * kTicksPerWhole, true}}).ok());
    REQUIRE(c.dirty());
  }
  // A project on disk, "<name>", with one track named after it.
  std::string saved(const std::string& name) {
    const std::string dir = utf8(home / "projects" / name);
    SimulatedTransport t{[] { return 0.0; }};
    views::ViewContext c(t);
    auto e = doc::ops::createTrack(*c.doc(), c.store().ids(), doc::TrackKind::Midi, {}, name);
    REQUIRE(e.ok());
    REQUIRE(c.store().dispatch(e->command).ok());
    REQUIRE(c.saveProjectAs(dir).ok());
    return dir;
  }
};

// TB.7: what a crashed run with a tab "<name>" leaves: its session folder with the autosaved document, changed (a track
// "<name> edit") since the save in `origin` ("" untitled). No process has the id 1.
void crashed(App& a, int n, const std::string& name, const std::string& origin) {
  SimulatedTransport t{[] { return 0.0; }};
  views::ViewContext c(t);
  if (!origin.empty()) REQUIRE(c.openProject(origin).ok());
  auto e = doc::ops::createTrack(*c.doc(), c.store().ids(), doc::TrackKind::Midi, {}, name + " edit");
  REQUIRE(e.ok());
  REQUIRE(c.store().dispatch(e->command).ok());
  const fs::path session = a.home / "local" / "pqdaw" / "Unsaved" / ("1-" + std::to_string(1000 + n));
  Autosaver s{session / "autosave", session, false};
  s.submit(c.doc(), {}, AutosaveMeta{origin, "", name, 0, 0});
  REQUIRE(s.pump());
  REQUIRE(s.lastError().empty());
}

views::RecoverRecordingsPopover* offer(App& a) {
  a.shown->layoutNow();
  return dynamic_cast<views::RecoverRecordingsPopover*>(a.shown->find("overlay/recover-recordings"));
}

bool hasTrack(const views::ViewContext& c, std::string_view name) {
  bool found = false;
  doc::forEachTrack(*c.doc(), [&](const doc::Track& t, const doc::Track*) { found = found || t.name == name; });
  return found;
}

}  // namespace

TEST_CASE("TB.5 tabs: open, New and Import make a tab; an untouched project is replaced; a folder is open once; keys switch and close") {
  App a;
  const std::string one = a.saved("One"), two = a.saved("Two");
  REQUIRE(a.app->tabCount() == 1);
  CHECK(a.shown == &a.app->front().tree());
  // The untouched empty project gives its place.
  a.dialogs.openPath = one + "/project.pqd";
  CHECK(a.press('o', mod::kCtrl) != ui::KeyResult::Unhandled);
  REQUIRE(a.app->tabCount() == 1);
  CHECK(a.ctx().projectName() == "One");
  CHECK(hasTrack(a.ctx(), "One"));
  // The next one is a tab beside it, and shown; nothing is asked about the first, changed or not.
  a.change(a.ctx());
  ui::UiTree* const treeOne = a.shown;
  a.dialogs.openPath = two;
  a.press('o', mod::kCtrl);
  REQUIRE(a.app->tabCount() == 2);
  CHECK(a.dialogs.asked.empty());
  CHECK(a.ctx().projectName() == "Two");
  CHECK(hasTrack(a.ctx(), "Two"));
  CHECK(a.shown == &a.app->front().tree());
  CHECK(a.shown != treeOne);
  CHECK(std::string(SDL_GetWindowTitle(a.window)).find("Two") != std::string::npos);
  std::vector<views::ProjectTabs::Tab> tabs = a.app->tabs();
  CHECK(tabs[0].name == "One");
  CHECK(tabs[0].changed);
  CHECK_FALSE(tabs[0].shown);
  CHECK(tabs[1].shown);
  // Ctrl+Tab, Ctrl+Shift+Tab, round the end; the project behind keeps its document and its undo steps.
  CHECK(a.press(key::kTab, mod::kCtrl) != ui::KeyResult::Unhandled);
  CHECK(a.ctx().projectName() == "One");
  CHECK(a.shown == treeOne);
  CHECK(a.ctx().store().canUndo());
  a.press(key::kTab, static_cast<ui::Mods>(mod::kCtrl | mod::kShift));
  CHECK(a.ctx().projectName() == "Two");
  CHECK_FALSE(a.ctx().store().canUndo());
  a.press(key::kTab, mod::kCtrl);
  CHECK(a.ctx().projectName() == "One");
  // ... also from a text field (the browser's search).
  a.press('f', mod::kCtrl);
  REQUIRE(a.shown->focus() != nullptr);
  REQUIRE(a.shown->focus()->acceptsTextInput());
  a.press(key::kTab, mod::kCtrl);
  CHECK(a.ctx().projectName() == "Two");
  // One folder, one tab: opening it again (written another way) shows it; Save As into it is refused.
  std::string again = one;
  for (char& c : again) c = c == '/' ? '\\' : static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  a.app->openTab(again + "\\");
  a.pump();
  CHECK(a.app->tabCount() == 2);
  CHECK(a.ctx().projectName() == "One");
  CHECK_FALSE(a.ctx().saveProjectAs(two).ok());
  CHECK(a.ctx().status().find("another tab") != std::string::npos);
  CHECK(a.ctx().projectDir() == one);
  // Every open project is a place of the browser, the same list in both.
  const auto places = a.ctx().library().places();
  CHECK(std::count_if(places.begin(), places.end(), [](const auto& p) { return p.kind == library::PlaceKind::Project; }) == 2);
  a.app->stepTab(1);
  a.pump();
  CHECK(a.ctx().library().places() == places);
  // New: an untitled one, also from an untouched untitled one.
  a.press('n', mod::kCtrl);
  REQUIRE(a.app->tabCount() == 3);
  CHECK(a.ctx().projectDir().empty());
  a.press('n', mod::kCtrl);
  CHECK(a.app->tabCount() == 4);
  // What does not open leaves everything as it is, and says why.
  a.change(a.ctx());
  a.app->openTab(utf8(a.home / "nothing here"));
  a.pump();
  CHECK(a.app->tabCount() == 4);
  CHECK(a.ctx().status().find("Could not open") != std::string::npos);
  a.app->importTab(utf8(a.home / "nothing.als"));
  a.pump();
  CHECK(a.app->tabCount() == 4);
  CHECK(a.ctx().status().find("Import Ableton Set") != std::string::npos);
  CHECK(a.ctx().dirty());

  // Closing: a changed project is asked about; Cancel keeps it; the neighbour is shown.
  const uint32_t last = a.app->front().id();
  a.press(key::kF1 + 3, mod::kCtrl);  // Ctrl+F4
  CHECK(a.app->tabCount() == 4);
  CHECK(a.dialogs.asked.size() == 1);
  a.dialogs.choice["Untitled"] = views::SaveChoice::Discard;
  a.press(key::kF1 + 3, mod::kCtrl);
  CHECK(a.app->tabCount() == 3);
  CHECK(a.app->indexOf(last) == ShellApp::kNone);
  a.press(key::kF1 + 3, mod::kCtrl);  // (untouched: nothing asked)
  CHECK(a.app->tabCount() == 2);
  CHECK(a.dialogs.asked.size() == 2);
  // A changed one behind the shown one is brought to the front for the question.
  a.app->showTab(a.app->tabs()[1].id);
  a.pump();
  REQUIRE(a.ctx().projectName() == "Two");
  a.dialogs.onAsk = [&] { CHECK(a.ctx().projectName() == "One"); };
  a.dialogs.choice["One"] = views::SaveChoice::Save;
  a.app->closeTab(a.app->tabs()[0].id);
  a.pump();
  CHECK(a.app->tabCount() == 1);
  CHECK(a.ctx().projectName() == "Two");
  a.dialogs.onAsk = {};
  // The last one leaves a new untitled project; closing that does nothing.
  a.press(key::kF1 + 3, mod::kCtrl);
  REQUIRE(a.app->tabCount() == 1);
  CHECK(a.ctx().projectDir().empty());
  CHECK(a.ctx().untouched());
  const uint32_t id = a.app->front().id();
  a.press(key::kF1 + 3, mod::kCtrl);
  CHECK(a.app->front().id() == id);
  // (its save is on disk)
  a.app->openTab(one);
  a.pump();
  CHECK(a.ctx().doc()->loop.end == 6 * kTicksPerWhole);
}

TEST_CASE("TB.5 tabs: quitting asks about every changed project; a Cancel at the last one has thrown nothing away") {
  App a;
  const std::string one = a.saved("One");
  // Two untitled projects with a take each, and a titled one, all changed.
  std::vector<std::string> takes;
  auto withTake = [&](views::ViewContext& c, int bars) {
    REQUIRE(c.projectDir().empty());
    const fs::path dir(std::u8string(c.unsavedRecordingDir().begin(), c.unsavedRecordingDir().end()));
    REQUIRE_FALSE(dir.empty());
    fs::create_directories(dir);
    std::ofstream(dir / "take.wav", std::ios::binary) << "RIFF";
    takes.push_back(utf8(dir / "take.wav"));
    a.change(c, bars);
  };
  withTake(a.ctx(), 5);
  a.app->newTab();
  a.pump();
  withTake(a.ctx(), 7);
  a.app->openTab(one);
  a.pump();
  a.change(a.ctx());
  REQUIRE(a.app->tabCount() == 3);
  REQUIRE(takes[0] != takes[1]);
  const auto takesThere = [&] { return static_cast<int>(fs::exists(takes[0])) + static_cast<int>(fs::exists(takes[1])); };

  // "Don't Save" to the first two, Cancel at the third.
  int n = 0;
  a.dialogs.choice["One"] = views::SaveChoice::Discard;
  a.dialogs.choice["Untitled"] = views::SaveChoice::Discard;
  a.dialogs.onAsk = [&] {
    if (++n == 3) a.dialogs.choice["Untitled"] = views::SaveChoice::Cancel;
  };
  CHECK_FALSE(a.askQuit());
  CHECK(a.dialogs.asked.size() == 3);
  CHECK(a.dialogs.asked[0] == "One");  // (the one shown first)
  CHECK(a.app->tabCount() == 3);
  CHECK(takesThere() == 2);
  for (size_t i = 0; i < 3; ++i) CHECK(a.tab(i).context().dirty());

  // Again: all are asked again (the first answers were that quit's). "Save" to the last, through its Save As dialog,
  // which starts the quit again: the two others are not asked a second time.
  a.app->activate(2);
  a.dialogs.asked.clear();
  n = 0;
  a.dialogs.choice["Untitled"] = views::SaveChoice::Discard;
  a.dialogs.savePath = utf8(a.home / "projects" / "Kept");
  a.dialogs.onAsk = [&] {
    if (++n == 3) a.dialogs.choice["Untitled"] = views::SaveChoice::Save;
  };
  CHECK(a.askQuit());
  CHECK(a.dialogs.asked == std::vector<std::string>{"One", "Untitled", "Untitled"});
  CHECK(fs::exists(a.home / "projects" / "Kept" / "project.pqd"));
  CHECK(takesThere() == 0);  // the discarded project's take went, the other's moved into its folder
  CHECK(fs::exists(a.home / "projects" / "Kept" / "samples" / "recorded" / "take.wav"));
}

TEST_CASE("TB.5 tabs: what a closed project's services posted does not run; what an open one's did runs behind another tab") {
  App a;
  a.change(a.ctx());
  a.app->newTab();
  a.pump();
  int first = 0, second = 0;
  const auto postFirst = a.tab(0).context().uiPoster(), postSecond = a.ctx().uiPoster();
  postFirst([&] { ++first; });
  postSecond([&] { ++second; });
  a.pump();
  CHECK(first == 1);
  CHECK(second == 1);
  const uint32_t id = a.app->front().id();
  postSecond([&] { ++second; });
  a.app->closeNow(id);
  REQUIRE(a.app->indexOf(id) == ShellApp::kNone);
  postSecond([&] { ++second; });
  postFirst([&] { ++first; });
  a.pump();
  CHECK(second == 1);
  CHECK(first == 2);
  // Closed the moment it was left: the audio thread may still be fading its engine out (it was freed under it once).
  for (int i = 0; i < 12; ++i) {
    a.app->openNow({});
    a.app->closeNow(a.app->front().id());
  }
  CHECK(a.app->tabCount() == 1);
}

TEST_CASE("TB.9 tabs: blocks copied in one tab are pasted in another, also after the first was closed") {
  App a;
  const std::string one = a.saved("One");
  a.app->openTab(one);
  a.pump();
  const doc::Track* t = nullptr;
  doc::forEachTrack(*a.ctx().doc(), [&](const doc::Track& x, const doc::Track*) { if (x.name == "One") t = &x; });
  REQUIRE(t != nullptr);
  auto add = doc::ops::addDevice(*a.ctx().doc(), a.ctx().store().ids(), t->id, std::string(doc::kValueDevice), doc::DeviceKind::AudioEffect, doc::ops::kOffPath);
  REQUIRE(add.ok());
  REQUIRE(a.ctx().store().dispatch(add->command).ok());
  auto set = doc::ops::copyDevices(*a.ctx().doc(), add->devices);
  REQUIRE(set.ok());
  a.ctx().setBlockClipboard(std::move(*set));
  a.app->newTab();
  a.pump();
  REQUIRE(a.app->tabCount() == 2);
  a.dialogs.choice["One"] = views::SaveChoice::Discard;
  a.app->closeTab(a.app->tabs()[0].id);
  a.pump();
  REQUIRE(a.app->tabCount() == 1);
  views::ViewContext& c = a.ctx();
  CHECK_FALSE(c.blockClipboardHere());
  auto keys = doc::ops::createTrack(*c.doc(), c.store().ids(), doc::TrackKind::Midi);
  REQUIRE(keys.ok());
  REQUIRE(c.store().dispatch(keys->command).ok());
  const doc::TrackId into = keys->tracks.at(0);
  const size_t before = doc::findTrackPtr(*c.doc(), into)->devices.size();
  auto e = c.pasteBlockClipboard([&](const doc::Project& p, const doc::DeviceSet& s) { return doc::ops::pasteBlocks(p, c.store().ids(), into, s.blocks, {}); });
  REQUIRE(e.ok());
  REQUIRE(c.store().dispatch(e->command).ok());
  CHECK(doc::findTrackPtr(*c.doc(), into)->devices.size() == before + 1);
}

TEST_CASE("TB.7 tabs: after a crash with several projects open Recover All opens each in its own tab, changed") {
  App a({}, [](App& x) {
    crashed(x, 0, "One", x.saved("One"));
    crashed(x, 1, "Untitled", "");
    crashed(x, 2, "Two", x.saved("Two"));
  });
  views::RecoverRecordingsPopover* p = offer(a);
  REQUIRE(p != nullptr);
  CHECK(p->remaining() == 3);
  p->recoverAll();
  a.pump();
  REQUIRE(a.app->tabCount() == 3);  // the empty project gave its place
  for (size_t i = 0; i < 3; ++i) {
    ProjectTab* t = a.app->tabById(a.app->tabs()[i].id);
    REQUIRE(t != nullptr);
    REQUIRE(t->link() != nullptr);
    CHECK(t->link()->parked() == (i != 0));  // those never shown too
    CHECK(t->context().staleRecordings().empty());  // each is one tab's until it is saved
  }
  const auto tabs = a.app->tabs();
  const char* names[3] = {"One", "Untitled", "Two"};
  for (size_t i = 0; i < 3; ++i) {
    CHECK(tabs[i].name == names[i]);
    CHECK(tabs[i].changed);
    CHECK(tabs[i].dir.empty() == (i == 1));
    CHECK(hasTrack(a.tab(i).context(), std::string(names[i]) + " edit"));
    CHECK(a.tab(i).context().heldRecovery() != 0);  // kept on disk until this run holds it
  }
  CHECK(tabs[0].shown);
  CHECK(offer(a) == nullptr);
  CHECK(a.dialogs.asked.empty());
  // Saved: what the crashed run left of it goes, the others' stays.
  REQUIRE(a.ctx().saveProject().ok());
  const fs::path unsaved = a.home / "local" / "pqdaw" / "Unsaved";
  CHECK_FALSE(fs::exists(unsaved / "1-1000"));
  CHECK(fs::exists(unsaved / "1-1001" / "autosave" / "project.pqd"));
  CHECK(fs::exists(unsaved / "1-1002" / "autosave" / "project.pqd"));
}

TEST_CASE("TB.7 tabs: Recover one by one; a project that is open and changed is asked about; two crashes of one project") {
  std::string one;
  App a({}, [&](App& x) {
    one = x.saved("One");
    crashed(x, 0, "Untitled", "");
    crashed(x, 1, "One", one);
    crashed(x, 2, "One", one);
  });
  a.change(a.ctx());  // not empty any more: it keeps its tab
  views::RecoverRecordingsPopover* p = offer(a);
  REQUIRE(p != nullptr);
  p->recover();
  a.pump();
  REQUIRE(a.app->tabCount() == 2);
  CHECK(hasTrack(a.ctx(), "Untitled edit"));
  CHECK(a.dialogs.asked.empty());
  // The rest is offered in the tab shown now.
  a.app->openTab(one);
  a.pump();
  a.change(a.ctx());
  a.app->showTab(a.app->tabs()[1].id);
  a.pump();
  p = offer(a);
  REQUIRE(p != nullptr);
  CHECK(p->remaining() == 2);
  p->recover();  // Cancel
  a.pump();
  CHECK(a.app->tabCount() == 3);
  CHECK(a.app->tabs()[2].shown);
  CHECK(a.dialogs.asked == std::vector<std::string>{"One"});
  CHECK_FALSE(hasTrack(a.ctx(), "One edit"));
  p = offer(a);
  REQUIRE(p != nullptr);
  CHECK(p->remaining() == 2);
  a.dialogs.choice["One"] = views::SaveChoice::Discard;
  p->recoverAll();
  a.pump();
  CHECK(a.app->tabCount() == 3);
  CHECK(hasTrack(a.ctx(), "One edit"));
  CHECK(a.dialogs.asked.size() == 2);  // the second crash's does not go over the first one's
  p = offer(a);
  REQUIRE(p != nullptr);
  CHECK(p->remaining() == 1);
  p->later();
  CHECK(offer(a) == nullptr);
}

TEST_CASE("VS.19 tabs: who is listened to in one project is so in no other, and still is when its tab is shown again") {
  App a;
  const std::string one = a.saved("One"), two = a.saved("Two");
  a.app->openTab(one);
  a.pump();
  a.app->openTab(two);
  a.pump();
  REQUIRE(a.app->tabCount() == 2);
  const auto only = [](const views::ViewContext& c) {
    doc::TrackId id;
    doc::forEachTrack(*c.doc(), [&](const doc::Track& t, const doc::Track*) { if (t.kind == doc::TrackKind::Midi) id = t.id; });
    REQUIRE(id.valid());
    return id;
  };
  a.app->activate(0);
  a.pump();
  views::ViewContext& c = a.ctx();
  REQUIRE(c.projectName() == "One");
  const std::vector<doc::TrackId> to{only(c)};
  c.listen(to);
  REQUIRE(c.listening() != nullptr);
  a.press(key::kTab, mod::kCtrl);
  views::ViewContext& d = a.ctx();
  REQUIRE(d.projectName() == "Two");
  CHECK(d.listening() == nullptr);
  CHECK_FALSE(d.soloHeard(*doc::findTrackPtr(*d.doc(), only(d))));
  REQUIRE(a.app->front().link() != nullptr);
  CHECK(a.app->front().link()->listening() == nullptr);
  // The user's own solo there is an edit of that project, and of no other.
  REQUIRE(d.store().dispatch(doc::SetTrackSolo{only(d), true}).ok());
  a.press(key::kTab, mod::kCtrl);
  REQUIRE(&a.ctx() == &c);
  REQUIRE(c.listening() != nullptr);
  CHECK(*c.listening() == to);
  REQUIRE(a.app->front().link()->listening() != nullptr);
  CHECK(*a.app->front().link()->listening() == to);
  CHECK_FALSE(doc::findTrackPtr(*c.doc(), to[0])->mixer.solo);
  CHECK_FALSE(c.dirty());
  c.listen(std::nullopt);
  CHECK_FALSE(c.soloHeard(*doc::findTrackPtr(*c.doc(), to[0])));
  a.press(key::kTab, mod::kCtrl);
  CHECK(d.soloHeard(*doc::findTrackPtr(*d.doc(), only(d))));
}

// VS.26: the playhead a view is shown runs on between the engine's reports by the host's clock.
TEST_CASE("VS.26 tabs: the shown playhead of a project that is left stands where it stopped, and starts anew from there") {
  App a;
  const std::string one = a.saved("One"), two = a.saved("Two");
  a.app->openTab(one);
  a.pump();
  a.app->openTab(two);
  a.pump();
  REQUIRE(a.app->tabCount() == 2);
  a.app->activate(0);
  a.pump();
  views::ViewContext& c = a.ctx();
  ProjectLink& left = *a.app->front().link();
  // The rig's device: it plays the engine of the tab that is shown, in real time, and its time goes on over the switches.
  const auto now = [] { return static_cast<double>(engine::qpcNow100ns()) * 1e-7; };
  const auto wait = [&](double seconds) {
    for (const double end = now() + seconds; now() < end;) SDL_DelayNS(500'000);
  };
  const auto seconds = [&](Ticks t) { return c.doc()->timeline->tempoMap.ticksToSeconds(t); };
  REQUIRE(left.waitSettled(20.0));
  wait(0.2);
  c.play();
  wait(0.6);
  views::PlayheadSnapshot s = left.shownPlayhead();
  CHECK(s.playing);
  CHECK(seconds(s.tick) > 0.3);

  a.press(key::kTab, mod::kCtrl);  // it plays when its tab is left: that stops it
  ProjectLink& other = *a.app->front().link();
  REQUIRE(&other != &left);
  REQUIRE(left.waitSettled(20.0));
  const views::PlayheadSnapshot rests = left.shownPlayhead();
  CHECK_FALSE(rests.playing);
  CHECK(rests.tick == left.playhead().tick);
  REQUIRE(other.waitSettled(20.0));
  a.ctx().play();
  wait(0.6);
  CHECK(other.shownPlayhead().playing);
  CHECK(other.shownPlayhead().tick > 0);
  s = left.shownPlayhead();
  CHECK(s == rests);  // (`sequence` too: nothing is drawn anew for it)

  a.press(key::kTab, mod::kCtrl);
  REQUIRE(a.app->front().link() == &left);
  s = left.shownPlayhead();
  CHECK_FALSE(s.playing);
  CHECK(s.tick == rests.tick);
  REQUIRE(left.waitSettled(20.0));
  wait(0.2);
  const double from = now();
  c.continuePlayback();
  Ticks was = rests.tick;
  for (int i = 0; i < 60; ++i) {
    wait(0.01);
    s = left.shownPlayhead();
    CHECK(s.tick >= was);
    CHECK(seconds(s.tick) - seconds(rests.tick) < now() - from + 0.02);  // (not on with the time it was away)
    was = s.tick;
  }
  CHECK(seconds(s.tick) - seconds(rests.tick) > 0.3);
}

TEST_CASE("TB.7 tabs: an edit just before a switch is autosaved too") {
  App a;
  a.change(a.ctx());
  views::ViewContext& c = a.ctx();
  Autosaver* autosave = a.app->front().autosave();
  REQUIRE(autosave != nullptr);
  a.press('n', mod::kCtrl);
  REQUIRE(a.app->tabCount() == 2);
  REQUIRE(&a.ctx() != &c);
  a.app->onFramePresented();  // of the other tab
  SDL_Delay(60);
  // The policy has counted from that frame, not from now.
  CHECK(autosave->tick(c, static_cast<double>(SDL_GetTicksNS()) * 1e-9) < AutosavePolicy{}.quietSeconds - 0.03);
}

TEST_CASE("TB.7 tabs: Autosave switched on is on for the projects behind too; a switch closes Preferences and stops the test tone") {
  App a;
  views::ViewPrefs p = a.ctx().viewPrefs();
  p.autosave = false;
  a.ctx().setViewPrefs(p);
  a.change(a.ctx());
  views::ViewContext& behind = a.ctx();
  a.press('n', mod::kCtrl);
  REQUIRE(&a.ctx() != &behind);
  views::AudioPrefsPort* port = a.ctx().audioPrefs();
  REQUIRE(port != nullptr);
  REQUIRE(views::openPreferences(a.app->front().shell().overlay(), *port, &a.ctx()) != nullptr);
  p.autosave = true;
  a.ctx().setViewPrefs(p);
  a.app->onFramePresented();
  CHECK(behind.viewPrefs().autosave);
  ui::OverlayLayer& layer = a.app->front().shell().overlay();
  port->setTestTone(true, -40.0f, 440.0f);
  CHECK(port->testTone());
  a.app->stepTab(1);
  a.pump();
  REQUIRE(&a.ctx() == &behind);
  CHECK(views::openPreferencesWindow(layer) == nullptr);
  CHECK_FALSE(port->testTone());
}

TEST_CASE("TB.6 tabs: projects dropped on the window open in tabs; a click on the strip switches") {
  App a;
  const std::string one = a.saved("One"), two = a.saved("Two");
  a.change(a.ctx());
  auto drag = [&](OsDragEvent::Type type, std::vector<std::string> paths) {
    OsDragEvent e;
    e.type = type;
    e.paths = std::move(paths);
    e.x = 640.0f, e.y = 400.0f;  // over the arrangement
    const ui::DropEffect r = a.app->onOsDrag(e);
    a.pump();
    return r;
  };
  drag(OsDragEvent::Type::Enter, {one, two + "/project.pqd"});
  CHECK(drag(OsDragEvent::Type::Over, {}) == ui::DropEffect::Copy);
  drag(OsDragEvent::Type::Drop, {one, two + "/project.pqd"});
  REQUIRE(a.app->tabCount() == 3);
  CHECK(a.ctx().projectName() == "Two");
  CHECK(a.app->tabs()[1].name == "One");
  // A folder that is no project: nothing opens.
  drag(OsDragEvent::Type::Enter, {utf8(a.home / "projects")});
  drag(OsDragEvent::Type::Over, {});
  drag(OsDragEvent::Type::Drop, {utf8(a.home / "projects")});
  CHECK(a.app->tabCount() == 3);
  // The strip of the project shown.
  a.shown->layoutNow();
  ui::Widget* strip = a.shown->find("main/menu-bar/project-tabs");
  REQUIRE(strip != nullptr);
  ui::InputEvent in;
  in.kind = ui::InputKind::Pointer;
  in.pointer.pos = {static_cast<float>(strip->rect().x) + 10.0f, static_cast<float>(strip->rect().y) + 8.0f};
  in.pointer.type = ui::PointerType::Move;
  (void)a.shown->dispatch(in);
  in.pointer.type = ui::PointerType::Down;
  in.pointer.button = ui::PointerButton::Left;
  in.pointer.clickCount = 1;
  (void)a.shown->dispatch(in);
  a.pump();
  CHECK(a.app->tabs()[0].shown);
  CHECK(a.ctx().dirty());
}

TEST_CASE("TB.5 tabs: preferences, tags and folders are the user's, not a project's") {
  App a;
  a.change(a.ctx());
  a.app->newTab();
  a.pump();
  views::ViewPrefs p = a.ctx().viewPrefs();
  const std::string theme = p.theme;
  p.theme = theme == "night-etch" ? "cream-board" : "night-etch";
  p.recordOffsetMs = 12.5f;
  a.ctx().setViewPrefs(p);
  CHECK(a.themes == 1);
  fs::create_directories(a.home / "samples");
  REQUIRE(a.ctx().library().addPlace(utf8(a.home / "samples")));
  const auto folders = a.ctx().library().folders();
  library::TagStore* const tags = &a.ctx().library().tags();
  a.app->stepTab(1);
  a.pump();
  CHECK(a.ctx().viewPrefs() == p);
  CHECK(a.themes == 1);  // (applied already)
  CHECK(a.ctx().library().folders() == folders);
  CHECK(&a.ctx().library().tags() == tags);
  p.theme = theme;
  a.ctx().setViewPrefs(p);
  CHECK(a.themes == 2);
  a.app->newTab();
  a.pump();
  CHECK(a.ctx().viewPrefs() == p);
  a.app.reset();  // the saver writes what is left
  CHECK(loadViewPrefs(userSettingsPath()).recordOffsetMs == 12.5f);
  CHECK(loadViewPrefs(userSettingsPath()).theme == theme);
  a.app = nullptr;
}

TEST_CASE("TB.5 tabs: closing or quitting cancels a running export only after a yes") {
  App a;
  views::ExportJob job;
  job.snapshot = a.ctx().doc();
  job.to = 4000 * kTicksPerWhole;  // far longer than the test runs
  job.folder = utf8(a.home / "export");
  job.baseName = "Long";
  fs::create_directories(a.home / "export");
  REQUIRE(a.ctx().exportPort()->start(job));
  REQUIRE(a.app->front().working() != nullptr);
  const uint32_t id = a.app->front().id();
  // It goes on behind another project.
  a.app->newTab();
  a.pump();
  REQUIRE(a.app->tabCount() == 2);  // (an exporting project is not an empty page to replace)
  a.dialogs.yes = false;
  a.app->closeNow(id);
  CHECK(a.dialogs.questions.size() == 1);
  REQUIRE(a.app->indexOf(id) != ShellApp::kNone);
  CHECK(a.app->front().id() == id);  // shown for the question
  CHECK(a.app->front().working() != nullptr);
  CHECK_FALSE(a.askQuit());
  CHECK(a.dialogs.questions.size() == 2);
  CHECK(a.app->front().working() != nullptr);
  a.dialogs.yes = true;
  a.app->closeNow(id);
  CHECK(a.app->indexOf(id) == ShellApp::kNone);
  CHECK(fs::is_empty(a.home / "export"));
}

namespace {

views::RenderEditJob bounceOfSong(const views::ViewContext& c) {
  views::RenderEditJob job;
  job.kind = views::RenderEditJob::Kind::Bounce;
  doc::forEachTrack(*c.doc(), [&](const doc::Track& t, const doc::Track*) {
    if (t.name == "Song") job.tracks = {t.id};
  });
  job.range = true;
  job.to = kPpq;
  return job;
}

// "Song" in front, a drag open in it, and a Bounce of its track rendered: it waits for the drag's end.
void bounceDuringDrag(App& a) {
  a.app->openNow(a.saved("Song"));
  a.pump();
  views::ViewContext& c = a.ctx();
  REQUIRE(hasTrack(c, "Song"));
  REQUIRE(c.renderEditPort()->start(bounceOfSong(c)));
  REQUIRE(c.store().beginGesture("Drag").ok());
  for (int k = 0; k < 20000 && c.status().find("rendered") == std::string::npos; ++k) {
    a.pump();
    SDL_Delay(1);
  }
  REQUIRE_MESSAGE(c.status().find("rendered") != std::string::npos, c.status());
  CHECK_FALSE(hasTrack(c, "Song Bounce"));
}

}  // namespace

// BR25: what comes from the background during a drag waits for its end (ViewContext::applyFromBackground). Closing ends the
// drag, so what waited goes in before anything is asked, as a recorded take does: it is not "still rendering", and the question
// to save is about it.
TEST_CASE("BR25 tabs: closing or quitting during a drag takes the Bounce that waited for it into the project") {
  App a;
  bounceDuringDrag(a);
  const uint32_t id = a.app->front().id();
  SUBCASE("closed") { a.app->closeNow(id); }
  SUBCASE("quit") { CHECK_FALSE(a.askQuit()); }
  CHECK(a.dialogs.questions.empty());
  CHECK(a.dialogs.asked == std::vector<std::string>{"Song"});  // changed: Cancel
  REQUIRE(a.app->indexOf(id) != ShellApp::kNone);
  CHECK(hasTrack(a.ctx(), "Song Bounce"));
  CHECK(a.app->front().working() == nullptr);
  REQUIRE(a.ctx().store().undo());
  CHECK_FALSE(hasTrack(a.ctx(), "Song Bounce"));
}

// The post of a finished render may not have run yet: the question about another project blocks the event queue.
TEST_CASE("BR25 tabs: a Bounce that is done is taken in by closing and quitting, also before anybody has looked at it") {
  App a;
  a.app->openNow(a.saved("Song"));
  a.pump();
  views::ViewContext& c = a.ctx();
  auto* service = dynamic_cast<RenderEditService*>(c.renderEditPort());
  REQUIRE(service != nullptr);
  REQUIRE(service->start(bounceOfSong(c)));
  REQUIRE(service->waitIdle());  // (nothing is pumped here)
  REQUIRE(service->busy());
  REQUIRE_FALSE(hasTrack(c, "Song Bounce"));
  const uint32_t id = a.app->front().id();
  SUBCASE("closed") { a.app->closeNow(id); }
  SUBCASE("quit") {
    SDL_Event e{};
    e.type = SDL_EVENT_QUIT;
    e.common.timestamp = SDL_GetTicksNS();
    CHECK(a.app->handleEvent(e, false));  // Cancel: it stays
  }
  CHECK(a.dialogs.questions.empty());
  CHECK(a.dialogs.asked == std::vector<std::string>{"Song"});
  REQUIRE(a.app->indexOf(id) != ShellApp::kNone);
  CHECK(hasTrack(a.ctx(), "Song Bounce"));
}

TEST_CASE("BR25 tabs: another project put in front ends the drag; the Bounce that waited goes into its own, which stays behind") {
  App a;
  bounceDuringDrag(a);
  views::ViewContext& c = a.ctx();
  a.app->openTab(a.saved("Other"));
  a.pump();
  REQUIRE(&a.ctx() != &c);
  CHECK_FALSE(c.store().inGesture());
  a.pump();
  CHECK(hasTrack(c, "Song Bounce"));
  CHECK_FALSE(hasTrack(a.ctx(), "Song Bounce"));
  CHECK(c.dirty());
  CHECK_FALSE(a.ctx().dirty());
}

TEST_CASE("app-8 tabs: an unchanged untitled project with a take in its folder is asked about, once; its take goes to the Recycle Bin") {
  App a;
  const auto put = [&](const char* name) {
    const std::string& d = a.ctx().unsavedRecordingDir();
    const fs::path dir(std::u8string(d.begin(), d.end()));
    fs::create_directories((dir / name).parent_path());
    std::ofstream(dir / name) << "take";
    return dir / name;
  };
  const fs::path cache = put("cache/c.wav");
  a.press(key::kF1 + 3, mod::kCtrl);  // Ctrl+F4 on the one empty project: a cache asks nothing
  CHECK(a.dialogs.asked.empty());
  const fs::path take = put("take.wav");
  REQUIRE_FALSE(a.ctx().dirty());
  const std::string song = a.saved("Song");
  a.app->openTab(song);  // it does not take its place
  a.pump();
  REQUIRE(a.app->tabCount() == 2);
  CHECK(fs::exists(take));
  CHECK_FALSE(a.askQuit());  // Cancel
  CHECK(a.dialogs.takes == std::vector<size_t>{1});
  CHECK(fs::exists(take));
  CHECK(a.bin->calls == 0);
  SUBCASE("closing the tab") {
    a.dialogs.choice["Untitled"] = views::SaveChoice::Discard;
    a.app->closeTab(a.app->tabs()[0].id);
    a.pump();
    CHECK(a.app->tabCount() == 1);
    CHECK(a.dialogs.takes.size() == 2);
    CHECK(a.bin.named("take.wav") == 1);
    CHECK_FALSE(fs::exists(take));
    CHECK_FALSE(fs::exists(cache));
    CHECK(a.askQuit());
    CHECK(a.dialogs.takes.size() == 2);
  }
  SUBCASE("quitting, with a bin that refuses") {
    a.bin->refuse = true;
    a.dialogs.choice["Untitled"] = views::SaveChoice::Discard;
    CHECK(a.askQuit());
    CHECK(a.dialogs.takes.size() == 2);
    CHECK(fs::exists(take));
    REQUIRE(a.dialogs.told.size() == 1);
    CHECK(a.dialogs.told[0].find("the Recycle Bin is turned off") != std::string::npos);
  }
  SUBCASE("saved: the take is the project's, nothing is asked again") {
    a.dialogs.choice["Untitled"] = views::SaveChoice::Save;
    a.dialogs.savePath = utf8(a.home / "Kept");
    a.app->closeTab(a.app->tabs()[0].id);
    a.pump();
    CHECK(a.app->tabCount() == 1);
    CHECK(a.dialogs.takes.size() == 2);
    CHECK(fs::exists(a.home / "Kept" / "samples" / "recorded" / "take.wav"));
    CHECK(a.bin.named("take.wav") == 0);
  }
}

TEST_CASE("BR26 tabs: a report of an untitled song keeps its recordings when the song is closed without saving, and opens with them") {
  App a;
  views::ViewContext& c = a.ctx();
  const fs::path folder(std::u8string(c.unsavedRecordingDir().begin(), c.unsavedRecordingDir().end()));
  fs::create_directories(folder);
  const auto recorded = [&](const std::string& name) {
    auto t = doc::ops::createTrack(*c.doc(), c.store().ids(), doc::TrackKind::Audio, {}, name);
    REQUIRE(t.ok());
    REQUIRE(c.store().dispatch(t->command).ok());
    const fs::path file = folder / (name + ".wav");
    std::ofstream(file, std::ios::binary) << "RIFF " << name;
    doc::SampleRef s;
    s.id = c.store().ids().sample();
    s.path = utf8(file);
    s.size = fs::file_size(file);
    s.frames = 48000;
    s.displayName = name;
    REQUIRE(c.store().dispatch(doc::AddSample{s}).ok());
    const doc::ops::NewAudioClip nc{t->tracks.at(0), 0, s.id, {}};
    auto clip = doc::ops::addAudioClips(*c.doc(), c.store().ids(), {}, std::span<const doc::ops::NewAudioClip>(&nc, 1));
    REQUIRE(clip.ok());
    REQUIRE(c.store().dispatch(clip->command).ok());
    return t->tracks.at(0);
  };
  const doc::TrackId vox = recorded("Vox");
  (void)recorded("Bass");
  c.setSelectedTracks({vox});
  a.pump();

  BugReporter* bug = a.app->bugReporter();
  REQUIRE(bug != nullptr);
  const auto report = [&](bool only) {
    ui::Image shot;
    shot.width = shot.height = 8;
    shot.rgba.assign(8 * 8 * 4, 128);
    bug->onKey(false, std::move(shot), {});
    REQUIRE(bug->panel() != nullptr);
    CHECK(bug->draft().attachProject);
    CHECK(bug->draft().project.recordings.size() == 2);
    CHECK(bug->draft().tracks.recordings.size() == 1);
    CHECK(bug->draft().tracksLabel == "\xE2\x80\x9CVox\xE2\x80\x9D");
    CHECK_FALSE(bug->draft().onlyTracks);
    bug->draft().onlyTracks = only;
    bug->submit();
    bug->waitForWrite();
    a.pump();
    REQUIRE(bug->lastError().empty());
    return bug->lastWritten();
  };
  const std::string whole = report(false), one = report(true);
  REQUIRE(whole != one);
  CHECK(c.status().find("1 recording, ") != std::string::npos);

  a.dialogs.choice["Untitled"] = views::SaveChoice::Discard;
  a.press(key::kF1 + 3, mod::kCtrl);  // Ctrl+F4, "Don't Save"
  REQUIRE(a.dialogs.asked.size() == 1);
  CHECK_FALSE(fs::exists(folder / "Vox.wav"));

  const auto opened = [&](const std::string& dir) {
    a.app->openTab(dir);
    a.pump();
    REQUIRE(a.ctx().projectDir() == dir);
    CHECK(a.ctx().missingSamples().empty());
    return doc::samplesOf(*a.ctx().doc()).size();
  };
  CHECK(opened(whole) == 2);
  CHECK(hasTrack(a.ctx(), "Bass"));
  CHECK(opened(one) == 1);
  CHECK(hasTrack(a.ctx(), "Vox"));
  CHECK_FALSE(hasTrack(a.ctx(), "Bass"));
}

TEST_CASE("app-8 tabs: when the bin refuses the takes the autosave stays with them") {
  App a;
  a.app->newTab();
  a.pump();
  a.change(a.ctx());
  const std::string& d = a.ctx().unsavedRecordingDir();
  const fs::path folder(std::u8string(d.begin(), d.end()));
  fs::create_directories(folder);
  std::ofstream(folder / "take.wav") << "take";
  a.bin->refuse = true;
  a.dialogs.choice["Untitled"] = views::SaveChoice::Discard;
  const uint32_t id = a.app->front().id();
  a.app->closeTab(id);
  a.pump();
  REQUIRE(a.app->indexOf(id) == ShellApp::kNone);
  CHECK(a.bin->calls == 1);  // the takes; the autosave was not tried
  CHECK(fs::exists(folder / "take.wav"));
  CHECK(doc::loadProject(utf8(folder.parent_path() / "autosave")).ok());
  REQUIRE(a.dialogs.told.size() == 1);
  CHECK(a.dialogs.told[0].find("what is not in the Recycle Bin is still there") != std::string::npos);
}

TEST_CASE("app-8 tabs: Don't Save of a changed untitled project puts it, as it was at the end, into the Recycle Bin") {
  App a;
  a.app->newTab();
  a.pump();
  a.change(a.ctx());
  a.dialogs.choice["Untitled"] = views::SaveChoice::Discard;
  const uint32_t id = a.app->front().id();
  a.app->closeTab(id);
  a.pump();
  CHECK(a.app->indexOf(id) == ShellApp::kNone);
  REQUIRE(a.bin.named("autosave") == 1);
  CHECK(doc::loadProject(utf8(a.bin->now.back())).ok());
}

// Audit 12-24 app-3: a clean project closed at once: the window stood still until the copy had ended, and its save was dropped.
TEST_CASE("app-3 tabs: closing or quitting cancels a running Collect All and Save only after a yes") {
  std::atomic<bool> go{false};  // before App: its end joins the worker that reads it
  App a;
  const std::string song = a.saved("Song");
  const fs::path file = a.home / "ext" / "hit.wav";
  fs::create_directories(file.parent_path());
  std::ofstream(file, std::ios::binary) << std::string(100000, 'x');
  a.app->openNow(song);
  a.pump();
  views::ViewContext& c = a.ctx();
  REQUIRE(c.projectDir() == song);
  const doc::Snapshot p = c.doc();
  auto t = doc::ops::createTrack(*p, c.store().ids(), doc::TrackKind::Audio);
  REQUIRE(t.ok());
  REQUIRE(c.store().dispatch(t->command).ok());
  const auto known = doc::fileIdentity(utf8(file));
  REQUIRE(known.ok());
  doc::SampleRef r;
  r.id = c.store().ids().sample();
  r.path = utf8(file);
  r.size = known->size;
  r.contentHash = known->hash;
  r.frames = 48000;
  r.rate = 48000.0;
  r.channels = 2;
  r.displayName = "hit";
  const doc::ops::NewAudioClip clip{t->tracks.at(0), 0, r.id, {}};
  auto add = doc::ops::addAudioClips(*c.doc(), c.store().ids(), std::span<const doc::SampleRef>(&r, 1), std::span<const doc::ops::NewAudioClip>(&clip, 1));
  REQUIRE(add.ok());
  REQUIRE(c.store().dispatch(add->command).ok());
  REQUIRE(c.saveProject().ok());
  struct LetGo {  // a failed check ends the copy too
    std::atomic<bool>& go;
    ~LetGo() { go = true; }
  } letGo{go};
  doc::CollectOptions slow;
  slow.progress = [&](uint64_t, uint64_t) {  // the copy stands still until the test lets it go on
    while (!go.load()) SDL_Delay(1);
  };
  REQUIRE(c.collectAllAndSave(slow).ok());
  REQUIRE(a.app->front().working() != nullptr);
  REQUIRE_FALSE(c.dirty());
  const uint32_t id = a.app->front().id();
  a.dialogs.yes = false;
  SUBCASE("closed") {
    a.app->closeNow(id);
    REQUIRE(a.app->indexOf(id) != ShellApp::kNone);
    REQUIRE(a.dialogs.questions.size() == 1);
    CHECK(a.dialogs.questions[0].find("still collecting its samples") != std::string::npos);
    a.dialogs.yes = true;
    go = true;  // (its end is an event: it does not come before the next pump)
    a.app->closeNow(id);
    CHECK(a.dialogs.questions.size() == 2);
    CHECK(a.app->indexOf(id) == ShellApp::kNone);
  }
  SUBCASE("quit") {
    CHECK_FALSE(a.askQuit());
    REQUIRE(a.dialogs.questions.size() == 1);
    CHECK(a.dialogs.questions[0].find("still collecting its samples") != std::string::npos);
    a.dialogs.yes = true;
    CHECK(a.askQuit());
    CHECK(a.dialogs.questions.size() == 2);
    go = true;
    a.app = nullptr;
  }
  SUBCASE("left alone it ends, and then nothing is asked") {
    go = true;
    for (int k = 0; k < 5000 && c.collecting(); ++k) {
      a.pump();
      SDL_Delay(1);
    }
    REQUIRE_FALSE(c.collecting());
    CHECK(doc::findSample(*c.doc(), r.id)->path == "samples/imported/hit.wav");
    a.app->closeNow(id);
    CHECK(a.dialogs.questions.empty());
    CHECK(a.app->indexOf(id) == ShellApp::kNone);
  }
}
