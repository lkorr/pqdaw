#pragma once

// The app's own shell (ShellApp) in a test: SDL's dummy video driver (no window on the desktop, no GPU, no audio device, no MIDI, no plugin
// scan), its events pumped by the test, its dialogs scripted; settings, sessions and projects in a folder of the test's own.

#include <doctest/doctest.h>

#include <SDL3/SDL.h>

#include <cstdlib>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "../support/fake_bin.h"
#include "pq/document/commands.h"
#include "pq/document/edit_tracks.h"
#include "pq/app/sim_transport.h"
#include "pq/ui/input.h"
#include "pq/ui/widget.h"
#include "pq/views/view_context.h"
#include "shell_app.h"

namespace tabs_app {

using namespace pq;
using namespace pq::app;
namespace fs = std::filesystem;
namespace mod = pq::ui::mod;
namespace key = pq::ui::key;

inline std::string utf8(const fs::path& p) {
  const std::u8string u = p.generic_u8string();
  return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

inline fs::path freshDir(const char* tag) {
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
      if (app->opening()) SDL_Delay(1);  // OPT I7: a project is read on another thread: until it is open
    } while (!quit && (app->opening() || SDL_HasEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST)));
    if (shown != nullptr) shown->update(static_cast<double>(SDL_GetTicksNS()) * 1e-9 + ahead);
  }
  // Its events only until a project is being read.
  void untilOpening() {
    SDL_Event e;
    for (int i = 0; i < 1000 && !app->opening(); ++i)
      if (SDL_PollEvent(&e)) (void)app->handleEvent(e, false);
    REQUIRE(app->opening());
  }
  double ahead = 0.0;  // of the tree's clock: what an animation takes is not waited for (pass)
  // The window loop for `seconds` of that clock, 60 frames a second.
  void pass(double seconds) {
    for (int i = static_cast<int>(seconds * 60.0 + 0.5); i > 0 && !quit; --i) {
      ahead += 1.0 / 60.0;
      pump();
    }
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

inline bool hasTrack(const views::ViewContext& c, std::string_view name) {
  bool found = false;
  doc::forEachTrack(*c.doc(), [&](const doc::Track& t, const doc::Track*) { found = found || t.name == name; });
  return found;
}

}  // namespace tabs_app
