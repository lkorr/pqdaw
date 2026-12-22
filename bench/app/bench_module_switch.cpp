// FD.8: what a click on a lane module's chip costs — the Matrix's Stages and N chips, the Reverb's preset and N chips
// (ops::setMatrixStages / setLaneCount / setReverb: the module's inside is rebuilt). Two parts:
//   stages   the compile pipeline of the edited project, each stage alone on this thread: the edit op, the store's
//            dispatch, doc::lower (incremental, as the link's), the unit's front end (compose, infer, optimise, schedule),
//            the interpreted image, the JIT image (cold: codegen, LLVM passes, machine code; again: the cache), and the
//            unit's size (ops, regions, state entries, IR instructions)
//   app      the same clicks in a headless app: the shell's views in a TestDriver tree with a ProjectLink attached (its
//            compile thread, its background JIT) and a thread that runs the engine at a device's cadence — the UI
//            thread's time in the dispatch and in each frame until the views settle, the time until the new program
//            plays (interpreted / JIT), and the audio thread's worst block meanwhile
// Projects: a MIDI track (the default instrument) → Lanes → Matrix → Merge, or → Reverb; `--audio`: an audio track
// instead (no voices in the unit). Usage: pq_bench_module_switch [stages|app] [--audio] [--filter TEXT]
// Release or ship build; wall-clock, one run per row (compiles are tens of ms and more: no statistics needed to see
// which stage dominates).
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "pq/app/project_link.h"
#include "pq/compile/compile.h"
#include "pq/core/denormal_guard.h"
#include "pq/document/commands.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/lower.h"
#include "pq/document/store.h"
#include "pq/engine/project_compile.h"
#include "pq/jit/compiler.h"
#include "pq/ui/test_driver.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"

using namespace pq;
using namespace pq::doc;

namespace {

using Clock = std::chrono::steady_clock;
double msSince(Clock::time_point t0) { return std::chrono::duration<double, std::milli>(Clock::now() - t0).count(); }

bool gAudioTrack = false;
std::string gFilter;

[[noreturn]] void die(const std::string& what) {
  std::fprintf(stderr, "bench_module_switch: %s\n", what.c_str());
  std::exit(2);
}

ops::Edit run(DocumentStore& st, const ops::EditResult& e) {
  if (!e.ok()) die("edit: " + e.error().message);
  if (Status s = st.dispatch(e->command); !s.ok()) die("dispatch: " + s.error().message);
  return *e;
}

struct Made {
  TrackId track;
  DeviceId module;  // the Matrix / the Reverb
};

// The track the module goes on; a MIDI track holds a chord for 1000 beats (the module has a signal to process).
TrackId makeTrack(DocumentStore& st) {
  const TrackId id = run(st, ops::createTrack(*st.current(), st.ids(), gAudioTrack ? TrackKind::Audio : TrackKind::Midi)).tracks.at(0);
  if (gAudioTrack) return id;
  NoteClip c;
  c.id = st.ids().clip();
  c.start = 0;
  c.length = 1000 * kPpq;
  std::vector<Note> notes;
  for (int32_t v = 0; v < 3; ++v) {
    Note n;
    n.id = st.ids().note();
    n.start = 0;
    n.length = 1000 * kPpq;
    n.pitch = tuning::PitchId::fromDegree(v * 4, 0);
    n.velocity = 90.0f;
    notes.push_back(n);
  }
  c.notes = NoteSeq::fromNotes(std::move(notes)).value();
  if (!st.dispatch(AddClip{id, std::make_shared<const NoteClip>(std::move(c))}).ok()) die("AddClip");
  return id;
}
DeviceId addFx(DocumentStore& st, TrackId t, const char* module) {
  return run(st, ops::addDevice(*st.current(), st.ids(), t, module, DeviceKind::AudioEffect)).devices.at(0);
}
Made makeMatrix(DocumentStore& st, uint32_t lanes, uint32_t stages, uint32_t cable = 0) {
  Made m;
  m.track = makeTrack(st);
  const DeviceId in = addFx(st, m.track, "module:lanes");
  m.module = addFx(st, m.track, "module:matrix");
  const DeviceId out = addFx(st, m.track, "module:merge");
  // `cable`: the Lanes / Merge around it at another N (the state before the Matrix's own N chip follows them)
  for (const DeviceId d : {in, m.module, out}) {
    const uint32_t n = d == m.module || cable == 0 ? lanes : cable;
    if (n != kDefaultLaneCount) (void)run(st, ops::setLaneCount(*st.current(), st.ids(), d, n));
  }
  if (stages != 1) (void)run(st, ops::setMatrixStages(*st.current(), st.ids(), m.module, stages));
  return m;
}
Made makeReverb(DocumentStore& st, ReverbPreset preset, uint32_t lanes) {
  Made m;
  m.track = makeTrack(st);
  m.module = addFx(st, m.track, "module:reverb");
  ops::ReverbChange c;
  c.preset = preset;
  c.lanes = lanes;
  (void)run(st, ops::setReverb(*st.current(), st.ids(), m.module, c));
  return m;
}

using EditFn = std::function<ops::EditResult(const Project&, IdSource&, const Made&)>;
struct Case {
  std::string name;
  std::function<Made(DocumentStore&)> make;
  EditFn edit;
};

std::vector<Case> cases() {
  std::vector<Case> out;
  auto stages = [](uint32_t n) {
    return [n](const Project& p, IdSource& ids, const Made& m) { return ops::setMatrixStages(p, ids, m.module, n); };
  };
  auto lanes = [](uint32_t n) {
    return [n](const Project& p, IdSource& ids, const Made& m) { return ops::setLaneCount(p, ids, m.module, n); };
  };
  auto preset = [](ReverbPreset r) {
    return [r](const Project& p, IdSource& ids, const Made& m) {
      ops::ReverbChange c;
      c.preset = r;
      return ops::setReverb(p, ids, m.module, c);
    };
  };
  for (const uint32_t n : {8u, 16u}) {
    const std::string at = " @" + std::to_string(n);
    out.push_back({"matrix stages 1->2" + at, [n](DocumentStore& s) { return makeMatrix(s, n, 1); }, stages(2)});
    out.push_back({"matrix stages 2->4" + at, [n](DocumentStore& s) { return makeMatrix(s, n, 2); }, stages(4)});
  }
  out.push_back({"matrix N 8->16 (1 stage)", [](DocumentStore& s) { return makeMatrix(s, 8, 1, 16); }, lanes(16)});
  out.push_back({"matrix N 8->16 (4 stages)", [](DocumentStore& s) { return makeMatrix(s, 8, 4, 16); }, lanes(16)});
  for (const uint32_t n : {8u, 16u})
    out.push_back({"reverb Hall->Plate @" + std::to_string(n), [n](DocumentStore& s) { return makeReverb(s, ReverbPreset::Hall, n); },
                   preset(ReverbPreset::Plate)});
  out.push_back({"reverb N 8->16 (Hall)", [](DocumentStore& s) { return makeReverb(s, ReverbPreset::Hall, 8); }, lanes(16)});
  // For scale: a Reverb's first insertion; an edit elsewhere in a project that holds a 16-lane Reverb (a block added to
  // another track; a cable inside the Reverb's own track).
  out.push_back({"reverb first insertion",
                 [](DocumentStore& s) {
                   Made m;
                   m.track = makeTrack(s);
                   return m;
                 },
                 [](const Project& p, IdSource& ids, const Made& m) {
                   return ops::addDevice(p, ids, m.track, "module:reverb", DeviceKind::AudioEffect);
                 }});
  out.push_back({"other track: add a block",
                 [](DocumentStore& s) {
                   (void)makeReverb(s, ReverbPreset::Hall, 16);
                   Made m;
                   m.track = makeTrack(s);
                   return m;
                 },
                 [](const Project& p, IdSource& ids, const Made& m) {
                   return ops::addDevice(p, ids, m.track, "module:utility", DeviceKind::AudioEffect);
                 }});
  out.push_back({"same track: add a block",
                 [](DocumentStore& s) { return makeReverb(s, ReverbPreset::Hall, 16); },
                 [](const Project& p, IdSource& ids, const Made& m) {
                   return ops::addDevice(p, ids, m.track, "module:utility", DeviceKind::AudioEffect);
                 }});
  return out;
}

bool wanted(const std::string& name) { return gFilter.empty() || name.find(gFilter) != std::string::npos; }

// ---- stages -------------------------------------------------------------------------------------------------------

const DeviceLibrary& devLib() {
  static const auto lib = app::loadDeviceLibrary();
  if (!lib.ok()) die(lib.error().message);
  return **lib;
}

LowerOptions lowerOptions() {
  LowerOptions lo;
  lo.library = &devLib().library();
  lo.devices = &devLib();
  lo.slotOf = [](TrackId t) { return t.value % 64u; };
  lo.clipSlotOf = lo.slotOf;
  return lo;
}

struct UnitSize {
  uint32_t ops = 0, regions = 0, loops = 0, states = 0, buffers = 0;
};

void stagesRow(const Case& c, jit::Compiler& jc) {
  DocumentStore st;
  st.setDeviceLibrary(&devLib());
  const Made made = c.make(st);
  const Snapshot before = st.current();
  const LowerOptions lo = lowerOptions();
  auto lowBefore = lower(*before, lo);
  if (!lowBefore.ok()) die(lowBefore.error().message);
  engine::ProjectCompileOptions po;
  po.maxBlockFrames = 64;
  po.voice.maxVoices = 24;
  engine::ProjectCompiler pc(po);
  // (A Matrix whose N differs from its cable's does not compile: the link cuts the wire. Then the edited project is
  // built from nothing.)
  const bool hadBefore = pc.build(lowBefore->graph).ok();
  std::vector<std::shared_ptr<const graph::Schedule>> was;
  if (hadBefore)
    for (uint32_t u = 0; u < pc.numUnits(); ++u) was.push_back(pc.unit(u).schedule);

  // The playback link's own share of the dispatch on the UI thread (onDocumentChange: params, wire states, the
  // sequences; its compile runs on its thread — here in flush(), not timed).
  app::LinkConfig lc;
  lc.compileThread = false;
  lc.jit = false;
  auto linkMade = app::ProjectLink::create(lc, before);
  if (!linkMade.ok()) die(linkMade.error().message);
  std::unique_ptr<app::ProjectLink> link = std::move(*linkMade);
  double linkMs = 0.0;
  [[maybe_unused]] const ListenerId sub = st.subscribe([&](const StoreEvent& ev) {
    const auto ts = Clock::now();
    link->onDocumentChange(ev);
    linkMs += msSince(ts);
  });
  auto t0 = Clock::now();
  const ops::EditResult e = c.edit(*before, st.ids(), made);
  const double opMs = msSince(t0);
  if (!e.ok()) die(e.error().message);
  t0 = Clock::now();
  if (Status s = st.dispatch(e->command); !s.ok()) die(s.error().message);
  const double dispatchMs = msSince(t0) - linkMs;
  const Snapshot after = st.current();
  std::printf("%-28s link.onDocumentChange (UI thread) %.2f ms\n", c.name.c_str(), linkMs);

  t0 = Clock::now();
  auto lowAfter = lower(*after, lo, &*lowBefore);
  const double lowerMs = msSince(t0);
  if (!lowAfter.ok()) die(lowAfter.error().message);
  std::vector<uint32_t> dirty;
  for (uint32_t i = 0; i < lowAfter->patches.size(); ++i) {
    bool same = false;
    for (uint32_t j = 0; j < lowBefore->patches.size() && !same; ++j)
      same = lowBefore->trackIds[j] == lowAfter->trackIds[i] && lowBefore->patches[j] == lowAfter->patches[i];
    if (!same) dirty.push_back(i);
  }
  t0 = Clock::now();
  bool topology = false;
  if (!hadBefore) {
    if (auto b = pc.build(lowAfter->graph); !b.ok()) die(b.error().message);
  } else if (auto u = pc.update(lowAfter->graph, dirty); !u.ok()) {
    topology = true;
    if (auto r = pc.rebuild(lowAfter->graph, dirty); !r.ok()) die(r.error().message);
  }
  const double compileMs = msSince(t0);
  std::printf("%-28s op %6.2f  dispatch %6.2f  lower %7.2f  compile %8.2f ms%s  (%zu dirty track%s)\n", c.name.c_str(), opMs, dispatchMs,
              lowerMs, compileMs, topology ? " [topology]" : "", dirty.size(), dirty.size() == 1 ? "" : "s");
  for (uint32_t u = 0; u < pc.numUnits(); ++u) {
    const engine::CompiledUnit& cu = pc.unit(u);
    if (u < was.size() && was[u] == cu.schedule) continue;
    const graph::Schedule& s = *cu.schedule;
    uint32_t loops = 0, delays = 0;
    for (const graph::Region& r : s.regions) loops += r.kind == graph::RegionKind::Loop ? 1u : 0u;
    for (const graph::StateEntry& se : s.state.entries) delays += se.size > 4096 ? 1u : 0u;
    std::printf("    unit %u%s: %u ops, %zu regions (%u loops), %zu stages, %zu state entries (%u > 4 KiB, %u KiB global), %zu buffers\n", u,
                cu.voices ? " (voices)" : "", cu.ops, s.regions.size(), loops, s.stages.size(), s.state.entries.size(), delays,
                s.state.globalBytes / 1024u, s.buffers.size());
    std::printf("      front end %8.2f ms: compose %.2f, infer %.2f, optimise %.2f, schedule %.2f; interpreted image %.2f ms\n", cu.frontEndMs,
                cu.composeMs, cu.inferMs, cu.optimiseMs, cu.scheduleMs, cu.buildMs);
    std::vector<std::unique_ptr<engine::ProgramImage>> keep;  // (a live image shares its code: the memory cache)
    jit::CompileOptions jo;
    jo.maxBlockFrames = 64;
    jo.maxVoiceGroups = pc.imageVoiceGroups(u);
    std::printf("      paired voice ops %.1f %% (SW-B-08: a quick first image only above 50 %%)\n", 100.0 * jc.pairedOpShare(s, jo));
    for (const bool quick : {true, false}) {
      jo.quickFirst = quick;
      jit::CompileStats js;
      t0 = Clock::now();
      auto img = jc.compile(s, jo, &js);
      const double ms = msSince(t0);
      if (!img.ok()) die("jit: " + img.error().message);
      keep.push_back(std::move(img.value()));
      if (quick && !js.refine) {
        std::printf("      JIT (final at once) ");
      } else {
        std::printf("      JIT %-16s ", quick ? "(quick first)" : "(final)");
      }
      std::printf("%8.2f ms: cache %.2f, host %.2f, codegen %.2f, LLVM passes %.2f, machine code %.2f; %u IR instr, %u inline + %u called ops, "
                  "%.1f KiB, %s\n",
                  ms, js.cacheMs, js.hostMs, js.codegenMs, js.optimiseMs, js.machineCodeMs, js.irInstructions, js.inlinedOps, js.calledOps,
                  static_cast<double>(js.objectBytes) / 1024.0, js.source == jit::CompileStats::Source::Compiled ? "compiled" : "cache hit");
      if (quick && !js.refine) break;
    }
    jit::CompileStats js;
    t0 = Clock::now();
    auto again = jc.compile(s, jo, &js);
    std::printf("      JIT again           %8.2f ms (%s)\n", msSince(t0), js.source == jit::CompileStats::Source::Compiled ? "COMPILED AGAIN" : "cache hit");
  }
}

// The edit op's batch, step by step through doc::apply (what ops::detail::Steps does while it builds the batch, and
// what the store does again as one Batch): time per command kind.
void editRow(const Case& c) {
  DocumentStore st;
  st.setDeviceLibrary(&devLib());
  const Made made = c.make(st);
  const Snapshot before = st.current();
  size_t devices = 0;
  forEachDevice(*before, [&](const Device&, const Track&) { ++devices; });
  auto t0 = Clock::now();
  const ops::EditResult e = c.edit(*before, st.ids(), made);
  const double opMs = msSince(t0);
  if (!e.ok()) die(e.error().message);
  const Batch* b = std::get_if<Batch>(&e->command.v);
  if (b == nullptr) die("not a batch");
  std::unordered_map<std::string, std::pair<uint32_t, double>> by;
  Snapshot cur = before;
  for (const Command& cmd : b->commands) {
    ChangeSet cs;
    t0 = Clock::now();
    auto next = apply(cur, cmd, cs);
    const double ms = msSince(t0);
    if (!next.ok()) die(next.error().message);
    cur = *next;
    auto& x = by[std::string(label(cmd))];
    ++x.first;
    x.second += ms;
  }
  t0 = Clock::now();
  ChangeSet cs;
  auto whole = apply(before, e->command, cs);
  const double batchMs = msSince(t0);
  size_t after = 0;
  forEachDevice(**whole, [&](const Device&, const Track&) { ++after; });
  std::printf("%-28s op %8.2f ms; %zu commands; as one Batch %.2f ms; devices %zu -> %zu, wires %zu -> %zu\n", c.name.c_str(), opMs,
              b->commands.size(), batchMs, devices, after, wiresOf(*before).size(), wiresOf(**whole).size());
  for (const auto& [name, x] : by) std::printf("    %-16s x %4u  %8.2f ms (%.3f each)\n", name.c_str(), x.first, x.second, x.second / x.first);
}

int editPart() {
  std::printf("== edit ops (%s track) ==\n", gAudioTrack ? "audio" : "MIDI");
  for (const Case& c : cases())
    if (wanted(c.name)) editRow(c);
  return 0;
}

// Switching back: Hall -> Plate -> Hall (and 8 -> 16 -> 8 lanes). The inside is rebuilt with fresh block ids; whether
// the JIT finds the first Hall's machine code again (its key is the schedule's content, not its names).
int backPart() {
  jit::CompilerConfig cc;
  auto jc = jit::Compiler::create(cc);
  if (!jc.ok()) die(jc.error().message);
  DocumentStore st;
  st.setDeviceLibrary(&devLib());
  const Made made = makeReverb(st, ReverbPreset::Hall, 8);
  std::vector<std::unique_ptr<engine::ProgramImage>> keep;
  auto compileAll = [&](const char* what) {
    auto low = lower(*st.current(), lowerOptions());
    if (!low.ok()) die(low.error().message);
    engine::ProjectCompileOptions po;
    po.maxBlockFrames = 64;
    po.voice.maxVoices = 24;
    engine::ProjectCompiler pc(po);
    if (auto b = pc.build(low->graph); !b.ok()) die(b.error().message);
    for (uint32_t u = 0; u < pc.numUnits(); ++u) {
      jit::CompileOptions jo;
      jo.maxBlockFrames = 64;
      jo.maxVoiceGroups = pc.imageVoiceGroups(u);
      jit::CompileStats js;
      const auto t0 = Clock::now();
      auto img = (*jc)->compile(*pc.unit(u).schedule, jo, &js);
      if (!img.ok()) die(img.error().message);
      keep.push_back(std::move(img.value()));
      std::printf("%-22s unit %u (%u ops): JIT %8.2f ms, %s\n", what, u, pc.unit(u).ops, msSince(t0),
                  js.source == jit::CompileStats::Source::Compiled ? "compiled" : "cache hit");
    }
  };
  auto set = [&](ReverbPreset p, uint32_t lanes) {
    ops::ReverbChange c;
    c.preset = p;
    c.lanes = lanes;
    (void)run(st, ops::setReverb(*st.current(), st.ids(), made.module, c));
  };
  compileAll("Hall 8");
  set(ReverbPreset::Plate, 8);
  compileAll("Plate 8");
  set(ReverbPreset::Hall, 8);
  compileAll("Hall 8 again");
  set(ReverbPreset::Hall, 16);
  compileAll("Hall 16");
  set(ReverbPreset::Hall, 8);
  compileAll("Hall 8 a third time");
  for (int k = 0; k < 3; ++k) {
    set(ReverbPreset::Plate, 8);
    compileAll("Plate 8 again");
    set(ReverbPreset::Room, 8);
    compileAll("Room 8");
  }
  return 0;
}

int stagesPart() {
  jit::CompilerConfig cc;
  auto jc = jit::Compiler::create(cc);
  if (!jc.ok()) die(jc.error().message);
  std::printf("== stages (%s track) ==\n", gAudioTrack ? "audio" : "MIDI");
  for (const Case& c : cases())
    if (wanted(c.name)) stagesRow(c, **jc);
  return 0;
}

// ---- app -----------------------------------------------------------------------------------------------------------

// The shell's views in a TestDriver tree, a ProjectLink attached as in the app (its compile thread, the background JIT,
// results posted to this "UI thread"), and a thread that runs the engine as a device would: 256 frames (four 64-frame
// blocks) every 5.33 ms.
struct App {
  std::unique_ptr<app::ProjectLink> link;
  std::unique_ptr<views::ViewContext> ctx;
  ui::TestDriver d{1600, 900};
  std::unique_ptr<views::Shell> shell;
  std::mutex postMutex;
  std::deque<std::function<void()>> posted;
  std::thread audio;
  std::atomic<bool> quit{false};
  std::atomic<double> worstBlockMs{0.0};
  std::atomic<uint64_t> lateBlocks{0};

  App() {
    app::LinkConfig lc;
    IdSource ids;
    auto made = app::ProjectLink::create(lc, makeDefaultProject(ids));
    if (!made.ok()) die(made.error().message);
    link = std::move(*made);
    ctx = std::make_unique<views::ViewContext>(*link);
    ctx->setDeviceLibrary(&devLib());
    auto post = [this](std::function<void()> fn) {
      std::lock_guard lock(postMutex);
      posted.push_back(std::move(fn));
    };
    ctx->setUiPoster(post);
    auto s = views::Shell::create(d.tree(), *ctx);
    if (!s.ok()) die(s.error().message);
    shell = std::move(*s);
    link->setUiPoster(post);
    link->attach(*ctx);
    d.tree().layoutNow();
    audio = std::thread([this] { audioMain(); });
  }
  ~App() {
    quit.store(true);
    audio.join();
    link->detach();
    d.tree().setRoot(std::make_unique<ui::Widget>());
  }
  void audioMain() {
    DenormalGuard dg;
    std::vector<float> l(64), r(64);
    int64_t time = 0;
    auto next = Clock::now();
    while (!quit.load(std::memory_order_relaxed)) {
      const auto t0 = Clock::now();
      for (int k = 0; k < 4; ++k) {
        float* ch[2] = {l.data(), r.data()};
        link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, 64, time});
        time += 64;
      }
      const double ms = msSince(t0);
      if (ms > worstBlockMs.load(std::memory_order_relaxed)) worstBlockMs.store(ms, std::memory_order_relaxed);
      if (ms > 256.0 / 48.0) lateBlocks.fetch_add(1, std::memory_order_relaxed);
      next += std::chrono::microseconds(5333);
      if (Clock::now() > next) next = Clock::now();
      std::this_thread::sleep_until(next);
    }
  }
  views::project_patch::ProjectPatchView& view() {
    views::project_patch::ProjectPatchView* v = views::findProjectPatch(*shell);
    if (v == nullptr) die("no project patch view");
    return *v;
  }
  void pump() {
    std::deque<std::function<void()>> run;
    {
      std::lock_guard lock(postMutex);
      run.swap(posted);
    }
    for (auto& fn : run) fn();
  }
  // One UI turn: posted work, then a frame (update + paint when needed). Its wall time.
  double frame() {
    const auto t0 = Clock::now();
    pump();
    d.advance(1.0 / 144.0);
    return msSince(t0);
  }
  bool jitQuiet() {
    const app::JitStats js = link->jitStats();
    return js.published + js.errors + js.stale >= js.wanted && js.refined + js.refineStale + js.refineErrors >= js.firstImages;
  }
  // Frames until the compile thread, the JIT and the views are quiet (at most `seconds`).
  void settle(double seconds = 20.0) {
    const auto t0 = Clock::now();
    int quiet = 0;
    while (msSince(t0) < seconds * 1e3 && quiet < 40) {
      (void)frame();
      std::this_thread::sleep_for(std::chrono::milliseconds(3));
      quiet = jitQuiet() ? quiet + 1 : 0;
    }
  }
};

void appRow(const Case& c) {
  App a;
  DocumentStore& st = a.ctx->store();
  const Made made = c.make(st);
  a.view().setShown(true, false);
  a.d.tree().layoutNow();
  a.view().focusBand(made.track, false);
  a.settle();
  a.link->play(0);
  a.settle(3.0);
  a.worstBlockMs.store(0.0);
  a.lateBlocks.store(0);
  const uint64_t compiles0 = a.link->compilesPublished();
  const app::JitStats js0 = a.link->jitStats();
  const uint64_t rebuilds0 = a.view().stats().rebuilds;
  const uint64_t drawn0 = a.d.framesDrawn();

  const auto click = Clock::now();
  const ops::EditResult e = c.edit(*st.current(), st.ids(), made);
  const double opMs = msSince(click);
  if (!e.ok()) die(e.error().message);
  auto t0 = Clock::now();
  if (Status s = st.dispatch(e->command); !s.ok()) die(s.error().message);
  const double dispatchMs = msSince(t0);
  const double first = a.frame();
  const double rebuildMs = a.view().stats().rebuilds != rebuilds0 ? a.view().stats().lastRebuildMs : 0.0;
  const double viewLowerMs = a.view().stats().rebuilds != rebuilds0 ? a.view().stats().lastLowerMs : 0.0;
  double worstLater = 0.0, compiledAt = -1.0, jitAt = -1.0, refinedAt = -1.0;
  uint32_t frames = 1, slow = first > 16.0 ? 1u : 0u;
  int quiet = 0;
  while (msSince(click) < 20000.0 && quiet < 60) {
    const double ms = a.frame();
    ++frames;
    worstLater = std::max(worstLater, ms);
    slow += ms > 16.0 ? 1u : 0u;
    const app::JitStats js = a.link->jitStats();
    if (compiledAt < 0.0 && a.link->compilesPublished() != compiles0) compiledAt = msSince(click);
    if (jitAt < 0.0 && js.published != js0.published) jitAt = msSince(click);
    if (refinedAt < 0.0 && compiledAt >= 0.0 && a.jitQuiet()) refinedAt = msSince(click);
    quiet = compiledAt >= 0.0 && a.jitQuiet() ? quiet + 1 : 0;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  const app::JitStats js = a.link->jitStats();
  std::printf("%-28s UI: op %8.2f  dispatch %8.2f  first frame %7.2f (view rebuild %.2f, its lowering %.2f)  worst later frame %6.2f  "
              "(%u of %u frames > 16 ms, %llu painted)\n",
              c.name.c_str(), opMs, dispatchMs, first, rebuildMs, viewLowerMs, worstLater, slow, frames,
              static_cast<unsigned long long>(a.d.framesDrawn() - drawn0));
  std::printf("%-28s after the click: compile published %7.1f ms, first JIT image %7.1f ms, all JIT images %7.1f ms; JIT built %llu "
              "(%.1f ms), view rebuilds %llu; audio: worst 256 frames %.2f ms, %llu late\n",
              "", compiledAt, jitAt, refinedAt, static_cast<unsigned long long>(js.built - js0.built), js.totalCompileMs - js0.totalCompileMs,
              static_cast<unsigned long long>(a.view().stats().rebuilds - rebuilds0), a.worstBlockMs.load(),
              static_cast<unsigned long long>(a.lateBlocks.load()));
}

int appPart() {
  std::printf("== app (%s track) ==\n", gAudioTrack ? "audio" : "MIDI");
  for (const Case& c : cases())
    if (wanted(c.name)) appRow(c);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  DenormalGuard dg;
  std::string part = "stages";
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--audio") gAudioTrack = true;
    else if (a == "--filter" && i + 1 < argc) gFilter = argv[++i];
    else part = a;
  }
  if (part == "stages") return stagesPart();
  if (part == "edit") return editPart();
  if (part == "back") return backPart();
  if (part == "app") return appPart();
  die("unknown part " + part);
}
