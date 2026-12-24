// TB.11: what several open projects cost. The app's own shell (ShellApp) over SDL's dummy video driver, its frames drawn
// into an offscreen image by the real renderer, the default audio device open (`--no-device`: none). The projects are opened
// one after the other as tabs; nothing plays, so nothing is heard. With 1, 3 and all of them open:
//   idle     CPU of the whole process, % of one core (cycles, not the 15.6 ms scheduler ticks), once the window is quiet,
//            and the frames drawn meanwhile
//   memory   private bytes of the process and what of it is in RAM; per tab: what the projects after the first added
//   switch   round the tabs, one at a time: ShellApp::activate (the projects park and unpark, the output takes the other
//            engine), the first frame's layout and paint, its drawing on the GPU, waited for
// Usage: pq_bench_tabs [--no-device] [--switches N] [--idle SECONDS] [--jit-cache FOLDER] [--regions] [--pictures FOLDER]
//                      [--edits N] [--session SECONDS] [--wavetables] [--regions-drag N] [--windows]
//                      [--song transpose|swing|duplicate] <project folder | new> ...
// --jit-cache: compiled code is kept there. A second run with the same folder is the usual case in the app: projects whose
// code is known. Without it (or the first time) every unit is compiled while its tab opens, which costs memory of its own.
// --edits: afterwards, in the first project: what a fresh load holds, then N rounds that switch one track after the other off
// and on again (each switch lowers and publishes units anew and is an undo step), the memory every tenth of them, and what
// is left with the undo history dropped: what editing leaves behind.
// --session: afterwards, in the first project: the memory after it played from bar 9 for SECONDS, with the Visualizer open and
// nothing played, after SECONDS of playing with it open, with it closed again, and after it was opened and closed five times.
// --wavetables: afterwards, in the first project: `fold` of one wavetable after the other moved 60 times, 20 ms apart (a drag),
// the memory 4 s after each drag; then moved once more each, and the memory after that.
// --regions-drag: afterwards, in the first project: the tuning most tracks play (a MOS; else it is made one) moved N times to
// another MOS region (5 to 18 notes), 0.1 s apart, in one gesture: units compiled and JIT images wanted by it, and the memory.
// --windows: afterwards, in the first project: every window opened (the memory then), closed, opened and closed five times more; the
// circuit of one track after the other; the Visualizer in 3D, playing, and strokes of the EQ brush in it.
// --song: afterwards, in the first project, one of these twice, undone each time: the longest warped clip transposed 20 times; the
// swing of the first groove dragged (60 steps, 20 ms apart); the active track with the most devices duplicated five times.
// --regions: the private memory by allocation size; --pictures: what was drawn after each switch, as PNG files.
// The projects are read where they are; settings, sessions and autosaves go to a temporary folder. Ship build.

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <windows.h>
//
#include <psapi.h>

#include <intrin.h>

#include "pq/ui/frame_pacer.h"
#include "pq/app/jit_cache.h"
#include "pq/app/project_link.h"
#include "pq/document/commands.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_track_copy.h"
#include "pq/document/model.h"
#include "pq/document/pitch_resolve.h"
#include "pq/document/store.h"
#include "pq/tuning/mos_regions.h"
#include "pq/ui/gpu.h"
#include "pq/ui/image.h"
#include "pq/ui/offscreen.h"
#include "pq/ui/renderer.h"
#include "pq/ui/scene_textures.h"
#include "pq/ui/widget.h"
#include "pq/views/view_context.h"
#include "pq/views/visualizer.h"
#include "shell_app.h"

using namespace pq;
using namespace pq::app;
namespace fs = std::filesystem;

namespace {

constexpr uint32_t kW = 1920, kH = 1080;

[[noreturn]] void die(const std::string& what) {
  std::fprintf(stderr, "bench_tabs: %s\n", what.c_str());
  std::exit(2);
}

double now() { return static_cast<double>(SDL_GetTicksNS()) * 1e-9; }
double ms(double from) { return (now() - from) * 1e3; }

struct Dialogs final : views::FileDialogs {
  void chooseProjectToOpen(PathCallback) override {}
  void chooseProjectToSave(std::string_view, PathCallback) override {}
  void chooseAbletonSet(PathCallback) override {}
  views::SaveChoice askSaveChanges(std::string_view) override { return views::SaveChoice::Discard; }
  bool confirm(std::string_view, std::string_view) override { return true; }
};

struct Bench {
  std::unique_ptr<ui::GpuContext> gpu;
  std::unique_ptr<ui::Renderer> renderer;
  std::unique_ptr<ui::OffscreenTarget> target;
  ui::SceneTextures textures;
  ui::PaintResources res;
  ui::DrawList dl;
  Dialogs dialogs;
  SDL_Window* window = nullptr;
  ui::UiTree* shown = nullptr;
  std::unique_ptr<ShellApp> app;
  uint64_t frames = 0;

  void start(const std::string& project) {
    auto g = ui::GpuContext::create({});
    if (!g) die(g.error().message);
    gpu = std::move(*g);
    auto r = ui::Renderer::create(*gpu, ui::OffscreenTarget::kFormat, 1);
    if (!r) die(r.error().message);
    renderer = std::move(*r);
    auto o = ui::OffscreenTarget::create(*gpu, kW, kH);
    if (!o) die(o.error().message);
    target = std::move(*o);
    auto t = ui::createSceneTextures(*renderer, ui::UiScale(1.0f));
    if (!t) die(t.error().message);
    textures = std::move(*t);
    res = ui::paintResources(textures);
    window = SDL_CreateWindow("tabs", static_cast<int>(kW), static_cast<int>(kH), SDL_WINDOW_HIDDEN);
    if (window == nullptr) die(SDL_GetError());
    WindowHost h;
    h.makeTree = [this] {
      auto tree = std::make_unique<ui::UiTree>();
      tree->setViewport(kW, kH, ui::UiScale(1.0f));
      tree->setResources(&res);
      return tree;
    };
    h.showTree = [this](ui::UiTree* t2) {  // as the window's: all of it is drawn
      shown = t2;
      if (shown == nullptr) return;
      shown->setViewport(kW, kH, ui::UiScale(1.0f));
      shown->damage().addAll();
    };
    h.applyTheme = [](std::string_view, const ui::ThemeParts&) {};
    h.dialogs = &dialogs;
    CliOptions c;
    c.scene = "shell";
    c.project = project;
    auto made = ShellApp::create(std::move(h), window, c);
    if (!made) die(made.error().message);
    app = std::move(*made);
  }
  void stop() {
    app.reset();
    if (window != nullptr) SDL_DestroyWindow(window);
  }
  void events() {
    SDL_Event e;
    while (SDL_PollEvent(&e)) (void)app->handleEvent(e, false);
  }
  bool paint() {
    shown->update(now());
    if (!shown->needsPaint()) return false;
    res.text->beginFrame();
    if (res.tiles) res.tiles->beginFrame();
    dl.reset(kW, kH);
    shown->paint(dl, res, now());
    return true;
  }
  void draw() {
    if (Status s = target->draw(*renderer, dl, ui::kSceneClearColor); !s) die(s.error().message);
    ++frames;
    app->onFramePresented();
  }
  // What the last draw() left, as <folder>/<tab>.png, and what the project in it is.
  void picture(const std::string& folder) {
    size_t tracks = 0, clips = 0;
    doc::forEachTrack(*app->context().doc(), [&](const doc::Track& t, const doc::Track*) { ++tracks, clips += t.clips.size(); });
    std::printf("  shown: %s, %zu tracks, %zu clips, %zu draw list vertices\n", app->context().projectName().c_str(), tracks, clips, dl.vertices().size());
    auto img = target->read();
    if (!img) die(img.error().message);
    if (Status s = ui::writePng(folder + "/tab" + std::to_string(app->indexOf(app->front().id()) + 1) + ".png", *img); !s) die(s.error().message);
  }
  // The window loop: blocks as the app's does (frame_pacer.h turnWait).
  void run(double seconds) {
    const double end = now() + seconds;
    double idleTurn = -1.0;
    while (now() < end) {
      const double t = now();
      const double wait = std::min(end - t, ui::turnWait(t, {shown->needsPaint(), shown->needsFrame(), false, shown->nextWakeTime(), idleTurn}, 1.0 / 60.0));
      if (wait > 0.0) {
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, std::max(1, static_cast<int>(std::ceil(wait * 1e3))))) (void)app->handleEvent(e, false);
      }
      events();
      idleTurn = now();
      if (paint()) {
        draw();
        idleTurn = -1.0;
        SDL_Delay(8);  // (a display's pass)
      }
    }
  }
  // Until a second passes with no more than a few frames (images compile, waveforms load), 20 s at most.
  double quiet() {
    const double from = now();
    for (int i = 0; i < 20; ++i) {
      const uint64_t f = frames;
      ULONG64 c0 = 0, c1 = 0;
      (void)QueryProcessCycleTime(GetCurrentProcess(), &c0);
      const uint64_t t0 = __rdtsc();
      run(1.0);
      (void)QueryProcessCycleTime(GetCurrentProcess(), &c1);
      if (frames - f <= 2 && static_cast<double>(c1 - c0) < 0.05 * static_cast<double>(__rdtsc() - t0)) break;
    }
    return now() - from;
  }
};

struct Memory {
  double committed = 0.0, resident = 0.0;  // MB: private bytes; what is in RAM (shared pages too)
};
Memory memoryNow() {
  PROCESS_MEMORY_COUNTERS_EX m{};
  m.cb = sizeof m;
  (void)GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m), sizeof m);
  return {static_cast<double>(m.PrivateUsage) / (1024.0 * 1024.0), static_cast<double>(m.WorkingSetSize) / (1024.0 * 1024.0)};
}

// The process's private memory by allocation size: "<size> MB x <how many>", the largest sums first.
void printRegions() {
  std::map<uint64_t, uint64_t> allocations;  // base -> committed private bytes
  MEMORY_BASIC_INFORMATION m{};
  for (const char* p = nullptr; VirtualQuery(p, &m, sizeof m) == sizeof m; p = static_cast<const char*>(m.BaseAddress) + m.RegionSize)
    if (m.State == MEM_COMMIT && m.Type == MEM_PRIVATE) allocations[reinterpret_cast<uint64_t>(m.AllocationBase)] += m.RegionSize;
  std::map<uint64_t, uint64_t> sizes;  // MB (rounded) -> how many
  for (const auto& [base, bytes] : allocations) ++sizes[(bytes + (1u << 19)) >> 20];
  std::vector<std::pair<uint64_t, uint64_t>> v(sizes.begin(), sizes.end());
  std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first * a.second > b.first * b.second; });
  std::printf("  private allocations, MB x count:");
  for (size_t i = 0; i < v.size() && i < 14; ++i) std::printf(" %llux%llu", static_cast<unsigned long long>(v[i].first), static_cast<unsigned long long>(v[i].second));
  std::printf("\n");
}

struct Series {
  std::vector<double> v;
  void add(double x) { v.push_back(x); }
  std::string text() {
    std::sort(v.begin(), v.end());
    char b[64];
    std::snprintf(b, sizeof b, "%6.1f / %6.1f", v[v.size() / 2], v.back());
    return b;
  }
};

// --edits (see the head of the file).
void editRounds(Bench& b, int rounds, bool regions) {
  b.app->activate(0);
  doc::DocumentStore& store = b.app->context().store();
  std::vector<doc::TrackId> tracks;
  doc::forEachTrack(*store.current(), [&](const doc::Track& t, const doc::Track*) {
    if (t.kind != doc::TrackKind::Master && t.active) tracks.push_back(t.id);
  });
  if (tracks.empty()) die("--edits: the first project has no track to switch off");
  auto report = [&](const char* what, int n) {
    (void)b.quiet();
    const Memory m = memoryNow();
    const JitStats j = b.app->front().link() != nullptr ? b.app->front().link()->jitStats() : JitStats{};
    std::printf("%s %d: memory %.0f MB, %.0f in RAM; %zu undo steps; JIT images wanted %llu, published %llu\n", what, n, m.committed, m.resident,
                store.history().entries().size(), static_cast<unsigned long long>(j.wanted), static_cast<unsigned long long>(j.published));
    if (regions) printRegions();
    std::fflush(stdout);
  };
  report("before the edits, rounds", 0);
  for (int i = 1; i <= rounds; ++i) {
    for (const bool on : {false, true}) {
      if (Status s = store.dispatch(doc::SetTrackActive{tracks[static_cast<size_t>(i - 1) % tracks.size()], on}); !s) die(s.error().message);
      b.run(0.35);  // (past the compile's debounce: each switch is lowered and published by itself)
    }
    if (i % 10 == 0 || i == rounds) report("after rounds", i);
  }
  store.reset(store.current());  // the undo history dropped (and every unit published once more)
  report("the undo history dropped, rounds", rounds);
}

// --regions-drag (see the head of the file).
void dragRegions(Bench& b, int steps, bool regions) {
  b.app->activate(0);
  doc::DocumentStore& store = b.app->context().store();
  const doc::Snapshot first = store.current();
  std::map<uint32_t, int> users;
  doc::forEachTrack(*first, [&](const doc::Track& t, const doc::Track*) {
    if (t.kind != doc::TrackKind::Midi || !t.active) return;
    if (const auto path = doc::findTrack(*first, t.id)) ++users[doc::effectiveTuningRef(*first, *path).main.value];
  });
  doc::TuningId moved = first->defaultTuning;
  int most = 0;
  for (const auto& [id, n] : users)
    if (id != 0 && n > most) moved = doc::TuningId{id}, most = n;
  auto def = [&](const tuning::MosRegion& r) {
    doc::TuningDef d = doc::findTuning(*first, moved)->def;
    tuning::MosParams m;
    m.n = r.perPeriodSize;
    m.generator = 0.5 * (r.lowCents + r.highCents);
    m.region = r.hint();
    d.system = m;
    return d;
  };
  std::vector<tuning::MosRegion> to;
  for (const tuning::MosRegion& r : tuning::buildMosRegions(18, 18, 1200.0, 1).regions)
    if (r.perPeriodSize >= 5) to.push_back(r);
  if (to.empty()) die("--regions-drag: no regions");
  if (Status s = store.dispatch(doc::SetTuningDef{moved, def(to[0])}); !s) die(s.error().message);
  (void)b.quiet();
  const LinkStats l0 = b.app->front().link()->stats();
  const JitStats j0 = b.app->front().link()->jitStats();
  const Memory m0 = memoryNow();
  if (Status s = store.beginGesture("regions"); !s) die(s.error().message);
  for (int i = 1; i <= steps; ++i) {
    if (Status s = store.dispatch(doc::SetTuningDef{moved, def(to[static_cast<size_t>(i) % to.size()])}); !s) die(s.error().message);
    b.run(0.1);
  }
  if (Status s = store.commitGesture(); !s) die(s.error().message);
  (void)b.quiet();
  const LinkStats l1 = b.app->front().link()->stats();
  const JitStats j1 = b.app->front().link()->jitStats();
  const Memory m1 = memoryNow();
  std::printf("%d regions of a tuning %d tracks play: %llu units compiled, %llu JIT images wanted, %llu built in %.0f ms; memory %.0f -> %.0f MB\n", steps, most,
              static_cast<unsigned long long>(l1.unitCompiles - l0.unitCompiles), static_cast<unsigned long long>(j1.wanted - j0.wanted),
              static_cast<unsigned long long>(j1.built - j0.built), j1.totalCompileMs - j0.totalCompileMs, m0.committed, m1.committed);
  if (regions) printRegions();
  std::fflush(stdout);
}

// --wavetables (see the head of the file).
void dragWavetables(Bench& b, bool regions) {
  b.app->activate(0);
  doc::DocumentStore& store = b.app->context().store();
  std::vector<doc::DeviceId> tables;
  doc::forEachDevice(*store.current(), [&](const doc::Device& d, const doc::Track&) {
    if (d.patch == "meta:wavetable") tables.push_back(d.id);
  });
  if (tables.empty()) die("--wavetables: the first project has none");
  auto report = [&](const std::string& what) {
    const Memory m = memoryNow();
    std::printf("%s: memory %.0f MB, %.0f in RAM\n", what.c_str(), m.committed, m.resident);
    if (regions) printRegions();
    std::fflush(stdout);
  };
  auto set = [&](doc::DeviceId d, double v) {
    if (Status s = store.dispatch(doc::SetDeviceParam{d, "fold", v}); !s) die(s.error().message);
  };
  report(std::to_string(tables.size()) + " wavetables, none touched");
  for (size_t i = 0; i < tables.size(); ++i) {
    for (int k = 1; k <= 60; ++k) {
      set(tables[i], 0.01 * k);
      b.run(0.02);
    }
    b.run(4.0);
    report("wavetable " + std::to_string(i + 1) + " dragged, 4 s later");
  }
  for (const doc::DeviceId d : tables) {
    set(d, 0.05);
    b.run(0.3);
  }
  b.run(3.0);
  report("each moved once more, 3 s later");
}

// --session (see the head of the file).
void sessionSteps(Bench& b, double seconds, bool regions) {
  b.app->activate(0);
  views::ViewContext& ctx = b.app->context();
  const double from = now();
  auto report = [&](const char* what) {
    const Memory m = memoryNow();
    const views::PlayheadSnapshot h = ctx.transport().playhead();
    std::printf("%5.1f s  %s: memory %.0f MB, %.0f in RAM; %s, beat %.1f\n", now() - from, what, m.committed, m.resident, h.playing ? "plays" : "stands",
                static_cast<double>(h.tick) / static_cast<double>(kPpq));
    if (regions) printRegions();
    std::fflush(stdout);
  };
  auto play = [&](const char* what) {
    ctx.setStartMarker(8 * 4 * kPpq);
    ctx.play();
    for (int i = 0; i < 2; ++i) {
      b.run(seconds / 2.0);
      report(what);
    }
    ctx.stopButton();
    b.run(1.0);
    report("stopped");
  };
  auto visualizer = [&] {
    views::toggleVisualizer(*b.shown->root(), ctx);
    b.run(1.0);
  };
  b.run(1.0);
  report("loaded");
  play("playing, no window");
  visualizer();
  report("the Visualizer open");
  play("playing, the Visualizer open");
  visualizer();
  report("the Visualizer closed");
  for (int i = 0; i < 10; ++i) visualizer();
  report("opened and closed five times more");
}

// The first shown widget of that name below `w`.
ui::Widget* named(ui::Widget& w, std::string_view name) {
  if (!w.visible()) return nullptr;
  if (w.name() == name) return &w;
  for (size_t i = 0; i < w.childCount(); ++i)
    if (ui::Widget* f = named(w.child(i), name)) return f;
  return nullptr;
}

// --windows (see the head of the file).
void openWindows(Bench& b, bool regions) {
  b.app->activate(0);
  views::ViewContext& ctx = b.app->context();
  auto report = [&](const std::string& what) {
    const Memory m = memoryNow();
    std::printf("%s: memory %.0f MB, %.0f in RAM; %zu undo steps; %zu vertices drawn\n", what.c_str(), m.committed, m.resident, ctx.store().history().entries().size(),
                b.dl.vertices().size());
    if (regions) printRegions();
    std::fflush(stdout);
  };
  auto act = [&](const char* id) {
    const ui::ActionIndex a = ctx.actions().find(id);
    const bool ran = a != ui::kNoAction && ctx.actions().invoke(a);
    b.run(0.6);
    return ran;
  };
  auto pointer = [&](ui::PointerType type, ui::Vec2 at) {
    ui::PointerEvent e;
    e.type = type;
    e.button = type == ui::PointerType::Move ? ui::PointerButton::None : ui::PointerButton::Left;
    e.clickCount = type == ui::PointerType::Move ? 0 : 1;
    e.pos = at;
    (void)b.shown->dispatchPointer(e);
  };
  auto middle = [](const ui::Widget& w) { return ui::Vec2{static_cast<float>(w.rect().x) + 0.5f * static_cast<float>(w.rect().w), static_cast<float>(w.rect().y) + 0.5f * static_cast<float>(w.rect().h)}; };
  auto click = [&](const char* name) {
    ui::Widget* w = named(*b.shown->root(), name);
    if (w == nullptr) die(std::string("--windows: no button ") + name);
    const ui::Vec2 at = middle(*w);
    pointer(ui::PointerType::Move, at);
    pointer(ui::PointerType::Down, at);
    pointer(ui::PointerType::Up, at);
    b.run(1.0);
  };
  std::vector<doc::TrackId> tracks;
  doc::ClipRef clip{};
  doc::forEachTrack(*ctx.store().current(), [&](const doc::Track& t, const doc::Track*) {
    if (t.kind == doc::TrackKind::Master) return;
    tracks.push_back(t.id);
    for (const doc::ClipSlot& s : t.clips)
      if (s.isAudio() && !clip.track.valid()) clip = {t.id, s.id};
  });
  if (tracks.empty()) die("--windows: the first project has no track");
  views::ViewPrefs prefs = ctx.viewPrefs();  // both clip editors and the circuit in their windows
  prefs.floatingClipEditor = prefs.sampleWindow = true;
  prefs.circuitMode = views::CircuitMode::Floating;
  ctx.setViewPrefs(prefs);
  ctx.setSelectedTrack(tracks.front());
  if (clip.track.valid()) ctx.setDetailClip(clip);
  b.run(1.0);
  report("no window");
  for (const char* id : {"view.trackCircuit", "view.togglePatch", "view.toggleClipWindow", "view.toggleTunings", "view.toggleMixer", "view.hotkeys"}) {
    if (!act(id)) {
      std::printf("%s: not to be had here\n", id);
      continue;
    }
    report(std::string(id) + " once");
    (void)act(id);
    report(std::string(id) + " twice");
    for (int i = 0; i < 10; ++i) (void)act(id);
    report(std::string(id) + " ten times more");
  }
  (void)act("view.trackCircuit");
  for (int round = 1; round <= 2; ++round) {
    for (const doc::TrackId t : tracks) {
      ctx.setSelectedTrack(t);
      b.run(0.5);
    }
    report("the circuit of " + std::to_string(tracks.size()) + " tracks, round " + std::to_string(round));
  }
  (void)act("view.trackCircuit");
  (void)act("view.toggleVisualizer");
  report("the Visualizer");
  click("turned");
  report("in 3D");
  for (int round = 1; round <= 2; ++round) {
    ctx.setStartMarker(8 * 4 * kPpq);
    ctx.play();
    b.run(10.0);
    ctx.stopButton();
    b.run(1.0);
    report("in 3D, played 10 s, round " + std::to_string(round));
  }
  click("flat");
  click("eq-brush");
  const ui::Widget* strip = named(*b.shown->root(), "eq-brush");
  const ui::Widget* window = strip;
  while (window->parent() != nullptr && window->rect().h < 300) window = window->parent();
  const ui::Vec2 mid = middle(*window);
  const float wide = 0.2f * static_cast<float>(window->rect().w);
  for (int stroke = 1; stroke <= 10; ++stroke) {
    const float y = mid.y + 12.0f * static_cast<float>(stroke - 5);
    pointer(ui::PointerType::Move, {mid.x - wide, y});
    pointer(ui::PointerType::Down, {mid.x - wide, y});
    for (int k = 1; k <= 40; ++k) {
      pointer(ui::PointerType::Move, {mid.x - wide + 2.0f * wide * static_cast<float>(k) / 40.0f, y});
      b.run(0.02);
    }
    pointer(ui::PointerType::Up, {mid.x + wide, y});
    b.run(1.0);
    if (stroke == 1 || stroke % 5 == 0) report("strokes of the EQ brush: " + std::to_string(stroke));
  }
  (void)act("view.toggleVisualizer");
  b.run(3.0);
  report("the Visualizer closed");
}

// --song (see the head of the file).
void songSteps(Bench& b, const std::string& what, bool regions) {
  b.app->activate(0);
  doc::DocumentStore& store = b.app->context().store();
  auto report = [&](const std::string& now) {
    const Memory m = memoryNow();
    const JitStats j = b.app->front().link() != nullptr ? b.app->front().link()->jitStats() : JitStats{};
    std::printf("%s: memory %.0f MB, %.0f in RAM; %zu undo steps; JIT images wanted %llu\n", now.c_str(), m.committed, m.resident, store.history().entries().size(),
                static_cast<unsigned long long>(j.wanted));
    if (regions) printRegions();
    std::fflush(stdout);
  };
  auto edit = [&](const doc::ops::EditResult& e) {
    if (!e.ok()) die(e.error().message);
    if (Status s = store.dispatch(e->command); !s) die(s.error().message);
  };
  auto undoTo = [&](size_t steps, const char* done) {
    while (store.history().entries().size() > steps && store.undo()) b.run(0.2);
    (void)b.quiet();
    report(done);
  };
  doc::ClipRef warped{};
  Ticks longest = 0;
  doc::TrackId big{};
  size_t most = 0;
  std::map<uint64_t, size_t> devices;
  doc::forEachDevice(*store.current(), [&](const doc::Device&, const doc::Track& t) { ++devices[t.id.value]; });
  doc::forEachTrack(*store.current(), [&](const doc::Track& t, const doc::Track*) {
    if (!t.active || t.kind == doc::TrackKind::Master) return;
    if (t.kind != doc::TrackKind::Group && devices[t.id.value] > most) most = devices[t.id.value], big = t.id;
    for (const doc::ClipSlot& s : t.clips)
      if (s.isAudio() && s.audio->warp != doc::AudioWarp::Off && s.length() > longest) longest = s.length(), warped = {t.id, s.id};
  });
  (void)b.quiet();
  report("before the song's edits");
  for (int round = 1; round <= 2; ++round) {
    const std::string n = ", round " + std::to_string(round);
    if (what == "transpose" && longest > 0) {
      const size_t steps = store.history().entries().size();
      for (int k = 1; k <= 20; ++k) {
        doc::AudioTranspose t;
        t.steps = k - 10;
        edit(doc::ops::setAudioClipTranspose(*store.current(), std::span(&warped, 1), t));
        b.run(0.5);
        if (k % 10 == 0) report("a warped clip transposed " + std::to_string(k) + " times" + n);
      }
      undoTo(steps, "... undone");
    }
    const std::shared_ptr<const doc::GrooveList> grooves = store.current()->grooves;
    for (const auto& g : *grooves) {
      if (what != "swing" || g->sections.empty()) continue;
      const size_t steps = store.history().entries().size();
      if (Status s = store.beginGesture("Swing"); !s) die(s.error().message);
      for (int k = 1; k <= 60; ++k) {
        doc::GrooveSlot slot = *g;
        slot.sections.front().groove.beat.swing = -0.5f + 0.01f * static_cast<float>(k);
        if (Status s = store.dispatch(doc::SetGroove{slot}); !s) die(s.error().message);
        b.run(0.02);
      }
      if (Status s = store.commitGesture(); !s) die(s.error().message);
      report("a groove's swing dragged" + n);
      b.run(4.0);
      report("... 4 s later");
      undoTo(steps, "... undone");
      break;
    }
    if (what == "duplicate" && most > 0) {
      const size_t steps = store.history().entries().size();
      for (int k = 1; k <= 5; ++k) {
        edit(doc::ops::duplicateTracks(*store.current(), store.ids(), std::span(&big, 1)));
        b.run(1.0);
      }
      (void)b.quiet();
      report("a track of " + std::to_string(most) + " devices duplicated five times" + n);
      undoTo(steps, "... undone");
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string> projects;
  bool device = true;
  int switches = 20;
  double idle = 6.0;
  std::string pictures, jitCache;
  bool regions = false;
  int edits = 0, regionsDrag = 0;
  double session = 0.0;
  bool wavetables = false, windows = false;
  std::string song;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--no-device") device = false;
    else if (a == "--switches" && i + 1 < argc) switches = std::max(1, std::atoi(argv[++i]));
    else if (a == "--idle" && i + 1 < argc) idle = std::max(1.0, std::atof(argv[++i]));
    else if (a == "--pictures" && i + 1 < argc) pictures = argv[++i];
    else if (a == "--jit-cache" && i + 1 < argc) jitCache = argv[++i];
    else if (a == "--regions") regions = true;
    else if (a == "--wavetables") wavetables = true;
    else if (a == "--windows") windows = true;
    else if (a == "--song" && i + 1 < argc) song = argv[++i];
    else if (a == "--session" && i + 1 < argc) session = std::max(0.0, std::atof(argv[++i]));
    else if (a == "--regions-drag" && i + 1 < argc) regionsDrag = std::max(0, std::atoi(argv[++i]));
    else if (a == "--edits" && i + 1 < argc) edits = std::max(0, std::atoi(argv[++i]));
    else projects.push_back(a == "new" ? std::string() : a);
  }
  if (projects.empty()) die("no project folder given");
  const fs::path home = fs::temp_directory_path() / ("pq_bench_tabs_" + std::to_string(GetCurrentProcessId()));
  fs::create_directories(home / "local");
  auto env = [](const char* name, const std::string& v) { _putenv_s(name, v.c_str()); };
  env("PQ_SETTINGS_DIR", (home / "settings").string());
  env("LOCALAPPDATA", (home / "local").string());
  env("PQ_USER_LIBRARY", (home / "library").string());
  env("PQ_BUG_REPORTS_DIR", (home / "reports").string());
  env("PQ_NO_MIDI", "1");
  env("PQ_NO_PLUGIN_SCAN", "1");
  if (!device) env("PQ_NO_AUDIO_DEVICE", "1");
  if (!jitCache.empty()) env("PQ_JIT_CACHE_DIR", jitCache);
  configureJitCache();  // as the app: without it every unit is compiled anew, and the compiler's memory counted as the tabs'
  SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, "dummy", SDL_HINT_OVERRIDE);
  if (!SDL_Init(SDL_INIT_VIDEO)) die(SDL_GetError());

  Bench b;
  double t0 = now();
  b.start(projects[0]);
  std::printf("tab 1 (%s) in %.0f ms\n", projects[0].c_str(), ms(t0));
  Memory first;
  for (size_t open = 1; open <= projects.size(); ++open) {
    if (open > 1) {
      t0 = now();
      b.app->openNow(projects[open - 1]);
      std::printf("tab %zu (%s) in %.0f ms\n", b.app->tabCount(), projects[open - 1].c_str(), ms(t0));
      if (b.app->tabCount() != open) die("it did not open: " + b.app->context().status());
    }
    if (open != 1 && open != 3 && open != projects.size()) {
      b.run(1.0);
      continue;
    }
    const double settled = b.quiet();
    ULONG64 c0 = 0, c1 = 0;
    const uint64_t f0 = b.frames;
    (void)QueryProcessCycleTime(GetCurrentProcess(), &c0);
    const uint64_t tsc = __rdtsc();
    b.run(idle);
    (void)QueryProcessCycleTime(GetCurrentProcess(), &c1);
    const double cpu = 100.0 * static_cast<double>(c1 - c0) / static_cast<double>(__rdtsc() - tsc);
    const Memory mb = memoryNow();
    if (open == 1) first = mb;
    std::printf("%zu open: quiet after %.0f s; idle CPU %.2f %% of a core, %llu frames in %.0f s; memory %.0f MB, %.0f in RAM", open, settled, cpu,
                static_cast<unsigned long long>(b.frames - f0), idle, mb.committed, mb.resident);
    if (open > 1) {
      const double n = static_cast<double>(open - 1);
      std::printf(" (a tab: +%.0f MB, %.0f in RAM)", (mb.committed - first.committed) / n, (mb.resident - first.resident) / n);
    }
    std::printf("\n");
    if (regions) printRegions();
    if (open == 1) continue;
    Series act, paint, gpu, all;
    for (int i = 0; i < switches; ++i) {
      const size_t to = (b.app->indexOf(b.app->front().id()) + 1) % b.app->tabCount();
      const double s = now();
      b.app->activate(to);
      const double x = now();
      (void)b.paint();
      const double y = now();
      b.draw();
      const double z = now();
      if (!pictures.empty() && i < static_cast<int>(open)) b.picture(pictures);
      act.add((x - s) * 1e3), paint.add((y - x) * 1e3), gpu.add((z - y) * 1e3), all.add((z - s) * 1e3);
      b.run(0.4);
    }
    std::printf("%zu open: switch, ms, median / worst of %d: activate %s | layout + paint %s | draw %s | all %s\n", open, switches, act.text().c_str(),
                paint.text().c_str(), gpu.text().c_str(), all.text().c_str());
    std::fflush(stdout);
  }
  if (session > 0.0) sessionSteps(b, session, regions);
  if (windows) openWindows(b, regions);
  if (!song.empty()) songSteps(b, song, regions);
  if (wavetables) dragWavetables(b, regions);
  if (regionsDrag > 0) dragRegions(b, regionsDrag, regions);
  if (edits > 0) editRounds(b, edits, regions);
  b.stop();
  SDL_Quit();
  std::error_code ec;
  fs::remove_all(home, ec);  // (made above)
  return 0;
}
